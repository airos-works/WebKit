/*
 * Copyright (C) 2020-2024 Apple Inc. All rights reserved.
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

#pragma once

#include "NetworkResourceLoadIdentifier.h"
#include <WebCore/FrameIdentifier.h>
#include <wtf/Markable.h>
#include <wtf/URL.h>
#include <wtf/UUID.h>
#include <wtf/WallTime.h>

namespace WebKit {

struct ResourceLoadInfo {
    enum class Type : uint8_t {
        ApplicationManifest,
        Beacon,
        CSPReport,
        Document,
        Fetch,
        Font,
        Image,
        Media,
        Object,
        Other,
        Ping,
        Script,
        Stylesheet,
        XMLHTTPRequest,
        XSLT,
#if USE(SUMMIT_EXTENSIONS)
        // Only blocking webRequest decisions describe WebSocket connections.
        WebSocket,
#endif
    };

    NetworkResourceLoadIdentifier resourceLoadID;
    std::optional<WebCore::FrameIdentifier> frameID;
    std::optional<WebCore::FrameIdentifier> parentFrameID;
    Markable<WTF::UUID> documentID;
    URL originalURL;
    String originalHTTPMethod;
    WallTime eventTimestamp;
    bool loadedFromCache { false };
    Type type { Type::Other };
    bool parentFrameIsMainFrame { false };
#if USE(SUMMIT_EXTENSIONS)
    // webRequest details beyond the common ones (#371, #372). The network
    // process fills these; the UI process adds incognito and extraDetailsJSON
    // per extension before it forwards a request to an extension.
    String initiatorOrigin; // Chrome's initiator: "null" for an opaque origin, empty when the browser started the load.
    URL documentURL; // Firefox's documentUrl: the document the resource loads into.
    URL originURL; // Firefox's originUrl: the document that caused the request.
    bool thirdParty { false }; // Firefox's thirdParty: another site than the top document's.
    bool isSynchronous { false }; // A synchronous XMLHttpRequest: its WebProcess waits.
    bool incognito { false };
    String remoteIP;
    uint64_t requestSize { 0 };
    uint64_t responseSize { 0 };
    String extraDetailsJSON; // Fields only the UI process knows (cookieStoreId, frameAncestors, ...), merged into the details.
#endif
};

} // namespace WebKit
