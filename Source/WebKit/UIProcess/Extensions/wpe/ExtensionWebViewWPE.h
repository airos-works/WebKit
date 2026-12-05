/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

#include "APIPageConfiguration.h"
#include "SummitHaikuTypes.h"
#include "WebPageProxy.h"
#include <wtf/Function.h>
#include <wtf/RefCounted.h>
#include <wtf/RefPtr.h>
#include <wtf/URL.h>

namespace WKWPE {
class View;
}

namespace WebKit {

struct WebViewStateHaiku;

// A page of an extension on WPE: a WPE view on a headless display, as the
// Haiku port's WebView (UIProcess/haiku/WebViewPrivate.h) makes one with an
// offscreen BWebKitView. It keeps the shape of that class's interface the
// shared code uses: the factories, page(), close() and nativeView().
class WebView final : public RefCounted<WebView> {
public:
    static Ref<WebView> createForExtensionBackground(Ref<API::PageConfiguration>&&);
    // FIXME (Summit, Android): popups and extension pages are shown by the
    // app; until it can host them they load offscreen like background pages.
    static Ref<WebView> createForExtensionPopup(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&&,
        Function<void(const URL&)>&& openInTab = { });
    static Ref<WebView> createForExtensionPage(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&&);

    ~WebView();

    WebPageProxy* page() const;
    void close();
    // The browser's view of the page: none, the app does not show these.
    BMessenger nativeView() const { return { }; }

private:
    explicit WebView(Ref<API::PageConfiguration>&&);

    RefPtr<WKWPE::View> m_view;
    bool m_closed { false };
};

class WebExtensionContext;
class ContextMenuContextData;
struct FrameInfoData;
// The browser shows the extension's menu items afresh (the Haiku port's views
// do in UIProcess/haiku/WebView.cpp): the app hears of it (summitContextMenuRefreshWPE).
void refreshExtensionMenusHaiku(WebExtensionContext&);

// Extensions' items in the app's long-press menu (the shared part is
// Extensions/haiku/WebExtensionContextMenusHaiku.cpp): a context menu opens
// (WebKitWebView's context-menu signal), the app asks for its items (the
// "contextMenuItems" request), a chosen one is performed
// ("performContextMenuItem") and the menu closes ("contextMenuClosed").
void extensionContextMenuShownWPE(WebPageProxy&, const ContextMenuContextData&, const FrameInfoData&);
String extensionContextMenuItemsWPE();
void extensionContextMenuClosedWPE();

} // namespace WebKit

#endif
