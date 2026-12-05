/*
 * Copyright (C) 2022-2024 Apple Inc. All rights reserved.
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

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "WebExtensionAction.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionController.h"
#include "WebExtensionFrameParameters.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTab.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"
#include "WebUserContentControllerProxy.h"
#include <wtf/EnumTraits.h>

namespace WebKit {

NODELETE static inline bool isTestEventListener(WebExtensionEventListenerType type)
{
    return type == WebExtensionEventListenerType::TestOnMessage
        || type == WebExtensionEventListenerType::TestOnTestStarted
        || type == WebExtensionEventListenerType::TestOnTestFinished;
}

void WebExtensionContext::addListener(WebCore::FrameIdentifier frameIdentifier, WebExtensionEventListenerType listenerType, WebExtensionContentWorldType contentWorldType)
{
    RefPtr frame = WebFrameProxy::webFrame(frameIdentifier);
    if (!frame)
        return;

    RELEASE_LOG_DEBUG(Extensions, "Registered event listener for type %" PUBLIC_LOG "hhu in %" PUBLIC_LOG_STRING " world", std::to_underlying(listenerType), makeUTF8CString(toDebugString(contentWorldType)));

    if (!protect(extension())->backgroundContentIsPersistent() && isBackgroundPage(frameIdentifier))
        m_backgroundContentEventListeners.add(listenerType);

    auto result = m_eventListenerFrames.add({ listenerType, contentWorldType }, WeakFrameCountedSet { });
    result.iterator->value.add(*frame);

#if USE(SUMMIT_EXTENSIONS)
    // onRuleMatchedDebug needs the rules compiled again to report their
    // matches (WebExtensionContextDeclarativeNetRequestHaiku.cpp).
    if (listenerType == WebExtensionEventListenerType::DeclarativeNetRequestOnRuleMatchedDebugHaiku && !m_declarativeNetRequestReportsMatchesHaiku
        && hasPermission(WebExtensionPermission::declarativeNetRequestFeedback())) {
        m_declarativeNetRequestReportsMatchesHaiku = true;
        loadDeclarativeNetRequestRules([](bool) { });
    }
#endif

    if (!isTestEventListener(listenerType))
        return;

#if !USE(SUMMIT_EXTENSIONS)
    switch (listenerType) {
    case WebExtensionEventListenerType::TestOnMessage:
        m_testMessageListenersCount++;
        break;

    case WebExtensionEventListenerType::TestOnTestStarted:
        m_testStartedListenersCount++;
        break;

    case WebExtensionEventListenerType::TestOnTestFinished:
        m_testFinishedListenersCount++;
        break;

    default:
        ASSERT_NOT_REACHED();
        break;
    }
#endif

    sendQueuedTestMessagesIfNeeded(listenerType);
}

void WebExtensionContext::removeListener(WebCore::FrameIdentifier frameIdentifier, WebExtensionEventListenerType listenerType, WebExtensionContentWorldType contentWorldType, uint64_t removedCount)
{
    ASSERT(removedCount);

    RefPtr frame = WebFrameProxy::webFrame(frameIdentifier);
    if (!frame)
        return;

    RELEASE_LOG_DEBUG(Extensions, "Unregistered %" PUBLIC_LOG PRIu64 " event listener(s) for type %" PUBLIC_LOG "hhu in %" PUBLIC_LOG_STRING " world", removedCount, std::to_underlying(listenerType), makeUTF8CString(toDebugString(contentWorldType)));

    if (!protect(extension())->backgroundContentIsPersistent() && isBackgroundPage(frameIdentifier)) {
        for (size_t i = 0; i < removedCount; ++i)
            m_backgroundContentEventListeners.remove(listenerType);
    }

    auto iterator = m_eventListenerFrames.find({ listenerType, contentWorldType });
    if (iterator == m_eventListenerFrames.end())
        return;

    for (size_t i = 0; i < removedCount; ++i)
        iterator->value.remove(*frame);

    if (!iterator->value.computeIsEmpty())
        return;

    m_eventListenerFrames.remove(iterator);

#if !USE(SUMMIT_EXTENSIONS)
    if (!isTestEventListener(listenerType) || !hasTestEventListeners(listenerType))
        return;

    switch (listenerType) {
    case WebExtensionEventListenerType::TestOnMessage:
        m_testMessageListenersCount--;
        break;

    case WebExtensionEventListenerType::TestOnTestStarted:
        m_testStartedListenersCount--;
        break;

    case WebExtensionEventListenerType::TestOnTestFinished:
        m_testFinishedListenersCount--;
        break;

    default:
        ASSERT_NOT_REACHED();
        break;
    }
#endif
}

// webNavigation events need only the webNavigation permission, as in Chrome
// and Firefox (#375): not host permission for the frame's URL. The tab must
// still be one the extension may see (private windows).
static bool hasPermissionToSendWebNavigationEventHaiku(WebExtensionContext& context, WebExtensionTab& tab)
{
    return tab.extensionHasAccess() && context.hasPermission(WebExtensionPermission::webNavigation(), &tab);
}

void WebExtensionContext::didStartProvisionalLoadForFrame(WebPageProxyIdentifier pageID, const WebExtensionFrameParameters& frameParameters, WallTime timestamp)
{
    ASSERT(frameParameters.url);

    RefPtr tab = getTab(pageID);
#if USE(SUMMIT_EXTENSIONS)
    if (tab && frameParameters.frameIdentifier && isMainFrame(*frameParameters.frameIdentifier)) {
        closeNativeActionPopupForTab(*tab);
        // tabs.onUpdated: Summit reports tab changes from the engine.
        didChangeTabProperties(*tab, { WebExtensionTab::ChangedProperties::Loading, WebExtensionTab::ChangedProperties::URL });
    }
#endif

    // Dispatch webNavigation events.
    if (tab && hasPermissionToSendWebNavigationEventHaiku(*this, *tab)) {
        constexpr auto eventType = WebExtensionEventListenerType::WebNavigationOnBeforeNavigate;
        wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }] {
            sendToProcessesForEvent(eventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(eventType, tab->identifier(), frameParameters, timestamp));
        });
    }
}

void WebExtensionContext::didCommitLoadForFrame(WebPageProxyIdentifier pageID, const WebExtensionFrameParameters& frameParameters, WallTime timestamp)
{
    ASSERT(frameParameters.url);
    ASSERT(frameParameters.frameIdentifier);

    RefPtr page = WebProcessProxy::webPage(pageID);
    if (!page)
        return;

#if !USE(SUMMIT_EXTENSIONS)
    auto& frameURL = *frameParameters.url;
#endif
    auto& frameID = *frameParameters.frameIdentifier;

    RefPtr tab = getTab(pageID);

    if (tab && isMainFrame(frameID)) {
        // Clear tab action customizations.
        if (RefPtr tabAction = m_actionTabMap.get(*tab))
            tabAction->clearCustomizations();

#if USE(APPLE_INTERNAL_SDK) && __has_include(<WebKitAdditions/WebExtensionContextAdditions.h>)
        additionsDidCommitLoad(*tab);
#endif

#if USE(SUMMIT_EXTENSIONS)
        // As Firefox: a page action shown for the page is hidden again.
        if (RefPtr pageAction = m_pageActionTabMap.get(*tab))
            pageAction->clearCustomizations();
        // show_matches decide again for the new page.
        if (hasPageActionHaiku())
            getOrCreatePageAction(tab.get())->propertiesDidChange();
        closeNativeActionPopupForTab(*tab);
        // Same-origin navigations retain the tab grant. A new origin (including
        // a changed port or an opaque document) revokes it before event delivery.
        tab->nativeDidCommitNavigation();
        didChangeTabProperties(*tab, { WebExtensionTab::ChangedProperties::Loading, WebExtensionTab::ChangedProperties::URL });
#else
        // Clear activeTab permissions and user gesture if the site changed.
        auto temporaryPattern = tab->temporaryPermissionMatchPattern();
        if (temporaryPattern && !temporaryPattern->matchesURL(frameURL))
            clearUserGesture(*tab);
#endif

        // Clear injected styles tied to this specific page.
        // FIXME: <https://webkit.org/b/262491> There is currently no way to inject CSS in specific frames based on ID's.
        Ref userContentController = page.get()->userContentController();
        m_dynamicallyInjectedUserStyleSheets.removeAllMatching([&](auto& styleSheet) {
            if (styleSheet->page() != page.get())
                return false;

            userContentController->removeUserStyleSheet(styleSheet);
            return true;
        });
    }

    // Dispatch webNavigation events.
    if (tab && hasPermissionToSendWebNavigationEventHaiku(*this, *tab)) {
        constexpr auto committedEventType = WebExtensionEventListenerType::WebNavigationOnCommitted;
#if USE(SUMMIT_EXTENSIONS)
        // onDOMContentLoaded follows at the document's DOMContentLoaded
        // (didFinishDocumentLoadForFrameHaiku, #375), not at commit.
        wakeUpBackgroundContentIfNecessaryToFireEvents({ committedEventType }, [=, this, protectedThis = Ref { *this }] {
            sendToProcessesForEvent(committedEventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(committedEventType, tab->identifier(), frameParameters, timestamp));
        });
#else
        constexpr auto contentEventType = WebExtensionEventListenerType::WebNavigationOnDOMContentLoaded;

        wakeUpBackgroundContentIfNecessaryToFireEvents({ committedEventType, contentEventType }, [=, this, protectedThis = Ref { *this }] {
            sendToProcessesForEvent(committedEventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(committedEventType, tab->identifier(), frameParameters, timestamp));
            sendToProcessesForEvent(contentEventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(contentEventType, tab->identifier(), frameParameters, timestamp));
        });
#endif
    }
}

void WebExtensionContext::didFinishLoadForFrame(WebPageProxyIdentifier pageID, const WebExtensionFrameParameters& frameParameters, WallTime timestamp)
{
    ASSERT(frameParameters.url);

    RefPtr tab = getTab(pageID);
#if USE(SUMMIT_EXTENSIONS)
    if (tab && frameParameters.frameIdentifier && isMainFrame(*frameParameters.frameIdentifier))
        didChangeTabProperties(*tab, { WebExtensionTab::ChangedProperties::Loading });
#endif

    // Dispatch webNavigation events.
    if (tab && hasPermissionToSendWebNavigationEventHaiku(*this, *tab)) {
        constexpr auto eventType = WebExtensionEventListenerType::WebNavigationOnCompleted;
        wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }] {
            sendToProcessesForEvent(eventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(eventType, tab->identifier(), frameParameters, timestamp));
        });
    }
}

void WebExtensionContext::didFailLoadForFrame(WebPageProxyIdentifier pageID, const WebExtensionFrameParameters& frameParameters, WallTime timestamp)
{
    ASSERT(frameParameters.url);

    RefPtr tab = getTab(pageID);
#if USE(SUMMIT_EXTENSIONS)
    if (tab && frameParameters.frameIdentifier && isMainFrame(*frameParameters.frameIdentifier))
        didChangeTabProperties(*tab, { WebExtensionTab::ChangedProperties::Loading, WebExtensionTab::ChangedProperties::URL });
#endif

    // Dispatch webNavigation events.
    if (tab && hasPermissionToSendWebNavigationEventHaiku(*this, *tab)) {
        constexpr auto eventType = WebExtensionEventListenerType::WebNavigationOnErrorOccurred;
        wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }] {
            sendToProcessesForEvent(eventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(eventType, tab->identifier(), frameParameters, timestamp));
        });
    }
}

#if USE(SUMMIT_EXTENSIONS)
void WebExtensionContext::didSameDocumentNavigationForFrameHaiku(WebPageProxyIdentifier pageID, const WebExtensionFrameParameters& frameParameters, WebExtensionEventListenerType eventType, WallTime timestamp)
{
    ASSERT(frameParameters.url);
    ASSERT(eventType == WebExtensionEventListenerType::WebNavigationOnHistoryStateUpdated || eventType == WebExtensionEventListenerType::WebNavigationOnReferenceFragmentUpdated);

    RefPtr tab = getTab(pageID);
    if (tab && frameParameters.frameIdentifier && isMainFrame(*frameParameters.frameIdentifier))
        didChangeTabProperties(*tab, { WebExtensionTab::ChangedProperties::URL });

    // Dispatch webNavigation events.
    if (tab && hasPermissionToSendWebNavigationEventHaiku(*this, *tab)) {
        wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }] {
            sendToProcessesForEvent(eventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(eventType, tab->identifier(), frameParameters, timestamp));
        });
    }
}

void WebExtensionContext::didFinishDocumentLoadForFrameHaiku(WebPageProxyIdentifier pageID, const WebExtensionFrameParameters& frameParameters, WallTime timestamp)
{
    ASSERT(frameParameters.url);

    // webNavigation.onDOMContentLoaded at the document's DOMContentLoaded (#375).
    RefPtr tab = getTab(pageID);
    if (!tab || !hasPermissionToSendWebNavigationEventHaiku(*this, *tab))
        return;
    constexpr auto eventType = WebExtensionEventListenerType::WebNavigationOnDOMContentLoaded;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }] {
        sendToProcessesForEvent(eventType, Messages::WebExtensionContextProxy::DispatchWebNavigationEvent(eventType, tab->identifier(), frameParameters, timestamp));
    });
}

void WebExtensionContext::fireCreatedNavigationTargetEventIfNeededHaiku(WebExtensionTab& tab)
{
    RefPtr controller = extensionController();
    RefPtr page = tab.nativePage();
    auto* source = controller && page ? controller->navigationTargetSourceHaiku(page->identifier()) : nullptr;
    if (!source)
        return;
    RefPtr sourceTab = source->sourcePage ? getTab(*source->sourcePage) : nullptr;
    if (!sourceTab || !sourceTab->extensionHasAccess())
        return;
    // Chrome reports the new tab whatever the source page; like the other
    // webNavigation events it needs only the webNavigation permission (#375).
    if (!hasPermissionToSendWebNavigationEventHaiku(*this, tab))
        return;
    constexpr auto eventType = WebExtensionEventListenerType::WebNavigationOnCreatedNavigationTarget;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }, sourceTabIdentifier = sourceTab->identifier(), tabIdentifier = tab.identifier(), source = *source] {
        sendToProcessesForEvent(eventType, Messages::WebExtensionContextProxy::DispatchWebNavigationCreatedNavigationTargetEventHaiku(sourceTabIdentifier, source.sourceFrame, tabIdentifier, source.url, source.timestamp));
    });
}
#endif

#if !USE(SUMMIT_EXTENSIONS)
void WebExtensionContext::cookiesDidChange(API::HTTPCookieStore&)
{
    // FIXME: <https://webkit.org/b/267514> Add support for changeInfo.

    fireCookiesChangedEventIfNeeded();
}

void WebExtensionContext::fireCookiesChangedEventIfNeeded()
{
    constexpr auto type = WebExtensionEventListenerType::CookiesOnChanged;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [=, this, protectedThis = Ref { *this }] {
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchCookiesChangedEvent());
    });
}

#endif // !USE(SUMMIT_EXTENSIONS)

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
