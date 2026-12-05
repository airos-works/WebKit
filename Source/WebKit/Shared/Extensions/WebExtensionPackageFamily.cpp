/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionPackageFamily.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include <wtf/text/WTFString.h>

namespace WebKit {

WebExtensionPackageFamily webExtensionPackageFamily(const String& identifier, const JSON::Object* manifest)
{
    if (identifier.length() == 32) {
        bool chrome = true;
        for (auto character : StringView { identifier }.codeUnits())
            chrome = chrome && character >= 'a' && character <= 'p';
        if (chrome)
            return WebExtensionPackageFamily::Chrome;
    }
    if (identifier.contains('@') || (identifier.startsWith('{') && identifier.endsWith('}')))
        return WebExtensionPackageFamily::Firefox;
    if (!manifest)
        return WebExtensionPackageFamily::Other;
    for (auto key : { "browser_specific_settings"_s, "applications"_s }) {
        if (RefPtr settings = manifest->getObject(key); settings && settings->getObject("gecko"_s))
            return WebExtensionPackageFamily::Firefox;
    }
    if (manifest->getValue("key"_s) || manifest->getValue("minimum_chrome_version"_s))
        return WebExtensionPackageFamily::Chrome;
    // The Chrome Web Store adds its update URL to the packages it serves.
    if (manifest->getString("update_url"_s).startsWith("https://clients2.google.com/"_s))
        return WebExtensionPackageFamily::Chrome;
    return WebExtensionPackageFamily::Other;
}

}
#endif
