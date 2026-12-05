/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// A FIDO2 security key in software, for tests without a key (#111):
// SUMMIT_WEBAUTHN_SOFT_KEY=1. Unlike upstream's mock (canned answers), it is
// a working CTAP2.1 authenticator at the CTAPHID packet level under
// upstream's CtapHidDriver: ES256 credentials (discoverable ones too), the
// clientPIN protocols 1 and 2 (key agreement, PIN token, setPIN, retries
// and blocking), user presence after a short "touch", exclude and allow
// lists, getNextAssertion. Its signatures verify, so real sites (webauthn.io)
// accept it, and a wrong PIN encryption fails as it would on a key.
// SUMMIT_WEBAUTHN_SOFT_KEY_PIN sets its PIN at start;
// SUMMIT_WEBAUTHN_SOFT_KEY_PROTOCOL=1 offers PIN protocol 1 only (default
// 2 and 1). Its credentials live as long as the browser.

#pragma once

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include "AuthenticatorTransportService.h"
#include <wtf/Ref.h>

namespace WebKit {

// A service that finds the software key, once, as HidService finds keys.
Ref<AuthenticatorTransportService> createSoftSecurityKeyServiceHaiku(AuthenticatorTransportServiceObserver&);
bool softSecurityKeyEnabledHaiku();

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
