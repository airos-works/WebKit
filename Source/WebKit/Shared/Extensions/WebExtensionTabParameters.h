/*
 * Copyright (C) 2023 Apple Inc. All rights reserved.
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

#if ENABLE(WK_WEB_EXTENSIONS)

#include "WebExtensionTabIdentifier.h"
#include "WebExtensionWindowIdentifier.h"
#include <WebCore/DoubleSize.h>
#include <wtf/Forward.h>

namespace WebKit {

struct WebExtensionTabParameters {
    std::optional<WebExtensionTabIdentifier> identifier;

    std::optional<URL> url;
    std::optional<String> title;

    std::optional<WebExtensionWindowIdentifier> windowIdentifier;
    std::optional<uint64_t> index;
#if PLATFORM(COCOA) || USE(SUMMIT_EXTENSIONS)
    std::optional<WebCore::DoubleSize> size;
#endif

    std::optional<WebExtensionTabIdentifier> parentTabIdentifier;

    std::optional<bool> active;
    std::optional<bool> selected;
    std::optional<bool> pinned;
    std::optional<bool> audible;
    std::optional<bool> discarded;
    std::optional<bool> muted;
    std::optional<bool> loading;
    std::optional<bool> privateBrowsing;
    std::optional<bool> readerModeAvailable;
    std::optional<bool> showingReaderMode;
#if USE(SUMMIT_EXTENSIONS)
    // Firefox's tab.cookieStoreId: the storeId that cookies.* reports for this tab's cookies.
    std::optional<String> cookieStoreIdentifier;
    // tab.groupId: the browser's tab group of the tab, -1 (TAB_GROUP_ID_NONE) for none.
    std::optional<int32_t> groupIdentifier;
    // Tab.favIconUrl, Tab.lastAccessed (milliseconds since the epoch),
    // Tab.autoDiscardable and Chrome's Tab.pendingUrl.
    std::optional<String> favIconURL;
    std::optional<double> lastAccessed;
    std::optional<bool> autoDiscardable;
    std::optional<URL> pendingURL;
    // MutedInfo.reason ("user", "capture", "extension") and extensionId.
    std::optional<String> mutedReason;
    std::optional<String> mutedExtensionIdentifier;
    // Firefox's Tab.successorTabId (-1: none), Tab.hidden, Tab.attention and
    // Tab.sharingState (SharingState bits).
    std::optional<double> successorTabIdentifier;
    std::optional<bool> hidden;
    std::optional<bool> attention;
    std::optional<uint8_t> sharingState;
    // Chrome's Tab.frozen and Tab.splitViewId (-1: none).
    std::optional<bool> frozen;
    std::optional<int32_t> splitViewIdentifier;
    // tabs.update()'s Firefox loadReplace.
    std::optional<bool> loadReplace;
    enum SharingState : uint8_t { SharingCamera = 1 << 0, SharingMicrophone = 1 << 1, SharingScreen = 1 << 2 };
#endif
};

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
