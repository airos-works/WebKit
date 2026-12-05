/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebPageProxyIdentifier.h"
#include <WebCore/CertificateInfo.h>
#include <wtf/URL.h>

namespace WebKit {

class WebExtensionContext;
struct ResourceLoadInfo;

// Whether an extension sees a request no tab made (#372; tabId -1).
bool canSeeTablessWebRequestHaiku(WebExtensionContext&, WebPageProxyIdentifier, const URL& resourceURL, const ResourceLoadInfo&);

// webRequest details only the UI process knows (#371): incognito,
// Firefox's cookieStoreId and frameAncestors (ResourceLoadInfo::extraDetailsJSON).
void fillWebRequestExtraDetailsHaiku(ResourceLoadInfo&, WebPageProxyIdentifier);

// Requests recently offered to blocking listeners, for Firefox's
// filterResponseData() and getSecurityInfo() (#383).
struct RecentWebRequestHaiku {
    URL url;
    WebPageProxyIdentifier page;
    bool isPrivate { false };
    std::optional<WebCore::CertificateInfo> certificateInfo;
};
void rememberWebRequestHaiku(uint64_t requestIdentifier, const URL&, WebPageProxyIdentifier, bool isPrivate, const WebCore::CertificateInfo*);
const RecentWebRequestHaiku* recentWebRequestHaiku(uint64_t requestIdentifier);

} // namespace WebKit

#endif
