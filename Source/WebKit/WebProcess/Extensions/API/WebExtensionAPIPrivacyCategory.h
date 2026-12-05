/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPIPrivacyCategory.h"
#include "WebExtensionAPIPrivacySetting.h"
#include <wtf/HashMap.h>

namespace WebKit {
class WebExtensionAPIPrivacyCategory final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIPrivacyCategory, privacyCategory, privacyCategory);
public:
    bool isPropertyAllowed(const ASCIILiteral&, WebPage*);
    WebExtensionAPIPrivacySetting& networkPredictionEnabled() { return setting("networkPredictionEnabled"_s); }
    WebExtensionAPIPrivacySetting& webRTCIPHandlingPolicy() { return setting("webRTCIPHandlingPolicy"_s); }
    WebExtensionAPIPrivacySetting& hyperlinkAuditingEnabled() { return setting("hyperlinkAuditingEnabled"_s); }
    WebExtensionAPIPrivacySetting& autofillAddressEnabled() { return setting("autofillAddressEnabled"_s); }
    WebExtensionAPIPrivacySetting& autofillCreditCardEnabled() { return setting("autofillCreditCardEnabled"_s); }
    WebExtensionAPIPrivacySetting& autofillEnabled() { return setting("autofillEnabled"_s); }
    WebExtensionAPIPrivacySetting& passwordSavingEnabled() { return setting("passwordSavingEnabled"_s); }
    WebExtensionAPIPrivacySetting& peerConnectionEnabled() { return setting("peerConnectionEnabled"_s); }
    WebExtensionAPIPrivacySetting& httpsOnlyMode() { return setting("httpsOnlyMode"_s); }
    WebExtensionAPIPrivacySetting& globalPrivacyControl() { return setting("globalPrivacyControl"_s); }
    WebExtensionAPIPrivacySetting& tlsVersionRestriction() { return setting("tlsVersionRestriction"_s); }
    WebExtensionAPIPrivacySetting& alternateErrorPagesEnabled() { return setting("alternateErrorPagesEnabled"_s); }
    WebExtensionAPIPrivacySetting& safeBrowsingEnabled() { return setting("safeBrowsingEnabled"_s); }
    WebExtensionAPIPrivacySetting& safeBrowsingExtendedReportingEnabled() { return setting("safeBrowsingExtendedReportingEnabled"_s); }
    WebExtensionAPIPrivacySetting& searchSuggestEnabled() { return setting("searchSuggestEnabled"_s); }
    WebExtensionAPIPrivacySetting& spellingServiceEnabled() { return setting("spellingServiceEnabled"_s); }
    WebExtensionAPIPrivacySetting& translationServiceEnabled() { return setting("translationServiceEnabled"_s); }
    WebExtensionAPIPrivacySetting& thirdPartyCookiesAllowed() { return setting("thirdPartyCookiesAllowed"_s); }
    WebExtensionAPIPrivacySetting& doNotTrackEnabled() { return setting("doNotTrackEnabled"_s); }
    WebExtensionAPIPrivacySetting& referrersEnabled() { return setting("referrersEnabled"_s); }
    WebExtensionAPIPrivacySetting& protectedContentEnabled() { return setting("protectedContentEnabled"_s); }
    WebExtensionAPIPrivacySetting& topicsEnabled() { return setting("topicsEnabled"_s); }
    WebExtensionAPIPrivacySetting& fledgeEnabled() { return setting("fledgeEnabled"_s); }
    WebExtensionAPIPrivacySetting& adMeasurementEnabled() { return setting("adMeasurementEnabled"_s); }
    WebExtensionAPIPrivacySetting& relatedWebsiteSetsEnabled() { return setting("relatedWebsiteSetsEnabled"_s); }
    WebExtensionAPIPrivacySetting& cookieConfig() { return setting("cookieConfig"_s); }
    WebExtensionAPIPrivacySetting& resistFingerprinting() { return setting("resistFingerprinting"_s); }
    WebExtensionAPIPrivacySetting& firstPartyIsolate() { return setting("firstPartyIsolate"_s); }
    WebExtensionAPIPrivacySetting& trackingProtectionMode() { return setting("trackingProtectionMode"_s); }
    void dispatchChanged(const String& setting, const String& detailsJSON);
private:
    WebExtensionAPIPrivacyCategory(WebExtensionAPIObject& parent, const String& name)
        : WebExtensionAPIObject(parent), m_name(name)
    { setPropertyPath(name, &parent); }
    WebExtensionAPIPrivacySetting& setting(const String&);
    String m_name;
    HashMap<String, Ref<WebExtensionAPIPrivacySetting>> m_settings;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIPrivacyCategory, privacyCategory);
#endif
