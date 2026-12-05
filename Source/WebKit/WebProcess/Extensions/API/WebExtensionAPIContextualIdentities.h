/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIContextualIdentities.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// Firefox's contextualIdentities: the profile's containers, kept in the UI
// process (ContextualIdentitiesHaiku). Every call becomes one
// ContextualIdentitiesQueryHaiku message answered with JSON.
class WebExtensionAPIContextualIdentities : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIContextualIdentities, contextualIdentities, contextualIdentities);

public:
    void get(const String& cookieStoreId, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void query(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void create(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void update(const String& cookieStoreId, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void move(const String& cookieStoreIdsJSON, double position, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void remove(const String& cookieStoreId, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getSupportedColors(Ref<WebExtensionCallbackHandler>&&);
    void getSupportedIcons(Ref<WebExtensionCallbackHandler>&&);

    WebExtensionAPIEvent& onCreated();
    WebExtensionAPIEvent& onUpdated();
    WebExtensionAPIEvent& onRemoved();

private:
    void request(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);

    RefPtr<WebExtensionAPIEvent> m_onCreated;
    RefPtr<WebExtensionAPIEvent> m_onUpdated;
    RefPtr<WebExtensionAPIEvent> m_onRemoved;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIContextualIdentities, contextualIdentities);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
