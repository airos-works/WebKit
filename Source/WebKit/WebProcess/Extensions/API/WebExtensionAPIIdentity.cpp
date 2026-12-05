/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIIdentity.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionPackageFamily.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/URL.h>

namespace WebKit {

String WebExtensionAPIIdentity::getRedirectURL(const String& path)
{
    // The form of the package's browser: https://<id>.chromiumapp.org/, or
    // Firefox's https://<SHA-1 of the id>.extensions.allizom.org/, which
    // providers have registered for Firefox add-ons. The UI process ends a
    // flow at either (and at Firefox's loopback form).
    auto trimmed = path.startsWith('/') ? path.substring(1) : path;
    if (webExtensionPackageFamily(extensionContext().uniqueIdentifier()) == WebExtensionPackageFamily::Firefox)
        return makeString("https://"_s, webExtensionFirefoxRedirectHash(extensionContext().uniqueIdentifier()), ".extensions.allizom.org/"_s, trimmed);
    auto host = extensionContext().baseURL().host().convertToASCIILowercase();
    return makeString("https://"_s, host, ".chromiumapp.org/"_s, trimmed);
}

void WebExtensionAPIIdentity::getAuthToken(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/identity#method-getAuthToken
    Ref arguments = JSON::Object::create();
    if (details && details->type() != JSON::Value::Type::Null) {
        RefPtr object = details->asObject();
        if (!object) {
            exception = toErrorString(nullString(), "details"_s, "an object is expected"_s);
            return;
        }
        if (RefPtr interactive = object->getValue("interactive"_s)) {
            auto flag = interactive->asBoolean();
            if (!flag) {
                exception = toErrorString(nullString(), "interactive"_s, "a boolean is expected"_s);
                return;
            }
            arguments->setBoolean("interactive"_s, *flag);
        }
        if (RefPtr scopes = object->getValue("scopes"_s)) {
            RefPtr array = scopes->asArray();
            if (!array) {
                exception = toErrorString(nullString(), "scopes"_s, "an array of strings is expected"_s);
                return;
            }
            for (auto& scope : *array) {
                if (scope->asString().isEmpty()) {
                    exception = toErrorString(nullString(), "scopes"_s, "an array of strings is expected"_s);
                    return;
                }
            }
            arguments->setArray("scopes"_s, array.releaseNonNull());
        }
        // account, enableGranularPermissions: Summit has no browser account,
        // and every granted scope is returned.
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::IdentityGetAuthTokenHaiku(arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            // {token, grantedScopes}: the promise's value; a callback gets
            // (token, grantedScopes).
            auto context = callback->globalContext();
            RefPtr value = JSON::Value::parseJSON(*result);
            RefPtr object = value ? value->asObject() : nullptr;
            if (!object) {
                callback->reportError("The sign-in did not return a token."_s);
                return;
            }
            if (callback->settlesPromise()) {
                Protected<JSValueRef> resultValue(context, fromJSON(context, WTF::move(value)));
                callback->call(resultValue.get());
                return;
            }
            Protected<JSValueRef> token(context, toJSValueRef(context, object->getString("token"_s)));
            Protected<JSValueRef> scopes(context, fromJSON(context, object->getValue("grantedScopes"_s)));
            callback->call(token.get(), scopes.get());
        }, extensionContext().identifier());
}

void WebExtensionAPIIdentity::removeCachedAuthToken(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = details ? details->asObject() : nullptr;
    auto token = object ? object->getString("token"_s) : String { };
    if (token.isNull()) {
        exception = toErrorString(nullString(), "details"_s, "an object with a token is expected"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::IdentityRemoveCachedAuthTokensHaiku(token),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)] {
            callback->call();
        }, extensionContext().identifier());
}

void WebExtensionAPIIdentity::clearAllCachedAuthTokens(Ref<WebExtensionCallbackHandler>&& callback)
{
    // A null token clears them all.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::IdentityRemoveCachedAuthTokensHaiku(nullString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)] {
            callback->call();
        }, extensionContext().identifier());
}

void WebExtensionAPIIdentity::getProfileUserInfo(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Summit has no browser account: what Chrome answers when nobody is
    // signed in to it.
    auto context = callback->globalContext();
    Protected<JSValueRef> value(context, JSValueMakeFromJSONString(context, toJSString("{\"email\":\"\",\"id\":\"\"}"_s).get()));
    callback->call(value.get());
}

void WebExtensionAPIIdentity::getAccounts(Ref<WebExtensionCallbackHandler>&& callback)
{
    auto context = callback->globalContext();
    Protected<JSValueRef> value(context, JSObjectMakeArray(context, 0, nullptr, nullptr));
    callback->call(value.get());
}

WebExtensionAPIEvent& WebExtensionAPIIdentity::onSignInChanged()
{
    // Never fires: there is no browser account to sign in to.
    if (!m_onSignInChanged)
        m_onSignInChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::IdentityOnSignInChanged);
    return *m_onSignInChanged;
}

void WebExtensionAPIIdentity::launchWebAuthFlow(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = details ? details->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "details"_s, "an object is expected"_s);
        return;
    }
    URL url { object->getString("url"_s) };
    if (!url.isValid() || !url.protocolIsInHTTPFamily()) {
        exception = toErrorString(nullString(), "url"_s, "an http or https URL is expected"_s);
        return;
    }
    bool interactive = false;
    if (RefPtr value = object->getValue("interactive"_s))
        interactive = value->asBoolean().value_or(false);
    // Chrome's options for a flow without interaction: whether it ends when
    // the page has loaded without reaching the redirect address (the
    // default), or waits for a script on the page to get there, and how
    // long it may take in all.
    bool abortOnLoad = true;
    if (RefPtr value = object->getValue("abortOnLoadForNonInteractive"_s))
        abortOnLoad = value->asBoolean().value_or(true);
    std::optional<uint32_t> timeout;
    if (RefPtr value = object->getValue("timeoutMsForNonInteractive"_s)) {
        auto milliseconds = value->asDouble();
        if (!milliseconds || !(*milliseconds >= 0)) {
            exception = toErrorString(nullString(), "timeoutMsForNonInteractive"_s, "a number of milliseconds is expected"_s);
            return;
        }
        timeout = clampTo<uint32_t>(*milliseconds);
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::IdentityLaunchWebAuthFlowHaiku(url, interactive, abortOnLoad, timeout),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call(toJSValueRef(callback->globalContext(), *result));
        }, extensionContext().identifier());
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
