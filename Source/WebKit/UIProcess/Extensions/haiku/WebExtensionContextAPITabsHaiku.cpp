/*
 * Copyright (C) 2023-2024 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "BrowserTabRegistryHaiku.h"
#include "MessageSenderInlines.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionMessageReplyMarkers.h"
#include "WebExtensionController.h"
#include "WebKitContext.h"
#include "WebExtensionMessageSenderParameters.h"
#include "WebExtensionMessageTargetParameters.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTabQueryParameters.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionTab.h"
#include "WebExtensionTabsExtraHaiku.h"
#include "WebExtensionWindow.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"
#include "WebViewPrivate.h"
#if !PLATFORM(HAIKU)
#include "ImageOptions.h"
#include <WebCore/ShareableBitmap.h>
#endif
#if PLATFORM(HAIKU)
#include <Bitmap.h>
#endif
#include "SummitHaikuTypes.h"
#include <WebCore/UserContentURLPattern.h>
#include <wtf/Box.h>
#include <wtf/CallbackAggregator.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/Base64.h>
#include <cstring>
#include <limits>

#if USE(SKIA)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkPixmap.h>
#include <skia/core/SkStream.h>
#include <skia/encode/SkJpegEncoder.h>
#include <skia/encode/SkPngEncoder.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#else
#include <BitmapStream.h>
#include <DataIO.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>
#endif

namespace WebKit {
void WebExtensionContext::tabsSendMessage(WebExtensionTabIdentifier identifier, const WebExtensionMessage& message, const WebExtensionMessageTargetParameters& target, const WebExtensionMessageSenderParameters& sender, bool userGesture, CompletionHandler<void(std::expected<WebExtensionMessage, WebExtensionError>&&)>&& completion)
{
    static constexpr auto apiName = "tabs.sendMessage()"_s;
    RefPtr tab = getTab(identifier);
    if (!tab || !tab->isOpen()) {
        completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
        return;
    }
    RefPtr page = tab->nativePage();
    if (!page) {
        completion(toWebExtensionError(apiName, nullString(), "the receiving document is unavailable"_s));
        return;
    }
    auto world = isURLForThisExtension(tab->url()) ? WebExtensionContentWorldType::Main : WebExtensionContentWorldType::ContentScript;
    auto targets = processes({ WebExtensionEventListenerType::RuntimeOnMessage }, { world }, [&](auto&, auto& listenerPage, auto&) {
        return listenerPage.identifier() == page->identifier();
    });
    auto noReceiver = makeUnexpected(String { webExtensionNoReceiverError });
    if (targets.isEmpty()) {
        completion(WTF::move(noReceiver));
        return;
    }
    auto scopedTarget = target;
    scopedTarget.pageProxyIdentifier = page->identifier();
    auto completeSender = sender;
    completeSender.windowIdentifier = windowIdentifierForPage(sender.pageProxyIdentifier);
    // The target remains in this extension's namespace and is checked again
    // against the actual frame and document in each receiving web process.
    auto hadListener = Box<bool>::create(false);
    Ref aggregator = EagerCallbackAggregator<void(std::optional<WebExtensionMessage>)>::create(
        [hadListener, completion = WTF::move(completion), noReceiver = WTF::move(noReceiver)](std::optional<WebExtensionMessage>&& reply) mutable {
            if (!reply && !*hadListener) {
                completion(WTF::move(noReceiver));
                return;
            }
            // A listener's rejected promise (#369) arrives as a JSON-form marker.
            if (auto json = reply ? reply->json() : std::nullopt; json && isWebExtensionReplyError(*json)) {
                completion(makeUnexpected(webExtensionReplyErrorMessage(*json)));
                return;
            }
            completion(reply ? WTF::move(*reply) : WebExtensionMessage { });
        }, std::nullopt);
    for (Ref process : targets) {
        process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchTabsMessageEvent(world, message, scopedTarget, completeSender, userGesture),
            [aggregator, hadListener](std::optional<WebExtensionMessage>&& reply, bool delivered) {
                *hadListener |= delivered;
                if (reply)
                    aggregator.get()(WTF::move(reply));
            }, this->identifier());
    }
}

void WebExtensionContext::tabsGet(WebExtensionTabIdentifier identifier, CompletionHandler<void(std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&&)>&& completion)
{
    RefPtr tab = getTab(identifier);
    if (!tab || !tab->isOpen()) {
        completion(toWebExtensionError("tabs.get()"_s, nullString(), "tab not found"_s));
        return;
    }
    completion({ tab->parameters() });
}

void WebExtensionContext::tabsGetCurrent(WebPageProxyIdentifier page, CompletionHandler<void(std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&&)>&& completion)
{
    RefPtr tab = getCurrentTab(page, IncludeExtensionViews::No);
    // Background pages and unassociated extension views are not browser tabs.
    if (!tab || !tab->isOpen()) {
        completion({ std::nullopt });
        return;
    }
    completion({ tab->parameters() });
}

void WebExtensionContext::tabsQuery(WebPageProxyIdentifier page, const WebExtensionTabQueryParameters& query, CompletionHandler<void(std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&&)>&& completion)
{
    if ((query.index && *query.index > 9007199254740991ULL)
        || (query.windowIdentifier && !isValid(query.windowIdentifier))
        || (query.titlePattern && query.titlePattern->contains('\0'))) {
        completion(toWebExtensionError("tabs.query()"_s, "info"_s, "invalid query parameters"_s));
        return;
    }
    MatchPatternSet urlPatterns;
    if (query.urlPatterns) {
        for (auto& source : *query.urlPatterns) {
            RefPtr pattern = source.contains('\0') ? nullptr : WebExtensionMatchPattern::getOrCreate(source);
            if (!pattern || !pattern->isSupported()) {
                completion(toWebExtensionError("tabs.query()"_s, "url"_s, "unsupported or invalid match pattern"_s));
                return;
            }
            urlPatterns.add(pattern.releaseNonNull());
        }
    }
    RefPtr currentWindow = getWindow(WebExtensionWindowConstants::CurrentIdentifier, page);
    // Firefox's hidden tabs (tabs.hide), not the inactive ones.
    auto isHiddenTab = [registry = extensionController()->nativeBrowserTabs()](const WebPageProxy& page) {
        auto* extras = registry->extrasIfExists(page.identifier());
        return extras && extras->hidden;
    };
    Vector<WebExtensionTabParameters> result;
    for (Ref window : openWindows()) {
        if (!window->isOpen() || !window->extensionHasAccess())
            continue;
        bool isCurrentWindow = currentWindow && currentWindow->identifier() == window->identifier();
        if (query.windowIdentifier) {
            if (isCurrent(query.windowIdentifier) ? !isCurrentWindow : window->identifier() != *query.windowIdentifier)
                continue;
        }
        if (query.currentWindow && *query.currentWindow != isCurrentWindow)
            continue;
        if (query.frontmostWindow && *query.frontmostWindow != window->isFrontmost())
            continue;
        if (query.windowType && !query.windowType->contains(window->type() == WebExtensionWindow::Type::Popup ? WebExtensionWindow::TypeFilter::Popup : WebExtensionWindow::TypeFilter::Normal))
            continue;
        for (Ref tab : window->tabs()) {
            if (!tab->isOpen() || !tab->extensionHasAccess())
                continue;
            RefPtr nativePage = tab->nativePage();
            if (!nativePage)
                continue;
            bool active = tab->isActive();
            if ((query.index && *query.index != tab->index())
                || (query.active && *query.active != active)
                || (query.selected && *query.selected != tab->isSelected())
                || (query.hidden && *query.hidden != isHiddenTab(*nativePage))
                || (query.loading && *query.loading == tab->isLoadingComplete())
                || (query.audible && *query.audible != nativePage->isPlayingAudio())
                || (query.discarded && *query.discarded != tab->isDiscarded())
                || (query.muted && *query.muted != nativePage->isAudioMuted())
                || (query.pinned && *query.pinned != tab->isPinned()))
                continue;
            // The tabs permission exposes metadata, not website execution or
            // network access. Keep that separate from the host access check.
            if ((query.urlPatterns || query.titlePattern)
                && !hasPermission(WebExtensionPermission::tabs(), tab.ptr()) && !tab->extensionHasPermission())
                continue;
            if (query.urlPatterns) {
                bool matches = false;
                OptionSet<WebExtensionMatchPattern::Options> options;
                if (hasAccessToFileURLs())
                    options.add(WebExtensionMatchPattern::Options::AllowFileScheme);
                for (auto& pattern : urlPatterns) {
                    if (pattern->matchesURL(tab->url(), options)) {
                        matches = true;
                        break;
                    }
                }
                if (!matches)
                    continue;
            }
            if (query.titlePattern && !WebCore::matchesWildcardPattern(*query.titlePattern, tab->title()))
                continue;
            result.append(tab->parameters());
        }
    }
    completion(WTF::move(result));
}
// Tab groups (tabs.group, tabs.ungroup and tabGroups): the browser owns them
// and reports them with BWebKitContext::SetBrowserWindowTabGroups; a change
// is a TAB_GROUPS browser command, answered once the browser reported it.

static constexpr std::array tabGroupColorsHaiku { "grey"_s, "blue"_s, "red"_s, "yellow"_s, "green"_s, "pink"_s, "purple"_s, "cyan"_s, "orange"_s };

// Chrome's texts for an unknown group or tab.
static String noTabGroupErrorHaiku(double identifier)
{
    return makeString("No group with id: "_s, String::number(identifier), "."_s);
}

static String noTabErrorHaiku(double identifier)
{
    return makeString("No tab with id: "_s, String::number(identifier), "."_s);
}

// A tabGroups.TabGroup, or null when the extension may not see its window
// (a private window without private access).
static RefPtr<JSON::Object> tabGroupObjectHaiku(const WebExtensionContext& context, const BrowserTabGroupHaiku& group)
{
    RefPtr window = context.getOrCreateNativeWindow(group.windowIdentifier);
    if (!window || !window->extensionHasAccess())
        return nullptr;
    Ref object = JSON::Object::create();
    object->setInteger("id"_s, group.identifier);
    object->setBoolean("collapsed"_s, group.collapsed);
    object->setString("color"_s, group.color);
    object->setString("title"_s, group.title);
    object->setDouble("windowId"_s, toWebAPI(window->identifier()));
    // Chrome 137's groups shared with other people: there are none.
    object->setBoolean("shared"_s, false);
    return object;
}

static std::optional<int32_t> tabGroupIdentifierHaiku(std::optional<double> value)
{
    if (!value || !std::isfinite(*value) || std::trunc(*value) != *value || *value < 1 || *value > std::numeric_limits<int32_t>::max())
        return std::nullopt;
    return static_cast<int32_t>(*value);
}

static void moveTabsIntoWindowHaiku(Vector<Ref<WebExtensionTab>>&& tabs, size_t position, Ref<WebExtensionWindow>&& window, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completion)
{
    if (position == tabs.size()) {
        completion({ });
        return;
    }
    Ref tab = tabs[position];
    tab->moveToIndex(-1, window.ptr(), [tabs = WTF::move(tabs), position, window, completion = WTF::move(completion)](std::expected<void, WebExtensionError>&& result) mutable {
        if (!result) {
            completion(makeUnexpected(result.error()));
            return;
        }
        moveTabsIntoWindowHaiku(WTF::move(tabs), position + 1, WTF::move(window), WTF::move(completion));
    });
}

// tabs.group()'s GROUP command, once the tabs are in the group's window. A
// tab just moved there is named only when its view is in that window, which
// can be a moment after the move was answered: try again for up to a second.
static void sendGroupTabsCommandHaiku(Ref<WebExtensionContext> context, Vector<Ref<WebExtensionTab>>&& tabs, Ref<WebExtensionWindow>&& target,
    std::optional<int32_t> groupIdentifier, const String& apiName, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion, unsigned attempt)
{
    Ref nativeArguments = JSON::Object::create();
    if (groupIdentifier)
        nativeArguments->setInteger("groupId"_s, *groupIdentifier);
    BMessage command(B_WEBKIT_BROWSER_COMMAND);
    bool complete = command.AddUInt32("command", B_WEBKIT_BROWSER_TAB_GROUPS) == B_OK && command.AddString("method", "group") == B_OK
        && command.AddString("arguments", makeUTF8CString(nativeArguments->toJSONString()).legacyCStringPointer()) == B_OK
        && context->addNativeBrowserCommandWindow(command, target);
    for (auto& tab : tabs) {
        RefPtr window = complete && tab->isOpen() ? tab->window() : nullptr;
        complete = window && window->nativeWindowIdentifier() == target->nativeWindowIdentifier() && context->addNativeBrowserCommandTab(command, tab);
    }
    if (!complete) {
        if (attempt < 20) {
            RunLoop::mainSingleton().dispatchAfter(50_ms, [context, tabs = WTF::move(tabs), target = WTF::move(target), groupIdentifier, apiName, completion = WTF::move(completion), attempt]() mutable {
                sendGroupTabsCommandHaiku(context, WTF::move(tabs), WTF::move(target), groupIdentifier, apiName, WTF::move(completion), attempt + 1);
            });
            return;
        }
        completion(toWebExtensionError(apiName, nullString(), "the tab is not available in the browser"_s));
        return;
    }
    context->sendNativeBrowserQueryHaiku(WTF::move(command), apiName, [apiName, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
        if (!result) {
            completion(WTF::move(result));
            return;
        }
        // The browser answers {"groupId": id}; the extension gets the number.
        RefPtr answer = JSON::Value::parseJSON(*result);
        RefPtr answerObject = answer ? answer->asObject() : nullptr;
        auto identifier = answerObject ? answerObject->getInteger("groupId"_s) : std::nullopt;
        if (!identifier) {
            completion(toWebExtensionError(apiName, nullString(), "the browser did not name the group"_s));
            return;
        }
        completion(String::number(*identifier));
    });
}

void WebExtensionContext::tabGroupsHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    bool tabsMethod = method == "groupTabs"_s || method == "ungroupTabs"_s;
    auto apiName = tabsMethod ? makeString("tabs."_s, method == "groupTabs"_s ? "group"_s : "ungroup"_s, "()"_s) : makeString("tabGroups."_s, method, "()"_s);
    static constexpr std::array methods { "get"_s, "query"_s, "update"_s, "move"_s, "groupTabs"_s, "ungroupTabs"_s };
    if (std::ranges::find(methods, method) == methods.end() || (!tabsMethod && !hasPermission("tabGroups"_s))) {
        completion(toWebExtensionError(apiName, nullString(), "permission denied"_s));
        return;
    }
    RefPtr controller = extensionController();
    RefPtr arguments = JSON::Value::parseJSON(argumentsJSON);
    RefPtr object = arguments ? arguments->asObject() : nullptr;
    if (!controller || !object) {
        completion(toWebExtensionError(apiName, nullString(), "the arguments are not an object"_s));
        return;
    }
    auto registry = controller->nativeBrowserTabs();
    // A group this extension may see.
    auto findGroup = [&](std::optional<double> value) -> const BrowserTabGroupHaiku* {
        auto identifier = tabGroupIdentifierHaiku(value);
        auto* group = identifier ? registry->group(*identifier) : nullptr;
        return group && tabGroupObjectHaiku(*this, *group) ? group : nullptr;
    };
    auto answerWithGroup = [this, protectedThis = Ref { *this }, registry](int32_t identifier, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion) {
        auto* group = registry->group(identifier);
        RefPtr object = group ? tabGroupObjectHaiku(*this, *group) : nullptr;
        completion(object ? object->toJSONString() : String { "null"_s });
    };

    if (method == "get"_s) {
        auto value = object->getDouble("groupId"_s);
        auto* group = findGroup(value);
        if (!group) {
            completion(makeUnexpected(noTabGroupErrorHaiku(value.value_or(0))));
            return;
        }
        answerWithGroup(group->identifier, WTF::move(completion));
        return;
    }

    if (method == "query"_s) {
        RefPtr<WebExtensionWindow> window;
        if (auto windowId = object->getDouble("windowId"_s)) {
            auto identifier = toWebExtensionWindowIdentifier(*windowId);
            window = isValid(identifier) ? getWindow(*identifier) : nullptr;
            if (!window) {
                completion(Ref { JSON::Array::create() }->toJSONString());
                return;
            }
        }
        auto collapsed = object->getBoolean("collapsed"_s);
        auto color = object->getString("color"_s);
        auto title = object->getString("title"_s);
        Ref result = JSON::Array::create();
        // Shared groups (Chrome 137): there are none.
        if (object->getBoolean("shared"_s).value_or(false)) {
            completion(result->toJSONString());
            return;
        }
        for (auto& group : registry->groups()) {
            RefPtr groupObject = tabGroupObjectHaiku(*this, group);
            if (!groupObject || (window && window->nativeWindowIdentifier() != group.windowIdentifier)
                || (collapsed && *collapsed != group.collapsed) || (!color.isNull() && color != group.color)
                || (!title.isNull() && !WebCore::matchesWildcardPattern(title, group.title)))
                continue;
            result->pushObject(groupObject.releaseNonNull());
        }
        completion(result->toJSONString());
        return;
    }

    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    auto addCommand = [&](ASCIILiteral nativeMethod, const JSON::Object& nativeArguments) {
        return message.AddUInt32("command", B_WEBKIT_BROWSER_TAB_GROUPS) == B_OK
            && message.AddString("method", nativeMethod.characters()) == B_OK
            && message.AddString("arguments", makeUTF8CString(nativeArguments.toJSONString()).legacyCStringPointer()) == B_OK;
    };

    if (method == "update"_s || method == "move"_s) {
        auto value = object->getDouble("groupId"_s);
        auto* group = findGroup(value);
        if (!group) {
            completion(makeUnexpected(noTabGroupErrorHaiku(value.value_or(0))));
            return;
        }
        int32_t identifier = group->identifier;
        RefPtr window = getOrCreateNativeWindow(group->windowIdentifier);
        Ref nativeArguments = JSON::Object::create();
        nativeArguments->setInteger("groupId"_s, identifier);
        RefPtr<WebExtensionWindow> targetWindow;
        if (method == "update"_s) {
            if (RefPtr title = object->getValue("title"_s)) {
                if (title->type() != JSON::Value::Type::String) {
                    completion(toWebExtensionError(apiName, "title"_s, "a string is expected"_s));
                    return;
                }
                nativeArguments->setString("title"_s, title->asString());
            }
            if (RefPtr color = object->getValue("color"_s)) {
                if (std::ranges::find(tabGroupColorsHaiku, color->asString()) == tabGroupColorsHaiku.end()) {
                    completion(toWebExtensionError(apiName, "color"_s, "it is not a tab group color"_s));
                    return;
                }
                nativeArguments->setString("color"_s, color->asString());
            }
            if (RefPtr collapsed = object->getValue("collapsed"_s)) {
                if (!collapsed->asBoolean()) {
                    completion(toWebExtensionError(apiName, "collapsed"_s, "a boolean is expected"_s));
                    return;
                }
                nativeArguments->setBoolean("collapsed"_s, *collapsed->asBoolean());
            }
        } else {
            auto index = object->getDouble("index"_s);
            if (!index || !std::isfinite(*index) || std::trunc(*index) != *index || *index < -1 || *index > std::numeric_limits<int32_t>::max()) {
                completion(toWebExtensionError(apiName, "index"_s, "it must be -1 or a tab position"_s));
                return;
            }
            nativeArguments->setInteger("index"_s, static_cast<int32_t>(*index));
            if (auto windowId = object->getDouble("windowId"_s)) {
                auto windowIdentifier = toWebExtensionWindowIdentifier(*windowId);
                targetWindow = isValid(windowIdentifier) ? getWindow(*windowIdentifier) : nullptr;
                if (!targetWindow) {
                    completion(toWebExtensionError(apiName, "windowId"_s, "window not found"_s));
                    return;
                }
                if (window && targetWindow->isPrivate() != window->isPrivate()) {
                    completion(toWebExtensionError(apiName, nullString(), "groups cannot move between private and normal windows"_s));
                    return;
                }
                if (window && targetWindow->nativeWindowIdentifier() == window->nativeWindowIdentifier())
                    targetWindow = nullptr;
            }
        }
        bool complete = window && addCommand(method == "update"_s ? "update"_s : "move"_s, nativeArguments) && addNativeBrowserCommandWindow(message, *window);
        if (complete && targetWindow) {
            auto state = registry->window(targetWindow->nativeWindowIdentifier());
            complete = state && state->messenger.IsValid() && message.AddMessenger("target_window", state->messenger) == B_OK;
        }
        if (!complete) {
            completion(toWebExtensionError(apiName, nullString(), "the group is not available in the browser"_s));
            return;
        }
        sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [identifier, answerWithGroup = WTF::move(answerWithGroup), completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                completion(WTF::move(result));
                return;
            }
            answerWithGroup(identifier, WTF::move(completion));
        });
        return;
    }

    // tabs.group() and tabs.ungroup(): the tabs, each one an open tab this
    // extension may see.
    RefPtr identifiers = object->getArray("tabIds"_s);
    if (!identifiers)
        identifiers = JSON::Array::create();
    Vector<Ref<WebExtensionTab>> tabs;
    for (auto& value : *identifiers) {
        auto number = value->asDouble();
        auto identifier = number ? toWebExtensionTabIdentifier(*number) : std::nullopt;
        RefPtr tab = isValid(identifier) ? getTab(*identifier) : nullptr;
        if (!tab || !tab->isOpen() || !tab->extensionHasAccess() || !tab->window()) {
            completion(makeUnexpected(noTabErrorHaiku(number.value_or(0))));
            return;
        }
        if (!tabs.containsIf([&](auto& existing) { return existing.ptr() == tab.get(); }))
            tabs.append(tab.releaseNonNull());
    }
    if (tabs.isEmpty()) {
        completion(makeUnexpected(String { "You must specify at least one tab."_s }));
        return;
    }

    if (method == "ungroupTabs"_s) {
        // One command per window, each naming that window's tabs.
        Vector<std::pair<Ref<WebExtensionWindow>, Vector<Ref<WebExtensionTab>>>> windows;
        for (auto& tab : tabs) {
            RefPtr page = tab->nativePage();
            RefPtr tabWindow = tab->window();
            if (!page || !tabWindow || registry->groupOf(page->identifier()) == -1)
                continue;
            Ref window = tabWindow.releaseNonNull();
            auto index = windows.findIf([&](auto& entry) { return entry.first.ptr() == window.ptr(); });
            if (index == notFound) {
                windows.append({ window, { } });
                index = windows.size() - 1;
            }
            windows[index].second.append(tab);
        }
        if (windows.isEmpty()) {
            completion(String { "null"_s });
            return;
        }
        auto error = Box<String>::create();
        Ref aggregator = MainRunLoopCallbackAggregator::create([error, completion = WTF::move(completion)]() mutable {
            if (!error->isNull())
                completion(makeUnexpected(*error));
            else
                completion(String { "null"_s });
        });
        for (auto& [window, windowTabs] : windows) {
            BMessage command(B_WEBKIT_BROWSER_COMMAND);
            bool complete = command.AddUInt32("command", B_WEBKIT_BROWSER_TAB_GROUPS) == B_OK && command.AddString("method", "ungroup") == B_OK
                && command.AddString("arguments", "{}") == B_OK && addNativeBrowserCommandWindow(command, window);
            for (auto& tab : windowTabs)
                complete = complete && addNativeBrowserCommandTab(command, tab);
            if (!complete) {
                *error = toErrorString(apiName, nullString(), "the tab is not available in the browser"_s);
                continue;
            }
            sendNativeBrowserQueryHaiku(WTF::move(command), apiName, [error, aggregator](std::expected<String, WebExtensionError>&& result) {
                if (!result)
                    *error = result.error();
            });
        }
        return;
    }

    // tabs.group(): into the group named, or a new group of the window named
    // (else of the first tab's window). Tabs of other windows move there first,
    // as in Chrome.
    const BrowserTabGroupHaiku* group = nullptr;
    RefPtr<WebExtensionWindow> window;
    if (RefPtr groupId = object->getValue("groupId"_s); groupId && groupId->type() != JSON::Value::Type::Null) {
        group = findGroup(groupId->asDouble());
        if (!group) {
            completion(makeUnexpected(noTabGroupErrorHaiku(groupId->asDouble().value_or(0))));
            return;
        }
        window = getOrCreateNativeWindow(group->windowIdentifier);
    } else if (auto windowId = object->getDouble("windowId"_s)) {
        auto identifier = toWebExtensionWindowIdentifier(*windowId);
        window = isValid(identifier) ? getWindow(*identifier) : nullptr;
        if (!window) {
            completion(makeUnexpected(makeString("No window with id: "_s, String::number(*windowId), "."_s)));
            return;
        }
    } else
        window = tabs.first()->window();
    if (!window) {
        completion(toWebExtensionError(apiName, nullString(), "window not found"_s));
        return;
    }
    Vector<Ref<WebExtensionTab>> moving;
    for (auto& tab : tabs) {
        if (tab->isPrivate() != window->isPrivate()) {
            completion(toWebExtensionError(apiName, nullString(), "tabs cannot be grouped across private and normal windows"_s));
            return;
        }
        if (RefPtr tabWindow = tab->window(); !tabWindow || tabWindow->nativeWindowIdentifier() != window->nativeWindowIdentifier())
            moving.append(tab);
    }
    std::optional<int32_t> groupIdentifier = group ? std::optional { group->identifier } : std::nullopt;
    Ref target = window.releaseNonNull();
    moveTabsIntoWindowHaiku(WTF::move(moving), 0, Ref { target }, [protectedThis = Ref { *this }, tabs = WTF::move(tabs), target, groupIdentifier, apiName, completion = WTF::move(completion)](std::expected<void, WebExtensionError>&& moved) mutable {
        if (!moved) {
            completion(makeUnexpected(moved.error()));
            return;
        }
        sendGroupTabsCommandHaiku(protectedThis, WTF::move(tabs), WTF::move(target), groupIdentifier, apiName, WTF::move(completion), 0);
    });
}

void WebExtensionContext::nativeTabGroupsDidChangeHaiku(const Vector<BrowserTabGroupHaiku>& before, const Vector<BrowserTabGroupHaiku>& after)
{
    if (!isLoaded())
        return;
    // tabs.onUpdated {groupId} for every tab that joined or left a group.
    HashMap<WebPageProxyIdentifier, int32_t> oldGroups, newGroups;
    for (auto& group : before) {
        for (auto page : group.pages)
            oldGroups.set(page, group.identifier);
    }
    for (auto& group : after) {
        for (auto page : group.pages)
            newGroups.set(page, group.identifier);
    }
    auto reportTab = [&](WebPageProxyIdentifier page) {
        if (RefPtr tab = getTab(page))
            didChangeTabProperties(*tab, { WebExtensionTab::ChangedProperties::GroupIdentifier });
    };
    for (auto& entry : oldGroups) {
        auto now = newGroups.find(entry.key);
        if (now == newGroups.end() || now->value != entry.value)
            reportTab(entry.key);
    }
    for (auto& entry : newGroups) {
        if (!oldGroups.contains(entry.key))
            reportTab(entry.key);
    }

    if (!hasPermission("tabGroups"_s))
        return;
    auto fire = [&](WebExtensionEventListenerType type, const String& json) {
        wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, type, json] {
            // tabGroups events travel as the history events do (one JSON argument).
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, json));
        });
    };
    auto find = [](const Vector<BrowserTabGroupHaiku>& groups, int32_t identifier) -> const BrowserTabGroupHaiku* {
        for (auto& group : groups) {
            if (group.identifier == identifier)
                return &group;
        }
        return nullptr;
    };
    // A group that moved to another window was removed from one and created
    // in the other, as Chrome reports it.
    for (auto& group : before) {
        auto* now = find(after, group.identifier);
        if (now && now->windowIdentifier == group.windowIdentifier)
            continue;
        auto cached = m_nativeTabGroupsHaiku.take(group.identifier);
        if (RefPtr object = tabGroupObjectHaiku(*this, group))
            cached = object->toJSONString();
        if (!cached.isNull())
            fire(WebExtensionEventListenerType::TabGroupsOnRemoved, cached);
    }
    for (auto& group : after) {
        RefPtr object = tabGroupObjectHaiku(*this, group);
        if (!object) {
            m_nativeTabGroupsHaiku.remove(group.identifier);
            continue;
        }
        auto json = object->toJSONString();
        m_nativeTabGroupsHaiku.set(group.identifier, json);
        auto* old = find(before, group.identifier);
        if (!old || old->windowIdentifier != group.windowIdentifier) {
            fire(WebExtensionEventListenerType::TabGroupsOnCreated, json);
            continue;
        }
        if (old->title != group.title || old->color != group.color || old->collapsed != group.collapsed)
            fire(WebExtensionEventListenerType::TabGroupsOnUpdated, json);
        // Moved along the window: its first tab is elsewhere among as many
        // tabs (opening or closing a tab before it is no move).
        if (old->index != group.index && old->windowTabCount == group.windowTabCount && old->pages == group.pages)
            fire(WebExtensionEventListenerType::TabGroupsOnMoved, json);
    }
}

// The picture as a data URL, encoded off the main thread: encoding several
// megapixels takes long enough to stall the browser.
// pixels: premultiplied, 32 bits, BGRA in memory (rgba: RGBA).
void encodeCapturedTabHaiku(Vector<uint8_t>&& pixels, int width, int height, size_t rowBytes, bool rgba, WebExtensionTab::ImageFormat imageFormat, uint8_t imageQuality, CompletionHandler<void(std::expected<URL, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "tabs.captureVisibleTab()"_s;
    static NeverDestroyed<Ref<WorkQueue>> queue { WorkQueue::create("org.webkit.haiku.tabsCaptureVisibleTab"_s) };
    queue.get()->dispatch([pixels = WTF::move(pixels), width, height, rowBytes, rgba, imageFormat, imageQuality, completionHandler = WTF::move(completionHandler)]() mutable {
#if USE(SKIA)
        SkPixmap pixmap(SkImageInfo::Make(width, height, rgba ? kRGBA_8888_SkColorType : kBGRA_8888_SkColorType, kPremul_SkAlphaType), pixels.span().data(), rowBytes);
        SkDynamicMemoryWStream stream;
        bool encoded = false;
        if (imageFormat == WebExtensionTab::ImageFormat::JPEG) {
            SkJpegEncoder::Options options;
            options.fQuality = imageQuality;
            encoded = SkJpegEncoder::Encode(&stream, pixmap, options);
        } else
            encoded = SkPngEncoder::Encode(&stream, pixmap, { });
        String dataURL;
        if (encoded) {
            auto data = stream.detachAsData();
            auto base64 = base64EncodeToString(std::span { static_cast<const uint8_t*>(data->data()), data->size() });
            dataURL = makeString("data:"_s, imageFormat == WebExtensionTab::ImageFormat::JPEG ? "image/jpeg"_s : "image/png"_s, ";base64,"_s, base64);
        }
#else
        // Without Skia (the app_server backend) the Translation Kit encodes, as
        // ImageBufferHaiku's platformEncodeData does; its JPEG translator keeps
        // its own quality setting. Haiku's frames are BGRA.
        UNUSED_PARAM(imageQuality);
        UNUSED_PARAM(rgba);
        auto* bitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32);
        size_t copyBytes = std::min<size_t>(rowBytes, bitmap->BytesPerRow());
        for (int row = 0; row < height; ++row)
            std::memcpy(static_cast<uint8_t*>(bitmap->Bits()) + row * bitmap->BytesPerRow(), pixels.span().data() + row * rowBytes, copyBytes);
        BBitmapStream input(bitmap);
        BMallocIO output;
        bool encoded = BTranslatorRoster::Default()->Translate(&input, nullptr, nullptr, &output,
            imageFormat == WebExtensionTab::ImageFormat::JPEG ? B_JPEG_FORMAT : B_PNG_FORMAT) == B_OK;
        String dataURL;
        if (encoded && output.BufferLength()) {
            auto base64 = base64EncodeToString(std::span { static_cast<const uint8_t*>(output.Buffer()), output.BufferLength() });
            dataURL = makeString("data:"_s, imageFormat == WebExtensionTab::ImageFormat::JPEG ? "image/jpeg"_s : "image/png"_s, ";base64,"_s, base64);
        }
#endif
        RunLoop::mainSingleton().dispatch([dataURL = WTF::move(dataURL).isolatedCopy(), completionHandler = WTF::move(completionHandler)]() mutable {
            if (dataURL.isEmpty()) {
                completionHandler(toWebExtensionError(apiName, nullString(), "the picture could not be encoded"_s));
                return;
            }
            completionHandler(URL { dataURL });
        });
    });
}

// The picture is the frame the tab's view is showing: the page as composited,
// in device pixels (twice the CSS size on a 200% screen, as in other browsers).
void WebExtensionContext::tabsCaptureVisibleTab(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionWindowIdentifier> windowIdentifier, WebExtensionTab::ImageFormat imageFormat, uint8_t imageQuality, CompletionHandler<void(std::expected<URL, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "tabs.captureVisibleTab()"_s;
    RefPtr window = getWindow(windowIdentifier.value_or(WebExtensionWindowConstants::CurrentIdentifier), webPageProxyIdentifier);
    if (!window) {
        completionHandler(toWebExtensionError(apiName, nullString(), "window not found"_s));
        return;
    }
    RefPtr activeTab = window->activeTab();
    if (!activeTab) {
        completionHandler(toWebExtensionError(apiName, nullString(), "active tab not found"_s));
        return;
    }
    if (!activeTab->extensionHasPermission()) {
        completionHandler(toWebExtensionError(apiName, nullString(), "either the 'activeTab' permission or granted host permissions for the current website are required"_s));
        return;
    }
    RefPtr page = activeTab->nativePage();
#if PLATFORM(HAIKU)
    RefPtr client = page ? page->pageClient() : nullptr;
    auto frame = client ? static_cast<WebView&>(*client).presentedFrameHaiku() : nullptr;
    if (!frame || !frame->image) {
        completionHandler(URL { });
        return;
    }
    // Copy the pixels now: the frame's buffer belongs to the web process's
    // swap chain and goes back to it once a newer frame replaces this one.
    auto bounds = frame->image->Bounds();
    int width = bounds.IntegerWidth() + 1;
    int height = bounds.IntegerHeight() + 1;
    size_t rowBytes = frame->image->BytesPerRow();
    Vector<uint8_t> pixels(rowBytes * height);
    std::memcpy(pixels.mutableSpan().data(), frame->image->Bits(), pixels.size());
    frame = nullptr;
    encodeCapturedTabHaiku(WTF::move(pixels), width, height, rowBytes, false, imageFormat, imageQuality, WTF::move(completionHandler));
#else
    // WPE (Android): the visible part of the page painted again into a bitmap
    // by its web process, in device pixels. (What the GPU composited is not
    // read back.)
    if (!page) {
        completionHandler(URL { });
        return;
    }
    page->takeSnapshotLegacy({ }, { }, { SnapshotOption::VisibleContentRect, SnapshotOption::ExcludeSelectionHighlighting }, [imageFormat, imageQuality, completionHandler = WTF::move(completionHandler)](std::optional<WebCore::ShareableBitmap::Handle>&& handle) mutable {
        RefPtr bitmap = handle ? WebCore::ShareableBitmap::create(WTF::move(*handle), WebCore::SharedMemory::Protection::ReadOnly) : nullptr;
        auto image = bitmap ? bitmap->createPlatformImage(WebCore::BackingStoreCopy::DontCopyBackingStore) : nullptr;
        SkPixmap pixmap;
        if (!image || !image->peekPixels(&pixmap) || (pixmap.colorType() != kRGBA_8888_SkColorType && pixmap.colorType() != kBGRA_8888_SkColorType)) {
            completionHandler(URL { });
            return;
        }
        Vector<uint8_t> pixels(pixmap.computeByteSize());
        std::memcpy(pixels.mutableSpan().data(), pixmap.addr(), pixels.size());
        encodeCapturedTabHaiku(WTF::move(pixels), pixmap.width(), pixmap.height(), pixmap.rowBytes(), pixmap.colorType() == kRGBA_8888_SkColorType, imageFormat, imageQuality, WTF::move(completionHandler));
    });
#endif
}
// Within a window the host reorders its tabs; into another one it moves the
// tab's page view there (as dragging a tab between windows does).
void WebExtensionContext::tabsMove(Vector<WebExtensionTabIdentifier> tabIdentifiers, std::optional<WebExtensionWindowIdentifier> windowIdentifier, double targetIndex, CompletionHandler<void(std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "tabs.move()"_s;
    Vector<Ref<WebExtensionTab>> tabs;
    for (auto& identifier : tabIdentifiers) {
        RefPtr tab = getTab(identifier);
        if (!tab || !tab->isOpen()) {
            completionHandler(toWebExtensionError(apiName, nullString(), makeString("tab '"_s, identifier.toUInt64(), "' was not found"_s)));
            return;
        }
        tabs.append(tab.releaseNonNull());
    }
    RefPtr window = windowIdentifier ? getWindow(*windowIdentifier) : nullptr;
    if (windowIdentifier && !window) {
        completionHandler(toWebExtensionError(apiName, nullString(), "window not found"_s));
        return;
    }
    if (!std::isfinite(targetIndex) || targetIndex < -1 || targetIndex > std::numeric_limits<int32_t>::max()) {
        completionHandler(toWebExtensionError(apiName, "index"_s, "it must be -1 or a tab position"_s));
        return;
    }
    // A private window's pages have their own session, as in Chrome.
    for (auto& tab : tabs) {
        if (window && tab->isPrivate() != window->isPrivate()) {
            completionHandler(toWebExtensionError(apiName, nullString(), "tabs cannot move between private and normal windows"_s));
            return;
        }
    }
    // One after another, each to the position after the previous one, as the
    // API describes; -1 keeps appending.
    class TabMover final : public RefCounted<TabMover> {
    public:
        TabMover(Vector<Ref<WebExtensionTab>>&& tabs, RefPtr<WebExtensionWindow>&& window, double targetIndex, CompletionHandler<void(std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&&)>&& completion)
            : m_tabs(WTF::move(tabs)), m_window(WTF::move(window)), m_targetIndex(targetIndex), m_completion(WTF::move(completion)) { }

        void move(size_t position)
        {
            if (position == m_tabs.size()) {
                Vector<WebExtensionTabParameters> result;
                for (auto& tab : m_tabs)
                    result.append(tab->parameters());
                m_completion(WTF::move(result));
                return;
            }
            int32_t index = m_targetIndex < 0 ? -1 : static_cast<int32_t>(m_targetIndex) + static_cast<int32_t>(position);
            m_tabs[position]->moveToIndex(index, m_window.get(), [protectedThis = Ref { *this }, position](std::expected<void, WebExtensionError>&& result) {
                if (!result) {
                    protectedThis->m_completion(makeUnexpected(result.error()));
                    return;
                }
                protectedThis->move(position + 1);
            });
        }

    private:
        Vector<Ref<WebExtensionTab>> m_tabs;
        RefPtr<WebExtensionWindow> m_window;
        double m_targetIndex;
        CompletionHandler<void(std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&&)> m_completion;
    };
    adoptRef(*new TabMover(WTF::move(tabs), WTF::move(window), targetIndex, WTF::move(completionHandler)))->move(0);
}

}
#endif
