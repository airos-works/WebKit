/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "MDNSResponderSummit.h"

#if ENABLE(WEB_RTC) && USE(SUMMIT) && OS(ANDROID)

#include "Logging.h"
#include <arpa/inet.h>
#include <glib-unix.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wtf/HashMap.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/Vector.h>
#include <wtf/text/CString.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/text/WTFString.h>

// The app (wpeview's service library) gives the engine a function that holds
// or releases Android's Wi-Fi multicast lock: without it, many Wi-Fi drivers
// drop the multicast questions this responder answers.
using SummitMulticastHandler = void (*)(bool wanted);
static SummitMulticastHandler s_multicastHandler;

extern "C" __attribute__((visibility("default"))) void webkit_summit_set_multicast_handler(SummitMulticastHandler handler)
{
    s_multicastHandler = handler;
}

namespace WebKit::MDNSResponderSummit {

static constexpr uint16_t mdnsPort = 5353;
static constexpr const char* mdnsGroup = "224.0.0.251";
static constexpr uint32_t answerTTL = 120;
// RFC 6762 6.7: answers to legacy unicast questions have a short TTL.
static constexpr uint32_t legacyUnicastTTL = 10;
static constexpr uint16_t typeA = 1;
static constexpr uint16_t typeAny = 255;
static constexpr uint16_t classIN = 1;
static constexpr uint16_t classCacheFlush = 0x8000;
static constexpr uint16_t questionUnicast = 0x8000;
static constexpr uint16_t flagResponse = 0x8000;
static constexpr uint16_t flagAuthoritative = 0x0400;
static constexpr uint16_t opcodeMask = 0x7800;
static constexpr Seconds questionInterval = 1_s;
static constexpr unsigned questionsPerResolve = 3;

struct PendingResolve {
    unsigned generation { 0 };
    unsigned questionsSent { 0 };
    Vector<CompletionHandler<void(std::optional<in_addr>)>> handlers;
};

class Responder {
public:
    bool registerName(const String&, const in_addr&);
    void unregisterName(const String&);
    std::optional<in_addr> registeredAddress(const String&) const;
    void resolve(const String&, CompletionHandler<void(std::optional<in_addr>)>&&);

private:
    bool open();
    void closeIfIdle();
    void joinGroups();
    void receive();
    void handleQuestions(std::span<const uint8_t>, uint16_t identifier, uint16_t questionCount, const sockaddr_in& from);
    void handleAnswers(std::span<const uint8_t>, uint16_t questionCount, uint16_t recordCount);
    void sendMulticast(const Vector<uint8_t>&);
    void sendTo(const Vector<uint8_t>&, const sockaddr_in&);
    void announce(const UTF8CString& name, const in_addr&, uint32_t ttl);
    void ask(const String& name);
    void finishResolve(const String& name, std::optional<in_addr>);
    void sendQuestion(const String& name, unsigned generation);

    HashMap<String, in_addr> m_names;
    HashMap<String, PendingResolve> m_resolves;
    unsigned m_nextGeneration { 1 };
    int m_socket { -1 };
    bool m_boundToMDNSPort { false };
    guint m_source { 0 };
};

static Responder& responder()
{
    static NeverDestroyed<Responder> responder;
    return responder.get();
}

// DNS names are compared without case (RFC 6762 16).
static String key(const String& name)
{
    auto lowercase = name.convertToASCIILowercase();
    if (lowercase.endsWith('.'))
        return lowercase.left(lowercase.length() - 1);
    return lowercase;
}

static void append16(Vector<uint8_t>& packet, uint16_t value)
{
    packet.append(value >> 8);
    packet.append(value & 0xff);
}

static void append32(Vector<uint8_t>& packet, uint32_t value)
{
    append16(packet, value >> 16);
    append16(packet, value & 0xffff);
}

static bool appendName(Vector<uint8_t>& packet, const UTF8CString& name)
{
    auto bytes = byteCast<uint8_t>(name.span());
    size_t start = 0;
    while (start < bytes.size()) {
        size_t end = start;
        while (end < bytes.size() && bytes[end] != '.')
            ++end;
        size_t length = end - start;
        if (!length || length > 63)
            return false;
        packet.append(static_cast<uint8_t>(length));
        packet.append(bytes.subspan(start, length));
        start = end + 1;
    }
    packet.append(0);
    return true;
}

// A name at offset, following compression pointers (RFC 1035 4.1.4);
// offset moves past the name where it is in the packet.
static std::optional<String> readName(std::span<const uint8_t> packet, size_t& offset)
{
    StringBuilder name;
    size_t position = offset;
    bool jumped = false;
    for (unsigned steps = 0; steps < 128; ++steps) {
        if (position >= packet.size())
            return std::nullopt;
        uint8_t length = packet[position];
        if (!length) {
            if (!jumped)
                offset = position + 1;
            return key(name.toString());
        }
        if ((length & 0xc0) == 0xc0) {
            if (position + 1 >= packet.size())
                return std::nullopt;
            size_t target = ((length & 0x3f) << 8) | packet[position + 1];
            if (!jumped)
                offset = position + 2;
            jumped = true;
            position = target;
            continue;
        }
        if (length & 0xc0 || position + 1 + length > packet.size())
            return std::nullopt;
        if (!name.isEmpty())
            name.append('.');
        name.append(String(packet.subspan(position + 1, length)));
        position += 1 + length;
    }
    return std::nullopt;
}

static std::optional<uint16_t> read16(std::span<const uint8_t> packet, size_t& offset)
{
    if (offset + 2 > packet.size())
        return std::nullopt;
    uint16_t value = (packet[offset] << 8) | packet[offset + 1];
    offset += 2;
    return value;
}

static Vector<in_addr> multicastInterfaces()
{
    Vector<in_addr> interfaces;
    struct ifaddrs* list = nullptr;
    if (getifaddrs(&list))
        return interfaces;
    for (auto* entry = list; entry; entry = entry->ifa_next) {
        if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET)
            continue;
        if (!(entry->ifa_flags & IFF_UP) || !(entry->ifa_flags & IFF_MULTICAST) || entry->ifa_flags & IFF_LOOPBACK)
            continue;
        interfaces.append(reinterpret_cast<const sockaddr_in*>(entry->ifa_addr)->sin_addr);
    }
    freeifaddrs(list);
    return interfaces;
}

bool Responder::open()
{
    if (m_socket >= 0) {
        // The device may have joined another network since.
        joinGroups();
        return true;
    }

    m_socket = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (m_socket < 0) {
        RELEASE_LOG_ERROR(Network, "MDNSResponderSummit: no socket: %s", strerror(errno));
        return false;
    }
    int one = 1;
    setsockopt(m_socket, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(m_socket, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));

    sockaddr_in address { };
    address.sin_family = AF_INET;
    address.sin_port = htons(mdnsPort);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    m_boundToMDNSPort = !bind(m_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    if (!m_boundToMDNSPort) {
        // Another responder holds the port without sharing it: questions
        // then go out as legacy unicast ones (RFC 6762 6.7), whose answers
        // come to this socket's own port, but no names can be answered.
        RELEASE_LOG_ERROR(Network, "MDNSResponderSummit: cannot bind port 5353: %s", strerror(errno));
        address.sin_port = 0;
        if (bind(m_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address))) {
            ::close(m_socket);
            m_socket = -1;
            return false;
        }
    }

    unsigned char ttl = 255;
    setsockopt(m_socket, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    unsigned char loop = 1;
    setsockopt(m_socket, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
    joinGroups();

    m_source = g_unix_fd_add(m_socket, G_IO_IN, [](int, GIOCondition, gpointer) -> gboolean {
        responder().receive();
        return G_SOURCE_CONTINUE;
    }, nullptr);

    if (s_multicastHandler)
        s_multicastHandler(true);
    return true;
}

void Responder::joinGroups()
{
    if (!m_boundToMDNSPort)
        return;
    for (auto& interfaceAddress : multicastInterfaces()) {
        ip_mreq membership { };
        inet_pton(AF_INET, mdnsGroup, &membership.imr_multiaddr);
        membership.imr_interface = interfaceAddress;
        // EADDRINUSE: joined already.
        setsockopt(m_socket, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership));
    }
}

void Responder::closeIfIdle()
{
    if (m_socket < 0 || !m_names.isEmpty() || !m_resolves.isEmpty())
        return;
    if (m_source)
        g_source_remove(m_source);
    m_source = 0;
    ::close(m_socket);
    m_socket = -1;
    if (s_multicastHandler)
        s_multicastHandler(false);
}

void Responder::sendTo(const Vector<uint8_t>& packet, const sockaddr_in& destination)
{
    sendto(m_socket, packet.span().data(), packet.size(), 0, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
}

void Responder::sendMulticast(const Vector<uint8_t>& packet)
{
    sockaddr_in destination { };
    destination.sin_family = AF_INET;
    destination.sin_port = htons(mdnsPort);
    inet_pton(AF_INET, mdnsGroup, &destination.sin_addr);
    // On every network: a peer may be on any of them.
    auto interfaces = multicastInterfaces();
    if (interfaces.isEmpty()) {
        sendTo(packet, destination);
        return;
    }
    for (auto& interfaceAddress : interfaces) {
        setsockopt(m_socket, IPPROTO_IP, IP_MULTICAST_IF, &interfaceAddress, sizeof(interfaceAddress));
        sendTo(packet, destination);
    }
}

static Vector<uint8_t> responseHeader(uint16_t identifier, uint16_t questions, uint16_t answers)
{
    Vector<uint8_t> packet;
    append16(packet, identifier);
    append16(packet, flagResponse | flagAuthoritative);
    append16(packet, questions);
    append16(packet, answers);
    append16(packet, 0);
    append16(packet, 0);
    return packet;
}

static void appendAnswer(Vector<uint8_t>& packet, const UTF8CString& name, const in_addr& address, uint16_t recordClass, uint32_t ttl)
{
    appendName(packet, name);
    append16(packet, typeA);
    append16(packet, recordClass);
    append32(packet, ttl);
    append16(packet, 4);
    packet.append(std::span { reinterpret_cast<const uint8_t*>(&address.s_addr), 4 });
}

void Responder::announce(const UTF8CString& name, const in_addr& address, uint32_t ttl)
{
    if (!m_boundToMDNSPort)
        return;
    auto packet = responseHeader(0, 0, 1);
    appendAnswer(packet, name, address, classIN | classCacheFlush, ttl);
    sendMulticast(packet);
}

bool Responder::registerName(const String& name, const in_addr& address)
{
    if (!open())
        return false;
    auto nameKey = key(name);
    m_names.set(nameKey, address);
    // RFC 6762 8.3: announced twice, a second apart. The names are random
    // UUIDs, so they are not probed for first.
    auto utf8 = makeUTF8CString(nameKey);
    announce(utf8, address, answerTTL);
    RunLoop::mainSingleton().dispatchAfter(1_s, [nameKey = WTF::move(nameKey), utf8] {
        auto& self = responder();
        auto iterator = self.m_names.find(nameKey);
        if (iterator != self.m_names.end())
            self.announce(utf8, iterator->value, answerTTL);
    });
    return m_boundToMDNSPort;
}

void Responder::unregisterName(const String& name)
{
    auto address = m_names.takeOptional(key(name));
    if (!address)
        return;
    // RFC 6762 10.1: a goodbye, so that peers forget the address at once.
    announce(makeUTF8CString(key(name)), *address, 0);
    closeIfIdle();
}

std::optional<in_addr> Responder::registeredAddress(const String& name) const
{
    auto iterator = m_names.find(key(name));
    if (iterator == m_names.end())
        return std::nullopt;
    return iterator->value;
}

void Responder::ask(const String& name)
{
    Vector<uint8_t> packet;
    append16(packet, 0);
    append16(packet, 0);
    append16(packet, 1);
    append16(packet, 0);
    append16(packet, 0);
    append16(packet, 0);
    if (!appendName(packet, makeUTF8CString(name)))
        return;
    append16(packet, typeA);
    // The first question asks for a unicast answer (RFC 6762 5.4).
    auto iterator = m_resolves.find(name);
    bool first = iterator != m_resolves.end() && !iterator->value.questionsSent;
    append16(packet, classIN | (first && m_boundToMDNSPort ? questionUnicast : 0));
    sendMulticast(packet);
}

void Responder::resolve(const String& name, CompletionHandler<void(std::optional<in_addr>)>&& completionHandler)
{
    auto nameKey = key(name);
    if (auto address = registeredAddress(nameKey))
        return completionHandler(address);
    if (!nameKey.endsWith(".local"_s) || !open())
        return completionHandler(std::nullopt);

    auto result = m_resolves.add(nameKey, PendingResolve { });
    result.iterator->value.handlers.append(WTF::move(completionHandler));
    if (!result.isNewEntry)
        return;

    auto generation = m_nextGeneration++;
    result.iterator->value.generation = generation;
    sendQuestion(nameKey, generation);
}

void Responder::sendQuestion(const String& name, unsigned generation)
{
    auto iterator = m_resolves.find(name);
    if (iterator == m_resolves.end() || iterator->value.generation != generation)
        return;
    if (iterator->value.questionsSent == questionsPerResolve) {
        finishResolve(name, std::nullopt);
        return;
    }
    ask(name);
    ++iterator->value.questionsSent;
    RunLoop::mainSingleton().dispatchAfter(questionInterval, [name, generation] {
        responder().sendQuestion(name, generation);
    });
}

void Responder::finishResolve(const String& name, std::optional<in_addr> address)
{
    auto pending = m_resolves.take(name);
    for (auto& handler : pending.handlers)
        handler(address);
    closeIfIdle();
}

void Responder::receive()
{
    for (;;) {
        std::array<uint8_t, 9000> buffer;
        sockaddr_in from { };
        socklen_t fromLength = sizeof(from);
        auto received = recvfrom(m_socket, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&from), &fromLength);
        if (received < 12)
            return;
        std::span<const uint8_t> packet { buffer.data(), static_cast<size_t>(received) };
        uint16_t identifier = (packet[0] << 8) | packet[1];
        uint16_t flags = (packet[2] << 8) | packet[3];
        uint16_t questions = (packet[4] << 8) | packet[5];
        uint16_t records = ((packet[6] << 8) | packet[7]) + ((packet[8] << 8) | packet[9]) + ((packet[10] << 8) | packet[11]);
        if (flags & opcodeMask)
            continue;
        if (flags & flagResponse)
            handleAnswers(packet, questions, records);
        else if (!m_names.isEmpty())
            handleQuestions(packet, identifier, questions, from);
    }
}

void Responder::handleQuestions(std::span<const uint8_t> packet, uint16_t identifier, uint16_t questionCount, const sockaddr_in& from)
{
    // RFC 6762 6.7: a question from a port other than 5353 comes from a
    // simple resolver, which wants a plain DNS answer back to it.
    bool legacyUnicast = ntohs(from.sin_port) != mdnsPort;
    size_t offset = 12;
    for (uint16_t i = 0; i < questionCount; ++i) {
        auto name = readName(packet, offset);
        auto type = read16(packet, offset);
        auto questionClass = read16(packet, offset);
        if (!name || !type || !questionClass)
            return;
        if ((*type != typeA && *type != typeAny) || (*questionClass & ~questionUnicast) != classIN)
            continue;
        auto iterator = m_names.find(*name);
        if (iterator == m_names.end())
            continue;

        auto utf8 = makeUTF8CString(*name);
        if (legacyUnicast) {
            auto answer = responseHeader(identifier, 1, 1);
            appendName(answer, utf8);
            append16(answer, typeA);
            append16(answer, classIN);
            appendAnswer(answer, utf8, iterator->value, classIN, legacyUnicastTTL);
            sendTo(answer, from);
            continue;
        }
        auto answer = responseHeader(0, 0, 1);
        appendAnswer(answer, utf8, iterator->value, classIN | classCacheFlush, answerTTL);
        if (*questionClass & questionUnicast)
            sendTo(answer, from);
        else
            sendMulticast(answer);
    }
}

void Responder::handleAnswers(std::span<const uint8_t> packet, uint16_t questionCount, uint16_t recordCount)
{
    if (m_resolves.isEmpty())
        return;
    size_t offset = 12;
    for (uint16_t i = 0; i < questionCount; ++i) {
        if (!readName(packet, offset) || !read16(packet, offset) || !read16(packet, offset))
            return;
    }
    for (uint16_t i = 0; i < recordCount; ++i) {
        auto name = readName(packet, offset);
        auto type = read16(packet, offset);
        auto recordClass = read16(packet, offset);
        auto ttlHigh = read16(packet, offset);
        auto ttlLow = read16(packet, offset);
        auto length = read16(packet, offset);
        if (!name || !type || !recordClass || !ttlHigh || !ttlLow || !length || offset + *length > packet.size())
            return;
        size_t data = offset;
        offset += *length;
        if (*type != typeA || *length != 4 || (*recordClass & ~classCacheFlush) != classIN || (!*ttlHigh && !*ttlLow))
            continue;
        if (!m_resolves.contains(*name))
            continue;
        in_addr address;
        memcpy(&address.s_addr, packet.data() + data, 4);
        finishResolve(*name, address);
    }
}

bool registerName(const String& name, const in_addr& address)
{
    ASSERT(isMainRunLoop());
    return responder().registerName(name, address);
}

void unregisterName(const String& name)
{
    ASSERT(isMainRunLoop());
    responder().unregisterName(name);
}

std::optional<in_addr> registeredAddress(const String& name)
{
    ASSERT(isMainRunLoop());
    return responder().registeredAddress(name);
}

void resolve(const String& name, CompletionHandler<void(std::optional<in_addr>)>&& completionHandler)
{
    ASSERT(isMainRunLoop());
    responder().resolve(name, WTF::move(completionHandler));
}

} // namespace WebKit::MDNSResponderSummit

#endif
