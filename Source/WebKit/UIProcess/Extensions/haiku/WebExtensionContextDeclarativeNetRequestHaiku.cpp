/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "APIContentRuleList.h"
#include "APIContentRuleListStore.h"
#include "APIData.h"
#include "WebExtensionConstants.h"
#include "WebExtensionController.h"
#include "WebExtensionDeclarativeNetRequestRulesHaiku.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTab.h"
#include "WebPageProxy.h"
#include "WebUserContentControllerProxy.h"
#include "WebExtensionUtilities.h"
#include <algorithm>
#include <cmath>
#include <wtf/NeverDestroyed.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/RunLoop.h>
#include <wtf/UUID.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/MakeString.h>

namespace WebKit {
namespace {
struct RulesetSource { String identifier; String json; HashSet<double> disabledRuleIDs { }; };
using Translation = std::expected<WebExtensionDeclarativeNetRequestTranslationHaiku, String>;
constexpr size_t maximumSourceLength = 64 * 1024 * 1024;
constexpr auto sessionRulesetID = "_session"_s;
constexpr auto dynamicRulesetID = "_dynamic"_s;
// Per static ruleset, the ids of the rules updateStaticRules() disabled.
constexpr auto declarativeNetRequestDisabledStaticRulesStateKeyHaiku = "DeclarativeNetRequestDisabledStaticRulesHaiku"_s;
// The rules of a stored list that match with a regular expression.
HashSet<double> regexRuleIDs(const JSON::Array& rules)
{
    HashSet<double> identifiers;
    for (Ref rule : rules) {
        RefPtr object = rule->asObject();
        RefPtr condition = object ? object->getObject("condition"_s) : nullptr;
        auto identifier = object ? object->getDouble("id"_s) : std::nullopt;
        if (condition && identifier && condition->find("regexFilter"_s) != condition->end())
            identifiers.add(*identifier);
    }
    return identifiers;
}
struct RegexRuleIDs { HashSet<double> session, dynamic; };
void discardRuleFile(String path)
{
    if (!path.isEmpty())
        API::ContentRuleListStore::defaultStoreSingleton().removeContentRuleListFile(WTF::move(path), [](std::error_code) { });
}
// The request-URL patterns (WebCore's URL-filter syntax, as the translator's
// domain patterns) of the hosts an extension's host permissions grant; none
// when they grant every URL.
std::optional<Vector<String>> hostAccessRequestPatterns(WebExtensionContext& context)
{
    Vector<String> patterns;
    auto append = [](StringBuilder& builder, StringView text) {
        for (auto character : text.codeUnits()) {
            if (!isASCIIAlphanumeric(character) && character != '.' && character != '-' && character != '_')
                return false;
            if (character == '.')
                builder.append('\\');
            builder.append(toASCIILower(character));
        }
        return true;
    };
    for (Ref pattern : context.currentPermissionMatchPatterns()) {
        if (pattern->matchesAllURLs())
            return std::nullopt;
        auto scheme = pattern->scheme();
        auto host = pattern->host();
        if (host.isEmpty() || scheme == "file"_s)
            continue;
        StringBuilder builder;
        builder.append('^');
        if (scheme == "*"_s)
            builder.append("[^:]+"_s);
        else if (!append(builder, scheme))
            continue;
        builder.append("://+"_s);
        if (host == "*"_s)
            builder.append("[^:/]+"_s);
        else {
            StringView name = host;
            if (host.startsWith("*."_s)) {
                builder.append("([^:/]+\\.)?"_s);
                name = name.substring(2);
            }
            if (!append(builder, name))
                continue;
        }
        // The pattern's path is not kept: the host is what grants access.
        builder.append("[:/]"_s);
        patterns.append(builder.toString());
    }
    return patterns;
}

void translateRules(Vector<RulesetSource>&& input, bool reportMatchedRules, std::optional<Vector<String>>&& hostAccessPatterns, CompletionHandler<void(Translation&&)>&& completion)
{
    static NeverDestroyed<Ref<WorkQueue>> queue(WorkQueue::create("WebKit DNR translation"_s));
    Vector<RulesetSource> sources;
    for (auto& source : input)
        sources.append({ source.identifier.isolatedCopy(), source.json.isolatedCopy(), WTF::move(source.disabledRuleIDs) });
    // The completion owns engine references on main. Move it through this
    // worker without invoking or copying it, and destroy it only on main.
    if (hostAccessPatterns) {
        for (auto& pattern : *hostAccessPatterns)
            pattern = pattern.isolatedCopy();
    }
    queue.get()->dispatch([sources = WTF::move(sources), reportMatchedRules, hostAccessPatterns = WTF::move(hostAccessPatterns), completion = WTF::move(completion)]() mutable {
        auto translate = [&](std::optional<double> tab) -> Translation {
            Vector<WebExtensionDeclarativeNetRequestRulesetHaiku> rulesets;
            size_t length = 0;
            for (auto& source : sources) {
                if (source.json.length() > maximumSourceLength - length)
                    return makeUnexpected("DNR ruleset source size limit exceeded."_s);
                length += source.json.length();
                auto json = JSON::Value::parseJSON(source.json);
                auto array = json ? json->asArray() : nullptr;
                if (!array)
                    return makeUnexpected(makeString("Ruleset must contain a valid JSON array: "_s, source.identifier));
                bool isStatic = source.identifier != sessionRulesetID && source.identifier != dynamicRulesetID;
                rulesets.append({ source.identifier, array.releaseNonNull(), isStatic, source.disabledRuleIDs });
            }
            return translateDeclarativeNetRequestRulesHaiku(rulesets, { }, reportMatchedRules, hostAccessPatterns, tab);
        };
        auto result = translate(std::nullopt);
        // A list for each tab session rules name, with the rules that apply there.
        for (size_t index = 0; result && index < result->tabs.size(); ++index) {
            auto tab = result->tabs[index];
            auto tabResult = translate(tab);
            if (!tabResult)
                result = makeUnexpected(tabResult.error());
            else // A null list: no rules apply in that tab.
                result->tabRules.append({ tab, tabResult->ruleCount ? WTF::move(tabResult->json) : String() });
        }
        if (result && result->skippedRuleCount)
            WTFLogAlways("Web Extension DNR: %zu static rules use conditions or actions this platform cannot enforce and were not loaded.", result->skippedRuleCount);
        Translation isolated = makeUnexpected(nullString());
        if (!result)
            isolated = makeUnexpected(result.error().isolatedCopy());
        else {
            WebExtensionDeclarativeNetRequestTranslationHaiku value;
            value.json = result->json.isolatedCopy();
            value.ruleCount = result->ruleCount;
            for (auto& [tab, json] : result->tabRules)
                value.tabRules.append({ tab, json.isolatedCopy() });
            for (auto& entry : result->identifiers)
                value.identifiers.add(entry.key.isolatedCopy(), WTF::move(entry.value));
            isolated = WTF::move(value);
        }
        RunLoop::mainSingleton().dispatch([completion = WTF::move(completion), result = WTF::move(isolated)]() mutable {
            completion(WTF::move(result));
        });
    });
}
using TabRuleLists = std::pair<HashMap<double, RefPtr<API::ContentRuleList>>, Vector<String>>;

struct TabRulesCompilation {
    String basePath;
    String identifier;
    Vector<std::pair<double, String>> pending;
    TabRuleLists lists;
    CompletionHandler<void(std::optional<TabRuleLists>&&)> completion;
};

// Compiles each tab's rules (to unique paths beside basePath), one after another.
void compileTabRules(std::shared_ptr<TabRulesCompilation> state)
{
    if (state->pending.isEmpty()) {
        state->completion(WTF::move(state->lists));
        return;
    }
    auto [tab, json] = state->pending.takeLast();
    if (json.isNull()) {
        state->lists.first.set(tab, nullptr);
        compileTabRules(WTF::move(state));
        return;
    }
    String path = makeString(state->basePath, ".tab."_s, WTF::UUID::createVersion4().toString());
    API::ContentRuleListStore::defaultStoreSingleton().compileContentRuleListFile(String(path), state->identifier.isolatedCopy(), WTF::move(json),
        WebCore::ContentExtensions::CSSSelectorsAllowed::No,
        [state, tab, path](RefPtr<API::ContentRuleList> rules, std::error_code error) mutable {
            if (error || !rules) {
                discardRuleFile(path);
                for (auto& file : state->lists.second)
                    discardRuleFile(file);
                state->completion(std::nullopt);
                return;
            }
            state->lists.first.set(tab, WTF::move(rules));
            state->lists.second.append(path);
            compileTabRules(WTF::move(state));
        });
}
} // namespace

// updateStaticRules({rulesetId, disableRuleIds, enableRuleIds}) and
// getDisabledRuleIds({rulesetId}) (Chrome 111, Firefox; #367). The disabled ids
// persist per static ruleset in the extension's state, and the rules are left
// out when the ruleset is translated (WebExtensionDeclarativeNetRequestRulesetHaiku).
void WebExtensionContext::declarativeNetRequestStaticRulesHaiku(String&& method, String&& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    // Chrome's MAX_NUMBER_OF_DISABLED_STATIC_RULES.
    static constexpr size_t maximumDisabledStaticRules = 5000;
    bool update = method == "update"_s;
    auto apiName = update ? "declarativeNetRequest.updateStaticRules()"_s : "declarativeNetRequest.getDisabledRuleIds()"_s;
    RefPtr argumentsValue = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = argumentsValue ? argumentsValue->asObject() : nullptr;
    if (!arguments || (!update && method != "get"_s)) {
        completionHandler(toWebExtensionError(apiName, "options"_s, "it must be an object"_s));
        return;
    }
    auto rulesetIdentifier = arguments->getString("rulesetId"_s);
    if (rulesetIdentifier.isNull()) {
        completionHandler(toWebExtensionError(apiName, "rulesetId"_s, "it must be a string"_s));
        return;
    }
    if (!extension().declarativeNetRequestRuleset(rulesetIdentifier)) {
        completionHandler(toWebExtensionError(apiName, nullString(), makeString("Invalid ruleset id: "_s, rulesetIdentifier, '.')));
        return;
    }
    if (!m_state)
        m_state = JSON::Object::create();
    RefPtr saved = m_state->getObject(declarativeNetRequestDisabledStaticRulesStateKeyHaiku);
    RefPtr savedIdentifiers = saved ? saved->getArray(rulesetIdentifier) : nullptr;
    HashSet<double> disabled;
    if (savedIdentifiers) {
        for (auto& identifier : *savedIdentifiers) {
            if (auto number = identifier->asDouble())
                disabled.add(*number);
        }
    }
    auto identifiersJSON = [](const HashSet<double>& identifiers) {
        auto sorted = copyToVector(identifiers);
        std::ranges::sort(sorted);
        Ref array = JSON::Array::create();
        for (auto identifier : sorted)
            array->pushDouble(identifier);
        return array;
    };
    if (!update) {
        completionHandler(identifiersJSON(disabled)->toJSONString());
        return;
    }
    auto ruleIdentifiers = [&](ASCIILiteral key) -> std::optional<Vector<double>> {
        RefPtr value = arguments->getValue(key);
        if (!value || value->type() == JSON::Value::Type::Null)
            return Vector<double> { };
        RefPtr array = value->asArray();
        if (!array)
            return std::nullopt;
        Vector<double> result;
        for (auto& item : *array) {
            auto number = item->asDouble();
            if (!number || !std::isfinite(*number) || std::trunc(*number) != *number)
                return std::nullopt;
            result.append(*number);
        }
        return result;
    };
    auto disable = ruleIdentifiers("disableRuleIds"_s);
    auto enable = ruleIdentifiers("enableRuleIds"_s);
    if (!disable || !enable) {
        completionHandler(toWebExtensionError(apiName, !disable ? "disableRuleIds"_s : "enableRuleIds"_s, "it must be an array of integers"_s));
        return;
    }
    // Enabling wins over disabling the same rule, as in Chrome.
    auto previous = disabled;
    for (auto identifier : *disable)
        disabled.add(identifier);
    for (auto identifier : *enable)
        disabled.remove(identifier);
    if (disabled.size() > maximumDisabledStaticRules) {
        completionHandler(toWebExtensionError(apiName, nullString(), "The number of disabled static rules exceeds the disabled rule count limit."_s));
        return;
    }
    auto store = [this](const String& rulesetIdentifier, const HashSet<double>& identifiers, auto&& identifiersJSON) {
        RefPtr existing = m_state->getObject(declarativeNetRequestDisabledStaticRulesStateKeyHaiku);
        Ref updated = JSON::Object::create();
        if (existing) {
            for (auto& entry : *existing)
                updated->setValue(entry.key, entry.value.copyRef());
        }
        if (identifiers.isEmpty())
            updated->remove(rulesetIdentifier);
        else
            updated->setArray(rulesetIdentifier, identifiersJSON(identifiers));
        m_state->setObject(declarativeNetRequestDisabledStaticRulesStateKeyHaiku, WTF::move(updated));
    };
    auto sortedIdentifiers = [](const HashSet<double>& identifiers) {
        auto sorted = copyToVector(identifiers);
        std::ranges::sort(sorted);
        return sorted;
    };
    if (sortedIdentifiers(previous) == sortedIdentifiers(disabled)) {
        completionHandler(String("null"_s));
        return;
    }
    store(rulesetIdentifier, disabled, identifiersJSON);
    // A ruleset that is not enabled only keeps the ids for later.
    if (!m_enabledStaticRulesetIDs.contains(rulesetIdentifier) || !nativeDeclarativeNetRequestAllowed()) {
        writeStateToStorage();
        completionHandler(String("null"_s));
        return;
    }
    loadDeclarativeNetRequestRules([this, protectedThis = Ref { *this }, apiName, rulesetIdentifier, previous = WTF::move(previous), store, identifiersJSON, completionHandler = WTF::move(completionHandler)](bool success) mutable {
        if (!success) {
            // The previous rules stay installed: keep their state.
            if (m_state)
                store(rulesetIdentifier, previous, identifiersJSON);
            completionHandler(toWebExtensionError(apiName, nullString(), "Failed to apply rules."_s));
            return;
        }
        writeStateToStorage();
        completionHandler(String("null"_s));
    });
}

std::optional<double> WebExtensionContext::tabForUserContentControllerHaiku(WebUserContentControllerProxy& controller) const
{
    RefPtr extensionController = this->extensionController();
    if (!extensionController)
        return std::nullopt;
    std::optional<double> result;
    for (Ref page : extensionController->allPages()) {
        if (&page->configuration().userContentController() != &controller)
            continue;
        RefPtr tab = getTab(page->identifier());
        double identifier = tab ? toWebAPI(tab->identifier()) : -1;
        if (result && *result != identifier)
            return std::nullopt;
        result = identifier;
    }
    return result;
}

void WebExtensionContext::attachNativeDeclarativeNetRequestRules(WebUserContentControllerProxy& controller)
{
    RefPtr rules = m_nativeDNRRules;
    if (!m_nativeDNRTabRules.isEmpty()) {
        if (auto tab = tabForUserContentControllerHaiku(controller)) {
            if (auto found = m_nativeDNRTabRules.find(*tab); found != m_nativeDNRTabRules.end())
                rules = found->value;
        }
    }
    auto& current = controller.contentExtensionRules();
    auto existing = current.find(uniqueIdentifier());
    if (!rules) {
        if (existing != current.end())
            controller.removeContentRuleList(uniqueIdentifier());
        return;
    }
    if (existing != current.end() && existing->value.first.ptr() == rules.get())
        return;
    controller.addContentRuleList(*rules, m_baseURL);
}

void WebExtensionContext::clearNativeDeclarativeNetRequestRules()
{
    ASSERT(RunLoop::isMain());
    RELEASE_ASSERT(++m_nativeDNRLoadGeneration);
    removeDeclarativeNetRequestRules();
    m_nativeDNRRules = nullptr;
    m_nativeDNRTabRules.clear();
    m_nativeDNRStaticRuleCount = 0;
    discardRuleFile(std::exchange(m_nativeDNRRuleFile, { }));
    for (auto& file : std::exchange(m_nativeDNRTabRuleFiles, { }))
        discardRuleFile(file);
}

bool WebExtensionContext::nativeDeclarativeNetRequestAllowed()
{
    // With only declarativeNetRequestWithHostAccess the rules are limited to
    // the hosts the extension may act on (hostAccessRequestPatterns).
    return hasPermission(WebExtensionPermission::declarativeNetRequest())
        || hasPermission(WebExtensionPermission::declarativeNetRequestWithHostAccess());
}

void WebExtensionContext::loadDeclarativeNetRequestRules(CompletionHandler<void(bool)>&& completion)
{
    ASSERT(RunLoop::isMain());
    if (!isLoaded()) {
        completion(false);
        return;
    }
    if (!nativeDeclarativeNetRequestAllowed()) {
        clearNativeDeclarativeNetRequestRules();
        completion(false);
        return;
    }
    RELEASE_ASSERT(++m_nativeDNRLoadGeneration);
    auto generation = m_nativeDNRLoadGeneration;
    auto loadIdentifier = privilegedIdentifier();
    auto current = [this, generation, loadIdentifier] {
        return isLoaded() && privilegedIdentifier() == loadIdentifier && generation == m_nativeDNRLoadGeneration
            && nativeDeclarativeNetRequestAllowed();
    };
    auto fail = [this](const String& message) {
        recordErrorIfNeeded(createError(Error::Unknown, message));
    };
    auto sources = std::make_shared<Vector<RulesetSource>>();
    auto readError = std::make_shared<String>();
    auto regexIDs = std::make_shared<RegexRuleIDs>();
    auto loadStatic = [this, protectedThis = Ref { *this }, current, fail, sources, readError, regexIDs, completion = WTF::move(completion)]() mutable {
        if (!current()) { completion(false); return; }
        if (!readError->isEmpty()) { fail(*readError); completion(false); return; }
        size_t length = 0;
        for (auto& source : *sources)
            length += source.json.length();
        for (auto& ruleset : extension().declarativeNetRequestRulesets()) {
            if (!m_enabledStaticRulesetIDs.contains(ruleset.rulesetID))
                continue;
            auto data = extension().resourceDataForPath(ruleset.jsonPath);
            if (!data) {
                recordErrorIfNeeded(data.error());
                completion(false);
                return;
            }
            if (length > maximumSourceLength || (*data)->span().size() > maximumSourceLength - length) {
                fail("DNR ruleset source size limit exceeded."_s); completion(false); return;
            }
            auto json = String::fromUTF8((*data)->span());
            if (json.isNull()) {
                fail("DNR ruleset is not valid UTF-8."_s); completion(false); return;
            }
            length += json.length();
            // The rules updateStaticRules() disabled (#367).
            HashSet<double> disabled;
            if (RefPtr saved = m_state ? m_state->getObject(declarativeNetRequestDisabledStaticRulesStateKeyHaiku) : nullptr) {
                if (RefPtr identifiers = saved->getArray(ruleset.rulesetID)) {
                    for (auto& identifier : *identifiers) {
                        if (auto number = identifier->asDouble())
                            disabled.add(*number);
                    }
                }
            }
            sources->append({ ruleset.rulesetID, WTF::move(json), WTF::move(disabled) });
        }
        // Rules that report their matches cannot share WebCore's merged
        // actions, so they are tagged only once the extension has asked for
        // its matched rules (and may: either permission, as in Chrome), or
        // listens to onRuleMatchedDebug (feedback only). A non-persistent
        // background's saved listeners count before it starts again.
        bool feedback = hasPermission(WebExtensionPermission::declarativeNetRequestFeedback());
        if (feedback && m_backgroundContentEventListeners.contains(WebExtensionEventListenerType::DeclarativeNetRequestOnRuleMatchedDebugHaiku))
            m_declarativeNetRequestReportsMatchesHaiku = true;
        bool reportMatchedRules = m_declarativeNetRequestReportsMatchesHaiku
            && (feedback || hasPermission(WebExtensionPermission::activeTab()));
        std::optional<Vector<String>> hostAccessPatterns;
        if (!hasPermission(WebExtensionPermission::declarativeNetRequest()))
            hostAccessPatterns = hostAccessRequestPatterns(*this);
        translateRules(WTF::move(*sources), reportMatchedRules, WTF::move(hostAccessPatterns), [this, protectedThis = Ref { *this }, current, fail, regexIDs, completion = WTF::move(completion)](Translation&& translation) mutable {
            if (!current()) { completion(false); return; }
            if (!translation) { fail(translation.error()); completion(false); return; }
            auto sessionIDs = translation->identifiers.take(String(sessionRulesetID));
            auto dynamicIDs = translation->identifiers.take(String(dynamicRulesetID));
            size_t staticRuleCount = 0;
            for (auto& entry : translation->identifiers)
                staticRuleCount += entry.value.size();
            if (!translation->ruleCount && translation->tabRules.isEmpty()) {
                removeDeclarativeNetRequestRules();
                m_nativeDNRRules = nullptr;
                m_nativeDNRTabRules.clear();
                for (auto& file : std::exchange(m_nativeDNRTabRuleFiles, { }))
                    discardRuleFile(file);
                m_sessionRulesIDs = WTF::move(sessionIDs);
                m_dynamicRulesIDs = WTF::move(dynamicIDs);
                m_sessionRegexRulesIDsHaiku = WTF::move(regexIDs->session);
                m_dynamicRegexRulesIDsHaiku = WTF::move(regexIDs->dynamic);
                m_nativeDNRStaticRuleCount = staticRuleCount;
                auto oldFile = std::exchange(m_nativeDNRRuleFile, { });
                if (oldFile.isEmpty()) { completion(true); return; }
                API::ContentRuleListStore::defaultStoreSingleton().removeContentRuleListFile(WTF::move(oldFile),
                    [protectedThis = Ref { *this }, current, completion = WTF::move(completion)](std::error_code error) mutable {
                        completion(current() && !error);
                    });
                return;
            }
            auto basePath = declarativeNetRequestContentRuleListFilePath();
            if (basePath.isEmpty()) { fail("DNR rule cache directory is unavailable."_s); completion(false); return; }
            // Every compilation owns a unique path. A stale completion can
            // neither overwrite nor delete a newer load's compiled rule file.
            // Then each tab session rules name gets its own copy of the rules.
            auto finish = [this, protectedThis = Ref { *this }, current, fail, staticRuleCount, sessionIDs = WTF::move(sessionIDs), dynamicIDs = WTF::move(dynamicIDs), regexIDs, completion = WTF::move(completion)](RefPtr<API::ContentRuleList> rules, String path, std::optional<TabRuleLists>&& tabLists) mutable {
                if (!current() || !tabLists) {
                    discardRuleFile(path);
                    if (tabLists) {
                        for (auto& file : tabLists->second)
                            discardRuleFile(file);
                    }
                    if (current())
                        fail("DNR rules could not be compiled; the previous rules remain installed."_s);
                    completion(false);
                    return;
                }
                auto oldFile = std::exchange(m_nativeDNRRuleFile, path);
                auto oldTabFiles = std::exchange(m_nativeDNRTabRuleFiles, WTF::move(tabLists->second));
                m_nativeDNRRules = WTF::move(rules);
                m_nativeDNRTabRules = WTF::move(tabLists->first);
                m_sessionRulesIDs = WTF::move(sessionIDs);
                m_dynamicRulesIDs = WTF::move(dynamicIDs);
                m_sessionRegexRulesIDsHaiku = WTF::move(regexIDs->session);
                m_dynamicRegexRulesIDsHaiku = WTF::move(regexIDs->dynamic);
                m_nativeDNRStaticRuleCount = staticRuleCount;
                // addDeclarativeNetRequestRules() also tells the network
                // processes this list's order and hosts (#366): without that
                // they apply none of its header actions, and only a controller
                // added after the rules compiled used to send them (#367).
                for (Ref controller : userContentControllers())
                    addDeclarativeNetRequestRules(controller);
                discardRuleFile(WTF::move(oldFile));
                for (auto& file : oldTabFiles)
                    discardRuleFile(file);
                completion(true);
            };
            auto compileTabs = [basePath, identifier = uniqueIdentifier(), tabRules = WTF::move(translation->tabRules), finish = WTF::move(finish)](RefPtr<API::ContentRuleList> rules, String path, bool failed) mutable {
                if (failed) {
                    finish(nullptr, WTF::move(path), std::nullopt);
                    return;
                }
                auto state = std::make_shared<TabRulesCompilation>();
                state->basePath = WTF::move(basePath);
                state->identifier = WTF::move(identifier);
                state->pending = WTF::move(tabRules);
                state->completion = [rules = WTF::move(rules), path = WTF::move(path), finish = WTF::move(finish)](std::optional<TabRuleLists>&& lists) mutable {
                    finish(WTF::move(rules), WTF::move(path), WTF::move(lists));
                };
                compileTabRules(WTF::move(state));
            };
            // Only rules for named tabs: no list for the others.
            if (!translation->ruleCount) {
                compileTabs(nullptr, { }, false);
                return;
            }
            String path = makeString(basePath, '.', WTF::UUID::createVersion4().toString());
            API::ContentRuleListStore::defaultStoreSingleton().compileContentRuleListFile(String(path), uniqueIdentifier().isolatedCopy(), WTF::move(translation->json),
                WebCore::ContentExtensions::CSSSelectorsAllowed::No,
                [current, path, compileTabs = WTF::move(compileTabs)](RefPtr<API::ContentRuleList> rules, std::error_code error) mutable {
                    compileTabs(WTF::move(rules), path, !current() || error || !rules);
                });
        });
    };
    auto loadDynamic = [this, protectedThis = Ref { *this }, current, sources, readError, regexIDs, loadStatic = WTF::move(loadStatic)]() mutable {
        if (!current() || !readError->isEmpty()) { loadStatic(); return; }
        declarativeNetRequestDynamicRulesStore()->getRulesWithRuleIDs({ },
            [current, sources, readError, regexIDs, loadStatic = WTF::move(loadStatic)](RefPtr<JSON::Array> rules, const String& error) mutable {
                if (!current()) { loadStatic(); return; }
                if (!error.isEmpty() || !rules) {
                    *readError = error.isEmpty() ? "Dynamic DNR rules could not be read."_s : error;
                } else {
                    sources->append({ String(dynamicRulesetID), rules->toJSONString() });
                    regexIDs->dynamic = regexRuleIDs(*rules);
                }
                loadStatic();
            });
    };
    declarativeNetRequestSessionRulesStore()->getRulesWithRuleIDs({ },
        [current, sources, readError, regexIDs, loadDynamic = WTF::move(loadDynamic)](RefPtr<JSON::Array> rules, const String& error) mutable {
            if (!current()) { loadDynamic(); return; }
            if (!error.isEmpty() || !rules) {
                *readError = error.isEmpty() ? "Session DNR rules could not be read."_s : error;
            } else {
                sources->append({ String(sessionRulesetID), rules->toJSONString() });
                regexIDs->session = regexRuleIDs(*rules);
            }
            loadDynamic();
        });
}
} // namespace WebKit
#endif
