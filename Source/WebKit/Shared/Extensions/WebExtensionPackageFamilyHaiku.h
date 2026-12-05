/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include <wtf/text/ASCIILiteral.h>
#include <wtf/text/StringView.h>

namespace WebKit {

// The browser a package was built for, from its identity: Chrome for a CRX
// identity (32 letters a-p), Firefox for a Gecko identity (contains '@' or is
// a {UUID}). Where Chrome and Firefox answer differently (onInstalled's
// reason, getPlatformInfo's arch, getBrowserInfo), a package gets the answer
// of its browser; Other answers as Chrome does. The UI process decides the
// extension pages' user agent the same way (WebExtensionContextBackgroundHaiku.cpp).
enum class WebExtensionPackageFamily : uint8_t { Other, Chrome, Firefox };

inline WebExtensionPackageFamily webExtensionPackageFamily(StringView identifier)
{
    if (identifier.length() == 32) {
        bool chrome = true;
        for (auto character : identifier.codeUnits())
            chrome = chrome && character >= 'a' && character <= 'p';
        if (chrome)
            return WebExtensionPackageFamily::Chrome;
    }
    if (identifier.contains('@') || (identifier.startsWith('{') && identifier.endsWith('}')))
        return WebExtensionPackageFamily::Firefox;
    return WebExtensionPackageFamily::Other;
}

// The Firefox release whose WebExtensions behavior Summit follows: Firefox
// packages see it in their pages' user agent and in runtime.getBrowserInfo().
static constexpr auto webExtensionFirefoxVersion = "140.0"_s;
static constexpr auto webExtensionFirefoxBuildID = "20250623000000"_s;

inline bool isFirefoxWebExtensionPackage(StringView identifier)
{
    return webExtensionPackageFamily(identifier) == WebExtensionPackageFamily::Firefox;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
