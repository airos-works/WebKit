/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIOmnibox.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "Protected.h"
#include "WebExtensionAPIAction.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionAPINotificationsHaiku.h"
#include "WebExtensionAPISidebarActionHaiku.h"
#include "WebExtensionAPITheme.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <JavaScriptCore/APICast.h>
#include <JavaScriptCore/JSCJSValueInlines.h>
#include <JavaScriptCore/JSLock.h>
#include <JavaScriptCore/JSNativeStdFunction.h>

namespace WebKit {

// Documentation: https://developer.chrome.com/docs/extensions/reference/api/omnibox

static void sendOmniboxHaiku(WebExtensionContextProxy& context, const String& method, Ref<JSON::Object>&& arguments, RefPtr<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(makeString("summit.omnibox."_s, method), arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!callback)
                return;
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call();
        }, context.identifier());
}

void WebExtensionAPIOmnibox::setDefaultSuggestion(RefPtr<JSON::Value> suggestion, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = suggestion ? suggestion->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "suggestion"_s, "an object is expected"_s);
        return;
    }
    auto description = object->getString("description"_s);
    if (description.isNull()) {
        exception = toErrorString(nullString(), "description"_s, "a string is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("description"_s, description);
    sendOmniboxHaiku(extensionContext(), "setDefaultSuggestion"_s, WTF::move(arguments), WTF::move(callback));
}

WebExtensionAPIEvent& WebExtensionAPIOmnibox::onInputStarted()
{
    if (!m_onInputStarted)
        m_onInputStarted = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::OmniboxOnInputStartedHaiku);
    return *m_onInputStarted;
}

WebExtensionAPIEvent& WebExtensionAPIOmnibox::onInputChanged()
{
    if (!m_onInputChanged)
        m_onInputChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::OmniboxOnInputChangedHaiku);
    return *m_onInputChanged;
}

WebExtensionAPIEvent& WebExtensionAPIOmnibox::onInputEntered()
{
    if (!m_onInputEntered)
        m_onInputEntered = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::OmniboxOnInputEnteredHaiku);
    return *m_onInputEntered;
}

WebExtensionAPIEvent& WebExtensionAPIOmnibox::onInputCancelled()
{
    if (!m_onInputCancelled)
        m_onInputCancelled = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::OmniboxOnInputCancelledHaiku);
    return *m_onInputCancelled;
}

WebExtensionAPIEvent& WebExtensionAPIOmnibox::onDeleteSuggestion()
{
    if (!m_onDeleteSuggestion)
        m_onDeleteSuggestion = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::OmniboxOnDeleteSuggestionHaiku);
    return *m_onDeleteSuggestion;
}

WebExtensionAPIEvent* WebExtensionAPIOmnibox::eventIfCreated(WebExtensionEventListenerType type) const
{
    switch (type) {
    case WebExtensionEventListenerType::OmniboxOnInputStartedHaiku:
        return m_onInputStarted.get();
    case WebExtensionEventListenerType::OmniboxOnInputChangedHaiku:
        return m_onInputChanged.get();
    case WebExtensionEventListenerType::OmniboxOnInputEnteredHaiku:
        return m_onInputEntered.get();
    case WebExtensionEventListenerType::OmniboxOnInputCancelledHaiku:
        return m_onInputCancelled.get();
    case WebExtensionEventListenerType::OmniboxOnDeleteSuggestionHaiku:
        return m_onDeleteSuggestion.get();
    default:
        return nullptr;
    }
}

RefPtr<JSON::Object> WebExtensionAPIOmnibox::inputEnteredDispositions()
{
    Ref values = JSON::Object::create();
    values->setString("CURRENT_TAB"_s, "currentTab"_s);
    values->setString("NEW_FOREGROUND_TAB"_s, "newForegroundTab"_s);
    values->setString("NEW_BACKGROUND_TAB"_s, "newBackgroundTab"_s);
    return values;
}

RefPtr<JSON::Object> WebExtensionAPIOmnibox::descriptionStyleTypes()
{
    Ref values = JSON::Object::create();
    values->setString("URL"_s, "url"_s);
    values->setString("MATCH"_s, "match"_s);
    values->setString("DIM"_s, "dim"_s);
    return values;
}

// suggest(suggestions): an array of {content, description, deletable?}, the
// answer to this input (request); a later input's answer replaces it.
static JSObjectRef makeSuggestFunctionHaiku(JSContextRef context, Ref<WebExtensionContextProxy>&& extension, uint64_t request)
{
    auto* globalObject = toJS(context);
    auto& vm = globalObject->vm();
    JSC::JSLockHolder lock(vm);
    auto* function = JSC::JSNativeStdFunction::create(vm, globalObject, 1, "suggest"_s, [extension = WTF::move(extension), request](JSC::JSGlobalObject* globalObject, JSC::CallFrame* callFrame) {
        auto json = toJSONString(toRef(globalObject), toRef(globalObject, callFrame->argument(0)));
        RefPtr value = JSON::Value::parseJSON(json);
        RefPtr list = value ? value->asArray() : nullptr;
        auto& vm = globalObject->vm();
        auto scope = DECLARE_THROW_SCOPE(vm);
        if (!list) {
            JSC::throwTypeError(globalObject, scope, "suggest(): an array of suggestions is expected"_s);
            return JSC::JSValue::encode(JSC::jsUndefined());
        }
        Ref suggestions = JSON::Array::create();
        for (Ref item : *list) {
            RefPtr object = item->asObject();
            auto content = object ? object->getString("content"_s) : String();
            auto description = object ? object->getString("description"_s) : String();
            if (content.isNull() || description.isNull()) {
                JSC::throwTypeError(globalObject, scope, "suggest(): each suggestion needs content and description strings"_s);
                return JSC::JSValue::encode(JSC::jsUndefined());
            }
            Ref suggestion = JSON::Object::create();
            suggestion->setString("content"_s, content);
            suggestion->setString("description"_s, description);
            if (auto deletable = object->getBoolean("deletable"_s))
                suggestion->setBoolean("deletable"_s, *deletable);
            suggestions->pushObject(WTF::move(suggestion));
        }
        Ref arguments = JSON::Object::create();
        arguments->setDouble("request"_s, static_cast<double>(request));
        arguments->setArray("suggestions"_s, WTF::move(suggestions));
        sendOmniboxHaiku(extension, "suggest"_s, WTF::move(arguments), nullptr);
        return JSC::JSValue::encode(JSC::jsUndefined());
    });
    return toRef(function);
}

void WebExtensionAPIOmnibox::dispatchInputChanged(const String& text, uint64_t request)
{
    if (!m_onInputChanged)
        return;
    m_onInputChanged->invokeListenersWithArgumentFactory<2>([&](JSGlobalContextRef context) {
        return std::array { Protected<JSValueRef>(context, toJSValueRef(context, text)),
            Protected<JSValueRef>(context, makeSuggestFunctionHaiku(context, Ref { extensionContext() }, request)) };
    });
}

// The browser's events for omnibox, theme, action/pageAction settings,
// sidePanel and notifications travel in DispatchHistoryEventHaiku as a JSON
// array of the listener's arguments (WebExtensionContextUIHaiku.cpp).
bool dispatchSummitUIEventHaiku(WebExtensionContextProxy& context, WebExtensionEventListenerType type, const String& json)
{
    WebExtensionAPIEvent* (*select)(WebExtensionAPINamespace&, WebExtensionEventListenerType) = nullptr;
    switch (type) {
    case WebExtensionEventListenerType::OmniboxOnInputStartedHaiku:
    case WebExtensionEventListenerType::OmniboxOnInputChangedHaiku:
    case WebExtensionEventListenerType::OmniboxOnInputEnteredHaiku:
    case WebExtensionEventListenerType::OmniboxOnInputCancelledHaiku:
    case WebExtensionEventListenerType::OmniboxOnDeleteSuggestionHaiku:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType type) { return object.omnibox().eventIfCreated(type); };
        break;
    case WebExtensionEventListenerType::ThemeOnUpdatedHaiku:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType) { return object.theme().onUpdatedIfCreated(); };
        break;
    case WebExtensionEventListenerType::ActionOnUserSettingsChangedHaiku:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType) { return &object.action().onUserSettingsChanged(); };
        break;
    case WebExtensionEventListenerType::SidePanelOnOpenedHaiku:
    case WebExtensionEventListenerType::SidePanelOnClosedHaiku:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType type) {
            return object.sidePanel().eventIfCreated(type == WebExtensionEventListenerType::SidePanelOnOpenedHaiku);
        };
        break;
    case WebExtensionEventListenerType::NotificationsOnPermissionLevelChangedHaiku:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType) { return &object.notificationsHaiku().onPermissionLevelChanged(); };
        break;
    case WebExtensionEventListenerType::NotificationsOnShown:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType) { return &object.notificationsHaiku().onShown(); };
        break;
    case WebExtensionEventListenerType::NotificationsOnClosed:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType) { return &object.notificationsHaiku().onClosed(); };
        break;
    case WebExtensionEventListenerType::NotificationsOnShowSettingsHaiku:
        select = [](WebExtensionAPINamespace& object, WebExtensionEventListenerType) { return &object.notificationsHaiku().onShowSettings(); };
        break;
    default:
        return false;
    }
    RefPtr value = JSON::Value::parseJSON(json);
    RefPtr array = value ? value->asArray() : nullptr;
    if (!array || array->length() > 3)
        return true;
    Vector<String> arguments;
    for (Ref argument : *array)
        arguments.append(argument->toJSONString());
    context.enumerateNamespaceObjects([&](auto& namespaceObject) {
        if (type == WebExtensionEventListenerType::OmniboxOnInputChangedHaiku) {
            auto text = array->length() > 0 ? array->get(0)->asString() : String();
            auto request = array->length() > 1 ? array->get(1)->asDouble().value_or(0) : 0;
            namespaceObject.omnibox().dispatchInputChanged(text.isNull() ? emptyString() : text, static_cast<uint64_t>(request));
            return;
        }
        if (auto* event = select(namespaceObject, type))
            event->invokeListenersWithJSONArguments(arguments);
    });
    return true;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
