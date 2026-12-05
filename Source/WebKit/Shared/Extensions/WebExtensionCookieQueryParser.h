/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtensionCookieParameters.h"
#include <expected>
#include <wtf/JSONValues.h>
namespace WebKit {
enum class WebExtensionCookieQueryKind : uint8_t { Get, GetAll };
struct WebExtensionCookieQuery {
    std::optional<PAL::SessionID> session;
    URL url;
    WebExtensionCookieFilterParameters filter;
    // Firefox's firstPartyDomain: "" (the default) matches every cookie, as
    // Summit has no first-party isolation; null matches every cookie too; any
    // other domain matches none (Firefox keeps such cookies in a jar of their
    // own, which only cookies.set with that domain fills).
    bool matchesNoCookie { false };
};
// This is structural validation. It never resolves a store or grants access.
std::expected<WebExtensionCookieQuery, String> parseWebExtensionCookieQuery(const JSON::Value*, WebExtensionCookieQueryKind);
}
#endif
