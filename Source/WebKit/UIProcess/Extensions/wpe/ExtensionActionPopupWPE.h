/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

#include "WebExtensionError.h"
#include <expected>
#include <wtf/CompletionHandler.h>
#include <wtf/RefCountedAndCanMakeWeakPtr.h>
#include <wtf/URL.h>
#include <wtf/WeakPtr.h>

namespace WebKit {

class WebExtensionAction;
class WebExtensionContext;
class WebExtensionTab;
class WebPageProxy;

// Summit: an extension's action popup. On Haiku the engine shows popups itself
// (ExtensionActionPopupHaiku.cpp); on Android the app shows them in a sheet of
// its own: the engine asks it to (an event to the action listener,
// summitPopupShowWPE), the app makes a page for the popup (the "pageFor"
// request with purpose "popup") and hands it back ("attachPopup"), which makes
// it the action's popup for the tab, as on Haiku. Either side may close it.
static constexpr uint32_t summitPopupShowWPE = 'wxps';
static constexpr uint32_t summitPopupCloseWPE = 'wxpc';
// chrome.notifications for the app to show or take away (operation "present"
// or "clear"); a click comes back as the "notificationClicked" request.
static constexpr uint32_t summitNotificationWPE = 'wxno';
// Extensions' downloads (chrome.downloads): the registry's events
// (B_WEBKIT_DOWNLOAD_*) go to this target, and so does summitDownloadOpenWPE,
// a file to open or the downloads to show ("operation" "open" or "show").
static constexpr uint64_t downloadsTargetWPE = 4;
static constexpr uint32_t summitDownloadOpenWPE = 'wxdo';
// downloads.cancel() of one of the browser's own downloads (the app's, which
// it reports with the "pageDownload" request): "download", its identifier.
static constexpr uint32_t summitDownloadCancelWPE = 'wxdc';
// proxy.settings changed (BWebKitContext::SetExtensionProxyHandler), to the
// browser target: "regular" and "private" (the controlling extension's value
// as JSON, empty for none) and "regular_extension", "private_extension".
static constexpr uint32_t summitProxyChangedWPE = 'wxpx';
// The extensions' items of the open long-press menu changed (menus.refresh):
// "items", as the "contextMenuItems" request answers, to the action listener.
static constexpr uint32_t summitContextMenuRefreshWPE = 'wxcm';

class ExtensionActionPopupHaiku final : public RefCountedAndCanMakeWeakPtr<ExtensionActionPopupHaiku> {
public:
    using PresentationCompletionHandler = CompletionHandler<void(std::expected<void, WebExtensionError>&&)>;

    static Ref<ExtensionActionPopupHaiku> create(WebExtensionContext&, WebExtensionAction&, WebExtensionTab&);
    ~ExtensionActionPopupHaiku();
    static void preload(WebExtensionContext&, WebExtensionTab&) { }
    // The app's page for the shown popup of this extension; false when none is waiting for it.
    static bool attach(WebExtensionContext&, WebPageProxy&);
    // The app closed the popup (the person dismissed the sheet).
    static void closedByEmbedder(WebExtensionContext&);

    // Asks the app to show the popup.
    bool start();
    void close();
    bool isForTab(const WebExtensionTab&) const;
    WebPageProxy* page() const { return m_page.get(); }

private:
    ExtensionActionPopupHaiku(WebExtensionContext&, WebExtensionAction&, WebExtensionTab&);
    void detach();

    WeakPtr<WebExtensionContext> m_context;
    Ref<WebExtensionAction> m_action;
    Ref<WebExtensionTab> m_tab;
    RefPtr<WebPageProxy> m_page;
    URL m_url;
    bool m_closed { false };
};

} // namespace WebKit

#endif
