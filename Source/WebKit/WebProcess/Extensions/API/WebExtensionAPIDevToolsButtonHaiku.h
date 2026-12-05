/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsButtonHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// A status bar button of an extension's panel: in the tools window's bar
// while its panel shows.
class WebExtensionAPIDevToolsButtonHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsButtonHaiku, devToolsButtonHaiku, Button);

public:
    void update(WebPageProxyIdentifier, const String& iconPath, const String& tooltipText, bool disabled, String& outExceptionString);
    WebExtensionAPIEvent& onClicked();

    uint64_t identifier() const { return m_identifier; }
    void setIdentifier(uint64_t identifier) { m_identifier = identifier; }

private:
    uint64_t m_identifier { 0 };
    RefPtr<WebExtensionAPIEvent> m_onClicked;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsButtonHaiku, devToolsButtonHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
