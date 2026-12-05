/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIContentScriptsHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionAPIRegisteredContentScriptHaiku.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionRegisteredScriptParameters.h"
#include "WebExtensionRegisteredScriptParser.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/URL.h>
#include <wtf/UUID.h>
#include <wtf/text/Base64.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

// Registrations share the scripting messages with scripting and userScripts
// under their own prefix: never stored (persistAcrossSessions is false) and
// never listed by userScripts.getScripts(). It is as long as
// webExtensionUserScriptPrefix, whose length the browser process strips from
// identifiers when it names inline sources.
static constexpr auto contentScriptsPrefix = "_cs:"_s;
static_assert(contentScriptsPrefix.length() == webExtensionUserScriptPrefix.length());

void WebExtensionAPIContentScriptsHaiku::registerScript(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/contentScripts/register

    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "contentScriptOptions"_s, "an object is expected"_s);
        return;
    }

    // RegisteredContentScriptOptions as a userScripts RegisteredUserScript,
    // whose parser already takes js as [{file} | {code}].
    Ref script = JSON::Object::create();
    script->setString("id"_s, "contentScript"_s);
    for (auto key : { "matches"_s, "excludeMatches"_s, "includeGlobs"_s, "excludeGlobs"_s, "js"_s, "allFrames"_s, "runAt"_s })
        if (RefPtr value = object->getValue(key))
            script->setValue(key, value.releaseNonNull());
    // ISOLATED (Firefox 128+) is the content script world, as no world is.
    if (RefPtr world = object->getValue("world"_s)) {
        if (world->type() != JSON::Value::Type::String || (world->asString() != "MAIN"_s && world->asString() != "ISOLATED"_s)) {
            outExceptionString = toErrorString(nullString(), "world"_s, "it must specify either 'ISOLATED' or 'MAIN'"_s);
            return;
        }
        if (world->asString() == "MAIN"_s)
            script->setString("world"_s, "MAIN"_s);
    }

    // css: [{file} | {code}]. Inline style sheets go as data: URLs, which the
    // extension's resource loader decodes.
    std::optional<Vector<String>> styleSheets;
    if (RefPtr css = object->getValue("css"_s)) {
        RefPtr array = css->asArray();
        if (!array) {
            outExceptionString = toErrorString(nullString(), "css"_s, "an array of style sheet sources is expected"_s);
            return;
        }
        Vector<String> paths;
        for (auto& item : *array) {
            RefPtr source = item->asObject();
            RefPtr file = source ? source->getValue("file"_s) : nullptr;
            RefPtr code = source ? source->getValue("code"_s) : nullptr;
            if (!source || !file == !code || (file && file->type() != JSON::Value::Type::String) || (code && code->type() != JSON::Value::Type::String)) {
                outExceptionString = toErrorString(nullString(), "css"_s, "each source must have exactly one of 'file' and 'code' as a string"_s);
                return;
            }
            if (file)
                paths.append(file->asString());
            else
                paths.append(makeString("data:text/css;charset=utf-8;base64,"_s, base64EncodeToString(byteCast<uint8_t>(makeUTF8CString(code->asString()).span()))));
        }
        styleSheets = WTF::move(paths);
    }

    bool hasScripts = false;
    if (RefPtr js = script->getValue("js"_s)) {
        RefPtr array = js->asArray();
        hasScripts = array && array->length();
    }
    if (!hasScripts && (!styleSheets || styleSheets->isEmpty())) {
        outExceptionString = toErrorString(nullString(), "contentScriptOptions"_s, "it must specify at least one script or style sheet"_s);
        return;
    }
    // Without scripts, the registration-mode check that js is not empty does
    // not apply; matches still has to name a page.
    auto mode = hasScripts ? WebExtensionRegisteredScriptParseMode::Registration : WebExtensionRegisteredScriptParseMode::Update;
    if (!hasScripts) {
        RefPtr matches = script->getValue("matches"_s);
        RefPtr array = matches ? matches->asArray() : nullptr;
        if (!array || !array->length()) {
            outExceptionString = toErrorString(nullString(), "matches"_s, "it must specify at least one match pattern"_s);
            return;
        }
    }

    auto parsed = parseWebExtensionUserScripts({ script }, mode, WebExtensionUserScriptIdentifiers::FromAPI);
    if (!parsed) {
        outExceptionString = parsed.error();
        return;
    }
    auto parameters = WTF::move(parsed->first());
    parameters.identifier = makeString(contentScriptsPrefix, createVersion4UUIDString());
    parameters.persistent = false;
    if (!parameters.world)
        parameters.world = WebExtensionContentWorldType::ContentScript;
    if (!hasScripts)
        parameters.userScriptSources = std::nullopt;
    parameters.css = WTF::move(styleSheets);
    // cssOrigin: the style sheets as the user's or the page author's.
    if (RefPtr origin = object->getValue("cssOrigin"_s)) {
        auto value = origin->asString();
        if (value == "user"_s)
            parameters.styleLevel = WebCore::UserStyleLevel::User;
        else if (value == "author"_s)
            parameters.styleLevel = WebCore::UserStyleLevel::Author;
        else {
            outExceptionString = toErrorString(nullString(), "cssOrigin"_s, "it must be either 'user' or 'author'"_s);
            return;
        }
    }
    // cookieStoreId: a store or a list of stores whose tabs it runs in.
    if (RefPtr store = object->getValue("cookieStoreId"_s)) {
        Vector<String> stores;
        if (auto single = store->asString(); !single.isNull())
            stores.append(single);
        else if (RefPtr list = store->asArray()) {
            for (Ref item : *list) {
                if (item->type() != JSON::Value::Type::String) {
                    outExceptionString = toErrorString(nullString(), "cookieStoreId"_s, "it must be a string or an array of strings"_s);
                    return;
                }
                stores.append(item->asString());
            }
        } else {
            outExceptionString = toErrorString(nullString(), "cookieStoreId"_s, "it must be a string or an array of strings"_s);
            return;
        }
        parameters.cookieStoreIdentifiers = WTF::move(stores);
    }
    // matchOriginAsFallback (Firefox 128+) also covers about:blank, data:
    // and blob: frames; matchAboutBlank covers about:blank and srcdoc.
    if (object->getBoolean("matchOriginAsFallback"_s).value_or(false))
        parameters.matchParentFrame = WebCore::UserContentMatchParentFrame::ForOpaqueOrigins;
    else if (object->getBoolean("matchAboutBlank"_s).value_or(false))
        parameters.matchParentFrame = WebCore::UserContentMatchParentFrame::ForAboutBlank;

    auto identifier = parameters.identifier;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingRegisterContentScripts({ WTF::move(parameters) }),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), identifier = WTF::move(identifier)](std::expected<void, WebExtensionError>&& result) mutable {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            Ref handle = WebExtensionAPIRegisteredContentScriptHaiku::create(protectedThis.get());
            handle->setIdentifier(identifier);
            callback->call(toJS(callback->globalContext(), handle.ptr()));
        }, extensionContext().identifier());
}

void WebExtensionAPIRegisteredContentScriptHaiku::unregister(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/contentScripts/RegisteredContentScript/unregister

    // An empty list would mean every content script to the browser process.
    if (m_identifier.isEmpty()) {
        callback->call();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ScriptingUnregisterContentScripts({ std::exchange(m_identifier, String { }) }),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) mutable {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call();
        }, extensionContext().identifier());
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
