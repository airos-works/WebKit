/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionError.h"
#include <expected>
#include <wtf/CompletionHandler.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class WebExtensionContext;
class WebExtensionController;

// chrome.management, runtime.setUninstallURL and runtime.requestUpdateCheck,
// answered by the browser (the MANAGEMENT browser command, WebKitContext.h):
// it has every installed extension, enabled or not. They travel from the web
// process in the SidebarActionHaiku message as "management.METHOD" and
// "runtime.METHOD" (WebExtensionContextBrowserCommandsHaiku.cpp).
void webExtensionManagementQueryHaiku(WebExtensionContext&, const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&&);

// BWebKitContext::NotifyExtensionsChanged: management.on* for the extensions
// with the management permission (not the one the event is about), and
// runtime.onUpdateAvailable for the extension that has an update.
void webExtensionsChangedHaiku(WebExtensionController&, const String& event, const String& extension, const String& json);

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
