/*
 * Copyright (C) 2022 Apple Inc. All rights reserved.
 * Copyright (C) 2026 Igalia S.L. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebExtensionAPIRuntime.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionMessageReplyMarkers.h"
#include "WebExtensionUserScriptWorld.h"
#include <WebCore/JSDOMGlobalObject.h>
#endif


#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionMessageReply.h"
#include "JSWebExtensionTabParameters.h"
#include "Logging.h"
#include "MessageSenderInlines.h"
#include "WebExtensionAPIKeys.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionAPIPort.h"
#include "WebExtensionConstants.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionControllerProxy.h"
#include "WebExtensionMessage.h"
#include "WebExtensionMessageSenderParameters.h"
#include "WebExtensionMessageTargetParameters.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPackageFamilyHaiku.h"
#endif
#include "WebExtensionUtilities.h"
#include "WebFrame.h"
#include "WebPage.h"
#include "WebProcess.h"
#include <WebCore/LocalFrameInlines.h>
#include <WebCore/SecurityOrigin.h>
#include <WebCore/Page.h>
#include <WebCore/ServiceWorkerThread.h>
#include <wtf/Box.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

#if USE(SUMMIT_EXTENSIONS)
// The worldId of the USER_SCRIPT world the caller runs in, if it does.
static std::optional<String> userScriptWorldIdentifierHaiku(JSContextRef context)
{
    auto* globalObject = context ? dynamicDowncast<WebCore::JSDOMGlobalObject>(toJS(context)) : nullptr;
    if (!globalObject)
        return std::nullopt;
    auto name = parseWebExtensionUserScriptWorldName(globalObject->world().name());
    if (!name)
        return std::nullopt;
    return name->worldIdentifier;
}
#endif

JSValueRef toWebAPI(JSContextRef context, const WebExtensionMessageSenderParameters& parameters)
{
    Protected<JSObjectRef> result(JSContextGetGlobalContext(context), JSObjectMake(context, nullptr, nullptr));

    if (parameters.extensionUniqueIdentifier)
        JSObjectSetProperty(context, result.get(), toJSString("id"_s).get(), toJSValueRef(context, parameters.extensionUniqueIdentifier.value()), 0, nullptr);

    if (parameters.tabParameters)
        JSObjectSetProperty(context, result.get(), toJSString("tab"_s).get(), toWebAPI(context, parameters.tabParameters.value()), 0, nullptr);

    // The frame identifier is only included when tab is included.
    if (parameters.frameIdentifier && parameters.tabParameters)
        JSObjectSetProperty(context, result.get(), toJSString("frameId"_s).get(), JSValueMakeNumber(context, toWebAPI(parameters.frameIdentifier.value())), 0, nullptr);

    if (parameters.url.isValid()) {
        JSObjectSetProperty(context, result.get(), toJSString("url"_s).get(), toJSValueRef(context, parameters.url.string()), 0, nullptr);
        // Extension pages have hierarchical URLs, but their scheme may be opaque to SecurityOrigin
        // in the receiving process. Report "scheme://host" as Chrome and Firefox do; extensions
        // compare it with runtime.getURL("") to recognize their own pages (uBlock Origin does).
        Ref origin = WebCore::SecurityOrigin::create(parameters.url);
        auto originString = origin->isOpaque() && !parameters.url.host().isEmpty()
            ? makeString(parameters.url.protocol(), "://"_s, parameters.url.hostAndPort())
            : origin->toString();
        JSObjectSetProperty(context, result.get(), toJSString("origin"_s).get(), toJSValueRef(context, originString), 0, nullptr);
    }

    if (parameters.documentIdentifier) {
        JSObjectSetProperty(context, result.get(), toJSString("documentId"_s).get(), toJSValueRef(context, parameters.documentIdentifier->toString()), 0, nullptr);
#if USE(SUMMIT_EXTENSIONS)
        // Chrome's documentLifecycle: a sending document is an active one.
        JSObjectSetProperty(context, result.get(), toJSString("documentLifecycle"_s).get(), toJSValueRef(context, "active"_s), 0, nullptr);
#endif
    }

#if USE(SUMMIT_EXTENSIONS)
    if (parameters.userScriptWorldIdentifier)
        JSObjectSetProperty(context, result.get(), toJSString("userScriptWorldId"_s).get(), toJSValueRef(context, *parameters.userScriptWorldIdentifier), 0, nullptr);
#endif

    return result.get();
}

static inline JSValueRef makeErrorValue(JSGlobalContextRef contextRef, const String& errorMessage)
{
    auto argument = JSValueMakeString(contextRef, toJSString(errorMessage).get());
    return JSObjectMakeError(contextRef, 1, &argument, 0);
}

bool shouldSkipFrameForRuntimeEvent(const WebExtensionMessageSenderParameters& senderParameters, const WebFrame& frame)
{
    RefPtr page = frame.page();
    if (!page || senderParameters.pageProxyIdentifier != page->webPageProxyIdentifier())
        return false;

    // Extension senders never send to listeners in their own page.
    // A web page sender can share its page with extension frames (e.g. an iframe in an offscreen document),
    // so only skip the sender's own frame.
    if (senderParameters.contentWorldType != WebExtensionContentWorldType::WebPage || !senderParameters.frameIdentifier)
        return true;

    return matchesFrame(*senderParameters.frameIdentifier, frame);
}

JSValueRef WebExtensionAPIRuntimeBase::reportError(const String& errorMessage, JSGlobalContextRef contextRef, NOESCAPE const Function<void()>& handler)
{
    ASSERT(!errorMessage.isEmpty());
    ASSERT(contextRef);

    RELEASE_LOG_ERROR(Extensions, "Runtime error reported: %" PUBLIC_LOG_STRING, makeUTF8CString(errorMessage));

    auto result = Protected(contextRef, makeErrorValue(contextRef, errorMessage));

    m_lastErrorAccessed = false;
    m_lastError = result;

    String consoleErrorMessage = errorMessage;
    if (handler) {
        consoleErrorMessage = makeString("Unchecked runtime.lastError: "_s, errorMessage);
        handler();
    }

    if (!m_lastErrorAccessed) {
        // Log the error to the console if it wasn't checked in the callback.
        auto consoleString = toJSString("console"_s);
        auto errorString = toJSString("error"_s);
        JSObjectRef globalObject = JSContextGetGlobalObject(contextRef);
        JSObjectRef consoleObject = JSValueToObject(contextRef, JSObjectGetProperty(contextRef, globalObject, consoleString.get(), nullptr), nullptr);
        if (consoleObject) {
            JSValueRef consoleErrorFunction = JSObjectGetProperty(contextRef, consoleObject, errorString.get(), nullptr);

            callObjectWithArguments<1>(consoleErrorFunction, contextRef, { makeErrorValue(contextRef, consoleErrorMessage) });

            if (handler)
                RELEASE_LOG_DEBUG(Extensions, "Unchecked runtime.lastError");
        }
    }

    m_lastErrorAccessed = false;
    m_lastError = Protected<JSValueRef>();

    return result.get();
}

JSValueRef WebExtensionAPIRuntimeBase::reportError(const String& errorMessage, WebExtensionCallbackHandler& callback)
{
    return reportError(errorMessage, callback.globalContext(), [&]() {
        callback.call();
    });
}

bool WebExtensionAPIRuntime::parseConnectOptions(RefPtr<JSON::Value> options, std::optional<String>& name, bool& usesStructuredClone, const String& sourceKey, String& outExceptionString)
{
    if (!options)
        return true;

    if (!validateDictionary(options, sourceKey, { }, {
        { nameKey, JSON::Value::Type::String },
        { serializationKey, JSON::Value::Type::String }
    }, outExceptionString))
        return false;

    auto runtimeObject = options->asObject();
    if (!runtimeObject)
        return false;

    auto nameString = runtimeObject->getString(nameKey);
    if (!nameString.isEmpty())
        name = nameString;

    return parseMessageSerializationOption(runtimeObject->getString(serializationKey), makeString(sourceKey, ".serialization"_s), usesStructuredClone, outExceptionString);
}

bool WebExtensionAPIRuntime::parseMessageSerialization(RefPtr<JSON::Value> options, bool& usesStructuredClone, const String& sourceKey, String& outExceptionString)
{
    if (!options)
        return true;

    if (!validateDictionary(options, sourceKey, { }, {
        { serializationKey, JSON::Value::Type::String }
    }, outExceptionString))
        return false;

    auto runtimeObject = options->asObject();
    if (!runtimeObject)
        return true;

    return parseMessageSerializationOption(runtimeObject->getString(serializationKey), makeString(sourceKey, ".serialization"_s), usesStructuredClone, outExceptionString);
}

bool WebExtensionAPIRuntime::isPropertyAllowed(const ASCIILiteral& name, WebPage*)
{
    Ref extensionContext = this->extensionContext();
    if (extensionContext->isUnsupportedAPI(propertyPath(), name)) [[unlikely]]
        return false;

    if (name == "connectNative"_s || name == "sendNativeMessage"_s)
        return extensionContext->hasPermission("nativeMessaging"_s);

#if USE(SUMMIT_EXTENSIONS)
    // Only Firefox has getBrowserInfo(); Chrome packages that find it take it
    // for Firefox (as the Firefox-only content helpers, #382).
    if (name == "getBrowserInfo"_s)
        return webExtensionPackageFamily(extensionContext->uniqueIdentifier()) != WebExtensionPackageFamily::Chrome;
#endif

    ASSERT_NOT_REACHED();
    return false;
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::getManifest()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/getManifest

    return protect(extensionContext())->manifest();
}

URL WebExtensionAPIRuntime::getURL(const String& resourcePath, String& outExceptionString)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/getURL

    return URL { extensionContext().baseURL(), resourcePath };
}

String WebExtensionAPIRuntime::getVersion()
{
    RefPtr manifest = protect(extensionContext())->manifest();
    return manifest ? manifest->getString(versionKey) : nullString();
}

#if USE(SUMMIT_EXTENSIONS)
// Chrome enum objects map UPPER_CASE names to the string values the API uses.
static RefPtr<JSON::Object> enumObject(std::initializer_list<std::pair<ASCIILiteral, ASCIILiteral>> members)
{
    Ref object = JSON::Object::create();
    for (auto& [name, value] : members)
        object->setString(name, value);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::onRestartRequiredReasons()
{
    return enumObject({ { "APP_UPDATE"_s, "app_update"_s }, { "OS_UPDATE"_s, "os_update"_s }, { "PERIODIC"_s, "periodic"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::contextTypes()
{
    // The values exist even though runtime.getContexts() does not; callers test for that function.
    return enumObject({ { "TAB"_s, "TAB"_s }, { "POPUP"_s, "POPUP"_s }, { "BACKGROUND"_s, "BACKGROUND"_s }, { "OFFSCREEN_DOCUMENT"_s, "OFFSCREEN_DOCUMENT"_s }, { "SIDE_PANEL"_s, "SIDE_PANEL"_s }, { "DEVELOPER_TOOLS"_s, "DEVELOPER_TOOLS"_s } });
}
#endif

String WebExtensionAPIRuntime::runtimeIdentifier()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/id

    return extensionContext().uniqueIdentifier();
}

#if USE(SUMMIT_EXTENSIONS)
void WebExtensionAPIRuntime::getBrowserInfo(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/getBrowserInfo
    // Only Firefox defines this function, and its callers gate Gecko features on the result.
    // Report the Gecko release whose WebExtensions behavior this implementation follows.
    // The version is the one in the user agent of the package's pages
    // (WebExtensionContextBackgroundHaiku.cpp); both come from WebExtensionPackageFamilyHaiku.h.
    Ref info = JSON::Object::create();
    info->setString("name"_s, "Firefox"_s);
    info->setString("vendor"_s, "Mozilla"_s);
    info->setString("version"_s, webExtensionFirefoxVersion);
    info->setString("buildID"_s, webExtensionFirefoxBuildID);
    callback->call(JSValueMakeFromJSONString(callback->globalContext(), toJSString(info->toJSONString()).get()));
}

void WebExtensionAPIRuntime::getContexts(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/runtime#method-getContexts
    // Answered in the UI process (WebExtensionContext::runtimeGetContextsHaiku), which
    // knows every page of the extension; it travels as the Haiku port's browser-answered calls do.
    RefPtr object = filter ? filter->asObject() : nullptr;
    if (filter && filter->type() != JSON::Value::Type::Null && !object) {
        exception = toErrorString(nullString(), "filter"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = object ? object.releaseNonNull() : JSON::Object::create();
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("runtime.getContexts"_s, arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
            callback->call(value.get());
        }, extensionContext().identifier());
}

void WebExtensionAPIRuntime::requestUpdateCheck(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/runtime#method-requestUpdateCheck
    // The browser's extension updater looks (Chrome Web Store or Firefox
    // Add-ons): {status, version?}. A version it finds is downloaded and
    // installed as its updates are, after runtime.onUpdateAvailable. Where
    // the browser cannot look (no store, a port without the command), no_update.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("runtime.requestUpdateCheck"_s, "{}"_s),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
            RefPtr object = value ? value->asObject() : nullptr;
            auto json = object && !object->getString("status"_s).isEmpty() ? object->toJSONString() : String { "{\"status\":\"no_update\"}"_s };
            auto context = callback->globalContext();
            Protected<JSValueRef> answer(context, JSValueMakeFromJSONString(context, toJSString(json).get()));
            callback->call(answer.get());
        }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onRestartRequired()
{
    if (!m_onRestartRequired)
        m_onRestartRequired = WebExtensionAPIEvent::createUnfired(*this, "onRestartRequired"_s);
    return *m_onRestartRequired;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onBrowserUpdateAvailable()
{
    if (!m_onBrowserUpdateAvailable)
        m_onBrowserUpdateAvailable = WebExtensionAPIEvent::createUnfired(*this, "onBrowserUpdateAvailable"_s);
    return *m_onBrowserUpdateAvailable;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onConnectNative()
{
    // Chrome's: a native application connecting to the extension (not started by it).
    if (!m_onConnectNative)
        m_onConnectNative = WebExtensionAPIEvent::createUnfired(*this, "onConnectNative"_s);
    return *m_onConnectNative;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onEnabled()
{
    if (!m_onEnabled)
        m_onEnabled = WebExtensionAPIEvent::createUnfired(*this, "onEnabled"_s);
    return *m_onEnabled;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onExtensionLoaded()
{
    if (!m_onExtensionLoaded)
        m_onExtensionLoaded = WebExtensionAPIEvent::createUnfired(*this, "onExtensionLoaded"_s);
    return *m_onExtensionLoaded;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onPerformanceWarning()
{
    if (!m_onPerformanceWarning)
        m_onPerformanceWarning = WebExtensionAPIEvent::createUnfired(*this, "onPerformanceWarning"_s);
    return *m_onPerformanceWarning;
}

void WebExtensionAPIRuntime::restart()
{
    // Chrome restarts ChromeOS kiosk devices only; elsewhere it does nothing.
}

void WebExtensionAPIRuntime::restartAfterDelay(double, Ref<WebExtensionCallbackHandler>&& callback)
{
    callback->reportError("Function available only for ChromeOS kiosk mode."_s);
}

void WebExtensionAPIRuntime::getPackageDirectoryEntry(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Chrome's answer is a FileSystem API DirectoryEntry, which this engine does not have.
    callback->reportError("The package directory is not available: use fetch() with runtime.getURL()."_s);
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onSuspend()
{
    if (!m_onSuspend)
        m_onSuspend = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnSuspend);
    return *m_onSuspend;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onSuspendCanceled()
{
    if (!m_onSuspendCanceled)
        m_onSuspendCanceled = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnSuspendCanceled);
    return *m_onSuspendCanceled;
}

// runtime.onSuspend before an event page is unloaded, and onSuspendCanceled
// when an event came for it after all (WebExtensionContextBackgroundHaiku.cpp).
void WebExtensionContextProxy::dispatchRuntimeSuspendEventHaiku(WebExtensionEventListenerType type, CompletionHandler<void()>&& completionHandler)
{
    if (type == WebExtensionEventListenerType::RuntimeOnSuspend || type == WebExtensionEventListenerType::RuntimeOnSuspendCanceled) {
        enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& runtime = namespaceObject.runtime();
            auto& event = type == WebExtensionEventListenerType::RuntimeOnSuspend ? runtime.onSuspend() : runtime.onSuspendCanceled();
            event.invokeListeners();
        });
    }
    completionHandler();
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onUpdateAvailable()
{
    if (!m_onUpdateAvailable)
        m_onUpdateAvailable = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnUpdateAvailable);
    return *m_onUpdateAvailable;
}
#endif

void WebExtensionAPIRuntime::getPlatformInfo(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/getPlatformInfo

#if PLATFORM(MAC)
    static constexpr auto osValue = macKey;
#elif PLATFORM(IOS_FAMILY)
    static constexpr auto osValue = iosKey;
#elif USE(SUMMIT_EXTENSIONS) && OS(ANDROID)
    // Both browsers say "android" there; extensions choose a mobile layout by it.
    static constexpr auto osValue = "android"_s;
#elif USE(SUMMIT_EXTENSIONS)
    // The API defines a closed set of values. Extensions use it to choose keyboard
    // and path conventions, and "linux" is the closest member of that set
    // (Haiku) or the system itself (Linux).
    static constexpr auto osValue = "linux"_s;
#else
    static constexpr auto osValue = "unknown"_s;
#endif

#if CPU(X86_64)
    static constexpr auto archValue = x86_64Key;
#elif CPU(X86) && USE(SUMMIT_EXTENSIONS)
    static constexpr auto archValue = "x86-32"_s;
#elif CPU(ARM64) && USE(SUMMIT_EXTENSIONS)
    // Chrome's "arm64"; Firefox 140 says "aarch64".
    auto archValue = isFirefoxWebExtensionPackage(extensionContext().uniqueIdentifier()) ? "aarch64"_s : arm64Key;
#elif CPU(ARM64)
    static constexpr auto archValue = arm64Key;
#elif CPU(ARM) && USE(SUMMIT_EXTENSIONS)
    static constexpr auto archValue = "arm"_s;
#elif CPU(RISCV64) && USE(SUMMIT_EXTENSIONS)
    static constexpr auto archValue = "riscv64"_s;
#else
    static constexpr auto archValue = "unknown"_s;
#endif

    auto globalContext = callback->globalContext();
#if USE(SUMMIT_EXTENSIONS)
    // Chrome also names the Native Client architecture (an old one: x86-64,
    // x86-32 or arm; arm64 reports arm there too). Firefox has no nacl_arch.
    if (!isFirefoxWebExtensionPackage(extensionContext().uniqueIdentifier())) {
#if CPU(X86_64)
        static constexpr auto naclArchValue = "x86-64"_s;
#elif CPU(X86)
        static constexpr auto naclArchValue = "x86-32"_s;
#else
        static constexpr auto naclArchValue = "arm"_s;
#endif
        callback->call(fromObject(callback->globalContext(), {
            { "os"_s, Protected(globalContext, JSValueMakeString(globalContext, toJSString(osValue).get())) },
            { "arch"_s, Protected(globalContext, JSValueMakeString(globalContext, toJSString(archValue).get())) },
            { "nacl_arch"_s, Protected(globalContext, JSValueMakeString(globalContext, toJSString(naclArchValue).get())) }
        }));
        return;
    }
#endif
    callback->call(fromObject(callback->globalContext(), {
        { "os"_s, Protected(globalContext, JSValueMakeString(globalContext, toJSString(osValue).get())) },
        { "arch"_s, Protected(globalContext, JSValueMakeString(globalContext, toJSString(archValue).get())) }
    }));
}

void WebExtensionAPIRuntime::getBackgroundPage(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/getBackgroundPage

#if USE(SUMMIT_EXTENSIONS)
    // A service worker is no page: Chrome rejects (MV3), and so does Summit,
    // rather than answering null, which callers then dereference.
    if (RefPtr manifest = extensionContext().manifest()) {
        RefPtr background = manifest->getObject("background"_s);
        if (background && !background->getString("service_worker"_s).isEmpty() && !background->getArray("scripts"_s) && background->getString("page"_s).isEmpty()) {
            callback->reportError("You do not have a background page."_s);
            return;
        }
    }
#endif

    if (auto backgroundPage = extensionContext().backgroundPage()) {
        callback->call(toWindowObject(callback->globalContext(), *backgroundPage));
        return;
    }

    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeGetBackgroundPage(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebCore::PageIdentifier>, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }

        if (!result.value()) {
            callback->call(JSValueMakeNull(callback->globalContext()));
            return;
        }

        RefPtr page = WebProcess::singleton().webPage(result.value().value());
        if (!page) {
            callback->call(JSValueMakeNull(callback->globalContext()));
            return;
        }

        callback->call(toWindowObject(callback->globalContext(), *page));
    }, extensionContext().identifier());
}

double WebExtensionAPIRuntime::getFrameId(JSContextRef context, JSValueRef target)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/getFrameId

    if (!target)
        return WebExtensionFrameConstants::None;

    RefPtr frame = WebFrame::contentFrameForWindowOrFrameElement(context, target);
    if (!frame)
        return WebExtensionFrameConstants::None;

    return toWebAPI(toWebExtensionFrameIdentifier(*frame));
}

String WebExtensionAPIRuntime::getDocumentId(JSContextRef context, JSValueRef target, String& outExceptionString)
{
    // Documentation: https://github.com/w3c/webextensions/blob/main/proposals/runtime_get_document_id.md

    RefPtr frame = target ? WebFrame::contentFrameForWindowOrFrameElement(context, target) : nullptr;
    if (!frame) {
        outExceptionString = toErrorString(nullString(), "target"_s, "is not a valid window or frame element"_s);
        return String();
    }

    auto documentIdentifier = toDocumentIdentifier(*frame);
    if (!documentIdentifier) {
        outExceptionString = toErrorString(nullString(), nullString(), "an unexpected error occurred"_s);
        return String();
    }

    return documentIdentifier.value().toString();
}

void WebExtensionAPIRuntime::setUninstallURL(const URL& url, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/setUninstallURL

#if USE(SUMMIT_EXTENSIONS)
    // The browser keeps it and opens it once the extension is removed
    // (WebExtensionContextAPIManagementHaiku.cpp); an empty one clears it.
    Ref arguments = JSON::Object::create();
    arguments->setString("url"_s, url.isEmpty() ? emptyString() : url.string());
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("runtime.setUninstallURL"_s, arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call();
        }, extensionContext().identifier());
#else
    UNUSED_PARAM(url);
    // FIXME: rdar://58000001 Consider implementing runtime.setUninstallURL(), matching the behavior of other browsers.
    callback->call();
#endif
}

void WebExtensionAPIRuntime::openOptionsPage(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/openOptionsPage

#if PLATFORM(COCOA)
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeOpenOptionsPage(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }

        callback->call();
    }, extensionContext().identifier());
#elif USE(SUMMIT_EXTENSIONS)
    // Focus the options page's tab, or open one (WebExtensionContextUIHaiku.cpp).
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("summit.runtime.openOptionsPage"_s, "{}"_s),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call();
        }, extensionContext().identifier());
#else
    callback->reportError("runtime.openOptionsPage() is not supported"_s);
#endif
}

void WebExtensionAPIRuntime::reload()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/reload

    WebProcess::singleton().send(Messages::WebExtensionContext::RuntimeReload(), extensionContext().identifier());
}

JSValueRef WebExtensionAPIRuntime::lastError()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/lastError

    m_lastErrorAccessed = true;

    return m_lastError.get();
}

JSValueRef WebExtensionAPIRuntime::onInstalledReason(JSContextRef context)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/OnInstalledReason

#if USE(SUMMIT_EXTENSIONS)
    // Chrome's has CHROME_UPDATE and SHARED_MODULE_UPDATE instead of Firefox's BROWSER_UPDATE;
    // runtime.onInstalled reports the reason of the package's browser.
    if (!isFirefoxWebExtensionPackage(extensionContext().uniqueIdentifier())) {
        return makeEnumObject(context, {
            { "INSTALL"_s, installKey },
            { "UPDATE"_s, updateKey },
            { "CHROME_UPDATE"_s, "chrome_update"_s },
            { "SHARED_MODULE_UPDATE"_s, "shared_module_update"_s },
        });
    }
#endif

    return makeEnumObject(context, {
        { "INSTALL"_s, installKey },
        { "UPDATE"_s, updateKey },
        { "BROWSER_UPDATE"_s, browserUpdateKey },
    });
}

JSValueRef WebExtensionAPIRuntime::platformArch(JSContextRef context)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/PlatformArch

#if USE(SUMMIT_EXTENSIONS)
    // Firefox 140 names 64-bit ARM "aarch64" (getPlatformInfo answers so to Firefox packages).
    if (isFirefoxWebExtensionPackage(extensionContext().uniqueIdentifier())) {
        return makeEnumObject(context, {
            { "ARM"_s, "arm"_s },
            { "AARCH64"_s, "aarch64"_s },
            { "X86_32"_s, "x86-32"_s },
            { "X86_64"_s, x86_64Key },
            { "PPC64"_s, "ppc64"_s },
            { "S390X"_s, "s390x"_s },
            { "SPARC64"_s, "sparc64"_s },
            { "RISCV64"_s, "riscv64"_s },
        });
    }

    // Chrome's: https://developer.chrome.com/docs/extensions/reference/api/runtime#type-PlatformArch
    return makeEnumObject(context, {
        { "ARM"_s, "arm"_s },
        { "ARM64"_s, arm64Key },
        { "X86_32"_s, "x86-32"_s },
        { "X86_64"_s, x86_64Key },
        { "MIPS"_s, "mips"_s },
        { "MIPS64"_s, "mips64"_s },
        { "RISCV64"_s, "riscv64"_s },
    });
#else
    return makeEnumObject(context, {
        { "ARM64"_s, arm64Key },
        { "X86_64"_s, x86_64Key },
    });
#endif
}

JSValueRef WebExtensionAPIRuntime::platformOS(JSContextRef context)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/PlatformOs

#if USE(SUMMIT_EXTENSIONS)
    // Chrome's and Firefox's values; getPlatformInfo answers "linux" or "android".
    return makeEnumObject(context, {
        { "MAC"_s, macKey },
        { "WIN"_s, "win"_s },
        { "ANDROID"_s, "android"_s },
        { "CROS"_s, "cros"_s },
        { "LINUX"_s, "linux"_s },
        { "OPENBSD"_s, "openbsd"_s },
        { "FUCHSIA"_s, "fuchsia"_s },
    });
#else
    return makeEnumObject(context, {
        { "MAC"_s, macKey },
        { "IOS"_s, iosKey },
    });
#endif
}

JSValueRef WebExtensionAPIRuntimeBase::messageSerialization(JSContextRef context)
{
    // Documentation: https://github.com/w3c/webextensions/issues/931

    return makeEnumObject(context, {
        { "JSON"_s, messageSerializationJSON },
        { "STRUCTURED_CLONE"_s, apiMessageSerializationStructuredClone },
    });
}

void WebExtensionAPIRuntime::sendMessage(WebPageProxyIdentifier webPageProxyIdentifier, WebFrame& frame, JSContextRef context, const String& extensionID, JSValueRef serializableMessage, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/sendMessage

    bool usesStructuredClone = usesStructuredCloneMessageSerialization();
    if (!parseMessageSerialization(options, usesStructuredClone, "options"_s, outExceptionString))
        return;

    auto message = serializeMessage(context, serializableMessage, usesStructuredClone, outExceptionString);
    if (!message)
        return;

    if (message->length() > webExtensionMaxMessageLength) {
        outExceptionString = toErrorString(nullString(), "message"_s, "it exceeded the maximum allowed length"_s);
        return;
    }

    auto documentIdentifier = toDocumentIdentifier(frame);
    if (!documentIdentifier) {
        outExceptionString = toErrorString(nullString(), nullString(), "an unexpected error occured"_s);
        return;
    }

    WebExtensionMessageSenderParameters senderParameters {
        extensionContext().uniqueIdentifier(),
        std::nullopt, // tabParameters
        toWebExtensionFrameIdentifier(frame),
        webPageProxyIdentifier,
        contentWorldType(),
        frame.url(),
        documentIdentifier.value(),
        std::nullopt, // windowIdentifier
        usesStructuredClone,
    };

#if USE(SUMMIT_EXTENSIONS)
    senderParameters.userScriptWorldIdentifier = userScriptWorldIdentifierHaiku(callback->globalContext());
#endif

    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    // The message keeps any Blob it references alive, so hold it until the receiver replies.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeSendMessage(extensionID, *message, senderParameters, userGesture), [protectedThis = Ref { *this }, callback = WTF::move(callback), message = *message](std::expected<WebExtensionMessage, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }

        callback->call(result->toJSValue(callback->globalContext()));
    }, extensionContext().identifier());
}

RefPtr<WebExtensionAPIPort> WebExtensionAPIRuntime::connect(WebPageProxyIdentifier webPageProxyIdentifier, WebFrame& frame, JSContextRef context, const String& extensionID, RefPtr<JSON::Value> options, String& outExceptionString)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/connect

    auto documentIdentifier = toDocumentIdentifier(frame);
    if (!documentIdentifier) {
        outExceptionString = toErrorString(nullString(), nullString(), "an unexpected error occured"_s);
        return nullptr;
    }

    std::optional<String> name;
    bool usesStructuredClone = usesStructuredCloneMessageSerialization();
    if (!parseConnectOptions(options, name, usesStructuredClone, "options"_s, outExceptionString))
        return nullptr;

    String resolvedName = name.value_or(nullString());

    WebExtensionMessageSenderParameters senderParameters {
        extensionContext().uniqueIdentifier(),
        std::nullopt, // tabParameters
        toWebExtensionFrameIdentifier(frame),
        webPageProxyIdentifier,
        contentWorldType(),
        frame.url(),
        documentIdentifier.value(),
        std::nullopt, // windowIdentifier
        usesStructuredClone,
    };

    auto targetContentWorldType = WebExtensionContentWorldType::Main;
#if USE(SUMMIT_EXTENSIONS)
    senderParameters.userScriptWorldIdentifier = userScriptWorldIdentifierHaiku(context);
    // Another extension: the UI process bridges the port through the Native
    // world to that extension's context.
    if (!extensionID.isEmpty() && extensionID != extensionContext().uniqueIdentifier())
        targetContentWorldType = WebExtensionContentWorldType::Native;
#endif
    Ref port = WebExtensionAPIPort::create(*this, webPageProxyIdentifier, targetContentWorldType, resolvedName);
    port->setUsesStructuredCloneMessageSerialization(usesStructuredClone);

    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeConnect(extensionID, port->channelIdentifier(), resolvedName, senderParameters, userGesture), [=, this, protectedThis = Ref { *this }, globalContext = JSRetainPtr { JSContextGetGlobalContext(context) }](std::expected<void, WebExtensionError>&& result) {
        if (result)
            return;

        port->setError(globalContext.get(), protect(runtime())->reportError(result.error(), globalContext.get()));
        port->fireDisconnectEventIfNeeded();
    }, extensionContext().identifier());

    return port;
}

void WebExtensionAPIRuntime::sendNativeMessage(WebFrame& frame, const String& applicationID, const String& messageJSON, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/sendNativeMessage

#if PLATFORM(COCOA) || USE(SUMMIT_EXTENSIONS)
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeSendNativeMessage(applicationID, messageJSON), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }

        callback->call(fromJSON(callback->globalContext(), JSON::Value::parseJSON(result.value())));
    }, extensionContext().identifier());
#else
    // No native messaging hosts can be registered on this platform yet. Settle the
    // request so that callers can fall back instead of waiting forever.
    UNUSED_PARAM(frame);
    UNUSED_PARAM(messageJSON);
    callback->reportError(makeString("Specified native messaging host '"_s, applicationID, "' not found."_s));
#endif
}

RefPtr<WebExtensionAPIPort> WebExtensionAPIRuntime::connectNative(WebPageProxyIdentifier webPageProxyIdentifier, JSContextRef context, const String& applicationID)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/connectNative

    Ref port = WebExtensionAPIPort::create(*this, webPageProxyIdentifier, WebExtensionContentWorldType::Native, applicationID);

    // On Haiku the UI process accepts the port and then disconnects it with
    // the reason, so onDisconnect listeners observe runtime.lastError.
#if PLATFORM(COCOA) || USE(SUMMIT_EXTENSIONS)
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeConnectNative(applicationID, port->channelIdentifier(), webPageProxyIdentifier), [=, this, protectedThis = Ref { *this }, globalContext = JSRetainPtr { JSContextGetGlobalContext(context) }](std::expected<void, WebExtensionError>&& result) {
        if (result)
            return;

        port->setError(globalContext.get(), protect(runtime())->reportError(result.error(), globalContext.get()));
        port->fireDisconnectEventIfNeeded();
    }, extensionContext().identifier());
#else
    // Disconnect on a later turn, after the caller has attached its onDisconnect listener.
    RunLoop::mainSingleton().dispatch([port, protectedThis = Ref { *this }, applicationID = applicationID.isolatedCopy(), globalContext = JSRetainPtr { JSContextGetGlobalContext(context) }] {
        port->setError(globalContext.get(), protect(protectedThis->runtime())->reportError(makeString("Specified native messaging host '"_s, applicationID, "' not found."_s), globalContext.get()));
        port->disconnect();
    });
#endif

    return port;
}

#if USE(SUMMIT_EXTENSIONS)
// Chrome's runtime.lastError when no extension with that ID takes the page's message.
static constexpr auto webPageMessageNotDeliveredErrorHaiku = "Could not establish connection. Receiving end does not exist."_s;
#endif

#if USE(SUMMIT_EXTENSIONS)
// Chrome gives pages runtime.lastError in a sendMessage callback (claude.ai
// reads it to go on to the next extension ID); without it an error reads as
// an empty answer.
JSValueRef WebExtensionAPIWebPageRuntime::lastError()
{
    m_lastErrorAccessed = true;
    return m_lastError.get();
}
#endif

void WebExtensionAPIWebPageRuntime::sendMessage(WebPage& page, WebFrame& frame, JSContextRef context, const String& extensionID, JSValueRef serializableMessage, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/sendMessage

    // A web page has no manifest, so it sends JSON unless it asks for structured clone.
    bool usesStructuredClone = false;
    if (!WebExtensionAPIRuntime::parseMessageSerialization(options, usesStructuredClone, "options"_s, outExceptionString))
        return;

    auto message = serializeMessage(context, serializableMessage, usesStructuredClone, outExceptionString);
    if (!message)
        return;

    if (message->length() > webExtensionMaxMessageLength) {
        outExceptionString = toErrorString(nullString(), "message"_s, "it exceeded the maximum allowed length"_s);
        return;
    }

    auto documentIdentifier = toDocumentIdentifier(frame);
    if (!documentIdentifier) {
        outExceptionString = toErrorString(nullString(), nullString(), "an unexpected error occured"_s);
        return;
    }

    WebExtensionMessageSenderParameters senderParameters {
        std::nullopt, // unique identifer
        std::nullopt, // tabParameters
        toWebExtensionFrameIdentifier(frame),
        page.webPageProxyIdentifier(),
        WebExtensionContentWorldType::WebPage,
        frame.url(),
        documentIdentifier.value(),
        std::nullopt, // windowIdentifier
        usesStructuredClone,
    };

    RefPtr destinationExtensionContext = page.webExtensionControllerProxy()->extensionContext(extensionID);
    if (!destinationExtensionContext) {
        // Respond after a random delay to prevent the page from easily detecting if extensions are not installed.
        callAfterRandomDelay([callback = WTF::move(callback)]() {
#if USE(SUMMIT_EXTENSIONS)
            // As Chrome answers: sites try several extension IDs in turn and go
            // on at this error (claude.ai's sign-in for Claude in Chrome); an
            // empty answer reads as the first one having accepted.
            callback->reportError(webPageMessageNotDeliveredErrorHaiku);
#else
            callback->call();
#endif
        });

        return;
    }

    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeWebPageSendMessage(extensionID, *message, senderParameters), [protectedThis = Ref { *this }, callback = WTF::move(callback), message = *message](std::expected<WebExtensionMessage, WebExtensionError>&& result) {
        if (!result) {
#if USE(SUMMIT_EXTENSIONS)
            callback->reportError(webPageMessageNotDeliveredErrorHaiku);
#else
            callback->call();
#endif
            return;
        }

        callback->call(result->toJSValue(callback->globalContext()));
    }, destinationExtensionContext->identifier());
}

RefPtr<WebExtensionAPIPort> WebExtensionAPIWebPageRuntime::connect(WebPage& page, WebFrame& frame, JSContextRef context, const String& extensionID, RefPtr<JSON::Value> options, String& outExceptionString)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/connect

    std::optional<String> name;
    bool usesStructuredClone = false;
    if (!WebExtensionAPIRuntime::parseConnectOptions(options, name, usesStructuredClone, "options"_s, outExceptionString))
        return nullptr;

    auto documentIdentifier = toDocumentIdentifier(frame);
    if (!documentIdentifier) {
        outExceptionString = toErrorString(nullString(), nullString(), "an unexpected error occured"_s);
        return nullptr;
    }

    String resolvedName = name.value_or(nullString());

    WebExtensionMessageSenderParameters senderParameters {
        std::nullopt, // unique identifier
        std::nullopt, // tabParameters
        toWebExtensionFrameIdentifier(frame),
        page.webPageProxyIdentifier(),
        WebExtensionContentWorldType::WebPage,
        frame.url(),
        documentIdentifier.value(),
        std::nullopt, // windowIdentifier
        usesStructuredClone,
    };

    RefPtr destinationExtensionContext = page.webExtensionControllerProxy()->extensionContext(extensionID);
    if (!destinationExtensionContext) {
        // Return a port that cant send messages, and disconnect after a random delay to prevent the page from easily detecting if extensions are not installed.
        Ref port = WebExtensionAPIPort::create(*this, resolvedName);

        callAfterRandomDelay([=]() {
#if PLATFORM(COCOA) || USE(SUMMIT_EXTENSIONS)
            port->fireDisconnectEventIfNeeded();
#endif
        });

        return port;
    }

    Ref port = WebExtensionAPIPort::create(contentWorldType(), protect(runtime()), *destinationExtensionContext, page.webPageProxyIdentifier(), WebExtensionContentWorldType::Main, resolvedName);
    port->setUsesStructuredCloneMessageSerialization(usesStructuredClone);

    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeWebPageConnect(extensionID, port->channelIdentifier(), resolvedName, senderParameters), [=, this, protectedThis = Ref { *this }, globalContext = JSRetainPtr { JSContextGetGlobalContext(context) }](std::expected<void, WebExtensionError>&& result) {
        if (result)
            return;

        port->setError(globalContext.get(), protect(runtime())->reportError(result.error(), globalContext.get()));
        port->fireDisconnectEventIfNeeded();
    }, destinationExtensionContext->identifier());

    return port;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onMessage() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/onMessage

    if (!m_onMessage)
        lazyInitialize(m_onMessage, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnMessage));

    return *m_onMessage;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onConnect() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/onConnect

    if (!m_onConnect)
        lazyInitialize(m_onConnect, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnConnect));

    return *m_onConnect;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onInstalled() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/onInstalled

    if (!m_onInstalled)
        lazyInitialize(m_onInstalled, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnInstalled));

    return *m_onInstalled;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onStartup() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/onStartup

    if (!m_onStartup)
        lazyInitialize(m_onStartup, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnStartup));

    return *m_onStartup;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onConnectExternal() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/onConnectExternal

    if (!m_onConnectExternal)
        lazyInitialize(m_onConnectExternal, WebExtensionAPIEvent::create(*this,  WebExtensionEventListenerType::RuntimeOnConnectExternal));

    return *m_onConnectExternal;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onMessageExternal() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime/onMessageExternal

    if (!m_onMessageExternal)
        lazyInitialize(m_onMessageExternal, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnMessageExternal));

    return *m_onMessageExternal;
}

#if USE(SUMMIT_EXTENSIONS)
// Messages and ports from user scripts (USER_SCRIPT worlds configured with
// messaging). They count as runtime.onMessage and onConnect listeners for the
// browser process, which wakes the background for them; the web process picks
// these for a user script's message (sender.userScriptWorldIdentifier).
WebExtensionAPIEvent& WebExtensionAPIRuntime::onUserScriptMessage()
{
    if (!m_onUserScriptMessage)
        lazyInitialize(m_onUserScriptMessage, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnMessage));
    return *m_onUserScriptMessage;
}

WebExtensionAPIEvent& WebExtensionAPIRuntime::onUserScriptConnect()
{
    if (!m_onUserScriptConnect)
        lazyInitialize(m_onUserScriptConnect, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnConnect));
    return *m_onUserScriptConnect;
}
#endif

#if USE(SUMMIT_EXTENSIONS)
// The sender's own document in its own world. A content script and an
// extension page share no world, so a content script's frame still gets
// messages in the extension's world (and an extension page's frame in the
// content script world).
static bool isSenderDocument(WebFrame& frame, const WebExtensionMessageSenderParameters& sender)
{
    if (sender.pageProxyIdentifier != frame.page()->webPageProxyIdentifier())
        return false;
    auto document = toDocumentIdentifier(frame);
    return !document || !sender.documentIdentifier || *document == *sender.documentIdentifier;
}
#endif

bool WebExtensionContextProxy::matchesTarget(WebFrame& frame, const std::optional<WebExtensionMessageTargetParameters>& targetParameters)
{
    if (!targetParameters)
        return true;

    // Skip all pages / frames / documents that don't match the target parameters.
    auto& pageProxyIdentifier = targetParameters.value().pageProxyIdentifier;
    if (pageProxyIdentifier && pageProxyIdentifier != frame.page()->webPageProxyIdentifier())
        return false;

    auto& frameIdentifier = targetParameters.value().frameIdentifier;
    if (frameIdentifier && !matchesFrame(frameIdentifier.value(), frame))
        return false;

    if (auto& documentIdentifier = targetParameters.value().documentIdentifier) {
        auto frameDocumentIdentifier = toDocumentIdentifier(frame);
        if (!frameDocumentIdentifier)
            return false;

        if (documentIdentifier != frameDocumentIdentifier)
            return false;
    }

    return true;
}

#if USE(SUMMIT_EXTENSIONS)
static constexpr unsigned backgroundServiceWorkerActivationMaxPollAttempts = 400;

// Mirrors replyErrorPropertyName in JSWebExtensionMessageReply.cpp: the
// object invokeWebExtensionMessageReplyThenable makes of a rejected promise.
static bool isWebExtensionMessageReplyErrorHaiku(JSContextRef context, JSValueRef reply)
{
    if (!JSValueIsObject(context, reply))
        return false;

    JSObjectRef object = JSValueToObject(context, reply, nullptr);
    if (!object)
        return false;

    JSRetainPtr errorName(Adopt, JSStringCreateWithUTF8CString("\x01summitReplyError"));
    return JSObjectHasProperty(context, object, errorName.get());
}

// The listeners' reply, in the format the sender chose. A rejected promise
// and "no listener replied" keep the JSON form the UI process checks.
static Ref<WebExtensionMessageReply> createRuntimeMessageReplyHaiku(bool useStructuredCloneForReply, CompletionHandler<void(std::optional<WebExtensionMessage>&&)>&& completionHandler)
{
    return WebExtensionMessageReply::create([completionHandler = WTF::move(completionHandler), useStructuredCloneForReply](JSContextRef context, JSValueRef reply) mutable {
        if (context && useStructuredCloneForReply && !isWebExtensionMessageReplyErrorHaiku(context, reply)) {
            JSValueRef exception = nullptr;
            auto message = serializeMessage(context, reply, true, &exception);

            // A reply that can't be serialized or is too large is still a reply, just with no value.
            if (!message || message->length() > webExtensionMaxMessageLength)
                message = WebExtensionMessage { String { emptyString() } };

            completionHandler(WTF::move(message));
            return;
        }

        Ref jsonReply = createWebExtensionMessageReply([completionHandler = WTF::move(completionHandler)](String&& replyJSON) mutable {
            // A missing reply to the completionHandler means no listeners replied.
            if (replyJSON.isNull()) {
                completionHandler(std::nullopt);
                return;
            }

            completionHandler(WebExtensionMessage { WTF::move(replyJSON) });
        });
        jsonReply.get()(context, reply);
    }, nullptr, nullptr);
}

void WebExtensionContextProxy::internalDispatchRuntimeMessageEvent(WebExtensionContentWorldType contentWorldType, const WebExtensionMessage& message, const std::optional<WebExtensionMessageTargetParameters>& targetParameters, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&& completionHandler, bool* hadListener)
{
    if (!hasDOMWrapperWorld(contentWorldType)) {
        // A missing reply to the completionHandler means no listeners replied.
        completionHandler(std::nullopt);
        return;
    }

    auto sourceContentWorldType = senderParameters.contentWorldType;

    // Runtime messages tell the UI process that a listener got the message
    // but none answered (it then resolves undefined rather than reporting
    // that nobody listens). Tabs messages report that with hadListener.
    auto listened = Box<bool>::create(false);
    if (!hadListener) {
        completionHandler = [listened, completionHandler = WTF::move(completionHandler)](std::optional<WebExtensionMessage>&& reply) mutable {
            if (!reply && *listened) {
                completionHandler(WebExtensionMessage { String { webExtensionListenedWithoutReplyMarker } });
                return;
            }
            completionHandler(WTF::move(reply));
        };
    }

    // A reply uses the format the sender chose.
    bool useStructuredCloneForReply = !!message.structuredClone();
    auto callbackAggregator = createRuntimeMessageReplyHaiku(useStructuredCloneForReply, WTF::move(completionHandler));

    bool anyListenerHandledMessage = false;
    enumerateFramesAndNamespaceObjects([&](WebFrame& frame, WebExtensionAPINamespace& namespaceObject) {
        // Every frame but the sender's own document gets it, as in Chrome
        // and Firefox: an extension page in an iframe of the tab a content
        // script runs in, or a background page's own iframe.
        if (isSenderDocument(frame, senderParameters))
            return;

        // Skip all frames that don't match the target parameters.
        if (!matchesTarget(frame, targetParameters))
            return;

        // A message from another extension (runtime.sendMessage(id, ...)) is external too.
        bool external = sourceContentWorldType == WebExtensionContentWorldType::WebPage
            || (senderParameters.extensionUniqueIdentifier && *senderParameters.extensionUniqueIdentifier != uniqueIdentifier());

        WebExtensionAPIEvent::ListenerVector listeners;
        // extension.sendRequest() reaches onRequest and onRequestExternal only.
        if (senderParameters.isExtensionRequest)
            listeners = external ? namespaceObject.extension().onRequestExternal().listeners() : namespaceObject.extension().onRequest().listeners();
        else if (external)
            listeners = protect(namespaceObject.runtime())->onMessageExternal().listeners();
        // A user script's message goes to onUserScriptMessage only.
        else if (senderParameters.userScriptWorldIdentifier)
            listeners = protect(namespaceObject.runtime())->onUserScriptMessage().listeners();
        else
            listeners = protect(namespaceObject.runtime())->onMessage().listeners();

        if (listeners.isEmpty())
            return;

        if (hadListener)
            *hadListener = true;
        *listened = true;

        std::optional<WebCore::UserGestureIndicator> gestureIndicator;
        if (userGesture) {
            RefPtr coreFrame = frame.coreLocalFrame();
            gestureIndicator.emplace(WebCore::IsProcessingUserGesture::Yes, protect(coreFrame ? coreFrame->document() : nullptr));
        }

        for (auto& listener : listeners) {
            auto context = listener->globalContext();
            Protected<JSValueRef> senderInfo(context, toWebAPI(context, senderParameters));
            Protected<JSValueRef> replyFunction(context, createWebExtensionMessageReplyFunction(context, callbackAggregator.copyRef()));
            Protected<JSValueRef> returnValue(context, listener->call(message.toJSValue(context), senderInfo.get(), replyFunction.get()));

            if (JSValueIsBoolean(context, returnValue.get()) && JSValueToBoolean(context, returnValue.get())) {
                anyListenerHandledMessage = true;
                continue;
            }

            if (!isThenable(context, returnValue.get()))
                continue;

            anyListenerHandledMessage = true;

            JSValueRef exception = nullptr;
            invokeWebExtensionMessageReplyThenable(context, returnValue.get(), callbackAggregator.copyRef(), exception);

            if (exception) {
                auto* globalObject = toJS(context);
                JSC::JSLockHolder lock(globalObject->vm());
                WebCore::reportException(globalObject, toJS(globalObject, exception));
            }
        }
    }, toDOMWrapperWorld(contentWorldType));

    if (!anyListenerHandledMessage)
        callbackAggregator.get()(nullptr, nullptr);
}

void WebExtensionContextProxy::dispatchTabsMessageEvent(WebExtensionContentWorldType contentWorldType, const WebExtensionMessage& message, const WebExtensionMessageTargetParameters& targetParameters, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply, bool hadListener)>&& completionHandler)
{
    auto hadListener = Box<bool>::create(false);
    // Frame enumeration is synchronous. The box also survives asynchronous
    // sendResponse/Promise callbacks so delivery and response stay distinct.
    internalDispatchRuntimeMessageEvent(contentWorldType, message, targetParameters, senderParameters, userGesture,
        [hadListener, completionHandler = WTF::move(completionHandler)](std::optional<WebExtensionMessage>&& reply) mutable {
            completionHandler(WTF::move(reply), *hadListener);
        }, hadListener.get());
}

bool WebExtensionContextProxy::isBackgroundServiceWorkerStillActivating()
{
    bool isStillActivating = false;
    m_extensionContentFrames.forEach([&](auto& frame) {
        if (isStillActivating)
            return;

        RefPtr page = frame.page() ? frame.page()->corePage() : nullptr;
        if (!page || !page->isServiceWorkerPage())
            return;

        RefPtr serviceWorkerThread = page->serviceWorkerThread();
        if (serviceWorkerThread && !serviceWorkerThread->hasFinishedFiringActivateEvent())
            isStillActivating = true;
    });

    return isStillActivating;
}

void WebExtensionContextProxy::dispatchRuntimeMessageEventOnceBackgroundServiceWorkerIsActive(WebExtensionContentWorldType contentWorldType, WebExtensionMessage message, std::optional<WebExtensionMessageTargetParameters> targetParameters, WebExtensionMessageSenderParameters senderParameters, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&& completionHandler, unsigned remainingActivationPollAttempts)
{
    if (remainingActivationPollAttempts && isBackgroundServiceWorkerStillActivating()) {
        static constexpr auto backgroundServiceWorkerActivationPollInterval = 5_ms;
        RunLoop::mainSingleton().dispatchAfter(backgroundServiceWorkerActivationPollInterval, [this, protectedThis = Ref { *this }, contentWorldType, message = WTF::move(message), targetParameters = WTF::move(targetParameters), senderParameters = WTF::move(senderParameters), userGesture, completionHandler = WTF::move(completionHandler), remainingActivationPollAttempts] mutable {
            dispatchRuntimeMessageEventOnceBackgroundServiceWorkerIsActive(contentWorldType, WTF::move(message), WTF::move(targetParameters), WTF::move(senderParameters), userGesture, WTF::move(completionHandler), remainingActivationPollAttempts - 1);
        });
        return;
    }

    internalDispatchRuntimeMessageEvent(contentWorldType, message, targetParameters, senderParameters, userGesture, WTF::move(completionHandler));
}
#endif // USE(SUMMIT_EXTENSIONS)

void WebExtensionContextProxy::dispatchRuntimeMessageEvent(WebExtensionContentWorldType contentWorldType, const WebExtensionMessage& message, const std::optional<WebExtensionMessageTargetParameters>& targetParameters, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&& completionHandler)
{
    switch (contentWorldType) {
    case WebExtensionContentWorldType::Main:
#if ENABLE(INSPECTOR_EXTENSIONS)
    case WebExtensionContentWorldType::Inspector:
#endif
#if USE(SUMMIT_EXTENSIONS)
        // Summit's internalDispatchRuntimeMessageEvent delivers at once
        // (tabs messages need hadListener synchronously), so wait here.
        dispatchRuntimeMessageEventOnceBackgroundServiceWorkerIsActive(contentWorldType, message, targetParameters, senderParameters, userGesture, WTF::move(completionHandler), backgroundServiceWorkerActivationMaxPollAttempts);
#else
        internalDispatchRuntimeMessageEvent(contentWorldType, message, targetParameters, senderParameters, userGesture, WTF::move(completionHandler));
#endif
        return;

    case WebExtensionContentWorldType::ContentScript:
#if USE(SUMMIT_EXTENSIONS)
        dispatchRuntimeMessageEventOnceBackgroundServiceWorkerIsActive(contentWorldType, message, targetParameters, senderParameters, userGesture, WTF::move(completionHandler), backgroundServiceWorkerActivationMaxPollAttempts);
#else
        internalDispatchRuntimeMessageEvent(contentWorldType, message, targetParameters, senderParameters, userGesture, WTF::move(completionHandler));
#endif
        return;

    case WebExtensionContentWorldType::Native:
    case WebExtensionContentWorldType::WebPage:
        ASSERT_NOT_REACHED();
        return;
    }
}

void WebExtensionContextProxy::internalDispatchRuntimeConnectEvent(WebExtensionContentWorldType contentWorldType, WebExtensionPortChannelIdentifier channelIdentifier, const String& name, const std::optional<WebExtensionMessageTargetParameters>& targetParameters, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(HashCountedSet<WebPageProxyIdentifier>&&)>&& completionHandler)
{
    if (!hasDOMWrapperWorld(contentWorldType)) {
        completionHandler({ });
        return;
    }

    HashCountedSet<WebPageProxyIdentifier> firedEventCounts;
    auto sourceContentWorldType = senderParameters.contentWorldType;

    enumerateFramesAndNamespaceObjects([&](auto& frame, auto& namespaceObject) {
#if USE(SUMMIT_EXTENSIONS)
        // Every frame but the sender's own document, as for messages.
        if (isSenderDocument(frame, senderParameters))
            return;
#else
        // Don't send the event to any listeners in the sender's page. A web page sender can share its page with
        // extension frames (e.g. an iframe in an offscreen document), so only skip the sender's own frame for those.
        if (shouldSkipFrameForRuntimeEvent(senderParameters, frame))
            return;
#endif

        // Skip all frames that don't match the target parameters.
        if (!matchesTarget(frame, targetParameters))
            return;

        const WebExtensionAPIEvent::ListenerVector listeners = [&] {
            bool external = sourceContentWorldType == WebExtensionContentWorldType::WebPage;
#if USE(SUMMIT_EXTENSIONS)
            // A port from another extension (runtime.connect(id, ...)).
            if (senderParameters.extensionUniqueIdentifier && *senderParameters.extensionUniqueIdentifier != uniqueIdentifier())
                external = true;
            else if (!external && senderParameters.userScriptWorldIdentifier)
                return protect(namespaceObject.runtime())->onUserScriptConnect().listeners();
#endif
            if (external)
                return protect(namespaceObject.runtime())->onConnectExternal().listeners();
            return protect(namespaceObject.runtime())->onConnect().listeners();
        }();

        if (listeners.isEmpty())
            return;

        firedEventCounts.add(frame.page()->webPageProxyIdentifier(), listeners.size());

        std::optional<WebCore::UserGestureIndicator> gestureIndicator;
        if (userGesture) {
            RefPtr coreFrame = frame.coreLocalFrame();
            gestureIndicator.emplace(WebCore::IsProcessingUserGesture::Yes, protect(coreFrame ? coreFrame->document() : nullptr));
        }

        auto globalContext = frame.jsContextForWorld(toDOMWrapperWorld(contentWorldType));
        for (auto& listener : listeners) {
            Ref port = WebExtensionAPIPort::create(namespaceObject, frame.page()->webPageProxyIdentifier(), sourceContentWorldType, channelIdentifier, name, senderParameters);
            listener->call(toJS(globalContext, port.ptr()));
        }
    }, toDOMWrapperWorld(contentWorldType));

    completionHandler(WTF::move(firedEventCounts));
}

void WebExtensionContextProxy::dispatchRuntimeConnectEvent(WebExtensionContentWorldType contentWorldType, WebExtensionPortChannelIdentifier channelIdentifier, const String& name, const std::optional<WebExtensionMessageTargetParameters>& targetParameters, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(HashCountedSet<WebPageProxyIdentifier>&&)>&& completionHandler)
{
    switch (contentWorldType) {
    case WebExtensionContentWorldType::Main:
#if ENABLE(INSPECTOR_EXTENSIONS)
    case WebExtensionContentWorldType::Inspector:
#endif
        internalDispatchRuntimeConnectEvent(contentWorldType, channelIdentifier, name, targetParameters, senderParameters, userGesture, WTF::move(completionHandler));
        return;

    case WebExtensionContentWorldType::ContentScript:
        internalDispatchRuntimeConnectEvent(contentWorldType, channelIdentifier, name, targetParameters, senderParameters, userGesture, WTF::move(completionHandler));
        return;

    case WebExtensionContentWorldType::Native:
    case WebExtensionContentWorldType::WebPage:
        ASSERT_NOT_REACHED();
        return;
    }
}

inline String toWebAPI(WebExtensionContextInstallReason installReason, bool firefoxPackage)
{
    switch (installReason) {
    case WebExtensionContextInstallReason::None:
        ASSERT_NOT_REACHED();
        return nullString();

    case WebExtensionContextInstallReason::ExtensionInstall:
        return installKey;

    case WebExtensionContextInstallReason::ExtensionUpdate:
        return updateKey;

    case WebExtensionContextInstallReason::BrowserUpdate:
        // Chrome's OnInstalledReason.CHROME_UPDATE, Firefox's BROWSER_UPDATE.
        return firefoxPackage ? browserUpdateKey : "chrome_update"_s;
    }

    ASSERT_NOT_REACHED();
    return nullString();
}

void WebExtensionContextProxy::dispatchRuntimeInstalledEvent(WebExtensionContextInstallReason installReason, const String& previousVersion)
{
    Ref<JSON::Object> details = JSON::Object::create();

#if USE(SUMMIT_EXTENSIONS)
    bool firefoxPackage = isFirefoxWebExtensionPackage(uniqueIdentifier());
#else
    bool firefoxPackage = true;
#endif
    details->setString(reasonKey, toWebAPI(installReason, firefoxPackage));

    if (installReason == WebExtensionContextInstallReason::ExtensionUpdate && !previousVersion.isEmpty())
        details->setString(previousVersionKey, previousVersion);

    enumerateNamespaceObjects([&](auto& namespaceObject) {
        protect(protect(namespaceObject.runtime())->onInstalled())->invokeListenersWithJSONArgument(details->toJSONString());
    });
}

void WebExtensionContextProxy::dispatchRuntimeStartupEvent()
{
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        protect(protect(namespaceObject.runtime())->onStartup())->invokeListeners();
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
