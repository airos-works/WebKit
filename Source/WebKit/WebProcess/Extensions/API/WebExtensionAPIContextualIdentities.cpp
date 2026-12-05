/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIContextualIdentities.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <cmath>

namespace WebKit {

static bool validCookieStoreId(const String& cookieStoreId, String& exception)
{
    if (cookieStoreId.isEmpty() || cookieStoreId.length() > 64) {
        exception = toErrorString(nullString(), "cookieStoreId"_s, "it must be a cookie store identifier"_s);
        return false;
    }
    return true;
}

// name, color and icon strings of a details object; required ones for create().
static RefPtr<JSON::Object> identityDetails(RefPtr<JSON::Value> details, bool required, String& exception)
{
    RefPtr object = details ? details->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "details"_s, "an object is expected"_s);
        return nullptr;
    }
    Ref result = JSON::Object::create();
    for (auto key : { "name"_s, "color"_s, "icon"_s }) {
        RefPtr value = object->getValue(key);
        if (!value || value->isNull()) {
            if (required) {
                exception = toErrorString(nullString(), key, "it is required"_s);
                return nullptr;
            }
            continue;
        }
        if (value->type() != JSON::Value::Type::String) {
            exception = toErrorString(nullString(), key, "a string is expected"_s);
            return nullptr;
        }
        result->setString(key, value->asString());
    }
    return result;
}

void WebExtensionAPIContextualIdentities::get(const String& cookieStoreId, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!validCookieStoreId(cookieStoreId, exception))
        return;
    Ref arguments = JSON::Object::create();
    arguments->setString("cookieStoreId"_s, cookieStoreId);
    request("get"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::query(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    Ref arguments = JSON::Object::create();
    if (details && !details->isNull()) {
        RefPtr object = details->asObject();
        if (!object) {
            exception = toErrorString(nullString(), "details"_s, "an object is expected"_s);
            return;
        }
        if (RefPtr name = object->getValue("name"_s); name && !name->isNull()) {
            if (name->type() != JSON::Value::Type::String) {
                exception = toErrorString(nullString(), "name"_s, "a string is expected"_s);
                return;
            }
            arguments->setString("name"_s, name->asString());
        }
    }
    request("query"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::create(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr arguments = identityDetails(WTF::move(details), true, exception);
    if (!arguments)
        return;
    request("create"_s, arguments.releaseNonNull(), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::update(const String& cookieStoreId, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!validCookieStoreId(cookieStoreId, exception))
        return;
    RefPtr arguments = identityDetails(WTF::move(details), false, exception);
    if (!arguments)
        return;
    arguments->setString("cookieStoreId"_s, cookieStoreId);
    request("update"_s, arguments.releaseNonNull(), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::move(const String& cookieStoreIdsJSON, double position, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // One identifier or a list of them.
    RefPtr cookieStoreIds = JSON::Value::parseJSON(cookieStoreIdsJSON);
    Ref list = JSON::Array::create();
    if (cookieStoreIds && cookieStoreIds->type() == JSON::Value::Type::String)
        list->pushString(cookieStoreIds->asString());
    else if (RefPtr array = cookieStoreIds ? cookieStoreIds->asArray() : nullptr) {
        for (auto& entry : *array) {
            if (entry->type() != JSON::Value::Type::String) {
                exception = toErrorString(nullString(), "cookieStoreIds"_s, "it must be a string or an array of strings"_s);
                return;
            }
            list->pushString(entry->asString());
        }
    } else {
        exception = toErrorString(nullString(), "cookieStoreIds"_s, "it must be a string or an array of strings"_s);
        return;
    }
    if (!std::isfinite(position) || std::trunc(position) != position || position < -1) {
        exception = toErrorString(nullString(), "position"_s, "it must be an integer of -1 or more"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setArray("cookieStoreIds"_s, WTF::move(list));
    arguments->setDouble("position"_s, position);
    request("move"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::remove(const String& cookieStoreId, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!validCookieStoreId(cookieStoreId, exception))
        return;
    Ref arguments = JSON::Object::create();
    arguments->setString("cookieStoreId"_s, cookieStoreId);
    request("remove"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::getSupportedColors(Ref<WebExtensionCallbackHandler>&& callback)
{
    request("getSupportedColors"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::getSupportedIcons(Ref<WebExtensionCallbackHandler>&& callback)
{
    request("getSupportedIcons"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPIContextualIdentities::request(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ContextualIdentitiesQueryHaiku(method, arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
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
        }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPIContextualIdentities::onCreated()
{
    if (!m_onCreated)
        m_onCreated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ContextualIdentitiesOnCreated);
    return *m_onCreated;
}

WebExtensionAPIEvent& WebExtensionAPIContextualIdentities::onUpdated()
{
    if (!m_onUpdated)
        m_onUpdated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ContextualIdentitiesOnUpdated);
    return *m_onUpdated;
}

WebExtensionAPIEvent& WebExtensionAPIContextualIdentities::onRemoved()
{
    if (!m_onRemoved)
        m_onRemoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ContextualIdentitiesOnRemoved);
    return *m_onRemoved;
}

void WebExtensionContextProxy::dispatchContextualIdentitiesEventHaiku(WebExtensionEventListenerType type, const String& infoJSON)
{
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        auto& identities = namespaceObject.contextualIdentities();
        auto& event = type == WebExtensionEventListenerType::ContextualIdentitiesOnCreated ? identities.onCreated()
            : type == WebExtensionEventListenerType::ContextualIdentitiesOnUpdated ? identities.onUpdated() : identities.onRemoved();
        event.invokeListenersWithJSONArguments({ infoJSON });
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
