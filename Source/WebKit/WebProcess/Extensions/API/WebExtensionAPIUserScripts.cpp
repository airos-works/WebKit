/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIUserScripts.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionAPIScripting.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionRegisteredScriptParameters.h"
#include "WebExtensionRegisteredScriptParser.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

static std::expected<Vector<Ref<JSON::Object>>, String> objects(const JSON::Value* input)
{
    // JSON::Value only offers a mutable array view; nothing here modifies it.
    RefPtr array = input ? const_cast<JSON::Value*>(input)->asArray() : nullptr;
    if (!array)
        return makeUnexpected(toErrorString(nullString(), "scripts"_s, "an array of objects is expected"_s));
    if (array->length() > 1024)
        return makeUnexpected(toErrorString(nullString(), "scripts"_s, "it names too many scripts"_s));
    Vector<Ref<JSON::Object>> result;
    for (auto& item : *array) {
        RefPtr object = item->asObject();
        if (!object)
            return makeUnexpected(toErrorString(nullString(), "scripts"_s, "an array of objects is expected"_s));
        result.append(object.releaseNonNull());
    }
    return result;
}

// The filter's ids as stored, or nullopt for every user script.
static std::expected<std::optional<Vector<String>>, String> filterIdentifiers(const JSON::Value* input)
{
    if (!input || input->isNull())
        return std::optional<Vector<String>> { };
    RefPtr filter = const_cast<JSON::Value*>(input)->asObject();
    if (!filter)
        return makeUnexpected(toErrorString(nullString(), "filter"_s, "an object is expected"_s));
    RefPtr ids = filter->getValue("ids"_s);
    if (!ids || ids->isNull())
        return std::optional<Vector<String>> { };
    RefPtr array = ids->asArray();
    if (!array)
        return makeUnexpected(toErrorString(nullString(), "ids"_s, "an array of strings is expected"_s));
    Vector<String> result;
    for (auto& item : *array) {
        if (item->type() != JSON::Value::Type::String)
            return makeUnexpected(toErrorString(nullString(), "ids"_s, "an array of strings is expected"_s));
        result.append(makeString(webExtensionUserScriptPrefix, item->asString()));
    }
    return std::optional { WTF::move(result) };
}

static void completeVoid(Ref<WebExtensionCallbackHandler>&& callback, std::expected<void, WebExtensionError>&& result)
{
    if (!result) {
        callback->reportError(result.error());
        return;
    }
    callback->call();
}

void WebExtensionAPIUserScripts::registerScripts(RefPtr<JSON::Value> scripts, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    auto list = objects(scripts.get());
    if (!list) {
        outExceptionString = list.error();
        return;
    }
    auto parameters = parseWebExtensionUserScripts(*list, WebExtensionRegisteredScriptParseMode::Registration, WebExtensionUserScriptIdentifiers::FromAPI);
    if (!parameters) {
        outExceptionString = parameters.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingRegisterContentScripts(WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) mutable {
            completeVoid(WTF::move(callback), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPIUserScripts::updateScripts(RefPtr<JSON::Value> scripts, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    auto list = objects(scripts.get());
    if (!list) {
        outExceptionString = list.error();
        return;
    }
    auto parameters = parseWebExtensionUserScripts(*list, WebExtensionRegisteredScriptParseMode::Update, WebExtensionUserScriptIdentifiers::FromAPI);
    if (!parameters) {
        outExceptionString = parameters.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingUpdateRegisteredScripts(WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) mutable {
            completeVoid(WTF::move(callback), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPIUserScripts::unregisterScripts(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    auto identifiers = filterIdentifiers(filter.get());
    if (!identifiers) {
        outExceptionString = identifiers.error();
        return;
    }
    auto unregister = [protectedThis = Ref { *this }, callback = WTF::move(callback)](Vector<String>&& identifiers) mutable {
        // An empty list would mean every content script to the browser process.
        if (identifiers.isEmpty()) {
            callback->call();
            return;
        }
        auto contextIdentifier = protectedThis->extensionContext().identifier();
        WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingUnregisterContentScripts(WTF::move(identifiers)),
            [protectedThis = protectedThis.copyRef(), callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) mutable {
                completeVoid(WTF::move(callback), WTF::move(result));
            }, contextIdentifier);
    };
    if (*identifiers) {
        unregister(WTF::move(**identifiers));
        return;
    }
    // Every user script: find their identifiers first.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingGetRegisteredScripts({ }),
        [unregister = WTF::move(unregister)](std::expected<Vector<WebExtensionRegisteredScriptParameters>, WebExtensionError>&& result) mutable {
            Vector<String> identifiers;
            if (result) {
                for (auto& parameters : *result) {
                    if (isWebExtensionUserScriptIdentifier(parameters.identifier))
                        identifiers.append(parameters.identifier);
                }
            }
            unregister(WTF::move(identifiers));
        }, extensionContext().identifier());
}

void WebExtensionAPIUserScripts::getScripts(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    auto identifiers = filterIdentifiers(filter.get());
    if (!identifiers) {
        outExceptionString = identifiers.error();
        return;
    }
    // An empty list asks for every registered script.
    auto requested = identifiers->value_or(Vector<String> { });
    bool filtered = !!*identifiers;
    if (filtered && requested.isEmpty()) {
        Ref empty = JSON::Array::create();
        auto context = callback->globalContext();
        Protected<JSValueRef> value(context, fromJSON(context, RefPtr<JSON::Value> { WTF::move(empty) }));
        callback->call(value.get());
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingGetRegisteredScripts(WTF::move(requested)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<Vector<WebExtensionRegisteredScriptParameters>, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            Ref scripts = JSON::Array::create();
            for (auto& parameters : *result) {
                if (isWebExtensionUserScriptIdentifier(parameters.identifier))
                    scripts->pushObject(webExtensionUserScriptJSON(parameters, WebExtensionUserScriptIdentifiers::FromAPI));
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, RefPtr<JSON::Value> { WTF::move(scripts) }));
            callback->call(value.get());
        }, extensionContext().identifier());
}

static void sendWorldConfiguration(WebExtensionContextProxy& context, const String& method, const String& argument, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::UserScriptsWorldConfigurationHaiku(method, argument),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            if (result->isNull()) {
                callback->call();
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
            callback->call(value.get());
        }, context.identifier());
}

void WebExtensionAPIUserScripts::configureWorld(RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = properties ? properties->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "properties"_s, "an object is expected"_s);
        return;
    }
    for (auto key : { "csp"_s, "worldId"_s }) {
        if (RefPtr value = object->getValue(key); value && value->type() != JSON::Value::Type::String) {
            outExceptionString = toErrorString(nullString(), key, "a string is expected"_s);
            return;
        }
    }
    if (RefPtr value = object->getValue("messaging"_s); value && value->type() != JSON::Value::Type::Boolean) {
        outExceptionString = toErrorString(nullString(), "messaging"_s, "a boolean is expected"_s);
        return;
    }
    if (object->getString("worldId"_s).startsWith('_')) {
        outExceptionString = toErrorString(nullString(), "worldId"_s, "it cannot start with '_'"_s);
        return;
    }
    sendWorldConfiguration(extensionContext(), "configure"_s, object->toJSONString(), WTF::move(callback));
}

void WebExtensionAPIUserScripts::resetWorldConfiguration(const String& worldId, Ref<WebExtensionCallbackHandler>&& callback)
{
    sendWorldConfiguration(extensionContext(), "reset"_s, worldId.isNull() ? emptyString() : worldId, WTF::move(callback));
}

void WebExtensionAPIUserScripts::getWorldConfigurations(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendWorldConfiguration(extensionContext(), "get"_s, emptyString(), WTF::move(callback));
}

void WebExtensionAPIUserScripts::execute(RefPtr<JSON::Value> injection, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    webExtensionUserScriptsExecuteHaiku(extensionContext(), injection.get(), WTF::move(callback), outExceptionString);
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
