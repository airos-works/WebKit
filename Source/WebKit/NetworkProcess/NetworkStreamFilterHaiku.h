/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include <WebCore/ProcessIdentifier.h>
#include <WebCore/SharedBuffer.h>
#include <wtf/Ref.h>
#include <wtf/Deque.h>
#include <wtf/Function.h>
#include <wtf/Vector.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/text/WTFString.h>

namespace WebCore {
class FragmentedSharedBuffer;
class SharedBuffer;
}

namespace WebKit {

class NetworkProcess;

// Firefox's webRequest.filterResponseData() (#383). A response body passes
// through the extensions' StreamFilter objects before the page's WebProcess
// gets it: the network process holds the body per request and exchanges
// chunks with each extension's WebProcess directly (NetworkProcessConnection's
// StreamFilterEventHaiku, NetworkConnectionToWebProcess' StreamFilter*Haiku).
// Several filters form a chain in the order they were attached: what one
// writes is the next one's input, the last one's goes to the page.
//
// Each filter has a window of 1 MiB of data delivered but not yet handled by
// its ondata listeners (the WebProcess acknowledges each chunk after
// dispatching it); the rest waits here, as everything does while the filter is
// suspended. close() ends the page's response with what was written (the rest
// of the body is dropped); disconnect() passes the rest through unfiltered; a
// filter whose WebProcess goes away is disconnected.
enum class StreamFilterEventHaiku : uint8_t { Start, Data, Stop, Error };
enum class StreamFilterCommandHaiku : uint8_t { Close, Disconnect, Suspend, Resume };

// Owned by its NetworkResourceLoader; NetworkProcess finds it through the
// loader (registerStreamFilterHaiku keeps the load's identifier).
class NetworkStreamFilterChainHaiku {
    WTF_MAKE_TZONE_ALLOCATED(NetworkStreamFilterChainHaiku);
public:
    struct Client {
        // Body bytes for the page, in order.
        Function<void(const WebCore::FragmentedSharedBuffer&)> deliver;
        // The page's body is complete (called once, possibly before the
        // network finished when a filter closed early).
        Function<void()> finish;
    };

    NetworkStreamFilterChainHaiku(NetworkProcess&, uint64_t resourceLoadIdentifier, Client&&);
    ~NetworkStreamFilterChainHaiku();

    void addFilter(WebCore::ProcessIdentifier, uint64_t filterID);
    bool isEmpty() const { return m_stages.isEmpty(); }

    // From the network.
    void receive(const WebCore::FragmentedSharedBuffer&);
    void networkFinished();
    void networkFailed(const String& error);
    bool networkHasFinished() const { return m_networkFinished; }
    bool isComplete() const { return m_complete; }

    // From an extension's WebProcess (already checked to own the filter).
    void write(WebCore::ProcessIdentifier, uint64_t filterID, Ref<WebCore::SharedBuffer>&&);
    void command(WebCore::ProcessIdentifier, uint64_t filterID, StreamFilterCommandHaiku);
    void acknowledge(WebCore::ProcessIdentifier, uint64_t filterID, uint64_t bytes);
    void processDidClose(WebCore::ProcessIdentifier);

private:
    enum class State : uint8_t { Active, Closed, Disconnected };
    struct Stage {
        WebCore::ProcessIdentifier process;
        uint64_t filterID { 0 };
        State state { State::Active };
        bool suspended { false };
        bool started { false };
        bool upstreamFinished { false };
        bool stopSent { false };
        Deque<Ref<WebCore::SharedBuffer>> pending;
        uint64_t inFlight { 0 };
    };

    std::optional<size_t> stageIndex(WebCore::ProcessIdentifier, uint64_t filterID) const;
    void push(size_t index, const WebCore::FragmentedSharedBuffer&);
    void finishInput(size_t index);
    void pump(size_t index);
    void close(size_t index);
    void disconnect(size_t index);
    void sendEvent(const Stage&, StreamFilterEventHaiku, const WebCore::SharedBuffer* = nullptr, const String& error = { });

    const Ref<NetworkProcess> m_networkProcess;
    const uint64_t m_resourceLoadIdentifier;
    Client m_client;
    Vector<Stage> m_stages;
    bool m_networkFinished { false };
    bool m_complete { false };
};

} // namespace WebKit

#endif
