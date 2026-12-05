/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIPower.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.power: the browser keeps the screen on while an extension asks
// (the NAMESPACE browser command, namespace "power").
class WebExtensionAPIPower : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIPower, power, power);

public:
    void requestKeepAwake(const String& level, String& outExceptionString);
    void releaseKeepAwake();
    void reportActivity(Ref<WebExtensionCallbackHandler>&&);
    RefPtr<JSON::Object> levels();
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIPower, power);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
