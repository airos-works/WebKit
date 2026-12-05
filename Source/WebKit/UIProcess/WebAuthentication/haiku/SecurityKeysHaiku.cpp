/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SecurityKeysHaiku.h"

#include "SoftSecurityKeyHaiku.h"

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include <WebCore/AuthenticatorAssertionResponse.h>
#include <WebCore/AuthenticatorTransport.h>
#include <WebCore/MockWebAuthenticationConfiguration.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>

namespace WebKit {
using namespace WebCore;

namespace {

// The request whose keys are being looked for: a key answers one request at
// a time, and two services would open it twice.
WeakPtr<SecurityKeyRequestHaiku>& activeRequestHaiku()
{
    static NeverDestroyed<WeakPtr<SecurityKeyRequestHaiku>> active;
    return active.get();
}

// For tests without a key: SUMMIT_WEBAUTHN_MOCK_HID is upstream's mock HID
// configuration (what LayoutTests give internals.setMockWebAuthenticationConfiguration
// as "hid"), either inline JSON or the path of a file holding it, read again
// for each request so that a test can change it between requests. Upstream's
// MockHidConnection then plays a CTAP2 or U2F key at the CTAPHID packet level:
// a getInfo answer from the flags, then the payloads given, in order.
std::optional<MockWebAuthenticationConfiguration> mockConfigurationHaiku()
{
    const char* value = std::getenv("SUMMIT_WEBAUTHN_MOCK_HID");
    if (!value || !*value)
        return std::nullopt;
    std::string text = value;
    if (text.front() != '{') {
        std::ifstream file(text);
        if (!file) {
            std::fprintf(stderr, "Summit security keys: SUMMIT_WEBAUTHN_MOCK_HID file %s cannot be read\n", value);
            return std::nullopt;
        }
        std::stringstream contents;
        contents << file.rdbuf();
        text = contents.str();
    }
    auto json = JSON::Value::parseJSON(String::fromUTF8(text.c_str()));
    auto object = json ? json->asObject() : nullptr;
    if (!object) {
        std::fprintf(stderr, "Summit security keys: SUMMIT_WEBAUTHN_MOCK_HID is not a JSON object\n");
        return std::nullopt;
    }
    // {"hid": {...}} as internals takes it, or the hid part alone.
    if (auto hid = object->getObject("hid"_s))
        object = hid;

    MockWebAuthenticationConfiguration configuration;
    MockWebAuthenticationConfiguration::HidConfiguration hid;
    using Mock = MockWebAuthenticationConfiguration;
    if (auto payloads = object->getArray("payloadBase64"_s)) {
        for (size_t i = 0; i < payloads->length(); ++i)
            hid.payloadBase64.append(payloads->get(i)->asString());
    }
    if (auto commands = object->getArray("expectedCommandsBase64"_s)) {
        for (size_t i = 0; i < commands->length(); ++i)
            hid.expectedCommandsBase64.append(commands->get(i)->asString());
    }
    hid.validateExpectedCommands = object->getBoolean("validateExpectedCommands"_s).value_or(false);
    auto stage = object->getString("stage"_s);
    hid.stage = stage == "request"_s ? Mock::HidStage::Request : Mock::HidStage::Info;
    auto subStage = object->getString("subStage"_s);
    hid.subStage = subStage == "msg"_s ? Mock::HidSubStage::Msg : Mock::HidSubStage::Init;
    auto error = object->getString("error"_s);
    static constexpr std::pair<ASCIILiteral, Mock::HidError> errors[] = {
        { "success"_s, Mock::HidError::Success },
        { "data-not-sent"_s, Mock::HidError::DataNotSent },
        { "empty-report"_s, Mock::HidError::EmptyReport },
        { "wrong-channel-id"_s, Mock::HidError::WrongChannelId },
        { "malicious-payload"_s, Mock::HidError::MaliciousPayload },
        { "unsupported-options"_s, Mock::HidError::UnsupportedOptions },
        { "wrong-nonce"_s, Mock::HidError::WrongNonce },
        { "short-init-response"_s, Mock::HidError::ShortInitResponse },
    };
    for (auto& [name, code] : errors) {
        if (error == name)
            hid.error = code;
    }
    hid.isU2f = object->getBoolean("isU2f"_s).value_or(false);
    hid.keepAlive = object->getBoolean("keepAlive"_s).value_or(false);
    hid.fastDataArrival = object->getBoolean("fastDataArrival"_s).value_or(false);
    hid.continueAfterErrorData = object->getBoolean("continueAfterErrorData"_s).value_or(false);
    hid.canDowngrade = object->getBoolean("canDowngrade"_s).value_or(false);
    hid.expectCancel = object->getBoolean("expectCancel"_s).value_or(false);
    hid.supportClientPin = object->getBoolean("supportClientPin"_s).value_or(false);
    hid.supportInternalUV = object->getBoolean("supportInternalUV"_s).value_or(false);
    if (auto protocols = object->getArray("pinProtocols"_s)) {
        for (size_t i = 0; i < protocols->length(); ++i)
            hid.pinProtocols.append(static_cast<uint8_t>(protocols->get(i)->asInteger().value_or(1)));
    }
    hid.maxCredentialCountInList = object->getInteger("maxCredentialCountInList"_s).value_or(1);
    hid.maxCredentialIdLength = object->getInteger("maxCredentialIdLength"_s).value_or(64);
    configuration.hid = WTF::move(hid);
    return configuration;
}

const char* statusNameHaiku(WebAuthenticationStatus status)
{
    switch (status) {
    case WebAuthenticationStatus::NoCredentialsFound: return "no credentials";
    case WebAuthenticationStatus::PinBlocked: return "PIN blocked";
    case WebAuthenticationStatus::PinAuthBlocked: return "PIN auth blocked";
    case WebAuthenticationStatus::PinInvalid: return "PIN invalid";
    case WebAuthenticationStatus::KeyStoreFull: return "key store full";
    case WebAuthenticationStatus::PINTooShort: return "PIN too short";
    case WebAuthenticationStatus::PINTooLong: return "PIN too long";
    case WebAuthenticationStatus::PINSuccessful: return "PIN accepted";
    default: return "other";
    }
}

} // namespace

bool SecurityKeyRequestHaiku::enabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_SECURITY_KEYS");
        return !value || std::strcmp(value, "0");
    }();
    return enabled;
}

Ref<SecurityKeyRequestHaiku> SecurityKeyRequestHaiku::create(WebAuthenticationRequestData&& data, EventHandler&& handler)
{
    return adoptRef(*new SecurityKeyRequestHaiku(WTF::move(data), WTF::move(handler)));
}

SecurityKeyRequestHaiku::SecurityKeyRequestHaiku(WebAuthenticationRequestData&& data, EventHandler&& handler)
    : m_data(WTF::move(data))
    , m_handler(WTF::move(handler))
{
}

SecurityKeyRequestHaiku::~SecurityKeyRequestHaiku()
{
    stop();
}

void SecurityKeyRequestHaiku::start()
{
    if (m_started || m_stopped)
        return;
    m_started = true;
    if (RefPtr previous = activeRequestHaiku().get(); previous && previous.get() != this) {
        std::fprintf(stderr, "Summit security keys: a newer request takes the keys\n");
        previous->stop();
    }
    activeRequestHaiku() = WeakPtr<SecurityKeyRequestHaiku> { *this };
    if (softSecurityKeyEnabledHaiku())
        m_service = createSoftSecurityKeyServiceHaiku(*this);
    else if (auto mock = mockConfigurationHaiku()) {
        std::fprintf(stderr, "Summit security keys: using the mock key of SUMMIT_WEBAUTHN_MOCK_HID (%s, %zu payloads)\n",
            mock->hid->isU2f ? "U2F" : "CTAP2", mock->hid->payloadBase64.size());
        m_service = AuthenticatorTransportService::createMock(AuthenticatorTransport::Usb, *this, *mock);
    } else
        m_service = AuthenticatorTransportService::create(AuthenticatorTransport::Usb, *this);
    protect(m_service)->startDiscovery();
}

void SecurityKeyRequestHaiku::stop()
{
    if (m_stopped)
        return;
    m_stopped = true;
    if (activeRequestHaiku().get() == this)
        activeRequestHaiku() = nullptr;
    // The authenticators' drivers send CTAPHID_CANCEL to what they asked
    // (FidoAuthenticator's destructor), and close the keys.
    m_authenticators.clear();
    m_service = nullptr;
    if (auto handler = std::exchange(m_pinHandler, nullptr))
        handler(nullString());
    if (auto handler = std::exchange(m_accountHandler, nullptr))
        handler(nullptr);
    m_accounts.clear();
}

void SecurityKeyRequestHaiku::post(SecurityKeyEventHaiku&& event)
{
    if (m_stopped)
        return;
    // Never from inside an authenticator's call: the coordinator may end the
    // request, and this with it.
    RunLoop::mainSingleton().dispatch([weakThis = WeakPtr { *this }, event = WTF::move(event)]() mutable {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis || protectedThis->m_stopped)
            return;
        protectedThis->m_handler(WTF::move(event));
    });
}

void SecurityKeyRequestHaiku::authenticatorAdded(Ref<Authenticator>&& authenticator)
{
    if (m_stopped || m_completed)
        return;
    authenticator->setObserver(*this);
    authenticator->handleRequest(m_data);
    m_authenticators.add(WTF::move(authenticator));
    post({ SecurityKeyEventHaiku::Kind::KeyFound });
}

void SecurityKeyRequestHaiku::respondReceived(AuthenticatorObserverRespond&& respond)
{
    if (m_stopped || m_completed)
        return;
    SecurityKeyEventHaiku event;
    // As upstream's AuthenticatorManager: an answer, or an error that says
    // the request cannot succeed (a key that already holds an excluded
    // credential, options no key supports), ends the request; other errors
    // (no passkey on this key, a wrong PIN given up) leave it to another key.
    if (auto* response = std::get_if<Ref<AuthenticatorResponse>>(&respond)) {
        event.kind = SecurityKeyEventHaiku::Kind::Completed;
        event.response = response->ptr();
        m_completed = true;
    } else {
        auto& error = std::get<ExceptionData>(respond);
        bool final = error.code == ExceptionCode::InvalidStateError || error.code == ExceptionCode::NotSupportedError;
        event.kind = final ? SecurityKeyEventHaiku::Kind::Completed : SecurityKeyEventHaiku::Kind::Failed;
        event.error = error;
        event.status = m_lastStatus;
        m_completed |= final;
        std::fprintf(stderr, "Summit security keys: the key answered %s: %s\n", final ? "with an error" : "with a passing error", makeUTF8CString(error.message).legacyCStringPointer());
    }
    post(WTF::move(event));
}

void SecurityKeyRequestHaiku::downgrade(Authenticator& authenticator, Ref<Authenticator>&& downgraded)
{
    // A CTAP2 key that also speaks U2F, for a request CTAP2 cannot carry
    // (an appid, for instance): upstream gives the request to its U2F side.
    RunLoop::mainSingleton().dispatch([weakThis = WeakPtr { *this }, old = Ref { authenticator }] {
        if (RefPtr protectedThis = weakThis.get())
            protectedThis->m_authenticators.remove(old.ptr());
    });
    std::fprintf(stderr, "Summit security keys: the key is used as a U2F key\n");
    authenticatorAdded(WTF::move(downgraded));
}

void SecurityKeyRequestHaiku::authenticatorStatusUpdated(WebAuthenticationStatus status)
{
    if (m_stopped || m_completed)
        return;
    // Upstream reports PINSuccessful whenever it is done with a PIN, also
    // when the key refused it (CtapAuthenticator::continueRequestAfterGetPinToken):
    // after a blocked PIN that would read as success.
    if (status == WebAuthenticationStatus::PINSuccessful && (m_lastStatus == WebAuthenticationStatus::PinBlocked || m_lastStatus == WebAuthenticationStatus::PinAuthBlocked))
        return;
    m_lastStatus = status;
    std::fprintf(stderr, "Summit security keys: %s\n", statusNameHaiku(status));
    SecurityKeyEventHaiku event { SecurityKeyEventHaiku::Kind::StatusChanged };
    event.status = status;
    post(WTF::move(event));
}

void SecurityKeyRequestHaiku::requestPin(uint64_t retries, CompletionHandler<void(const WTF::String&)>&& handler)
{
    if (m_stopped || m_completed) {
        handler(nullString());
        return;
    }
    if (auto previous = std::exchange(m_pinHandler, WTF::move(handler)))
        previous(nullString());
    std::fprintf(stderr, "Summit security keys: the key wants its PIN (%llu tries left)\n", static_cast<unsigned long long>(retries));
    SecurityKeyEventHaiku event { SecurityKeyEventHaiku::Kind::PinRequested };
    event.retries = retries;
    // A wrong PIN comes back as a new request for it: say so.
    if (m_lastStatus == WebAuthenticationStatus::PinInvalid)
        event.status = m_lastStatus;
    m_lastStatus = std::nullopt;
    post(WTF::move(event));
}

void SecurityKeyRequestHaiku::requestNewPin(uint64_t minLength, CompletionHandler<void(const WTF::String&)>&& handler)
{
    if (m_stopped || m_completed) {
        handler(nullString());
        return;
    }
    if (auto previous = std::exchange(m_pinHandler, WTF::move(handler)))
        previous(nullString());
    std::fprintf(stderr, "Summit security keys: the key has no PIN; the site wants one (at least %llu characters)\n", static_cast<unsigned long long>(minLength));
    SecurityKeyEventHaiku event { SecurityKeyEventHaiku::Kind::NewPinRequested };
    event.minimumLength = minLength;
    if (m_lastStatus == WebAuthenticationStatus::PINTooShort || m_lastStatus == WebAuthenticationStatus::PINTooLong)
        event.status = m_lastStatus;
    m_lastStatus = std::nullopt;
    post(WTF::move(event));
}

void SecurityKeyRequestHaiku::selectAssertionResponse(Vector<Ref<AuthenticatorAssertionResponse>>&& responses, WebAuthenticationSource, CompletionHandler<void(AuthenticatorAssertionResponse*)>&& handler)
{
    if (m_stopped || m_completed || responses.isEmpty()) {
        handler(nullptr);
        return;
    }
    if (auto previous = std::exchange(m_accountHandler, WTF::move(handler)))
        previous(nullptr);
    m_accounts = WTF::move(responses);
    SecurityKeyEventHaiku event { SecurityKeyEventHaiku::Kind::AccountRequested };
    for (auto& response : m_accounts)
        event.accounts.append({ response->name(), response->displayName() });
    post(WTF::move(event));
}

void SecurityKeyRequestHaiku::decidePolicyForLocalAuthenticator(CompletionHandler<void(LocalAuthenticatorPolicy)>&& handler)
{
    // Upstream's local (Touch ID) authenticator only; never here.
    handler(LocalAuthenticatorPolicy::Disallow);
}

void SecurityKeyRequestHaiku::requestLAContextForUserVerification(CompletionHandler<void(LAContext *)>&& handler)
{
    handler(nullptr);
}

void SecurityKeyRequestHaiku::cancelRequest()
{
    if (m_stopped || m_completed)
        return;
    m_completed = true;
    SecurityKeyEventHaiku event { SecurityKeyEventHaiku::Kind::Completed };
    event.error = ExceptionData { ExceptionCode::NotAllowedError, "This request has been cancelled by the user."_s };
    post(WTF::move(event));
}

void SecurityKeyRequestHaiku::answerPin(const String& pin)
{
    if (auto handler = std::exchange(m_pinHandler, nullptr))
        handler(pin);
}

void SecurityKeyRequestHaiku::chooseAccount(int32_t account)
{
    auto handler = std::exchange(m_accountHandler, nullptr);
    if (!handler)
        return;
    auto accounts = std::exchange(m_accounts, { });
    if (account < 0 || static_cast<size_t>(account) >= accounts.size()) {
        handler(nullptr);
        return;
    }
    handler(accounts[account].ptr());
}

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
