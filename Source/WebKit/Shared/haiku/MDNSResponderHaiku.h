/*
 * Copyright (C) 2026 Summit contributors. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if PLATFORM(HAIKU)

#include <Messenger.h>
#include <cstdlib>
#include <cstring>

namespace WebKit {

// air/OS answers .local names for programs that register them with
// mdns_server, and resolves .local names in getaddrinfo() with multicast DNS
// (docs/airos/MDNS.md in the OS tree). WebRTC then hides host candidates
// behind random <uuid>.local names, as other browsers do. Stock Haiku has no
// such server: a name nobody answers would leave peers without host
// candidates, so there the addresses are given as they are.
// The constants are those of <mdns_server.h>, a private header that
// stock Haiku SDKs do not have.
inline constexpr const char* mdnsServerSignature = "application/x-vnd.Haiku-mdns_server";
inline constexpr uint32 mdnsRegisterNameMessage = 'mdrg';
inline constexpr uint32 mdnsUnregisterNameMessage = 'mdur';

// Whether host candidates hide behind .local names: the UI process (the
// ICECandidateFilteringEnabled preference) and the web process (the provider's
// mDNS support) ask the same question, once each. SUMMIT_WEBRTC_MDNS=0 gives
// the addresses as they are. mdns_server is started on demand by the launch
// daemon, whose port BMessenger finds without it running.
inline bool isMDNSResponderAvailable()
{
    static const bool available = [] {
        if (const char* value = std::getenv("SUMMIT_WEBRTC_MDNS"); value && !std::strcmp(value, "0"))
            return false;
        return BMessenger(mdnsServerSignature).IsValid();
    }();
    return available;
}

} // namespace WebKit

#endif // PLATFORM(HAIKU)
