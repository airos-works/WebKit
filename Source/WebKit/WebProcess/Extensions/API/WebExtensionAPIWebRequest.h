/*
 * Copyright (C) 2024 Apple Inc. All rights reserved.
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

#include "JSWebExtensionAPIWebRequest.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>
#include "WebExtensionAPIWebRequestEvent.h"

namespace WebKit {

class WebPage;

class WebExtensionAPIWebRequest : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIWebRequest, webRequest, webRequest);

public:
#if PLATFORM(COCOA)
    NODELETE NSDictionary *resourceType();
#endif
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumIgnoredActionType();
    double constantMaxHandlerBehaviorChangedCallsPer10Minutes() const;
#endif
    WebExtensionAPIWebRequestEvent& onBeforeRequest() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onBeforeSendHeaders() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onSendHeaders() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onHeadersReceived() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onAuthRequired() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onBeforeRedirect() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onResponseStarted() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onCompleted() LIFETIME_BOUND;
    WebExtensionAPIWebRequestEvent& onErrorOccurred() LIFETIME_BOUND;
    RefPtr<JSON::Object> onBeforeRequestOptions();
    RefPtr<JSON::Object> onBeforeSendHeadersOptions();
    RefPtr<JSON::Object> onSendHeadersOptions();
    RefPtr<JSON::Object> onHeadersReceivedOptions();
    RefPtr<JSON::Object> onAuthRequiredOptions();
    RefPtr<JSON::Object> onResponseStartedOptions();
    RefPtr<JSON::Object> onBeforeRedirectOptions();
    RefPtr<JSON::Object> onCompletedOptions();
    RefPtr<JSON::Object> onErrorOccurredOptions();
    RefPtr<JSON::Object> resourceTypes();

#if USE(SUMMIT_EXTENSIONS)
    // Listeners are consulted for every request, so there is no cached decision to discard.
    void handlerBehaviorChanged(Ref<WebExtensionCallbackHandler>&& callback) { callback->call(); }
    // Firefox's StreamFilter and security info (WebExtensionAPIWebRequestStreamFilterHaiku.cpp, #383).
    JSValueRef filterResponseData(WebCore::FrameIdentifier, JSContextRef, const String& requestId, String& outExceptionString);
    void getSecurityInfo(const String& requestId, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    // From the network process (NetworkProcessConnection::streamFilterEventHaiku).
    static void dispatchStreamFilterEventHaiku(uint64_t filterIdentifier, uint8_t event, std::span<const uint8_t>, const String& error);
#endif

private:
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onBeforeRequestEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onBeforeSendHeadersEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onSendHeadersEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onHeadersReceivedEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onAuthRequiredEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onBeforeRedirectEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onResponseStartedEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onCompletedEvent;
    const RefPtr<WebExtensionAPIWebRequestEvent> m_onErrorOccurredEvent;

};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIWebRequest, webRequest);

#endif // ENABLE(WK_WEB_EXTENSIONS)
