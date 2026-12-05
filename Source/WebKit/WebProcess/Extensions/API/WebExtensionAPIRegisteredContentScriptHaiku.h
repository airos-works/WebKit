/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIRegisteredContentScriptHaiku.h"
#include "WebExtensionAPIObject.h"

namespace WebKit {

// The handle contentScripts.register() settles with; unregister() removes
// the registration (once).
class WebExtensionAPIRegisteredContentScriptHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIRegisteredContentScriptHaiku, registeredContentScriptHaiku, registeredContentScript);

public:
    void setIdentifier(const String& identifier) { m_identifier = identifier; }
    void unregister(Ref<WebExtensionCallbackHandler>&&);

private:
    String m_identifier;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIRegisteredContentScriptHaiku, registeredContentScriptHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
