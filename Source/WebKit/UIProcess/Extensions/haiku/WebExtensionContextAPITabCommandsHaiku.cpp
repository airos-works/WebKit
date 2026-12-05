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

#include "APINavigation.h"
#include "BrowserCommandBrokerHaiku.h"
#include "BrowserTabRegistryHaiku.h"
#include "ContextualIdentitiesHaiku.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionPermission.h"
#include "WebExtensionController.h"
#include "WebExtensionTabParameters.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindowParameters.h"
#include "WebKitContext.h"
#include "WebExtensionTabsExtraHaiku.h"
#include "PageLoadState.h"
#include "SessionState.h"
#include "APIContentWorld.h"
#include "JavaScriptEvaluationResult.h"
#include "RunJavaScriptParameters.h"
#include "WebPageProxy.h"
#include "ContentWorldShared.h"
#include <WebCore/RunJavaScriptParameters.h>
#include "WebsiteDataStore.h"
#include "SummitHaikuTypes.h"
#include <limits>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/RunLoop.h>

// Ported from Cocoa/API/WebExtensionContextAPITabsCocoa.mm and
// WebExtensionContextAPIWindowsCocoa.mm. Where those call the embedder's
// WKWebExtensionControllerDelegate, this port sends a browser command to the
// native host registered through BWebKitContext::SetBrowserCommandListener.

namespace WebKit {

// Extensions may send the browser to web content, a blank page and their own
// pages. Script, data, local-file, other extensions' and browser-internal URLs
// stay out of reach, which matches what Firefox accepts for these APIs.
static bool canOpenURLInNativeBrowser(const WebExtensionContext& context, const URL& url)
{
    if (!url.isValid())
        return false;
    if (url.protocolIsInHTTPFamily() || url.isAboutBlank())
        return true;
    return context.isURLForThisExtension(url);
}

static bool hasNativeBrowserCommandListener(const WebExtensionController& controller)
{
    auto commands = controller.nativeBrowserCommands();
    return commands && commands->hasListener();
}

// Chrome's own new tab page (Claude in Chrome opens chrome://newtab): the
// browser's new tab, which tabs.create() opens when given no address.
static bool isNewTabPageURLHaiku(const URL& url)
{
    if (!url.protocolIs("chrome"_s) && !url.protocolIs("edge"_s) && !url.protocolIs("about"_s))
        return false;
    auto host = url.protocolIs("about"_s) ? url.path() : url.host();
    return equalLettersIgnoringASCIICase(host, "newtab"_s) && (url.protocolIs("about"_s) || url.path().isEmpty() || url.path() == "/"_s);
}

// The browser's container for a cookieStoreId (0: the profile's own store),
// or why it cannot be used.
// tabs.duplicate(): the original's history, into the copy once its blank
// page has loaded (at most 2 s).
static void restoreSessionWhenLoadedHaiku(Ref<WebPageProxy>&& page, SessionState&& history, Function<void()>&& done, unsigned attempt)
{
    if (page->pageLoadState().isLoading() && attempt < 40) {
        RunLoop::mainSingleton().dispatchAfter(50_ms, [page = WTF::move(page), history = WTF::move(history), done = WTF::move(done), attempt]() mutable {
            restoreSessionWhenLoadedHaiku(WTF::move(page), WTF::move(history), WTF::move(done), attempt + 1);
        });
        return;
    }
    page->restoreFromSessionState(WTF::move(history), true);
    done();
}

static std::expected<uint32_t, String> nativeContainerForCookieStoreHaiku(WebExtensionContext& context, WebExtensionController& extensionController, const String& storeId, bool isPrivateWindow)
{
    if (!context.hasPermission(WebExtensionPermission::cookies()))
        return makeUnexpected(makeString("No permission for cookieStoreId: "_s, storeId));
    auto session = parseWebExtensionCookieStoreIdentifier(storeId);
    auto identifier = session ? webExtensionContainerIdentifier(*session) : std::nullopt;
    auto& containers = extensionController.nativeContainersHaiku();
    if (session && (*session == webExtensionDefaultCookieStoreSessionID()
        || *session == extensionController.configuration().defaultWebsiteDataStore().sessionID())) {
        if (isPrivateWindow)
            return makeUnexpected(String { "Illegal to set non-private cookieStoreId in a private window"_s });
        return 0;
    }
    if (identifier && containers && containers->identity(*identifier)) {
        if (isPrivateWindow)
            return makeUnexpected(String { "Illegal to set non-private cookieStoreId in a private window"_s });
        return *identifier;
    }
    if (session && session->isEphemeral() && isPrivateWindow)
        return 0;
    return makeUnexpected(makeString("Illegal cookieStoreId: "_s, storeId));
}

void WebExtensionContext::tabsCreate(std::optional<WebPageProxyIdentifier> webPageProxyIdentifier, const WebExtensionTabParameters& requestedParameters, CompletionHandler<void(std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&&)>&& completionHandler)
{
    auto parameters = requestedParameters;
    if (parameters.url && isNewTabPageURLHaiku(*parameters.url))
        parameters.url = std::nullopt;
    ASSERT(!parameters.audible);
    ASSERT(!parameters.loading);
    ASSERT(!parameters.privateBrowsing);
    ASSERT(!parameters.readerModeAvailable);

    static constexpr auto apiName = "tabs.create()"_s;

    RefPtr extensionController = this->extensionController();
    if (!extensionController) {
        completionHandler(toWebExtensionError(apiName, nullString(), "the extension is not loaded"_s));
        return;
    }

    if (!hasNativeBrowserCommandListener(*extensionController)) {
        completionHandler(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
        return;
    }

    if (parameters.url && !canOpenURLInNativeBrowser(*this, *parameters.url)) {
        completionHandler(toWebExtensionError(apiName, "url"_s, "it is not a URL this extension can open"_s));
        return;
    }

    // `pinned: true` pins the new tab once the browser has made it;
    // `openInReaderMode: true` asks the browser for Reader view (OPEN_TAB's reader).

    RefPtr window = getWindow(parameters.windowIdentifier.value_or(WebExtensionWindowConstants::CurrentIdentifier), webPageProxyIdentifier);
    if (parameters.windowIdentifier && !window) {
        completionHandler(toWebExtensionError(apiName, nullString(), "window not found"_s));
        return;
    }

    RefPtr<WebExtensionTab> parentTab;
    if (parameters.parentTabIdentifier) {
        parentTab = getTab(parameters.parentTabIdentifier.value());
        if (!parentTab) {
            completionHandler(toWebExtensionError(apiName, nullString(), "parent tab not found"_s));
            return;
        }
    }

    // Firefox's cookieStoreId: open the tab in one of the profile's
    // containers (OPEN_TAB's container), or in its own store.
    uint32_t container = 0;
    if (parameters.cookieStoreIdentifier) {
        auto result = nativeContainerForCookieStoreHaiku(*this, *extensionController, *parameters.cookieStoreIdentifier, window && window->isPrivate());
        if (!result) {
            completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
            return;
        }
        container = *result;
    }

    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    bool complete = message.AddUInt32("command", B_WEBKIT_BROWSER_OPEN_TAB) == B_OK
        && message.AddBool("active", parameters.active.value_or(true)) == B_OK
        && message.AddInt32("index", parameters.index ? static_cast<int32>(std::min<uint64_t>(*parameters.index, std::numeric_limits<int32>::max())) : -1) == B_OK;
    if (complete && parameters.url)
        complete = message.AddString("url", makeUTF8CString(parameters.url->string()).legacyCStringPointer()) == B_OK;
    if (complete && parameters.showingReaderMode.value_or(false))
        complete = message.AddBool("reader", true) == B_OK;
    if (complete && container)
        complete = message.AddUInt32("container", container) == B_OK;
    // Firefox's discarded tabs: unloaded until selected, showing title.
    if (complete && parameters.discarded.value_or(false)) {
        complete = message.AddBool("discarded", true) == B_OK;
        if (complete && parameters.title)
            complete = message.AddString("title", makeUTF8CString(*parameters.title).legacyCStringPointer()) == B_OK;
    }
    // Without an accessible window the host chooses where the tab opens.
    if (complete && window)
        complete = addNativeBrowserCommandWindow(message, *window);
    // The opener is advisory; a host without tab relationships ignores it.
    if (complete && parentTab)
        addNativeBrowserCommandTab(message, *parentTab, "opener", "opener_page_identifier");
    if (!complete) {
        completionHandler(toWebExtensionError(apiName, nullString(), "the window is not available in the browser"_s));
        return;
    }

    std::optional<WebPageProxyIdentifier> openerPage;
    if (parentTab) {
        if (RefPtr page = parentTab->nativePage())
            openerPage = page->identifier();
    }
    sendNativeBrowserCommand(WTF::move(message), apiName, [this, protectedThis = Ref { *this }, muted = parameters.muted.value_or(false), pinned = parameters.pinned.value_or(false), openerPage, completionHandler = WTF::move(completionHandler)](NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completionHandler(makeUnexpected(result.error()));
            return;
        }

        // The host registers the new view before it answers, so the page is
        // already a tab of one of this profile's windows.
        RefPtr newTab = result->size() == 1 ? getOrCreateNativeTab(result->first()) : nullptr;
        if (!newTab) {
            completionHandler(toWebExtensionError(apiName, nullString(), "the browser did not report the new tab"_s));
            return;
        }
        if (RefPtr controller = this->extensionController(); controller && openerPage)
            controller->setOpenerPageHaiku(result->first(), *openerPage);

        if (!newTab->extensionHasAccess()) {
            completionHandler({ });
            return;
        }

        if (pinned) {
            newTab->setPinned(true, [newTab, muted, completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&&) mutable {
                if (!muted) {
                    completionHandler({ newTab->parameters() });
                    return;
                }
                newTab->mute([newTab, completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&&) mutable {
                    completionHandler({ newTab->parameters() });
                });
            });
            return;
        }

        if (muted) {
            newTab->mute([newTab, completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&&) mutable {
                completionHandler({ newTab->parameters() });
            });
            return;
        }

        completionHandler({ newTab->parameters() });
    });
}

void WebExtensionContext::tabsUpdate(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&&)>&& completionHandler)
{
    ASSERT(!parameters.audible);
    ASSERT(!parameters.index);
    ASSERT(!parameters.loading);
    ASSERT(!parameters.privateBrowsing);
    ASSERT(!parameters.readerModeAvailable);
    ASSERT(!parameters.showingReaderMode);
    ASSERT(!parameters.title);
    ASSERT(!parameters.windowIdentifier);

    static constexpr auto apiName = "tabs.update()"_s;

    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    if (!tab) {
        completionHandler(toWebExtensionError(apiName, nullString(), "tab not found"_s));
        return;
    }

    if (parameters.url && !canOpenURLInNativeBrowser(*this, *parameters.url)) {
        completionHandler(toWebExtensionError(apiName, "url"_s, "it is not a URL this extension can open"_s));
        return;
    }

    auto updateActiveAndSelected = [](WebExtensionTab& tab, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        if (parameters.active.value_or(false) && !tab.isActive()) {
            tab.activate(WTF::move(stepCompletionHandler));
            return;
        }

        if (!parameters.selected) {
            stepCompletionHandler({ });
            return;
        }

        bool shouldSelect = parameters.selected.value();
        if (shouldSelect && !tab.isSelected()) {
            // If active is not explicitly set to false, activate the tab. This matches Firefox.
            if (parameters.active.value_or(true))
                tab.activate(WTF::move(stepCompletionHandler));
            else
                tab.select(WTF::move(stepCompletionHandler));
            return;
        }

        if (!shouldSelect && tab.isSelected()) {
            tab.deselect(WTF::move(stepCompletionHandler));
            return;
        }

        stepCompletionHandler({ });
    };

    auto updateURL = [](WebExtensionTab& tab, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        if (!parameters.url) {
            stepCompletionHandler({ });
            return;
        }

        // Firefox's loadReplace: the new page takes the place of the current
        // one in the tab's history, as location.replace() does. A page that
        // runs no script (unloaded, or the browser's own) loads normally.
        RefPtr page = tab.nativePage();
        if (parameters.loadReplace.value_or(false) && page && !tab.isDiscarded() && page->pageLoadState().activeURL().protocolIsInHTTPFamily()) {
            auto script = makeString("location.replace("_s, JSON::Value::create(parameters.url->string())->toJSONString(), "); true"_s);
            if (auto source = IPC::TransferString::create(WTF::move(script))) {
                RunJavaScriptParameters runParameters { WTF::move(*source), JSC::SourceTaintedOrigin::Untainted, URL { },
                    WebCore::RunAsAsyncFunction::No, std::nullopt, WebCore::ForceUserGesture::No, WebCore::RemoveTransientActivation::No };
                Ref world = API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
                page->runJavaScriptInFrameInScriptWorld(WTF::move(runParameters), std::nullopt, world, true,
                    [tab = Ref { tab }, url = *parameters.url, stepCompletionHandler = WTF::move(stepCompletionHandler)](auto&& result) mutable {
                        if (result) {
                            stepCompletionHandler({ });
                            return;
                        }
                        tab->loadURL(url, WTF::move(stepCompletionHandler));
                    });
                return;
            }
        }
        tab.loadURL(parameters.url.value(), WTF::move(stepCompletionHandler));
    };

    auto updatePinned = [](WebExtensionTab& tab, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        if (!parameters.pinned || parameters.pinned.value() == tab.isPinned()) {
            stepCompletionHandler({ });
            return;
        }

        if (parameters.pinned.value())
            tab.pin(WTF::move(stepCompletionHandler));
        else
            tab.unpin(WTF::move(stepCompletionHandler));
    };

    auto updateMuted = [](WebExtensionTab& tab, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        if (!parameters.muted || parameters.muted.value() == tab.isMuted()) {
            stepCompletionHandler({ });
            return;
        }

        if (parameters.muted.value())
            tab.mute(WTF::move(stepCompletionHandler));
        else
            tab.unmute(WTF::move(stepCompletionHandler));
    };

    auto updateParentTab = [this, protectedThis = Ref { *this }](WebExtensionTab& tab, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        // No openerTabId: the opener stays (tabs opened by others have one).
        if (!parameters.parentTabIdentifier) {
            stepCompletionHandler({ });
            return;
        }
        auto currentParentTab = tab.parentTab();
        auto newParentTab = getTab(parameters.parentTabIdentifier.value());

        if (currentParentTab == newParentTab) {
            stepCompletionHandler({ });
            return;
        }

        tab.setParentTab(newParentTab, WTF::move(stepCompletionHandler));
    };

    updateActiveAndSelected(*tab, parameters, [tab = Ref { *tab }, parameters, updateURL = WTF::move(updateURL), updatePinned = WTF::move(updatePinned), updateMuted = WTF::move(updateMuted), updateParentTab = WTF::move(updateParentTab), completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& activeOrSelectedResult) mutable {
        if (!activeOrSelectedResult) {
            completionHandler(makeUnexpected(activeOrSelectedResult.error()));
            return;
        }

        updateURL(tab, parameters, [tab, parameters, updatePinned = WTF::move(updatePinned), updateMuted = WTF::move(updateMuted), updateParentTab = WTF::move(updateParentTab), completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& urlResult) mutable {
            if (!urlResult) {
                completionHandler(makeUnexpected(urlResult.error()));
                return;
            }

            updatePinned(tab, parameters, [tab, parameters, updateMuted = WTF::move(updateMuted), updateParentTab = WTF::move(updateParentTab), completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& pinnedResult) mutable {
                if (!pinnedResult) {
                    completionHandler(makeUnexpected(pinnedResult.error()));
                    return;
                }

                updateMuted(tab, parameters, [tab, parameters, updateParentTab = WTF::move(updateParentTab), completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& mutedResult) mutable {
                    if (!mutedResult) {
                        completionHandler(makeUnexpected(mutedResult.error()));
                        return;
                    }

                    updateParentTab(tab, parameters, [tab, parameters, completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& parentResult) mutable {
                        if (!parentResult) {
                            completionHandler(makeUnexpected(parentResult.error()));
                            return;
                        }

                        auto finish = [tab, completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& result) mutable {
                            if (!result) {
                                completionHandler(makeUnexpected(result.error()));
                                return;
                            }
                            // The host may have closed the tab while it worked.
                            if (!tab->isOpen() || !tab->extensionHasAccess()) {
                                completionHandler({ });
                                return;
                            }
                            completionHandler({ tab->parameters() });
                        };
                        RefPtr context = tab->extensionContext();
                        if (!context) {
                            finish({ });
                            return;
                        }
                        // Firefox's successorTabId (-1: none), then Chrome's autoDiscardable.
                        auto autoDiscardable = [context, tab, parameters, finish = WTF::move(finish)](std::expected<void, WebExtensionError>&& result) mutable {
                            if (!result || !parameters.autoDiscardable) {
                                finish(WTF::move(result));
                                return;
                            }
                            setTabAutoDiscardableHaiku(*context, tab, *parameters.autoDiscardable, WTF::move(finish));
                        };
                        if (!parameters.successorTabIdentifier) {
                            autoDiscardable({ });
                            return;
                        }
                        std::optional<WebPageProxyIdentifier> successorPage;
                        if (*parameters.successorTabIdentifier != -1) {
                            auto identifier = toWebExtensionTabIdentifier(*parameters.successorTabIdentifier);
                            RefPtr successor = identifier ? context->getTab(*identifier) : nullptr;
                            RefPtr page = successor ? successor->nativePage() : nullptr;
                            if (!page || successor.get() == tab.ptr()) {
                                autoDiscardable(toWebExtensionError(apiName, "successorTabId"_s, "it is not a tab"_s));
                                return;
                            }
                            // Firefox ignores a successor in another window.
                            if (successor->window() == tab->window())
                                successorPage = page->identifier();
                        }
                        setTabSuccessorHaiku(*context, tab, successorPage, WTF::move(autoDiscardable));
                    });
                });
            });
        });
    });
}

void WebExtensionContext::tabsReload(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, ReloadFromOrigin reloadFromOrigin, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    if (!tab) {
        completionHandler(toWebExtensionError("tabs.reload()"_s, nullString(), "tab not found"_s));
        return;
    }

    tab->reload(reloadFromOrigin, WTF::move(completionHandler));
}

void WebExtensionContext::tabsDuplicate(WebExtensionTabIdentifier tabIdentifier, const WebExtensionTabParameters& parameters, CompletionHandler<void(std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&&)>&& completionHandler)
{
    // A new tab after the original and opened by it, with a copy of its
    // back/forward list (as in Chrome and Firefox): it opens blank and then
    // goes to the original's current entry.
    RefPtr tab = getTab(tabIdentifier);
    if (!tab) {
        completionHandler(toWebExtensionError("tabs.duplicate()"_s, nullString(), "tab not found"_s));
        return;
    }
    RefPtr window = tab->window();
    WebExtensionTabParameters creation;
    creation.url = tab->url();
    if (window)
        creation.windowIdentifier = window->identifier();
    creation.index = parameters.index.value_or(tab->index() + 1);
    creation.active = parameters.active.value_or(true);
    creation.parentTabIdentifier = tab->identifier();
    std::optional<SessionState> history;
    if (RefPtr page = tab->nativePage(); page && !tab->isDiscarded()) {
        auto state = page->sessionState();
        if (state.backForwardListState.items.size() > 1 && state.backForwardListState.currentIndex)
            history = WTF::move(state);
    }
    if (!history) {
        tabsCreate(std::nullopt, creation, WTF::move(completionHandler));
        return;
    }
    creation.url = aboutBlankURL();
    tabsCreate(std::nullopt, creation, [this, protectedThis = Ref { *this }, history = WTF::move(*history), completionHandler = WTF::move(completionHandler)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) mutable {
        RefPtr tab = result && *result && (*result)->identifier ? getTab(*(*result)->identifier) : nullptr;
        RefPtr page = tab ? tab->nativePage() : nullptr;
        if (!page) {
            completionHandler(WTF::move(result));
            return;
        }
        // After the blank page has loaded: its entry would otherwise
        // follow the restored list.
        restoreSessionWhenLoadedHaiku(page.releaseNonNull(), WTF::move(history), [tab, completionHandler = WTF::move(completionHandler)]() mutable {
            completionHandler({ tab->parameters() });
        }, 0);
    });
}

void WebExtensionContext::tabsDiscardHaiku(std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&&)>&& completionHandler)
{
    // The browser unloads the page into a new, unloaded view, so the tab's
    // identifier changes, as in Chrome.
    static constexpr auto apiName = "tabs.discard()"_s;
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    bool complete = message.AddUInt32("command", B_WEBKIT_BROWSER_DISCARD_TAB) == B_OK;
    if (tabIdentifier) {
        RefPtr tab = getTab(*tabIdentifier);
        if (!tab || !tab->extensionHasAccess()) {
            completionHandler(toWebExtensionError(apiName, nullString(), "tab not found"_s));
            return;
        }
        complete = complete && addNativeBrowserCommandTab(message, *tab);
        if (RefPtr window = complete ? tab->window() : nullptr)
            complete = addNativeBrowserCommandWindow(message, *window);
    }
    if (!complete) {
        completionHandler(toWebExtensionError(apiName, nullString(), "the tab is not available in the browser"_s));
        return;
    }
    sendNativeBrowserCommand(WTF::move(message), apiName, [this, protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler)](NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completionHandler(makeUnexpected(result.error()));
            return;
        }
        RefPtr tab = result->isEmpty() ? nullptr : getOrCreateNativeTab(result->first());
        if (!tab) {
            completionHandler(toWebExtensionError(apiName, nullString(), "the browser did not report the unloaded tab"_s));
            return;
        }
        completionHandler(tab->extensionHasAccess() ? std::optional(tab->parameters()) : std::nullopt);
    });
}

void WebExtensionContext::tabsToggleReaderMode(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier);
    if (!tab || !tab->extensionHasAccess()) {
        completionHandler(toWebExtensionError("tabs.toggleReaderMode()"_s, nullString(), "tab not found"_s));
        return;
    }
    tab->toggleReaderMode(WTF::move(completionHandler));
}

void WebExtensionContext::tabsDetectLanguage(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    // The language the page declares: <html lang>, else a Content-Language
    // <meta>; without either, the one the browser's detector finds reliably
    // in the page's text, as Chrome does ("und" when it finds none).
    static constexpr auto apiName = "tabs.detectLanguage()"_s;
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    RefPtr page = tab ? tab->nativePage() : nullptr;
    if (!tab || !page) {
        completionHandler(toWebExtensionError(apiName, nullString(), "tab not found"_s));
        return;
    }
    if (!tab->extensionHasPermission() && !hasPermission(tab->url(), tab.get())) {
        completionHandler(toWebExtensionError(apiName, nullString(), "this extension does not have access to this tab"_s));
        return;
    }
    // "L" and the declared language, or "T" and the start of the text.
    auto source = IPC::TransferString::create(String { "(() => { const lang = document.documentElement && document.documentElement.lang; if (lang) return 'L' + lang; const meta = document.querySelector('meta[http-equiv=\"content-language\" i]'); if (meta && meta.content) return 'L' + meta.content; return 'T' + (document.body ? document.body.innerText : '').slice(0, 20000); })()"_s });
    if (!source) {
        completionHandler(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    RunJavaScriptParameters parameters { WTF::move(*source), JSC::SourceTaintedOrigin::Untainted, URL { },
        WebCore::RunAsAsyncFunction::No, std::nullopt, WebCore::ForceUserGesture::No, WebCore::RemoveTransientActivation::No };
    Ref world = API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
    page->runJavaScriptInFrameInScriptWorld(WTF::move(parameters), std::nullopt, world, true, [this, protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler)](auto&& result) mutable {
        String language;
        if (result) {
            auto root = result->map().find(result->root());
            if (root != result->map().end()) {
                if (auto* string = std::get_if<String>(&root->value))
                    language = *string;
            }
        }
        if (language.startsWith('T')) {
            auto text = language.substring(1);
            if (text.trim(isASCIIWhitespace<char16_t>).isEmpty()) {
                completionHandler("und"_s);
                return;
            }
            i18nDetectLanguageHaiku(text, [completionHandler = WTF::move(completionHandler)](std::expected<String, WebExtensionError>&& detected) mutable {
                String language = "und"_s;
                RefPtr object = detected ? JSON::Value::parseJSON(*detected) : nullptr;
                RefPtr answer = object ? object->asObject() : nullptr;
                RefPtr languages = answer && answer->getBoolean("isReliable"_s).value_or(false) ? answer->getArray("languages"_s) : nullptr;
                RefPtr first = languages && languages->length() ? languages->get(0)->asObject() : nullptr;
                if (first && !first->getString("language"_s).isEmpty())
                    language = first->getString("language"_s);
                completionHandler(WTF::move(language));
            });
            return;
        }
        language = language.substring(1);
        // "en-AU, en" lists more than one: the first is the main language.
        language = language.left(language.find(',')).trim(isASCIIWhitespace<char16_t>);
        bool isTag = !language.isEmpty() && language.length() <= 35;
        for (unsigned i = 0; isTag && i < language.length(); ++i)
            isTag = isASCIIAlphanumeric(language[i]) || language[i] == '-';
        if (!isTag)
            language = "und"_s;
        completionHandler(WTF::move(language));
    });
}

void WebExtensionContext::tabsGetZoom(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<double, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    if (!tab) {
        completionHandler(toWebExtensionError("tabs.getZoom()"_s, nullString(), "tab not found"_s));
        return;
    }
    completionHandler(tab->zoomFactor());
}

void WebExtensionContext::tabsSetZoom(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, double zoomFactor, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    if (!tab) {
        completionHandler(toWebExtensionError("tabs.setZoom()"_s, nullString(), "tab not found"_s));
        return;
    }
    tab->setZoomFactor(zoomFactor, WTF::move(completionHandler));
}

void WebExtensionContext::tabsGoBack(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    if (!tab) {
        completionHandler(toWebExtensionError("tabs.goBack()"_s, nullString(), "tab not found"_s));
        return;
    }

    tab->goBack(WTF::move(completionHandler));
}

void WebExtensionContext::tabsGoForward(WebPageProxyIdentifier webPageProxyIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr tab = getTab(webPageProxyIdentifier, tabIdentifier, IncludeExtensionViews::Yes);
    if (!tab) {
        completionHandler(toWebExtensionError("tabs.goForward()"_s, nullString(), "tab not found"_s));
        return;
    }

    tab->goForward(WTF::move(completionHandler));
}

void WebExtensionContext::tabsRemove(Vector<WebExtensionTabIdentifier> tabIdentifiers, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "tabs.remove()"_s;

    Vector<Ref<WebExtensionTab>> tabs;
    tabs.reserveInitialCapacity(tabIdentifiers.size());
    HashSet<WebExtensionTabIdentifier> seenIdentifiers;

    for (auto& tabIdentifier : tabIdentifiers) {
        RefPtr tab = getTab(tabIdentifier);
        if (!tab || !tab->isOpen()) {
            completionHandler(toWebExtensionError(apiName, nullString(), makeString("tab '"_s, tabIdentifier.toUInt64(), "' was not found"_s)));
            return;
        }
        if (seenIdentifiers.add(tabIdentifier).isNewEntry)
            tabs.append(tab.releaseNonNull());
    }

    if (tabs.isEmpty()) {
        completionHandler({ });
        return;
    }

    // A command goes to one window, which closes only its own tabs: one
    // command per window, each naming all of its tabs so the window closes
    // them together and answers once.
    Vector<std::pair<Ref<WebExtensionWindow>, Vector<Ref<WebExtensionTab>>>> windows;
    for (auto& tab : tabs) {
        RefPtr window = tab->window();
        if (!window) {
            completionHandler(toWebExtensionError(apiName, nullString(), "a tab is not available in the browser"_s));
            return;
        }
        auto index = windows.findIf([&](auto& candidate) { return candidate.first.ptr() == window.get(); });
        if (index == notFound)
            windows.append({ window.releaseNonNull(), { tab } });
        else
            windows[index].second.append(tab);
    }
    // BMessage has its own operator new, so Vector cannot hold it directly.
    Vector<std::unique_ptr<BMessage>> messages;
    for (auto& [window, windowTabs] : windows) {
        auto message = std::make_unique<BMessage>(B_WEBKIT_BROWSER_COMMAND);
        bool complete = message->AddUInt32("command", B_WEBKIT_BROWSER_CLOSE_TABS) == B_OK && addNativeBrowserCommandWindow(*message, window);
        for (auto& tab : windowTabs)
            complete = complete && addNativeBrowserCommandTab(*message, tab);
        if (!complete) {
            completionHandler(toWebExtensionError(apiName, nullString(), "a tab is not available in the browser"_s));
            return;
        }
        messages.append(WTF::move(message));
    }

    // Answered once every window has; the first failure is reported.
    struct Pending : RefCounted<Pending> {
        CompletionHandler<void(std::expected<void, WebExtensionError>&&)> completion;
        std::optional<WebExtensionError> error;
        ~Pending()
        {
            if (error)
                completion(makeUnexpected(WTF::move(*error)));
            else
                completion({ });
        }
    };
    Ref pending = adoptRef(*new Pending);
    pending->completion = WTF::move(completionHandler);
    for (auto& message : messages) {
        sendNativeBrowserCommand(WTF::move(*message), apiName, [pending](NativeBrowserCommandResult&& result) {
            if (!result && !pending->error)
                pending->error = result.error();
        });
    }
}

void WebExtensionContext::windowsCreate(const WebExtensionWindowParameters& creationParameters, CompletionHandler<void(std::expected<std::optional<WebExtensionWindowParameters>, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "windows.create()"_s;

    RefPtr extensionController = this->extensionController();
    if (!extensionController) {
        completionHandler(toWebExtensionError(apiName, nullString(), "the extension is not loaded"_s));
        return;
    }

    if (!hasNativeBrowserCommandListener(*extensionController)) {
        completionHandler(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
        return;
    }

    // A private profile has only private windows. A normal one opens private
    // windows too (WebViewContextHaiku::createPrivate), for an extension
    // allowed in them.
    bool profileIsPrivate = !extensionController->configuration().defaultWebsiteDataStore().isPersistent();
    bool privateWindow = creationParameters.privateBrowsing.value_or(profileIsPrivate);
    if (profileIsPrivate && !privateWindow) {
        completionHandler(toWebExtensionError(apiName, "incognito"_s, "only private windows can be opened from a private profile"_s));
        return;
    }
    if (privateWindow && !hasAccessToPrivateData()) {
        completionHandler(toWebExtensionError(apiName, nullString(), "this extension does not have access to private windows"_s));
        return;
    }
    // Firefox's cookieStoreId: the window's tabs open in that container.
    uint32_t container = 0;
    if (creationParameters.cookieStoreIdentifier) {
        auto result = nativeContainerForCookieStoreHaiku(*this, *extensionController, *creationParameters.cookieStoreIdentifier, privateWindow);
        if (!result) {
            completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
            return;
        }
        container = *result;
    }

    auto stateName = [](WebExtensionWindow::State state) {
        switch (state) {
        case WebExtensionWindow::State::Normal:
            return "normal";
        case WebExtensionWindow::State::Minimized:
            return "minimized";
        case WebExtensionWindow::State::Maximized:
            return "maximized";
        case WebExtensionWindow::State::Fullscreen:
            return "fullscreen";
        }
        return "normal";
    };

    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    bool popup = creationParameters.type.value_or(WebExtensionWindow::Type::Normal) == WebExtensionWindow::Type::Popup;
    bool complete = message.AddUInt32("command", B_WEBKIT_BROWSER_OPEN_WINDOW) == B_OK
        && message.AddBool("focused", creationParameters.focused.value_or(true)) == B_OK
        && message.AddBool("private", privateWindow) == B_OK
        && message.AddString("type", popup ? "popup" : "normal") == B_OK
        && message.AddString("state", stateName(creationParameters.state.value_or(WebExtensionWindow::State::Normal))) == B_OK;
    if (complete && container)
        complete = message.AddUInt32("container", container) == B_OK;
    if (complete && creationParameters.titlePreface && !creationParameters.titlePreface->isEmpty())
        complete = message.AddString("title_preface", makeUTF8CString(*creationParameters.titlePreface).legacyCStringPointer()) == B_OK;
    // left, top, width, height (NaN: the host's choice).
    if (complete && creationParameters.frame) {
        auto& frame = *creationParameters.frame;
        complete = message.AddDouble("left", frame.location().x()) == B_OK && message.AddDouble("top", frame.location().y()) == B_OK
            && message.AddDouble("width", frame.size().width()) == B_OK && message.AddDouble("height", frame.size().height()) == B_OK;
    }

    if (creationParameters.tabs) {
        for (auto& tabParameters : creationParameters.tabs.value()) {
            if (tabParameters.identifier) {
                RefPtr tab = getTab(tabParameters.identifier.value());
                if (!tab) {
                    completionHandler(toWebExtensionError(apiName, nullString(), makeString("tab '"_s, tabParameters.identifier.value().toUInt64(), "' was not found"_s)));
                    return;
                }

                complete = complete && addNativeBrowserCommandTab(message, *tab);
            } else if (tabParameters.url) {
                if (!canOpenURLInNativeBrowser(*this, *tabParameters.url)) {
                    completionHandler(toWebExtensionError(apiName, "url"_s, "it is not a URL this extension can open"_s));
                    return;
                }

                complete = complete && message.AddString("url", makeUTF8CString(tabParameters.url->string()).legacyCStringPointer()) == B_OK;
            }
        }
    }

    if (!complete) {
        completionHandler(toWebExtensionError(apiName, nullString(), "a tab is not available in the browser"_s));
        return;
    }

    sendNativeBrowserCommand(WTF::move(message), apiName, [this, protectedThis = Ref { *this }, titlePreface = creationParameters.titlePreface, completionHandler = WTF::move(completionHandler)](NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completionHandler(makeUnexpected(result.error()));
            return;
        }
        // The window's title preface, for Window.title.
        if (RefPtr controller = protectedThis->extensionController(); controller && titlePreface && !result->isEmpty()) {
            auto registry = controller->nativeBrowserTabs();
            if (auto tab = registry->tab(result->first())) {
                if (auto native = registry->window(tab->windowIdentifier))
                    registry->windowExtras(native->messenger).titlePreface = *titlePreface;
            }
        }

        // The window is whichever registered window now owns the tabs the
        // host created; a single-window host reports its existing window.
        RefPtr firstTab = result->isEmpty() ? nullptr : getOrCreateNativeTab(result->first());
        RefPtr window = firstTab ? firstTab->window() : nullptr;
        if (!window) {
            completionHandler(toWebExtensionError(apiName, nullString(), "the browser did not report the new window"_s));
            return;
        }

        completionHandler(window->extensionHasAccess() ? std::optional(window->parameters(WebExtensionWindow::PopulateTabs::Yes)) : std::nullopt);
    });
}

void WebExtensionContext::windowsUpdate(WebExtensionWindowIdentifier windowIdentifier, WebExtensionWindowParameters updateParameters, CompletionHandler<void(std::expected<WebExtensionWindowParameters, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "windows.update()"_s;

    RefPtr window = getWindow(windowIdentifier);
    if (!window) {
        completionHandler(toWebExtensionError(apiName, nullString(), "window not found"_s));
        return;
    }

    auto updateState = [](WebExtensionWindow& window, const WebExtensionWindowParameters& updateParameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        // The registry cannot observe the native state, so every explicit
        // request is forwarded instead of being compared with a cached one.
        if (!updateParameters.state) {
            stepCompletionHandler({ });
            return;
        }

        window.setState(updateParameters.state.value(), WTF::move(stepCompletionHandler));
    };

    auto updateFocus = [this, protectedThis = Ref { *this }](WebExtensionWindow& window, const WebExtensionWindowParameters& updateParameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& stepCompletionHandler) {
        // Firefox's titlePreface, then the focus. focused: false gives the
        // focus to another window, as in Chrome. drawAttention has nothing
        // to ask of Haiku's windows; it is accepted.
        auto focus = [this, protectedThis, window = Ref { window }, focused = updateParameters.focused, stepCompletionHandler = WTF::move(stepCompletionHandler)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                stepCompletionHandler(makeUnexpected(result.error()));
                return;
            }
            if (!focused) {
                stepCompletionHandler({ });
                return;
            }
            if (*focused) {
                window->focus(WTF::move(stepCompletionHandler));
                return;
            }
            if (!window->isFocused()) {
                stepCompletionHandler({ });
                return;
            }
            sendTabsBrowserCommandHaiku(*this, "unfocus"_s, JSON::Object::create(), { }, window.ptr(), apiName, [stepCompletionHandler = WTF::move(stepCompletionHandler)](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result) {
                    stepCompletionHandler(makeUnexpected(result.error()));
                    return;
                }
                stepCompletionHandler({ });
            });
        };
        if (!updateParameters.titlePreface) {
            focus(String { });
            return;
        }
        Ref arguments = JSON::Object::create();
        arguments->setString("value"_s, *updateParameters.titlePreface);
        RefPtr controller = this->extensionController();
        auto registry = controller ? controller->nativeBrowserTabs() : nullptr;
        if (auto native = registry ? registry->window(window.nativeWindowIdentifier()) : std::nullopt)
            registry->windowExtras(native->messenger).titlePreface = *updateParameters.titlePreface;
        sendTabsBrowserCommandHaiku(*this, "titlePreface"_s, WTF::move(arguments), { }, &window, apiName, WTF::move(focus));
    };

    updateState(*window, updateParameters, [window = Ref { *window }, updateParameters, updateFocus = WTF::move(updateFocus), completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& stateResult) mutable {
        if (!stateResult) {
            completionHandler(makeUnexpected(stateResult.error()));
            return;
        }

        auto continueWithFocus = [window, updateParameters, updateFocus = WTF::move(updateFocus), completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& frameResult) mutable {
            if (!frameResult) {
                completionHandler(makeUnexpected(frameResult.error()));
                return;
            }
            updateFocus(window, updateParameters, [window, completionHandler = WTF::move(completionHandler)](std::expected<void, WebExtensionError>&& focusResult) mutable {
                if (!focusResult) {
                    completionHandler(makeUnexpected(focusResult.error()));
                    return;
                }

                if (!window->isOpen() || !window->extensionHasAccess()) {
                    completionHandler(toWebExtensionError(apiName, nullString(), "window not found"_s));
                    return;
                }

                completionHandler(window->parameters());
            });
        };
        // Geometry after the state ('normal' is required with it), before focus.
        if (updateParameters.frame)
            window->setFrameHaiku(*updateParameters.frame, WTF::move(continueWithFocus));
        else
            continueWithFocus({ });
    });
}

void WebExtensionContext::windowsRemove(WebExtensionWindowIdentifier windowIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr window = getWindow(windowIdentifier);
    if (!window) {
        completionHandler(toWebExtensionError("windows.remove()"_s, nullString(), "window not found"_s));
        return;
    }

    window->close(WTF::move(completionHandler));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
