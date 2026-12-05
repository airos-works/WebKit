/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS)
#include <pal/SessionID.h>
#include <wtf/text/WTFString.h>
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPackageFamily.h"
#endif
namespace WebKit {
// Session identity conversion only. The context must separately check access.
std::optional<PAL::SessionID> parseWebExtensionCookieStoreIdentifier(const String&);
#if USE(SUMMIT_EXTENSIONS)
// Stores are reported in the form of the package's browser: the profile's as
// "0" (Chrome) or "firefox-default" (Firefox, and packages of neither), the
// private windows' as "1" (Chrome) or "firefox-private" (Firefox). Every form
// is accepted from every package.
String webExtensionCookieStoreIdentifier(PAL::SessionID, WebExtensionPackageFamily = WebExtensionPackageFamily::Other);
#else
String webExtensionCookieStoreIdentifier(PAL::SessionID);
#endif
#if USE(SUMMIT_EXTENSIONS)
// "1" and "firefox-private" name the private windows' store, whose session
// changes when the last private window closes: a stand-in session that the UI
// process resolves to the private store open now (WebExtensionController::websiteDataStore).
PAL::SessionID webExtensionPrivateCookieStoreSessionID();
// Firefox's container stores ("firefox-container-N", contextualIdentities)
// have persistent session identifiers of their own range, so that both
// processes turn them into storeIds and back without a table. N is the
// container's userContextId, 1 to 2^32 - 1.
PAL::SessionID webExtensionContainerSessionID(uint32_t container);
std::optional<uint32_t> webExtensionContainerIdentifier(PAL::SessionID);
String webExtensionContainerCookieStoreIdentifier(uint32_t container);
// "firefox-default": extensions written for Firefox (Multi-Account
// Containers, Cookie AutoDelete) name the profile's own store so and compare
// tab.cookieStoreId with it. The UI process reports the profile's store with
// this stand-in session (WebExtensionContext::cookieStoreSessionHaiku) and
// resolves it back to the store.
PAL::SessionID webExtensionDefaultCookieStoreSessionID();
#endif
}
#endif
