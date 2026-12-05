/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIBrowserSettingHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// A BrowserSetting: get, set, clear and onChange, sent as
// "browserSettings.get" (and set, clear) with the setting's full name
// ("browserSettings.newTabPosition", "captivePortal.canonicalURL").
class WebExtensionAPIBrowserSettingHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIBrowserSettingHaiku, browserSettingHaiku, setting);

public:
    WebExtensionAPIBrowserSettingHaiku(WebExtensionAPIObject& parent, const String& fullName, const String& name)
        : WebExtensionAPIObject(parent)
        , m_fullName(fullName)
    {
        setPropertyPath(name, &parent);
    }

    void get(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void set(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clear(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    WebExtensionAPIEvent& onChange();
    const String& fullName() const { return m_fullName; }

private:
    void send(ASCIILiteral operation, RefPtr<JSON::Value>, bool required, Ref<WebExtensionCallbackHandler>&&, String& exception);
    String m_fullName;
    RefPtr<WebExtensionAPIEvent> m_onChange;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIBrowserSettingHaiku, browserSettingHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
