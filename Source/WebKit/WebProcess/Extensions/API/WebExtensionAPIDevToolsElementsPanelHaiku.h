/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsElementsPanelHaiku.h"
#include "WebExtensionAPIDevToolsExtensionSidebarPaneHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/HashMap.h>

namespace WebKit {

// devtools.panels.elements: onSelectionChanged follows the Elements panel's
// selection ($0 in inspectedWindow.eval).
class WebExtensionAPIDevToolsElementsPanelHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsElementsPanelHaiku, devToolsElementsPanelHaiku, elements);

public:
    void createSidebarPane(WebPageProxyIdentifier, const String& title, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    WebExtensionAPIEvent& onSelectionChanged();

    // panels.sources is one of these too.
    bool isSources() const { return m_sources; }
    void setSources() { m_sources = true; }
    RefPtr<WebExtensionAPIDevToolsExtensionSidebarPaneHaiku> sidebarPane(uint64_t identifier) const { return m_sidebarPanes.get(identifier); }

private:
    RefPtr<WebExtensionAPIEvent> m_onSelectionChanged;
    bool m_sources { false };
    HashMap<uint64_t, Ref<WebExtensionAPIDevToolsExtensionSidebarPaneHaiku>> m_sidebarPanes;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsElementsPanelHaiku, devToolsElementsPanelHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
