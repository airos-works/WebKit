/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPISidebarActionHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// Firefox's sidebarAction, and Chrome's sidePanel (setSidePanel()). The
// browser keeps the sidebar: each call becomes a SidebarActionHaiku message,
// forwarded as a SIDEBAR browser command.
class WebExtensionAPISidebarActionHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPISidebarActionHaiku, sidebarActionHaiku, sidebarAction);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumSide();
#endif
    // The object is chrome.sidePanel: its calls go as sidePanel.METHOD.
    void setSidePanel() { m_sidePanel = true; }

    void open(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void close(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void toggle(Ref<WebExtensionCallbackHandler>&&);
    void isOpen(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setPanel(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getPanel(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setTitle(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getTitle(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setIcon(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    void setOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setPanelBehavior(RefPtr<JSON::Value> behavior, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getPanelBehavior(Ref<WebExtensionCallbackHandler>&&);
    void getLayout(Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIEvent& onOpened();
    WebExtensionAPIEvent& onClosed();
    WebExtensionAPIEvent* eventIfCreated(bool opened) const { return opened ? m_onOpened.get() : m_onClosed.get(); }

private:
    RefPtr<WebExtensionAPIEvent> m_onOpened;
    RefPtr<WebExtensionAPIEvent> m_onClosed;
    void send(const String& method, RefPtr<JSON::Value> details, bool detailsRequired, Ref<WebExtensionCallbackHandler>&&, String& exception);

    bool m_sidePanel { false };
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPISidebarActionHaiku, sidebarActionHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
