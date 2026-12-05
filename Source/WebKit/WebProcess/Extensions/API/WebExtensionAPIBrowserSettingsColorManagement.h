/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIBrowserSettingsColorManagement.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionAPIBrowserSettingHaiku.h"
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>

namespace WebKit {

// browserSettings.colorManagement.
class WebExtensionAPIBrowserSettingsColorManagement : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIBrowserSettingsColorManagement, browserSettingsColorManagement, colorManagement);

public:
    WebExtensionAPIBrowserSettingHaiku& mode() { return setting("mode"_s); }
    WebExtensionAPIBrowserSettingHaiku& useNativeSRGB() { return setting("useNativeSRGB"_s); }
    WebExtensionAPIBrowserSettingHaiku& useWebRenderCompositor() { return setting("useWebRenderCompositor"_s); }
    WebExtensionAPIBrowserSettingHaiku& setting(const String& name);
    RefPtr<WebExtensionAPIBrowserSettingHaiku> settingIfCreated(const String& fullName);

private:
    HashMap<String, Ref<WebExtensionAPIBrowserSettingHaiku>> m_settings;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIBrowserSettingsColorManagement, browserSettingsColorManagement);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
