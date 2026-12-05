/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if PLATFORM(HAIKU) && USE(SUMMIT)

#include <wtf/Forward.h>
#include <wtf/Seconds.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

class ResourceError;

// CNAME uncloaking (#341). Some trackers hide behind a name of the site
// ("metrics.shop.example" is an alias, CNAME, of "shop.tracker.example"):
// lists that block the tracker's host miss them, and cookie rules take them
// for the site. A request's host is looked up with its canonical name (the
// end of the alias chain) beside libcurl's own resolution, and the answer is
// kept a while: a request whose canonical name is a tracker host the
// application named (setHosts, the hosts of the blocker's ||host^ rules), or
// a subdomain of one, on another site than the host, is taken for a request
// to the tracker from another site and stopped before it is sent
// ("cloaked"; as Brave, also when the lists name the host itself and
// Standard spared it as the site's own). The first request to a host waits
// for the lookup only if libcurl connected (and for https, shook hands)
// first: the request itself is not sent.
//
// Not when a proxy resolves names (it would not be the name the proxy
// connects to, and the lookup would go around the proxy).
class CloakedTrackersHaiku {
public:
    WEBCORE_EXPORT static void setHosts(Vector<String>&&);
    // Requests are checked: there are hosts and no proxy.
    static bool enabled();

    enum class State : uint8_t { Clean, Cloaked, Unknown };
    // A request to host is about to start: what the cache knows (and its
    // canonical name when cloaked); Unknown starts a lookup.
    static State check(const String& host, String& canonicalName);
    // Waits up to timeout for the lookup check() started.
    static State wait(const String& host, Seconds timeout, String& canonicalName);
    // The canonical name of host when it is on another site than host (the
    // cookie cap), from the cache; null otherwise.
    WEBCORE_EXPORT static String otherSiteCanonicalName(const String& host);

    // The error a cloaked request fails with.
    static ResourceError error(const URL&);
    WEBCORE_EXPORT static bool isCloakedError(const ResourceError&);
};

} // namespace WebCore

#endif // PLATFORM(HAIKU) && USE(SUMMIT)
