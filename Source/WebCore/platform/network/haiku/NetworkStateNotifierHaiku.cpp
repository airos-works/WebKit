/*
 * Copyright (C) 2008 Apple Inc. All Rights Reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "NetworkStateNotifier.h"

#include <Looper.h>
#include <Messenger.h>
#include <NetworkNotifications.h>
#include <arpa/inet.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <wtf/Lock.h>
#include <wtf/MainThread.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/Vector.h>
#include <wtf/text/StringView.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

// When the network was last seen to go away (0 while it is there), in
// MonotonicTime seconds. The network process's curl thread reads it to give
// up on transfers that have been quiet since then (CurlRequest.cpp): Haiku's
// TCP sends no keepalives, so a connection whose network went away never
// fails by itself.
std::atomic<double> networkLostAtHaiku { 0 };

// When the local addresses last changed (0: not since the first look), in
// MonotonicTime seconds: a VPN came up or went down, or another network took
// over. CurlRequest.cpp reuses no connection and no DNS answer from before
// then (#333): they may go out the old way (a VPN's tunnel now carries the
// default route, and the system's name servers changed with it) or nowhere.
std::atomic<double> networkChangedAtHaiku { 0 };

// SUMMIT_NETWORK_IGNORE_INTERFACES_FILE: a file naming interfaces (as
// ifconfig shows them, separated by commas or lines) to leave out, as if
// they were not there, read at every check. For testing on a machine
// reached over its only network: name its interfaces in the file, then make
// the stack announce a change (ifconfig loop metric 0).
static Vector<String> ignoredInterfaces()
{
    static const char* path = std::getenv("SUMMIT_NETWORK_IGNORE_INTERFACES_FILE");
    FILE* file = path ? std::fopen(path, "r") : nullptr;
    if (!file)
        return { };
    char text[1024];
    size_t length = std::fread(text, 1, sizeof(text) - 1, file);
    std::fclose(file);
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == '\n' || text[i] == '\r')
            text[i] = ',';
    }
    Vector<String> names;
    for (auto name : StringView(std::span { reinterpret_cast<const Latin1Character*>(text), length }).split(',')) {
        name = name.trim(isASCIIWhitespace<char16_t>);
        if (!name.isEmpty())
            names.append(name.toString());
    }
    return names;
}

// An address the interface only has without a network: none, or the
// self-assigned IPv4 (169.254/16) and IPv6 link-local ones.
static bool isUsableAddress(const sockaddr& address)
{
    if (address.sa_family == AF_INET) {
        auto value = ntohl(reinterpret_cast<const sockaddr_in&>(address).sin_addr.s_addr);
        return value != INADDR_ANY && (value >> 16) != 0xa9fe && (value >> 24) != 127;
    }
    if (address.sa_family == AF_INET6) {
        auto& value = reinterpret_cast<const sockaddr_in6&>(address).sin6_addr;
        return !IN6_IS_ADDR_UNSPECIFIED(&value) && !IN6_IS_ADDR_LOOPBACK(&value) && !IN6_IS_ADDR_LINKLOCAL(&value);
    }
    return false;
}

// Online: an interface other than loopback is up, has a link (IFF_LINK: a
// cable, or a joined wireless network) and an address. Collects those
// addresses; false when the interfaces cannot be read.
static bool readLocalAddressesHaiku(Vector<String>& addresses)
{
    struct ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) || !interfaces)
        return false;
    auto ignored = ignoredInterfaces();
    for (auto* entry = interfaces; entry; entry = entry->ifa_next) {
        if (!entry->ifa_addr || !entry->ifa_name || (entry->ifa_flags & IFF_LOOPBACK)
            || (entry->ifa_flags & (IFF_UP | IFF_LINK)) != (IFF_UP | IFF_LINK))
            continue;
        if (!isUsableAddress(*entry->ifa_addr) || ignored.contains(String::fromLatin1(entry->ifa_name)))
            continue;
        char text[INET6_ADDRSTRLEN] = { };
        if (entry->ifa_addr->sa_family == AF_INET)
            inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(entry->ifa_addr)->sin_addr, text, sizeof(text));
        else
            inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(entry->ifa_addr)->sin6_addr, text, sizeof(text));
        auto address = String::fromLatin1(text);
        if (!address.isEmpty() && !addresses.contains(address))
            addresses.append(WTF::move(address));
    }
    freeifaddrs(interfaces);
    return true;
}

// Shuts down the connections from these addresses (CurlContext.cpp).
void closeConnectionsFromHaiku(const Vector<String>&);

// The local addresses last seen, and those seen before that have gone since
// (until they come back). A connection from a gone one is dead, though
// Haiku's TCP never says so: when a VPN disconnects, or a network is left
// for another one. CurlRequest.cpp asks, to send a request that failed on
// one again.
static Lock localAddressesLockHaiku;
static Vector<String>& localAddressesHaiku() WTF_REQUIRES_LOCK(localAddressesLockHaiku)
{
    static NeverDestroyed<Vector<String>> addresses;
    return addresses;
}
static Vector<String>& goneLocalAddressesHaiku() WTF_REQUIRES_LOCK(localAddressesLockHaiku)
{
    static NeverDestroyed<Vector<String>> addresses;
    return addresses;
}

bool isGoneLocalAddressHaiku(const String& address)
{
    Locker locker { localAddressesLockHaiku };
    return goneLocalAddressesHaiku().contains(address);
}

static void noteLocalAddressesHaiku(Vector<String>&& addresses)
{
    Vector<String> gone;
    bool added = false;
    {
        Locker locker { localAddressesLockHaiku };
        static bool known = false;
        for (auto& address : localAddressesHaiku()) {
            if (!addresses.contains(address))
                gone.append(address);
        }
        for (auto& address : addresses) {
            if (!localAddressesHaiku().contains(address))
                added = true;
        }
        if (known && (added || !gone.isEmpty())) {
            networkChangedAtHaiku = MonotonicTime::now().secondsSinceEpoch().seconds();
            std::fprintf(stderr, "Summit net: the local addresses changed; connections and DNS answers from before are not reused\n");
        }
        known = true;
        auto& goneBefore = goneLocalAddressesHaiku();
        goneBefore.removeAllMatching([&](auto& address) { return addresses.contains(address); });
        for (auto& address : gone) {
            if (!goneBefore.contains(address))
                goneBefore.append(address);
        }
        localAddressesHaiku() = WTF::move(addresses);
    }
    if (gone.isEmpty())
        return;
    for (auto& address : gone)
        std::fprintf(stderr, "Summit net: the local address %s went away\n", makeUTF8CString(address).legacyCStringPointer());
    closeConnectionsFromHaiku(gone);
}

void NetworkStateNotifier::updateStateWithoutNotifying()
{
    bool wasOnLine = m_isOnLine.value_or(true);
    Vector<String> addresses;
    bool known = readLocalAddressesHaiku(addresses);
    m_isOnLine = !known || !addresses.isEmpty(); // Unknown: do not stop pages that might work.
    if (wasOnLine && !*m_isOnLine)
        networkLostAtHaiku = MonotonicTime::now().secondsSinceEpoch().seconds();
    else if (*m_isOnLine)
        networkLostAtHaiku = 0;
    if (wasOnLine != *m_isOnLine)
        std::fprintf(stderr, "Summit: the network is %s\n", *m_isOnLine ? "back" : "gone");
    if (known)
        noteLocalAddressesHaiku(WTF::move(addresses));
}

// The network stack's notifications (start_watching_network) arrive at this
// looper. libbnetapi has the function; the engine does not link it, so it is
// looked up when the first page asks.
class NetworkWatcherHaiku final : public BLooper {
public:
    explicit NetworkWatcherHaiku(Function<void()>&& changed)
        : BLooper("network state", B_LOW_PRIORITY)
        , m_changed(WTF::move(changed))
    {
    }

    void MessageReceived(BMessage* message) final
    {
        if (message->what == B_NETWORK_MONITOR) {
            m_changed();
            return;
        }
        BLooper::MessageReceived(message);
    }

private:
    Function<void()> m_changed;
};

void NetworkStateNotifier::startObserving()
{
    // Interfaces come and go in bursts (link, then an address from DHCP);
    // updateStateSoon() reads them once things have settled.
    auto* watcher = new NetworkWatcherHaiku([] {
        callOnMainThread([] {
            singleton().updateStateSoon();
        });
    });
    watcher->Run();

    using StartWatching = status_t (*)(uint32, const BMessenger&);
    StartWatching startWatching = nullptr;
    if (void* library = dlopen("libbnetapi.so", RTLD_LAZY | RTLD_LOCAL))
        startWatching = reinterpret_cast<StartWatching>(dlsym(library, "_Z22start_watching_networkjRK10BMessenger"));
    status_t status = startWatching
        ? startWatching(B_WATCH_NETWORK_INTERFACE_CHANGES | B_WATCH_NETWORK_LINK_CHANGES | B_WATCH_NETWORK_WLAN_CHANGES, BMessenger(watcher))
        : B_NOT_SUPPORTED;
    if (status == B_OK)
        return;

    // Without notifications, look every five seconds.
    std::fprintf(stderr, "Summit: cannot watch the network (%s); checking it every 5 s\n", std::strerror(status));
    watcher->PostMessage(B_QUIT_REQUESTED);
    auto* timer = new RunLoop::Timer(Ref { RunLoop::mainSingleton() }, "NetworkStateNotifier poll"_s, [] {
        singleton().updateState();
    });
    timer->startRepeating(5_s);
}

} // namespace WebCore
