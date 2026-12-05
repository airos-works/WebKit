/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIFontSettings.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.fontSettings: the browser's font preferences (the NAMESPACE browser
// command, namespace "fontSettings").
class WebExtensionAPIFontSettings : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIFontSettings, fontSettings, fontSettings);

public:
    void getFont(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setFont(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clearFont(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getDefaultFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setDefaultFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clearDefaultFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getDefaultFixedFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setDefaultFixedFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clearDefaultFixedFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getMinimumFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setMinimumFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clearMinimumFontSize(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getFontList(Ref<WebExtensionCallbackHandler>&&);
    RefPtr<JSON::Object> genericFamilies();
    RefPtr<JSON::Object> levelsOfControl();
    RefPtr<JSON::Object> scriptCodes();
    WebExtensionAPIEvent& onFontChanged();
    WebExtensionAPIEvent& onDefaultFontSizeChanged();
    WebExtensionAPIEvent& onDefaultFixedFontSizeChanged();
    WebExtensionAPIEvent& onMinimumFontSizeChanged();

private:
    void send(ASCIILiteral method, RefPtr<JSON::Value>, bool required, Ref<WebExtensionCallbackHandler>&&, String& exception);
    RefPtr<WebExtensionAPIEvent> m_onFontChanged;
    RefPtr<WebExtensionAPIEvent> m_onDefaultFontSizeChanged;
    RefPtr<WebExtensionAPIEvent> m_onDefaultFixedFontSizeChanged;
    RefPtr<WebExtensionAPIEvent> m_onMinimumFontSizeChanged;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIFontSettings, fontSettings);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
