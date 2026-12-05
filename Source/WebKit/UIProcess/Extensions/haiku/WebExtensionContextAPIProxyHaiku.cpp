/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
// chrome.proxy.settings / browser.proxy.settings (Summit #329). The value is
// kept with the extension's state ("ProxySettings") and given to the browser
// (setExtensionProxyHandlerHaiku), which turns it into its own proxy settings:
// the extension installed last that set one controls the proxy, as in Chrome.
#include "config.h"
#include "WebExtensionContext.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtension.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionController.h"
#include "WebExtensionPermissionState.h"
#include "WebExtensionPrivacyControllerHaiku.h"
#include "WebExtensionStateHaiku.h"
#include <wtf/NeverDestroyed.h>

namespace WebKit {

static constexpr auto proxyStateKey = "ProxySettings"_s;

static Function<void(const String&, const String&, const String&, const String&)>& extensionProxyHandlerHaiku()
{
    static NeverDestroyed<Function<void(const String&, const String&, const String&, const String&)>> handler;
    return handler.get();
}

void setExtensionProxyHandlerHaiku(Function<void(const String& regularJSON, const String& regularExtension,
    const String& privateJSON, const String& privateExtension)>&& handler)
{
    extensionProxyHandlerHaiku() = WTF::move(handler);
}

void notifyExtensionProxyHaiku(const String& regularJSON, const String& regularExtension, const String& privateJSON, const String& privateExtension)
{
    if (auto& handler = extensionProxyHandlerHaiku())
        handler(regularJSON, regularExtension, privateJSON, privateExtension);
}

RefPtr<JSON::Object> WebExtensionContext::nativeProxyValue()
{
    if (!m_state || !isLoaded() || !hasPermission("proxy"_s))
        return nullptr;
    RefPtr saved = m_state->getObject(proxyStateKey);
    return saved ? saved->getObject("value"_s) : nullptr;
}

static std::expected<Ref<JSON::Object>, String> proxyDetails(const String& detailsJSON)
{
    if (detailsJSON.length() > 65536)
        return makeUnexpected("Proxy setting details exceed the size limit."_s);
    RefPtr value = JSON::Value::parseJSON(detailsJSON);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return makeUnexpected("Proxy setting details must be an object."_s);
    return object.releaseNonNull();
}

static String proxyAccessError(WebExtensionContext& context)
{
    if (!context.isLoaded() || !context.hasPermission("proxy"_s))
        return "The extension does not have the proxy permission."_s;
    if (!context.nativeInstallationOrder() || context.nativeInstallationIdentifier().isEmpty())
        return "The browser host has not supplied this extension's installation priority."_s;
    return { };
}

void WebExtensionContext::proxySettingsGet(const String& detailsJSON, CompletionHandler<void(String, String)>&& completion)
{
    if (auto error = proxyAccessError(*this); !error.isEmpty()) {
        completion({ }, WTF::move(error));
        return;
    }
    auto details = proxyDetails(detailsJSON);
    if (!details) {
        completion({ }, details.error());
        return;
    }
    bool incognito = (*details)->getBoolean("incognito"_s).value_or(false);
    if (incognito && !hasAccessToPrivateData()) {
        completion({ }, "The extension is not allowed in private browsing."_s);
        return;
    }
    completion(extensionController()->nativePrivacy().proxyDetails(*this, incognito)->toJSONString(), { });
}

void WebExtensionContext::proxySettingsUpdate(const String& operation, const String& detailsJSON, CompletionHandler<void(bool, String)>&& completion)
{
    if (auto error = proxyAccessError(*this); !error.isEmpty()) {
        completion(false, WTF::move(error));
        return;
    }
    if (operation != "set"_s && operation != "clear"_s) {
        completion(false, "Unknown proxy setting operation."_s);
        return;
    }
    auto details = proxyDetails(detailsJSON);
    if (!details) {
        completion(false, details.error());
        return;
    }
    // Chrome's scopes: "regular" (also private windows, for an extension
    // allowed in them) and "incognito_persistent"; one value serves both here.
    if (auto scope = (*details)->getString("scope"_s); !scope.isNull() && scope != "regular"_s && scope != "incognito_persistent"_s) {
        completion(false, "Proxy settings support the regular and incognito_persistent scopes only."_s);
        return;
    }
    RefPtr<JSON::Object> value;
    if (operation == "set"_s) {
        value = (*details)->getObject("value"_s);
        if (!value) {
            completion(false, "The proxy setting requires an object value."_s);
            return;
        }
        // PAC scripts are not supported by the browser's network stack.
        auto mode = value->getString("mode"_s), type = value->getString("proxyType"_s);
        if (mode == "pac_script"_s || type == "autoConfig"_s || mode == "auto_detect"_s || type == "autoDetect"_s) {
            completion(false, "Proxy auto-configuration (PAC, WPAD) is not supported; use fixed servers."_s);
            return;
        }
    }
    auto proposedState = stateWithWebExtensionPermissions(m_state.get(), nativePermissionState());
    if (!proposedState) {
        completion(false, proposedState.error());
        return;
    }
    if (value) {
        auto saved = JSON::Object::create();
        saved->setObject("value"_s, value.releaseNonNull());
        (*proposedState)->setObject(proxyStateKey, WTF::move(saved));
    } else
        (*proposedState)->remove(proxyStateKey);
    if (storageIsPersistent()) {
        if (auto saved = writeWebExtensionStateHaiku(stateFilePath(), proposedState->get()); !saved) {
            completion(false, "The proxy setting could not be saved. The live setting was not changed."_s);
            return;
        }
    }
    m_state = proposedState->ptr();
    extensionController()->nativePrivacy().refresh();
    completion(true, { });
}

RefPtr<WebExtensionContext> WebExtensionPrivacyControllerHaiku::proxyWinner(bool incognito)
{
    RefPtr<WebExtensionContext> result;
    auto contexts = m_controller.extensionContexts();
    for (Ref context : contexts) {
        if (!context->nativeInstallationOrder() || !context->nativeProxyValue() || (incognito && !context->hasAccessToPrivateData()))
            continue;
        if (!result || context->nativeInstallationOrder() > result->nativeInstallationOrder())
            result = context.ptr();
    }
    return result;
}

Ref<JSON::Object> WebExtensionPrivacyControllerHaiku::proxyDetails(WebExtensionContext& context, bool incognito)
{
    return proxyDetails(context, incognito, proxyWinner(incognito));
}

Ref<JSON::Object> WebExtensionPrivacyControllerHaiku::proxyDetails(WebExtensionContext& context, bool incognito, const RefPtr<WebExtensionContext>& winner)
{
    Ref result = JSON::Object::create();
    if (RefPtr value = winner ? winner->nativeProxyValue() : nullptr)
        result->setObject("value"_s, value.releaseNonNull());
    else {
        // Chrome's and Firefox's names for "the system's settings".
        auto systemValue = JSON::Object::create();
        systemValue->setString("mode"_s, "system"_s);
        systemValue->setString("proxyType"_s, "system"_s);
        result->setObject("value"_s, WTF::move(systemValue));
    }
    String control = "controllable_by_this_extension"_s;
    if (!context.nativeInstallationOrder() || (incognito && !context.hasAccessToPrivateData()))
        control = "not_controllable"_s;
    else if (winner.get() == &context)
        control = "controlled_by_this_extension"_s;
    else if (winner && winner->nativeInstallationOrder() > context.nativeInstallationOrder())
        control = "controlled_by_other_extensions"_s;
    result->setString("levelOfControl"_s, control);
    if (context.hasAccessToPrivateData())
        result->setBoolean("incognitoSpecific"_s, false);
    return result;
}

void WebExtensionPrivacyControllerHaiku::refreshProxy()
{
    RefPtr regular = proxyWinner(false), incognito = proxyWinner(true);
    auto valueOf = [](const RefPtr<WebExtensionContext>& context) {
        RefPtr value = context ? context->nativeProxyValue() : nullptr;
        return value ? value->toJSONString() : emptyString();
    };
    auto nameOf = [](const RefPtr<WebExtensionContext>& context) {
        return context ? context->extension().displayName() : emptyString();
    };
    String regularJSON = valueOf(regular), privateJSON = valueOf(incognito);
    String regularName = nameOf(regular), privateName = nameOf(incognito);
    String host = makeString(regularJSON, '\n', regularName, '\n', privateJSON, '\n', privateName);
    if (host != m_proxyHostState) {
        m_proxyHostState = host;
        notifyExtensionProxyHaiku(regularJSON, regularName, privateJSON, privateName);
    }
    HashSet<uint64_t> active;
    auto contexts = m_controller.extensionContexts();
    for (Ref context : contexts) {
        if (!context->isLoaded() || !context->hasPermission("proxy"_s))
            continue;
        auto identifier = context->identifier().toUInt64();
        active.add(identifier);
        String details = proxyDetails(context, false, regular)->toJSONString();
        auto previous = m_proxyEventDetails.find(identifier);
        if (previous != m_proxyEventDetails.end() && previous->value != details) {
            auto generation = context->nativePrivacyGeneration();
            context->wakeUpBackgroundContentIfNecessaryToFireEvents({ WebExtensionEventListenerType::PrivacyOnChange },
                [protectedContext = Ref { context }, generation, details] {
                    if (!protectedContext->isLoaded() || protectedContext->nativePrivacyGeneration() != generation
                        || !protectedContext->hasPermission("proxy"_s))
                        return;
                    protectedContext->sendToProcessesForEvent(WebExtensionEventListenerType::PrivacyOnChange,
                        Messages::WebExtensionContextProxy::DispatchPrivacyChanged("proxy.settings"_s, details));
                });
        }
        m_proxyEventDetails.set(identifier, WTF::move(details));
    }
    m_proxyEventDetails.removeIf([&](const auto& entry) { return !active.contains(entry.key); });
}

}
#endif
