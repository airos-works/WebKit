/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIUserScripts.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.userScripts. User scripts are registered scripts whose identifiers
// carry webExtensionUserScriptPrefix, so they share the scripting messages,
// the store and the injection of scripting.registerContentScripts().
class WebExtensionAPIUserScripts : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIUserScripts, userScripts, userScripts);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumExecutionWorld();
#endif
    void registerScripts(RefPtr<JSON::Value> scripts, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void updateScripts(RefPtr<JSON::Value> scripts, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void unregisterScripts(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getScripts(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    void configureWorld(RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void resetWorldConfiguration(const String& worldId, Ref<WebExtensionCallbackHandler>&&);
    void getWorldConfigurations(Ref<WebExtensionCallbackHandler>&&);
    void execute(RefPtr<JSON::Value> injection, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    // World configurations are kept by the browser process, which names each
    // USER_SCRIPT world after its configuration (WebExtensionUserScriptWorld.h).
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIUserScripts, userScripts);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
