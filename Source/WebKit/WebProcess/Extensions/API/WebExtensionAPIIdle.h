/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPIIdle.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>
#include <wtf/CompletionHandler.h>
#include <wtf/RunLoop.h>

namespace WebKit {
class WebExtensionAPIIdle final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIIdle, idle, idle);
public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumIdleState();
#endif
    void queryState(double detectionIntervalInSeconds, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setDetectionInterval(double intervalInSeconds, String& outExceptionString);
    WebExtensionAPIEvent& onStateChanged();
private:
    void queryStateForInterval(Seconds, CompletionHandler<void(String&&)>&&);
    RefPtr<WebExtensionAPIEvent> m_onStateChanged;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIIdle, idle);
#endif
