/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIBrowserSettings.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionAPIBrowserSettingHaiku.h"
#include "WebExtensionAPIBrowserSettingsColorManagement.h"
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>

namespace WebKit {

// Firefox's browserSettings.
class WebExtensionAPIBrowserSettings : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIBrowserSettings, browserSettings, browserSettings);

public:
    WebExtensionAPIBrowserSettingHaiku& allowPopupsForUserEvents() { return setting("allowPopupsForUserEvents"_s); }
    WebExtensionAPIBrowserSettingHaiku& cacheEnabled() { return setting("cacheEnabled"_s); }
    WebExtensionAPIBrowserSettingHaiku& closeTabsByDoubleClick() { return setting("closeTabsByDoubleClick"_s); }
    WebExtensionAPIBrowserSettingHaiku& contextMenuShowEvent() { return setting("contextMenuShowEvent"_s); }
    WebExtensionAPIBrowserSettingHaiku& ftpProtocolEnabled() { return setting("ftpProtocolEnabled"_s); }
    WebExtensionAPIBrowserSettingHaiku& homepageOverride() { return setting("homepageOverride"_s); }
    WebExtensionAPIBrowserSettingHaiku& imageAnimationBehavior() { return setting("imageAnimationBehavior"_s); }
    WebExtensionAPIBrowserSettingHaiku& newTabPageOverride() { return setting("newTabPageOverride"_s); }
    WebExtensionAPIBrowserSettingHaiku& newTabPosition() { return setting("newTabPosition"_s); }
    WebExtensionAPIBrowserSettingHaiku& openBookmarksInNewTabs() { return setting("openBookmarksInNewTabs"_s); }
    WebExtensionAPIBrowserSettingHaiku& openSearchResultsInNewTabs() { return setting("openSearchResultsInNewTabs"_s); }
    WebExtensionAPIBrowserSettingHaiku& openUrlbarResultsInNewTabs() { return setting("openUrlbarResultsInNewTabs"_s); }
    WebExtensionAPIBrowserSettingHaiku& overrideContentColorScheme() { return setting("overrideContentColorScheme"_s); }
    WebExtensionAPIBrowserSettingHaiku& overrideDocumentColors() { return setting("overrideDocumentColors"_s); }
    WebExtensionAPIBrowserSettingHaiku& tlsVersionRestrictionConfig() { return setting("tlsVersionRestrictionConfig"_s); }
    WebExtensionAPIBrowserSettingHaiku& useDocumentFonts() { return setting("useDocumentFonts"_s); }
    WebExtensionAPIBrowserSettingHaiku& verticalTabs() { return setting("verticalTabs"_s); }
    WebExtensionAPIBrowserSettingHaiku& webNotificationsDisabled() { return setting("webNotificationsDisabled"_s); }
    WebExtensionAPIBrowserSettingHaiku& zoomFullPage() { return setting("zoomFullPage"_s); }
    WebExtensionAPIBrowserSettingHaiku& zoomSiteSpecific() { return setting("zoomSiteSpecific"_s); }
    WebExtensionAPIBrowserSettingsColorManagement& colorManagement();
    // A setting by full name ("browserSettings.newTabPosition"), when made.
    RefPtr<WebExtensionAPIBrowserSettingHaiku> settingIfCreated(const String& fullName);
    WebExtensionAPIBrowserSettingHaiku& setting(const String& name);

private:
    HashMap<String, Ref<WebExtensionAPIBrowserSettingHaiku>> m_settings;
    RefPtr<WebExtensionAPIBrowserSettingsColorManagement> m_colorManagement;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIBrowserSettings, browserSettings);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
