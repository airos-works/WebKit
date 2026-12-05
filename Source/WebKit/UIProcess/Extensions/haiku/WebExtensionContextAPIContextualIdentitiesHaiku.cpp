/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "ContextualIdentitiesHaiku.h"
#include "WebExtensionController.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionUtilities.h"
#include <wtf/JSONValues.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

// Firefox's contextualIdentities on the profile's containers. The containers
// are the browser's, not the extension's: what one extension creates, every
// extension and the browser's own menus see.
void WebExtensionContext::contextualIdentitiesQueryHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("contextualIdentities."_s, method, "()"_s);
    RefPtr controller = extensionController();
    if (!controller || !hasPermission("contextualIdentities"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "permission denied"_s));
        return;
    }
    auto containers = controller->nativeContainersHaiku();
    if (!containers) {
        // Firefox's answer when containers are turned off.
        completion(toWebExtensionError(apiName, nullString(), "Contextual identities are currently disabled"_s));
        return;
    }
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = value ? value->asObject() : nullptr;
    if (!arguments) {
        completion(toWebExtensionError(apiName, nullString(), "invalid arguments"_s));
        return;
    }
    auto container = [&](const String& cookieStoreId) -> std::optional<uint32_t> {
        auto session = parseWebExtensionCookieStoreIdentifier(cookieStoreId);
        auto identifier = session ? webExtensionContainerIdentifier(*session) : std::nullopt;
        if (!identifier || !containers->identity(*identifier)) {
            completion(toWebExtensionError(apiName, nullString(), makeString("Invalid contextual identity: "_s, cookieStoreId)));
            return std::nullopt;
        }
        return identifier;
    };
    auto answer = [&](std::expected<ContextualIdentitiesHaiku::Identity, String>&& result) {
        if (!result)
            completion(toWebExtensionError(apiName, nullString(), result.error()));
        else
            completion(contextualIdentityJSONHaiku(*result)->toJSONString());
    };

    if (method == "get"_s) {
        if (auto identifier = container(arguments->getString("cookieStoreId"_s)))
            answer(*containers->identity(*identifier));
        return;
    }
    if (method == "query"_s) {
        auto name = arguments->getString("name"_s);
        Ref list = JSON::Array::create();
        for (auto& identity : containers->identities()) {
            if (name.isNull() || identity.name == name)
                list->pushObject(contextualIdentityJSONHaiku(identity));
        }
        completion(list->toJSONString());
        return;
    }
    if (method == "create"_s) {
        answer(containers->createIdentity(arguments->getString("name"_s), arguments->getString("color"_s), arguments->getString("icon"_s)));
        return;
    }
    if (method == "update"_s) {
        if (auto identifier = container(arguments->getString("cookieStoreId"_s)))
            answer(containers->updateIdentity(*identifier, arguments->getString("name"_s), arguments->getString("color"_s), arguments->getString("icon"_s)));
        return;
    }
    if (method == "remove"_s) {
        if (auto identifier = container(arguments->getString("cookieStoreId"_s)))
            answer(containers->removeIdentity(*identifier));
        return;
    }
    if (method == "move"_s) {
        Vector<uint32_t> identifiers;
        if (RefPtr list = arguments->getArray("cookieStoreIds"_s)) {
            for (auto& entry : *list) {
                auto identifier = container(entry->asString());
                if (!identifier)
                    return;
                identifiers.append(*identifier);
            }
        }
        auto position = arguments->getDouble("position"_s).value_or(-1);
        auto result = containers->moveIdentities(identifiers, static_cast<int64_t>(position));
        if (!result)
            completion(toWebExtensionError(apiName, nullString(), result.error()));
        else
            completion(String { "null"_s });
        return;
    }
    if (method == "getSupportedColors"_s) {
        Ref list = JSON::Array::create();
        for (auto& [color, code] : ContextualIdentitiesHaiku::colors()) {
            Ref entry = JSON::Object::create();
            entry->setString("color"_s, color);
            entry->setString("colorCode"_s, code);
            list->pushObject(WTF::move(entry));
        }
        completion(list->toJSONString());
        return;
    }
    if (method == "getSupportedIcons"_s) {
        // No iconUrl: Summit has no icon images of its own to point at, and
        // extensions then draw their own (Multi-Account Containers does).
        Ref list = JSON::Array::create();
        for (auto& icon : ContextualIdentitiesHaiku::icons()) {
            Ref entry = JSON::Object::create();
            entry->setString("icon"_s, icon);
            entry->setString("iconUrl"_s, emptyString());
            list->pushObject(WTF::move(entry));
        }
        completion(list->toJSONString());
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
