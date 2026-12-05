/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIPrivacy.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <algorithm>
#include <wtf/text/MakeString.h>

namespace WebKit {
WebExtensionAPIPrivacyCategory& WebExtensionAPIPrivacy::network()
{
    if (!m_network)
        m_network = WebExtensionAPIPrivacyCategory::create(*this, "network"_s);
    return *m_network;
}
WebExtensionAPIPrivacyCategory& WebExtensionAPIPrivacy::services()
{
    if (!m_services)
        m_services = WebExtensionAPIPrivacyCategory::create(*this, "services"_s);
    return *m_services;
}
WebExtensionAPIPrivacyCategory& WebExtensionAPIPrivacy::websites()
{
    if (!m_websites)
        m_websites = WebExtensionAPIPrivacyCategory::create(*this, "websites"_s);
    return *m_websites;
}
bool WebExtensionAPIPrivacyCategory::isPropertyAllowed(const ASCIILiteral& name, WebPage*)
{
    if (!extensionContext().hasPermission("privacy"_s))
        return false;
    // Chrome's and Firefox's settings, each in its own category.
    static constexpr ASCIILiteral network[] { "networkPredictionEnabled"_s, "webRTCIPHandlingPolicy"_s, "peerConnectionEnabled"_s,
        "httpsOnlyMode"_s, "globalPrivacyControl"_s, "tlsVersionRestriction"_s };
    static constexpr ASCIILiteral services[] { "autofillAddressEnabled"_s, "autofillCreditCardEnabled"_s, "autofillEnabled"_s,
        "passwordSavingEnabled"_s, "alternateErrorPagesEnabled"_s, "safeBrowsingEnabled"_s, "safeBrowsingExtendedReportingEnabled"_s,
        "searchSuggestEnabled"_s, "spellingServiceEnabled"_s, "translationServiceEnabled"_s };
    static constexpr ASCIILiteral websites[] { "hyperlinkAuditingEnabled"_s, "thirdPartyCookiesAllowed"_s, "doNotTrackEnabled"_s,
        "referrersEnabled"_s, "protectedContentEnabled"_s, "topicsEnabled"_s, "fledgeEnabled"_s, "adMeasurementEnabled"_s,
        "relatedWebsiteSetsEnabled"_s, "cookieConfig"_s, "resistFingerprinting"_s, "firstPartyIsolate"_s, "trackingProtectionMode"_s };
    auto contains = [&](const auto& list) { return std::ranges::find(list, name) != std::end(list); };
    return (m_name == "network"_s && contains(network)) || (m_name == "services"_s && contains(services)) || (m_name == "websites"_s && contains(websites));
}

String WebExtensionAPIPrivacySetting::staticValueJSON() const
{
    // What Summit does, which no extension can change: no Privacy Sandbox
    // (Topics, FLEDGE, ad measurement, related website sets), none of
    // Google's services, no Do Not Track header (Summit sends Global Privacy
    // Control instead), referrers by the page's policy, WebRTC on, no
    // first-party isolation (Summit partitions storage per site instead).
    // Safe browsing is Summit's own phishing and malware lists, on unless the
    // user turns them off (the value does not follow that choice yet).
    static constexpr std::pair<ASCIILiteral, ASCIILiteral> values[] {
        { "network.peerConnectionEnabled"_s, "true"_s },
        { "network.tlsVersionRestriction"_s, "{\"minimum\":\"TLSv1.2\",\"maximum\":\"TLSv1.3\"}"_s },
        { "services.alternateErrorPagesEnabled"_s, "false"_s },
        { "services.safeBrowsingEnabled"_s, "true"_s },
        { "services.safeBrowsingExtendedReportingEnabled"_s, "false"_s },
        { "services.searchSuggestEnabled"_s, "false"_s },
        { "services.spellingServiceEnabled"_s, "false"_s },
        { "services.translationServiceEnabled"_s, "false"_s },
        { "websites.doNotTrackEnabled"_s, "false"_s },
        { "websites.referrersEnabled"_s, "true"_s },
        { "websites.protectedContentEnabled"_s, "false"_s },
        { "websites.topicsEnabled"_s, "false"_s },
        { "websites.fledgeEnabled"_s, "false"_s },
        { "websites.adMeasurementEnabled"_s, "false"_s },
        { "websites.relatedWebsiteSetsEnabled"_s, "false"_s },
        { "websites.firstPartyIsolate"_s, "false"_s },
    };
    for (auto& [name, value] : values) {
        if (m_setting == name)
            return value;
    }
    return { };
}

String WebExtensionAPIPrivacySetting::uiSettingName() const
{
    if (m_setting == "websites.cookieConfig"_s)
        return "websites.thirdPartyCookiesAllowed"_s;
    return m_setting;
}

RefPtr<JSON::Value> WebExtensionAPIPrivacySetting::toExtensionValue(bool value) const
{
    if (m_setting == "websites.cookieConfig"_s) {
        Ref object = JSON::Object::create();
        object->setString("behavior"_s, value ? "allow_all"_s : "reject_third_party"_s);
        object->setBoolean("nonPersistentCookies"_s, false);
        return object;
    }
    if (m_setting == "websites.trackingProtectionMode"_s || m_setting == "network.httpsOnlyMode"_s)
        return JSON::Value::create(value ? String { "always"_s } : String { "never"_s });
    return JSON::Value::create(value);
}

std::optional<bool> WebExtensionAPIPrivacySetting::fromExtensionValue(const JSON::Value& value, String& error) const
{
    if (m_setting == "websites.cookieConfig"_s) {
        RefPtr object = value.asObject();
        auto behavior = object ? object->getString("behavior"_s) : String();
        if (object && object->getBoolean("nonPersistentCookies"_s).value_or(false)) {
            error = "Session-only cookies are not supported."_s;
            return std::nullopt;
        }
        // Third-party cookies on, or blocked (cross-site tracking prevention).
        if (behavior.isNull() || behavior == "allow_all"_s)
            return true;
        if (behavior == "reject_third_party"_s || behavior == "reject_trackers"_s || behavior == "reject_trackers_and_partition_foreign"_s)
            return false;
        error = makeString("The cookie behavior '"_s, behavior, "' is not supported."_s);
        return std::nullopt;
    }
    if (m_setting == "websites.trackingProtectionMode"_s) {
        auto mode = value.asString();
        if (mode == "always"_s || mode == "never"_s)
            return mode == "always"_s;
        error = mode == "private_browsing"_s ? "Tracker blocking in private windows only is not supported."_s : "Invalid tracking protection mode."_s;
        return std::nullopt;
    }
    auto flag = value.asBoolean();
    if (!flag)
        error = "This privacy setting requires a boolean value."_s;
    return flag;
}

String WebExtensionAPIPrivacySetting::toExtensionDetails(const String& detailsJSON) const
{
    RefPtr parsed = JSON::Value::parseJSON(detailsJSON);
    RefPtr object = parsed ? parsed->asObject() : nullptr;
    auto flag = object ? object->getBoolean("value"_s) : std::nullopt;
    if (!flag)
        return detailsJSON;
    object->setValue("value"_s, toExtensionValue(*flag).releaseNonNull());
    return object->toJSONString();
}
WebExtensionAPIPrivacySetting& WebExtensionAPIPrivacyCategory::setting(const String& name)
{
    return m_settings.ensure(name, [&] { return WebExtensionAPIPrivacySetting::create(*this, m_name, name); }).iterator->value.get();
}
void WebExtensionAPIPrivacySetting::get(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!validateDictionary(details, "details"_s, { }, { { "incognito"_s, JSON::Value::Type::Boolean } }, exception))
        return;
    if (auto value = staticValueJSON(); !value.isNull()) {
        auto json = makeString("{\"value\":"_s, value, ",\"levelOfControl\":\"not_controllable\"}"_s);
        callback->call(JSValueMakeFromJSONString(callback->globalContext(), toJSString(json).get()));
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::PrivacyGet(uiSettingName(), details->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](String&& result, String&& error) {
            if (!error.isEmpty() || result.isNull()) {
                callback->reportError(error.isEmpty() ? "The privacy setting context is unavailable."_s : error);
                return;
            }
            callback->call(JSValueMakeFromJSONString(callback->globalContext(), toJSString(protectedThis->toExtensionDetails(result)).get()));
        }, extensionContext().identifier());
}
void WebExtensionAPIPrivacySetting::set(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    update("set"_s, WTF::move(details), WTF::move(callback), exception);
}
void WebExtensionAPIPrivacySetting::clear(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    update("clear"_s, WTF::move(details), WTF::move(callback), exception);
}
void WebExtensionAPIPrivacySetting::update(const String& operation, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    bool stringValue = m_setting == "network.webRTCIPHandlingPolicy"_s || m_setting == "websites.trackingProtectionMode"_s || m_setting == "network.httpsOnlyMode"_s;
    bool objectValue = m_setting == "proxy.settings"_s || m_setting == "websites.cookieConfig"_s || m_setting == "network.tlsVersionRestriction"_s;
    if (!validateDictionary(details, "details"_s, operation == "set"_s ? Vector<String> { "value"_s } : Vector<String> { }, {
        { "scope"_s, JSON::Value::Type::String },
        { "value"_s, stringValue ? JSON::Value::Type::String : objectValue ? JSON::Value::Type::Object : JSON::Value::Type::Boolean },
    }, exception))
        return;
    RefPtr object = details->asObject();
    if (auto value = staticValueJSON(); !value.isNull()) {
        // Clearing, or setting what it is, changes nothing; anything else
        // this browser cannot do.
        RefPtr requested = object ? object->getValue("value"_s) : nullptr;
        if (operation == "set"_s && (!requested || requested->toJSONString() != value))
            callback->reportError("This browser does not let extensions change this setting."_s);
        else
            callback->call();
        return;
    }
    RefPtr sentValue = JSON::Value::parseJSON(object->toJSONString());
    Ref sent = *sentValue->asObject();
    if (operation == "set"_s && m_setting != "proxy.settings"_s && m_setting != "network.webRTCIPHandlingPolicy"_s) {
        String error;
        auto flag = fromExtensionValue(*object->getValue("value"_s), error);
        if (!flag) {
            exception = error;
            return;
        }
        sent->setBoolean("value"_s, *flag);
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::PrivacyUpdate(uiSettingName(), operation, sent->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](bool success, String&& error) {
            if (!success) {
                callback->reportError(error.isEmpty() ? "The privacy setting context is unavailable."_s : error);
                return;
            }
            callback->call();
        }, extensionContext().identifier());
}
WebExtensionAPIEvent& WebExtensionAPIPrivacySetting::onChange()
{
    if (!m_onChange)
        m_onChange = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::PrivacyOnChange);
    return *m_onChange;
}
void WebExtensionAPIPrivacySetting::dispatchChanged(const String& detailsJSON)
{
    if (m_onChange)
        m_onChange->invokeListenersWithJSONArgument(toExtensionDetails(detailsJSON));
}
void WebExtensionAPIPrivacyCategory::dispatchChanged(const String& settingName, const String& detailsJSON)
{
    for (auto& entry : m_settings) {
        if (entry.value->uiSettingName() == settingName)
            entry.value->dispatchChanged(detailsJSON);
    }
}
void WebExtensionAPIPrivacy::dispatchChanged(const String& settingName, const String& detailsJSON)
{
    if (m_network)
        m_network->dispatchChanged(settingName, detailsJSON);
    if (m_websites)
        m_websites->dispatchChanged(settingName, detailsJSON);
    if (m_services)
        m_services->dispatchChanged(settingName, detailsJSON);
}
void WebExtensionContextProxy::dispatchPrivacyChanged(const String& settingName, const String& detailsJSON)
{
    if (settingName == "proxy.settings"_s) {
        if (hasPermission("proxy"_s))
            enumerateNamespaceObjects([&](auto& object) { object.proxy().dispatchChanged(detailsJSON); });
        return;
    }
    if (!hasPermission("privacy"_s))
        return;
    enumerateNamespaceObjects([&](auto& object) { object.privacy().dispatchChanged(settingName, detailsJSON); });
}
}
#endif
