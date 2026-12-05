/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPITabGroups.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

// The browser's tab groups (WebExtensionContext::tabGroupsHaiku), asked with
// the SidebarActionHaiku message as "tabGroups.METHOD". The answer is JSON.
void sendTabGroupsMessageHaiku(WebExtensionContextIdentifier context, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(makeString("tabGroups."_s, method), arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            if (result->isEmpty() || *result == "null"_s) {
                callback->call();
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
            callback->call(value.get());
        }, context);
}

// A details object, or none (undefined or null).
static RefPtr<JSON::Object> detailsObject(RefPtr<JSON::Value> details, ASCIILiteral name, bool required, String& exception)
{
    if (!details || details->type() == JSON::Value::Type::Null) {
        if (required)
            exception = toErrorString(nullString(), name, "an object is expected"_s);
        return required ? nullptr : RefPtr { JSON::Object::create() };
    }
    RefPtr object = details->asObject();
    if (!object)
        exception = toErrorString(nullString(), name, "an object is expected"_s);
    return object;
}

void WebExtensionAPITabGroups::get(double groupId, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setDouble("groupId"_s, groupId);
    sendTabGroupsMessageHaiku(extensionContext().identifier(), "get"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabGroups::query(RefPtr<JSON::Value> queryInfo, Ref<WebExtensionCallbackHandler>&& callback)
{
    String exception;
    RefPtr object = detailsObject(queryInfo, "queryInfo"_s, false, exception);
    if (!object) {
        callback->reportError(exception);
        return;
    }
    sendTabGroupsMessageHaiku(extensionContext().identifier(), "query"_s, object.releaseNonNull(), WTF::move(callback));
}

void WebExtensionAPITabGroups::update(double groupId, RefPtr<JSON::Value> updateProperties, Ref<WebExtensionCallbackHandler>&& callback)
{
    String exception;
    RefPtr object = detailsObject(updateProperties, "updateProperties"_s, true, exception);
    if (!object) {
        callback->reportError(exception);
        return;
    }
    object->setDouble("groupId"_s, groupId);
    sendTabGroupsMessageHaiku(extensionContext().identifier(), "update"_s, object.releaseNonNull(), WTF::move(callback));
}

void WebExtensionAPITabGroups::move(double groupId, RefPtr<JSON::Value> moveProperties, Ref<WebExtensionCallbackHandler>&& callback)
{
    String exception;
    RefPtr object = detailsObject(moveProperties, "moveProperties"_s, true, exception);
    if (!object) {
        callback->reportError(exception);
        return;
    }
    object->setDouble("groupId"_s, groupId);
    sendTabGroupsMessageHaiku(extensionContext().identifier(), "move"_s, object.releaseNonNull(), WTF::move(callback));
}

RefPtr<JSON::Object> WebExtensionAPITabGroups::colors()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/tabGroups#type-Color
    Ref object = JSON::Object::create();
    for (auto color : { "grey"_s, "blue"_s, "red"_s, "yellow"_s, "green"_s, "pink"_s, "purple"_s, "cyan"_s, "orange"_s })
        object->setString(String(color).convertToASCIIUppercase(), color);
    return object;
}

WebExtensionAPIEvent& WebExtensionAPITabGroups::onCreated()
{
    if (!m_onCreated)
        m_onCreated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabGroupsOnCreated);
    return *m_onCreated;
}

WebExtensionAPIEvent& WebExtensionAPITabGroups::onUpdated()
{
    if (!m_onUpdated)
        m_onUpdated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabGroupsOnUpdated);
    return *m_onUpdated;
}

WebExtensionAPIEvent& WebExtensionAPITabGroups::onRemoved()
{
    if (!m_onRemoved)
        m_onRemoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabGroupsOnRemoved);
    return *m_onRemoved;
}

WebExtensionAPIEvent& WebExtensionAPITabGroups::onMoved()
{
    if (!m_onMoved)
        m_onMoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabGroupsOnMoved);
    return *m_onMoved;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
