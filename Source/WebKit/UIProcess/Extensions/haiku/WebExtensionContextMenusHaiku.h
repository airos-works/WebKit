/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && ENABLE(CONTEXT_MENUS)

#include "WebPageProxyIdentifier.h"
#include <optional>
#include <wtf/Forward.h>
#include <wtf/Vector.h>
#include <wtf/WeakPtr.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class ContextMenuContextData;
class WebExtensionContext;
class WebExtensionController;
class WebPageProxy;
struct FrameInfoData;

// Extensions' items (menus / contextMenus) of a context menu, which each
// platform shows in its own menu: air/OS in its native menu
// (UIProcess/haiku/WebView.cpp), Android in the app's long-press menu
// (UIProcess/Extensions/wpe/ExtensionWebViewWPE.cpp).
struct ExtensionMenuEntryHaiku {
    String title;
    bool separator { false };
    bool enabled { true };
    bool checkable { false };
    bool checked { false };
    bool radio { false };
    // The item's icon (menus' icons) at 16*16, BGRA bytes; empty for none.
    Vector<uint8_t> iconBGRA;
    // What performExtensionMenuItemHaiku() takes when chosen; 0 for a submenu.
    uint64_t token { 0 };
    Vector<ExtensionMenuEntryHaiku> children;
};

struct ExtensionMenuHaiku {
    String extensionIdentifier;
    String extensionName;
    Vector<ExtensionMenuEntryHaiku> entries;
};

// As WebExtensionContext::addItemsToContextMenu on macOS: for every loaded
// extension allowed on this page, its items for the clicked element (the
// extensions that have some). The tokens of the last menu built replace those
// of the one before. With shown (the menu opens), each extension with the
// menus permission is told with menus.onShown, items or not, as Firefox does
// so that it can add some, and is added to shown for menus.onHidden.
Vector<ExtensionMenuHaiku> extensionMenusForContextHaiku(WebPageProxy&, const ContextMenuContextData&, const FrameInfoData& fallbackFrame,
    Vector<WeakPtr<WebExtensionContext>>* shown = nullptr);
// After extensionMenusForContextHaiku: the menu is an extension's items alone
// (menus.overrideContext without showDefaults), the browser's items left out.
bool extensionMenuHidesDefaultsHaiku();

// The items of one of the browser's own menus: context "action" (the
// extension's toolbar button, or with pageAction its page action's), "tab"
// (the tab strip's menu for tab), "bookmark" (bookmarkIdentifier) or
// "tools_menu"; extensionIdentifier empty for every extension. tab is the
// tab the menu is for. As above for shown.
Vector<ExtensionMenuHaiku> extensionMenusForBrowserHaiku(WebExtensionController&, const String& extensionIdentifier, const String& context,
    std::optional<WebPageProxyIdentifier> tab, bool pageAction, const String& bookmarkIdentifier, Vector<WeakPtr<WebExtensionContext>>* shown = nullptr);

// The item behind a token of the last menu built, chosen by the user, with
// Firefox's OnClickData modifiers ("Shift", "Alt", "Command", "Ctrl") and button.
void performExtensionMenuItemHaiku(uint64_t token);
void performExtensionMenuItemHaiku(uint64_t token, Vector<String>&& modifiers, int32_t button);

// menus.overrideContext() from an extension page: its next context menu
// shows only that extension's items for the context it names.
void setExtensionMenuOverrideHaiku(WebExtensionContext&, WebPageProxyIdentifier, const String& optionsJSON);

// menus.onHidden for the extensions told the menu was shown.
void fireExtensionMenusHiddenHaiku(Vector<WeakPtr<WebExtensionContext>>&&);

} // namespace WebKit

#endif
