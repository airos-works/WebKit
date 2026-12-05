/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "SummitFingerprintingWPE.h"

#if USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)

#include "APINavigationAction.h"
#include "APIPageConfiguration.h"
#include "APIWebsitePolicies.h"
#include "SummitFingerprinting.h"
#include "WebFrameProxy.h"
#include "WebKitNetworkSessionPrivate.h"
#include "WebPageProxy.h"
#include <WebCore/AdvancedPrivacyProtections.h>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <wtf/HashMap.h>
#include <wtf/RunLoop.h>
#include <wtf/glib/GUniquePtr.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

namespace {

// A network session's choices and secret, kept with the session object.
struct SessionFingerprinting {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(SessionFingerprinting);
public:
    // "*" (the default) and sites (lower-case host names, covering their
    // subdomains): 1 protected, 0 not.
    HashMap<String, int32_t> sites;
    std::optional<SummitFingerprintingSecret> secret;
};

GQuark sessionQuark()
{
    static GQuark quark = g_quark_from_static_string("summit-fingerprinting");
    return quark;
}

SessionFingerprinting* sessionFingerprinting(WebKitNetworkSession* session, bool create)
{
    if (!session)
        return nullptr;
    auto* state = static_cast<SessionFingerprinting*>(g_object_get_qdata(G_OBJECT(session), sessionQuark()));
    if (!state && create) {
        state = new SessionFingerprinting;
        g_object_set_qdata_full(G_OBJECT(session), sessionQuark(), state, [](gpointer data) {
            delete static_cast<SessionFingerprinting*>(data);
        });
    }
    return state;
}

// The site's choice (its own entry or a parent domain's), else the
// default; as WebViewContextHaiku::fingerprintingProtectionFor.
bool protects(const SessionFingerprinting& state, const String& host)
{
    // SUMMIT_FINGERPRINTING_PROTECTION=0 or 1 overrides the choices for
    // every site (testing).
    static const std::optional<bool> forced = []() -> std::optional<bool> {
        const char* value = getenv("SUMMIT_FINGERPRINTING_PROTECTION");
        if (!value || !*value)
            return std::nullopt;
        return strcmp(value, "0");
    }();
    if (forced)
        return *forced;
    String name = host.convertToASCIILowercase();
    while (!name.isEmpty()) {
        if (auto found = state.sites.find(name); found != state.sites.end())
            return found->value > 0;
        auto dot = name.find('.');
        if (dot == notFound)
            break;
        name = name.substring(dot + 1);
    }
    auto fallback = state.sites.find("*"_s);
    return fallback != state.sites.end() && fallback->value > 0;
}

bool isExtensionPage(WebPageProxy& page)
{
#if ENABLE(WK_WEB_EXTENSIONS)
    return !page.configuration().requiredWebExtensionBaseURL().isEmpty();
#else
    UNUSED_PARAM(page);
    return false;
#endif
}

} // namespace

RefPtr<API::WebsitePolicies> summitFingerprintingNavigationPolicies(WebKitNetworkSession* session, WebPageProxy& page, API::NavigationAction& action, API::WebsitePolicies* given)
{
    ASSERT(RunLoop::isMain());
    RefPtr<API::WebsitePolicies> policies = given;
    // Only main-frame http(s) navigations; never extension pages, nor
    // WebDriver's, whose tests compare exact pixels and values. Frames and
    // workers read with their top-level page's salt.
    if (!action.targetFrame() || !action.targetFrame()->isMainFrame() || page.isControlledByAutomation() || isExtensionPage(page))
        return policies;
    const auto& url = action.request().url();
    auto host = url.host().toString();
    auto* state = sessionFingerprinting(session, false);
    if (!url.protocolIsInHTTPFamily() || host.isEmpty() || !state || !protects(*state, host))
        return policies;
    if (!state->secret)
        state->secret = makeSummitFingerprintingSecret();
    // A copy: the policies the application gave may be shared.
    policies = policies ? policies->copy() : page.configuration().defaultWebsitePolicies().copy();
    // ScriptTrackingPrivacy: the scripts of known fingerprinters
    // (webkit_summit_fingerprinting_set_script_hosts) lose canvas, audio,
    // screen and the other WebKit script-tracking categories. Under
    // USE(SUMMIT) WebKit no longer adds it by itself.
    policies->setAdvancedPrivacyProtections(policies->advancedPrivacyProtections()
        | WebCore::AdvancedPrivacyProtections::FingerprintingProtections | WebCore::AdvancedPrivacyProtections::ScriptTrackingPrivacy);
    policies->setNoiseInjectionHashSalt(summitFingerprintingSalt(*state->secret, url));
    return policies;
}

} // namespace WebKit

using namespace WebKit;

extern "C" {

// Fingerprinting protection for the pages of a network session (#322, #323,
// #350), from their next main-frame navigation: site "*" sets the default (1
// protected, 0 not; none: not protected), a site (a host name, which covers
// its subdomains) its own choice (1 or 0); a negative value forgets the
// choice. As BWebKitContext::SetSitePermission("fingerprinting", ...) on
// air/OS. Main thread.
WEBKIT_API void webkit_summit_fingerprinting_set_site_policy(WebKitNetworkSession* session, const char* site, gint32 value)
{
    g_return_if_fail(WEBKIT_IS_NETWORK_SESSION(session));
    g_return_if_fail(site && *site);
    auto* state = sessionFingerprinting(session, true);
    auto name = String::fromUTF8(site).trim(isASCIIWhitespace<char16_t>).convertToASCIILowercase();
    if (name.isEmpty())
        return;
    if (value < 0)
        state->sites.remove(name);
    else
        state->sites.set(name, value);
}

// The known fingerprinting scripts' sites (resources/fingerprinting/
// script-sites.txt), a NULL-terminated array, for every web process (as
// BWebKitContext::SetFingerprintingScriptHosts). Main thread.
WEBKIT_API void webkit_summit_fingerprinting_set_script_hosts(const char* const* sites)
{
    Vector<String> list;
    for (auto* site = sites; site && *site; ++site)
        list.append(String::fromUTF8(*site));
    setSummitFingerprintingScriptHosts(list);
}

// The noise salt a protected page of the site in uri reads in the session
// (0 when it would not be protected), for the application's checks.
WEBKIT_API guint64 webkit_summit_fingerprinting_get_salt(WebKitNetworkSession* session, const char* uri)
{
    g_return_val_if_fail(WEBKIT_IS_NETWORK_SESSION(session), 0);
    URL url { String::fromUTF8(uri) };
    auto host = url.host().toString();
    auto* state = sessionFingerprinting(session, false);
    if (!url.protocolIsInHTTPFamily() || host.isEmpty() || !state || !protects(*state, host))
        return 0;
    if (!state->secret)
        state->secret = makeSummitFingerprintingSecret();
    return summitFingerprintingSalt(*state->secret, url);
}

} // extern "C"

#endif // USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)
