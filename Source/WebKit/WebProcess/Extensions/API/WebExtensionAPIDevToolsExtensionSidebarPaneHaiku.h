/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsExtensionSidebarPaneHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// A sidebar pane of the Elements or Sources panel (createSidebarPane): what
// it shows is the tools window's; onShown hands the window of its page, if
// setPage gave it one.
class WebExtensionAPIDevToolsExtensionSidebarPaneHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsExtensionSidebarPaneHaiku, devToolsExtensionSidebarPaneHaiku, ExtensionSidebarPane);

public:
    void setObject(WebPageProxyIdentifier, const String& jsonObject, const String& rootTitle, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setExpression(WebPageProxyIdentifier, const String& expression, const String& rootTitle, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setPage(WebPageProxyIdentifier, const String& path, String& outExceptionString);
    void setHeight(WebPageProxyIdentifier, const String& height, String& outExceptionString);
    WebExtensionAPIEvent& onShown();
    WebExtensionAPIEvent& onHidden();

    uint64_t identifier() const { return m_identifier; }
    void setIdentifier(uint64_t identifier) { m_identifier = identifier; }

private:
    uint64_t m_identifier { 0 };
    RefPtr<WebExtensionAPIEvent> m_onShown;
    RefPtr<WebExtensionAPIEvent> m_onHidden;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsExtensionSidebarPaneHaiku, devToolsExtensionSidebarPaneHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
