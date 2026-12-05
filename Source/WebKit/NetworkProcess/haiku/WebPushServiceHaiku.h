/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include <WebCore/ExceptionData.h>
#include <WebCore/PushSubscriptionData.h>
#include <WebCore/PushSubscriptionIdentifier.h>
#include <WebCore/SecurityOriginData.h>
#include <expected>
#include <optional>
#include <pal/SessionID.h>
#include <wtf/CompletionHandler.h>
#include <wtf/Deque.h>
#include <wtf/Forward.h>
#include <wtf/HashMap.h>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/RefCountedAndCanMakeWeakPtr.h>
#include <wtf/RunLoop.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

namespace WebCore {
class PushDatabase;
}

namespace WebKit {

class NetworkProcess;
class WebPushSocketHaiku;

// Web Push for Haiku (Summit #148). Apple's ports keep subscriptions in
// webpushd and receive messages through the Apple Push Notification service;
// here each persistent network session keeps its own: subscriptions in a
// PushDatabase beside the service worker registrations, and one WebSocket to
// Mozilla's push service (autopush, the protocol of Firefox and its forks,
// which needs no account) while any subscription exists. Messages are
// decrypted here (RFC 8291) and fired at the service worker as push events;
// the worker shows its notification as for any other page.
//
// A subscription exists only while the site may show notifications: the web
// process asks for the permission before subscribing, and the host's Site
// Permissions remove an origin's subscriptions when it blocks or forgets the
// permission (NetworkProcess::setPushAndNotificationsEnabledForOrigin and
// removePushSubscriptionsForOrigin). Main thread only.
class WebPushServiceHaiku final : public RefCountedAndCanMakeWeakPtr<WebPushServiceHaiku> {
public:
    // directory: the session's service worker registrations directory. Only
    // persistent sessions have a service.
    static void sessionCreated(NetworkProcess&, PAL::SessionID, const String& directory);
    static void sessionDestroyed(PAL::SessionID);
    static RefPtr<WebPushServiceHaiku> forSession(PAL::SessionID);

    ~WebPushServiceHaiku();

    using SubscriptionResult = std::expected<WebCore::PushSubscriptionData, WebCore::ExceptionData>;
    void subscribe(const URL& scope, Vector<uint8_t>&& applicationServerKey, CompletionHandler<void(SubscriptionResult&&)>&&);
    void unsubscribe(const URL& scope, std::optional<WebCore::PushSubscriptionIdentifier>, CompletionHandler<void(std::expected<bool, WebCore::ExceptionData>&&)>&&);
    void getSubscription(const URL& scope, CompletionHandler<void(std::expected<std::optional<WebCore::PushSubscriptionData>, WebCore::ExceptionData>&&)>&&);
    // Every subscription of origin, or of every origin; answers how many.
    void removeSubscriptions(const std::optional<WebCore::SecurityOriginData>&, CompletionHandler<void(unsigned)>&&);
    void getOrigins(CompletionHandler<void(Vector<WebCore::SecurityOriginData>&&)>&&);

private:
    WebPushServiceHaiku(NetworkProcess&, PAL::SessionID, String&& databasePath);

    void shutdown();
    void openDatabase();
    void withDatabase(Function<void(WebCore::PushDatabase*)>&&);
    void runSerially(Function<void(CompletionHandler<void()>&&)>&&);
    void runNextOperation();
    void subscriptionsChanged();

    // The push service.
    enum class State : uint8_t { Closed, Connecting, Greeting, Ready };
    void connectIfNeeded();
    void connect();
    void disconnect();
    void socketOpened();
    void socketReceived(String&&);
    void socketClosed(String&& reason);
    void send(Ref<JSON::Object>&&);
    void sendPending();
    void receivedHello(JSON::Object&);
    void receivedRegister(JSON::Object&);
    void receivedUnregister(JSON::Object&);
    void receivedNotification(JSON::Object&);
    void acknowledge(const String& channelID, const String& version, int code);
    void deliver(const String& scope, std::optional<Vector<uint8_t>>&& payload);
    void registerChannel(const String& channelID, const Vector<uint8_t>& applicationServerKey, CompletionHandler<void(std::expected<String, WebCore::ExceptionData>&&)>&&);
    void unregisterChannel(const String& channelID);
    bool needsConnection() const;
    void keepAliveTimerFired();
    void reconnectTimerFired();
    void requestTimerFired();

    const Ref<NetworkProcess> m_networkProcess;
    const PAL::SessionID m_sessionID;
    const String m_databasePath;
    RefPtr<WebCore::PushDatabase> m_database;
    bool m_databaseOpening { false };
    bool m_databaseFailed { false };
    Vector<Function<void(WebCore::PushDatabase*)>> m_databaseWaiters;
    Deque<Function<void(CompletionHandler<void()>&&)>> m_operations;
    bool m_operationRunning { false };
    // Whether the database holds any subscription (known after it opened).
    bool m_hasSubscriptions { false };

    State m_state { State::Closed };
    RefPtr<WebPushSocketHaiku> m_socket;
    String m_uaid;
    struct PendingRegister {
        Vector<uint8_t> applicationServerKey;
        CompletionHandler<void(std::expected<String, WebCore::ExceptionData>&&)> completion;
        MonotonicTime deadline;
        bool sent { false };
    };
    HashMap<String, PendingRegister> m_pendingRegisters;
    HashSet<String> m_pendingUnregisters;
    unsigned m_failedConnections { 0 };
    // When the current connection was greeted (State::Ready).
    std::optional<MonotonicTime> m_readySince;
    bool m_awaitingKeepAliveAnswer { false };
    RunLoop::Timer m_keepAliveTimer;
    RunLoop::Timer m_reconnectTimer;
    RunLoop::Timer m_requestTimer;
};

} // namespace WebKit
