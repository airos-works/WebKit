/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsNetworkHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"

namespace WebKit {

// devtools.network: the requests the tools' Network panel recorded.
class WebExtensionAPIDevToolsNetworkHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsNetworkHaiku, devToolsNetworkHaiku, network);

public:
    void getHAR(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIEvent& onNavigated();
    WebExtensionAPIEvent& onRequestFinished();

private:
    RefPtr<WebExtensionAPIEvent> m_onNavigated;
    RefPtr<WebExtensionAPIEvent> m_onRequestFinished;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsNetworkHaiku, devToolsNetworkHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
