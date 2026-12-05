/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// One Web Authentication request's security keys (#111): what upstream's
// AuthenticatorManager does for its USB transport, for one request of the
// Haiku coordinator (WebAuthenticatorCoordinatorProxyHaiku.cpp), which asks
// the user and answers the page. It looks for keys (HidService; with
// SUMMIT_WEBAUTHN_SOFT_KEY a software key, with SUMMIT_WEBAUTHN_MOCK_HID
// upstream's MockHidService instead), gives each
// key found the request (upstream's CtapAuthenticator or U2fAuthenticator),
// and reports what happens: a key's answer, its errors, and what it needs
// from the user (a touch, a PIN, a new PIN, a choice of account).

#pragma once

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include "Authenticator.h"
#include "AuthenticatorTransportService.h"
#include "WebAuthenticationRequestData.h"
#include <WebCore/AuthenticatorResponse.h>
#include <WebCore/ExceptionData.h>
#include <wtf/Function.h>
#include <wtf/HashSet.h>
#include <wtf/RefCounted.h>
#include <wtf/Vector.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

struct SecurityKeyEventHaiku {
    enum class Kind : uint8_t {
        // A key took the request: touch it (it may first want its PIN).
        KeyFound,
        // A key answered: the request's result (response or error).
        Completed,
        // A key failed in a way another key, or this one again, may not:
        // error says how; the request goes on.
        Failed,
        // A key's PIN is needed: retries left, and status (PinInvalid) when
        // the last one was wrong. Answer with answerPin().
        PinRequested,
        // The key has no PIN and the site wants user verification: a new
        // PIN of at least minimumLength. Answer with answerPin().
        NewPinRequested,
        // The key holds several of the site's passkeys: accounts, as (name,
        // display name). Answer with chooseAccount().
        AccountRequested,
        // A key said something about the PIN or its passkeys (status).
        StatusChanged,
    };
    Kind kind { Kind::KeyFound };
    RefPtr<WebCore::AuthenticatorResponse> response;
    std::optional<WebCore::ExceptionData> error;
    std::optional<WebAuthenticationStatus> status;
    uint64_t retries { 0 };
    uint64_t minimumLength { 0 };
    Vector<std::pair<String, String>> accounts;
};

class SecurityKeyRequestHaiku final : public RefCounted<SecurityKeyRequestHaiku>, public AuthenticatorTransportServiceObserver, public AuthenticatorObserver {
    WTF_MAKE_NONCOPYABLE(SecurityKeyRequestHaiku);
public:
    using EventHandler = Function<void(SecurityKeyEventHaiku&&)>;
    USING_CAN_MAKE_WEAKPTR(AuthenticatorTransportServiceObserver);

    // Events come on the main run loop, never from inside a call to this.
    static Ref<SecurityKeyRequestHaiku> create(WebAuthenticationRequestData&&, EventHandler&&);
    ~SecurityKeyRequestHaiku();

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    // Starts looking for keys. Only one request looks at a time: another
    // one's keys are stopped (the newer request is the one the user sees).
    void start();
    // Stops looking and cancels what the keys were asked (CTAPHID_CANCEL).
    // Events stop.
    void stop();

    // Answers PinRequested or NewPinRequested; a null pin gives up.
    void answerPin(const String&);
    // Answers AccountRequested; a negative account gives up.
    void chooseAccount(int32_t);

    bool waitsForPin() const { return !!m_pinHandler; }
    bool waitsForAccount() const { return !!m_accountHandler; }

    // SUMMIT_SECURITY_KEYS=0 turns security keys off. For tests without a
    // key, SUMMIT_WEBAUTHN_SOFT_KEY puts a software key in the place of the
    // real ones (SoftSecurityKeyHaiku.h), and SUMMIT_WEBAUTHN_MOCK_HID
    // upstream's mock key.
    static bool enabled();

private:
    SecurityKeyRequestHaiku(WebAuthenticationRequestData&&, EventHandler&&);

    // AuthenticatorTransportServiceObserver
    void authenticatorAdded(Ref<Authenticator>&&) final;
    void serviceStatusUpdated(WebAuthenticationStatus) final { }

    // AuthenticatorObserver
    void respondReceived(AuthenticatorObserverRespond&&) final;
    void downgrade(Authenticator&, Ref<Authenticator>&&) final;
    void authenticatorStatusUpdated(WebAuthenticationStatus) final;
    void requestPin(uint64_t retries, CompletionHandler<void(const WTF::String&)>&&) final;
    void requestNewPin(uint64_t minLength, CompletionHandler<void(const WTF::String&)>&&) final;
    void selectAssertionResponse(Vector<Ref<WebCore::AuthenticatorAssertionResponse>>&&, WebAuthenticationSource, CompletionHandler<void(WebCore::AuthenticatorAssertionResponse*)>&&) final;
    void decidePolicyForLocalAuthenticator(CompletionHandler<void(LocalAuthenticatorPolicy)>&&) final;
    void requestLAContextForUserVerification(CompletionHandler<void(LAContext *)>&&) final;
    void cancelRequest() final;

    void post(SecurityKeyEventHaiku&&);

    WebAuthenticationRequestData m_data;
    EventHandler m_handler;
    RefPtr<AuthenticatorTransportService> m_service;
    HashSet<Ref<Authenticator>> m_authenticators;
    CompletionHandler<void(const WTF::String&)> m_pinHandler;
    CompletionHandler<void(WebCore::AuthenticatorAssertionResponse*)> m_accountHandler;
    Vector<Ref<WebCore::AuthenticatorAssertionResponse>> m_accounts;
    std::optional<WebAuthenticationStatus> m_lastStatus;
    bool m_started { false };
    bool m_stopped { false };
    bool m_completed { false };
};

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
