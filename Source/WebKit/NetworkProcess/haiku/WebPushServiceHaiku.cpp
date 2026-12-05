/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebPushServiceHaiku.h"

#include "NetworkProcess.h"
#include "NetworkSession.h"
#include <WebCore/CurlContext.h>
#include <WebCore/CurlNetworkSettingsHaiku.h>
#include <WebCore/NotificationPayload.h>
#include <WebCore/PushDatabase.h>
#include <WebCore/PushMessageCrypto.h>
#include <WebCore/SWServer.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <wtf/FileSystem.h>
#include <wtf/Lock.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Scope.h>
#include <wtf/StdLibExtras.h>
#include <wtf/Threading.h>
#include <wtf/UUID.h>
#include <wtf/text/Base64.h>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>

namespace WebKit {
using namespace WebCore;

namespace {

// Firefox's push service. SUMMIT_PUSH_SERVICE names another autopush server
// (a test one).
constexpr auto defaultPushServiceURL = "wss://push.services.mozilla.com/"_s;
// Between keep-alive messages ("{}", which the service echoes): the service
// and the routers between keep an idle connection open for longer, but a
// connection that died silently (Wi-Fi gone, a VPN switched off) would never
// tell, as Haiku's TCP does not give up on its own (haiku#41).
constexpr Seconds defaultKeepAliveInterval = 5_min;
constexpr Seconds keepAliveAnswerTimeout = 30_s;
constexpr Seconds registerTimeout = 30_s;
constexpr Seconds connectTimeout = 20_s;
constexpr Seconds longestReconnectDelay = 5_min;
// A message from the service is a few kilobytes of JSON: a push message is
// at most 4 KB before encryption and base64.
constexpr size_t largestMessage = 256 * 1024;

bool tracing()
{
    static bool enabled = [] {
        const char* setting = getenv("SUMMIT_PUSH_TRACE");
        return setting && *setting && strcmp(setting, "0");
    }();
    return enabled;
}

// A string for PUSH_TRACE's %s: never null.
const char* traceText(const UTF8CString& text)
{
    return text.isNull() ? "" : text.legacyCStringPointer();
}

#define PUSH_TRACE(...) do { \
    if (tracing()) { \
        fprintf(stderr, "WebPush: " __VA_ARGS__); \
        fputc('\n', stderr); \
    } \
} while (0)

// SUMMIT_PUSH_KEEPALIVE: seconds, for testing; the service closes a
// connection that pings twice within half a minute, so 60 at least.
Seconds keepAliveInterval()
{
    if (const char* setting = getenv("SUMMIT_PUSH_KEEPALIVE")) {
        if (auto seconds = atoi(setting); seconds > 0)
            return Seconds(std::max(seconds, 60));
    }
    return defaultKeepAliveInterval;
}

// Each store has a database of its own, so every subscription is in one set.
PushSubscriptionSetIdentifier subscriptionSet()
{
    PushSubscriptionSetIdentifier identifier;
    identifier.bundleIdentifier = "haiku"_s;
    return identifier;
}

PushSubscriptionData subscriptionData(PushRecord&& record)
{
    return PushSubscriptionData {
        record.identifier,
        WTF::move(record.endpoint),
        WTF::move(record.expirationTime),
        WTF::move(record.serverVAPIDPublicKey),
        WTF::move(record.clientPublicKey),
        WTF::move(record.sharedAuthSecret)
    };
}

HashMap<PAL::SessionID, Ref<WebPushServiceHaiku>>& services()
{
    static NeverDestroyed<HashMap<PAL::SessionID, Ref<WebPushServiceHaiku>>> services;
    return services;
}

// "dh=...;p256ecdsa=..." (Crypto-Key) or "salt=..." (Encryption): the value
// of name. Several keys may be listed, separated by commas.
String headerParameter(const String& header, ASCIILiteral name)
{
    for (auto list : StringView(header).split(',')) {
        for (auto parameter : list.split(';')) {
            auto trimmed = parameter.trim(isASCIIWhitespace<char16_t>);
            auto equals = trimmed.find('=');
            if (equals == notFound)
                continue;
            if (equalIgnoringASCIICase(trimmed.left(equals).trim(isASCIIWhitespace<char16_t>), name)) {
                auto value = trimmed.substring(equals + 1).trim(isASCIIWhitespace<char16_t>);
                if (value.startsWith('"') && value.endsWith('"') && value.length() >= 2)
                    value = value.substring(1, value.length() - 2);
                return value.toString();
            }
        }
    }
    return { };
}

} // namespace

// One connection to the push service, on a thread of its own with libcurl's
// WebSocket support (blocking calls: the network process's curl scheduler
// has no WebSocket client of its own, and this connection lives for hours).
// What it reads and its end are reported to the service on the main run loop.
class WebPushSocketHaiku final : public ThreadSafeRefCounted<WebPushSocketHaiku> {
public:
    struct Client {
        Function<void()> opened;
        Function<void(String&&)> received;
        Function<void(String&&)> closed;
    };

    static RefPtr<WebPushSocketHaiku> start(const String& url, RefPtr<const WebCore::CurlNetworkSettingsHaiku>&& settings, Client&& client)
    {
        Ref socket = adoptRef(*new WebPushSocketHaiku(url, WTF::move(client)));
        socket->m_settings = WTF::move(settings);
        if (!socket->createWakePipe())
            return nullptr;
        Thread::create("WebPush socket"_s, [socket = socket.copyRef()] {
            socket->run();
        })->detach();
        return socket;
    }

    ~WebPushSocketHaiku()
    {
        if (m_wakeRead >= 0)
            close(m_wakeRead);
        if (m_wakeWrite >= 0)
            close(m_wakeWrite);
    }

    // Main thread.
    void send(UTF8CString&& text)
    {
        {
            Locker locker { m_lock };
            m_outgoing.append(WTF::move(text));
        }
        wake();
    }

    // Main thread: no callback runs after this; the thread ends soon (or
    // once its connection attempt gives up). The callbacks go now, on the
    // main thread, as they hold the service's weak pointers.
    void cancel()
    {
        m_cancelled = true;
        m_client = { };
        {
            Locker locker { m_lock };
            m_stopping = true;
        }
        wake();
    }

private:
    WebPushSocketHaiku(const String& url, Client&& client)
        : m_url(makeUTF8CString(url))
        , m_client(WTF::move(client))
    {
        // The certificate authorities WebKit's other connections trust.
        auto& caCertInfo = CurlContext::singleton().sslHandle().getCACertInfo();
        if (auto* path = std::get_if<String>(&caCertInfo))
            m_caPath = makeUTF8CString(*path);
        else if (auto* certificate = std::get_if<CertificateInfo::Certificate>(&caCertInfo))
            m_caBlob = Vector<uint8_t> { certificate->span() };
    }

    bool createWakePipe()
    {
        int descriptors[2];
        if (pipe(descriptors))
            return false;
        m_wakeRead = descriptors[0];
        m_wakeWrite = descriptors[1];
        fcntl(m_wakeRead, F_SETFL, fcntl(m_wakeRead, F_GETFL) | O_NONBLOCK);
        fcntl(m_wakeWrite, F_SETFL, fcntl(m_wakeWrite, F_GETFL) | O_NONBLOCK);
        return true;
    }

    void wake()
    {
        char byte = 1;
        [[maybe_unused]] auto written = write(m_wakeWrite, &byte, 1);
    }

    void post(Function<void(Client&)>&& function)
    {
        RunLoop::mainSingleton().dispatch([protectedThis = Ref { *this }, function = WTF::move(function)]() mutable {
            if (!protectedThis->m_cancelled)
                function(protectedThis->m_client);
        });
    }

    void postClosed(const char* reason)
    {
        post([reason = String::fromUTF8(reason)](Client& client) mutable {
            client.closed(WTF::move(reason));
        });
    }

    bool stopping()
    {
        Locker locker { m_lock };
        return m_stopping;
    }

    static bool sendText(CURL* curl, curl_socket_t socket, const UTF8CString& text)
    {
        size_t offset = 0;
        auto deadline = MonotonicTime::now() + 30_s;
        while (offset < text.length()) {
            size_t sent = 0;
            auto result = curl_ws_send(curl, text.legacyCStringPointer() + offset, text.length() - offset, &sent, 0, CURLWS_TEXT);
            if (result == CURLE_OK) {
                offset += sent;
                continue;
            }
            // The socket's buffer is full: send the same again once it drains.
            if (result != CURLE_AGAIN || MonotonicTime::now() > deadline)
                return false;
            struct pollfd descriptor { socket, POLLOUT, 0 };
            poll(&descriptor, 1, 1000);
        }
        return true;
    }

    void run()
    {
        CURL* curl = curl_easy_init();
        if (!curl) {
            postClosed("no curl handle");
            return;
        }
        auto cleanup = makeScopeExit([&] {
            curl_easy_cleanup(curl);
        });

        curl_easy_setopt(curl, CURLOPT_URL, m_url.legacyCStringPointer());
        // 2: the WebSocket upgrade, then the frames are ours (curl_ws_*).
        curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 2L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(connectTimeout.milliseconds()));
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        if (!m_caPath.isNull())
            curl_easy_setopt(curl, CURLOPT_CAINFO, m_caPath.legacyCStringPointer());
        else if (!m_caBlob.isEmpty()) {
            struct curl_blob blob { m_caBlob.mutableSpan().data(), m_caBlob.size(), CURL_BLOB_NOCOPY };
            curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
        }
        struct curl_slist* headers = curl_slist_append(nullptr, "Sec-WebSocket-Protocol: push-notification");
        // The session's proxy and secure DNS (#329, #338, #413): a
        // container's are its own; an HTTP proxy carries the WebSocket in a
        // CONNECT tunnel.
        curl_slist* resolve = nullptr;
        if (m_settings) {
            resolve = m_settings->applyToPlainHandle(curl, URL { String::fromUTF8(m_url.legacyCStringPointer()) }, headers);
            curl_easy_setopt(curl, CURLOPT_HTTPPROXYTUNNEL, 1L);
        }
        auto freeHeaders = makeScopeExit([&] {
            curl_slist_free_all(headers);
            curl_slist_free_all(resolve);
        });
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

        auto result = curl_easy_perform(curl);
        if (result != CURLE_OK) {
            postClosed(curl_easy_strerror(result));
            return;
        }
        curl_socket_t socket = CURL_SOCKET_BAD;
        if (curl_easy_getinfo(curl, CURLINFO_ACTIVESOCKET, &socket) != CURLE_OK || socket == CURL_SOCKET_BAD) {
            postClosed("no socket");
            return;
        }
        post([](Client& client) {
            client.opened();
        });

        Vector<uint8_t> message;
        std::array<uint8_t, 16384> buffer;
        while (true) {
            Deque<UTF8CString> outgoing;
            {
                Locker locker { m_lock };
                if (m_stopping)
                    return;
                outgoing = std::exchange(m_outgoing, { });
            }
            for (auto& text : outgoing) {
                if (!sendText(curl, socket, text)) {
                    postClosed("send failed");
                    return;
                }
            }

            struct pollfd descriptors[2] = { { socket, POLLIN, 0 }, { m_wakeRead, POLLIN, 0 } };
            if (poll(descriptors, 2, -1) < 0 && errno != EINTR) {
                postClosed("poll failed");
                return;
            }
            if (descriptors[1].revents) {
                char drain[64];
                while (read(m_wakeRead, drain, sizeof(drain)) > 0) { }
            }
            if (!descriptors[0].revents)
                continue;

            // Read everything there is: TLS may hold more than the socket
            // showed.
            while (!stopping()) {
                size_t received = 0;
                const struct curl_ws_frame* frame = nullptr;
                result = curl_ws_recv(curl, buffer.data(), buffer.size(), &received, &frame);
                if (result == CURLE_AGAIN)
                    break;
                if (result != CURLE_OK || !frame) {
                    postClosed(result == CURLE_GOT_NOTHING ? "connection closed" : curl_easy_strerror(result));
                    return;
                }
                if (frame->flags & CURLWS_CLOSE) {
                    postClosed("closed by the push service");
                    return;
                }
                // libcurl answers pings itself.
                if (frame->flags & (CURLWS_PING | CURLWS_PONG))
                    continue;
                message.append(std::span { buffer }.first(received));
                if (message.size() > largestMessage) {
                    postClosed("message too large");
                    return;
                }
                if (frame->bytesleft || (frame->flags & CURLWS_CONT))
                    continue;
                post([text = String::fromUTF8(message.span())](Client& client) mutable {
                    client.received(WTF::move(text));
                });
                message.clear();
            }
        }
    }

    const UTF8CString m_url;
    // The session's network settings (#413), set before the thread starts.
    RefPtr<const WebCore::CurlNetworkSettingsHaiku> m_settings;
    UTF8CString m_caPath;
    Vector<uint8_t> m_caBlob;
    // Main thread only.
    Client m_client;
    bool m_cancelled { false };
    int m_wakeRead { -1 };
    int m_wakeWrite { -1 };
    Lock m_lock;
    Deque<UTF8CString> m_outgoing WTF_GUARDED_BY_LOCK(m_lock);
    bool m_stopping WTF_GUARDED_BY_LOCK(m_lock) { false };
};

void WebPushServiceHaiku::sessionCreated(NetworkProcess& networkProcess, PAL::SessionID sessionID, const String& directory)
{
    if (sessionID.isEphemeral() || directory.isEmpty())
        return;
    if (const char* setting = getenv("SUMMIT_WEB_PUSH"); setting && !strcmp(setting, "0"))
        return;
    // A libcurl built without WebSockets (stock Haiku's may be) cannot
    // reach the push service: subscribe() then fails at once.
    static bool hasWebSockets = [] {
        auto* info = curl_version_info(CURLVERSION_NOW);
        for (auto* protocol = info ? info->protocols : nullptr; protocol && *protocol; ++protocol) {
            if (!strcmp(*protocol, "wss"))
                return true;
        }
        return false;
    }();
    if (!hasWebSockets) {
        PUSH_TRACE("libcurl has no WebSocket support: no push messages");
        return;
    }
    Ref service = adoptRef(*new WebPushServiceHaiku(networkProcess, sessionID, FileSystem::pathByAppendingComponent(directory, "PushSubscriptions.db"_s)));
    services().set(sessionID, service.copyRef());
    service->openDatabase();
}

void WebPushServiceHaiku::sessionDestroyed(PAL::SessionID sessionID)
{
    if (RefPtr service = services().take(sessionID))
        service->shutdown();
}

RefPtr<WebPushServiceHaiku> WebPushServiceHaiku::forSession(PAL::SessionID sessionID)
{
    return services().get(sessionID);
}

WebPushServiceHaiku::WebPushServiceHaiku(NetworkProcess& networkProcess, PAL::SessionID sessionID, String&& databasePath)
    : m_networkProcess(networkProcess)
    , m_sessionID(sessionID)
    , m_databasePath(WTF::move(databasePath))
    , m_keepAliveTimer(RunLoop::mainSingleton(), "WebPushServiceHaiku::keepAliveTimer"_s, this, &WebPushServiceHaiku::keepAliveTimerFired)
    , m_reconnectTimer(RunLoop::mainSingleton(), "WebPushServiceHaiku::reconnectTimer"_s, this, &WebPushServiceHaiku::reconnectTimerFired)
    , m_requestTimer(RunLoop::mainSingleton(), "WebPushServiceHaiku::requestTimer"_s, this, &WebPushServiceHaiku::requestTimerFired)
{
}

WebPushServiceHaiku::~WebPushServiceHaiku()
{
    disconnect();
}

// The session ends: what waits is answered (while this is still alive, as
// the answers look it up), and nothing new starts.
void WebPushServiceHaiku::shutdown()
{
    disconnect();
    m_databaseFailed = true;
    m_database = nullptr;
    for (auto& waiter : std::exchange(m_databaseWaiters, { }))
        waiter(nullptr);
    auto pendingRegisters = std::exchange(m_pendingRegisters, { });
    for (auto& pending : pendingRegisters.values())
        pending.completion(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "The browsing session ended"_s }));
    m_pendingUnregisters.clear();
    m_requestTimer.stop();
}

void WebPushServiceHaiku::openDatabase()
{
    m_databaseOpening = true;
    PushDatabase::create(m_databasePath, [weakThis = WeakPtr { *this }](RefPtr<PushDatabase>&& database) mutable {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis)
            return;
        protectedThis->m_databaseOpening = false;
        if (!database) {
            PUSH_TRACE("cannot open %s", traceText(makeUTF8CString(protectedThis->m_databasePath)));
            protectedThis->m_databaseFailed = true;
            for (auto& waiter : std::exchange(protectedThis->m_databaseWaiters, { }))
                waiter(nullptr);
            return;
        }
        protectedThis->m_database = WTF::move(database);
        // The user agent identifier the service gave this store (its
        // "public token" in WebKit's terms).
        protect(protectedThis->m_database)->getPublicToken([weakThis = WTF::move(weakThis)](Vector<uint8_t>&& token) mutable {
            RefPtr protectedThis = weakThis.get();
            if (!protectedThis)
                return;
            protectedThis->m_uaid = String::fromUTF8(token.span());
            protect(protectedThis->m_database)->getTopics([weakThis = WTF::move(weakThis)](PushTopics&& topics) mutable {
                RefPtr protectedThis = weakThis.get();
                if (!protectedThis)
                    return;
                protectedThis->m_hasSubscriptions = !topics.enabledTopics.isEmpty() || !topics.ignoredTopics.isEmpty();
                PUSH_TRACE("store open: %zu subscriptions, uaid %s", topics.enabledTopics.size() + topics.ignoredTopics.size(), protectedThis->m_uaid.isEmpty() ? "(none)" : "known");
                RefPtr database = protectedThis->m_database;
                for (auto& waiter : std::exchange(protectedThis->m_databaseWaiters, { }))
                    waiter(database.get());
                protectedThis->connectIfNeeded();
            });
        });
    });
}

void WebPushServiceHaiku::withDatabase(Function<void(PushDatabase*)>&& function)
{
    if (m_databaseFailed) {
        function(nullptr);
        return;
    }
    if (m_database && !m_databaseOpening && m_databaseWaiters.isEmpty()) {
        function(m_database.get());
        return;
    }
    m_databaseWaiters.append(WTF::move(function));
}

// Subscribing and unsubscribing run one at a time, as in webpushd: a page
// that subscribes twice in a row gets the subscription the first call made.
void WebPushServiceHaiku::runSerially(Function<void(CompletionHandler<void()>&&)>&& operation)
{
    m_operations.append(WTF::move(operation));
    if (!m_operationRunning)
        runNextOperation();
}

void WebPushServiceHaiku::runNextOperation()
{
    if (m_operations.isEmpty()) {
        m_operationRunning = false;
        return;
    }
    m_operationRunning = true;
    auto operation = m_operations.takeFirst();
    operation([weakThis = WeakPtr { *this }] {
        if (RefPtr protectedThis = weakThis.get())
            protectedThis->runNextOperation();
    });
}

void WebPushServiceHaiku::subscribe(const URL& scope, Vector<uint8_t>&& applicationServerKey, CompletionHandler<void(SubscriptionResult&&)>&& completionHandler)
{
    runSerially([weakThis = WeakPtr { *this }, scope = scope.string(), applicationServerKey = WTF::move(applicationServerKey), completionHandler = WTF::move(completionHandler)](CompletionHandler<void()>&& done) mutable {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis) {
            completionHandler(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "The browsing session ended"_s }));
            return done();
        }
        auto finish = [completionHandler = WTF::move(completionHandler), done = WTF::move(done)](SubscriptionResult&& result) mutable {
            completionHandler(WTF::move(result));
            done();
        };
        protectedThis->withDatabase([weakThis = WTF::move(weakThis), scope = WTF::move(scope), applicationServerKey = WTF::move(applicationServerKey), finish = WTF::move(finish)](PushDatabase* database) mutable {
            if (!database) {
                finish(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "Push subscriptions cannot be stored"_s }));
                return;
            }
            database->getRecordBySubscriptionSetAndScope(subscriptionSet(), scope, [weakThis = WTF::move(weakThis), scope, applicationServerKey = WTF::move(applicationServerKey), finish = WTF::move(finish)](std::optional<PushRecord>&& existing) mutable {
                RefPtr protectedThis = weakThis.get();
                if (!protectedThis) {
                    finish(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "The browsing session ended"_s }));
                    return;
                }
                if (existing) {
                    if (existing->serverVAPIDPublicKey != applicationServerKey) {
                        finish(makeUnexpected(ExceptionData { ExceptionCode::InvalidStateError, "Provided applicationServerKey does not match the key in the existing subscription."_s }));
                        return;
                    }
                    finish(subscriptionData(WTF::move(*existing)));
                    return;
                }

                auto channelID = WTF::UUID::createVersion4().toString();
                protectedThis->registerChannel(channelID, applicationServerKey, [weakThis = WTF::move(weakThis), scope = WTF::move(scope), channelID, applicationServerKey, finish = WTF::move(finish)](std::expected<String, ExceptionData>&& endpoint) mutable {
                    RefPtr protectedThis = weakThis.get();
                    if (!protectedThis || !protectedThis->m_database) {
                        finish(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "The browsing session ended"_s }));
                        return;
                    }
                    if (!endpoint) {
                        finish(makeUnexpected(WTF::move(endpoint.error())));
                        return;
                    }

                    auto clientKeys = PushCrypto::ClientKeys::generate();
                    PushRecord record;
                    record.subscriptionSetIdentifier = subscriptionSet();
                    record.securityOrigin = SecurityOriginData::fromURL(URL { scope }).toString();
                    record.scope = scope;
                    record.endpoint = WTF::move(*endpoint);
                    record.topic = channelID;
                    record.serverVAPIDPublicKey = WTF::move(applicationServerKey);
                    record.clientPublicKey = WTF::move(clientKeys.clientP256DHKeyPair.publicKey);
                    record.clientPrivateKey = WTF::move(clientKeys.clientP256DHKeyPair.privateKey);
                    record.sharedAuthSecret = WTF::move(clientKeys.sharedAuthSecret);
                    protect(protectedThis->m_database)->insertRecord(record, [weakThis = WTF::move(weakThis), channelID, finish = WTF::move(finish)](std::optional<PushRecord>&& inserted) mutable {
                        RefPtr protectedThis = weakThis.get();
                        if (!inserted) {
                            if (protectedThis)
                                protectedThis->unregisterChannel(channelID);
                            finish(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "Push subscriptions cannot be stored"_s }));
                            return;
                        }
                        PUSH_TRACE("subscribed %s", traceText(makeUTF8CString(inserted->scope)));
                        if (protectedThis) {
                            protectedThis->m_hasSubscriptions = true;
                            protectedThis->connectIfNeeded();
                        }
                        finish(subscriptionData(WTF::move(*inserted)));
                    });
                });
            });
        });
    });
}

void WebPushServiceHaiku::unsubscribe(const URL& scope, std::optional<PushSubscriptionIdentifier> identifier, CompletionHandler<void(std::expected<bool, ExceptionData>&&)>&& completionHandler)
{
    runSerially([weakThis = WeakPtr { *this }, scope = scope.string(), identifier, completionHandler = WTF::move(completionHandler)](CompletionHandler<void()>&& done) mutable {
        auto finish = [completionHandler = WTF::move(completionHandler), done = WTF::move(done)](bool removed) mutable {
            completionHandler(removed);
            done();
        };
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis) {
            finish(false);
            return;
        }
        protectedThis->withDatabase([weakThis = WTF::move(weakThis), scope = WTF::move(scope), identifier, finish = WTF::move(finish)](PushDatabase* database) mutable {
            if (!database) {
                finish(false);
                return;
            }
            database->getRecordBySubscriptionSetAndScope(subscriptionSet(), scope, [weakThis = WTF::move(weakThis), identifier, finish = WTF::move(finish)](std::optional<PushRecord>&& record) mutable {
                RefPtr protectedThis = weakThis.get();
                if (!protectedThis || !protectedThis->m_database || !record || !record->identifier || (identifier && *identifier != *record->identifier)) {
                    finish(false);
                    return;
                }
                protect(protectedThis->m_database)->removeRecordByIdentifier(*record->identifier, [weakThis = WTF::move(weakThis), channelID = record->topic, finish = WTF::move(finish)](bool removed) mutable {
                    if (RefPtr protectedThis = weakThis.get(); protectedThis && removed) {
                        PUSH_TRACE("unsubscribed channel %s", traceText(makeUTF8CString(channelID)));
                        protectedThis->unregisterChannel(channelID);
                        protectedThis->subscriptionsChanged();
                    }
                    finish(removed);
                });
            });
        });
    });
}

void WebPushServiceHaiku::getSubscription(const URL& scope, CompletionHandler<void(std::expected<std::optional<PushSubscriptionData>, ExceptionData>&&)>&& completionHandler)
{
    withDatabase([scope = scope.string(), completionHandler = WTF::move(completionHandler)](PushDatabase* database) mutable {
        if (!database) {
            completionHandler(std::optional<PushSubscriptionData> { });
            return;
        }
        database->getRecordBySubscriptionSetAndScope(subscriptionSet(), scope, [completionHandler = WTF::move(completionHandler)](std::optional<PushRecord>&& record) mutable {
            if (!record) {
                completionHandler(std::optional<PushSubscriptionData> { });
                return;
            }
            completionHandler(std::optional<PushSubscriptionData> { subscriptionData(WTF::move(*record)) });
        });
    });
}

void WebPushServiceHaiku::removeSubscriptions(const std::optional<SecurityOriginData>& origin, CompletionHandler<void(unsigned)>&& completionHandler)
{
    withDatabase([weakThis = WeakPtr { *this }, origin = origin ? origin->toString() : String { }, completionHandler = WTF::move(completionHandler)](PushDatabase* database) mutable {
        if (!database) {
            completionHandler(0);
            return;
        }
        auto removed = [weakThis = WTF::move(weakThis), completionHandler = WTF::move(completionHandler)](Vector<RemovedPushRecord>&& records) mutable {
            if (RefPtr protectedThis = weakThis.get()) {
                for (auto& record : records)
                    protectedThis->unregisterChannel(record.topic);
                if (!records.isEmpty()) {
                    PUSH_TRACE("removed %zu subscriptions", records.size());
                    protectedThis->subscriptionsChanged();
                }
            }
            completionHandler(records.size());
        };
        if (origin.isNull())
            database->removeRecordsBySubscriptionSet(subscriptionSet(), WTF::move(removed));
        else
            database->removeRecordsBySubscriptionSetAndSecurityOrigin(subscriptionSet(), origin, WTF::move(removed));
    });
}

void WebPushServiceHaiku::getOrigins(CompletionHandler<void(Vector<SecurityOriginData>&&)>&& completionHandler)
{
    withDatabase([completionHandler = WTF::move(completionHandler)](PushDatabase* database) mutable {
        if (!database) {
            completionHandler({ });
            return;
        }
        database->getAllPushSubscriptionOrigins([completionHandler = WTF::move(completionHandler)](Vector<String>&& originStrings) mutable {
            Vector<SecurityOriginData> origins;
            for (auto& originString : originStrings) {
                auto origin = SecurityOriginData::fromURL(URL { originString });
                if (!origin.isNull() && !origin.isOpaque())
                    origins.append(WTF::move(origin));
            }
            completionHandler(WTF::move(origins));
        });
    });
}

void WebPushServiceHaiku::subscriptionsChanged()
{
    if (!m_database)
        return;
    m_database->getTopics([weakThis = WeakPtr { *this }](PushTopics&& topics) {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis)
            return;
        protectedThis->m_hasSubscriptions = !topics.enabledTopics.isEmpty() || !topics.ignoredTopics.isEmpty();
        if (protectedThis->needsConnection())
            protectedThis->connectIfNeeded();
        else
            protectedThis->disconnect();
    });
}

bool WebPushServiceHaiku::needsConnection() const
{
    return m_hasSubscriptions || !m_pendingRegisters.isEmpty() || !m_pendingUnregisters.isEmpty();
}

void WebPushServiceHaiku::connectIfNeeded()
{
    if (m_state != State::Closed || m_reconnectTimer.isActive() || !m_database || !needsConnection())
        return;
    connect();
}

void WebPushServiceHaiku::connect()
{
    m_reconnectTimer.stop();
    String url = defaultPushServiceURL;
    if (const char* setting = getenv("SUMMIT_PUSH_SERVICE"); setting && *setting)
        url = String::fromUTF8(setting);
    PUSH_TRACE("connecting to %s", traceText(makeUTF8CString(url)));
    m_state = State::Connecting;
    WeakPtr weakThis { *this };
    // Without the session's settings nothing connects (#413).
    RefPtr settings = m_networkProcess->networkSettingsHaiku(m_sessionID);
    if (!settings) {
        socketClosed("no network settings"_s);
        return;
    }
    m_socket = WebPushSocketHaiku::start(url, WTF::move(settings), {
        [weakThis] {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->socketOpened();
        },
        [weakThis](String&& text) {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->socketReceived(WTF::move(text));
        },
        [weakThis](String&& reason) {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->socketClosed(WTF::move(reason));
        }
    });
    if (!m_socket)
        socketClosed("cannot start a connection"_s);
}

void WebPushServiceHaiku::disconnect()
{
    if (RefPtr socket = std::exchange(m_socket, nullptr)) {
        PUSH_TRACE("disconnecting");
        socket->cancel();
    }
    m_state = State::Closed;
    m_awaitingKeepAliveAnswer = false;
    m_keepAliveTimer.stop();
    m_reconnectTimer.stop();
    for (auto& pending : m_pendingRegisters.values())
        pending.sent = false;
}

void WebPushServiceHaiku::socketOpened()
{
    PUSH_TRACE("connected");
    m_state = State::Greeting;
    auto hello = JSON::Object::create();
    hello->setString("messageType"_s, "hello"_s);
    hello->setString("uaid"_s, m_uaid);
    hello->setArray("channelIDs"_s, JSON::Array::create());
    hello->setBoolean("use_webpush"_s, true);
    send(WTF::move(hello));
}

void WebPushServiceHaiku::socketClosed(String&& reason)
{
    PUSH_TRACE("connection ended: %s", traceText(makeUTF8CString(reason)));
    disconnect();
    // A connection that lasted a minute worked: the next one starts at once.
    // One that ended sooner (the service may be refusing this client) counts
    // as failed, so that those wait 2, 4, 8 ... seconds, up to five minutes.
    if (m_readySince && MonotonicTime::now() - *m_readySince >= 1_min)
        m_failedConnections = 0;
    m_readySince = std::nullopt;
    if (!needsConnection())
        return;
    auto delay = std::min(Seconds(1u << std::min(m_failedConnections, 9u)), longestReconnectDelay);
    ++m_failedConnections;
    m_reconnectTimer.startOneShot(delay);
}

void WebPushServiceHaiku::reconnectTimerFired()
{
    connectIfNeeded();
}

void WebPushServiceHaiku::send(Ref<JSON::Object>&& message)
{
    if (RefPtr socket = m_socket)
        socket->send(makeUTF8CString(message->toJSONString()));
}

void WebPushServiceHaiku::socketReceived(String&& text)
{
    if (m_awaitingKeepAliveAnswer) {
        m_awaitingKeepAliveAnswer = false;
        m_keepAliveTimer.startOneShot(keepAliveInterval());
    }
    auto value = JSON::Value::parseJSON(text);
    RefPtr message = value ? value->asObject() : nullptr;
    if (!message)
        return;
    auto type = message->getString("messageType"_s);
    if (type == "hello"_s)
        receivedHello(*message);
    else if (type == "register"_s)
        receivedRegister(*message);
    else if (type == "unregister"_s)
        receivedUnregister(*message);
    else if (type == "notification"_s)
        receivedNotification(*message);
    // "{}" answers a keep-alive; broadcasts are for Firefox's own services.
}

void WebPushServiceHaiku::receivedHello(JSON::Object& message)
{
    if (m_state != State::Greeting)
        return;
    auto uaid = message.getString("uaid"_s);
    auto status = message.getInteger("status"_s).value_or(0);
    if (status != 200 || uaid.isEmpty()) {
        PUSH_TRACE("hello refused (status %d)", status);
        disconnect();
        socketClosed("hello refused"_s);
        return;
    }
    PUSH_TRACE("ready%s", uaid == m_uaid ? "" : " (new uaid)");
    if (uaid != m_uaid) {
        // A new identifier: the service forgot this store (unused for a long
        // time) or never knew it. Its subscriptions are gone there, so the
        // database drops them too; sites subscribe again on their next visit.
        bool hadIdentifier = !m_uaid.isEmpty();
        m_uaid = uaid;
        if (hadIdentifier)
            m_pendingUnregisters.clear();
        auto token = makeUTF8CString(uaid);
        protect(m_database)->updatePublicToken(byteCast<uint8_t>(token.span()), [weakThis = WeakPtr { *this }](PushDatabase::PublicTokenChanged changed) {
            RefPtr protectedThis = weakThis.get();
            if (protectedThis && changed == PushDatabase::PublicTokenChanged::Yes) {
                PUSH_TRACE("the push service forgot this store: subscriptions dropped");
                protectedThis->subscriptionsChanged();
            }
        });
    }
    m_state = State::Ready;
    m_readySince = MonotonicTime::now();
    m_keepAliveTimer.startOneShot(keepAliveInterval());
    sendPending();
}

void WebPushServiceHaiku::sendPending()
{
    if (m_state != State::Ready)
        return;
    for (auto& [channelID, pending] : m_pendingRegisters) {
        if (pending.sent)
            continue;
        pending.sent = true;
        auto request = JSON::Object::create();
        request->setString("messageType"_s, "register"_s);
        request->setString("channelID"_s, channelID);
        request->setString("key"_s, base64URLEncodeToString(pending.applicationServerKey.span()));
        send(WTF::move(request));
    }
    for (auto& channelID : m_pendingUnregisters) {
        auto request = JSON::Object::create();
        request->setString("messageType"_s, "unregister"_s);
        request->setString("channelID"_s, channelID);
        // 200: the user (or the site) unsubscribed.
        request->setInteger("code"_s, 200);
        send(WTF::move(request));
    }
}

void WebPushServiceHaiku::registerChannel(const String& channelID, const Vector<uint8_t>& applicationServerKey, CompletionHandler<void(std::expected<String, ExceptionData>&&)>&& completion)
{
    m_pendingRegisters.set(channelID, PendingRegister { applicationServerKey, WTF::move(completion), MonotonicTime::now() + registerTimeout, false });
    if (!m_requestTimer.isActive())
        m_requestTimer.startRepeating(1_s);
    // A page waits for this: try at once even while waiting to reconnect.
    if (m_state == State::Closed)
        connect();
    else
        sendPending();
}

void WebPushServiceHaiku::unregisterChannel(const String& channelID)
{
    m_pendingUnregisters.add(channelID);
    if (m_state == State::Ready) {
        auto request = JSON::Object::create();
        request->setString("messageType"_s, "unregister"_s);
        request->setString("channelID"_s, channelID);
        request->setInteger("code"_s, 200);
        send(WTF::move(request));
    } else
        connectIfNeeded();
}

void WebPushServiceHaiku::requestTimerFired()
{
    auto now = MonotonicTime::now();
    Vector<String> expired;
    for (auto& [channelID, pending] : m_pendingRegisters) {
        if (pending.deadline <= now)
            expired.append(channelID);
    }
    for (auto& channelID : expired) {
        PUSH_TRACE("register %s: no answer", traceText(makeUTF8CString(channelID)));
        auto pending = m_pendingRegisters.take(channelID);
        pending.completion(makeUnexpected(ExceptionData { ExceptionCode::AbortError, "The push service did not answer"_s }));
    }
    if (m_pendingRegisters.isEmpty())
        m_requestTimer.stop();
    if (!expired.isEmpty() && !needsConnection())
        disconnect();
}

void WebPushServiceHaiku::receivedRegister(JSON::Object& message)
{
    auto channelID = message.getString("channelID"_s);
    if (!m_pendingRegisters.contains(channelID))
        return;
    auto pending = m_pendingRegisters.take(channelID);
    auto status = message.getInteger("status"_s).value_or(0);
    auto endpoint = message.getString("pushEndpoint"_s);
    PUSH_TRACE("register %s: status %d", traceText(makeUTF8CString(channelID)), status);
    if (status != 200 || !URL { endpoint }.protocolIs("https"_s)) {
        pending.completion(makeUnexpected(ExceptionData { ExceptionCode::AbortError, makeString("The push service refused the subscription (status "_s, status, ')') }));
        return;
    }
    pending.completion(WTF::move(endpoint));
}

void WebPushServiceHaiku::receivedUnregister(JSON::Object& message)
{
    auto channelID = message.getString("channelID"_s);
    if (!m_pendingUnregisters.remove(channelID))
        return;
    PUSH_TRACE("unregister %s: status %d", traceText(makeUTF8CString(channelID)), message.getInteger("status"_s).value_or(0));
    if (!needsConnection())
        disconnect();
}

void WebPushServiceHaiku::acknowledge(const String& channelID, const String& version, int code)
{
    auto update = JSON::Object::create();
    update->setString("channelID"_s, channelID);
    update->setString("version"_s, version);
    // 100 delivered, 101 could not be decrypted, 102 another failure.
    update->setInteger("code"_s, code);
    auto updates = JSON::Array::create();
    updates->pushObject(WTF::move(update));
    auto ack = JSON::Object::create();
    ack->setString("messageType"_s, "ack"_s);
    ack->setArray("updates"_s, WTF::move(updates));
    send(WTF::move(ack));
}

void WebPushServiceHaiku::receivedNotification(JSON::Object& message)
{
    auto channelID = message.getString("channelID"_s);
    auto version = message.getString("version"_s);
    if (channelID.isEmpty() || version.isEmpty() || !m_database)
        return;
    auto data = message.getString("data"_s);
    RefPtr headers = message.getObject("headers"_s);
    String encoding, cryptoKey, encryption;
    if (headers) {
        encoding = headers->getString("encoding"_s);
        cryptoKey = headers->getString("crypto_key"_s);
        encryption = headers->getString("encryption"_s);
    }

    m_database->getRecordByTopic(channelID, [weakThis = WeakPtr { *this }, channelID, version, data = WTF::move(data), encoding = WTF::move(encoding), cryptoKey = WTF::move(cryptoKey), encryption = WTF::move(encryption)](std::optional<PushRecord>&& record) mutable {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis)
            return;
        if (!record) {
            // Left over from a subscription removed while the service could
            // not be told: tell it now.
            PUSH_TRACE("message for unknown channel %s", traceText(makeUTF8CString(channelID)));
            protectedThis->acknowledge(channelID, version, 102);
            protectedThis->unregisterChannel(channelID);
            return;
        }

        std::optional<Vector<uint8_t>> payload;
        if (!data.isEmpty()) {
            PushCrypto::ClientKeys clientKeys {
                { WTF::move(record->clientPublicKey), WTF::move(record->clientPrivateKey) },
                WTF::move(record->sharedAuthSecret)
            };
            auto encrypted = base64URLDecode(data);
            if (encrypted && equalIgnoringASCIICase(encoding, "aes128gcm"_s))
                payload = PushCrypto::decryptAES128GCMPayload(clientKeys, *encrypted);
            else if (encrypted && equalIgnoringASCIICase(encoding, "aesgcm"_s)) {
                // The draft encoding older senders still use: the sender's
                // key and the salt come in headers.
                auto serverPublicKey = base64URLDecode(headerParameter(cryptoKey, "dh"_s));
                auto salt = base64URLDecode(headerParameter(encryption, "salt"_s));
                if (serverPublicKey && salt)
                    payload = PushCrypto::decryptAESGCMPayload(clientKeys, *serverPublicKey, *salt, *encrypted);
            }
            if (!payload) {
                PUSH_TRACE("message for %s (%s) cannot be decrypted", traceText(makeUTF8CString(record->scope)), traceText(makeUTF8CString(encoding)));
                protectedThis->acknowledge(channelID, version, 101);
                return;
            }
        }
        PUSH_TRACE("message for %s: %zu bytes", traceText(makeUTF8CString(record->scope)), payload ? payload->size() : 0);
        protectedThis->acknowledge(channelID, version, 100);
        protectedThis->deliver(record->scope, WTF::move(payload));
    });
}

void WebPushServiceHaiku::deliver(const String& scope, std::optional<Vector<uint8_t>>&& payload)
{
    CheckedPtr session = m_networkProcess->networkSession(m_sessionID);
    if (!session)
        return;
    // The service worker's push event; it starts the worker (in a web process
    // of its own when no page of the site is open).
    protect(session->ensureSWServer())->processPushMessage(WTF::move(payload), std::nullopt, URL { scope }, [scope](bool handled, std::optional<NotificationPayload>&&) {
        PUSH_TRACE("push event for %s %s", traceText(makeUTF8CString(scope)), handled ? "handled" : "not handled");
    });
}

void WebPushServiceHaiku::keepAliveTimerFired()
{
    if (m_state != State::Ready)
        return;
    if (m_awaitingKeepAliveAnswer) {
        // Silence: the connection is gone without a word. Start a new one.
        PUSH_TRACE("no answer to the keep-alive: reconnecting");
        disconnect();
        m_readySince = std::nullopt;
        m_failedConnections = 0;
        connectIfNeeded();
        return;
    }
    m_awaitingKeepAliveAnswer = true;
    if (RefPtr socket = m_socket)
        socket->send(makeUTF8CString(String { "{}"_s }));
    m_keepAliveTimer.startOneShot(keepAliveAnswerTimeout);
}

} // namespace WebKit
