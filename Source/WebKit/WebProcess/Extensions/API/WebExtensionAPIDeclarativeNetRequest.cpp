/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDeclarativeNetRequest.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#if ENABLE(CONTENT_EXTENSIONS)
#include "haiku/WebExtensionDeclarativeNetRequestURLFilter.h"
#endif
#include <cmath>
#include <wtf/text/MakeString.h>

// C++ port of Cocoa/WebExtensionAPIDeclarativeNetRequestCocoa.mm. Only argument
// types are checked here. Rule contents are validated by the UI process against
// the native content-rule translator, and an unsupported rule rejects the promise.

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/declarativeNetRequest

static constexpr auto addRulesKey = "addRules"_s;
static constexpr auto removeRuleIdsKey = "removeRuleIds"_s;
static constexpr auto ruleIdsKey = "ruleIds"_s;
static constexpr auto enableRulesetIdsKey = "enableRulesetIds"_s;
static constexpr auto disableRulesetIdsKey = "disableRulesetIds"_s;
static constexpr auto regexKey = "regex"_s;
static constexpr auto isCaseSensitiveKey = "isCaseSensitive"_s;
static constexpr auto requireCapturingKey = "requireCapturing"_s;

static RefPtr<JSON::Value> member(const JSON::Object& object, const String& key)
{
    RefPtr value = object.getValue(key);
    return value && !value->isNull() ? value : nullptr;
}

static std::expected<Vector<String>, String> stringArray(const JSON::Object& object, const String& key)
{
    RefPtr value = member(object, key);
    if (!value)
        return Vector<String> { };
    RefPtr array = value->asArray();
    if (!array)
        return makeUnexpected(toErrorString(nullString(), key, "it must be an array of strings"_s));
    Vector<String> result;
    for (Ref item : *array) {
        auto string = item->asString();
        if (string.isNull())
            return makeUnexpected(toErrorString(nullString(), key, "it must be an array of strings"_s));
        result.append(WTF::move(string));
    }
    return result;
}

static std::expected<Vector<double>, String> ruleIdentifierArray(const JSON::Object& object, const String& key)
{
    RefPtr value = member(object, key);
    if (!value)
        return Vector<double> { };
    RefPtr array = value->asArray();
    if (!array)
        return makeUnexpected(toErrorString(nullString(), key, "it must be an array of integers"_s));
    Vector<double> result;
    for (Ref item : *array) {
        auto number = item->asDouble();
        if (!number || !std::isfinite(*number) || std::trunc(*number) != *number)
            return makeUnexpected(toErrorString(nullString(), key, "it must be an array of integers"_s));
        result.append(*number);
    }
    return result;
}

static void reply(WebExtensionCallbackHandler& callback, std::expected<void, WebExtensionError>&& result)
{
    if (!result) {
        callback.reportError(result.error());
        return;
    }
    callback.call();
}

void WebExtensionAPIDeclarativeNetRequest::updateEnabledRulesets(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object"_s);
        return;
    }
    auto enable = stringArray(*object, enableRulesetIdsKey);
    if (!enable) {
        outExceptionString = enable.error();
        return;
    }
    auto disable = stringArray(*object, disableRulesetIdsKey);
    if (!disable) {
        outExceptionString = disable.error();
        return;
    }

    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestUpdateEnabledRulesets(*enable, *disable), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
        reply(callback, WTF::move(result));
    }, extensionContext().identifier());
}

void WebExtensionAPIDeclarativeNetRequest::getEnabledRulesets(Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestGetEnabledRulesets(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](Vector<String>&& enabledRulesets) {
        callback->call(fromArray(callback->globalContext(), WTF::move(enabledRulesets)));
    }, extensionContext().identifier());
}

void WebExtensionAPIDeclarativeNetRequest::updateRules(bool session, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object"_s);
        return;
    }

    String rulesToAddJSON;
    if (RefPtr value = member(*object, addRulesKey)) {
        RefPtr rules = value->asArray();
        if (!rules) {
            outExceptionString = toErrorString(nullString(), addRulesKey, "it must be an array of objects"_s);
            return;
        }
        for (Ref rule : *rules) {
            if (!rule->asObject()) {
                outExceptionString = toErrorString(nullString(), addRulesKey, "it must be an array of objects"_s);
                return;
            }
        }
        rulesToAddJSON = rules->toJSONString();
    }

    auto ruleIDsToRemove = ruleIdentifierArray(*object, removeRuleIdsKey);
    if (!ruleIDsToRemove) {
        outExceptionString = ruleIDsToRemove.error();
        return;
    }

    auto completion = [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
        reply(callback, WTF::move(result));
    };
    if (session)
        WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestUpdateSessionRules(WTF::move(rulesToAddJSON), WTF::move(*ruleIDsToRemove)), WTF::move(completion), extensionContext().identifier());
    else
        WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestUpdateDynamicRules(WTF::move(rulesToAddJSON), WTF::move(*ruleIDsToRemove)), WTF::move(completion), extensionContext().identifier());
}

void WebExtensionAPIDeclarativeNetRequest::getRules(bool session, RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    Vector<double> ruleIDs;
    if (filter && !filter->isNull()) {
        RefPtr object = filter->asObject();
        if (!object) {
            outExceptionString = toErrorString(nullString(), "filter"_s, "it must be an object"_s);
            return;
        }
        auto identifiers = ruleIdentifierArray(*object, ruleIdsKey);
        if (!identifiers) {
            outExceptionString = identifiers.error();
            return;
        }
        ruleIDs = WTF::move(*identifiers);
    }

    auto completion = [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call(fromJSON(callback->globalContext(), JSON::Value::parseJSON(result.value())));
    };
    if (session)
        WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestGetSessionRules(WTF::move(ruleIDs)), WTF::move(completion), extensionContext().identifier());
    else
        WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestGetDynamicRules(WTF::move(ruleIDs)), WTF::move(completion), extensionContext().identifier());
}

void WebExtensionAPIDeclarativeNetRequest::updateDynamicRules(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    updateRules(false, WTF::move(options), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDeclarativeNetRequest::getDynamicRules(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    getRules(false, WTF::move(filter), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDeclarativeNetRequest::updateSessionRules(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    updateRules(true, WTF::move(options), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDeclarativeNetRequest::getSessionRules(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    getRules(true, WTF::move(filter), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDeclarativeNetRequest::getMatchedRules(RefPtr<JSON::Value> filter, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    Ref extensionContext = this->extensionContext();
    if (!extensionContext->hasPermission("declarativeNetRequestFeedback"_s) && !extensionContext->hasPermission("activeTab"_s)) {
        outExceptionString = toErrorString(nullString(), nullString(), "either the 'declarativeNetRequestFeedback' or 'activeTab' permission is required"_s);
        return;
    }
    if (filter && filter->type() != JSON::Value::Type::Null && !filter->asObject()) {
        outExceptionString = toErrorString(nullString(), "filter"_s, "it must be an object"_s);
        return;
    }
    // WebCore reports each matching rule (the rules carry their ids); the UI
    // process keeps the last five minutes of them.
    String filterJSON = filter && filter->asObject() ? filter->toJSONString() : String("{}"_s);
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestGetMatchedRulesHaiku(filterJSON), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call(fromJSON(callback->globalContext(), JSON::Value::parseJSON(result.value())));
    }, extensionContext->identifier());
}

void WebExtensionAPIDeclarativeNetRequest::testMatchOutcome(RefPtr<JSON::Value> request, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    Ref extensionContext = this->extensionContext();
    if (!extensionContext->hasPermission("declarativeNetRequestFeedback"_s)) {
        outExceptionString = toErrorString(nullString(), nullString(), "the 'declarativeNetRequestFeedback' permission is required"_s);
        return;
    }
    if (!request || !request->asObject()) {
        outExceptionString = toErrorString(nullString(), "request"_s, "it must be an object"_s);
        return;
    }
    // Firefox's {includeOtherExtensions}.
    if (options && options->type() != JSON::Value::Type::Null && !options->asObject()) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object"_s);
        return;
    }
    String optionsJSON = options && options->asObject() ? options->toJSONString() : emptyString();
    // The UI process runs the extension's compiled rules on the request.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestTestMatchOutcomeHaiku(request->toJSONString(), optionsJSON), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call(fromJSON(callback->globalContext(), JSON::Value::parseJSON(result.value())));
    }, extensionContext->identifier());
}

void WebExtensionAPIDeclarativeNetRequest::isRegexSupported(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "regexOptions"_s, "it must be an object"_s);
        return;
    }
    RefPtr regexValue = member(*object, regexKey);
    auto regex = regexValue ? regexValue->asString() : String();
    if (regex.isNull()) {
        outExceptionString = toErrorString(nullString(), regexKey, "it must be a string"_s);
        return;
    }
    bool caseSensitive = true;
    if (RefPtr value = member(*object, isCaseSensitiveKey)) {
        auto boolean = value->asBoolean();
        if (!boolean) {
            outExceptionString = toErrorString(nullString(), isCaseSensitiveKey, "it must be a boolean"_s);
            return;
        }
        caseSensitive = *boolean;
    }
    bool requireCapturing = false;
    if (RefPtr value = member(*object, requireCapturingKey)) {
        auto boolean = value->asBoolean();
        if (!boolean) {
            outExceptionString = toErrorString(nullString(), requireCapturingKey, "it must be a boolean"_s);
            return;
        }
        requireCapturing = *boolean;
    }

    // Answer with the parser the rule loader uses, so a supported expression is
    // exactly one that a regexFilter rule can be installed with. Capturing
    // groups are kept for regexSubstitution (a redirect matches the original
    // expression), so requireCapturing does not change the answer.
    UNUSED_VARIABLE(requireCapturing);
    bool supported = false;
    auto reason = "syntaxError"_s;
#if ENABLE(CONTENT_EXTENSIONS)
    Ref condition = JSON::Object::create();
    condition->setString("regexFilter"_s, regex);
    condition->setBoolean("isUrlFilterCaseSensitive"_s, caseSensitive);
    auto parsed = WebExtensionDeclarativeNetRequestURLFilter::parse(condition.get());
    supported = !!parsed;
    // Chrome's memoryLimitExceeded: valid, but too large once compiled.
    if (!parsed && WebExtensionDeclarativeNetRequestURLFilter::isMemoryLimitError(parsed.error()))
        reason = "memoryLimitExceeded"_s;
#else
    UNUSED_VARIABLE(caseSensitive);
#endif

    Ref result = JSON::Object::create();
    result->setBoolean("isSupported"_s, supported);
    if (!supported)
        result->setString("reason"_s, reason);
    callback->call(fromJSON(callback->globalContext(), WTF::move(result)));
}

void WebExtensionAPIDeclarativeNetRequest::setExtensionActionOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "extensionActionOptions"_s, "it must be an object"_s);
        return;
    }
    // {displayActionCountAsBadgeText, tabUpdate: {tabId, increment}} (#367):
    // the UI process counts the requests the extension's rules acted on per
    // tab and shows the count as the action's badge.
    std::optional<bool> display;
    if (RefPtr value = member(*object, "displayActionCountAsBadgeText"_s)) {
        display = value->asBoolean();
        if (!display) {
            outExceptionString = toErrorString(nullString(), "displayActionCountAsBadgeText"_s, "it must be a boolean"_s);
            return;
        }
    }
    std::optional<std::pair<WebExtensionTabIdentifier, double>> tabUpdate;
    if (RefPtr value = member(*object, "tabUpdate"_s)) {
        RefPtr update = value->asObject();
        if (!update) {
            outExceptionString = toErrorString(nullString(), "tabUpdate"_s, "it must be an object"_s);
            return;
        }
        RefPtr tabValue = member(*update, "tabId"_s);
        auto tabNumber = tabValue ? tabValue->asDouble() : std::nullopt;
        auto tabIdentifier = tabNumber ? toWebExtensionTabIdentifier(*tabNumber) : std::nullopt;
        if (!tabIdentifier || !isValid(tabIdentifier)) {
            outExceptionString = toErrorString(nullString(), "tabId"_s, "it must be a valid tab identifier"_s);
            return;
        }
        RefPtr incrementValue = member(*update, "increment"_s);
        auto increment = incrementValue ? incrementValue->asDouble() : std::nullopt;
        if (!increment || !std::isfinite(*increment) || std::trunc(*increment) != *increment) {
            outExceptionString = toErrorString(nullString(), "increment"_s, "it must be an integer"_s);
            return;
        }
        tabUpdate = { *tabIdentifier, *increment };
    }
    Ref extensionContext = this->extensionContext();
    auto identifier = extensionContext->identifier();
    auto incrementTab = [protectedThis = Ref { *this }, identifier, tabUpdate](Ref<WebExtensionCallbackHandler>&& callback) {
        if (!tabUpdate) {
            callback->call();
            return;
        }
        WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestIncrementActionCount(tabUpdate->first, tabUpdate->second), [callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            reply(callback, WTF::move(result));
        }, identifier);
    };
    // The display choice first, so {displayActionCountAsBadgeText: true,
    // tabUpdate} works in one call.
    if (!display) {
        incrementTab(WTF::move(callback));
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestDisplayActionCountAsBadgeText(*display), [callback = WTF::move(callback), incrementTab = WTF::move(incrementTab)](std::expected<void, WebExtensionError>&& result) mutable {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        incrementTab(WTF::move(callback));
    }, identifier);
}

// updateStaticRules({rulesetId, disableRuleIds, enableRuleIds}) and
// getDisabledRuleIds({rulesetId}) (#367).
void WebExtensionAPIDeclarativeNetRequest::staticRules(ASCIILiteral method, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object"_s);
        return;
    }
    RefPtr rulesetValue = member(*object, "rulesetId"_s);
    if (!rulesetValue || rulesetValue->asString().isNull()) {
        outExceptionString = toErrorString(nullString(), "rulesetId"_s, "it must be a string"_s);
        return;
    }
    if (method == "update"_s) {
        for (auto key : { "disableRuleIds"_s, "enableRuleIds"_s }) {
            if (!member(*object, key))
                continue;
            auto identifiers = ruleIdentifierArray(*object, key);
            if (!identifiers) {
                outExceptionString = identifiers.error();
                return;
            }
        }
    }
    bool returnsIdentifiers = method == "get"_s;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestStaticRulesHaiku(method, object->toJSONString()), [protectedThis = Ref { *this }, callback = WTF::move(callback), returnsIdentifiers](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        if (!returnsIdentifiers) {
            callback->call();
            return;
        }
        callback->call(fromJSON(callback->globalContext(), JSON::Value::parseJSON(result.value())));
    }, extensionContext().identifier());
}

void WebExtensionAPIDeclarativeNetRequest::updateStaticRules(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    staticRules("update"_s, WTF::move(options), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDeclarativeNetRequest::getDisabledRuleIds(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    staticRules("get"_s, WTF::move(options), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDeclarativeNetRequest::getAvailableStaticRuleCount(Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DeclarativeNetRequestGetAvailableStaticRuleCount(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](double count) {
        callback->call(JSValueMakeNumber(callback->globalContext(), count));
    }, extensionContext().identifier());
}

// Chrome's enum objects map UPPER_CASE names to the values rules use.
static RefPtr<JSON::Object> enumObjectHaiku(std::initializer_list<std::pair<ASCIILiteral, ASCIILiteral>> members)
{
    Ref object = JSON::Object::create();
    for (auto& [name, value] : members)
        object->setString(name, value);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::ruleActionTypes()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/declarativeNetRequest#type-RuleActionType
    return enumObjectHaiku({ { "BLOCK"_s, "block"_s }, { "REDIRECT"_s, "redirect"_s }, { "ALLOW"_s, "allow"_s }, { "UPGRADE_SCHEME"_s, "upgradeScheme"_s },
        { "MODIFY_HEADERS"_s, "modifyHeaders"_s }, { "ALLOW_ALL_REQUESTS"_s, "allowAllRequests"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::headerOperations()
{
    return enumObjectHaiku({ { "APPEND"_s, "append"_s }, { "SET"_s, "set"_s }, { "REMOVE"_s, "remove"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::resourceTypes()
{
    return enumObjectHaiku({ { "MAIN_FRAME"_s, "main_frame"_s }, { "SUB_FRAME"_s, "sub_frame"_s }, { "STYLESHEET"_s, "stylesheet"_s }, { "SCRIPT"_s, "script"_s },
        { "IMAGE"_s, "image"_s }, { "FONT"_s, "font"_s }, { "OBJECT"_s, "object"_s }, { "XMLHTTPREQUEST"_s, "xmlhttprequest"_s }, { "PING"_s, "ping"_s },
        { "CSP_REPORT"_s, "csp_report"_s }, { "MEDIA"_s, "media"_s }, { "WEBSOCKET"_s, "websocket"_s }, { "WEBTRANSPORT"_s, "webtransport"_s },
        { "WEBBUNDLE"_s, "webbundle"_s }, { "OTHER"_s, "other"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::requestMethods()
{
    return enumObjectHaiku({ { "CONNECT"_s, "connect"_s }, { "DELETE"_s, "delete"_s }, { "GET"_s, "get"_s }, { "HEAD"_s, "head"_s }, { "OPTIONS"_s, "options"_s },
        { "PATCH"_s, "patch"_s }, { "POST"_s, "post"_s }, { "PUT"_s, "put"_s }, { "OTHER"_s, "other"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::domainTypes()
{
    return enumObjectHaiku({ { "FIRST_PARTY"_s, "firstParty"_s }, { "THIRD_PARTY"_s, "thirdParty"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::unsupportedRegexReasons()
{
    return enumObjectHaiku({ { "SYNTAX_ERROR"_s, "syntaxError"_s }, { "MEMORY_LIMIT_EXCEEDED"_s, "memoryLimitExceeded"_s } });
}

// Chrome's onRuleMatchedDebug: only for extensions with the
// declarativeNetRequestFeedback permission. Chrome further limits it to
// unpacked extensions; Summit has no such distinction for this permission.
bool WebExtensionAPIDeclarativeNetRequest::isPropertyAllowed(const ASCIILiteral& name, WebPage*)
{
    Ref context = extensionContext();
    if (context->isUnsupportedAPI(propertyPath(), name)) [[unlikely]]
        return false;
    if (name == "onRuleMatchedDebug"_s)
        return context->hasPermission("declarativeNetRequestFeedback"_s);
    return true;
}

WebExtensionAPIEvent& WebExtensionAPIDeclarativeNetRequest::onRuleMatchedDebug()
{
    if (!m_onRuleMatchedDebug)
        m_onRuleMatchedDebug = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DeclarativeNetRequestOnRuleMatchedDebugHaiku);
    return *m_onRuleMatchedDebug;
}

void WebExtensionContextProxy::dispatchDeclarativeNetRequestRuleMatchedDebugEventHaiku(const String& infoJSON)
{
    // infoJSON is Chrome's MatchedRuleInfoDebug ({request, rule}).
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        namespaceObject.declarativeNetRequest().onRuleMatchedDebug().invokeListenersWithJSONArguments({ infoJSON });
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
