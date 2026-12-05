/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionCookieStoreIdentifier.h"
#if ENABLE(WK_WEB_EXTENSIONS)
#include <limits>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>
namespace WebKit {
#if USE(SUMMIT_EXTENSIONS)
// Above any persistent session WebKit generates (a counter from 2) and below
// the ephemeral bit.
static constexpr uint64_t containerSessionBase = uint64_t { 1 } << 48;
static constexpr auto containerPrefix = "firefox-container-"_s;

PAL::SessionID webExtensionContainerSessionID(uint32_t container)
{
    return PAL::SessionID(containerSessionBase + container);
}

std::optional<uint32_t> webExtensionContainerIdentifier(PAL::SessionID session)
{
    auto value = session.toUInt64();
    if (session.isEphemeral() || value <= containerSessionBase || value - containerSessionBase > std::numeric_limits<uint32_t>::max())
        return std::nullopt;
    return static_cast<uint32_t>(value - containerSessionBase);
}

String webExtensionContainerCookieStoreIdentifier(uint32_t container)
{
    return makeString(containerPrefix, container);
}

PAL::SessionID webExtensionDefaultCookieStoreSessionID()
{
    // WebKit's own default session, which the Haiku port never gives a store.
    return PAL::SessionID::defaultSessionID();
}

PAL::SessionID webExtensionPrivateCookieStoreSessionID()
{
    // Persistent and just below the containers' range: never a real session.
    return PAL::SessionID(containerSessionBase);
}
#endif

std::optional<PAL::SessionID> parseWebExtensionCookieStoreIdentifier(const String& value)
{
#if USE(SUMMIT_EXTENSIONS)
    if (value == "firefox-default"_s || value == "0"_s)
        return webExtensionDefaultCookieStoreSessionID();
    if (value == "firefox-private"_s || value == "1"_s)
        return webExtensionPrivateCookieStoreSessionID();
    if (value.startsWith(containerPrefix)) {
        auto number = parseInteger<uint32_t>(StringView(value).substring(containerPrefix.length()), 10, WTF::ParseIntegerWhitespacePolicy::Disallow);
        if (!number || !*number || value[containerPrefix.length()] == '+' || value[containerPrefix.length()] == '0')
            return std::nullopt;
        return webExtensionContainerSessionID(*number);
    }
#endif
    constexpr auto persistentPrefix = "persistent-"_s;
    constexpr auto ephemeralPrefix = "ephemeral-"_s;
    bool ephemeral = value.startsWith(ephemeralPrefix);
    if (!ephemeral && !value.startsWith(persistentPrefix))
        return std::nullopt;
    unsigned offset = ephemeral ? ephemeralPrefix.length() : persistentPrefix.length();
    if (offset == value.length())
        return std::nullopt;
    constexpr uint64_t maximum = PAL::SessionID::EphemeralSessionMask - 1;
    uint64_t number = 0;
    for (; offset < value.length(); ++offset) {
        auto character = value[offset];
        if (character < '0' || character > '9')
            return std::nullopt;
        unsigned digit = character - '0';
        if (number > (maximum - digit) / 10)
            return std::nullopt;
        number = number * 10 + digit;
    }
    PAL::SessionID result(number | (ephemeral ? uint64_t { PAL::SessionID::EphemeralSessionMask } : 0));
    return result.isValid() ? std::optional(result) : std::nullopt;
}
#if USE(SUMMIT_EXTENSIONS)
String webExtensionCookieStoreIdentifier(PAL::SessionID session, WebExtensionPackageFamily family)
#else
String webExtensionCookieStoreIdentifier(PAL::SessionID session)
#endif
{
    if (!session.isValid())
        return nullString();
#if USE(SUMMIT_EXTENSIONS)
    if (session == webExtensionDefaultCookieStoreSessionID())
        return family == WebExtensionPackageFamily::Chrome ? "0"_s : "firefox-default"_s;
    if (auto container = webExtensionContainerIdentifier(session))
        return webExtensionContainerCookieStoreIdentifier(*container);
    // Extensions see one private store: the private windows'.
    if (session == webExtensionPrivateCookieStoreSessionID() || (session.isEphemeral() && family != WebExtensionPackageFamily::Other))
        return family == WebExtensionPackageFamily::Chrome ? "1"_s : "firefox-private"_s;
#endif
    return makeString(session.isEphemeral() ? "ephemeral-"_s : "persistent-"_s,
        session.toUInt64() & ~PAL::SessionID::EphemeralSessionMask);
}
}
#endif
