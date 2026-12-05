/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsExtensionPanelHaiku.h"
#include "WebExtensionAPIDevToolsButtonHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>

namespace WebKit {

// A panel's object: onShown gets the panel page's window, as in Chrome and
// Firefox (the panel's page runs in the same web process as the devtools_page).
class WebExtensionAPIDevToolsExtensionPanelHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsExtensionPanelHaiku, devToolsExtensionPanelHaiku, ExtensionPanel);

public:
    RefPtr<WebExtensionAPIDevToolsButtonHaiku> createStatusBarButton(WebPageProxyIdentifier, const String& iconPath, const String& tooltipText, bool disabled, String& outExceptionString);
    WebExtensionAPIEvent& onShown();
    WebExtensionAPIEvent& onHidden();
    WebExtensionAPIEvent& onSearch();

    uint64_t identifier() const { return m_identifier; }
    void setIdentifier(uint64_t identifier) { m_identifier = identifier; }
    RefPtr<WebExtensionAPIDevToolsButtonHaiku> button(uint64_t identifier) const { return m_buttons.get(identifier); }

private:
    uint64_t m_identifier { 0 };
    uint64_t m_nextButton { 0 };
    RefPtr<WebExtensionAPIEvent> m_onShown;
    RefPtr<WebExtensionAPIEvent> m_onHidden;
    RefPtr<WebExtensionAPIEvent> m_onSearch;
    HashMap<uint64_t, Ref<WebExtensionAPIDevToolsButtonHaiku>> m_buttons;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsExtensionPanelHaiku, devToolsExtensionPanelHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
