/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)

#include "ResourceLoadInfo.h"
#include "WebExtensionMatchPattern.h"
#include "WebExtensionTabIdentifier.h"
#include "WebExtensionWindowIdentifier.h"
#include <wtf/JSONValues.h>

namespace WebCore {
class ResourceError;
}

namespace WebKit {

// Firefox and Chrome name some types differently (Firefox: beacon,
// web_manifest, xslt; Chrome: ping, other); details follow the package's
// family (#371).
String webExtensionWebRequestResourceType(const ResourceLoadInfo&, bool firefoxFamily = false);
Ref<JSON::Object> webExtensionWebRequestDetails(const ResourceLoadInfo&, WebExtensionTabIdentifier, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier, bool firefoxFamily = false);
// A package written for Firefox: its manifest has browser_specific_settings.gecko
// (or applications.gecko).
bool webExtensionIsFirefoxPackageHaiku(const JSON::Object* manifest);
// onErrorOccurred's error: net::ERR_* (Chrome) or NS_ERROR_* (Firefox).
String webExtensionWebRequestErrorString(const WebCore::ResourceError&, bool firefoxFamily);

String webExtensionWebRequestStatusLine(const String& httpVersion, int statusCode, const String& statusText);

class WebExtensionWebRequestFilter {
public:
    static std::expected<WebExtensionWebRequestFilter, String> parse(const JSON::Value&, bool firefoxFamily = false);
    bool matches(const ResourceLoadInfo&, WebExtensionTabIdentifier, WebExtensionWindowIdentifier) const;

private:
    Vector<Ref<WebExtensionMatchPattern>> m_urlPatterns;
    std::optional<HashSet<String>> m_types;
    std::optional<WebExtensionTabIdentifier> m_tab;
    std::optional<WebExtensionWindowIdentifier> m_window;
    std::optional<bool> m_incognito;
    bool m_firefoxFamily { false };
    // ws:// and wss:// patterns, as their http(s) equivalents (#372).
    Vector<Ref<WebExtensionMatchPattern>> m_webSocketPatterns;
};

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
