/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtensionConstants.h"
#include "WebExtensionController.h"
#include "WebExtensionTab.h"
#include "APIContentRuleList.h"
#include "WebCompiledContentRuleList.h"
#include <WebCore/ContentExtensionActions.h>
#include <WebCore/ContentExtensionsBackend.h>
#include <WebCore/ContentRuleListMatchedRule.h>
#include <WebCore/ContentRuleListResults.h>
#include <WebCore/ResourceLoadInfo.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <wtf/JSONValues.h>
#include "WebExtensionDeclarativeNetRequestRulesHaiku.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionEventListenerType.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"
#include <WebCore/SecurityOriginData.h>
#include <wtf/text/MakeString.h>

// C++ counterpart of Cocoa/API/WebExtensionContextAPIDeclarativeNetRequestCocoa.mm
// for the parts the native content-rule path can honour. Dynamic and session
// rule storage is shared with the other ports in API/WebExtensionContextAPIDeclarativeNetRequest.cpp.

namespace WebKit {

static constexpr auto declarativeNetRequestRulesetStateKey = "DeclarativeNetRequestRulesetState"_s;
static constexpr auto validationRulesetIdentifier = "_validate"_s;

void WebExtensionContext::saveDeclarativeNetRequestRulesetStateToStorage(const HashMap<String, bool>& rulesetState)
{
    ASSERT(m_state);
    RefPtr saved = m_state->getObject(declarativeNetRequestRulesetStateKey);
    Ref updated = JSON::Object::create();
    if (saved) {
        for (auto& entry : *saved) {
            if (auto enabled = entry.value->asBoolean())
                updated->setBoolean(entry.key, *enabled);
        }
    }
    for (auto& entry : rulesetState)
        updated->setBoolean(entry.key, entry.value);
    m_state->setObject(declarativeNetRequestRulesetStateKey, WTF::move(updated));
    writeStateToStorage();
}

void WebExtensionContext::declarativeNetRequestUpdateEnabledRulesets(const Vector<String>& rulesetIdentifiersToEnable, const Vector<String>& rulesetIdentifiersToDisable, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "declarativeNetRequest.updateEnabledRulesets()"_s;

    if (rulesetIdentifiersToEnable.isEmpty() && rulesetIdentifiersToDisable.isEmpty()) {
        completionHandler({ });
        return;
    }

    auto validatedRulesetsToEnable = declarativeNetRequestValidateRulesetIdentifiers(rulesetIdentifiersToEnable);
    if (!validatedRulesetsToEnable) {
        completionHandler(makeUnexpected(validatedRulesetsToEnable.error()));
        return;
    }

    auto validatedRulesetsToDisable = declarativeNetRequestValidateRulesetIdentifiers(rulesetIdentifiersToDisable);
    if (!validatedRulesetsToDisable) {
        completionHandler(makeUnexpected(validatedRulesetsToDisable.error()));
        return;
    }

    // Count the resulting set; identifiers may repeat or already be in the requested state.
    auto updated = m_enabledStaticRulesetIDs;
    for (auto& identifier : rulesetIdentifiersToDisable)
        updated.remove(identifier);
    for (auto& identifier : rulesetIdentifiersToEnable)
        updated.add(identifier);
    if (updated.size() > webExtensionDeclarativeNetRequestMaximumNumberOfEnabledRulesets) {
        completionHandler(toWebExtensionError(apiName, nullString(), makeString("The number of enabled static rulesets exceeds the limit. Only "_s, webExtensionDeclarativeNetRequestMaximumNumberOfEnabledRulesets, " rulesets can be enabled at once."_s)));
        return;
    }

    if (!nativeDeclarativeNetRequestAllowed()) {
        completionHandler(toWebExtensionError(apiName, nullString(), "Rules of an extension with only the 'declarativeNetRequestWithHostAccess' permission are not enforced on this platform"_s));
        return;
    }

    HashMap<String, bool> changedState;
    for (auto& identifier : rulesetIdentifiersToDisable)
        changedState.set(identifier, false);
    for (auto& identifier : rulesetIdentifiersToEnable)
        changedState.set(identifier, true);

    auto previous = std::exchange(m_enabledStaticRulesetIDs, WTF::move(updated));
    loadDeclarativeNetRequestRules([this, protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler), changedState = WTF::move(changedState), previous = WTF::move(previous)](bool success) mutable {
        if (success) {
            saveDeclarativeNetRequestRulesetStateToStorage(changedState);
            completionHandler({ });
            return;
        }

        // A failed load leaves the previously compiled rules installed. Restore
        // the matching ruleset state; nothing was saved to disk.
        m_enabledStaticRulesetIDs = WTF::move(previous);
        completionHandler(toWebExtensionError(apiName, nullString(), "Failed to apply rules."_s));
    });
}

void WebExtensionContext::declarativeNetRequestGetAvailableStaticRuleCount(CompletionHandler<void(double)>&& completionHandler)
{
    size_t guaranteed = webExtensionDeclarativeNetRequestGuaranteedMinimumStaticRules;
    completionHandler(m_nativeDNRStaticRuleCount >= guaranteed ? 0 : static_cast<double>(guaranteed - m_nativeDNRStaticRuleCount));
}

std::expected<void, WebExtensionError> WebExtensionContext::validateNativeDeclarativeNetRequestUpdate(const String& apiName, const JSON::Array& rulesToAdd, const Vector<double>& ruleIDsToDelete, bool session)
{
    // Host-access-only DNR needs action-level permission checks in the request
    // path, which the native loader does not have; it installs no rules then.
    if (!nativeDeclarativeNetRequestAllowed())
        return toWebExtensionError(apiName, nullString(), "Rules of an extension with only the 'declarativeNetRequestWithHostAccess' permission are not enforced on this platform"_s);

    auto remaining = session ? m_sessionRulesIDs : m_dynamicRulesIDs;
    for (auto identifier : ruleIDsToDelete)
        remaining.remove(identifier);
    auto otherCount = session ? m_dynamicRulesIDs.size() : m_sessionRulesIDs.size();
    if (remaining.size() + rulesToAdd.length() + otherCount > webExtensionDeclarativeNetRequestMaximumNumberOfDynamicAndSessionRules)
        return toWebExtensionError(apiName, nullString(), "Maximum number of dynamic and session rules exceeded"_s);

    // Chrome's MAX_NUMBER_OF_REGEX_RULES, for the dynamic and the session
    // rules each.
    auto regexRemaining = session ? m_sessionRegexRulesIDsHaiku : m_dynamicRegexRulesIDsHaiku;
    for (auto identifier : ruleIDsToDelete)
        regexRemaining.remove(identifier);
    size_t regexCount = regexRemaining.size();
    for (Ref rule : rulesToAdd) {
        RefPtr object = rule->asObject();
        RefPtr condition = object ? object->getObject("condition"_s) : nullptr;
        if (condition && condition->find("regexFilter"_s) != condition->end())
            ++regexCount;
    }
    if (regexCount > webExtensionDeclarativeNetRequestMaximumNumberOfRegexRules)
        return toWebExtensionError(apiName, nullString(), "Maximum number of regular expression rules exceeded"_s);

    // Translate each rule alone with the translator the loader uses. A rule
    // passes only if the native content-rule path can enforce it as written.
    HashSet<double> added;
    size_t index = 0;
    for (Ref rule : rulesToAdd) {
        // Chrome: only session rules may name tabs.
        if (!session) {
            RefPtr object = rule->asObject();
            RefPtr condition = object ? object->getObject("condition"_s) : nullptr;
            if (condition && (condition->getValue("tabIds"_s) || condition->getValue("excludedTabIds"_s)))
                return toWebExtensionError(apiName, nullString(), makeString("Rule at index "_s, index, " is invalid: tabIds and excludedTabIds are only allowed in session rules"_s));
        }
        Ref single = JSON::Array::create();
        single->pushValue(rule.copyRef());
        Vector<WebExtensionDeclarativeNetRequestRulesetHaiku> rulesets;
        rulesets.append({ String(validationRulesetIdentifier), WTF::move(single) });
        auto translation = translateDeclarativeNetRequestRulesHaiku(rulesets);
        if (!translation) {
            auto reason = translation.error();
            auto prefix = makeString("Ruleset "_s, validationRulesetIdentifier, ": "_s);
            if (reason.startsWith(prefix))
                reason = reason.substring(prefix.length());
            else if (reason.startsWith(makeString("Ruleset "_s, validationRulesetIdentifier, ' ')))
                reason = "The rule is not an object"_s;
            return toWebExtensionError(apiName, nullString(), makeString("Rule at index "_s, index, " is invalid: "_s, reason));
        }
        auto identifiers = translation->identifiers.get(String(validationRulesetIdentifier));
        for (auto identifier : identifiers) {
            if (remaining.contains(identifier) || !added.add(identifier).isNewEntry)
                return toWebExtensionError(apiName, nullString(), makeString("Rule with id "_s, static_cast<uint64_t>(identifier), " does not have a unique ID"_s));
        }
        ++index;
    }
    return { };
}

// setExtensionActionOptions({displayActionCountAsBadgeText}) (#367): the
// choice persists, as in Chrome, and the counts go when it is turned off.
void WebExtensionContext::declarativeNetRequestDisplayActionCountAsBadgeText(bool displayActionCountAsBadgeText, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    if (shouldDisplayBlockedResourceCountAsBadgeText() == displayActionCountAsBadgeText) {
        completionHandler({ });
        return;
    }
    saveShouldDisplayBlockedResourceCountAsBadgeText(displayActionCountAsBadgeText);
    if (!displayActionCountAsBadgeText) {
        for (auto entry : m_actionTabMap)
            Ref { entry.value }->clearBlockedResourceCount();
    }
    completionHandler({ });
}

// setExtensionActionOptions({tabUpdate: {tabId, increment}}).
void WebExtensionContext::declarativeNetRequestIncrementActionCount(WebExtensionTabIdentifier tabIdentifier, double increment, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "declarativeNetRequest.setExtensionActionOptions()"_s;
    RefPtr tab = getTab(tabIdentifier);
    if (!tab) {
        completionHandler(toWebExtensionError(apiName, nullString(), "tab not found"_s));
        return;
    }
    // Chrome: the count can only change while it is shown.
    if (!shouldDisplayBlockedResourceCountAsBadgeText()) {
        completionHandler(toWebExtensionError(apiName, nullString(), "Cannot modify the action count without enabling displayActionCountAsBadgeText"_s));
        return;
    }
    if (!std::isfinite(increment) || std::trunc(increment) != increment) {
        completionHandler(toWebExtensionError(apiName, "increment"_s, "it must be an integer"_s));
        return;
    }
    incrementActionCountForTab(*tab, static_cast<ssize_t>(std::clamp(increment, -1e9, 1e9)));
    completionHandler({ });
}

// What WebCore applied for a load (WebPageProxy::contentRuleListNotification):
// each extension's rules that blocked, redirected, upgraded or changed the
// headers of a tab's request count one action there (Chrome's action count,
// shown as the badge with displayActionCountAsBadgeText). Allow rules take no action.
void WebExtensionController::handleContentRuleListNotification(WebPageProxyIdentifier pageIdentifier, URL&, WebCore::ContentRuleListResults& results)
{
    for (auto& [identifier, result] : results.results) {
        if (!result.blockedLoad && !result.redirected && !result.madeHTTPS && !result.modifiedHeaders)
            continue;
        for (Ref context : m_extensionContexts) {
            if (context->uniqueIdentifier() != identifier)
                continue;
            // Counts only while the extension shows them.
            if (RefPtr tab = context->getTab(pageIdentifier))
                context->incrementActionCountForTab(*tab, 1);
            break;
        }
    }
}

// Chrome keeps the rules matched in the last five minutes for getMatchedRules.
static constexpr Seconds declarativeNetRequestMatchLifetime = 5_min;
static constexpr size_t maximumDeclarativeNetRequestMatches = 10000;

// Chrome's MatchedRuleInfoDebug for one of WebCore's reports. WebCore
// numbers frames as the extension APIs do (0 for the main frame), except that
// a subframe's parent is the main frame's own identifier; and its initiator is
// the frame's registrable domain, where Chrome gives the frame's origin.
static String ruleMatchedDebugInfoHaiku(WebPageProxyIdentifier pageIdentifier, WebExtensionTab& tab, const WebCore::ContentRuleListMatchedRule& matchedRule)
{
    auto& info = matchedRule.request;
    RefPtr page = WebProcessProxy::webPage(pageIdentifier);
    RefPtr mainFrame = page ? page->mainFrame() : nullptr;
    auto frameForIdentifier = [&](double identifier) -> RefPtr<WebFrameProxy> {
        if (!identifier)
            return mainFrame;
        if (identifier < 0 || identifier != std::trunc(identifier) || !WebCore::FrameIdentifier::isValidIdentifier(static_cast<uint64_t>(identifier)))
            return nullptr;
        return WebFrameProxy::webFrame(WebCore::FrameIdentifier { static_cast<uint64_t>(identifier) });
    };

    double parentFrameIdentifier = info.parentFrameId;
    if (mainFrame && parentFrameIdentifier > 0 && parentFrameIdentifier == static_cast<double>(mainFrame->frameID().toUInt64()))
        parentFrameIdentifier = 0;

    Ref request = JSON::Object::create();
    request->setDouble("frameId"_s, info.frameId);
    request->setDouble("parentFrameId"_s, parentFrameIdentifier);
    request->setString("method"_s, info.method.convertToASCIILowercase());
    request->setString("requestId"_s, info.requestId);
    request->setDouble("tabId"_s, toWebAPI(tab.identifier()));
    request->setString("type"_s, info.type);
    request->setString("url"_s, info.url);
    if (info.initiator) {
        // A document load is started by the frame's parent (or, for the main
        // frame, the page it replaces); other loads by the frame itself.
        bool isDocument = info.type == "main_frame"_s || info.type == "sub_frame"_s;
        RefPtr frame = frameForIdentifier(isDocument && info.type == "sub_frame"_s ? info.parentFrameId : info.frameId);
        auto origin = frame ? WebCore::SecurityOriginData::fromURL(frame->url()) : WebCore::SecurityOriginData { };
        request->setString("initiator"_s, !origin.isNull() && !origin.isOpaque() ? origin.toString() : *info.initiator);
    }
    if (info.documentId)
        request->setString("documentId"_s, *info.documentId);
    if (info.documentLifecycle)
        request->setString("documentLifecycle"_s, *info.documentLifecycle);
    if (info.frameType)
        request->setString("frameType"_s, *info.frameType);
    if (info.parentDocumentId)
        request->setString("parentDocumentId"_s, *info.parentDocumentId);

    Ref rule = JSON::Object::create();
    rule->setDouble("ruleId"_s, matchedRule.rule.ruleId);
    rule->setString("rulesetId"_s, matchedRule.rule.rulesetId);

    Ref result = JSON::Object::create();
    result->setObject("request"_s, WTF::move(request));
    result->setObject("rule"_s, WTF::move(rule));
    return result->toJSONString();
}

void WebExtensionController::declarativeNetRequestRuleMatchedHaiku(WebPageProxyIdentifier pageIdentifier, const WebCore::ContentRuleListMatchedRule& matchedRule)
{
    // The rule list's identifier is the extension's unique identifier.
    auto& extensionIdentifier = matchedRule.rule.extensionId;
    if (!extensionIdentifier)
        return;
    for (Ref context : m_extensionContexts) {
        if (context->uniqueIdentifier() != *extensionIdentifier)
            continue;
        // Not in a tab the extension cannot see (a private window it is not allowed in).
        RefPtr tab = context->getTab(pageIdentifier);
        if (!tab)
            return;
        context->declarativeNetRequestRuleMatchedHaiku(*tab, matchedRule.rule.ruleId, matchedRule.rule.rulesetId, URL { matchedRule.request.url });

        // onRuleMatchedDebug, for extensions with declarativeNetRequestFeedback
        // (Chrome: unpacked ones only). The rules report their matches once
        // a listener was added (WebExtensionContext::addListener).
        if (!context->hasPermission(WebExtensionPermission::declarativeNetRequestFeedback()))
            return;
        auto type = WebExtensionEventListenerType::DeclarativeNetRequestOnRuleMatchedDebugHaiku;
        auto json = ruleMatchedDebugInfoHaiku(pageIdentifier, *tab, matchedRule);
        context->wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [context, type, json = WTF::move(json)] {
            context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchDeclarativeNetRequestRuleMatchedDebugEventHaiku(json));
        });
        return;
    }
}

void WebExtensionContext::declarativeNetRequestRuleMatchedHaiku(WebExtensionTab& tab, double ruleIdentifier, const String& rulesetIdentifier, const URL& url)
{
    auto now = WallTime::now();
    auto& matches = m_declarativeNetRequestMatchesHaiku;
    while (!matches.isEmpty() && (matches.size() >= maximumDeclarativeNetRequestMatches || matches.first().timeStamp < now - declarativeNetRequestMatchLifetime))
        matches.removeFirst();
    matches.append({ ruleIdentifier, rulesetIdentifier, tab.identifier(), url, now });
}

void WebExtensionContext::declarativeNetRequestGetMatchedRulesHaiku(String&& filterJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "declarativeNetRequest.getMatchedRules()"_s;
    RefPtr filterValue = JSON::Value::parseJSON(filterJSON);
    RefPtr filter = filterValue ? filterValue->asObject() : nullptr;
    if (!filter) {
        completionHandler(toWebExtensionError(apiName, "filter"_s, "it must be an object"_s));
        return;
    }
    std::optional<WebExtensionTabIdentifier> tabIdentifier;
    if (RefPtr value = filter->getValue("tabId"_s)) {
        auto number = value->asDouble();
        tabIdentifier = number ? toWebExtensionTabIdentifier(*number) : std::nullopt;
        if (!tabIdentifier) {
            completionHandler(toWebExtensionError(apiName, "tabId"_s, "it must be a tab identifier"_s));
            return;
        }
    }
    std::optional<double> minimumTime;
    if (RefPtr value = filter->getValue("minTimeStamp"_s)) {
        minimumTime = value->asDouble();
        if (!minimumTime || !std::isfinite(*minimumTime)) {
            completionHandler(toWebExtensionError(apiName, "minTimeStamp"_s, "it must be a number"_s));
            return;
        }
    }
    RefPtr tab = tabIdentifier ? getTab(*tabIdentifier) : nullptr;
    if (tabIdentifier && !tab) {
        completionHandler(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
        return;
    }
    // Without declarativeNetRequestFeedback, activeTab answers for the tabs
    // the user granted it, as in Chrome.
    bool feedback = hasPermission(WebExtensionPermission::declarativeNetRequestFeedback());
    if (!feedback && tab && !tab->extensionHasTemporaryPermission()) {
        completionHandler(toWebExtensionError(apiName, nullString(), "the 'activeTab' permission has not been granted by the user for the tab"_s));
        return;
    }

    // The first call starts the recording: the rules are compiled again to
    // report their matches.
    if (!m_declarativeNetRequestReportsMatchesHaiku) {
        m_declarativeNetRequestReportsMatchesHaiku = true;
        loadDeclarativeNetRequestRules([](bool) { });
    }

    auto oldest = WallTime::now() - declarativeNetRequestMatchLifetime;
    Ref matched = JSON::Array::create();
    for (auto& match : m_declarativeNetRequestMatchesHaiku) {
        if (match.timeStamp < oldest || (tabIdentifier && match.tabIdentifier != *tabIdentifier))
            continue;
        double milliseconds = std::floor(match.timeStamp.secondsSinceEpoch().milliseconds());
        if (minimumTime && milliseconds < *minimumTime)
            continue;
        if (!feedback) {
            RefPtr matchTab = getTab(match.tabIdentifier);
            if (!matchTab || !matchTab->extensionHasTemporaryPermission())
                continue;
        }
        Ref rule = JSON::Object::create();
        rule->setDouble("ruleId"_s, match.ruleIdentifier);
        rule->setString("rulesetId"_s, match.rulesetIdentifier);
        Ref info = JSON::Object::create();
        info->setObject("rule"_s, WTF::move(rule));
        info->setDouble("tabId"_s, toWebAPI(match.tabIdentifier));
        info->setDouble("timeStamp"_s, milliseconds);
        matched->pushObject(WTF::move(info));
    }
    Ref result = JSON::Object::create();
    result->setArray("rulesMatchedInfo"_s, WTF::move(matched));
    completionHandler(result->toJSONString());
}

// Chrome's request types and methods as WebCore's: the same table the rule
// translation uses (WebExtensionDeclarativeNetRequestRulesHaiku.cpp).
static std::optional<WebCore::ContentExtensions::ResourceType> resourceTypeForTestHaiku(const String& type)
{
    using WebCore::ContentExtensions::ResourceType;
    static constexpr std::pair<ASCIILiteral, ResourceType> types[] {
        { "main_frame"_s, ResourceType::TopDocument }, { "sub_frame"_s, ResourceType::ChildDocument },
        { "stylesheet"_s, ResourceType::StyleSheet }, { "script"_s, ResourceType::Script }, { "image"_s, ResourceType::Image },
        { "font"_s, ResourceType::Font }, { "media"_s, ResourceType::Media }, { "xmlhttprequest"_s, ResourceType::Fetch },
        { "websocket"_s, ResourceType::WebSocket }, { "ping"_s, ResourceType::Ping }, { "csp_report"_s, ResourceType::CSPReport },
        // Types WebCore cannot tell apart are its wider ones (#367), as the
        // translator maps them; webtransport, webbundle and speculative never
        // match (isUnmatchableResourceTypeForTestHaiku).
        { "other"_s, ResourceType::Other }, { "object"_s, ResourceType::Other }, { "webtransport"_s, ResourceType::Other },
        { "webbundle"_s, ResourceType::Other }, { "speculative"_s, ResourceType::Other },
        { "beacon"_s, ResourceType::Other }, { "web_manifest"_s, ResourceType::Other }, { "xml_dtd"_s, ResourceType::Other },
        { "object_subrequest"_s, ResourceType::Other }, { "imageset"_s, ResourceType::Image }, { "json"_s, ResourceType::Script },
        { "xslt"_s, ResourceType::StyleSheet },
    };
    for (auto& [name, resourceType] : types) {
        if (type == name)
            return resourceType;
    }
    return std::nullopt;
}

static std::optional<WebCore::ContentExtensions::RequestMethod> requestMethodForTestHaiku(const String& method)
{
    using WebCore::ContentExtensions::RequestMethod;
    static constexpr std::pair<ASCIILiteral, RequestMethod> methods[] {
        { "get"_s, RequestMethod::Get }, { "head"_s, RequestMethod::Head }, { "options"_s, RequestMethod::Options },
        { "trace"_s, RequestMethod::Trace }, { "put"_s, RequestMethod::Put }, { "delete"_s, RequestMethod::Delete },
        { "post"_s, RequestMethod::Post }, { "patch"_s, RequestMethod::Patch }, { "connect"_s, RequestMethod::Connect },
    };
    auto lowercase = method.convertToASCIILowercase();
    for (auto& [name, requestMethod] : methods) {
        if (lowercase == name)
            return requestMethod;
    }
    return std::nullopt;
}

void WebExtensionContext::declarativeNetRequestTestMatchOutcomeHaiku(String&& requestJSON, String&& optionsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "declarativeNetRequest.testMatchOutcome()"_s;
    RefPtr requestValue = JSON::Value::parseJSON(requestJSON);
    RefPtr request = requestValue ? requestValue->asObject() : nullptr;
    if (!request) {
        completionHandler(toWebExtensionError(apiName, "request"_s, "it must be an object"_s));
        return;
    }
    URL url { request->getString("url"_s) };
    if (!url.isValid()) {
        completionHandler(toWebExtensionError(apiName, "url"_s, "it must be a valid URL"_s));
        return;
    }
    auto typeName = request->getString("type"_s);
    auto type = resourceTypeForTestHaiku(typeName);
    if (!type) {
        completionHandler(toWebExtensionError(apiName, "type"_s, "it must be a resource type"_s));
        return;
    }
    // No load of these types happens here, so no rule matches one (#367).
    if (typeName == "webtransport"_s || typeName == "webbundle"_s || typeName == "speculative"_s) {
        completionHandler(String("{\"matchedRules\":[]}"_s));
        return;
    }
    auto method = WebCore::ContentExtensions::RequestMethod::Get;
    if (RefPtr value = request->getValue("method"_s)) {
        auto requested = value->asString().isNull() ? std::nullopt : requestMethodForTestHaiku(value->asString());
        if (!requested) {
            completionHandler(toWebExtensionError(apiName, "method"_s, "it must be a request method"_s));
            return;
        }
        method = *requested;
    }
    URL initiator;
    if (RefPtr value = request->getValue("initiator"_s)) {
        initiator = URL { value->asString() };
        if (!initiator.isValid()) {
            completionHandler(toWebExtensionError(apiName, "initiator"_s, "it must be a valid URL"_s));
            return;
        }
    }
    // Firefox's {includeOtherExtensions}: the rules of the other extensions
    // too, their matches carrying the extension's id.
    bool includeOtherExtensions = false;
    if (RefPtr optionsValue = optionsJSON.isEmpty() ? nullptr : JSON::Value::parseJSON(optionsJSON)) {
        RefPtr options = optionsValue->asObject();
        if (!options && optionsValue->type() != JSON::Value::Type::Null) {
            completionHandler(toWebExtensionError(apiName, "options"_s, "it must be an object"_s));
            return;
        }
        if (RefPtr value = options ? options->getValue("includeOtherExtensions"_s) : nullptr) {
            auto boolean = value->asBoolean();
            if (!boolean) {
                completionHandler(toWebExtensionError(apiName, "includeOtherExtensions"_s, "it must be a boolean"_s));
                return;
            }
            includeOtherExtensions = *boolean;
        }
    }
    // Chrome: -1, a request that is not a tab's, unless given.
    double tab = -1;
    if (RefPtr value = request->getValue("tabId"_s)) {
        auto number = value->asDouble();
        if (!number || (*number != -1 && !toWebExtensionTabIdentifier(*number))) {
            completionHandler(toWebExtensionError(apiName, "tabId"_s, "it must be a tab identifier"_s));
            return;
        }
        tab = *number;
    }

    // The contexts whose rules apply: this one, and with includeOtherExtensions
    // every other loaded one of the controller.
    Vector<Ref<WebExtensionContext>> contexts { *this };
    if (includeOtherExtensions) {
        if (RefPtr controller = extensionController()) {
            for (Ref context : controller->extensionContexts()) {
                if (context.ptr() != this && context->isLoaded() && context->nativeDeclarativeNetRequestAllowed())
                    contexts.append(WTF::move(context));
            }
        }
    }
    auto test = [weakThis = WeakPtr { *this }, contexts, url = WTF::move(url), initiator = WTF::move(initiator), type = *type, method, tab,
        completionHandler = WTF::move(completionHandler)] mutable {
        RefPtr protectedThis = weakThis.get();
        Ref matched = JSON::Array::create();
        for (auto& context : contexts) {
            if (!protectedThis || !context->isLoaded())
                continue;
            // The rules of that tab when session rules name it.
            RefPtr<API::ContentRuleList> rules = context->m_nativeDNRRules;
            if (auto found = context->m_nativeDNRTabRules.find(tab); found != context->m_nativeDNRTabRules.end())
                rules = found->value;
            if (!rules)
                continue;
            using namespace WebCore::ContentExtensions;
            ContentExtensionsBackend backend;
            Ref<WebCore::ContentExtensions::CompiledContentExtension> compiled = const_cast<WebCompiledContentRuleList&>(rules->compiledRuleList());
            backend.addContentExtension("declarativeNetRequest"_s, WTF::move(compiled), { }, ContentExtension::ShouldCompileCSS::No);
            // The rules as they run for loads: the main frame's own address for
            // a main_frame request, else the initiator's (or the request's) as
            // the page's and the frame's.
            URL document = type == ResourceType::TopDocument || !initiator.isValid() ? url : initiator;
            WebCore::ContentExtensions::ResourceLoadInfo info { url, document, document, type, type == ResourceType::TopDocument, method };
            HashSet<String> seen;
            for (auto& list : backend.actionsForResourceLoad(info)) {
                for (auto& action : list.actions) {
                    // Each rule carries its id and ruleset when its matches are
                    // reported (ReportIdentifierAction).
                    if (auto* report = std::get_if<ReportIdentifierAction>(&action.data())) {
                        if (!seen.add(makeString(report->identifier, '/', report->string)).isNewEntry)
                            continue;
                        Ref rule = JSON::Object::create();
                        rule->setDouble("ruleId"_s, report->identifier);
                        rule->setString("rulesetId"_s, report->string);
                        // Firefox's MatchedRule.extensionId: for another extension's rule.
                        if (context.ptr() != protectedThis.get())
                            rule->setString("extensionId"_s, context->uniqueIdentifier());
                        matched->pushObject(WTF::move(rule));
                    }
                }
            }
        }
        Ref result = JSON::Object::create();
        result->setArray("matchedRules"_s, WTF::move(matched));
        completionHandler(result->toJSONString());
    };
    // The rules report their ids only once compiled to report matches: start
    // that where it has not been, and test once every such load finished.
    auto pending = std::make_shared<std::pair<size_t, decltype(test)>>(1, WTF::move(test));
    for (auto& context : contexts) {
        if (context->m_declarativeNetRequestReportsMatchesHaiku)
            continue;
        context->m_declarativeNetRequestReportsMatchesHaiku = true;
        // Without either permission the rules compile as they are (no
        // reports): a load would only supersede one in progress, such as an
        // updateDynamicRules() of that extension, which then fails.
        if (!context->hasPermission(WebExtensionPermission::declarativeNetRequestFeedback()) && !context->hasPermission(WebExtensionPermission::activeTab()))
            continue;
        ++pending->first;
        context->loadDeclarativeNetRequestRules([pending](bool) {
            if (!--pending->first)
                pending->second();
        });
    }
    if (!--pending->first)
        pending->second();
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
