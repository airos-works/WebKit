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

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "Logging.h"
#include "MessageSenderInlines.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionDeferredReply.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionMessageReplyMarkers.h"
#endif
#include "WebExtensionMessageSenderParameters.h"
#include "WebExtensionMessageTargetParameters.h"
#include "WebExtensionTab.h"
#include "WebExtensionTabParameters.h"
#include "WebExtensionUtilities.h"
#include "WebProcessProxy.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionController.h"
#include "WebPageProxy.h"
#endif
#include <wtf/Box.h>
#include <wtf/CallbackAggregator.h>

namespace WebKit {

#if USE(SUMMIT_EXTENSIONS)
// The answers of the web processes a runtime message went to (#369): the first
// real answer, or a listener's rejected promise as an error; when none
// answers, undefined if a listener got the message, else Chrome's and
// Firefox's "Receiving end does not exist" (noReceiverIsError).
class RuntimeMessageRepliesHaiku : public RefCounted<RuntimeMessageRepliesHaiku> {
public:
    using Completion = CompletionHandler<void(std::expected<WebExtensionMessage, WebExtensionError>&&)>;
    static Ref<RuntimeMessageRepliesHaiku> create(size_t count, bool noReceiverIsError, Completion&& completion)
    {
        return adoptRef(*new RuntimeMessageRepliesHaiku(count, noReceiverIsError, WTF::move(completion)));
    }

    ~RuntimeMessageRepliesHaiku()
    {
        if (m_completion)
            m_completion(WebExtensionMessage { });
    }

    // Rejected promises and "a listener got it, none answered" arrive as
    // JSON-form markers, whatever format the sender chose.
    void receive(std::optional<WebExtensionMessage>&& reply)
    {
        if (!m_completion)
            return;
        auto json = reply ? reply->json() : std::nullopt;
        if (json && isWebExtensionReplyError(*json)) {
            m_completion(makeUnexpected(webExtensionReplyErrorMessage(*json)));
            return;
        }
        if (json && isWebExtensionListenedWithoutReply(*json))
            m_listened = true;
        else if (reply && (!json || !json->isNull())) {
            m_completion(WTF::move(*reply));
            return;
        }
        if (m_remaining && --m_remaining)
            return;
        if (!m_listened && m_noReceiverIsError)
            m_completion(makeUnexpected(String { webExtensionNoReceiverError }));
        else
            m_completion(WebExtensionMessage { });
    }

private:
    RuntimeMessageRepliesHaiku(size_t count, bool noReceiverIsError, Completion&& completion)
        : m_completion(WTF::move(completion))
        , m_remaining(count)
        , m_noReceiverIsError(noReceiverIsError)
    {
    }

    Completion m_completion;
    size_t m_remaining { 0 };
    bool m_listened { false };
    bool m_noReceiverIsError { true };
};
#endif

void WebExtensionContext::runtimeGetBackgroundPage(CompletionHandler<void(std::expected<std::optional<WebCore::PageIdentifier>, WebExtensionError>&&)>&& completionHandler)
{
    auto pendingReply = deferWebExtensionReply(WTF::move(completionHandler), toWebExtensionError("runtime.getBackgroundPage()"_s, nullString(), "background content is unavailable"_s));
    wakeUpBackgroundContentIfNecessary([this, protectedThis = Ref { *this }, pendingReply = WTF::move(pendingReply)]() mutable {
        auto completionHandler = resumeWebExtensionReply(WTF::move(pendingReply));
        completionHandler(backgroundPageIdentifierInOwnProcess());
    });
}

void WebExtensionContext::runtimeReload()
{
    std::ignore = reload();
}

void WebExtensionContext::runtimeSendMessage(const String& extensionID, const WebExtensionMessage& message, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(std::expected<WebExtensionMessage, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "runtime.sendMessage()"_s;

    if (!extensionID.isEmpty() && uniqueIdentifier() != extensionID) {
#if USE(SUMMIT_EXTENSIONS)
        // Another extension, if it is loaded and its externally_connectable
        // admits this one. Chrome reports both cases the same way.
        RefPtr controller = extensionController();
        RefPtr destination = controller ? controller->extensionContext(extensionID) : nullptr;
        if (!destination || !destination->isLoaded() || !protect(destination->extension())->acceptsExternalMessagesFrom(uniqueIdentifier())) {
            completionHandler(toWebExtensionError(apiName, nullString(), "Could not establish connection. Receiving end does not exist."_s));
            return;
        }
        destination->receiveExternalRuntimeMessageHaiku(uniqueIdentifier(), message, senderParameters, WTF::move(completionHandler));
#else
        // FIXME: <https://webkit.org/b/id269299> Add support for externally_connectable:ids.
        completionHandler(toWebExtensionError(apiName, "extensionID"_s, "cross-extension messaging is not supported"_s));
#endif
        return;
    }

    WebExtensionMessageSenderParameters completeSenderParameters = senderParameters;
    if (RefPtr tab = getTab(senderParameters.pageProxyIdentifier))
        completeSenderParameters.tabParameters = tab->parameters();

    completeSenderParameters.windowIdentifier = windowIdentifierForPage(senderParameters.pageProxyIdentifier);

    // Don't propagate web page gestures from content scripts to extension pages. Only gestures
    // from extension-originated events (action.onClicked, commands.onCommand, menus.onClicked)
    // should curry — those carry explicit user intent directed at the extension.
    bool resolvedUserGesture = userGesture && senderParameters.contentWorldType != WebExtensionContentWorldType::ContentScript;
    constexpr auto targetContentWorldType = WebExtensionContentWorldType::Main;
    constexpr auto eventType = WebExtensionEventListenerType::RuntimeOnMessage;

#if USE(SUMMIT_EXTENSIONS)
    // The recipient may keep sendResponse; the background stays until it answers.
    completionHandler = trackBackgroundTaskHaiku(WTF::move(completionHandler));
#endif
    auto pendingReply = deferWebExtensionReply(WTF::move(completionHandler), toWebExtensionError(apiName, nullString(), "background content is unavailable"_s));
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }, pendingReply = WTF::move(pendingReply)]() mutable {
        auto completionHandler = resumeWebExtensionReply(WTF::move(pendingReply));
        auto mainWorldProcesses = processes(eventType, targetContentWorldType);
#if USE(SUMMIT_EXTENSIONS)
        // No listener anywhere: Chrome and Firefox reject (extensions probe
        // with it: "is the offscreen document up yet?").
        if (mainWorldProcesses.isEmpty()) {
            completionHandler(makeUnexpected(String { webExtensionNoReceiverError }));
            return;
        }
        Ref replies = RuntimeMessageRepliesHaiku::create(mainWorldProcesses.size(), true, WTF::move(completionHandler));
        for (auto& process : mainWorldProcesses) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeMessageEvent(targetContentWorldType, message, std::nullopt, completeSenderParameters, resolvedUserGesture), [replies](std::optional<WebExtensionMessage>&& reply) {
                replies->receive(WTF::move(reply));
            }, identifier());
        }
#else
        if (mainWorldProcesses.isEmpty()) {
            completionHandler({ });
            return;
        }

        auto callbackAggregator = EagerCallbackAggregator<void(std::expected<WebExtensionMessage, WebExtensionError>)>::create(WTF::move(completionHandler), { });

        for (auto& process : mainWorldProcesses) {
            auto replyIdentifier = beginPendingRuntimeMessageReply();

            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeMessageEvent(targetContentWorldType, message, std::nullopt, completeSenderParameters, resolvedUserGesture), [this, protectedThis = Ref { *this }, replyIdentifier, callbackAggregator](std::optional<WebExtensionMessage>&& reply) {
                endPendingRuntimeMessageReply(replyIdentifier);

                // A missing reply means no listeners replied. Don't call the callbackAggregator
                // to give other listeners in a different process a chance to reply.
                if (!reply)
                    return;

                callbackAggregator.get()(WTF::move(*reply));
            }, identifier());
        }
#endif
    });
}

#if USE(SUMMIT_EXTENSIONS)
void WebExtensionContext::connectToExtensionHaiku(const String& extensionID, WebExtensionPortChannelIdentifier channelIdentifier, const String& name, const WebExtensionMessageSenderParameters& senderParameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "runtime.connect()"_s;
    const auto localWorld = senderParameters.contentWorldType;
    constexpr auto bridgeWorld = WebExtensionContentWorldType::Native;

    // The sender's port (its web process aims it at the Native world).
    addPorts(localWorld, bridgeWorld, channelIdentifier, { senderParameters.pageProxyIdentifier });

    RefPtr controller = extensionController();
    RefPtr destination = controller ? controller->extensionContext(extensionID) : nullptr;
    if (!destination || !destination->isLoaded() || !protect(destination->extension())->acceptsExternalMessagesFrom(uniqueIdentifier())) {
        // The page reports the error and disconnects its port.
        completionHandler(toWebExtensionError(apiName, nullString(), "Could not establish connection. Receiving end does not exist."_s));
        return;
    }

    // The bridge is this side's far end until the other side disconnects.
    m_ports.add({ bridgeWorld, channelIdentifier });
    m_portBridgesHaiku.set(channelIdentifier, PortBridgeHaiku { *destination, localWorld });
    destination->acceptBridgedConnectHaiku(*this, channelIdentifier, name, senderParameters);
    completionHandler({ });
}

void WebExtensionContext::acceptBridgedConnectHaiku(WebExtensionContext& source, WebExtensionPortChannelIdentifier channelIdentifier, const String& name, const WebExtensionMessageSenderParameters& senderParameters)
{
    constexpr auto bridgeWorld = WebExtensionContentWorldType::Native;
    constexpr auto localWorld = WebExtensionContentWorldType::Main;

    m_ports.add({ bridgeWorld, channelIdentifier });
    m_portBridgesHaiku.set(channelIdentifier, PortBridgeHaiku { source, localWorld });

    WebExtensionMessageSenderParameters completeSenderParameters = senderParameters;
    completeSenderParameters.extensionUniqueIdentifier = source.uniqueIdentifier();
    // Tab identifiers are this extension's own.
    if (RefPtr tab = getTab(senderParameters.pageProxyIdentifier))
        completeSenderParameters.tabParameters = tab->parameters();
    else
        completeSenderParameters.tabParameters = std::nullopt;
    // The receiving ports post to the bridge.
    completeSenderParameters.contentWorldType = bridgeWorld;

    constexpr auto eventType = WebExtensionEventListenerType::RuntimeOnConnectExternal;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }]() mutable {
        auto mainWorldProcesses = processes(eventType, localWorld);
        if (mainWorldProcesses.isEmpty()) {
            bridgedPeerDisconnectedHaiku(channelIdentifier);
            return;
        }
        auto handledCount = Box<size_t>::create(0);
        size_t totalExpected = mainWorldProcesses.size();
        for (auto& process : mainWorldProcesses) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeConnectEvent(localWorld, channelIdentifier, name, std::nullopt, completeSenderParameters, false), [=, this, protectedThis = Ref { *this }](HashCountedSet<WebPageProxyIdentifier>&& addedPortCounts) mutable {
                addPorts(localWorld, bridgeWorld, channelIdentifier, WTF::move(addedPortCounts));
                fireQueuedPortMessageEventsIfNeeded(localWorld, channelIdentifier);
                if (++*handledCount < totalExpected)
                    return;
                // No listener kept a port: the sender's port disconnects.
                if (!openPortCount(localWorld, channelIdentifier))
                    bridgedPeerDisconnectedHaiku(channelIdentifier);
            }, identifier());
        }
    });
}

bool WebExtensionContext::relayBridgedPortMessageHaiku(WebExtensionPortChannelIdentifier channelIdentifier, const WebExtensionMessage& message)
{
    auto bridge = m_portBridgesHaiku.find(channelIdentifier);
    if (bridge == m_portBridgesHaiku.end())
        return false;
    RefPtr peer = bridge->value.peer.get();
    if (!peer)
        return true;
    auto peerBridge = peer->m_portBridgesHaiku.find(channelIdentifier);
    if (peerBridge == peer->m_portBridgesHaiku.end())
        return true;
    // Queued there until the far port exists. Gestures do not cross extensions.
    peer->portPostMessage(WebExtensionContentWorldType::Native, peerBridge->value.localWorld, std::nullopt, channelIdentifier, message, false);
    return true;
}

void WebExtensionContext::bridgedPeerDisconnectedHaiku(WebExtensionPortChannelIdentifier channelIdentifier)
{
    auto entry = m_portBridgesHaiku.find(channelIdentifier);
    if (entry == m_portBridgesHaiku.end())
        return;
    auto bridge = entry->value;
    m_portBridgesHaiku.remove(entry);
    m_ports.removeAll({ WebExtensionContentWorldType::Native, channelIdentifier });
    firePortDisconnectEventIfNeeded(WebExtensionContentWorldType::Native, bridge.localWorld, channelIdentifier);
    clearQueuedPortMessages(bridge.localWorld, channelIdentifier);
    if (RefPtr peer = bridge.peer.get(); peer && peer->m_portBridgesHaiku.contains(channelIdentifier))
        peer->bridgedPeerDisconnectedHaiku(channelIdentifier);
}

void WebExtensionContext::receiveExternalRuntimeMessageHaiku(const String& senderIdentifier, const WebExtensionMessage& message, const WebExtensionMessageSenderParameters& senderParameters, CompletionHandler<void(std::expected<WebExtensionMessage, WebExtensionError>&&)>&& completionHandler)
{
    WebExtensionMessageSenderParameters completeSenderParameters = senderParameters;
    completeSenderParameters.extensionUniqueIdentifier = senderIdentifier;
    // Tab identifiers are this extension's own.
    if (RefPtr tab = getTab(senderParameters.pageProxyIdentifier))
        completeSenderParameters.tabParameters = tab->parameters();
    else
        completeSenderParameters.tabParameters = std::nullopt;

    // Another extension's gestures are not this extension's.
    constexpr bool resolvedUserGesture = false;
    constexpr auto eventType = WebExtensionEventListenerType::RuntimeOnMessageExternal;

#if USE(SUMMIT_EXTENSIONS)
    // The recipient may keep sendResponse; the background stays until it answers.
    completionHandler = trackBackgroundTaskHaiku(WTF::move(completionHandler));
#endif
    auto pendingReply = deferWebExtensionReply(WTF::move(completionHandler), std::expected<WebExtensionMessage, WebExtensionError> { });
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }, pendingReply = WTF::move(pendingReply)]() mutable {
        auto completionHandler = resumeWebExtensionReply(WTF::move(pendingReply));
        auto mainWorldProcesses = processes(eventType, WebExtensionContentWorldType::Main);
        if (mainWorldProcesses.isEmpty()) {
            completionHandler(makeUnexpected(String { webExtensionNoReceiverError }));
            return;
        }

        Ref replies = RuntimeMessageRepliesHaiku::create(mainWorldProcesses.size(), true, WTF::move(completionHandler));
        for (auto& process : mainWorldProcesses) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeMessageEvent(WebExtensionContentWorldType::Main, message, std::nullopt, completeSenderParameters, resolvedUserGesture), [replies](std::optional<WebExtensionMessage>&& reply) {
                replies->receive(WTF::move(reply));
            }, identifier());
        }
    });
}
#endif

void WebExtensionContext::runtimeConnect(const String& extensionID, WebExtensionPortChannelIdentifier channelIdentifier, const String& name, const WebExtensionMessageSenderParameters& senderParameters, bool userGesture, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "runtime.connect()"_s;

#if USE(SUMMIT_EXTENSIONS)
    if (!extensionID.isEmpty() && uniqueIdentifier() != extensionID) {
        connectToExtensionHaiku(extensionID, channelIdentifier, name, senderParameters, WTF::move(completionHandler));
        return;
    }
#endif

    const auto sourceContentWorldType = senderParameters.contentWorldType;
    constexpr auto targetContentWorldType = WebExtensionContentWorldType::Main;

    // Add 1 for the starting port here so disconnect will balance with a decrement.
    addPorts(sourceContentWorldType, targetContentWorldType, channelIdentifier, { senderParameters.pageProxyIdentifier });

    if (!extensionID.isEmpty() && uniqueIdentifier() != extensionID) {
        // FIXME: <https://webkit.org/b/id269299> Add support for externally_connectable:ids.
        completionHandler(toWebExtensionError(apiName, "extensionID"_s, "cross-extension messaging is not supported"_s));
        return;
    }

    WebExtensionMessageSenderParameters completeSenderParameters = senderParameters;
    if (RefPtr tab = getTab(senderParameters.pageProxyIdentifier))
        completeSenderParameters.tabParameters = tab->parameters();

    completeSenderParameters.windowIdentifier = windowIdentifierForPage(senderParameters.pageProxyIdentifier);

    // Don't propagate web page gestures from content scripts to extension pages.
    bool resolvedUserGesture = userGesture && senderParameters.contentWorldType != WebExtensionContentWorldType::ContentScript;
    constexpr auto eventType = WebExtensionEventListenerType::RuntimeOnConnect;

    auto pendingReply = deferWebExtensionReply(WTF::move(completionHandler), toWebExtensionError(apiName, nullString(), "background content is unavailable"_s));
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }, pendingReply = WTF::move(pendingReply)]() mutable {
        auto completionHandler = resumeWebExtensionReply(WTF::move(pendingReply));
        auto mainWorldProcesses = processes(eventType, targetContentWorldType);
        if (mainWorldProcesses.isEmpty()) {
            completionHandler(toWebExtensionError(apiName, nullString(), "no runtime.onConnect listeners found"_s));
            return;
        }

        auto handledCount = Box<size_t>::create(0);
        size_t totalExpected = mainWorldProcesses.size();

        for (auto& process : mainWorldProcesses) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeConnectEvent(targetContentWorldType, channelIdentifier, name, std::nullopt, completeSenderParameters, resolvedUserGesture), [=, this, protectedThis = Ref { *this }](HashCountedSet<WebPageProxyIdentifier>&& addedPortCounts) mutable {
                // Flip target and source worlds since we're adding the opposite side of the port connection, sending from target back to source.
                addPorts(targetContentWorldType, sourceContentWorldType, channelIdentifier, WTF::move(addedPortCounts));

                fireQueuedPortMessageEventsIfNeeded(targetContentWorldType, channelIdentifier);
                fireQueuedPortMessageEventsIfNeeded(sourceContentWorldType, channelIdentifier);

                firePortDisconnectEventIfNeeded(sourceContentWorldType, targetContentWorldType, channelIdentifier);

                if (++*handledCount < totalExpected)
                    return;

                clearQueuedPortMessages(targetContentWorldType, channelIdentifier);
                clearQueuedPortMessages(sourceContentWorldType, channelIdentifier);
            }, identifier());
        }

        completionHandler({ });
    });
}

#if USE(SUMMIT_EXTENSIONS)
// A web page shown in one of the extension's own views (its side panel, popup
// or another of its pages that is not a tab) may message it as well, as in
// Chrome: Claude in Chrome's side panel shows claude.ai in a frame, which
// talks to the extension this way. Its sender has no tab.
static bool isInViewOfExtensionHaiku(WebExtensionContext& extension, WebPageProxyIdentifier identifier)
{
    RefPtr controller = extension.extensionController();
    if (!controller)
        return false;
    for (Ref page : controller->allPages()) {
        if (page->identifier() == identifier)
            return extension.isURLForThisExtension(URL { page->currentURL() });
    }
    return false;
}
#endif

void WebExtensionContext::runtimeWebPageSendMessage(const String& extensionID, const WebExtensionMessage& message, const WebExtensionMessageSenderParameters& senderParameters, CompletionHandler<void(std::expected<WebExtensionMessage, WebExtensionError>&&)>&& completionHandler)
{
    RefPtr extensionController = this->extensionController();
    if (!extensionController) {
        completionHandler({ });
        return;
    }

    RefPtr destinationExtension = extensionController->extensionContext(extensionID);
    RefPtr tab = getTab(senderParameters.pageProxyIdentifier);
    bool isOffscreenSender = isOffscreenPage(senderParameters.pageProxyIdentifier);
#if USE(SUMMIT_EXTENSIONS)
    bool inExtensionView = !tab && destinationExtension && isInViewOfExtensionHaiku(*destinationExtension, senderParameters.pageProxyIdentifier);
#else
    constexpr bool inExtensionView = false;
#endif
    if (!destinationExtension || (!tab && !isOffscreenSender && !inExtensionView)) {
        callAfterRandomDelay([completionHandler = WTF::move(completionHandler)]() mutable {
            completionHandler({ });
        });

        return;
    }

    WebExtensionMessageSenderParameters completeSenderParameters = senderParameters;
    completeSenderParameters.tabParameters = tab ? std::optional(tab->parameters()) : std::nullopt;
    completeSenderParameters.windowIdentifier = windowIdentifierForPage(senderParameters.pageProxyIdentifier);

    auto url = completeSenderParameters.url;
    auto validMatchPatterns = protect(destinationExtension->extension())->externallyConnectableMatchPatterns();
    if (!hasPermission(url, tab.get()) || !WebExtensionMatchPattern::patternsMatchURL(validMatchPatterns, url)) {
        callAfterRandomDelay([completionHandler = WTF::move(completionHandler)]() mutable {
            completionHandler({ });
        });

        return;
    }

    // Web pages are never trusted for gesture propagation to extension pages.
    constexpr bool resolvedUserGesture = false;
    constexpr auto eventType = WebExtensionEventListenerType::RuntimeOnMessageExternal;

#if USE(SUMMIT_EXTENSIONS)
    // The recipient may keep sendResponse; the background stays until it answers.
    completionHandler = trackBackgroundTaskHaiku(WTF::move(completionHandler));
#endif
    auto pendingReply = deferWebExtensionReply(WTF::move(completionHandler), std::expected<WebExtensionMessage, WebExtensionError> { });
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }, pendingReply = WTF::move(pendingReply)]() mutable {
        auto completionHandler = resumeWebExtensionReply(WTF::move(pendingReply));
        auto mainWorldProcesses = processes(eventType, WebExtensionContentWorldType::Main);
        if (mainWorldProcesses.isEmpty()) {
            completionHandler({ });
            return;
        }

#if USE(SUMMIT_EXTENSIONS)
        // A page is not told whether an extension listens (#369 keeps that):
        // only answers and rejected promises reach it.
        Ref replies = RuntimeMessageRepliesHaiku::create(mainWorldProcesses.size(), false, WTF::move(completionHandler));
        for (auto& process : mainWorldProcesses) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeMessageEvent(WebExtensionContentWorldType::Main, message, std::nullopt, completeSenderParameters, resolvedUserGesture), [replies](std::optional<WebExtensionMessage>&& reply) {
                replies->receive(WTF::move(reply));
            }, identifier());
        }
#else
        auto callbackAggregator = EagerCallbackAggregator<void(std::expected<WebExtensionMessage, WebExtensionError>)>::create(WTF::move(completionHandler), { });

        for (auto& process : mainWorldProcesses) {
            auto replyIdentifier = beginPendingRuntimeMessageReply();

            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeMessageEvent(WebExtensionContentWorldType::Main, message, std::nullopt, completeSenderParameters, resolvedUserGesture), [this, protectedThis = Ref { *this }, replyIdentifier, callbackAggregator](std::optional<WebExtensionMessage>&& reply) {
                endPendingRuntimeMessageReply(replyIdentifier);

                // A missing reply means no listeners replied. Don't call the callbackAggregator
                // to give other listeners in a different process a chance to reply.
                if (!reply)
                    return;

                callbackAggregator.get()(WTF::move(*reply));
            }, identifier());
        }
#endif
    });
}

void WebExtensionContext::runtimeWebPageConnect(const String& extensionID, WebExtensionPortChannelIdentifier channelIdentifier, const String& name, const WebExtensionMessageSenderParameters& senderParameters, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "runtime.connect()"_s;

    constexpr auto sourceContentWorldType = WebExtensionContentWorldType::WebPage;
    constexpr auto targetContentWorldType = WebExtensionContentWorldType::Main;

    RefPtr extensionController = this->extensionController();
    if (!extensionController) {
        completionHandler({ });
        return;
    }

    RefPtr destinationExtension = extensionController->extensionContext(extensionID);
    RefPtr tab = getTab(senderParameters.pageProxyIdentifier);
    bool isOffscreenSender = isOffscreenPage(senderParameters.pageProxyIdentifier);
#if USE(SUMMIT_EXTENSIONS)
    bool inExtensionView = !tab && destinationExtension && isInViewOfExtensionHaiku(*destinationExtension, senderParameters.pageProxyIdentifier);
#else
    constexpr bool inExtensionView = false;
#endif
    if (!destinationExtension || (!tab && !isOffscreenSender && !inExtensionView)) {
        callAfterRandomDelay([=, this, protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler)]() mutable {
            completionHandler({ });
            firePortDisconnectEventIfNeeded(sourceContentWorldType, targetContentWorldType, channelIdentifier);
            clearQueuedPortMessages(targetContentWorldType, channelIdentifier);
        });

        return;
    }

    WebExtensionMessageSenderParameters completeSenderParameters = senderParameters;
    completeSenderParameters.tabParameters = tab ? std::optional(tab->parameters()) : std::nullopt;
    completeSenderParameters.windowIdentifier = windowIdentifierForPage(senderParameters.pageProxyIdentifier);

    auto url = completeSenderParameters.url;
    auto validMatchPatterns = protect(destinationExtension->extension())->externallyConnectableMatchPatterns();
    if (!hasPermission(url, tab.get()) || !WebExtensionMatchPattern::patternsMatchURL(validMatchPatterns, url)) {
        callAfterRandomDelay([=, this, protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler)]() mutable {
            completionHandler({ });
            firePortDisconnectEventIfNeeded(sourceContentWorldType, targetContentWorldType, channelIdentifier);
            clearQueuedPortMessages(targetContentWorldType, channelIdentifier);
        });

        return;
    }

    // Add 1 for the starting port here so disconnect will balance with a decrement.
    addPorts(sourceContentWorldType, targetContentWorldType, channelIdentifier, { senderParameters.pageProxyIdentifier });

    // Web pages are never trusted for gesture propagation to extension pages.
    constexpr bool resolvedUserGesture = false;
    constexpr auto eventType = WebExtensionEventListenerType::RuntimeOnConnectExternal;

    auto pendingReply = deferWebExtensionReply(WTF::move(completionHandler), toWebExtensionError(apiName, nullString(), "background content is unavailable"_s));
    wakeUpBackgroundContentIfNecessaryToFireEvents({ eventType }, [=, this, protectedThis = Ref { *this }, pendingReply = WTF::move(pendingReply)]() mutable {
        auto completionHandler = resumeWebExtensionReply(WTF::move(pendingReply));
        auto mainWorldProcesses = processes(eventType, targetContentWorldType);
        if (mainWorldProcesses.isEmpty()) {
            completionHandler(toWebExtensionError(apiName, nullString(), "no runtime.onConnectExternal listeners found"_s));
            return;
        }

        auto handledCount = Box<size_t>::create(0);
        size_t totalExpected = mainWorldProcesses.size();

        for (auto& process : mainWorldProcesses) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchRuntimeConnectEvent(targetContentWorldType, channelIdentifier, name, std::nullopt, completeSenderParameters, resolvedUserGesture), [=, this, protectedThis = Ref { *this }](HashCountedSet<WebPageProxyIdentifier>&& addedPortCounts) mutable {
                // Flip target and source worlds since we're adding the opposite side of the port connection, sending from target back to source.
                addPorts(targetContentWorldType, sourceContentWorldType, channelIdentifier, WTF::move(addedPortCounts));

                fireQueuedPortMessageEventsIfNeeded(targetContentWorldType, channelIdentifier);
                fireQueuedPortMessageEventsIfNeeded(sourceContentWorldType, channelIdentifier);

                firePortDisconnectEventIfNeeded(sourceContentWorldType, targetContentWorldType, channelIdentifier);

                if (++*handledCount < totalExpected)
                    return;

                clearQueuedPortMessages(targetContentWorldType, channelIdentifier);
                clearQueuedPortMessages(sourceContentWorldType, channelIdentifier);
            }, identifier());
        }

        completionHandler({ });
    });
}

void WebExtensionContext::fireRuntimeStartupEventIfNeeded()
{
    // The background content is assumed to be loaded for this event.

    RELEASE_LOG_DEBUG(Extensions, "Firing startup event");

    constexpr auto type = WebExtensionEventListenerType::RuntimeOnStartup;
    sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchRuntimeStartupEvent());
}

void WebExtensionContext::fireRuntimeInstalledEventIfNeeded()
{
    ASSERT(m_installReason != InstallReason::None);

    // The background content is assumed to be loaded for this event.

    RELEASE_LOG_DEBUG(Extensions, "Firing installed event");

    constexpr auto type = WebExtensionEventListenerType::RuntimeOnInstalled;
    sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchRuntimeInstalledEvent(m_installReason, m_previousVersion));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
