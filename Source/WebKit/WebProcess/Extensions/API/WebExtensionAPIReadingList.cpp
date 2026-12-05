/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIReadingList.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

void WebExtensionAPIReadingList::send(ASCIILiteral method, RefPtr<JSON::Value> details, ASCIILiteral name, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = extensionNamespaceDetailsHaiku(WTF::move(details), name, true, exception);
    if (!object)
        return;
    // Chrome's types: url and title strings, hasBeenRead a boolean.
    for (auto key : { "url"_s, "title"_s }) {
        if (RefPtr value = object->getValue(key); value && value->type() != JSON::Value::Type::String) {
            exception = toErrorString(nullString(), key, "a string is expected"_s);
            return;
        }
    }
    if (RefPtr value = object->getValue("hasBeenRead"_s); value && value->type() != JSON::Value::Type::Boolean) {
        exception = toErrorString(nullString(), "hasBeenRead"_s, "a boolean is expected"_s);
        return;
    }
    bool needsURL = method != "query"_s;
    if (needsURL && object->getString("url"_s).isNull()) {
        exception = toErrorString(nullString(), "url"_s, "a string is expected"_s);
        return;
    }
    if (method == "addEntry"_s && (object->getString("title"_s).isNull() || !object->getBoolean("hasBeenRead"_s))) {
        exception = toErrorString(nullString(), "entry"_s, "it needs url, title and hasBeenRead"_s);
        return;
    }
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), makeString("readingList."_s, method), object.releaseNonNull(), WTF::move(callback));
}

void WebExtensionAPIReadingList::addEntry(RefPtr<JSON::Value> entry, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("addEntry"_s, WTF::move(entry), "entry"_s, WTF::move(callback), exception);
}

void WebExtensionAPIReadingList::removeEntry(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("removeEntry"_s, WTF::move(info), "info"_s, WTF::move(callback), exception);
}

void WebExtensionAPIReadingList::updateEntry(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("updateEntry"_s, WTF::move(info), "info"_s, WTF::move(callback), exception);
}

void WebExtensionAPIReadingList::query(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("query"_s, WTF::move(info), "info"_s, WTF::move(callback), exception);
}

WebExtensionAPIEvent& WebExtensionAPIReadingList::onEntryAdded()
{
    if (!m_onEntryAdded)
        m_onEntryAdded = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ReadingListOnEntryAddedHaiku);
    return *m_onEntryAdded;
}

WebExtensionAPIEvent& WebExtensionAPIReadingList::onEntryRemoved()
{
    if (!m_onEntryRemoved)
        m_onEntryRemoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ReadingListOnEntryRemovedHaiku);
    return *m_onEntryRemoved;
}

WebExtensionAPIEvent& WebExtensionAPIReadingList::onEntryUpdated()
{
    if (!m_onEntryUpdated)
        m_onEntryUpdated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ReadingListOnEntryUpdatedHaiku);
    return *m_onEntryUpdated;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
