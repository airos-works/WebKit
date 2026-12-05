/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)

#include <wtf/Function.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class WebPageProxy;

// A page shows a JavaScript dialog (alert, confirm, prompt, beforeunload; the
// view's own window): a chrome.debugger session on the page hears
// Page.javascriptDialogOpening, and its Page.handleJavaScriptDialog calls
// `answer`, which completes the dialog and closes its window
// (UIProcess/Extensions/haiku/WebExtensionContextAPIDebuggerHaiku.cpp). The
// main thread.
void debuggerJavaScriptDialogOpeningHaiku(WebPageProxy&, uint64_t dialog, const String& type, const String& message, const String& defaultPrompt,
    const String& url, Function<void(bool accept, const String& promptText)>&& answer);
// The dialog was answered, by the person or by a session: Page.javascriptDialogClosed.
void debuggerJavaScriptDialogClosedHaiku(WebPageProxy&, uint64_t dialog, bool accepted, const String& userInput);

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
