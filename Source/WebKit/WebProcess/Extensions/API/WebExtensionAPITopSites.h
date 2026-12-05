/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPITopSites.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// topSites.get: the most visited pages of history, from the browser
// (the HISTORY browser command's "topSites" method).
class WebExtensionAPITopSites : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPITopSites, topSites, topSites);

public:
    void get(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPITopSites, topSites);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
