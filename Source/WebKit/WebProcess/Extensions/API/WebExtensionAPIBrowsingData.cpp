/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIBrowsingData.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/URL.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

// Chrome's DataTypeSet, and Firefox's extra member.
static constexpr std::array dataTypes { "appcache"_s, "cache"_s, "cacheStorage"_s, "cookies"_s, "downloads"_s, "fileSystems"_s,
    "formData"_s, "history"_s, "indexedDB"_s, "localStorage"_s, "passwords"_s, "pluginData"_s, "serverBoundCertificates"_s,
    "serviceWorkers"_s, "webSQL"_s };

// The hosts of a list of origins (Chrome) or host names (Firefox).
static RefPtr<JSON::Array> hostList(const JSON::Object& options, ASCIILiteral key, bool origins, String& exception)
{
    RefPtr value = options.getValue(key);
    if (!value)
        return nullptr;
    RefPtr array = value->asArray();
    if (!array || !array->length()) {
        exception = toErrorString(nullString(), key, "a non-empty array of strings is expected"_s);
        return nullptr;
    }
    Ref hosts = JSON::Array::create();
    for (auto& item : *array) {
        auto text = item->asString();
        String host = origins ? URL { text }.host().toString() : text;
        if (host.isEmpty() || (origins && !URL { text }.protocolIsInHTTPFamily())) {
            exception = toErrorString(nullString(), key, origins ? "it must contain http or https origins"_s : "it must contain host names"_s);
            return nullptr;
        }
        hosts->pushString(host.convertToASCIILowercase());
    }
    return hosts;
}

void WebExtensionAPIBrowsingData::remove(RefPtr<JSON::Value> options, RefPtr<JSON::Value> dataToRemove, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = dataToRemove ? dataToRemove->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "dataToRemove"_s, "an object is expected"_s);
        return;
    }
    Ref types = JSON::Array::create();
    for (auto& [key, value] : *object) {
        if (std::ranges::find(dataTypes, key) == dataTypes.end()) {
            exception = toErrorString(nullString(), "dataToRemove"_s, "it has an unknown data type"_s);
            return;
        }
        if (value->asBoolean().value_or(false))
            types->pushString(key);
    }
    removeTypes(WTF::move(options), WTF::move(types), WTF::move(callback), exception);
}

void WebExtensionAPIBrowsingData::removeType(RefPtr<JSON::Value> options, ASCIILiteral type, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    Ref types = JSON::Array::create();
    types->pushString(type);
    removeTypes(WTF::move(options), WTF::move(types), WTF::move(callback), exception);
}

void WebExtensionAPIBrowsingData::removeTypes(RefPtr<JSON::Value> options, Ref<JSON::Array>&& types, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    double since = 0;
    if (RefPtr value = object->getValue("since"_s)) {
        auto number = value->asDouble();
        if (!number || !std::isfinite(*number) || *number < 0) {
            exception = toErrorString(nullString(), "since"_s, "a non-negative number is expected"_s);
            return;
        }
        since = *number;
    }
    arguments->setDouble("since"_s, since);
    RefPtr origins = hostList(*object, "origins"_s, true, exception);
    if (!exception.isEmpty())
        return;
    RefPtr hostnames = hostList(*object, "hostnames"_s, false, exception);
    if (!exception.isEmpty())
        return;
    RefPtr excluded = hostList(*object, "excludeOrigins"_s, true, exception);
    if (!exception.isEmpty())
        return;
    if (excluded && (origins || hostnames)) {
        exception = toErrorString(nullString(), "options"_s, "'origins' and 'excludeOrigins' cannot both be given"_s);
        return;
    }
    if (origins && hostnames) {
        for (auto& host : *hostnames)
            origins->pushValue(host.copyRef());
    }
    if (RefPtr hosts = origins ? origins : hostnames)
        arguments->setArray("hosts"_s, hosts.releaseNonNull());
    if (excluded)
        arguments->setArray("excludeHosts"_s, excluded.releaseNonNull());
    arguments->setArray("types"_s, WTF::move(types));
    // Chrome's originTypes: without it, ordinary web sites only. Summit has
    // no protected (hosted app) origins; extensions' own storage is not
    // browsing data here.
    if (RefPtr value = object->getValue("originTypes"_s)) {
        RefPtr originTypes = value->asObject();
        if (!originTypes) {
            exception = toErrorString(nullString(), "originTypes"_s, "an object is expected"_s);
            return;
        }
        Ref copy = JSON::Object::create();
        for (auto key : { "unprotectedWeb"_s, "protectedWeb"_s, "extension"_s }) {
            RefPtr member = originTypes->getValue(key);
            if (!member)
                continue;
            auto flag = member->asBoolean();
            if (!flag) {
                exception = toErrorString(nullString(), "originTypes"_s, makeString('\'', key, "' must be a boolean"_s));
                return;
            }
            copy->setBoolean(key, *flag);
        }
        arguments->setObject("originTypes"_s, WTF::move(copy));
    }
    // Firefox's: the data of one cookie store (a container's).
    if (RefPtr value = object->getValue("cookieStoreId"_s)) {
        if (value->type() != JSON::Value::Type::String) {
            exception = toErrorString(nullString(), "cookieStoreId"_s, "a string is expected"_s);
            return;
        }
        arguments->setString("cookieStoreId"_s, value->asString());
    }
    query("remove"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIBrowsingData::settings(Ref<WebExtensionCallbackHandler>&& callback)
{
    query("settings"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPIBrowsingData::query(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::BrowsingDataQueryHaiku(method, arguments->toJSONString()),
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

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
