/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SoftSecurityKeyHaiku.h"

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include "HidConnection.h"
#include "fido/CtapHidDriver.h"
#include "fido/FidoService.h"
#include <WebCore/AuthenticatorGetInfoResponse.h>
#include <WebCore/CBORReader.h>
#include <WebCore/CBORWriter.h>
#include <WebCore/FidoConstants.h>
#include <WebCore/FidoHidMessage.h>
#include <WebCore/FidoHidPacket.h>
#include <WebCore/WebAuthenticationConstants.h>
#include <WebCore/WebAuthenticationUtils.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>

namespace WebKit {
using namespace WebCore;
using namespace cbor;
using namespace fido;

namespace {

using Bytes = Vector<uint8_t>;

// How long the "touch" takes: a request that needs user presence is
// answered after it, as a key answers once touched.
constexpr Seconds touchDelay = 400_ms;
constexpr int64_t maximumRetries = 8;
constexpr uint8_t aaguidByte = 0x5a;

Bytes randomBytes(size_t size)
{
    Bytes bytes(size);
    RAND_bytes(bytes.mutableSpan().data(), bytes.size());
    return bytes;
}

Bytes sha256(std::span<const uint8_t> data)
{
    Bytes digest(32);
    unsigned length = 32;
    EVP_Digest(data.data(), data.size(), digest.mutableSpan().data(), &length, EVP_sha256(), nullptr);
    return digest;
}

Bytes hmacSha256(std::span<const uint8_t> key, std::span<const uint8_t> data)
{
    Bytes mac(32);
    unsigned length = 32;
    HMAC(EVP_sha256(), key.data(), key.size(), data.data(), data.size(), mac.mutableSpan().data(), &length);
    return mac;
}

std::optional<Bytes> aes256Cbc(bool encrypt, std::span<const uint8_t> key, std::span<const uint8_t> iv, std::span<const uint8_t> input)
{
    if (key.size() != 32 || iv.size() != 16 || input.size() % 16)
        return std::nullopt;
    EVP_CIPHER_CTX* context = EVP_CIPHER_CTX_new();
    if (!context)
        return std::nullopt;
    Bytes output(input.size());
    int length = 0;
    bool ok = EVP_CipherInit_ex(context, EVP_aes_256_cbc(), nullptr, key.data(), iv.data(), encrypt) == 1
        && EVP_CIPHER_CTX_set_padding(context, 0) == 1
        && EVP_CipherUpdate(context, output.mutableSpan().data(), &length, input.data(), input.size()) == 1;
    int finalLength = 0;
    ok = ok && EVP_CipherFinal_ex(context, output.mutableSpan().subspan(length).data(), &finalLength) == 1;
    EVP_CIPHER_CTX_free(context);
    if (!ok)
        return std::nullopt;
    return output;
}

Bytes hkdfSha256(std::span<const uint8_t> secret, const char* info)
{
    Bytes output(32);
    Bytes salt(FillWith { }, 32, 0);
    EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr);
    size_t length = output.size();
    bool ok = context && EVP_PKEY_derive_init(context) == 1
        && EVP_PKEY_CTX_set_hkdf_md(context, EVP_sha256()) == 1
        && EVP_PKEY_CTX_set1_hkdf_salt(context, salt.span().data(), salt.size()) == 1
        && EVP_PKEY_CTX_set1_hkdf_key(context, secret.data(), secret.size()) == 1
        && EVP_PKEY_CTX_add1_hkdf_info(context, reinterpret_cast<const unsigned char*>(info), std::strlen(info)) == 1
        && EVP_PKEY_derive(context, output.mutableSpan().data(), &length) == 1;
    EVP_PKEY_CTX_free(context);
    if (!ok)
        return { };
    return output;
}

struct ECKey {
    EVP_PKEY* key { nullptr };
    ECKey() = default;
    explicit ECKey(EVP_PKEY* key)
        : key(key) { }
    ECKey(ECKey&& other)
        : key(std::exchange(other.key, nullptr)) { }
    ECKey& operator=(ECKey&& other)
    {
        if (this != &other) {
            EVP_PKEY_free(key);
            key = std::exchange(other.key, nullptr);
        }
        return *this;
    }
    ~ECKey() { EVP_PKEY_free(key); }
    static ECKey generate() { return ECKey(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256")); }
    // x and y, 32 bytes each.
    std::pair<Bytes, Bytes> publicPoint() const
    {
        unsigned char point[65];
        size_t length = 0;
        if (!key || EVP_PKEY_get_octet_string_param(key, OSSL_PKEY_PARAM_ENCODED_PUBLIC_KEY, point, sizeof(point), &length) != 1 || length != 65)
            return { };
        return { Bytes(std::span<const uint8_t>(point + 1, 32)), Bytes(std::span<const uint8_t>(point + 33, 32)) };
    }
};

ECKey publicKeyFrom(const Bytes& x, const Bytes& y)
{
    if (x.size() != 32 || y.size() != 32)
        return { };
    unsigned char point[65];
    point[0] = 4;
    std::memcpy(point + 1, x.span().data(), 32);
    std::memcpy(point + 33, y.span().data(), 32);
    OSSL_PARAM_BLD* builder = OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_utf8_string(builder, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0);
    OSSL_PARAM_BLD_push_octet_string(builder, OSSL_PKEY_PARAM_PUB_KEY, point, sizeof(point));
    OSSL_PARAM* parameters = OSSL_PARAM_BLD_to_param(builder);
    EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* key = nullptr;
    if (context && parameters && EVP_PKEY_fromdata_init(context) == 1)
        EVP_PKEY_fromdata(context, &key, EVP_PKEY_PUBLIC_KEY, parameters);
    EVP_PKEY_CTX_free(context);
    OSSL_PARAM_free(parameters);
    OSSL_PARAM_BLD_free(builder);
    return ECKey(key);
}

// The ECDH shared point's x coordinate.
std::optional<Bytes> ecdh(const ECKey& own, const ECKey& peer)
{
    EVP_PKEY_CTX* context = EVP_PKEY_CTX_new(own.key, nullptr);
    Bytes secret(32);
    size_t length = secret.size();
    bool ok = context && EVP_PKEY_derive_init(context) == 1 && EVP_PKEY_derive_set_peer(context, peer.key) == 1
        && EVP_PKEY_derive(context, secret.mutableSpan().data(), &length) == 1 && length == 32;
    EVP_PKEY_CTX_free(context);
    if (!ok)
        return std::nullopt;
    return secret;
}

Bytes signEs256(const ECKey& key, std::span<const uint8_t> message)
{
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    size_t length = 0;
    Bytes signature;
    if (context && EVP_DigestSignInit(context, nullptr, EVP_sha256(), nullptr, key.key) == 1
        && EVP_DigestSign(context, nullptr, &length, message.data(), message.size()) == 1) {
        signature.grow(length);
        if (EVP_DigestSign(context, signature.mutableSpan().data(), &length, message.data(), message.size()) == 1)
            signature.shrink(length);
        else
            signature.clear();
    }
    EVP_MD_CTX_free(context);
    return signature;
}

// The PIN/UV auth protocols (CTAP2.1 §6.5.6, §6.5.7) from the
// authenticator's side.
struct PinProtocol {
    uint8_t version { 1 };
    std::optional<Bytes> sharedSecret(const ECKey& own, const ECKey& peer) const
    {
        auto z = ecdh(own, peer);
        if (!z)
            return std::nullopt;
        if (version == 1)
            return sha256(z->span());
        auto hmacKey = hkdfSha256(z->span(), "CTAP2 HMAC key");
        auto aesKey = hkdfSha256(z->span(), "CTAP2 AES key");
        if (hmacKey.isEmpty() || aesKey.isEmpty())
            return std::nullopt;
        hmacKey.appendVector(aesKey);
        return hmacKey;
    }
    std::span<const uint8_t> hmacKey(const Bytes& secret) const { return secret.span().first(32); }
    std::span<const uint8_t> aesKey(const Bytes& secret) const { return version == 1 ? secret.span() : secret.span().subspan(32); }
    std::optional<Bytes> encrypt(const Bytes& secret, const Bytes& plain) const
    {
        Bytes iv = version == 1 ? Bytes(FillWith { }, 16, 0) : randomBytes(16);
        auto cipher = aes256Cbc(true, aesKey(secret), iv.span(), plain.span());
        if (!cipher || version == 1)
            return cipher;
        iv.appendVector(*cipher);
        return iv;
    }
    std::optional<Bytes> decrypt(const Bytes& secret, const Bytes& cipher) const
    {
        if (version == 1)
            return aes256Cbc(false, aesKey(secret), Bytes(FillWith { }, 16, 0).span(), cipher.span());
        if (cipher.size() < 16)
            return std::nullopt;
        return aes256Cbc(false, aesKey(secret), cipher.span().first(16), cipher.span().subspan(16));
    }
    bool verify(std::span<const uint8_t> key, std::span<const uint8_t> message, const Bytes& signature) const
    {
        auto mac = hmacSha256(key, message);
        size_t length = version == 1 ? 16 : 32;
        return signature.size() == length && !CRYPTO_memcmp(mac.span().data(), signature.span().data(), length);
    }
};

struct SoftCredential {
    String rpID;
    Bytes credentialID;
    Bytes userHandle;
    String userName;
    String displayName;
    bool discoverable { false };
    std::shared_ptr<ECKey> key;
};

// The key's state: like a real key's, it outlives the requests that use it.
struct SoftKeyState {
    Vector<SoftCredential> credentials;
    std::optional<Bytes> pinHash; // LEFT(SHA-256(PIN), 16)
    int64_t retries { maximumRetries };
    int consecutiveMismatches { 0 };
    ECKey keyAgreement { ECKey::generate() };
    Bytes pinToken { randomBytes(32) };
    bool pinTokenValid { false };
    uint32_t signCount { 0 };
    StdSet<PINUVAuthProtocol> protocols;
    // getNextAssertion's remaining credentials.
    Vector<SoftCredential> nextAssertions;
    Bytes nextClientDataHash;
    bool nextUserVerified { false };
};

SoftKeyState& softKeyState()
{
    static NeverDestroyed<SoftKeyState> state = [] {
        SoftKeyState state;
        if (const char* pin = std::getenv("SUMMIT_WEBAUTHN_SOFT_KEY_PIN"); pin && *pin)
            state.pinHash = Bytes(sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(pin), std::strlen(pin))).span().first(16));
        const char* protocol = std::getenv("SUMMIT_WEBAUTHN_SOFT_KEY_PROTOCOL");
        state.protocols.insert(PINUVAuthProtocol::kPinProtocol1);
        if (!protocol || std::strcmp(protocol, "1"))
            state.protocols.insert(PINUVAuthProtocol::kPinProtocol2);
        return state;
    }();
    return state.get();
}

Bytes reply(CtapDeviceResponseCode code, std::optional<CBORValue::MapValue>&& map = std::nullopt)
{
    Bytes buffer;
    buffer.append(static_cast<uint8_t>(code));
    if (map) {
        if (auto encoded = CBORWriter::write(CBORValue(WTF::move(*map))))
            buffer.appendVector(*encoded);
    }
    return buffer;
}

const CBORValue* field(const CBORValue::MapValue& map, int64_t key)
{
    auto found = map.find(CBORValue(key));
    return found == map.end() ? nullptr : &found->second;
}

const CBORValue* field(const CBORValue::MapValue& map, ASCIILiteral key)
{
    auto found = map.find(CBORValue(key));
    return found == map.end() ? nullptr : &found->second;
}

std::optional<bool> option(const CBORValue::MapValue& request, int64_t optionsKey, ASCIILiteral name)
{
    auto* options = field(request, optionsKey);
    if (!options || !options->isMap())
        return std::nullopt;
    auto* value = field(options->getMap(), name);
    if (!value || !value->isBool())
        return std::nullopt;
    return value->getBool();
}

struct PinCheck {
    std::optional<CtapDeviceResponseCode> error;
    bool verified { false };
};

// pinUvAuthParam of makeCredential or getAssertion: absent, empty (the
// client's "touch the key" probe), or an HMAC of the clientDataHash under
// the PIN token.
PinCheck checkPinAuth(const CBORValue::MapValue& request, int64_t paramKey, int64_t protocolKey, const Bytes& clientDataHash)
{
    auto& state = softKeyState();
    auto* param = field(request, paramKey);
    if (!param)
        return { };
    if (!param->isByteString())
        return { CtapDeviceResponseCode::kCtap2ErrInvalidCBOR };
    if (param->getByteString().isEmpty())
        return { state.pinHash ? CtapDeviceResponseCode::kCtap2ErrPinInvalid : CtapDeviceResponseCode::kCtap2ErrPinNotSet };
    auto* protocolValue = field(request, protocolKey);
    if (!protocolValue || !protocolValue->isInteger())
        return { CtapDeviceResponseCode::kCtap2ErrMissingParameter };
    PinProtocol protocol { static_cast<uint8_t>(protocolValue->getInteger()) };
    if (!state.pinTokenValid || !protocol.verify(state.pinToken.span(), clientDataHash.span(), param->getByteString()))
        return { CtapDeviceResponseCode::kCtap2ErrPinAuthInvalid };
    return { std::nullopt, true };
}

Bytes coseKey(const ECKey& key)
{
    auto [x, y] = key.publicPoint();
    return encodeES256PublicKeyAsCBOR(WTF::move(x), WTF::move(y));
}

Bytes handleGetInfo()
{
    auto& state = softKeyState();
    AuthenticatorGetInfoResponse info({ ProtocolVersion::kCtap2, ProtocolVersion::kCtap21 }, Bytes(FillWith { }, aaguidLength, aaguidByte));
    AuthenticatorSupportedOptions options;
    options.setResidentKeyAvailability(AuthenticatorSupportedOptions::ResidentKeyAvailability::kSupported);
    options.setClientPinAvailability(state.pinHash ? AuthenticatorSupportedOptions::ClientPinAvailability::kSupportedAndPinSet : AuthenticatorSupportedOptions::ClientPinAvailability::kSupportedButPinNotSet);
    info.setOptions(WTF::move(options));
    info.setPinProtocols(StdSet<PINUVAuthProtocol> { state.protocols });
    info.setMaxMsgSize(1200);
    info.setMaxCredentialCountInList(8);
    info.setMaxCredentialIDLength(128);
    info.setTransports({ AuthenticatorTransport::Usb });
    info.setMinPINLength(4);
    auto encoded = encodeAsCBOR(info);
    encoded.insert(0, static_cast<uint8_t>(CtapDeviceResponseCode::kSuccess));
    return encoded;
}

Bytes handleClientPin(const CBORValue::MapValue& request)
{
    auto& state = softKeyState();
    auto* protocolValue = field(request, 1);
    auto* subcommandValue = field(request, 2);
    if (!protocolValue || !protocolValue->isInteger() || !subcommandValue || !subcommandValue->isInteger())
        return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
    PinProtocol protocol { static_cast<uint8_t>(protocolValue->getInteger()) };
    if (!state.protocols.contains(static_cast<PINUVAuthProtocol>(protocol.version)))
        return reply(CtapDeviceResponseCode::kCtap1ErrInvalidParameter);
    switch (subcommandValue->getInteger()) {
    case 1: { // getRetries
        CBORValue::MapValue map;
        map[CBORValue(3)] = CBORValue(state.retries);
        return reply(CtapDeviceResponseCode::kSuccess, WTF::move(map));
    }
    case 2: { // getKeyAgreement
        auto [x, y] = state.keyAgreement.publicPoint();
        CBORValue::MapValue cose;
        cose[CBORValue(1)] = CBORValue(2);
        cose[CBORValue(3)] = CBORValue(-25);
        cose[CBORValue(-1)] = CBORValue(1);
        cose[CBORValue(-2)] = CBORValue(WTF::move(x));
        cose[CBORValue(-3)] = CBORValue(WTF::move(y));
        CBORValue::MapValue map;
        map[CBORValue(1)] = CBORValue(WTF::move(cose));
        return reply(CtapDeviceResponseCode::kSuccess, WTF::move(map));
    }
    case 3: // setPIN
    case 5: { // getPinToken
        bool setting = subcommandValue->getInteger() == 3;
        if (setting == !!state.pinHash)
            return reply(setting ? CtapDeviceResponseCode::kCtap2ErrNotAllowed : CtapDeviceResponseCode::kCtap2ErrPinNotSet);
        if (!setting && !state.retries)
            return reply(CtapDeviceResponseCode::kCtap2ErrPinBlocked);
        if (!setting && state.consecutiveMismatches >= 3)
            return reply(CtapDeviceResponseCode::kCtap2ErrPinAuthBlocked);
        auto* agreement = field(request, 3);
        if (!agreement || !agreement->isMap())
            return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
        auto* x = field(agreement->getMap(), -2);
        auto* y = field(agreement->getMap(), -3);
        if (!x || !y || !x->isByteString() || !y->isByteString())
            return reply(CtapDeviceResponseCode::kCtap1ErrInvalidParameter);
        auto peer = publicKeyFrom(x->getByteString(), y->getByteString());
        std::optional<Bytes> secret = peer.key ? protocol.sharedSecret(state.keyAgreement, peer) : std::nullopt;
        if (!secret)
            return reply(CtapDeviceResponseCode::kCtap1ErrInvalidParameter);
        if (setting) {
            auto* auth = field(request, 4);
            auto* newPinEnc = field(request, 5);
            if (!auth || !newPinEnc || !auth->isByteString() || !newPinEnc->isByteString())
                return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
            if (!protocol.verify(protocol.hmacKey(*secret), newPinEnc->getByteString().span(), auth->getByteString()))
                return reply(CtapDeviceResponseCode::kCtap2ErrPinAuthInvalid);
            auto padded = protocol.decrypt(*secret, newPinEnc->getByteString());
            if (!padded || padded->size() < 64)
                return reply(CtapDeviceResponseCode::kCtap1ErrInvalidParameter);
            size_t length = 0;
            while (length < padded->size() && (*padded)[length])
                ++length;
            if (length < 4 || length > 63)
                return reply(CtapDeviceResponseCode::kCtap2ErrPinPolicyViolation);
            state.pinHash = Bytes(sha256(padded->span().first(length)).span().first(16));
            state.retries = maximumRetries;
            std::fprintf(stderr, "Summit soft security key: PIN set (%zu characters)\n", length);
            return reply(CtapDeviceResponseCode::kSuccess);
        }
        auto* pinHashEnc = field(request, 6);
        if (!pinHashEnc || !pinHashEnc->isByteString())
            return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
        // The PIN hash, encrypted under the shared secret: exactly one
        // AES block (protocol 2: with its IV). A client that pads it, or
        // derives another secret, fails here as on a key.
        auto pinHash = protocol.decrypt(*secret, pinHashEnc->getByteString());
        --state.retries;
        if (!pinHash || pinHash->size() != 16 || CRYPTO_memcmp(pinHash->span().data(), state.pinHash->span().data(), 16)) {
            std::fprintf(stderr, "Summit soft security key: wrong PIN (protocol %u, encrypted hash %zu bytes), %lld tries left\n", protocol.version,
                pinHashEnc->getByteString().size(), static_cast<long long>(state.retries));
            state.keyAgreement = ECKey::generate();
            ++state.consecutiveMismatches;
            if (!state.retries)
                return reply(CtapDeviceResponseCode::kCtap2ErrPinBlocked);
            if (state.consecutiveMismatches >= 3)
                return reply(CtapDeviceResponseCode::kCtap2ErrPinAuthBlocked);
            return reply(CtapDeviceResponseCode::kCtap2ErrPinInvalid);
        }
        state.retries = maximumRetries;
        state.consecutiveMismatches = 0;
        state.pinToken = randomBytes(32);
        state.pinTokenValid = true;
        auto encryptedToken = protocol.encrypt(*secret, state.pinToken);
        if (!encryptedToken)
            return reply(CtapDeviceResponseCode::kCtap2ErrOther);
        std::fprintf(stderr, "Summit soft security key: PIN right (protocol %u), PIN token issued\n", protocol.version);
        CBORValue::MapValue map;
        map[CBORValue(2)] = CBORValue(WTF::move(*encryptedToken));
        return reply(CtapDeviceResponseCode::kSuccess, WTF::move(map));
    }
    default:
        return reply(CtapDeviceResponseCode::kCtap2ErrInvalidOption);
    }
}

Bytes handleMakeCredential(const CBORValue::MapValue& request)
{
    auto& state = softKeyState();
    auto* clientDataHash = field(request, 1);
    auto* rp = field(request, 2);
    auto* user = field(request, 3);
    auto* parameters = field(request, 4);
    if (!clientDataHash || !clientDataHash->isByteString() || !rp || !rp->isMap() || !user || !user->isMap() || !parameters || !parameters->isArray())
        return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
    auto* rpID = field(rp->getMap(), "id"_s);
    auto* userID = field(user->getMap(), "id"_s);
    if (!rpID || !rpID->isString() || !userID || !userID->isByteString())
        return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
    bool es256 = false;
    for (auto& parameter : parameters->getArray()) {
        if (!parameter.isMap())
            continue;
        auto* algorithm = field(parameter.getMap(), "alg"_s);
        es256 |= algorithm && algorithm->isInteger() && algorithm->getInteger() == -7;
    }
    if (!es256)
        return reply(CtapDeviceResponseCode::kCtap2ErrUnsupportedAlgorithms);
    auto pin = checkPinAuth(request, 8, 9, clientDataHash->getByteString());
    if (pin.error)
        return reply(*pin.error);
    bool discoverable = option(request, 7, "rk"_s).value_or(false);
    if (option(request, 7, "uv"_s).value_or(false))
        return reply(CtapDeviceResponseCode::kCtap2ErrInvalidOption);
    // A key with a PIN makes discoverable credentials only for a client that
    // gave it (CTAP2.1 makeCredUvNotRqd: others need none).
    if (state.pinHash && !pin.verified && discoverable)
        return reply(CtapDeviceResponseCode::kCtap2ErrPinRequired);
    if (auto* excluded = field(request, 5); excluded && excluded->isArray()) {
        for (auto& descriptor : excluded->getArray()) {
            auto* id = descriptor.isMap() ? field(descriptor.getMap(), "id"_s) : nullptr;
            if (!id || !id->isByteString())
                continue;
            for (auto& credential : state.credentials) {
                if (credential.rpID == rpID->getString() && credential.credentialID == id->getByteString())
                    return reply(CtapDeviceResponseCode::kCtap2ErrCredentialExcluded);
            }
        }
    }
    SoftCredential credential;
    credential.rpID = rpID->getString();
    credential.credentialID = randomBytes(32);
    credential.userHandle = userID->getByteString();
    if (auto* name = field(user->getMap(), "name"_s); name && name->isString())
        credential.userName = name->getString();
    if (auto* name = field(user->getMap(), "displayName"_s); name && name->isString())
        credential.displayName = name->getString();
    credential.discoverable = discoverable;
    credential.key = std::make_shared<ECKey>(ECKey::generate());
    if (!credential.key->key)
        return reply(CtapDeviceResponseCode::kCtap2ErrOther);
    // A discoverable credential replaces the account's earlier one.
    if (discoverable) {
        state.credentials.removeAllMatching([&](auto& existing) {
            return existing.discoverable && existing.rpID == credential.rpID && existing.userHandle == credential.userHandle;
        });
    }
    uint8_t flags = WebAuthn::userPresenceFlag | WebAuthn::attestedCredentialDataIncludedFlag | (pin.verified ? WebAuthn::userVerifiedFlag : 0);
    auto authData = buildAuthData(credential.rpID, flags, ++state.signCount,
        buildAttestedCredentialData(Bytes(FillWith { }, aaguidLength, aaguidByte), credential.credentialID, coseKey(*credential.key)));
    // Self attestation ("packed" without a certificate).
    Bytes signedData = authData;
    signedData.appendVector(clientDataHash->getByteString());
    CBORValue::MapValue statement;
    statement[CBORValue("alg"_s)] = CBORValue(-7);
    statement[CBORValue("sig"_s)] = CBORValue(signEs256(*credential.key, signedData.span()));
    CBORValue::MapValue map;
    map[CBORValue(1)] = CBORValue("packed"_s);
    map[CBORValue(2)] = CBORValue(WTF::move(authData));
    map[CBORValue(3)] = CBORValue(WTF::move(statement));
    std::fprintf(stderr, "Summit soft security key: made a%s credential for %s%s\n", discoverable ? " discoverable" : "",
        makeUTF8CString(credential.rpID).legacyCStringPointer(), pin.verified ? " (PIN verified)" : "");
    state.credentials.append(WTF::move(credential));
    return reply(CtapDeviceResponseCode::kSuccess, WTF::move(map));
}

Bytes assertion(const SoftCredential& credential, const Bytes& clientDataHash, bool userPresent, bool userVerified, std::optional<size_t> count, bool withUser)
{
    auto& state = softKeyState();
    uint8_t flags = (userPresent ? WebAuthn::userPresenceFlag : 0) | (userVerified ? WebAuthn::userVerifiedFlag : 0);
    auto authData = buildAuthData(credential.rpID, flags, ++state.signCount, { });
    Bytes signedData = authData;
    signedData.appendVector(clientDataHash);
    CBORValue::MapValue map;
    map[CBORValue(1)] = CBORValue(buildCredentialDescriptor(credential.credentialID));
    map[CBORValue(2)] = CBORValue(WTF::move(authData));
    map[CBORValue(3)] = CBORValue(signEs256(*credential.key, signedData.span()));
    if (withUser)
        map[CBORValue(4)] = CBORValue(buildUserEntityMap(credential.userHandle, credential.userName, credential.displayName));
    if (count)
        map[CBORValue(5)] = CBORValue(static_cast<int64_t>(*count));
    return reply(CtapDeviceResponseCode::kSuccess, WTF::move(map));
}

Bytes handleGetAssertion(const CBORValue::MapValue& request)
{
    auto& state = softKeyState();
    auto* rpID = field(request, 1);
    auto* clientDataHash = field(request, 2);
    if (!rpID || !rpID->isString() || !clientDataHash || !clientDataHash->isByteString())
        return reply(CtapDeviceResponseCode::kCtap2ErrMissingParameter);
    bool userPresence = option(request, 5, "up"_s).value_or(true);
    if (option(request, 5, "uv"_s).value_or(false))
        return reply(CtapDeviceResponseCode::kCtap2ErrInvalidOption);
    // The client's silent check of an allow or exclude list (up false)
    // carries its PIN auth too; a stale one does not matter there.
    auto pin = checkPinAuth(request, 6, 7, clientDataHash->getByteString());
    if (pin.error && userPresence)
        return reply(*pin.error);
    Vector<SoftCredential> matches;
    auto* allowList = field(request, 3);
    bool listed = allowList && allowList->isArray() && !allowList->getArray().isEmpty();
    for (auto& credential : state.credentials) {
        if (credential.rpID != rpID->getString())
            continue;
        bool match = !listed && credential.discoverable;
        for (size_t i = 0; listed && i < allowList->getArray().size(); ++i) {
            auto& descriptor = allowList->getArray()[i];
            auto* id = descriptor.isMap() ? field(descriptor.getMap(), "id"_s) : nullptr;
            match |= id && id->isByteString() && id->getByteString() == credential.credentialID;
        }
        if (match)
            matches.append(credential);
    }
    if (matches.isEmpty())
        return reply(CtapDeviceResponseCode::kCtap2ErrNoCredentials);
    bool verified = pin.verified && userPresence;
    // Newest first, as keys list discoverable credentials.
    matches.reverse();
    std::optional<size_t> count;
    if (!listed && matches.size() > 1)
        count = matches.size();
    std::fprintf(stderr, "Summit soft security key: %s assertion for %s, %zu credential%s%s\n", userPresence ? "an" : "a silent", makeUTF8CString(rpID->getString()).legacyCStringPointer(),
        matches.size(), matches.size() == 1 ? "" : "s", verified ? " (PIN verified)" : "");
    state.nextAssertions = matches;
    state.nextAssertions.removeAt(0);
    state.nextClientDataHash = clientDataHash->getByteString();
    state.nextUserVerified = verified;
    return assertion(matches[0], clientDataHash->getByteString(), userPresence, verified, count, !listed);
}

Bytes handleGetNextAssertion()
{
    auto& state = softKeyState();
    if (state.nextAssertions.isEmpty())
        return reply(CtapDeviceResponseCode::kCtap2ErrNotAllowed);
    auto credential = state.nextAssertions[0];
    state.nextAssertions.removeAt(0);
    return assertion(credential, state.nextClientDataHash, true, state.nextUserVerified, std::nullopt, true);
}

// What the key answers to one CTAP2 command (CTAPHID_CBOR payload), and
// whether it waits for the user's touch first.
std::pair<Bytes, bool> handleCommand(const Bytes& payload)
{
    if (payload.isEmpty())
        return { reply(CtapDeviceResponseCode::kCtap1ErrInvalidLength), false };
    auto command = payload[0];
    std::optional<CBORValue> decoded;
    if (payload.size() > 1) {
        decoded = CBORReader::read(Bytes(payload.span().subspan(1)));
        if (!decoded || !decoded->isMap())
            return { reply(CtapDeviceResponseCode::kCtap2ErrInvalidCBOR), false };
    }
    static NeverDestroyed<CBORValue::MapValue> empty;
    const auto& request = decoded ? decoded->getMap() : empty.get();
    switch (static_cast<CtapRequestCommand>(command)) {
    case CtapRequestCommand::kAuthenticatorGetInfo:
        return { handleGetInfo(), false };
    case CtapRequestCommand::kAuthenticatorClientPin:
        return { handleClientPin(request), false };
    case CtapRequestCommand::kAuthenticatorMakeCredential:
        return { handleMakeCredential(request), true };
    case CtapRequestCommand::kAuthenticatorGetAssertion: {
        bool userPresence = option(request, 5, "up"_s).value_or(true);
        return { handleGetAssertion(request), userPresence };
    }
    case CtapRequestCommand::kAuthenticatorGetNextAssertion:
        return { handleGetNextAssertion(), false };
    default:
        // authenticatorSelection (0x0B) and the rest: a touch, then success.
        if (command == 0x0B)
            return { reply(CtapDeviceResponseCode::kSuccess), true };
        return { reply(CtapDeviceResponseCode::kCtap1ErrInvalidCommand), false };
    }
}

class SoftHidConnectionHaiku final : public HidConnection {
public:
    static Ref<SoftHidConnectionHaiku> create() { return adoptRef(*new SoftHidConnectionHaiku); }

private:
    SoftHidConnectionHaiku()
        : HidConnection(nullptr) { }

    void initialize() final { setIsInitialized(true); }
    void terminate() final { setIsInitialized(false); }
    DataSent sendSync(const Vector<uint8_t>& data) final
    {
        // CTAPHID_CANCEL: the pending touch is not given.
        auto message = FidoHidMessage::createFromSerializedData(data);
        if (message && message->cmd() == FidoHidDeviceCommand::kCancel) {
            std::fprintf(stderr, "Summit soft security key: CTAPHID_CANCEL\n");
            ++m_generation;
        }
        return DataSent::Yes;
    }
    void send(Vector<uint8_t>&& data, DataSentCallback&& callback) final
    {
        RunLoop::mainSingleton().dispatch([weakThis = WeakPtr { *this }, data = WTF::move(data), callback = WTF::move(callback)]() mutable {
            RefPtr protectedThis = static_cast<SoftHidConnectionHaiku*>(weakThis.get());
            if (!protectedThis) {
                callback(DataSent::No);
                return;
            }
            callback(DataSent::Yes);
            protectedThis->packetReceived(WTF::move(data));
        });
    }

    void packetReceived(Vector<uint8_t>&& data)
    {
        if (!m_request) {
            m_request = FidoHidMessage::createFromSerializedData(data);
            if (!m_request)
                return;
        } else if (!m_request->addContinuationPacket(data)) {
            m_request = std::nullopt;
            return;
        }
        if (!m_request->messageComplete())
            return;
        auto request = WTF::move(*m_request);
        m_request = std::nullopt;
        auto channel = request.channelId();
        if (request.cmd() == FidoHidDeviceCommand::kInit) {
            auto nonce = request.getMessagePayload();
            Bytes payload = nonce;
            m_channel = ++s_lastChannel;
            for (int shift = 24; shift >= 0; shift -= 8)
                payload.append(static_cast<uint8_t>(m_channel >> shift));
            // CTAPHID protocol 2, device version 1.0.0, CBOR and wink.
            payload.appendVector(Bytes { 2, 1, 0, 0, 0x05 });
            // One packet; FidoHidMessage makes INIT requests only.
            FidoHidInitPacket packet(channel, FidoHidDeviceCommand::kInit, Bytes(payload), payload.size());
            RunLoop::mainSingleton().dispatch([weakThis = WeakPtr { *this }, report = packet.getSerializedData()]() mutable {
                if (RefPtr protectedThis = weakThis.get())
                    protectedThis->receiveReport(WTF::move(report));
            });
            return;
        }
        if (request.cmd() != FidoHidDeviceCommand::kCbor) {
            respond(FidoHidMessage::create(channel, FidoHidDeviceCommand::kError, { static_cast<uint8_t>(CtapDeviceResponseCode::kCtap1ErrInvalidCommand) }), 0_s);
            return;
        }
        auto [answer, touch] = handleCommand(request.getMessagePayload());
        respond(FidoHidMessage::create(channel, FidoHidDeviceCommand::kCbor, answer), touch ? touchDelay : 0_s);
    }

    void respond(std::optional<FidoHidMessage>&& message, Seconds delay)
    {
        if (!message)
            return;
        RunLoop::mainSingleton().dispatchAfter(delay, [weakThis = WeakPtr { *this }, message = WTF::move(*message), generation = m_generation]() mutable {
            RefPtr protectedThis = static_cast<SoftHidConnectionHaiku*>(weakThis.get());
            // Cancelled while it waited for the touch.
            if (!protectedThis || protectedThis->m_generation != generation)
                return;
            while (message.numPackets())
                protectedThis->receiveReport(message.popNextPacket());
        });
    }

    std::optional<FidoHidMessage> m_request;
    uint32_t m_channel { 0 };
    uint64_t m_generation { 0 };
    static uint32_t s_lastChannel;
};

uint32_t SoftHidConnectionHaiku::s_lastChannel = 0x51000000;

class SoftKeyServiceHaiku final : public FidoService {
public:
    static Ref<SoftKeyServiceHaiku> create(AuthenticatorTransportServiceObserver& observer) { return adoptRef(*new SoftKeyServiceHaiku(observer)); }

private:
    explicit SoftKeyServiceHaiku(AuthenticatorTransportServiceObserver& observer)
        : FidoService(observer) { }
    void startDiscoveryInternal() final
    {
        std::fprintf(stderr, "Summit soft security key: plugged in (%s)\n", softKeyState().pinHash ? "with a PIN" : "no PIN");
        getInfo(CtapHidDriver::create(SoftHidConnectionHaiku::create()));
    }
};

} // namespace

bool softSecurityKeyEnabledHaiku()
{
    const char* value = std::getenv("SUMMIT_WEBAUTHN_SOFT_KEY");
    return value && *value && std::strcmp(value, "0");
}

Ref<AuthenticatorTransportService> createSoftSecurityKeyServiceHaiku(AuthenticatorTransportServiceObserver& observer)
{
    return SoftKeyServiceHaiku::create(observer);
}

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
