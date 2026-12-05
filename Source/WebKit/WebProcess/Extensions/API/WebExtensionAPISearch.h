/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPISearch.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.search.query and Firefox's search.search/get. Each call becomes one
// SearchQueryHaiku message, which the UI process forwards to the host browser
// as a SEARCH browser command (with the tab, when one is named).
class WebExtensionAPISearch : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPISearch, search, search);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumDisposition();
#endif
    void query(RefPtr<JSON::Value> queryInfo, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void search(RefPtr<JSON::Value> searchProperties, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void get(Ref<WebExtensionCallbackHandler>&&);

private:
    void send(const String& method, RefPtr<JSON::Value> properties, ASCIILiteral textKey, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPISearch, search);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
