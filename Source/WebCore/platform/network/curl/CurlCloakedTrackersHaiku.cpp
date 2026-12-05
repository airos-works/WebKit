/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "CurlCloakedTrackersHaiku.h"

#if PLATFORM(HAIKU) && USE(SUMMIT)

#include "CurlContext.h"
#include "PublicSuffixStore.h"
#include "ResourceError.h"
#include <netdb.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <wtf/Condition.h>
#include <wtf/Deque.h>
#include <wtf/HashMap.h>
#include <wtf/HashSet.h>
#include <wtf/Lock.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Threading.h>
#include <wtf/URL.h>
#include <wtf/text/StringHash.h>

namespace WebCore {

namespace {

// As uBlock Origin keeps canonical names (cnameMaxTTL), shorter: a site may
// move a name to a tracker.
constexpr Seconds answerLifetime = 10_min;
constexpr Seconds failureLifetime = 30_s;
constexpr unsigned maximumEntries = 4096;
constexpr unsigned maximumThreads = 4;

struct Entry {
    bool done { false };
    bool cloaked { false };
    bool otherSite { false };
    String canonicalName;
    MonotonicTime expires;
};

struct Cache {
    Lock lock;
    Condition answered;
    HashSet<String> hosts WTF_GUARDED_BY_LOCK(lock);
    HashMap<String, Entry> entries WTF_GUARDED_BY_LOCK(lock);
    Deque<String> queue WTF_GUARDED_BY_LOCK(lock);
    unsigned threads WTF_GUARDED_BY_LOCK(lock) { 0 };
};

Cache& cache()
{
    static NeverDestroyed<Cache> cache;
    return cache;
}

// name, or a domain it is in, is one of hosts.
bool listed(const HashSet<String>& hosts, StringView name)
{
    while (!name.isEmpty()) {
        if (hosts.contains<StringViewHashTranslator>(name))
            return true;
        size_t dot = name.find('.');
        if (dot == notFound)
            return false;
        name = name.substring(dot + 1);
    }
    return false;
}

String siteOf(const String& host)
{
    auto domain = PublicSuffixStore::singleton().topPrivatelyControlledDomain(host);
    return domain.isEmpty() ? host : domain;
}

bool proxyResolvesNames()
{
    auto& settings = CurlContext::singleton().proxySettings();
    switch (settings.mode()) {
    case CurlProxySettings::Mode::NoProxy:
        return false;
    case CurlProxySettings::Mode::Custom:
        return !settings.url().isEmpty();
    case CurlProxySettings::Mode::Default:
        break;
    }
    // libcurl takes the proxy from the environment.
    static const bool fromEnvironment = [] {
        for (auto* name : { "http_proxy", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY" }) {
            if (const char* value = getenv(name); value && *value)
                return true;
        }
        return false;
    }();
    return fromEnvironment;
}

void lookUp(const String& host)
{
    auto name = makeUTF8CString(host);
    addrinfo hints { };
    hints.ai_flags = AI_CANONNAME;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    String canonicalName;
    bool answered = !getaddrinfo(name.legacyCStringPointer(), nullptr, &hints, &result) && result;
    if (answered) {
        if (result->ai_canonname)
            canonicalName = String::fromLatin1(result->ai_canonname).convertToASCIILowercase();
        freeaddrinfo(result);
    }
    if (canonicalName.endsWith('.'))
        canonicalName = canonicalName.left(canonicalName.length() - 1);
    bool alias = !canonicalName.isEmpty() && canonicalName != host;
    bool otherSite = alias && siteOf(canonicalName) != siteOf(host);

    auto& cache = WebCore::cache();
    Locker locker { cache.lock };
    auto it = cache.entries.find(host);
    if (it == cache.entries.end())
        return;
    auto& entry = it->value;
    entry.done = true;
    entry.otherSite = otherSite;
    // As Brave: the request is taken for one to its canonical name, from
    // another site. A request that reached the network although the lists
    // name its host too was spared as the site's own (Standard).
    entry.cloaked = otherSite && listed(cache.hosts, canonicalName);
    entry.canonicalName = alias ? canonicalName.isolatedCopy() : String();
    entry.expires = MonotonicTime::now() + (answered ? answerLifetime : failureLifetime);
    if (entry.cloaked)
        fprintf(stderr, "Summit net: %s is an alias of the tracker %s\n", name.legacyCStringPointer(), makeUTF8CString(canonicalName).legacyCStringPointer());
    cache.answered.notifyAll();
}

void startLookUp(Cache& cache, const String& host) WTF_REQUIRES_LOCK(cache.lock)
{
    cache.queue.append(host.isolatedCopy());
    if (cache.threads >= maximumThreads)
        return;
    ++cache.threads;
    Thread::create("Summit CNAME lookups"_s, [] {
        auto& cache = WebCore::cache();
        while (true) {
            String host;
            {
                Locker locker { cache.lock };
                if (cache.queue.isEmpty()) {
                    --cache.threads;
                    return;
                }
                host = cache.queue.takeFirst();
            }
            lookUp(host);
        }
    })->detach();
}

CloakedTrackersHaiku::State stateOf(const Entry& entry, String& canonicalName)
{
    if (!entry.done)
        return CloakedTrackersHaiku::State::Unknown;
    if (!entry.cloaked)
        return CloakedTrackersHaiku::State::Clean;
    canonicalName = entry.canonicalName.isolatedCopy();
    return CloakedTrackersHaiku::State::Cloaked;
}

} // namespace

void CloakedTrackersHaiku::setHosts(Vector<String>&& hosts)
{
    auto& cache = WebCore::cache();
    Locker locker { cache.lock };
    cache.hosts.clear();
    for (auto& host : hosts)
        cache.hosts.add(host.convertToASCIILowercase().isolatedCopy());
    // The verdicts were against the old hosts.
    cache.entries.removeIf([](auto& entry) { return entry.value.done; });
}

bool CloakedTrackersHaiku::enabled()
{
    {
        auto& cache = WebCore::cache();
        Locker locker { cache.lock };
        if (cache.hosts.isEmpty())
            return false;
    }
    return !proxyResolvesNames();
}

auto CloakedTrackersHaiku::check(const String& host, String& canonicalName) -> State
{
    if (host.isEmpty() || URL::hostIsIPAddress(host) || host == "localhost"_s || !host.contains('.'))
        return State::Clean;
    auto& cache = WebCore::cache();
    auto key = host.convertToASCIILowercase();
    Locker locker { cache.lock };
    auto now = MonotonicTime::now();
    auto it = cache.entries.find(key);
    if (it != cache.entries.end() && (!it->value.done || it->value.expires > now))
        return stateOf(it->value, canonicalName);
    if (cache.entries.size() >= maximumEntries)
        cache.entries.removeIf([&](auto& entry) { return entry.value.done && entry.value.expires <= now; });
    if (cache.entries.size() >= maximumEntries)
        cache.entries.removeIf([](auto& entry) { return entry.value.done; });
    cache.entries.set(key.isolatedCopy(), Entry { });
    startLookUp(cache, key);
    return State::Unknown;
}

auto CloakedTrackersHaiku::wait(const String& host, Seconds timeout, String& canonicalName) -> State
{
    auto& cache = WebCore::cache();
    auto key = host.convertToASCIILowercase();
    auto deadline = MonotonicTime::now() + timeout;
    Locker locker { cache.lock };
    while (true) {
        auto it = cache.entries.find(key);
        if (it == cache.entries.end())
            return State::Unknown;
        if (it->value.done)
            return stateOf(it->value, canonicalName);
        if (!cache.answered.waitUntil(cache.lock, deadline))
            return State::Unknown;
    }
}

String CloakedTrackersHaiku::otherSiteCanonicalName(const String& host)
{
    auto& cache = WebCore::cache();
    Locker locker { cache.lock };
    auto it = cache.entries.find(host.convertToASCIILowercase());
    if (it == cache.entries.end() || !it->value.done || !it->value.otherSite)
        return { };
    return it->value.canonicalName.isolatedCopy();
}

static constexpr auto errorDomain = "SummitCloakedTracker"_s;

ResourceError CloakedTrackersHaiku::error(const URL& url)
{
    // As WebKit's content blocker words it: the image loader collapses
    // images that fail so.
    return ResourceError { String { errorDomain }, 1, url, "Resource blocked by content blocker"_s, ResourceError::Type::General };
}

bool CloakedTrackersHaiku::isCloakedError(const ResourceError& error)
{
    return error.domain() == errorDomain;
}

} // namespace WebCore

#endif // PLATFORM(HAIKU) && USE(SUMMIT)
