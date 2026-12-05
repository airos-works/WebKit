/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionError.h"
#include "WebExtensionTab.h"
#include <wtf/CompletionHandler.h>
#include <wtf/Forward.h>
#include <wtf/JSONValues.h>

namespace WebKit {

class WebExtensionContext;
class WebExtensionWindow;

using WebExtensionJSONCompletionHaiku = CompletionHandler<void(std::expected<String, WebExtensionError>&&)>;

// What extensions ask of tabs and windows beyond the upstream messages
// (Summit #363, #364, #368, #384). They travel in the SidebarActionHaiku
// message as "tabs.METHOD" and "find.METHOD" (a new message would rebuild
// the whole engine); the answer is JSON. Most become TABS browser commands
// (BWebKitContext's B_WEBKIT_BROWSER_TABS).
void webExtensionTabsExtraHaiku(WebExtensionContext&, const String& method, const String& argumentsJSON, WebExtensionJSONCompletionHaiku&&);

// One TABS browser command: method and arguments, for the tabs (views) and
// the window given.
void sendTabsBrowserCommandHaiku(WebExtensionContext&, const String& method, Ref<JSON::Object>&& arguments, const Vector<Ref<WebExtensionTab>>& tabs,
    const WebExtensionWindow*, const String& apiName, WebExtensionJSONCompletionHaiku&&);

// tabs.update({successorTabId}) (-1: none) and ({autoDiscardable}).
void setTabSuccessorHaiku(WebExtensionContext&, WebExtensionTab&, std::optional<WebPageProxyIdentifier> successor, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&&);
void setTabAutoDiscardableHaiku(WebExtensionContext&, WebExtensionTab&, bool, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&&);

// The picture as a data URL, encoded off the main thread (WebExtensionContextAPITabsHaiku.cpp).
// pixels: premultiplied, 32 bits, BGRA in memory (rgba: RGBA).
void encodeCapturedTabHaiku(Vector<uint8_t>&& pixels, int width, int height, size_t rowBytes, bool rgba, WebExtensionTab::ImageFormat, uint8_t imageQuality, CompletionHandler<void(std::expected<URL, WebExtensionError>&&)>&&);

} // namespace WebKit

#endif
