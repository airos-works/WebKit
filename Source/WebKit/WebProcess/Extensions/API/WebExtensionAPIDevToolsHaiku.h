/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsHaiku.h"
#include "WebExtensionAPIDevToolsInspectedWindowHaiku.h"
#include "WebExtensionAPIDevToolsNetworkHaiku.h"
#include "WebExtensionAPIDevToolsPanelsHaiku.h"
#include "WebExtensionAPIDevToolsPerformanceHaiku.h"
#include "WebExtensionAPIDevToolsRecorderHaiku.h"
#include "WebExtensionAPIObject.h"

namespace WebKit {

// devtools, in an extension's devtools_page and the pages of its panels
// (WebExtensionContextProxy::isInspectorPage / isInspectorBackgroundPage).
// Each call goes to the UI process as a DevToolsHaiku message naming the
// calling page; the UI process knows the tab its tools inspect.
// docs/webextensions-devtools.md describes it.
class WebExtensionAPIDevToolsHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsHaiku, devToolsHaiku, devtools);

public:
    WebExtensionAPIDevToolsInspectedWindowHaiku& inspectedWindow();
    WebExtensionAPIDevToolsNetworkHaiku& network();
    WebExtensionAPIDevToolsPanelsHaiku& panels();
    WebExtensionAPIDevToolsRecorderHaiku& recorder();
    WebExtensionAPIDevToolsPerformanceHaiku& performance();

private:
    RefPtr<WebExtensionAPIDevToolsInspectedWindowHaiku> m_inspectedWindow;
    RefPtr<WebExtensionAPIDevToolsNetworkHaiku> m_network;
    RefPtr<WebExtensionAPIDevToolsPanelsHaiku> m_panels;
    RefPtr<WebExtensionAPIDevToolsRecorderHaiku> m_recorder;
    RefPtr<WebExtensionAPIDevToolsPerformanceHaiku> m_performance;
};

// A DevToolsHaiku request: the answer, JSON, goes to the callback parsed
// (empty or "null": no argument). Errors are reported on the callback.
void sendDevToolsRequestHaiku(WebExtensionContextProxy&, WebPageProxyIdentifier, const String& method, const String& argumentsJSON, Ref<WebExtensionCallbackHandler>&&);

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsHaiku, devToolsHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
