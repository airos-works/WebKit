/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsPanelsHaiku.h"
#include "WebExtensionAPIDevToolsElementsPanelHaiku.h"
#include "WebExtensionAPIDevToolsExtensionPanelHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/HashMap.h>

namespace WebKit {

class WebPage;

// devtools.panels: create() adds a tab to Summit's tools window showing the
// extension's page; the panel object hears when the tab is shown and hidden.
class WebExtensionAPIDevToolsPanelsHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsPanelsHaiku, devToolsPanelsHaiku, panels);

public:
    void createPanel(WebPageProxyIdentifier, const String& title, const String& iconPath, const String& pagePath, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void openResource(WebPageProxyIdentifier, const String& url, double lineNumber, double columnNumber, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setOpenResourceHandler(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&&);
    void setThemeChangeHandler(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&&);
    String themeName(WebPage&);
    WebExtensionAPIEvent& onThemeChanged();
    WebExtensionAPIDevToolsElementsPanelHaiku& elements();
    WebExtensionAPIDevToolsElementsPanelHaiku& sources();
    WebExtensionAPIDevToolsElementsPanelHaiku* elementsIfCreated() const { return m_elements.get(); }
    WebExtensionAPIDevToolsElementsPanelHaiku* sourcesIfCreated() const { return m_sources.get(); }
    RefPtr<WebExtensionCallbackHandler> openResourceHandler() const { return m_openResourceHandler; }
    RefPtr<WebExtensionCallbackHandler> themeChangeHandler() const { return m_themeChangeHandler; }
    const HashMap<uint64_t, Ref<WebExtensionAPIDevToolsExtensionPanelHaiku>>& extensionPanels() const LIFETIME_BOUND { return m_extensionPanels; }

    // The panels this page created, by the identifier the UI process gave them.
    RefPtr<WebExtensionAPIDevToolsExtensionPanelHaiku> extensionPanel(uint64_t identifier) const { return m_extensionPanels.get(identifier); }

private:
    RefPtr<WebExtensionAPIEvent> m_onThemeChanged;
    RefPtr<WebExtensionAPIDevToolsElementsPanelHaiku> m_elements;
    RefPtr<WebExtensionAPIDevToolsElementsPanelHaiku> m_sources;
    RefPtr<WebExtensionCallbackHandler> m_openResourceHandler;
    RefPtr<WebExtensionCallbackHandler> m_themeChangeHandler;
    HashMap<uint64_t, Ref<WebExtensionAPIDevToolsExtensionPanelHaiku>> m_extensionPanels;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsPanelsHaiku, devToolsPanelsHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
