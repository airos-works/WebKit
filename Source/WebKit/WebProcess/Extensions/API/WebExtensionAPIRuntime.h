/*
 * Copyright (C) 2022 Apple Inc. All rights reserved.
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

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionAPIRuntime.h"
#include "JSWebExtensionAPIWebPageRuntime.h"
#include "Protected.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>
#include "WebPageProxyIdentifier.h"

namespace WebKit {

class WebExtensionAPIPort;
class WebExtensionAPIRuntime;

class WebExtensionAPIRuntimeBase : public JSWebExtensionWrappable {
public:
    void markLastErrorAccessed() { m_lastErrorAccessed = true; }
    JSValueRef reportError(const String& errorMessage, JSGlobalContextRef, NOESCAPE const Function<void()>& = nullptr);
    JSValueRef reportError(const String& errorMessage, WebExtensionCallbackHandler&);
#if USE(SUMMIT_EXTENSIONS)
    // extension.lastError, the same as runtime.lastError.
    JSValueRef lastErrorValue()
    {
        m_lastErrorAccessed = true;
        return m_lastError.get();
    }
#endif

    JSValueRef messageSerialization(JSContextRef);

private:
    friend class WebExtensionAPIRuntime;
    friend class WebExtensionAPIWebPageRuntime;

    bool m_lastErrorAccessed = false;

    Protected<JSValueRef> m_lastError;
};

class WebExtensionAPIRuntime : public WebExtensionAPIObject, public WebExtensionAPIRuntimeBase {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIRuntime, runtime, runtime);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumRequestUpdateCheckStatus();
    RefPtr<JSON::Object> enumPlatformNaclArch();
    RefPtr<JSON::Object> enumOnLoadedReason();
    RefPtr<JSON::Object> enumOnPerformanceWarningCategory();
    RefPtr<JSON::Object> enumOnPerformanceWarningSeverity();
#endif
    WebExtensionAPIRuntime& runtime() final { return *this; }

    bool isPropertyAllowed(const ASCIILiteral& propertyName, WebPage*);

    URL getURL(const String& resourcePath, String& outExceptionString);
    RefPtr<JSON::Object> getManifest();
    String getVersion();
    void getPlatformInfo(Ref<WebExtensionCallbackHandler>&&);
#if USE(SUMMIT_EXTENSIONS)
    void getBrowserInfo(Ref<WebExtensionCallbackHandler>&&);
    void requestUpdateCheck(Ref<WebExtensionCallbackHandler>&&);
    void getContexts(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    WebExtensionAPIEvent& onSuspend() LIFETIME_BOUND;
    WebExtensionAPIEvent& onSuspendCanceled() LIFETIME_BOUND;
    WebExtensionAPIEvent& onUpdateAvailable() LIFETIME_BOUND;
    // Events of Chrome's and Firefox's that Summit never fires (#390).
    WebExtensionAPIEvent& onRestartRequired() LIFETIME_BOUND;
    WebExtensionAPIEvent& onBrowserUpdateAvailable() LIFETIME_BOUND;
    WebExtensionAPIEvent& onConnectNative() LIFETIME_BOUND;
    WebExtensionAPIEvent& onEnabled() LIFETIME_BOUND;
    WebExtensionAPIEvent& onExtensionLoaded() LIFETIME_BOUND;
    WebExtensionAPIEvent& onPerformanceWarning() LIFETIME_BOUND;
    // Chrome's kiosk-mode and FileSystem functions: they answer with an error.
    void restart();
    void restartAfterDelay(double seconds, Ref<WebExtensionCallbackHandler>&&);
    void getPackageDirectoryEntry(Ref<WebExtensionCallbackHandler>&&);
#endif
    void getBackgroundPage(Ref<WebExtensionCallbackHandler>&&);
    double getFrameId(JSContextRef, JSValueRef);
    String getDocumentId(JSContextRef, JSValueRef, String& outExceptionString);

    void setUninstallURL(const URL&, Ref<WebExtensionCallbackHandler>&&);

    void openOptionsPage(Ref<WebExtensionCallbackHandler>&&);
    void reload();

    NODELETE String runtimeIdentifier();

#if USE(SUMMIT_EXTENSIONS)
    RefPtr<JSON::Object> onRestartRequiredReasons();
    RefPtr<JSON::Object> contextTypes();
#endif

    NODELETE JSValueRef lastError();

    JSValueRef onInstalledReason(JSContextRef);
    JSValueRef platformArch(JSContextRef);
    JSValueRef platformOS(JSContextRef);

    void sendMessage(WebPageProxyIdentifier, WebFrame&, JSContextRef, const String& extensionID, JSValueRef message, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    RefPtr<WebExtensionAPIPort> connect(WebPageProxyIdentifier, WebFrame&, JSContextRef, const String& extensionID, RefPtr<JSON::Value> options, String& outExceptionString);

    void sendNativeMessage(WebFrame&, const String& applicationID, const String& messageJSON, Ref<WebExtensionCallbackHandler>&&);
    RefPtr<WebExtensionAPIPort> connectNative(WebPageProxyIdentifier, JSContextRef, const String& applicationID);

    WebExtensionAPIEvent& onConnect() LIFETIME_BOUND;
    WebExtensionAPIEvent& onInstalled() LIFETIME_BOUND;
    WebExtensionAPIEvent& onMessage() LIFETIME_BOUND;
    WebExtensionAPIEvent& onStartup() LIFETIME_BOUND;
    WebExtensionAPIEvent& onConnectExternal() LIFETIME_BOUND;
    WebExtensionAPIEvent& onMessageExternal() LIFETIME_BOUND;
#if USE(SUMMIT_EXTENSIONS)
    WebExtensionAPIEvent& onUserScriptMessage() LIFETIME_BOUND;
    WebExtensionAPIEvent& onUserScriptConnect() LIFETIME_BOUND;
#endif

private:
    friend class WebExtensionAPIWebPageRuntime;

    static bool parseConnectOptions(RefPtr<JSON::Value>, std::optional<String>& name, bool& usesStructuredClone, const String& sourceKey, String& outExceptionString);
    static bool parseMessageSerialization(RefPtr<JSON::Value>, bool& usesStructuredClone, const String& sourceKey, String& outExceptionString);

    RefPtr<WebExtensionAPIEvent> m_onConnect;
    RefPtr<WebExtensionAPIEvent> m_onInstalled;
    RefPtr<WebExtensionAPIEvent> m_onMessage;
    RefPtr<WebExtensionAPIEvent> m_onStartup;
#if USE(SUMMIT_EXTENSIONS)
    RefPtr<WebExtensionAPIEvent> m_onSuspend;
    RefPtr<WebExtensionAPIEvent> m_onSuspendCanceled;
    RefPtr<WebExtensionAPIEvent> m_onUpdateAvailable;
    RefPtr<WebExtensionAPIEvent> m_onRestartRequired;
    RefPtr<WebExtensionAPIEvent> m_onBrowserUpdateAvailable;
    RefPtr<WebExtensionAPIEvent> m_onConnectNative;
    RefPtr<WebExtensionAPIEvent> m_onEnabled;
    RefPtr<WebExtensionAPIEvent> m_onExtensionLoaded;
    RefPtr<WebExtensionAPIEvent> m_onPerformanceWarning;
#endif
    RefPtr<WebExtensionAPIEvent> m_onConnectExternal;
    RefPtr<WebExtensionAPIEvent> m_onMessageExternal;
#if USE(SUMMIT_EXTENSIONS)
    RefPtr<WebExtensionAPIEvent> m_onUserScriptMessage;
    RefPtr<WebExtensionAPIEvent> m_onUserScriptConnect;
#endif
};

class WebExtensionAPIWebPageRuntime : public WebExtensionAPIObject, public WebExtensionAPIRuntimeBase {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIWebPageRuntime, webPageRuntime, webPageRuntime);

public:
    WebExtensionAPIWebPageRuntime& runtime() final { return *this; }

    void sendMessage(WebPage&, WebFrame&, JSContextRef, const String& extensionID, JSValueRef message, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    RefPtr<WebExtensionAPIPort> connect(WebPage&, WebFrame&, JSContextRef, const String& extensionID, RefPtr<JSON::Value> options, String& outExceptionString);
#if USE(SUMMIT_EXTENSIONS)
    JSValueRef lastError();
#endif
};

JSValueRef toWebAPI(JSContextRef, const WebExtensionMessageSenderParameters&);

// Whether a runtime message or connect event from the sender should not be delivered to listeners in this frame.
bool shouldSkipFrameForRuntimeEvent(const WebExtensionMessageSenderParameters&, const WebFrame&);

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIRuntime, runtime);
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIWebPageRuntime, webPageRuntime);

#endif // ENABLE(WK_WEB_EXTENSIONS)
