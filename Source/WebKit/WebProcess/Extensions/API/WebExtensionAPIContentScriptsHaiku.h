/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIContentScriptsHaiku.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// Firefox's contentScripts for Manifest V2 extensions. A registration is a
// registered content script that does not persist (as in Firefox, it lasts
// while the extension is loaded), with inline code carried the way
// userScripts carries it; the scripting messages and injection are shared.
class WebExtensionAPIContentScriptsHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIContentScriptsHaiku, contentScriptsHaiku, contentScripts);

public:
    void registerScript(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIContentScriptsHaiku, contentScriptsHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
