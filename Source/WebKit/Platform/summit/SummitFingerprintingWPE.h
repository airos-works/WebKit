/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)

#include <wtf/RefPtr.h>

typedef struct _WebKitNetworkSession WebKitNetworkSession;

namespace API {
class NavigationAction;
class WebsitePolicies;
}

namespace WebKit {

class WebPageProxy;

// Summit's fingerprinting protection on WPE (Android, #350): what
// UIProcess/haiku/WebView.cpp and WebViewContextHaiku do on air/OS. Each
// network session (the normal profile, each private session) has the
// embedder's choices (webkit_summit_fingerprinting_set_site_policy: "*" and
// per site, as BWebKitContext::SetSitePermission("fingerprinting", ...)) and
// its own secret. A main-frame http(s) navigation of a page that is neither
// an extension's nor WebDriver's gets WebKit's fingerprinting protections,
// script tracking privacy and its site's noise salt in its website policies.
// Main thread only.
RefPtr<API::WebsitePolicies> summitFingerprintingNavigationPolicies(WebKitNetworkSession*, WebPageProxy&, API::NavigationAction&, API::WebsitePolicies* given);

} // namespace WebKit

#endif // USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)
