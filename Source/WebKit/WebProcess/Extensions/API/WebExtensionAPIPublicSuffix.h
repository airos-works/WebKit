/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIPublicSuffix.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// browser.publicSuffix: answered in this process from the engine's list.
class WebExtensionAPIPublicSuffix : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIPublicSuffix, publicSuffix, publicSuffix);

public:
    bool isKnownSuffix(const String& hostname, String& outExceptionString);
    JSValueRef getKnownSuffix(JSContextRef, const String& hostname, String& outExceptionString);
    JSValueRef getDomain(JSContextRef, const String& hostname, RefPtr<JSON::Value> options, String& outExceptionString);
    RefPtr<JSON::Object> domainEncodings();
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIPublicSuffix, publicSuffix);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
