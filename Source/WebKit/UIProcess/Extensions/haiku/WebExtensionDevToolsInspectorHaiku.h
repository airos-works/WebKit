/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include <expected>
#include <wtf/CompletionHandler.h>
#include <wtf/JSONValues.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class WebExtensionContext;
class WebPageProxy;

// The inspected page's Web Inspector for extensions' developer tools
// (devtools.inspectedWindow): a frontend of the tools window's own (by its
// identifier), connected on first use and kept until the window closes;
// none of its events reach an extension's debugger. Defined in
// WebExtensionContextAPIDebuggerHaiku.cpp, beside the debugger's sessions.

using DevToolsInspectorAnswerHaiku = std::expected<Ref<JSON::Object>, String>;

// A Web Inspector command to the page; the error is the protocol's message.
void devToolsInspectorCommandHaiku(WebExtensionContext&, uint64_t tools, WebPageProxy& inspected, const String& method, Ref<JSON::Object>&& parameters,
    CompletionHandler<void(DevToolsInspectorAnswerHaiku&&)>&&);

// inspectedWindow.eval in a world of a frame (the main frame, or the one
// whose address is frameURL): worldName empty is the page's own, else a
// content world's name ("WebExtension-ID"). Answers {result} or
// {exceptionInfo}, as JSON.
void devToolsInspectorEvaluateHaiku(WebExtensionContext&, uint64_t tools, WebPageProxy& inspected, const String& expression, const String& worldName,
    const String& frameURL, CompletionHandler<void(String&&)>&&);

// inspectedWindow.reload's options, before the reload: the user agent the
// page is given until the tools close (null: unchanged), a script run
// before the page's own in each frame of the next load.
void devToolsInspectorPrepareReloadHaiku(WebExtensionContext&, uint64_t tools, WebPageProxy& inspected, const String& userAgent, const String& injectedScript);

// The tools window closed: its frontend goes, with what it changed.
void devToolsInspectorClosedHaiku(uint64_t tools);

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
