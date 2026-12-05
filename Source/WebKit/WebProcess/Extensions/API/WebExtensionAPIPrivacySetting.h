/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPIPrivacySetting.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/text/MakeString.h>

namespace WebKit {
class WebExtensionAPIPrivacySetting final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIPrivacySetting, privacySetting, privacySetting);
public:
    void get(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void set(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void clear(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&&, String& exception);
    WebExtensionAPIEvent& onChange();
    void dispatchChanged(const String& detailsJSON);
private:
    WebExtensionAPIPrivacySetting(WebExtensionAPIObject& parent, const String& category, const String& name)
        : WebExtensionAPIObject(parent), m_setting(makeString(category, '.', name))
    { setPropertyPath(name, &parent); }
    // A setting this browser has no way to change: its value, as JSON (the
    // web process answers it).
    String staticValueJSON() const;
    RefPtr<JSON::Value> toExtensionValue(bool) const;
    std::optional<bool> fromExtensionValue(const JSON::Value&, String& error) const;
    String toExtensionDetails(const String& detailsJSON) const;
public:
    const String& settingName() const LIFETIME_BOUND { return m_setting; }
    // The setting's name in the UI process, which keeps booleans: Firefox's
    // forms of some are turned into them here (cookieConfig,
    // trackingProtectionMode, httpsOnlyMode).
    String uiSettingName() const;

private:
    void update(const String& operation, RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&&, String& exception);
    String m_setting;
    RefPtr<WebExtensionAPIEvent> m_onChange;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIPrivacySetting, privacySetting);
#endif
