/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIReadingList.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.readingList: the browser's Reading List (the NAMESPACE browser
// command, namespace "readingList").
class WebExtensionAPIReadingList : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIReadingList, readingList, readingList);

public:
    void addEntry(RefPtr<JSON::Value> entry, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void removeEntry(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void updateEntry(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void query(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    WebExtensionAPIEvent& onEntryAdded();
    WebExtensionAPIEvent& onEntryRemoved();
    WebExtensionAPIEvent& onEntryUpdated();

private:
    void send(ASCIILiteral method, RefPtr<JSON::Value>, ASCIILiteral name, Ref<WebExtensionCallbackHandler>&&, String& exception);
    RefPtr<WebExtensionAPIEvent> m_onEntryAdded;
    RefPtr<WebExtensionAPIEvent> m_onEntryRemoved;
    RefPtr<WebExtensionAPIEvent> m_onEntryUpdated;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIReadingList, readingList);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
