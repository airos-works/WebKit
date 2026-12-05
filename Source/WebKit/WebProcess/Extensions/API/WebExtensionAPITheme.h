/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPITheme.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// Firefox's theme: each call travels as "summit.theme.METHOD" in the
// SidebarActionHaiku message (WebExtensionContextUIHaiku.cpp).
class WebExtensionAPITheme : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPITheme, theme, theme);

public:
    void getCurrent(JSContextRef, JSValueRef windowId, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void update(JSContextRef, JSValueRef windowIdOrTheme, JSValueRef theme, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void reset(JSContextRef, JSValueRef windowId, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    WebExtensionAPIEvent& onUpdated();
    WebExtensionAPIEvent* onUpdatedIfCreated() const { return m_onUpdated.get(); }

private:
    RefPtr<WebExtensionAPIEvent> m_onUpdated;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPITheme, theme);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
