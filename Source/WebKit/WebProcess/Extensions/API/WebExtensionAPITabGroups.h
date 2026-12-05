/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPITabGroups.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.tabGroups (and Firefox's): the browser's tab groups, which the
// browser owns (BWebKitContext::SetBrowserWindowTabGroups). Reads and changes
// go to WebExtensionContext::tabGroupsHaiku; the events come from there.
class WebExtensionAPITabGroups : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPITabGroups, tabGroups, tabGroups);

public:
    double tabGroupIdentifierNone() const { return -1; }
    RefPtr<JSON::Object> colors();

    void get(double groupId, Ref<WebExtensionCallbackHandler>&&);
    void query(RefPtr<JSON::Value> queryInfo, Ref<WebExtensionCallbackHandler>&&);
    void update(double groupId, RefPtr<JSON::Value> updateProperties, Ref<WebExtensionCallbackHandler>&&);
    void move(double groupId, RefPtr<JSON::Value> moveProperties, Ref<WebExtensionCallbackHandler>&&);

    WebExtensionAPIEvent& onCreated();
    WebExtensionAPIEvent& onUpdated();
    WebExtensionAPIEvent& onRemoved();
    WebExtensionAPIEvent& onMoved();

private:
    RefPtr<WebExtensionAPIEvent> m_onCreated;
    RefPtr<WebExtensionAPIEvent> m_onUpdated;
    RefPtr<WebExtensionAPIEvent> m_onRemoved;
    RefPtr<WebExtensionAPIEvent> m_onMoved;
};

// Sends tabGroups.METHOD (and tabs.group/ungroup, as groupTabs and
// ungroupTabs) to the UI process; the callback gets the JSON answer.
void sendTabGroupsMessageHaiku(WebExtensionContextIdentifier, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPITabGroups, tabGroups);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
