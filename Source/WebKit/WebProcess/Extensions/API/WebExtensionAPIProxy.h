/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPIProxy.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIPrivacySetting.h"

namespace WebKit {
class WebExtensionAPIProxy final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIProxy, proxy, proxy);
public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumMode();
    RefPtr<JSON::Object> enumScheme();
#endif
    WebExtensionAPIPrivacySetting& settings();
    WebExtensionAPIEvent& onProxyError();
    WebExtensionAPIEvent& onError();
    void dispatchChanged(const String& detailsJSON);
private:
    RefPtr<WebExtensionAPIPrivacySetting> m_settings;
    RefPtr<WebExtensionAPIEvent> m_onProxyError;
    RefPtr<WebExtensionAPIEvent> m_onError;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIProxy, proxy);
#endif
