/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDeclarativeContentEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// declarativeContent.onPageChanged: rules, no listeners (Chrome's
// declarative events). Merge note: if WebExtensionAPIEvent gains generic
// addRules/removeRules/getRules, this object can stay as it is.
class WebExtensionAPIDeclarativeContentEvent : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDeclarativeContentEvent, declarativeContentEvent, onPageChanged);

public:
    void addRules(JSContextRef, JSValueRef rules, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void removeRules(JSContextRef, JSValueRef ruleIdentifiers, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getRules(JSContextRef, JSValueRef ruleIdentifiers, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    void addListener(JSContextRef, JSValueRef listener, String& outExceptionString);
    void removeListener(JSContextRef, JSValueRef listener);
    bool hasListener(JSContextRef, JSValueRef listener);

private:
    RefPtr<JSON::Array> identifiers(JSContextRef, JSValueRef, String& exception);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDeclarativeContentEvent, declarativeContentEvent);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
