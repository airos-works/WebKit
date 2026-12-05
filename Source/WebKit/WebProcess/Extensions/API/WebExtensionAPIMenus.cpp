/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIMenus.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionMenuItemParameters.h"
#include "JSWebExtensionTabParameters.h"
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionMenuClickHandlerStore.h"
#include "WebFrame.h"
#include "WebProcess.h"
#include <JavaScriptCore/APICast.h>
#include <WebCore/Document.h>
#include <WebCore/FrameDestructionObserverInlines.h>
#include <WebCore/JSDOMGlobalObject.h>
#include <WebCore/LocalFrameInlines.h>
#include <WebCore/UserGestureIndicator.h>
#include <WebCore/ContextMenuController.h>
#include <WebCore/Element.h>
#include <WebCore/HitTestResult.h>
#include <WebCore/JSElement.h>
#include <WebCore/Page.h>
#include <JavaScriptCore/JSLock.h>
#include "WebPage.h"
#include "WebExtensionUtilities.h"
#include <wtf/NeverDestroyed.h>
#include <wtf/text/MakeString.h>
namespace WebKit {
WebExtensionAPIMenus::~WebExtensionAPIMenus() = default;

RefPtr<WebExtensionMenuClickHandlerStore> WebExtensionAPIMenus::ensureClickHandlerStore(JSContextRef context, WebFrame& frame, String& exception)
{
    auto* global = dynamicDowncast<WebCore::JSDOMGlobalObject>(toJS(JSContextGetGlobalContext(context)));
    RefPtr executionContext = global ? global->scriptExecutionContext() : nullptr;
    if (!executionContext || executionContext->activeDOMObjectsAreStopped()) {
        exception = "menu callback document is no longer active"_s;
        return nullptr;
    }
    for (auto& store : m_clickHandlerStores) {
        if (store->matches(*executionContext, frame.frameID(), extensionContext().identifier()))
            return store.ptr();
    }
    auto store = WebExtensionMenuClickHandlerStore::create(*executionContext, frame.frameID(), extensionContext());
    m_clickHandlerStores.append(store.copyRef());
    return store;
}

static void finishMenuRequest(WebExtensionCallbackHandler& callback, const std::expected<void, WebExtensionError>& result)
{
    if (!result)
        callback.reportError(result.error().isEmpty() ? "The menu request could not reach the extension context."_s : result.error());
    else
        callback.call();
}

JSValueRef WebExtensionAPIMenus::createMenu(WebPage&, WebFrame& frame, JSContextRef context, JSValueRef properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto input = parseWebExtensionMenuItemInput(context, properties, WebExtensionMenuItemOperation::Create, extensionContext().supportsManifestVersion(3), frame.url());
    if (!input) {
        exception = input.error();
        return JSValueMakeUndefined(context);
    }
    RefPtr<WebExtensionMenuClickHandlerStore> store;
    std::optional<WTF::UUID> token;
    if (input->clickHandler) {
        store = ensureClickHandlerStore(context, frame, exception);
        if (!store)
            return JSValueMakeUndefined(context);
        token = WTF::UUID::createVersion4();
        if (!store->add(*token, WebExtensionCallbackHandler::create(context, input->clickHandler.get(), runtime()))) {
            exception = "menu callback document is no longer active"_s;
            return JSValueMakeUndefined(context);
        }
    }
    Protected<JSValueRef> identifier(JSContextGetGlobalContext(context), toWebAPIMenuIdentifier(context, input->parameters.identifier));
    // Register before IPC. Success never registers again: a cleanup notification
    // received before this reply must not resurrect a removed handler.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::MenusCreateWithCallback(input->parameters, input->explicitIdentifier, token),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), store, token](std::expected<void, WebExtensionError>&& result) {
            if (!result && store && token)
                store->remove(*token);
            finishMenuRequest(callback.get(), result);
        }, extensionContext().identifier());
    return identifier.get();
}

void WebExtensionAPIMenus::update(WebPage&, WebFrame& frame, JSContextRef context, JSValueRef identifierValue, JSValueRef properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto identifier = parseWebExtensionMenuIdentifier(context, identifierValue);
    auto input = parseWebExtensionMenuItemInput(context, properties, WebExtensionMenuItemOperation::Update, extensionContext().supportsManifestVersion(3), frame.url());
    if (!identifier || !input) {
        exception = !identifier ? identifier.error() : input.error();
        return;
    }
    RefPtr<WebExtensionMenuClickHandlerStore> store;
    std::optional<WTF::UUID> token;
    if (input->clickHandler) {
        store = ensureClickHandlerStore(context, frame, exception);
        if (!store)
            return;
        token = WTF::UUID::createVersion4();
        if (!store->add(*token, WebExtensionCallbackHandler::create(context, input->clickHandler.get(), runtime()))) {
            exception = "menu callback document is no longer active"_s;
            return;
        }
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::MenusUpdateWithCallback(*identifier, input->parameters, input->clickHandlerSpecified, token),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), store, token](std::expected<void, WebExtensionError>&& result) {
            if (!result && store && token)
                store->remove(*token);
            finishMenuRequest(callback.get(), result);
        }, extensionContext().identifier());
}

void WebExtensionAPIMenus::remove(JSContextRef context, JSValueRef value, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto identifier = parseWebExtensionMenuIdentifier(context, value);
    if (!identifier) {
        exception = identifier.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::MenusRemove(*identifier),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) { finishMenuRequest(callback.get(), result); }, extensionContext().identifier());
}
void WebExtensionAPIMenus::removeAll(Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::MenusRemoveAll(),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) { finishMenuRequest(callback.get(), result); }, extensionContext().identifier());
}
WebExtensionAPIEvent& WebExtensionAPIMenus::onClicked()
{
    if (!m_onClicked)
        m_onClicked = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::MenusOnClicked);
    return *m_onClicked;
}
WebExtensionAPIEvent& WebExtensionAPIMenus::onShown()
{
    if (!m_onShown)
        m_onShown = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::MenusOnShown);
    return *m_onShown;
}
WebExtensionAPIEvent& WebExtensionAPIMenus::onHidden()
{
    if (!m_onHidden)
        m_onHidden = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::MenusOnHidden);
    return *m_onHidden;
}
void WebExtensionAPIMenus::refresh(Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::MenusRefreshHaiku(),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) { finishMenuRequest(callback.get(), result); }, extensionContext().identifier());
}
void WebExtensionContextProxy::dispatchMenusShownEventHaiku(const String& infoJSON, const std::optional<WebExtensionTabParameters>& tab)
{
    enumerateNamespaceObjects([&](auto& object) {
        object.menus().onShown().template invokeListenersWithArgumentFactory<2>([&](JSGlobalContextRef context) -> std::array<Protected<JSValueRef>, 2> {
            return { Protected<JSValueRef>(context, fromJSON(context, JSON::Value::parseJSON(infoJSON))),
                Protected<JSValueRef>(context, tab ? toWebAPI(context, *tab) : JSValueMakeUndefined(context)) };
        });
    });
}
void WebExtensionContextProxy::dispatchMenusHiddenEventHaiku()
{
    enumerateNamespaceObjects([&](auto& object) {
        object.menus().onHidden().invokeListeners();
    });
}
void WebExtensionContextProxy::dispatchMenusClickedEvent(const WebExtensionMenuItemParameters& parameters, bool wasChecked, const WebExtensionMenuItemContextParameters& details, const std::optional<WebExtensionTabParameters>& tab, const std::optional<WTF::UUID>& token)
{
    if (!hasPermission("menus"_s) && !hasPermission("contextMenus"_s))
        return;
    if (token && token->isValid()) {
        Vector<Ref<WebExtensionMenuClickHandlerStore>> stores;
        m_menuClickHandlerStores.forEach([&](auto& store) { stores.append(store); });
        for (auto& store : stores)
            store->dispatch(*token, parameters, wasChecked, details, tab);
    }
    enumerateFramesAndNamespaceObjects([&](auto& frame, auto& object) {
        RefPtr coreFrame = frame.coreLocalFrame();
        WebCore::UserGestureIndicator gesture(WebCore::IsProcessingUserGesture::Yes, protect(coreFrame ? coreFrame->document() : nullptr));
        auto listeners = object.menus().onClicked().listeners();
        for (RefPtr listener : listeners) {
            auto context = listener->globalContext();
            Protected<JSValueRef> info(context, toWebAPIMenuClickInfo(context, parameters, wasChecked, details));
            if (!info || !JSValueIsObject(context, info.get()))
                continue;
            Protected<JSValueRef> tabValue(context, tab ? toWebAPI(context, *tab) : JSValueMakeUndefined(context));
            listener->call(info.get(), tabValue.get());
        }
    });
}

// Firefox's targetElementId: the elements context menus were opened on, by
// the number the UI process gave each menu (the last few).
static Vector<std::pair<uint64_t, WeakPtr<WebCore::Element, WebCore::WeakPtrImplWithEventTargetData>>>& menuTargetElementsHaiku()
{
    static NeverDestroyed<Vector<std::pair<uint64_t, WeakPtr<WebCore::Element, WebCore::WeakPtrImplWithEventTargetData>>>> elements;
    return elements;
}

void WebExtensionContextProxy::setMenuTargetElementHaiku(WebCore::PageIdentifier pageIdentifier, uint64_t targetElementIdentifier)
{
    auto& elements = menuTargetElementsHaiku();
    if (elements.containsIf([&](auto& entry) { return entry.first == targetElementIdentifier; }))
        return;
    RefPtr page = WebProcess::singleton().webPage(pageIdentifier);
    RefPtr corePage = page ? page->corePage() : nullptr;
    if (!corePage)
        return;
    RefPtr element = corePage->contextMenuController().context().hitTestResult().innerNonSharedElement();
    if (!element)
        return;
    if (elements.size() >= 8)
        elements.removeAt(0);
    elements.append({ targetElementIdentifier, *element });
}

JSValueRef WebExtensionAPIMenus::getTargetElement(WebFrame& frame, JSContextRef context, JSValueRef value)
{
    // Only in the frame the menu was opened in, and only while the element is there.
    if (!value || !JSValueIsNumber(context, value))
        return JSValueMakeNull(context);
    auto identifier = JSValueToNumber(context, value, nullptr);
    RefPtr<WebCore::Element> element;
    for (auto& entry : menuTargetElementsHaiku()) {
        if (static_cast<double>(entry.first) == identifier)
            element = entry.second.get();
    }
    RefPtr coreFrame = frame.coreLocalFrame();
    if (!element || !element->isConnected() || !coreFrame || element->document().frame() != coreFrame.get())
        return JSValueMakeNull(context);
    auto* globalObject = dynamicDowncast<WebCore::JSDOMGlobalObject>(toJS(context));
    if (!globalObject)
        return JSValueMakeNull(context);
    JSC::JSLockHolder lock(globalObject->vm());
    return toRef(globalObject, WebCore::toJS(globalObject, globalObject, *element));
}

// Firefox's menus.overrideContext({context, tabId | bookmarkId, showDefaults}).
void WebExtensionAPIMenus::overrideContext(WebPageProxyIdentifier page, RefPtr<JSON::Value> options, String& exception)
{
    if (!extensionContext().hasPermission("menus.overrideContext"_s)) {
        exception = "menus.overrideContext() needs the menus.overrideContext permission"_s;
        return;
    }
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "contextOptions"_s, "an object is expected"_s);
        return;
    }
    auto context = object->getString("context"_s);
    if (!context.isNull() && context != "tab"_s && context != "bookmark"_s) {
        exception = toErrorString(nullString(), "context"_s, "it must be 'tab' or 'bookmark'"_s);
        return;
    }
    if (context == "tab"_s && !object->getDouble("tabId"_s)) {
        exception = toErrorString(nullString(), "tabId"_s, "a tab identifier is required"_s);
        return;
    }
    if (context == "bookmark"_s && object->getString("bookmarkId"_s).isEmpty()) {
        exception = toErrorString(nullString(), "bookmarkId"_s, "a bookmark identifier is required"_s);
        return;
    }
    Ref arguments = object.releaseNonNull();
    arguments->setDouble("page"_s, static_cast<double>(page.toUInt64()));
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("summit.menus.overrideContext"_s, arguments->toJSONString()),
        [](std::expected<String, WebExtensionError>&&) { }, extensionContext().identifier());
}
}
#endif
