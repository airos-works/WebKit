/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// The Web Authentication API on KunanyiOS. It is built because password
// managers extend it from their content scripts, which they can only do when
// the page really exposes `navigator.credentials` and `PublicKeyCredential`.
// Those extensions answer the page themselves and never reach this proxy.
//
// A request that does reach it is answered by the browser's own platform
// authenticator (#111): passkeys kept in the system key store
// (keystore_server), in the keyring "Summit passkeys", one generic key per
// passkey. The host application asks the user to create or use one
// (B_WEBKIT_PASSKEY_REQUESTED, BWebKitView::AnswerPasskeyRequest); a host
// that does not take those questions (BWebKitView::SetPasskeyRequests), or
// SUMMIT_PLATFORM_PASSKEYS=0, leaves the browser without an authenticator,
// and requests are declined the way a browser without one declines them.
//
// The authenticator makes ES256 (P-256) key pairs with OpenSSL, attests with
// "none", and keeps every passkey discoverable (it stores the user handle and
// names). The user's confirmation in the browser's own prompt, or the choice
// of a passkey in its native autofill menu (conditional mediation), is the
// user's presence (UP); user verification (UV) is claimed only when the host
// verified the user for that answer (a fingerprint), and requests that
// require it go elsewhere (or fail) where the host cannot (BWebKitView::
// SetPasskeyRequests). Passkeys stay on this computer: backup eligibility and
// state are not set, and the signature counter is always zero. Each passkey
// also has a PRF secret (the prf extension, as CTAP2's hmac-secret) and may
// hold a large blob (largeBlob); relying parties' signals hide, show, rename
// or remove the passkeys they no longer accept.
//
// Beyond the RP ID rule, a site may name other origins allowed to use its
// passkeys (related origins, https://<rp id>/.well-known/webauthn); a page may
// make a passkey without a prompt right after the user signed in with a
// password saved in Summit (conditional create, which the host decides); and
// a frame of another origin than the page may sign in with a passkey when the
// page lets it (permissions policy "publickey-credentials-get", which the web
// process checked).
//
// Security keys (USB HID, CTAP2 or U2F) are offered alongside, through
// upstream's portable CTAP code (SecurityKeysHaiku.cpp, HidService on the
// WebHID device code): a modal request whose options allow a cross-platform
// authenticator is also given to every key plugged in while the prompt
// shows, and whichever the user uses answers the page. The host shows what a
// key needs (a touch, its PIN, a new PIN, a choice of account) and answers
// with BWebKitView::AnswerSecurityKey. A request for a security key only
// (authenticatorAttachment "cross-platform", or an allow list naming only
// USB) gets the security key prompt alone. SUMMIT_SECURITY_KEYS=0 turns them
// off; for tests, SUMMIT_WEBAUTHN_SOFT_KEY plays a working key in software
// and SUMMIT_WEBAUTHN_MOCK_HID upstream's mock key.

#include "config.h"
#include "WebAuthenticatorCoordinatorProxy.h"

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include "Connection.h"
#include "NetworkProcessProxy.h"
#include "FrameInfoData.h"
#include "SecurityKeysHaiku.h"
#include "ValidationProcedures.h"
#include "WebAuthenticationRequestData.h"
#include "WebAuthenticatorCoordinatorProxyMessages.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebViewPrivate.h"
#include "WebProcessProxy.h"
#if USE(SUMMIT)
#include <WebCore/CurlNetworkSettingsHaiku.h>
#endif
#include <JavaScriptCore/ArrayBuffer.h>
#include <WebCore/AllAcceptedCredentialsOptions.h>
#include <WebCore/AuthenticationExtensionsClientOutputs.h>
#include <WebCore/AuthenticatorAttachment.h>
#include <WebCore/AuthenticatorResponse.h>
#include <WebCore/AuthenticatorResponseData.h>
#include <WebCore/AuthenticatorTransport.h>
#include <WebCore/CurrentUserDetailsOptions.h>
#include <WebCore/ExceptionData.h>
#include <WebCore/MediationRequirement.h>
#include <WebCore/PublicKeyCredentialCreationOptions.h>
#include <WebCore/PublicKeyCredentialRequestOptions.h>
#include <WebCore/RegistrableDomain.h>
#include <WebCore/SecurityOrigin.h>
#include <WebCore/SecurityOriginData.h>
#include <WebCore/UnknownCredentialOptions.h>
#include <WebCore/UserVerificationRequirement.h>
#include <WebCore/WebAuthenticationConstants.h>
#include <WebCore/WebAuthenticationUtils.h>
#include <WebCore/WellKnownOriginList.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/Base64.h>

#include <DataIO.h>
#include <Key.h>
#include <KeyStore.h>
#include <Message.h>
#include <OS.h>
#include <algorithm>
#include <limits>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <curl/curl.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <string>
#include <unordered_map>
#include <vector>

// As upstream's Cocoa coordinator (8e1483499e): an origin the web process names is checked
// against the domains the sending process speaks for.
#define EXTRACT_WITH_MESSAGE_CHECK_COMPLETION(name, untrusted, completion, ...) \
    EXTRACT_WITH_MESSAGE_CHECK_BASE(connection, name, untrusted, completion, __VA_ARGS__)

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebAuthenticatorCoordinatorProxy);

namespace {

// SUMMIT_PLATFORM_PASSKEYS=0 turns the authenticator off: requests that no
// extension takes are declined, as before #111.
bool platformPasskeysEnabledHaiku()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_PLATFORM_PASSKEYS");
        return !value || std::strcmp(value, "0");
    }();
    return enabled;
}

// The spec asks for NotAllowedError whenever no authenticator can serve a
// request, so a page cannot tell from the error which authenticators exist.
ExceptionData noAuthenticatorAvailable()
{
    return ExceptionData { ExceptionCode::NotAllowedError, "No authenticator is available on this device."_s };
}

ExceptionData notAllowed(ASCIILiteral message)
{
    return ExceptionData { ExceptionCode::NotAllowedError, message };
}

// Each of the newer parts can be turned off on its own, should a site
// misbehave with it: SUMMIT_RELATED_ORIGINS=0 (only the RP ID rule),
// SUMMIT_PASSKEY_CONDITIONAL_CREATE=0 (conditional create() is declined),
// SUMMIT_PASSKEY_FRAMES=0 (frames of another origin are declined).
bool switchOnHaiku(const char* name)
{
    const char* value = std::getenv(name);
    return !value || std::strcmp(value, "0");
}

bool relatedOriginsEnabledHaiku()
{
    static const bool enabled = switchOnHaiku("SUMMIT_RELATED_ORIGINS");
    return enabled;
}

bool conditionalCreateEnabledHaiku()
{
    static const bool enabled = switchOnHaiku("SUMMIT_PASSKEY_CONDITIONAL_CREATE");
    return enabled;
}

bool crossOriginFramesEnabledHaiku()
{
    static const bool enabled = switchOnHaiku("SUMMIT_PASSKEY_FRAMES");
    return enabled;
}

ExceptionData relyingPartyMismatch()
{
    return ExceptionData { ExceptionCode::SecurityError, "The origin of the document is not authorized for the provided RP ID."_s };
}

// A request that reaches this coordinator was not taken by an extension (a
// password manager replaces navigator.credentials in the page). When the
// browser has no authenticator to offer, the page gets an error it shows as a
// failed passkey, and the browser window is told, so that the user learns why
// instead of a bare failure. Conditional-mediation requests, which pages make
// at load for passkey autofill, are not the user's doing and are left quiet.
void tellWindow(WebPageProxy* page, MediationRequirement mediation, bool create)
{
    if (!page || mediation == MediationRequirement::Conditional)
        return;
    if (auto* view = static_cast<WebView*>(page->pageClient()))
        view->notifyWebAuthnUnhandled(create);
}

std::string utf8Haiku(const String& string)
{
    auto utf8 = makeUTF8CString(string);
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.length());
}

std::vector<uint8_t> bytesHaiku(std::span<const uint8_t> span)
{
    return std::vector<uint8_t>(span.begin(), span.end());
}

Vector<uint8_t> vectorHaiku(const std::vector<uint8_t>& bytes)
{
    return Vector<uint8_t>(std::span<const uint8_t>(bytes.data(), bytes.size()));
}

// ---- The key store ------------------------------------------------------
// Runs on the passkey queue only: keystore_server may stop to ask the user
// whether Summit may use the keyring, which must not hold up the main thread.

constexpr const char* passkeyKeyringHaiku = "Summit passkeys";

// The largest blob a site may keep with a passkey (largeBlob). The spec asks
// authenticators for at least 1024 bytes.
constexpr size_t largeBlobLimitHaiku = 16 * 1024;

// One passkey as the key store keeps it: a generic key whose identifier is
// the relying party ID and whose secondary identifier is the credential ID
// in hexadecimal; its data is a flattened BMessage with the fields below
// (version, algorithm, credential_id, user_handle, user_name, display_name,
// origin, created, private_key, prf_secret, and when set large_blob and
// hidden).
struct StoredPasskeyHaiku {
    std::vector<uint8_t> credentialID;
    std::vector<uint8_t> userHandle;
    std::string userName;
    std::string displayName;
    // The site said it no longer accepts the passkey
    // (signalAllAcceptedCredentials): it is not offered until the site lists
    // it again.
    bool hidden { false };
    // Filled only where a signature is made: ECPrivateKey DER (RFC 5915), the
    // PRF secret (32 bytes; passkeys made before PRF have none) and the
    // large blob.
    std::vector<uint8_t> privateKey;
    std::vector<uint8_t> prfSecret;
    std::vector<uint8_t> largeBlob;
};

std::string hexHaiku(const std::vector<uint8_t>& bytes)
{
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(bytes.size() * 2);
    for (auto byte : bytes) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

std::vector<uint8_t> dataFieldHaiku(const BMessage& message, const char* name)
{
    const void* data = nullptr;
    ssize_t size = 0;
    if (message.FindData(name, B_RAW_TYPE, &data, &size) != B_OK || size <= 0)
        return { };
    auto* bytes = static_cast<const uint8_t*>(data);
    return std::vector<uint8_t>(bytes, bytes + size);
}

bool readRecordHaiku(const BKey& key, BMessage& record)
{
    if (!key.Data())
        return false;
    BMemoryIO input(key.Data(), key.DataLength());
    return record.Unflatten(&input) == B_OK;
}

bool readPasskeyHaiku(const BKey& key, StoredPasskeyHaiku& passkey, bool withSecrets)
{
    BMessage record;
    if (!readRecordHaiku(key, record))
        return false;
    passkey.credentialID = dataFieldHaiku(record, "credential_id");
    passkey.userHandle = dataFieldHaiku(record, "user_handle");
    passkey.userName = record.GetString("user_name", "");
    passkey.displayName = record.GetString("display_name", "");
    passkey.hidden = record.GetBool("hidden", false);
    if (withSecrets) {
        passkey.privateKey = dataFieldHaiku(record, "private_key");
        passkey.prfSecret = dataFieldHaiku(record, "prf_secret");
        passkey.largeBlob = dataFieldHaiku(record, "large_blob");
    }
    bool es256 = record.GetInt32("algorithm", 0) == COSE::ES256;
    // The record's own copy of the secrets goes with it.
    record.MakeEmpty();
    return es256 && !passkey.credentialID.empty();
}

// The relying party's passkeys, in the order they were saved, hidden ones
// included. A keyring that does not exist yet has none; one Summit may not
// use answers B_NOT_ALLOWED.
status_t storedPasskeysHaiku(const std::string& rpID, std::vector<StoredPasskeyHaiku>& passkeys)
{
    BKeyStore store;
    uint32 cookie = 0;
    BKey key;
    status_t status;
    while ((status = store.GetNextKey(passkeyKeyringHaiku, B_KEY_TYPE_GENERIC, B_KEY_PURPOSE_WEB, cookie, key)) == B_OK) {
        if (!key.Identifier() || rpID != key.Identifier())
            continue;
        StoredPasskeyHaiku passkey;
        if (readPasskeyHaiku(key, passkey, false))
            passkeys.push_back(std::move(passkey));
        if (passkeys.size() >= 1000)
            break;
    }
    return status == B_NOT_ALLOWED ? status : B_OK;
}

// Keys are found by enumerating the keyring rather than with GetKey:
// keystore_server asks the user once per kind of access, and this keeps
// reading passkeys to one question.
status_t findPasskeyKeyHaiku(BKeyStore& store, const std::string& rpID, const std::vector<uint8_t>& credentialID, BKey& found)
{
    uint32 cookie = 0;
    const std::string secondary = hexHaiku(credentialID);
    status_t status;
    while ((status = store.GetNextKey(passkeyKeyringHaiku, B_KEY_TYPE_GENERIC, B_KEY_PURPOSE_WEB, cookie, found)) == B_OK) {
        if (found.Identifier() && found.SecondaryIdentifier() && rpID == found.Identifier() && secondary == found.SecondaryIdentifier())
            return B_OK;
    }
    return status == B_NOT_ALLOWED ? status : B_ENTRY_NOT_FOUND;
}

status_t secretsHaiku(const std::string& rpID, const std::vector<uint8_t>& credentialID, StoredPasskeyHaiku& passkey)
{
    BKeyStore store;
    BKey key;
    if (status_t status = findPasskeyKeyHaiku(store, rpID, credentialID, key); status != B_OK)
        return status;
    if (!readPasskeyHaiku(key, passkey, true) || passkey.credentialID != credentialID || passkey.privateKey.empty())
        return B_BAD_DATA;
    return B_OK;
}

BKey* keyForRecordHaiku(const std::string& rpID, const std::vector<uint8_t>& credentialID, const BMessage& record)
{
    BMallocIO flat;
    if (record.Flatten(&flat) != B_OK)
        return nullptr;
    auto* key = new BKey(B_KEY_PURPOSE_WEB, rpID.c_str(), hexHaiku(credentialID).c_str(),
        static_cast<const uint8*>(flat.Buffer()), flat.BufferLength());
    // The flattened record holds the private key: clear our copy of it.
    OPENSSL_cleanse(const_cast<void*>(flat.Buffer()), flat.BufferLength());
    return key;
}

// The key store has no update: a changed passkey is removed and added again,
// and put back as it was when adding fails. change edits the record and
// says whether it changed anything.
template<typename Change>
status_t rewritePasskeyHaiku(const std::string& rpID, const std::vector<uint8_t>& credentialID, Change&& change)
{
    BKeyStore store;
    BKey old;
    if (status_t status = findPasskeyKeyHaiku(store, rpID, credentialID, old); status != B_OK)
        return status;
    BMessage record;
    if (!readRecordHaiku(old, record))
        return B_BAD_DATA;
    if (!change(record))
        return B_OK;
    std::unique_ptr<BKey> updated(keyForRecordHaiku(rpID, credentialID, record));
    record.MakeEmpty();
    if (!updated)
        return B_NO_MEMORY;
    status_t status = store.RemoveKey(passkeyKeyringHaiku, old);
    if (status != B_OK)
        return status;
    status = store.AddKey(passkeyKeyringHaiku, *updated);
    if (status != B_OK)
        store.AddKey(passkeyKeyringHaiku, old);
    return status;
}

status_t removePasskeyHaiku(const std::string& rpID, const std::vector<uint8_t>& credentialID)
{
    BKeyStore store;
    BKey key;
    if (status_t status = findPasskeyKeyHaiku(store, rpID, credentialID, key); status != B_OK)
        return status;
    return store.RemoveKey(passkeyKeyringHaiku, key);
}

// A site keeps one passkey per account (user handle): a new one replaces it,
// as Apple's LocalAuthenticator does.
status_t savePasskeyHaiku(const std::string& rpID, const std::string& origin, const StoredPasskeyHaiku& passkey)
{
    BMessage record;
    record.AddInt32("version", 1);
    record.AddInt32("algorithm", COSE::ES256);
    record.AddData("credential_id", B_RAW_TYPE, passkey.credentialID.data(), passkey.credentialID.size());
    record.AddData("user_handle", B_RAW_TYPE, passkey.userHandle.data(), passkey.userHandle.size());
    record.AddString("user_name", passkey.userName.c_str());
    record.AddString("display_name", passkey.displayName.c_str());
    record.AddString("origin", origin.c_str());
    record.AddInt64("created", real_time_clock_usecs());
    record.AddData("private_key", B_RAW_TYPE, passkey.privateKey.data(), passkey.privateKey.size());
    record.AddData("prf_secret", B_RAW_TYPE, passkey.prfSecret.data(), passkey.prfSecret.size());
    std::unique_ptr<BKey> key(keyForRecordHaiku(rpID, passkey.credentialID, record));
    record.MakeEmpty();
    if (!key)
        return B_NO_MEMORY;

    BKeyStore store;
    // The keyring is made on first use; it exists from then on.
    store.AddKeyring(passkeyKeyringHaiku);
    std::vector<std::unique_ptr<BKey>> replaced;
    {
        uint32 cookie = 0;
        BKey existingKey;
        while (store.GetNextKey(passkeyKeyringHaiku, B_KEY_TYPE_GENERIC, B_KEY_PURPOSE_WEB, cookie, existingKey) == B_OK) {
            StoredPasskeyHaiku existing;
            if (existingKey.Identifier() && rpID == existingKey.Identifier() && readPasskeyHaiku(existingKey, existing, false)
                && existing.userHandle == passkey.userHandle)
                replaced.push_back(std::make_unique<BKey>(existingKey));
        }
    }
    status_t status = store.AddKey(passkeyKeyringHaiku, *key);
    if (status == B_OK) {
        for (auto& old : replaced)
            store.RemoveKey(passkeyKeyringHaiku, *old);
    }
    return status;
}

// ---- Keys, signatures and PRF --------------------------------------------

struct NewKeyHaiku {
    std::vector<uint8_t> privateKey;
    std::vector<uint8_t> x;
    std::vector<uint8_t> y;
};

std::optional<NewKeyHaiku> generateKeyHaiku()
{
    EVP_PKEY* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    if (!key)
        return std::nullopt;
    std::optional<NewKeyHaiku> result;
    unsigned char point[1 + 2 * ES256FieldElementLength];
    size_t pointLength = 0;
    int derLength = i2d_PrivateKey(key, nullptr);
    if (EVP_PKEY_get_octet_string_param(key, OSSL_PKEY_PARAM_ENCODED_PUBLIC_KEY, point, sizeof(point), &pointLength) == 1
        && pointLength == sizeof(point) && point[0] == 4 && derLength > 0) {
        NewKeyHaiku newKey;
        newKey.privateKey.resize(derLength);
        unsigned char* out = newKey.privateKey.data();
        if (i2d_PrivateKey(key, &out) == derLength) {
            newKey.x.assign(point + 1, point + 1 + ES256FieldElementLength);
            newKey.y.assign(point + 1 + ES256FieldElementLength, point + sizeof(point));
            result = WTF::move(newKey);
        } else
            OPENSSL_cleanse(newKey.privateKey.data(), newKey.privateKey.size());
    }
    EVP_PKEY_free(key);
    return result;
}

// An ECDSA P-256 SHA-256 signature, DER encoded, as WebAuthn wants ES256.
std::vector<uint8_t> signHaiku(const std::vector<uint8_t>& privateKey, const std::vector<uint8_t>& message)
{
    const unsigned char* input = privateKey.data();
    EVP_PKEY* key = d2i_AutoPrivateKey(nullptr, &input, privateKey.size());
    if (!key)
        return { };
    std::vector<uint8_t> signature;
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    size_t length = 0;
    if (context && EVP_DigestSignInit(context, nullptr, EVP_sha256(), nullptr, key) == 1
        && EVP_DigestSign(context, nullptr, &length, message.data(), message.size()) == 1) {
        signature.resize(length);
        if (EVP_DigestSign(context, signature.data(), &length, message.data(), message.size()) == 1)
            signature.resize(length);
        else
            signature.clear();
    }
    EVP_MD_CTX_free(context);
    EVP_PKEY_free(key);
    return signature;
}

struct PRFValuesHaiku {
    std::vector<uint8_t> first;
    std::optional<std::vector<uint8_t>> second;
};

PRFValuesHaiku prfValuesHaiku(const AuthenticationExtensionsClientInputs::PRFValues& values)
{
    PRFValuesHaiku result { bytesHaiku(values.first.span()), std::nullopt };
    if (values.second)
        result.second = bytesHaiku(values.second->span());
    return result;
}

// The prf extension's output for one input, as a CTAP2 authenticator's
// hmac-secret computes it from the client's salt: HMAC-SHA-256(secret,
// SHA-256("WebAuthn PRF" || 0x00 || input)).
std::vector<uint8_t> prfHaiku(const std::vector<uint8_t>& secret, const std::vector<uint8_t>& input)
{
    static constexpr char label[] = "WebAuthn PRF";
    std::vector<uint8_t> salted(label, label + sizeof(label));
    salted.insert(salted.end(), input.begin(), input.end());
    unsigned char salt[32];
    unsigned saltLength = 0;
    unsigned char output[32];
    unsigned outputLength = 0;
    if (EVP_Digest(salted.data(), salted.size(), salt, &saltLength, EVP_sha256(), nullptr) != 1
        || !HMAC(EVP_sha256(), secret.data(), secret.size(), salt, saltLength, output, &outputLength))
        return { };
    return std::vector<uint8_t>(output, output + outputLength);
}

std::optional<PRFValuesHaiku> evaluatePRFHaiku(const std::vector<uint8_t>& secret, const std::optional<PRFValuesHaiku>& inputs)
{
    if (secret.empty() || !inputs)
        return std::nullopt;
    PRFValuesHaiku results { prfHaiku(secret, inputs->first), std::nullopt };
    if (inputs->second)
        results.second = prfHaiku(secret, *inputs->second);
    if (results.first.empty() || (results.second && results.second->empty()))
        return std::nullopt;
    return results;
}

Ref<ArrayBuffer> arrayBufferHaiku(std::span<const uint8_t> bytes)
{
    return ArrayBuffer::create(bytes);
}

AuthenticationExtensionsClientOutputs::PRFValues prfOutputHaiku(const PRFValuesHaiku& results)
{
    return { arrayBufferHaiku(results.first), results.second ? RefPtr<ArrayBuffer> { arrayBufferHaiku(*results.second) } : nullptr };
}

WorkQueue& passkeyQueueHaiku()
{
    static NeverDestroyed<Ref<WorkQueue>> queue = WorkQueue::create("Summit passkeys"_s);
    return queue.get();
}

// ---- Related origins -------------------------------------------------------
// WebAuthn Level 3 §5.11: an RP ID that is not the caller's registrable
// domain or a suffix of it is allowed when https://<rp id>/.well-known/webauthn
// lists the caller's origin in "origins" (at most five registrable domains
// are looked at: WebCore's findOriginInWellKnownList). Upstream fetches the
// list through the network process (WellKnownResourceFetcher), but the curl
// network session has no data tasks (NetworkSession::dataTaskWithRequest does
// nothing there), so it is fetched here with libcurl, off the main thread:
// https only (redirects too), no cookies or credentials, 10 seconds, 64 KiB.

WorkQueue& relatedOriginsQueueHaiku()
{
    static NeverDestroyed<Ref<WorkQueue>> queue = WorkQueue::create("Summit related origins"_s);
    return queue.get();
}

struct WellKnownResponseHaiku {
    long status { 0 };
    std::string mimeType;
    std::vector<uint8_t> body;
    std::string error;
};

size_t wellKnownWriteHaiku(char* data, size_t size, size_t count, void* context)
{
    auto& body = *static_cast<std::vector<uint8_t>*>(context);
    size_t length = size * count;
    // Too large: returning less than given stops the transfer.
    if (body.size() + length > defaultWellKnownMaxResourceSize)
        return 0;
    body.insert(body.end(), data, data + length);
    return length;
}

// Runs on the related-origins queue.
WellKnownResponseHaiku fetchWellKnownHaiku(const std::string& url, const std::string& userAgent, const WebCore::CurlNetworkSettingsHaiku& settings)
{
    WellKnownResponseHaiku response;
    CURL* handle = curl_easy_init();
    if (!handle) {
        response.error = "curl_easy_init failed";
        return response;
    }
    char errorBuffer[CURL_ERROR_SIZE] = { };
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(handle, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, errorBuffer);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, wellKnownWriteHaiku);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &response.body);
    if (!userAgent.empty())
        curl_easy_setopt(handle, CURLOPT_USERAGENT, userAgent.c_str());
    struct curl_slist* headers = curl_slist_append(nullptr, "Accept: application/json");
    // The page's session's proxy, secure DNS and GPC (#325, #329, #338):
    // a private window's or a container's, not the profile's.
    curl_slist* resolve = settings.applyToPlainHandle(handle, URL { String::fromUTF8(url.c_str()) }, headers);
    curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
    CURLcode code = curl_easy_perform(handle);
    if (code == CURLE_OK) {
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &response.status);
        char* type = nullptr;
        if (curl_easy_getinfo(handle, CURLINFO_CONTENT_TYPE, &type) == CURLE_OK && type) {
            // The MIME type without its parameters ("; charset=utf-8").
            std::string mimeType(type);
            mimeType = mimeType.substr(0, mimeType.find(';'));
            while (!mimeType.empty() && (mimeType.back() == ' ' || mimeType.back() == '\t'))
                mimeType.pop_back();
            response.mimeType = WTF::move(mimeType);
        }
    } else {
        response.error = *errorBuffer ? errorBuffer : curl_easy_strerror(code);
        response.body.clear();
    }
    curl_slist_free_all(resolve);
    curl_slist_free_all(headers);
    curl_easy_cleanup(handle);
    return response;
}

// Answers whether the caller may use the RP ID: at once when it is the
// caller's registrable domain or a suffix of it (WebKit's rule), else after
// the site's related-origins list was fetched. The handler gets an exception,
// or nothing; main thread.
void checkRelyingPartyHaiku(const SecurityOriginData& callerOrigin, const String& rpID, WebPageProxy& page, CompletionHandler<void(std::optional<ExceptionData>&&)>&& handler)
{
    Ref origin = callerOrigin.securityOrigin();
    if (origin->isMatchingRegistrableDomainSuffix(rpID))
        return handler(std::nullopt);
    // Only for a secure caller, and an RP ID that is a domain (wellKnownURL
    // also refuses ports, paths and credentials).
    if (!relatedOriginsEnabledHaiku() || !origin->isPotentiallyTrustworthy() || callerOrigin.isOpaque() || URL::hostIsIPAddress(rpID))
        return handler(relyingPartyMismatch());
    // The list is fetched with the page's own session's network settings;
    // never in a Tor session (a page would choose a host to contact), nor
    // for a session without settings.
    auto json = NetworkProcessProxy::networkSettingsJSONHaiku(page.sessionID());
    RefPtr settings = json.isEmpty() ? nullptr : WebCore::CurlNetworkSettingsHaiku::create(page.sessionID().toUInt64(), !page.sessionID().isEphemeral(), json);
    if (!settings || settings->isTorHaiku())
        return handler(relyingPartyMismatch());
    auto userAgent = page.userAgent();
    URL url = wellKnownURL(rpID, "/.well-known/webauthn"_s);
    if (!url.isValid())
        return handler(relyingPartyMismatch());
    relatedOriginsQueueHaiku().dispatch([url = utf8Haiku(url.string()), userAgent = utf8Haiku(userAgent), settings = settings.releaseNonNull(), callerOrigin = callerOrigin.isolatedCopy(), rpID = rpID.isolatedCopy(), handler = WTF::move(handler)]() mutable {
        auto response = fetchWellKnownHaiku(url, userAgent, settings);
        RunLoop::mainSingleton().dispatch([response = WTF::move(response), callerOrigin = WTF::move(callerOrigin), rpID = WTF::move(rpID), handler = WTF::move(handler)]() mutable {
            auto caller = utf8Haiku(callerOrigin.toString());
            auto rp = utf8Haiku(rpID);
            if (!response.error.empty()) {
                std::fprintf(stderr, "Summit passkeys: related origins of %s for %s: %s\n", rp.c_str(), caller.c_str(), response.error.c_str());
                return handler(relyingPartyMismatch());
            }
            if (!isWellKnownResponseAcceptable(response.status, String::fromUTF8(response.mimeType.c_str()))) {
                std::fprintf(stderr, "Summit passkeys: related origins of %s for %s: HTTP %ld, %s\n", rp.c_str(), caller.c_str(),
                    response.status, response.mimeType.empty() ? "no type" : response.mimeType.c_str());
                return handler(relyingPartyMismatch());
            }
            auto found = findOriginInWellKnownList(callerOrigin, std::span<const uint8_t>(response.body.data(), response.body.size()), "origins"_s);
            std::fprintf(stderr, "Summit passkeys: related origins of %s for %s: %s\n", rp.c_str(), caller.c_str(),
                found == WellKnownOriginListResult::Found ? "listed" : found == WellKnownOriginListResult::Malformed ? "malformed list" : "not listed");
            if (found != WellKnownOriginListResult::Found)
                return handler(relyingPartyMismatch());
            handler(std::nullopt);
        });
    });
}

// ---- Requests waiting for the user ---------------------------------------

struct PasskeyRequestHaiku {
    const WebAuthenticatorCoordinatorProxy* owner { nullptr };
    WeakPtr<WebPageProxy> page;
    std::optional<FrameIdentifier> frame;
    RequestCompletionHandler handler;
    bool create { false };
    // get() with mediation "conditional": the passkeys are offered in the
    // sign-in field's autofill, and the request waits, without a timeout,
    // until one is chosen, the page aborts it or the frame goes away.
    // create() with it: the host makes the passkey without a prompt when the
    // user just signed in with a saved password, and declines otherwise;
    // the passkey's flags then claim neither presence nor verification.
    bool conditional { false };
    // The site requires user verification, and the host verified the user
    // for the answer (a fingerprint): only then is the UV flag set. A click
    // on the browser's sheet is presence, not verification (#422).
    bool verificationRequired { false };
    bool userVerified { false };
    // The host was asked (B_WEBKIT_PASSKEY_REQUESTED) and must be told when
    // the request goes away without its answer.
    bool asked { false };
    // The user answered and a key is being made or used, off the main
    // thread; the request completes with that work's result, whatever else
    // happens meanwhile (an abort or the timeout).
    bool working { false };
    std::string rpID;
    std::string origin;
    // get() from a frame of another origin than the page: the page's
    // (top-level) origin, which the host shows and clientDataJSON names.
    std::string topOrigin;
    RefPtr<ArrayBuffer> clientDataJSON;
    Vector<uint8_t> clientDataHash;
    // create()
    std::vector<uint8_t> userHandle;
    std::string userName;
    std::string displayName;
    bool excluded { false };
    bool credProps { false };
    bool largeBlobSupport { false };
    // Extensions: prf asked for (create: whether it is enabled), its inputs,
    // and get()'s inputs for particular passkeys (evalByCredential).
    bool prf { false };
    std::optional<PRFValuesHaiku> prfEval;
    std::vector<std::pair<std::vector<uint8_t>, PRFValuesHaiku>> prfByCredential;
    bool largeBlobRead { false };
    std::optional<std::vector<uint8_t>> largeBlobWrite;
    // get(): the passkeys offered, in the host's order.
    std::vector<StoredPasskeyHaiku> candidates;
    // Summit's own passkeys are offered. Not when the site asks for a
    // security key only, or for algorithms other than ES256.
    bool platform { true };
    // The request's security keys, looked for while the host asks (#111):
    // started with the prompt, stopped when the request ends or the user
    // chose one of Summit's passkeys.
    RefPtr<SecurityKeyRequestHaiku> securityKeys;
};

std::unordered_map<uint64_t, PasskeyRequestHaiku>& passkeyRequestsHaiku()
{
    static NeverDestroyed<std::unordered_map<uint64_t, PasskeyRequestHaiku>> requests;
    return requests.get();
}

WebView* webViewHaiku(WebPageProxy* page)
{
    return page ? static_cast<WebView*>(page->pageClient()) : nullptr;
}

// Ends a request without an answer from the user: its prompt or autofill
// offer goes away.
void finishPasskeyRequestHaiku(uint64_t identifier, const ExceptionData& exception)
{
    auto entry = passkeyRequestsHaiku().find(identifier);
    if (entry == passkeyRequestsHaiku().end() || entry->second.working)
        return;
    auto found = passkeyRequestsHaiku().extract(entry);
    auto& request = found.mapped();
    if (request.asked) {
        if (auto* view = webViewHaiku(request.page.get())) {
            BMessage message(B_WEBKIT_PASSKEY_REQUESTED);
            message.AddUInt64("identifier", identifier);
            message.AddBool("withdrawn", true);
            view->sendPasskeyRequest(message);
        }
    }
    request.handler({ }, AuthenticatorAttachment::Platform, exception);
}

// WebAuthn's timeout option, within reason: the prompt waits for the user,
// not for the page.
Seconds passkeyTimeoutHaiku(std::optional<unsigned> milliseconds)
{
    constexpr Seconds defaultTimeout = 5_min;
    if (!milliseconds)
        return defaultTimeout;
    return std::clamp(Seconds::fromMilliseconds(*milliseconds), 30_s, 10_min);
}

uint64_t addPasskeyRequestHaiku(PasskeyRequestHaiku&& request, std::optional<Seconds> timeout)
{
    static uint64_t lastIdentifier;
    uint64_t identifier = ++lastIdentifier;
    passkeyRequestsHaiku().emplace(identifier, WTF::move(request));
    if (timeout) {
        RunLoop::mainSingleton().dispatchAfter(*timeout, [identifier] {
            finishPasskeyRequestHaiku(identifier, notAllowed("The request timed out."_s));
        });
    }
    return identifier;
}

// The host asks the user (B_WEBKIT_PASSKEY_REQUESTED). Fields: "view",
// "identifier", "create" (bool), "conditional" (bool), "rp_id", "origin",
// "top_origin" (a frame of another origin than the page asks);
// for create(), "user_name", "user_display_name" and "exists" (bool: one of
// the passkeys the site excludes is saved here, so none is made) and
// "replaces" (bool: a passkey of the same account is saved here and the new
// one replaces it); for get(), one "account_name" and "account_display_name"
// per passkey the user may choose (none: Summit keeps no passkey the site
// accepts).
void askHostHaiku(uint64_t identifier)
{
    auto found = passkeyRequestsHaiku().find(identifier);
    if (found == passkeyRequestsHaiku().end())
        return;
    auto& request = found->second;
    BMessage message(B_WEBKIT_PASSKEY_REQUESTED);
    message.AddUInt64("identifier", identifier);
    message.AddBool("create", request.create);
    message.AddBool("conditional", request.conditional);
    message.AddString("rp_id", request.rpID.c_str());
    message.AddString("origin", request.origin.c_str());
    if (!request.topOrigin.empty())
        message.AddString("top_origin", request.topOrigin.c_str());
    // A security key may answer too ("security_key"); "platform" false: only
    // a security key may (no passkey of Summit's is offered or made).
    message.AddBool("security_key", !!request.securityKeys);
    message.AddBool("platform", request.platform);
    if (request.create) {
        message.AddString("user_name", request.userName.c_str());
        message.AddString("user_display_name", request.displayName.c_str());
        message.AddBool("exists", request.excluded);
        bool replaces = false;
        for (auto& passkey : request.candidates)
            replaces |= passkey.userHandle == request.userHandle;
        message.AddBool("replaces", replaces && !request.excluded);
        request.candidates.clear();
    } else {
        for (auto& passkey : request.candidates) {
            message.AddString("account_name", passkey.userName.c_str());
            message.AddString("account_display_name", passkey.displayName.c_str());
        }
    }
    auto* view = webViewHaiku(request.page.get());
    if (!view || !view->sendPasskeyRequest(message)) {
        finishPasskeyRequestHaiku(identifier, noAuthenticatorAvailable());
        return;
    }
    request.asked = true;
    // The keys are asked while the prompt shows: a key answers only once it
    // is touched (or its PIN given), so the user chooses by using it.
    if (request.securityKeys)
        protect(request.securityKeys)->start();
}

// The request's work is done: it leaves the table, to be answered.
std::optional<PasskeyRequestHaiku> takePasskeyRequestHaiku(uint64_t identifier)
{
    auto found = passkeyRequestsHaiku().extract(identifier);
    if (found.empty())
        return std::nullopt;
    return WTF::move(found.mapped());
}

// Only plain data crosses to the passkey queue and back; the request (its
// completion handler, page and buffers) stays on the main thread.
void completeCreateHaiku(uint64_t identifier, const PasskeyRequestHaiku& request)
{
    StoredPasskeyHaiku passkey;
    passkey.userHandle = request.userHandle;
    passkey.userName = request.userName;
    passkey.displayName = request.displayName;
    passkeyQueueHaiku().dispatch([identifier, rpID = request.rpID, origin = request.origin, passkey = WTF::move(passkey), prfEval = request.prfEval]() mutable {
        passkey.credentialID.resize(16);
        passkey.prfSecret.resize(32);
        std::optional<NewKeyHaiku> newKey;
        std::optional<PRFValuesHaiku> prfResults;
        status_t status = B_ERROR;
        if (RAND_bytes(passkey.credentialID.data(), passkey.credentialID.size()) == 1
            && RAND_bytes(passkey.prfSecret.data(), passkey.prfSecret.size()) == 1)
            newKey = generateKeyHaiku();
        if (newKey) {
            passkey.privateKey = WTF::move(newKey->privateKey);
            status = savePasskeyHaiku(rpID, origin, passkey);
            if (status == B_OK)
                prfResults = evaluatePRFHaiku(passkey.prfSecret, prfEval);
            OPENSSL_cleanse(passkey.privateKey.data(), passkey.privateKey.size());
            OPENSSL_cleanse(passkey.prfSecret.data(), passkey.prfSecret.size());
        }
        RunLoop::mainSingleton().dispatch([identifier, status, credentialID = WTF::move(passkey.credentialID), newKey = WTF::move(newKey), prfResults = WTF::move(prfResults)]() mutable {
            auto request = takePasskeyRequestHaiku(identifier);
            if (!request)
                return;
            if (status != B_OK || !newKey) {
                request->handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::UnknownError,
                    status == B_NOT_ALLOWED ? "Summit may not use the key store."_s : "The passkey could not be saved."_s });
                return;
            }
            auto credential = vectorHaiku(credentialID);
            auto coseKey = encodeES256PublicKeyAsCBOR(vectorHaiku(newKey->x), vectorHaiku(newKey->y));
            // No AAGUID: attestation "none" says nothing about the authenticator.
            Vector<uint8_t> aaguid(std::span<const uint8_t>(std::array<uint8_t, aaguidLength> { }));
            // A conditional create() had no gesture or confirmation for this
            // passkey (the host made it after a password sign-in): UP and UV
            // stay clear, as the spec has it for conditional creation.
            uint8_t flags = WebAuthn::attestedCredentialDataIncludedFlag;
            if (!request->conditional)
                flags |= WebAuthn::userPresenceFlag | (request->userVerified ? WebAuthn::userVerifiedFlag : 0);
            auto authData = buildAuthData(String::fromUTF8(request->rpID.c_str()), flags, 0, buildAttestedCredentialData(aaguid, credential, coseKey));
            auto attestationObject = buildAttestationObject(WTF::move(authData), String { emptyString() }, { }, AttestationConveyancePreference::None);

            AuthenticatorResponseData response;
            response.isAuthenticatorAttestationResponse = true;
            response.rawId = arrayBufferHaiku(credential.span());
            response.attestationObject = arrayBufferHaiku(attestationObject.span());
            response.clientDataJSON = WTF::move(request->clientDataJSON);
            response.transports = { AuthenticatorTransport::Internal };
            if (request->credProps || request->prf || request->largeBlobSupport) {
                AuthenticationExtensionsClientOutputs outputs;
                if (request->credProps)
                    outputs.credProps = CredentialPropertiesOutput { true };
                // Every passkey has a PRF secret; the results come at once
                // when the site gave inputs.
                if (request->prf) {
                    AuthenticationExtensionsClientOutputs::PRFOutputs prf;
                    prf.enabled = true;
                    if (prfResults)
                        prf.results = prfOutputHaiku(*prfResults);
                    outputs.prf = WTF::move(prf);
                }
                if (request->largeBlobSupport)
                    outputs.largeBlob = AuthenticationExtensionsClientOutputs::LargeBlobOutputs { true, nullptr, std::nullopt };
                response.extensionOutputs = WTF::move(outputs);
            }
            request->handler(response, AuthenticatorAttachment::Platform, { });
        });
    });
}

void completeGetHaiku(uint64_t identifier, const PasskeyRequestHaiku& request, size_t choice)
{
    const auto& passkey = request.candidates[choice];
    uint8_t flags = WebAuthn::userPresenceFlag | (request.userVerified ? WebAuthn::userVerifiedFlag : 0);
    auto authData = buildAuthData(String::fromUTF8(request.rpID.c_str()), flags, 0, { });
    std::vector<uint8_t> signedData(authData.begin(), authData.end());
    signedData.insert(signedData.end(), request.clientDataHash.begin(), request.clientDataHash.end());
    // evalByCredential's inputs for the passkey chosen, else eval's.
    std::optional<PRFValuesHaiku> prfInputs = request.prfEval;
    for (auto& [credentialID, values] : request.prfByCredential) {
        if (credentialID == passkey.credentialID)
            prfInputs = values;
    }
    passkeyQueueHaiku().dispatch([identifier, rpID = request.rpID, credentialID = passkey.credentialID, userHandle = passkey.userHandle,
        authData = bytesHaiku(authData.span()), signedData = WTF::move(signedData), prfInputs = WTF::move(prfInputs),
        largeBlobRead = request.largeBlobRead, largeBlobWrite = request.largeBlobWrite]() mutable {
        StoredPasskeyHaiku secrets;
        status_t status = secretsHaiku(rpID, credentialID, secrets);
        std::vector<uint8_t> signature;
        std::optional<PRFValuesHaiku> prfResults;
        std::optional<std::vector<uint8_t>> blob;
        std::optional<bool> written;
        if (status == B_OK) {
            signature = signHaiku(secrets.privateKey, signedData);
            prfResults = evaluatePRFHaiku(secrets.prfSecret, prfInputs);
            if (largeBlobRead && !secrets.largeBlob.empty())
                blob = secrets.largeBlob;
            OPENSSL_cleanse(secrets.privateKey.data(), secrets.privateKey.size());
            OPENSSL_cleanse(secrets.prfSecret.data(), secrets.prfSecret.size());
        }
        // A blob is written only once the passkey has signed: the user chose
        // it for this site.
        if (!signature.empty() && largeBlobWrite) {
            written = largeBlobWrite->size() <= largeBlobLimitHaiku
                && rewritePasskeyHaiku(rpID, credentialID, [&](BMessage& record) {
                    record.RemoveName("large_blob");
                    if (!largeBlobWrite->empty())
                        record.AddData("large_blob", B_RAW_TYPE, largeBlobWrite->data(), largeBlobWrite->size());
                    return true;
                }) == B_OK;
        }
        RunLoop::mainSingleton().dispatch([identifier, credentialID = WTF::move(credentialID), userHandle = WTF::move(userHandle),
            authData = WTF::move(authData), signature = WTF::move(signature), status, prfResults = WTF::move(prfResults),
            blob = WTF::move(blob), written]() mutable {
            auto request = takePasskeyRequestHaiku(identifier);
            if (!request)
                return;
            if (signature.empty()) {
                request->handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::UnknownError,
                    status == B_NOT_ALLOWED ? "Summit may not use the key store."_s : "The passkey could not be used."_s });
                return;
            }
            AuthenticatorResponseData response;
            response.rawId = arrayBufferHaiku(credentialID);
            response.authenticatorData = arrayBufferHaiku(authData);
            response.signature = arrayBufferHaiku(signature);
            response.userHandle = arrayBufferHaiku(userHandle);
            response.clientDataJSON = WTF::move(request->clientDataJSON);
            if (prfResults || request->largeBlobRead || request->largeBlobWrite) {
                AuthenticationExtensionsClientOutputs outputs;
                if (prfResults) {
                    AuthenticationExtensionsClientOutputs::PRFOutputs prf;
                    prf.results = prfOutputHaiku(*prfResults);
                    outputs.prf = WTF::move(prf);
                }
                if (request->largeBlobRead || request->largeBlobWrite) {
                    AuthenticationExtensionsClientOutputs::LargeBlobOutputs largeBlob;
                    if (blob)
                        largeBlob.blob = arrayBufferHaiku(*blob);
                    largeBlob.written = written;
                    outputs.largeBlob = WTF::move(largeBlob);
                }
                response.extensionOutputs = WTF::move(outputs);
            }
            request->handler(response, AuthenticatorAttachment::Platform, { });
        });
    });
}

// The calling frame's origin, as the UI process knows the frame's document (FrameInfoData no longer
// carries one from the web process, upstream f78ffea236).
static SecurityOriginData callerOriginHaiku(FrameIdentifier frameID)
{
    RefPtr frame = WebFrameProxy::webFrame(frameID);
    return frame ? frame->documentSecurityOriginData() : SecurityOriginData { };
}

// The check a request passes before anything else: the frame is the one the
// web process names. The relying party ID is checked after it
// (checkRelyingPartyHaiku). An exception, or nothing.
std::optional<ExceptionData> validateFrameHaiku(IPC::Connection& connection, FrameIdentifier frameID, const FrameInfoData& frameInfo)
{
    RefPtr frame = WebFrameProxy::webFrame(frameID);
    if (!frame)
        return ExceptionData { ExceptionCode::InvalidStateError, "The frame is gone."_s };
    // The origin is the UI process's own (callerOriginHaiku): nothing the web process reports to check.
    UNUSED_PARAM(connection);
    UNUSED_PARAM(frameInfo);
    return std::nullopt;
}

// Requests whose relying party is being checked (a fetch of related origins
// may take seconds), by token: an abort (cancel()) or the coordinator going
// away ends them at once, and the check's result then finds nothing to do.
struct RelyingPartyCheckHaiku {
    const WebAuthenticatorCoordinatorProxy* owner { nullptr };
    RequestCompletionHandler handler;
};

std::unordered_map<uint64_t, RelyingPartyCheckHaiku>& relyingPartyChecksHaiku()
{
    static NeverDestroyed<std::unordered_map<uint64_t, RelyingPartyCheckHaiku>> checks;
    return checks.get();
}

uint64_t addRelyingPartyCheckHaiku(const WebAuthenticatorCoordinatorProxy* owner, RequestCompletionHandler&& handler)
{
    static uint64_t lastToken;
    uint64_t token = ++lastToken;
    relyingPartyChecksHaiku().emplace(token, RelyingPartyCheckHaiku { owner, WTF::move(handler) });
    return token;
}

std::optional<RequestCompletionHandler> takeRelyingPartyCheckHaiku(uint64_t token)
{
    auto found = relyingPartyChecksHaiku().extract(token);
    if (found.empty())
        return std::nullopt;
    return WTF::move(found.mapped().handler);
}

// The host asks the user about this view's requests (SetPasskeyRequests).
bool hostAsksHaiku(WebPageProxy* page)
{
    auto* view = webViewHaiku(page);
    return view && view->takesPasskeyRequests();
}

// The host verifies the user (a fingerprint) before it confirms a passkey.
static bool hostVerifiesUsersHaiku(WebPageProxy* page)
{
    auto* view = webViewHaiku(page);
    return view && view->verifiesPasskeyUsers();
}

// Summit's own passkeys are offered for the view.
bool takesPasskeyRequestsHaiku(WebPageProxy* page)
{
    return platformPasskeysEnabledHaiku() && hostAsksHaiku(page);
}

// Security keys are offered for the view.
bool takesSecurityKeysHaiku(WebPageProxy* page)
{
    return SecurityKeyRequestHaiku::enabled() && hostAsksHaiku(page);
}

// What may answer a get(), from its allow list, as upstream's
// AuthenticatorManager collects transports: without a list, or with an entry
// that names no transport, any authenticator; otherwise those the entries
// name (USB for security keys, "internal" for this computer's passkeys).
bool allowListAcceptsHaiku(const Vector<PublicKeyCredentialDescriptor>& allowCredentials, AuthenticatorTransport transport)
{
    if (allowCredentials.isEmpty())
        return true;
    for (auto& descriptor : allowCredentials) {
        if (descriptor.transports.isEmpty() || descriptor.transports.contains(transport))
            return true;
    }
    return false;
}

// ---- Signals ---------------------------------------------------------------

// A signal changes Summit's passkeys only for the site the page shows: the
// web process names the origin, which must be a secure one of the main
// frame's site, and the relying party ID must be its registrable domain or
// a suffix of it (the web process checked that too).
bool signalAllowedHaiku(WebPageProxy* page, const SecurityOriginData& origin, const String& rpID)
{
    if (!page || !takesPasskeyRequestsHaiku(page))
        return false;
    Ref securityOrigin = origin.securityOrigin();
    if (!securityOrigin->isPotentiallyTrustworthy() || !securityOrigin->isMatchingRegistrableDomainSuffix(rpID))
        return false;
    URL mainFrameURL { page->currentURL() };
    return mainFrameURL.protocolIsInHTTPFamily() && RegistrableDomain { mainFrameURL } == RegistrableDomain { origin };
}

struct SignalChangesHaiku {
    int32 removed { 0 };
    int32 hidden { 0 };
    int32 restored { 0 };
    int32 renamed { 0 };
};

// The pages whose signals are being carried out, by token: the page stays
// on the main thread while the key store changes.
std::unordered_map<uint64_t, WeakPtr<WebPageProxy>>& signalPagesHaiku()
{
    static NeverDestroyed<std::unordered_map<uint64_t, WeakPtr<WebPageProxy>>> pages;
    return pages.get();
}

// The window says what a site changed (B_WEBKIT_PASSKEYS_CHANGED).
void tellWindowAboutSignalHaiku(WebPageProxy* page, const std::string& rpID, const SignalChangesHaiku& changes)
{
    if (!changes.removed && !changes.hidden && !changes.restored && !changes.renamed)
        return;
    auto* view = webViewHaiku(page);
    if (!view)
        return;
    BMessage message(B_WEBKIT_PASSKEYS_CHANGED);
    message.AddString("rp_id", rpID.c_str());
    message.AddInt32("removed", changes.removed);
    message.AddInt32("hidden", changes.hidden);
    message.AddInt32("restored", changes.restored);
    message.AddInt32("renamed", changes.renamed);
    view->sendPasskeyRequest(message);
}

// The page's promise is answered at once, as the spec asks (a site learns
// nothing about the passkeys from it); the key store changes after.
template<typename Work>
void runSignalHaiku(WebPageProxy* page, std::string rpID, Work&& work)
{
    static uint64_t lastToken;
    uint64_t token = ++lastToken;
    signalPagesHaiku().emplace(token, page);
    passkeyQueueHaiku().dispatch([token, rpID = WTF::move(rpID), work = WTF::move(work)]() mutable {
        SignalChangesHaiku changes = work(rpID);
        RunLoop::mainSingleton().dispatch([token, rpID = WTF::move(rpID), changes]() mutable {
            auto page = signalPagesHaiku().extract(token);
            if (!page.empty())
                tellWindowAboutSignalHaiku(page.mapped().get(), rpID, changes);
        });
    });
}

} // namespace

// ---- Security keys -------------------------------------------------------

namespace {

const char* statusFieldHaiku(WebAuthenticationStatus status)
{
    switch (status) {
    case WebAuthenticationStatus::NoCredentialsFound: return "no_credentials";
    case WebAuthenticationStatus::PinBlocked: return "pin_blocked";
    case WebAuthenticationStatus::PinAuthBlocked: return "pin_auth_blocked";
    case WebAuthenticationStatus::PinInvalid: return "pin_invalid";
    case WebAuthenticationStatus::KeyStoreFull: return "key_store_full";
    case WebAuthenticationStatus::PINTooShort: return "pin_too_short";
    case WebAuthenticationStatus::PINTooLong: return "pin_too_long";
    case WebAuthenticationStatus::PINSuccessful: return "pin_accepted";
    default: return "other";
    }
}

// What a request's security keys did (SecurityKeyRequestHaiku). A key's
// answer ends the request, as the user's choice in the prompt does; the rest
// is for the host to show, as a B_WEBKIT_PASSKEY_REQUESTED with
// "identifier" and "security_key_state".
void securityKeyEventHaiku(uint64_t identifier, SecurityKeyEventHaiku&& event)
{
    auto found = passkeyRequestsHaiku().find(identifier);
    // The user chose one of Summit's passkeys meanwhile: that answers.
    if (found == passkeyRequestsHaiku().end() || found->second.working)
        return;
    auto* view = webViewHaiku(found->second.page.get());
    if (event.kind == SecurityKeyEventHaiku::Kind::Completed) {
        auto request = takePasskeyRequestHaiku(identifier);
        String error = event.error ? event.error->message : String();
        std::fprintf(stderr, "Summit passkeys: request %llu answered by a security key%s%s\n", static_cast<unsigned long long>(identifier),
            event.response ? "" : ": ", event.response ? "" : makeUTF8CString(error).legacyCStringPointer());
        if (request->asked && view) {
            BMessage message(B_WEBKIT_PASSKEY_REQUESTED);
            message.AddUInt64("identifier", identifier);
            message.AddBool("withdrawn", true);
            message.AddBool("security_key", true);
            if (!event.response)
                message.AddString("error", makeUTF8CString(error).legacyCStringPointer());
            view->sendPasskeyRequest(message);
        }
        if (!event.response) {
            request->handler({ }, AuthenticatorAttachment::CrossPlatform, *event.error);
            return;
        }
        auto response = event.response->data();
        response.clientDataJSON = WTF::move(request->clientDataJSON);
        request->handler(response, event.response->attachment(), { });
        return;
    }
    if (!found->second.asked || !view)
        return;
    BMessage message(B_WEBKIT_PASSKEY_REQUESTED);
    message.AddUInt64("identifier", identifier);
    switch (event.kind) {
    case SecurityKeyEventHaiku::Kind::KeyFound:
        message.AddString("security_key_state", "touch");
        break;
    case SecurityKeyEventHaiku::Kind::Failed:
        message.AddString("security_key_state", "failed");
        if (event.error)
            message.AddString("error", makeUTF8CString(event.error->message).legacyCStringPointer());
        break;
    case SecurityKeyEventHaiku::Kind::PinRequested:
        message.AddString("security_key_state", "pin");
        message.AddInt32("retries", static_cast<int32>(std::min<uint64_t>(event.retries, std::numeric_limits<int32>::max())));
        break;
    case SecurityKeyEventHaiku::Kind::NewPinRequested:
        message.AddString("security_key_state", "new_pin");
        message.AddInt32("min_length", static_cast<int32>(std::min<uint64_t>(event.minimumLength, 63)));
        break;
    case SecurityKeyEventHaiku::Kind::AccountRequested:
        message.AddString("security_key_state", "account");
        for (auto& [name, displayName] : event.accounts) {
            message.AddString("account_name", makeUTF8CString(name).legacyCStringPointer());
            message.AddString("account_display_name", makeUTF8CString(displayName).legacyCStringPointer());
        }
        break;
    case SecurityKeyEventHaiku::Kind::StatusChanged:
        message.AddString("security_key_state", "status");
        break;
    case SecurityKeyEventHaiku::Kind::Completed:
        return;
    }
    if (event.status)
        message.AddString("status", statusFieldHaiku(*event.status));
    view->sendPasskeyRequest(message);
}

// A request's security keys, when its options let one answer: they get the
// request with its clientDataJSON's hash, as upstream's manager gives it.
RefPtr<SecurityKeyRequestHaiku> securityKeysForHaiku(uint64_t identifier, Variant<PublicKeyCredentialCreationOptions, PublicKeyCredentialRequestOptions>&& options, const Vector<uint8_t>& hash, MediationRequirement mediation)
{
    WebAuthenticationRequestData data { hash, WTF::move(options) };
    data.mediation = mediation;
    return SecurityKeyRequestHaiku::create(WTF::move(data), [identifier](SecurityKeyEventHaiku&& event) {
        securityKeyEventHaiku(identifier, WTF::move(event));
    });
}

} // namespace

// Main thread only (BWebKitView::AnswerSecurityKey): the user's answer to a
// security key's question: its PIN, or a new one (pin), or which of its
// passkeys (account). A null pin and a negative account give up on the key.
void answerSecurityKeyHaiku(uint64_t identifier, const String& pin, int32_t account)
{
    auto found = passkeyRequestsHaiku().find(identifier);
    if (found == passkeyRequestsHaiku().end() || found->second.working || !found->second.securityKeys)
        return;
    RefPtr securityKeys = found->second.securityKeys;
    if (securityKeys->waitsForPin())
        securityKeys->answerPin(pin);
    else if (securityKeys->waitsForAccount())
        securityKeys->chooseAccount(account);
}

// Main thread only (BWebKitView::AnswerPasskeyRequest): the user's answer to
// a B_WEBKIT_PASSKEY_REQUESTED. account is the passkey chosen (get), 0 to
// create one, or negative to decline.
void answerPasskeyRequestHaiku(uint64_t identifier, int32_t account, bool userVerified)
{
    auto found = passkeyRequestsHaiku().find(identifier);
    if (found == passkeyRequestsHaiku().end() || found->second.working)
        return;
    auto& request = found->second;
    auto decline = [&](ExceptionData&& exception) {
        auto taken = takePasskeyRequestHaiku(identifier);
        taken->handler({ }, AuthenticatorAttachment::Platform, exception);
    };
    if (account < 0)
        return decline(notAllowed(request.create && request.conditional ? "No passkey was created."_s : "The user declined."_s));
    // Only a security key may answer this one: the prompt had nothing to
    // confirm.
    if (!request.platform)
        return decline(notAllowed("The user declined."_s));
    // A site that requires verification is not told a click verified the
    // user.
    if (request.verificationRequired && !userVerified && !(request.create && request.conditional))
        return decline(notAllowed("Summit could not verify the user, which the site requires."_s));
    request.userVerified = userVerified;
    // The user chose Summit's passkey: the keys stop (they are told to
    // cancel what they were asked).
    request.securityKeys = nullptr;
    if (request.create) {
        // The user agreed before learning the passkey existed; the site
        // learns it only now, as the spec asks.
        if (request.excluded)
            return decline(ExceptionData { ExceptionCode::InvalidStateError, "A passkey for this account is already saved in Summit."_s });
        request.working = true;
        completeCreateHaiku(identifier, request);
        return;
    }
    if (static_cast<size_t>(account) >= request.candidates.size())
        return decline(notAllowed("The user declined."_s));
    request.working = true;
    completeGetHaiku(identifier, request, account);
}

// Main thread only (WebView.cpp): a frame committed a new document. The
// requests its old document made (all of the page's, for the main frame)
// have no one left to answer; their prompts and autofill offers go.
void withdrawPasskeyRequestsHaiku(WebPageProxy& page, FrameIdentifier frame, bool mainFrame)
{
    Vector<uint64_t> identifiers;
    for (auto& [identifier, request] : passkeyRequestsHaiku()) {
        if (request.page.get() == &page && (mainFrame || request.frame == frame))
            identifiers.append(identifier);
    }
    for (auto identifier : identifiers)
        finishPasskeyRequestHaiku(identifier, ExceptionData { ExceptionCode::AbortError, "The document went away."_s });
}

Ref<WebAuthenticatorCoordinatorProxy> WebAuthenticatorCoordinatorProxy::create(WebPageProxy& webPageProxy)
{
    return adoptRef(*new WebAuthenticatorCoordinatorProxy(webPageProxy));
}

WebAuthenticatorCoordinatorProxy::WebAuthenticatorCoordinatorProxy(WebPageProxy& webPageProxy)
    : m_webPageProxy(webPageProxy)
{
    protect(webPageProxy.legacyMainFrameProcess())->addMessageReceiver(Messages::WebAuthenticatorCoordinatorProxy::messageReceiverName(), webPageProxy.webPageIDInMainFrameProcess(), *this);
}

WebAuthenticatorCoordinatorProxy::~WebAuthenticatorCoordinatorProxy()
{
    // The page closed or changed processes: its questions to the user go.
    cancel([] { });
    if (RefPtr webPageProxy = m_webPageProxy.get())
        protect(webPageProxy->legacyMainFrameProcess())->removeMessageReceiver(Messages::WebAuthenticatorCoordinatorProxy::messageReceiverName(), webPageProxy->webPageIDInMainFrameProcess());
}

// The preferences of the process that sent the message: a site-isolated frame's
// process, not always the main frame's (upstream dcd2edb0c2).
std::optional<SharedPreferencesForWebProcess> WebAuthenticatorCoordinatorProxy::sharedPreferencesForWebProcess(IPC::Connection& connection) const
{
    return WebProcessProxy::fromConnection(connection)->sharedPreferencesForWebProcess();
}

// create() after the relying party was checked: Summit's passkey (platform)
// and security keys (securityKeys), as the request allows.
static void startCreateHaiku(const WebAuthenticatorCoordinatorProxy* owner, WebPageProxy* page, FrameIdentifier frameID, const FrameInfoData& frameInfo, PublicKeyCredentialCreationOptions&& options, MediationRequirement mediation, bool platform, bool securityKeys, RequestCompletionHandler&& handler)
{
    bool conditional = mediation == MediationRequirement::Conditional;
    PasskeyRequestHaiku request;
    request.owner = owner;
    request.page = page;
    request.frame = frameID;
    request.handler = WTF::move(handler);
    request.create = true;
    request.conditional = conditional;
    request.verificationRequired = options.authenticatorSelection && options.authenticatorSelection->userVerification == UserVerificationRequirement::Required;
    request.rpID = utf8Haiku(options.rp.id);
    auto callerOrigin = callerOriginHaiku(frameID);
    UNUSED_PARAM(frameInfo);
    request.origin = utf8Haiku(callerOrigin.toString());
    request.clientDataJSON = buildClientDataJson(ClientDataType::Create, options.challenge, callerOrigin.securityOrigin(), WebAuthn::Scope::SameOrigin);
    request.userHandle = bytesHaiku(options.user.id.span());
    request.userName = utf8Haiku(options.user.name);
    request.displayName = utf8Haiku(options.user.displayName);
    if (auto& extensions = options.extensions) {
        request.credProps = extensions->credProps && *extensions->credProps;
        // Every passkey here can keep a large blob, so "required" and
        // "preferred" are both met.
        request.largeBlobSupport = !!extensions->largeBlob;
        if (extensions->prf) {
            request.prf = true;
            if (extensions->prf->eval)
                request.prfEval = prfValuesHaiku(*extensions->prf->eval);
            // Per-credential inputs make no sense for a passkey not made yet.
            if (extensions->prf->evalByCredential && !extensions->prf->evalByCredential->isEmpty())
                return request.handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::NotSupportedError, "prf.evalByCredential is for get()."_s });
        }
    }
    std::vector<std::vector<uint8_t>> excluded;
    for (auto& descriptor : options.excludeCredentials) {
        if (descriptor.type == PublicKeyCredentialType::PublicKey)
            excluded.push_back(bytesHaiku(descriptor.id.span()));
    }
    auto rpID = request.rpID;
    auto userHandle = request.userHandle;
    request.platform = platform;
    auto hash = buildClientDataJsonHash(*request.clientDataJSON);
    auto identifier = addPasskeyRequestHaiku(WTF::move(request), passkeyTimeoutHaiku(options.timeout));
    if (securityKeys)
        passkeyRequestsHaiku()[identifier].securityKeys = securityKeysForHaiku(identifier, WTF::move(options), hash, mediation);
    // A security key only: nothing to look up in the key store.
    if (!platform)
        return askHostHaiku(identifier);
    passkeyQueueHaiku().dispatch([identifier, rpID = WTF::move(rpID), excluded = WTF::move(excluded), userHandle = WTF::move(userHandle), conditional]() mutable {
        std::vector<StoredPasskeyHaiku> passkeys;
        status_t status = storedPasskeysHaiku(rpID, passkeys);
        RunLoop::mainSingleton().dispatch([identifier, status, passkeys = WTF::move(passkeys), excluded = WTF::move(excluded), userHandle = WTF::move(userHandle), conditional]() mutable {
            if (status != B_OK) {
                finishPasskeyRequestHaiku(identifier, notAllowed("Summit may not use the key store."_s));
                return;
            }
            auto found = passkeyRequestsHaiku().find(identifier);
            if (found == passkeyRequestsHaiku().end())
                return;
            // A passkey the site hid (it no longer accepts it) does not
            // count as one it excludes.
            bool accountHasPasskey = false;
            for (auto& passkey : passkeys) {
                for (auto& id : excluded)
                    found->second.excluded |= !passkey.hidden && passkey.credentialID == id;
                accountHasPasskey |= !passkey.hidden && passkey.userHandle == userHandle;
            }
            // Conditional creation adds a passkey to an account that has
            // none; it never replaces one silently, and tells the site
            // nothing about the passkeys saved here.
            if (conditional && (found->second.excluded || accountHasPasskey)) {
                finishPasskeyRequestHaiku(identifier, notAllowed("No passkey was created."_s));
                return;
            }
            found->second.candidates = WTF::move(passkeys);
            askHostHaiku(identifier);
        });
    });
}

// get() after the relying party was checked: Summit's passkeys (platform)
// and security keys (securityKeys), as the request allows.
static void startGetHaiku(const WebAuthenticatorCoordinatorProxy* owner, WebPageProxy* page, FrameIdentifier frameID, const FrameInfoData& frameInfo, PublicKeyCredentialRequestOptions&& options, MediationRequirement mediation, const std::optional<SecurityOriginData>& topOrigin, bool platform, bool securityKeys, RequestCompletionHandler&& handler)
{
    std::vector<std::vector<uint8_t>> allowed;
    for (auto& descriptor : options.allowCredentials) {
        if (descriptor.type == PublicKeyCredentialType::PublicKey)
            allowed.push_back(bytesHaiku(descriptor.id.span()));
    }

    PasskeyRequestHaiku request;
    request.owner = owner;
    request.page = page;
    request.frame = frameID;
    request.handler = WTF::move(handler);
    request.create = false;
    request.conditional = mediation == MediationRequirement::Conditional;
    request.verificationRequired = options.userVerification == UserVerificationRequirement::Required;
    request.rpID = utf8Haiku(options.rpId);
    auto callerOrigin = callerOriginHaiku(frameID);
    UNUSED_PARAM(frameInfo);
    request.origin = utf8Haiku(callerOrigin.toString());
    // A frame of another origin: clientDataJSON says so (crossOrigin) and
    // names the page's origin (topOrigin), for the relying party to check.
    String topOriginString = topOrigin ? topOrigin->toString() : nullString();
    if (topOrigin)
        request.topOrigin = utf8Haiku(topOriginString);
    request.clientDataJSON = buildClientDataJson(ClientDataType::Get, options.challenge, callerOrigin.securityOrigin(),
        topOrigin ? WebAuthn::Scope::CrossOrigin : WebAuthn::Scope::SameOrigin, topOriginString);
    request.clientDataHash = buildClientDataJsonHash(*request.clientDataJSON);
    if (auto& extensions = options.extensions) {
        // The client checks of the prf extension
        // (https://w3c.github.io/webauthn/#prf-extension): per-credential
        // inputs need an allow list, and name passkeys in it.
        if (auto& prf = extensions->prf) {
            request.prf = true;
            if (prf->eval)
                request.prfEval = prfValuesHaiku(*prf->eval);
            if (prf->evalByCredential && !prf->evalByCredential->isEmpty()) {
                if (allowed.empty())
                    return request.handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::NotSupportedError, "prf.evalByCredential needs allowCredentials."_s });
                for (auto& [encoded, values] : *prf->evalByCredential) {
                    auto credentialID = base64URLDecode(encoded);
                    if (!credentialID || std::find(allowed.begin(), allowed.end(), bytesHaiku(credentialID->span())) == allowed.end())
                        return request.handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::SyntaxError, "prf.evalByCredential names a credential that is not in allowCredentials."_s });
                    request.prfByCredential.emplace_back(bytesHaiku(credentialID->span()), prfValuesHaiku(values));
                }
            }
        }
        if (auto& largeBlob = extensions->largeBlob) {
            request.largeBlobRead = largeBlob->read && *largeBlob->read;
            if (largeBlob->write) {
                // A blob belongs to one passkey, which the site must name.
                if (allowed.size() != 1)
                    return request.handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::NotSupportedError, "largeBlob.write needs exactly one credential in allowCredentials."_s });
                request.largeBlobWrite = bytesHaiku(largeBlob->write->span());
            }
        }
    }
    auto rpID = request.rpID;
    // A conditional request waits as long as the page shows the field.
    auto timeout = request.conditional ? std::nullopt : std::optional<Seconds> { passkeyTimeoutHaiku(options.timeout) };
    request.platform = platform;
    auto hash = request.clientDataHash;
    auto identifier = addPasskeyRequestHaiku(WTF::move(request), timeout);
    if (securityKeys)
        passkeyRequestsHaiku()[identifier].securityKeys = securityKeysForHaiku(identifier, WTF::move(options), hash, mediation);
    // A security key only: nothing to look up in the key store.
    if (!platform)
        return askHostHaiku(identifier);
    passkeyQueueHaiku().dispatch([identifier, rpID = WTF::move(rpID), allowed = WTF::move(allowed)]() mutable {
        std::vector<StoredPasskeyHaiku> passkeys;
        status_t status = storedPasskeysHaiku(rpID, passkeys);
        RunLoop::mainSingleton().dispatch([identifier, status, passkeys = WTF::move(passkeys), allowed = WTF::move(allowed)]() mutable {
            if (status != B_OK) {
                finishPasskeyRequestHaiku(identifier, notAllowed("Summit may not use the key store."_s));
                return;
            }
            auto found = passkeyRequestsHaiku().find(identifier);
            if (found == passkeyRequestsHaiku().end())
                return;
            // An allow list names the passkeys the site knows for the account
            // being signed in; without one, every passkey of the site is
            // offered (discoverable credentials). Passkeys the site hid are
            // not offered.
            std::erase_if(passkeys, [&](const StoredPasskeyHaiku& passkey) {
                return passkey.hidden || (!allowed.empty() && std::find(allowed.begin(), allowed.end(), passkey.credentialID) == allowed.end());
            });
            found->second.candidates = WTF::move(passkeys);
            askHostHaiku(identifier);
        });
    });
}

void WebAuthenticatorCoordinatorProxy::makeCredential(IPC::Connection& connection, FrameIdentifier frameID, FrameInfoData&& frameInfo, PublicKeyCredentialCreationOptions&& options, MediationRequirement mediation, RequestCompletionHandler&& handler)
{
    RefPtr page = m_webPageProxy.get();
    bool conditional = mediation == MediationRequirement::Conditional;
    bool platformOffered = takesPasskeyRequestsHaiku(page.get()) && (!conditional || conditionalCreateEnabledHaiku());
    // A conditional create() is made without a prompt, by Summit only.
    bool securityKeysOffered = !conditional && takesSecurityKeysHaiku(page.get());
    if (!platformOffered && !securityKeysOffered) {
        tellWindow(page.get(), mediation, true);
        handler({ }, AuthenticatorAttachment::Platform, noAuthenticatorAvailable());
        return;
    }
    if (auto exception = validateFrameHaiku(connection, frameID, frameInfo))
        return handler({ }, AuthenticatorAttachment::Platform, *exception);

    // Summit's authenticator makes ES256 keys only; a security key says
    // which algorithms it has.
    bool es256 = false;
    for (auto& parameters : options.pubKeyCredParams)
        es256 |= parameters.type == PublicKeyCredentialType::PublicKey && parameters.alg == COSE::ES256;
    // A site that asks for a security key (cross-platform) gets no passkey
    // of Summit's, and one that asks for this computer's (platform) no
    // security key.
    std::optional<AuthenticatorAttachment> attachment;
    if (options.authenticatorSelection)
        attachment = options.authenticatorSelection->authenticatorAttachment;
    // Where the host cannot verify the user, a site that requires it gets
    // no passkey of Summit's (a security key verifies with its PIN).
    const bool verificationRequired = options.authenticatorSelection && options.authenticatorSelection->userVerification == UserVerificationRequirement::Required;
    bool platform = platformOffered && es256 && attachment != AuthenticatorAttachment::CrossPlatform
        && (!verificationRequired || conditional || hostVerifiesUsersHaiku(page.get()));
    bool securityKeys = securityKeysOffered && attachment != AuthenticatorAttachment::Platform;
    if (!platform && !securityKeys) {
        if (platformOffered && !es256 && attachment != AuthenticatorAttachment::CrossPlatform)
            return handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::NotSupportedError, "Summit's passkeys are ES256 (-7) keys, which the site does not accept."_s });
        tellWindow(page.get(), mediation, true);
        return handler({ }, AuthenticatorAttachment::Platform, noAuthenticatorAvailable());
    }
    // A passkey made without a prompt is not user-verified; a site that
    // requires verification gets none made (it may ask again, modally).
    if (conditional && options.authenticatorSelection && options.authenticatorSelection->userVerification == UserVerificationRequirement::Required)
        return handler({ }, AuthenticatorAttachment::Platform, notAllowed("No passkey was created."_s));

    String rpID = options.rp.id;
    // A copy: the handler below takes frameInfo.
    auto callerOrigin = callerOriginHaiku(frameID);
    auto token = addRelyingPartyCheckHaiku(this, WTF::move(handler));
    checkRelyingPartyHaiku(callerOrigin, rpID, *page, [owner = this, token, page = WeakPtr { *page }, frameID, frameInfo = WTF::move(frameInfo), options = WTF::move(options), mediation, platform, securityKeys](std::optional<ExceptionData>&& exception) mutable {
        auto handler = takeRelyingPartyCheckHaiku(token);
        if (!handler)
            return;
        if (exception)
            return (*handler)({ }, AuthenticatorAttachment::Platform, *exception);
        if (!hostAsksHaiku(page.get()))
            return (*handler)({ }, AuthenticatorAttachment::Platform, noAuthenticatorAvailable());
        startCreateHaiku(owner, page.get(), frameID, frameInfo, WTF::move(options), mediation, platform, securityKeys, WTF::move(*handler));
    });
}

void WebAuthenticatorCoordinatorProxy::getAssertion(IPC::Connection& connection, FrameIdentifier frameID, FrameInfoData&& frameInfo, PublicKeyCredentialRequestOptions&& options, MediationRequirement mediation, IPC::Untrusted<std::optional<SecurityOriginData>>&& untrustedParentOrigin, RequestCompletionHandler&& handler)
{
    RefPtr page = m_webPageProxy.get();
    bool platformOffered = takesPasskeyRequestsHaiku(page.get());
    // Passkey autofill (conditional) offers Summit's passkeys only.
    bool securityKeysOffered = mediation != MediationRequirement::Conditional && takesSecurityKeysHaiku(page.get());
    if (!platformOffered && !securityKeysOffered) {
        tellWindow(page.get(), mediation, false);
        handler({ }, AuthenticatorAttachment::Platform, noAuthenticatorAvailable());
        return;
    }
    if (auto exception = validateFrameHaiku(connection, frameID, frameInfo))
        return handler({ }, AuthenticatorAttachment::Platform, *exception);
    // A frame of another origin than an ancestor: the web process let it ask
    // (permissions policy "publickey-credentials-get" allows it there). The
    // origin it names must be an ancestor's, as upstream checks; the page's
    // own origin, from the main frame, is what clientDataJSON and the user
    // see.
    std::optional<SecurityOriginData> topOrigin;
    // Checked below against the origins this frame's ancestors committed, which the UI process
    // derives itself, but only where one of them is HTTP-family (as upstream, 8e1483499e).
    auto parentOrigin = WTF::move(untrustedParentOrigin).unsafeExtractWithoutValidation(IPC::UnvalidatedReason::ValidatedElsewhere);
    if (parentOrigin) {
        if (!crossOriginFramesEnabledHaiku())
            return handler({ }, AuthenticatorAttachment::Platform, notAllowed("The origin of the document is not the same as its ancestors."_s));
        RefPtr frame = WebFrameProxy::webFrame(frameID);
        bool foundMatchingAncestor = false;
        bool hasHTTPAncestor = false;
        for (RefPtr ancestor = frame ? frame->parentFrame() : nullptr; ancestor; ancestor = ancestor->parentFrame()) {
            if (!ancestor->url().protocolIsInHTTPFamily())
                continue;
            hasHTTPAncestor = true;
            if (*parentOrigin == SecurityOriginData::fromURLWithoutStrictOpaqueness(ancestor->url())) {
                foundMatchingAncestor = true;
                break;
            }
        }
        if (hasHTTPAncestor && !foundMatchingAncestor) {
            IPC::markCurrentlyDispatchedMessageAsInvalid(connection, "Message check failed: the parent origin"_s);
            return handler({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::InvalidStateError, { } });
        }
        RefPtr mainFrame = page->mainFrame();
        if (!mainFrame || !mainFrame->url().protocolIsInHTTPFamily())
            return handler({ }, AuthenticatorAttachment::Platform, notAllowed("The origin of the document is not the same as its ancestors."_s));
        topOrigin = SecurityOriginData::fromURLWithoutStrictOpaqueness(mainFrame->url());
        // The page itself may be the frame's origin again (a.example in
        // b.example in a.example): clientDataJSON still says crossOrigin.
    }
    // A site that asks for a security key (cross-platform) gets no passkey
    // of Summit's; one whose allow list names only this computer's
    // authenticators ("internal", as Summit's passkeys say) no security key.
    // Summit's passkeys are looked up by ID whatever transports the list
    // names, as before security keys.
    bool platform = platformOffered && options.authenticatorAttachment != AuthenticatorAttachment::CrossPlatform
        && (options.userVerification != UserVerificationRequirement::Required || hostVerifiesUsersHaiku(page.get()));
    bool securityKeys = securityKeysOffered && options.authenticatorAttachment != AuthenticatorAttachment::Platform
        && allowListAcceptsHaiku(options.allowCredentials, AuthenticatorTransport::Usb);
    if (!platform && !securityKeys) {
        tellWindow(page.get(), mediation, false);
        return handler({ }, AuthenticatorAttachment::Platform, noAuthenticatorAvailable());
    }

    String rpID = options.rpId;
    // A copy: the handler below takes frameInfo.
    auto callerOrigin = callerOriginHaiku(frameID);
    auto token = addRelyingPartyCheckHaiku(this, WTF::move(handler));
    checkRelyingPartyHaiku(callerOrigin, rpID, *page, [owner = this, token, page = WeakPtr { *page }, frameID, frameInfo = WTF::move(frameInfo), options = WTF::move(options), mediation, topOrigin = WTF::move(topOrigin), platform, securityKeys](std::optional<ExceptionData>&& exception) mutable {
        auto handler = takeRelyingPartyCheckHaiku(token);
        if (!handler)
            return;
        if (exception)
            return (*handler)({ }, AuthenticatorAttachment::Platform, *exception);
        if (!hostAsksHaiku(page.get()))
            return (*handler)({ }, AuthenticatorAttachment::Platform, noAuthenticatorAvailable());
        startGetHaiku(owner, page.get(), frameID, frameInfo, WTF::move(options), mediation, topOrigin, platform, securityKeys, WTF::move(*handler));
    });
}

// The origin is not used (as upstream's portable coordinator): the answer is the same for every page.
void WebAuthenticatorCoordinatorProxy::isUserVerifyingPlatformAuthenticatorAvailable(IPC::Connection&, IPC::Untrusted<SecurityOriginData>&&, QueryCompletionHandler&& handler)
{
    // Only where the host verifies the user (a fingerprint), not a click.
    handler(takesPasskeyRequestsHaiku(m_webPageProxy.get()) && hostVerifiesUsersHaiku(m_webPageProxy.get()));
}

// The passkeys are offered in the sign-in field's autofill: the host shows
// them in a native menu under a field marked autocomplete="… webauthn".
void WebAuthenticatorCoordinatorProxy::isConditionalMediationAvailable(IPC::Connection&, IPC::Untrusted<SecurityOriginData>&&, QueryCompletionHandler&& handler)
{
    handler(takesPasskeyRequestsHaiku(m_webPageProxy.get()));
}

void WebAuthenticatorCoordinatorProxy::getClientCapabilities(IPC::Connection&, IPC::Untrusted<SecurityOriginData>&&, CapabilitiesCompletionHandler&& handler)
{
    // Report the capabilities this client understands rather than an empty
    // map: a page can then tell a browser that knows about a capability and
    // lacks it from one that has never heard of it.
    bool platform = takesPasskeyRequestsHaiku(m_webPageProxy.get());
    Vector<KeyValuePair<String, bool>> capabilities {
        // Conditional creation is offered after a password sign-in with a
        // password saved in Summit; the host decides each time.
        { "conditionalCreate"_s, platform && conditionalCreateEnabledHaiku() },
        { "conditionalGet"_s, platform },
        { "hybridTransport"_s, false },
        { "passkeyPlatformAuthenticator"_s, platform },
        { "userVerifyingPlatformAuthenticator"_s, platform && hostVerifiesUsersHaiku(m_webPageProxy.get()) },
        { "relatedOrigins"_s, platform && relatedOriginsEnabledHaiku() },
        { "signalAllAcceptedCredentials"_s, platform },
        { "signalCurrentUserDetails"_s, platform },
        { "signalUnknownCredential"_s, platform },
        { "extension:prf"_s, platform },
        { "extension:largeBlob"_s, platform },
        { "extension:credProps"_s, platform },
    };
    handler(WTF::move(capabilities));
}

// The relying party says a credential does not exist (a sign-in with it
// failed): Summit's passkey of that ID for the site is removed.
void WebAuthenticatorCoordinatorProxy::signalUnknownCredential(IPC::Connection& connection, IPC::Untrusted<SecurityOriginData>&& untrustedOrigin, UnknownCredentialOptions&& options, CompletionHandler<void(std::optional<ExceptionData>)>&& handler)
{
    // As upstream (8e1483499e): the sending process speaks for the origin, and the
    // web process already declined an RP ID of another registrable domain.
    EXTRACT_WITH_MESSAGE_CHECK_COMPLETION(origin, untrustedOrigin,
        handler(ExceptionData { ExceptionCode::SecurityError, "Not authorized for this relying party"_s }), ProcessSpeaksForDomain { connection });
    MESSAGE_CHECK_COMPLETION_BASE(RegistrableDomain::uncheckedCreateFromHost(options.rpId) == RegistrableDomain { origin }, connection,
        handler(ExceptionData { ExceptionCode::SecurityError, "Not authorized for this relying party"_s }));
    handler(std::nullopt);
    RefPtr page = m_webPageProxy.get();
    auto credentialID = base64URLDecode(options.credentialId);
    if (!credentialID || credentialID->isEmpty() || !signalAllowedHaiku(page.get(), origin, options.rpId))
        return;
    runSignalHaiku(page.get(), utf8Haiku(options.rpId), [credentialID = bytesHaiku(credentialID->span())](const std::string& rpID) {
        SignalChangesHaiku changes;
        if (removePasskeyHaiku(rpID, credentialID) == B_OK)
            changes.removed = 1;
        return changes;
    });
}

// The relying party lists every credential it accepts for an account: that
// account's passkeys missing from the list are hidden, not removed (a site's
// mistake would otherwise lose them), and hidden ones in the list come back.
void WebAuthenticatorCoordinatorProxy::signalAllAcceptedCredentials(IPC::Connection& connection, IPC::Untrusted<SecurityOriginData>&& untrustedOrigin, AllAcceptedCredentialsOptions&& options, CompletionHandler<void(std::optional<ExceptionData>)>&& handler)
{
    // As upstream (8e1483499e): the sending process speaks for the origin, and the
    // web process already declined an RP ID of another registrable domain.
    EXTRACT_WITH_MESSAGE_CHECK_COMPLETION(origin, untrustedOrigin,
        handler(ExceptionData { ExceptionCode::SecurityError, "Not authorized for this relying party"_s }), ProcessSpeaksForDomain { connection });
    MESSAGE_CHECK_COMPLETION_BASE(RegistrableDomain::uncheckedCreateFromHost(options.rpId) == RegistrableDomain { origin }, connection,
        handler(ExceptionData { ExceptionCode::SecurityError, "Not authorized for this relying party"_s }));
    handler(std::nullopt);
    RefPtr page = m_webPageProxy.get();
    auto userHandle = base64URLDecode(options.userId);
    if (!userHandle || userHandle->isEmpty() || !signalAllowedHaiku(page.get(), origin, options.rpId))
        return;
    std::vector<std::vector<uint8_t>> accepted;
    for (auto& encoded : options.allAcceptedCredentialIds) {
        // One malformed ID makes the list untrustworthy: nothing changes.
        auto credentialID = base64URLDecode(encoded);
        if (!credentialID)
            return;
        accepted.push_back(bytesHaiku(credentialID->span()));
    }
    runSignalHaiku(page.get(), utf8Haiku(options.rpId), [userHandle = bytesHaiku(userHandle->span()), accepted = WTF::move(accepted)](const std::string& rpID) {
        SignalChangesHaiku changes;
        std::vector<StoredPasskeyHaiku> passkeys;
        if (storedPasskeysHaiku(rpID, passkeys) != B_OK)
            return changes;
        for (auto& passkey : passkeys) {
            if (passkey.userHandle != userHandle)
                continue;
            bool listed = std::find(accepted.begin(), accepted.end(), passkey.credentialID) != accepted.end();
            if (listed == !passkey.hidden)
                continue;
            if (rewritePasskeyHaiku(rpID, passkey.credentialID, [&](BMessage& record) {
                record.RemoveName("hidden");
                if (!listed)
                    record.AddBool("hidden", true);
                return true;
            }) == B_OK)
                ++(listed ? changes.restored : changes.hidden);
        }
        return changes;
    });
}

// The relying party gives an account's current name and display name: the
// account's passkeys show them.
void WebAuthenticatorCoordinatorProxy::signalCurrentUserDetails(IPC::Connection& connection, IPC::Untrusted<SecurityOriginData>&& untrustedOrigin, CurrentUserDetailsOptions&& options, CompletionHandler<void(std::optional<ExceptionData>)>&& handler)
{
    // As upstream (8e1483499e): the sending process speaks for the origin, and the
    // web process already declined an RP ID of another registrable domain.
    EXTRACT_WITH_MESSAGE_CHECK_COMPLETION(origin, untrustedOrigin,
        handler(ExceptionData { ExceptionCode::SecurityError, "Not authorized for this relying party"_s }), ProcessSpeaksForDomain { connection });
    MESSAGE_CHECK_COMPLETION_BASE(RegistrableDomain::uncheckedCreateFromHost(options.rpId) == RegistrableDomain { origin }, connection,
        handler(ExceptionData { ExceptionCode::SecurityError, "Not authorized for this relying party"_s }));
    handler(std::nullopt);
    RefPtr page = m_webPageProxy.get();
    auto userHandle = base64URLDecode(options.userId);
    if (!userHandle || userHandle->isEmpty() || !signalAllowedHaiku(page.get(), origin, options.rpId))
        return;
    auto name = utf8Haiku(options.name);
    auto displayName = utf8Haiku(options.displayName);
    if (name.size() > 1024 || displayName.size() > 1024)
        return;
    runSignalHaiku(page.get(), utf8Haiku(options.rpId), [userHandle = bytesHaiku(userHandle->span()), name = WTF::move(name), displayName = WTF::move(displayName)](const std::string& rpID) {
        SignalChangesHaiku changes;
        std::vector<StoredPasskeyHaiku> passkeys;
        if (storedPasskeysHaiku(rpID, passkeys) != B_OK)
            return changes;
        for (auto& passkey : passkeys) {
            if (passkey.userHandle != userHandle || (passkey.userName == name && passkey.displayName == displayName))
                continue;
            if (rewritePasskeyHaiku(rpID, passkey.credentialID, [&](BMessage& record) {
                record.RemoveName("user_name");
                record.RemoveName("display_name");
                record.AddString("user_name", name.c_str());
                record.AddString("display_name", displayName.c_str());
                return true;
            }) == B_OK)
                ++changes.renamed;
        }
        return changes;
    });
}

// The page aborted its request (AbortSignal): the prompt or autofill offer
// goes away. A request whose answer is being worked on (a key made or a
// signature) completes.
void WebAuthenticatorCoordinatorProxy::cancel(CompletionHandler<void()>&& handler)
{
    // Requests still checking their relying party end now.
    Vector<uint64_t> checks;
    for (auto& [token, check] : relyingPartyChecksHaiku()) {
        if (check.owner == this)
            checks.append(token);
    }
    for (auto token : checks) {
        if (auto checkHandler = takeRelyingPartyCheckHaiku(token))
            (*checkHandler)({ }, AuthenticatorAttachment::Platform, ExceptionData { ExceptionCode::AbortError, "The request was aborted."_s });
    }
    Vector<uint64_t> identifiers;
    for (auto& [identifier, request] : passkeyRequestsHaiku()) {
        if (request.owner == this)
            identifiers.append(identifier);
    }
    for (auto identifier : identifiers)
        finishPasskeyRequestHaiku(identifier, ExceptionData { ExceptionCode::AbortError, "The request was aborted."_s });
    handler();
}

} // namespace WebKit

#undef EXTRACT_WITH_MESSAGE_CHECK_COMPLETION

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
