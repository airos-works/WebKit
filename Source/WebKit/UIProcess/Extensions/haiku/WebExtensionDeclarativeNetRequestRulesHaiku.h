/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && ENABLE(CONTENT_EXTENSIONS)
#include <wtf/HashMap.h>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/Vector.h>
#include <expected>
#include <optional>

namespace WebKit {
struct WebExtensionDeclarativeNetRequestRulesetHaiku {
    String identifier;
    Ref<JSON::Array> rules;
    // Static (manifest) rulesets: leave out rules that cannot be represented
    // instead of failing the translation. Dynamic/session updates stay strict.
    bool skipUnsupportedRules { false };
    // Static rules updateStaticRules() disabled: left out, their ids still count.
    HashSet<double> disabledRuleIDs { };
};
struct WebExtensionDeclarativeNetRequestTranslationHaiku {
    String json;
    HashMap<String, HashSet<double>> identifiers;
    // The tabs the rules name in tabIds and excludedTabIds (-1: no tab).
    Vector<double> tabs;
    // The JSON of each of those tabs' rules (WebExtensionContext's loader).
    Vector<std::pair<double, String>> tabRules;
    size_t ruleCount { 0 };
    size_t skippedRuleCount { 0 };
};
struct WebExtensionDeclarativeNetRequestLimitsHaiku {
    size_t maximumRules { 300000 };
    size_t maximumOutputLength { 64 * 1024 * 1024 };
};
// Every input rule is validated. Unsupported actions/conditions fail the whole
// translation, except in rulesets marked skipUnsupportedRules, where such rules
// are counted and left out. Callers retain the previous rule list on error.
// reportMatchedRules tags each rule with its id and ruleset ("_identifier",
// "_rulesetIdentifier"), so WebCore reports the rules that match a load
// (ContentRuleListMatchedRule, for declarativeNetRequest.getMatchedRules).
// hostAccessPatterns (declarativeNetRequestWithHostAccess without access to
// every URL): the request-URL patterns of the hosts the extension may act
// on; every rule then applies only to requests to them, and to none when
// there are none. Without it the rules apply everywhere.
// tab: the rules as they apply in that tab (-1: to requests of no tab), for
// one of the tabs that rules name in tabIds or excludedTabIds (session rules
// only; static ones with them are skipped). Without it, as they apply in
// every tab no rule names: rules with tabIds are left out.
std::expected<WebExtensionDeclarativeNetRequestTranslationHaiku, String> translateDeclarativeNetRequestRulesHaiku(
    const Vector<WebExtensionDeclarativeNetRequestRulesetHaiku>&, WebExtensionDeclarativeNetRequestLimitsHaiku = { }, bool reportMatchedRules = false,
    const std::optional<Vector<String>>& hostAccessPatterns = std::nullopt, std::optional<double> tab = std::nullopt);
} // namespace WebKit
#endif
