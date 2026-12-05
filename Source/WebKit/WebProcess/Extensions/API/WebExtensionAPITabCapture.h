/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPITabCapture.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.tabCapture.
class WebExtensionAPITabCapture : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPITabCapture, tabCapture, tabCapture);

public:
    void capture(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getCapturedTabs(Ref<WebExtensionCallbackHandler>&&);
    void getMediaStreamId(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    RefPtr<JSON::Object> tabCaptureStates();
    WebExtensionAPIEvent& onStatusChanged();

private:
    RefPtr<WebExtensionAPIEvent> m_onStatusChanged;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPITabCapture, tabCapture);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
