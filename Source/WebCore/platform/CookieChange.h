#pragma once

#include "Cookie.h"

namespace WebCore {

// Only causes produced by the cookie backend are represented here. Curl
// evicts the oldest cookies of a domain past its limit (CookieJarDB.cpp).
enum class CookieChangeCause : uint8_t {
    Explicit,
    Overwrite,
    Expired,
    ExpiredOverwrite,
    Evicted,
};

struct CookieChange {
    Cookie cookie;
    bool removed { false };
    CookieChangeCause cause { CookieChangeCause::Explicit };
};

} // namespace WebCore
