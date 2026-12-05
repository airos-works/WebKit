/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsRecorderHaiku.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// devtools.recorder: there is no Recorder panel in Summit's tools.
class WebExtensionAPIDevToolsRecorderHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsRecorderHaiku, devToolsRecorderHaiku, recorder);

public:
    void registerRecorderExtensionPlugin(RefPtr<JSON::Value> plugin, const String& name, const String& mediaType, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void unregisterRecorderExtensionPlugin(RefPtr<JSON::Value> plugin, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void createView(const String& title, const String& pagePath, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsRecorderHaiku, devToolsRecorderHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
