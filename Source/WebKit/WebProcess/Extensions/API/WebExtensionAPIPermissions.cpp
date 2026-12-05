/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionAPIPermissions.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionMatchPattern.h"
#include "WebExtensionPackageFamilyHaiku.h"
#include "WebExtensionPermissionState.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <WebCore/UserGestureIndicator.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

template<typename Names, typename Origins>
static Ref<JSON::Object> permissionObject(const Names& names, const Origins& origins, bool firefoxPackage)
{
    auto object = JSON::Object::create();
    auto named = JSON::Array::create();
    auto hosts = JSON::Array::create();
    auto dataCollection = JSON::Array::create();
    static constexpr auto dataCollectionPrefix = "data_collection:"_s;
    for (auto& name : names) {
        // Firefox 140's data collection permissions have their own list.
        if (name.startsWith(dataCollectionPrefix))
            dataCollection->pushString(name.substring(dataCollectionPrefix.length()));
        else
            named->pushString(name);
    }
    for (auto& origin : origins)
        hosts->pushString(origin);
    object->setArray("permissions"_s, WTF::move(named));
    object->setArray("origins"_s, WTF::move(hosts));
    if (firefoxPackage || dataCollection->length())
        object->setArray("data_collection"_s, WTF::move(dataCollection));
    return object;
}

void WebExtensionAPIPermissions::getAll(Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::PermissionsGetAll(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](Vector<String> names, Vector<String> origins) {
        auto json = permissionObject(names, origins, isFirefoxWebExtensionPackage(protectedThis->extensionContext().uniqueIdentifier()))->toJSONString();
        auto context = callback->globalContext();
        Protected<JSValueRef> result(context, JSValueMakeFromJSONString(context, toJSString(json).get()));
        callback->call(result.get());
    }, extensionContext().identifier());
}

void WebExtensionAPIPermissions::contains(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto parsed = parseWebExtensionPermissionDetails(details.get());
    if (!parsed) {
        exception = parsed.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::PermissionsContains(parsed->permissions, parsed->origins), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<bool, WebExtensionError>&& result) {
        if (!result)
            callback->reportError(result.error());
        else
            callback->call(JSValueMakeBoolean(callback->globalContext(), *result));
    }, extensionContext().identifier());
}

void WebExtensionAPIPermissions::request(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto parsed = parseWebExtensionPermissionDetails(details.get());
    if (!parsed) {
        exception = parsed.error();
        return;
    }
    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    if (!userGesture) {
        callback->reportError(toWebExtensionError("permissions.request()"_s, nullString(), "a user gesture is required"_s).error());
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::PermissionsRequest(parsed->permissions, parsed->origins, userGesture), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<bool, WebExtensionError>&& result) {
        if (!result)
            callback->reportError(result.error());
        else
            callback->call(JSValueMakeBoolean(callback->globalContext(), *result));
    }, extensionContext().identifier());
}

void WebExtensionAPIPermissions::remove(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto parsed = parseWebExtensionPermissionDetails(details.get());
    if (!parsed) {
        exception = parsed.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::PermissionsRemove(parsed->permissions, parsed->origins), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<bool, WebExtensionError>&& result) {
        if (!result)
            callback->reportError(result.error());
        else
            callback->call(JSValueMakeBoolean(callback->globalContext(), *result));
    }, extensionContext().identifier());
}

static String checkHostAccessRequest(const JSON::Value* value)
{
    // Chrome's checks: an object with a tabId or a documentId (not both), and
    // a pattern, when given, that is a match pattern.
    RefPtr request = value ? value->asObject() : nullptr;
    if (!request)
        return "The request must be an object."_s;
    RefPtr tabId = request->getValue("tabId"_s);
    RefPtr documentId = request->getValue("documentId"_s);
    if (!tabId == !documentId)
        return "Must specify either 'documentId' or 'tabId'."_s;
    if (tabId && (!tabId->asDouble() || *tabId->asDouble() < 0))
        return "'tabId' must be a tab identifier."_s;
    if (documentId && documentId->asString().isEmpty())
        return "'documentId' must be a document identifier."_s;
    if (RefPtr pattern = request->getValue("pattern"_s)) {
        RefPtr matchPattern = WebExtensionMatchPattern::getOrCreate(pattern->asString());
        if (!matchPattern || !matchPattern->isSupported())
            return makeString("'"_s, pattern->asString(), "' is not a valid pattern."_s);
    }
    return { };
}

void WebExtensionAPIPermissions::addHostAccessRequest(RefPtr<JSON::Value> request, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Chrome shows the request on the extension's toolbar button; Summit has
    // no such indicator yet, so a valid request is accepted and nothing shows.
    if (auto error = checkHostAccessRequest(request.get()); !error.isNull()) {
        exception = error;
        return;
    }
    callback->call();
}

void WebExtensionAPIPermissions::removeHostAccessRequest(RefPtr<JSON::Value> request, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (auto error = checkHostAccessRequest(request.get()); !error.isNull()) {
        exception = error;
        return;
    }
    callback->call();
}

WebExtensionAPIEvent& WebExtensionAPIPermissions::onAdded()
{
    if (!m_onAdded)
        lazyInitialize(m_onAdded, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::PermissionsOnAdded));
    return *m_onAdded;
}

WebExtensionAPIEvent& WebExtensionAPIPermissions::onRemoved()
{
    if (!m_onRemoved)
        lazyInitialize(m_onRemoved, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::PermissionsOnRemoved));
    return *m_onRemoved;
}

void WebExtensionContextProxy::dispatchPermissionsEvent(WebExtensionEventListenerType type, HashSet<String> names, HashSet<String> origins)
{
    if (type != WebExtensionEventListenerType::PermissionsOnAdded && type != WebExtensionEventListenerType::PermissionsOnRemoved)
        return;
    auto json = permissionObject(names, origins, isFirefoxWebExtensionPackage(uniqueIdentifier()))->toJSONString();
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        auto& api = namespaceObject.permissions();
        auto& event = type == WebExtensionEventListenerType::PermissionsOnAdded ? api.onAdded() : api.onRemoved();
        // The existing event implementation snapshots listeners and creates a
        // fresh rooted object for each one, preserving listener isolation.
        event.invokeListenersWithJSONArgument(json);
    });
}

} // namespace WebKit

#endif
