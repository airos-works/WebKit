/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

namespace API {
class NavigationAction;
class PageConfiguration;
}

namespace WebKit {

class WebExtensionController;
class WebPageProxy;
class WebsiteDataStore;

// The controller of Summit's WebExtensions for pages of this data store, once
// the embedder started them (webkit_summit_extensions_initialize()).
WebExtensionController* summitExtensionsController(WebsiteDataStore&);

// Gives the page being made the configuration of an extension's own page,
// when the embedder named an extension URL for it ("pageFor" request).
void summitExtensionsConfigurePage(API::PageConfiguration&);

// Whether a page made for an extension must not go where the action leads
// (another site); a web page is offered to the embedder for a normal page.
bool summitExtensionsRefuseNavigation(WebPageProxy&, API::NavigationAction&);

} // namespace WebKit

#endif
