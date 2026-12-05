/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIBookmarksHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.bookmarks. Every call becomes one BookmarksQueryHaiku message, which
// the UI process forwards to the host browser as a BOOKMARKS browser command;
// the host answers with JSON (BWebKitContext::RespondToBrowserCommandWithData).
class WebExtensionAPIBookmarksHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIBookmarksHaiku, bookmarksHaiku, bookmarks);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumFolderType();
    RefPtr<JSON::Object> enumBookmarkTreeNodeUnmodifiable();
    RefPtr<JSON::Object> enumBookmarkTreeNodeType();
    String constantRootNodeId() const;
    double constantMaxWriteOperationsPerHour() const;
    double constantMaxSustainedWriteOperationsPerMinute() const;
#endif
    void get(const String& idOrIdListJSON, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getChildren(const String& id, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getRecent(double numberOfItems, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getTree(Ref<WebExtensionCallbackHandler>&&);
    void getSubTree(const String& id, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void search(const String& queryJSON, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void create(RefPtr<JSON::Value> bookmark, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void move(const String& id, RefPtr<JSON::Value> destination, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void update(const String& id, RefPtr<JSON::Value> changes, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void remove(const String& id, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void removeTree(const String& id, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    WebExtensionAPIEvent& onCreated();
    WebExtensionAPIEvent& onRemoved();
    WebExtensionAPIEvent& onChanged();
    WebExtensionAPIEvent& onMoved();
    WebExtensionAPIEvent& onChildrenReordered();
    WebExtensionAPIEvent& onImportBegan();
    WebExtensionAPIEvent& onImportEnded();

private:
    void query(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);

    RefPtr<WebExtensionAPIEvent> m_onCreated;
    RefPtr<WebExtensionAPIEvent> m_onRemoved;
    RefPtr<WebExtensionAPIEvent> m_onChanged;
    RefPtr<WebExtensionAPIEvent> m_onMoved;
    RefPtr<WebExtensionAPIEvent> m_onChildrenReordered;
    RefPtr<WebExtensionAPIEvent> m_onImportBegan;
    RefPtr<WebExtensionAPIEvent> m_onImportEnded;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIBookmarksHaiku, bookmarksHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
