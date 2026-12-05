/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIHistory.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.history. Every call becomes one HistoryQueryHaiku message, which the
// UI process forwards to the host browser as a HISTORY browser command; the
// host answers with JSON (BWebKitContext::RespondToBrowserCommandWithData).
class WebExtensionAPIHistory : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIHistory, history, history);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumTransitionType();
#endif
    void search(RefPtr<JSON::Value> query, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getVisits(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void addUrl(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void deleteUrl(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void deleteRange(RefPtr<JSON::Value> range, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void deleteAll(Ref<WebExtensionCallbackHandler>&&);

    WebExtensionAPIEvent& onVisited();
    WebExtensionAPIEvent& onVisitRemoved();
    WebExtensionAPIEvent& onTitleChanged();

private:
    void query(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);

    RefPtr<WebExtensionAPIEvent> m_onVisited;
    RefPtr<WebExtensionAPIEvent> m_onVisitRemoved;
    RefPtr<WebExtensionAPIEvent> m_onTitleChanged;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIHistory, history);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
