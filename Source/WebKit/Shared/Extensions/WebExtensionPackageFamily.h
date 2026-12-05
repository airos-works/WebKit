/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPackageFamilyHaiku.h"
#include <wtf/JSONValues.h>
#include <wtf/SHA1.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/text/StringView.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

// WebExtensionPackageFamily and webExtensionPackageFamily(identifier) are in
// WebExtensionPackageFamilyHaiku.h; where Chrome and Firefox answer differently
// (cookie store ids, bookmark root ids, the identity redirect address, the
// alarm minimum), a package gets its own browser's answer.

// With the manifest as well (WebExtensionPackageFamily.cpp): a package whose
// identity says nothing is Firefox's when its manifest names a Gecko id
// (browser_specific_settings.gecko, or the old applications.gecko), Chrome's
// with a "key", minimum_chrome_version or the Chrome Web Store's update_url.
WebExtensionPackageFamily webExtensionPackageFamily(const String& uniqueIdentifier, const JSON::Object* manifest);

// Firefox's identity redirect addresses name the add-on by the SHA-1 of its
// id in lower-case hex: https://<hash>.extensions.allizom.org/ and
// http://127.0.0.1/mozoauth2/<hash> (Firefox's ext-identity.js).
inline String webExtensionFirefoxRedirectHash(const String& identifier)
{
    SHA1 sha1;
    auto utf8 = makeUTF8CString(identifier);
    sha1.addBytes(byteCast<uint8_t>(utf8.span()));
    SHA1::Digest digest;
    sha1.computeHash(digest);
    StringBuilder result;
    for (auto byte : digest) {
        result.append("0123456789abcdef"[byte >> 4]);
        result.append("0123456789abcdef"[byte & 0xF]);
    }
    return result.toString();
}

// Packages the browser installed from a folder (Chrome's "unpacked"), by
// identity: their alarms have no minimum period, as in Chrome
// (WebExtensionContextAPIAlarms.cpp; UI process).
void setWebExtensionUnpackedHaiku(const String& identifier, bool unpacked);
bool webExtensionIsUnpackedHaiku(const String& identifier);

} // namespace WebKit

#endif
