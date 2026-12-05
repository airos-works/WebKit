/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIHistory.h"
#include "WebExtensionAPIOmnibox.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/DateMath.h>
#include <wtf/URL.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {

static RefPtr<JSON::Object> objectArgument(const JSON::Value* value, ASCIILiteral name, String& exception)
{
    RefPtr object = value ? const_cast<JSON::Value*>(value)->asObject() : nullptr;
    if (!object)
        exception = toErrorString(nullString(), name, "an object is expected"_s);
    return object;
}

static bool copyNumber(const JSON::Object& from, JSON::Object& to, ASCIILiteral key, String& exception)
{
    RefPtr value = from.getValue(key);
    if (!value)
        return true;
    auto number = value->asDouble();
    if (!number || !std::isfinite(*number)) {
        exception = toErrorString(nullString(), key, "a number is expected"_s);
        return false;
    }
    to.setDouble(key, *number);
    return true;
}

// A time: milliseconds since the epoch, or (as Firefox's extensionTypes.Date
// takes) a Date, which arrives here as its ISO string, or a string of either.
static bool copyTime(const JSON::Object& from, JSON::Object& to, ASCIILiteral key, String& exception)
{
    RefPtr value = from.getValue(key);
    if (!value)
        return true;
    std::optional<double> time = value->asDouble();
    if (auto text = value->asString(); !text.isNull()) {
        auto trimmed = text.trim(isASCIIWhitespace<char16_t>);
        if (auto number = parseInteger<int64_t>(trimmed); number)
            time = static_cast<double>(*number);
        else if (trimmed.containsOnlyASCII()) {
            auto latin1 = makeLatin1CString(trimmed);
            bool isLocalTime = false;
            auto parsed = parseES5Date(byteCast<Latin1Character>(latin1.span()), isLocalTime);
            if (std::isnan(parsed))
                parsed = parseDate(byteCast<Latin1Character>(latin1.span()));
            if (std::isfinite(parsed))
                time = parsed;
        }
    }
    if (!time || !std::isfinite(*time)) {
        exception = toErrorString(nullString(), key, "a number, a Date or a date string is expected"_s);
        return false;
    }
    to.setDouble(key, *time);
    return true;
}

// The url member, which must be a valid absolute URL.
static bool copyURL(const JSON::Object& from, JSON::Object& to, String& exception)
{
    auto url = from.getString("url"_s);
    if (url.isNull() || !URL { url }.isValid()) {
        exception = toErrorString(nullString(), "url"_s, "a valid URL is expected"_s);
        return false;
    }
    to.setString("url"_s, url);
    return true;
}

void WebExtensionAPIHistory::search(RefPtr<JSON::Value> queryInfo, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = objectArgument(queryInfo.get(), "query"_s, exception);
    if (!object)
        return;
    auto text = object->getString("text"_s);
    if (text.isNull()) {
        exception = toErrorString(nullString(), "text"_s, "a string is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("text"_s, text);
    // Chrome's defaults: the last 24 hours, at most 100 results.
    if (!copyTime(*object, arguments, "startTime"_s, exception) || !copyTime(*object, arguments, "endTime"_s, exception) || !copyNumber(*object, arguments, "maxResults"_s, exception))
        return;
    query("search"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIHistory::getVisits(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = objectArgument(details.get(), "details"_s, exception);
    Ref arguments = JSON::Object::create();
    if (!object || !copyURL(*object, arguments, exception))
        return;
    query("getVisits"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIHistory::addUrl(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = objectArgument(details.get(), "details"_s, exception);
    Ref arguments = JSON::Object::create();
    if (!object || !copyURL(*object, arguments, exception))
        return;
    if (auto title = object->getString("title"_s); !title.isNull())
        arguments->setString("title"_s, title);
    if (!copyTime(*object, arguments, "visitTime"_s, exception))
        return;
    // Firefox's transition (TransitionType), recorded with the visit.
    if (RefPtr transition = object->getValue("transition"_s)) {
        static constexpr std::array transitions { "link"_s, "typed"_s, "auto_bookmark"_s, "auto_subframe"_s, "manual_subframe"_s,
            "generated"_s, "auto_toplevel"_s, "form_submit"_s, "reload"_s, "keyword"_s, "keyword_generated"_s };
        auto name = transition->asString();
        if (std::ranges::find(transitions, name) == transitions.end()) {
            exception = toErrorString(nullString(), "transition"_s, "it is not a transition type"_s);
            return;
        }
        arguments->setString("transition"_s, name);
    }
    query("addUrl"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIHistory::deleteUrl(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = objectArgument(details.get(), "details"_s, exception);
    Ref arguments = JSON::Object::create();
    if (!object || !copyURL(*object, arguments, exception))
        return;
    query("deleteUrl"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIHistory::deleteRange(RefPtr<JSON::Value> range, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = objectArgument(range.get(), "range"_s, exception);
    if (!object)
        return;
    if (!object->getValue("startTime"_s) || !object->getValue("endTime"_s)) {
        exception = toErrorString(nullString(), "range"_s, "'startTime' and 'endTime' are required"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    if (!copyTime(*object, arguments, "startTime"_s, exception) || !copyTime(*object, arguments, "endTime"_s, exception))
        return;
    query("deleteRange"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIHistory::deleteAll(Ref<WebExtensionCallbackHandler>&& callback)
{
    query("deleteAll"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPIHistory::query(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::HistoryQueryHaiku(method, arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            if (result->isEmpty() || *result == "null"_s) {
                callback->call();
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
            callback->call(value.get());
        }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPIHistory::onVisited()
{
    if (!m_onVisited)
        m_onVisited = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::HistoryOnVisited);
    return *m_onVisited;
}

WebExtensionAPIEvent& WebExtensionAPIHistory::onVisitRemoved()
{
    if (!m_onVisitRemoved)
        m_onVisitRemoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::HistoryOnVisitRemoved);
    return *m_onVisitRemoved;
}

WebExtensionAPIEvent& WebExtensionAPIHistory::onTitleChanged()
{
    if (!m_onTitleChanged)
        m_onTitleChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::HistoryOnTitleChanged);
    return *m_onTitleChanged;
}

void WebExtensionContextProxy::dispatchHistoryEventHaiku(WebExtensionEventListenerType type, const String& json)
{
    // So do the browser's own events (WebExtensionAPIOmnibox.cpp).
    if (dispatchSummitUIEventHaiku(*this, type, json))
        return;
    // tabGroups events travel in this message too (one JSON argument, the group).
    switch (type) {
    case WebExtensionEventListenerType::TabGroupsOnCreated:
    case WebExtensionEventListenerType::TabGroupsOnUpdated:
    case WebExtensionEventListenerType::TabGroupsOnRemoved:
    case WebExtensionEventListenerType::TabGroupsOnMoved:
        enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& groups = namespaceObject.tabGroups();
            auto& event = type == WebExtensionEventListenerType::TabGroupsOnCreated ? groups.onCreated()
                : type == WebExtensionEventListenerType::TabGroupsOnUpdated ? groups.onUpdated()
                : type == WebExtensionEventListenerType::TabGroupsOnRemoved ? groups.onRemoved() : groups.onMoved();
            event.invokeListenersWithJSONArguments({ json });
        });
        return;
    case WebExtensionEventListenerType::DebuggerOnEventHaiku:
    case WebExtensionEventListenerType::DebuggerOnDetachHaiku: {
        // debugger events: a JSON array of the listener's arguments
        // (source, method, params) or (source, reason).
        RefPtr value = JSON::Value::parseJSON(json);
        RefPtr array = value ? value->asArray() : nullptr;
        if (!array)
            return;
        Vector<String> arguments;
        for (Ref argument : *array)
            arguments.append(argument->toJSONString());
        enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& debugger = namespaceObject.debuggerHaiku();
            auto& event = type == WebExtensionEventListenerType::DebuggerOnEventHaiku ? debugger.onEvent() : debugger.onDetach();
            event.invokeListenersWithJSONArguments(arguments);
        });
        return;
    }
    case WebExtensionEventListenerType::ManagementOnInstalled:
    case WebExtensionEventListenerType::ManagementOnUninstalled:
    case WebExtensionEventListenerType::ManagementOnEnabled:
    case WebExtensionEventListenerType::ManagementOnDisabled:
        // management's events (WebExtensionContextAPIManagementHaiku.cpp): one
        // JSON argument, the ExtensionInfo (the id for onUninstalled).
        enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& management = namespaceObject.management();
            auto& event = type == WebExtensionEventListenerType::ManagementOnInstalled ? management.onInstalled()
                : type == WebExtensionEventListenerType::ManagementOnUninstalled ? management.onUninstalled()
                : type == WebExtensionEventListenerType::ManagementOnEnabled ? management.onEnabled() : management.onDisabled();
            event.invokeListenersWithJSONArguments({ json });
        });
        return;
    case WebExtensionEventListenerType::RuntimeOnUpdateAvailable:
        // runtime.onUpdateAvailable({version}), when the browser has a new version ready.
        enumerateNamespaceObjects([&](auto& namespaceObject) {
            namespaceObject.runtime().onUpdateAvailable().invokeListenersWithJSONArguments({ json });
        });
        return;
    default:
        // The namespaces of #393-#395 send their events in this message too.
        if (dispatchExtensionNamespaceEventHaiku(*this, type, json))
            return;
        break;
    }
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        auto& history = namespaceObject.history();
        auto& event = type == WebExtensionEventListenerType::HistoryOnVisited ? history.onVisited()
            : type == WebExtensionEventListenerType::HistoryOnTitleChanged ? history.onTitleChanged() : history.onVisitRemoved();
        event.invokeListenersWithJSONArguments({ json });
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
