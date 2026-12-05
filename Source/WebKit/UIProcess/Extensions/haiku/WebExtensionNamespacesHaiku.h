/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include <wtf/Forward.h>

namespace WebKit {

class WebExtensionController;

// An event of the namespaces of Summit #393-#395 that the browser reports
// (BWebKitContext::NotifyExtensionEvent): event is "readingList.onEntryAdded",
// "fontSettings.onFontChanged", "browserSettings.onChange",
// "system.display.onDisplayChanged", ...; argumentsJSON a JSON array of the
// listeners' arguments. An argument object with "controller" (the unique
// identifier of the extension that controls the setting, "" for none) and
// "controllable" gets each extension's levelOfControl instead. False when the
// event is unknown.
bool dispatchExtensionNamespaceEventHaiku(WebExtensionController&, const String& event, const String& argumentsJSON);

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
