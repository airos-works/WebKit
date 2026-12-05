/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsInspectedWindowHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

class WebPage;

// devtools.inspectedWindow: eval() runs in the inspected page's own world
// through the tools' inspector session (as typed into the console: $0 and the
// other console helpers work), reload() reloads it, tabId names its tab.
class WebExtensionAPIDevToolsInspectedWindowHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsInspectedWindowHaiku, devToolsInspectedWindowHaiku, inspectedWindow);

public:
    void eval(WebPageProxyIdentifier, const String& expression, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void reload(WebPageProxyIdentifier, RefPtr<JSON::Value> options, String& outExceptionString);
    void getResources(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&&);
    double tabId(WebPage&);
    WebExtensionAPIEvent& onResourceAdded();
    WebExtensionAPIEvent& onResourceContentCommitted();

private:
    RefPtr<WebExtensionAPIEvent> m_onResourceAdded;
    RefPtr<WebExtensionAPIEvent> m_onResourceContentCommitted;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsInspectedWindowHaiku, devToolsInspectedWindowHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
