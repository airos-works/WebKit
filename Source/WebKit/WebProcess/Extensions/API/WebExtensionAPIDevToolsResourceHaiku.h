/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsResourceHaiku.h"
#include "WebExtensionAPIObject.h"

namespace WebKit {

// A resource of the inspected page: its address, type ("document",
// "script", "stylesheet", "image", "font", "media" or "other") and frame.
class WebExtensionAPIDevToolsResourceHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsResourceHaiku, devToolsResourceHaiku, Resource);

public:
    const String& url() const { return m_url; }
    const String& type() const { return m_type; }
    void getContent(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&&);
    void setContent(WebPageProxyIdentifier, const String& content, bool commit, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    void setDetails(const String& url, const String& type, const String& frameId)
    {
        m_url = url;
        m_type = type;
        m_frameId = frameId;
    }

private:
    String m_url;
    String m_type;
    String m_frameId;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsResourceHaiku, devToolsResourceHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
