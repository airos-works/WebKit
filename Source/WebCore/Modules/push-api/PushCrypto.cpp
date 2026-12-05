/*
 * Copyright (C) 2021 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "PushCrypto.h"

#include <wtf/Scope.h>

#if USE(SUMMIT)
#include <memory>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdh.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#endif

namespace WebCore::PushCrypto {

#if USE(SUMMIT)

// Haiku: OpenSSL's libcrypto, which the port's Web Crypto uses too. The EC_KEY
// interface is deprecated in OpenSSL 3 but is what CryptoKeyECOpenSSL uses,
// and it keeps the raw-key conversions (65-byte uncompressed points, 32-byte
// scalars, the formats PushDatabase stores) short.

ALLOW_DEPRECATED_DECLARATIONS_BEGIN

namespace {

struct ECKeyDeleter {
    void operator()(EC_KEY* key) const { EC_KEY_free(key); }
};
using ECKey = std::unique_ptr<EC_KEY, ECKeyDeleter>;

struct ECPointDeleter {
    void operator()(EC_POINT* point) const { EC_POINT_free(point); }
};
using ECPoint = std::unique_ptr<EC_POINT, ECPointDeleter>;

struct BignumDeleter {
    void operator()(BIGNUM* number) const { BN_clear_free(number); }
};
using Bignum = std::unique_ptr<BIGNUM, BignumDeleter>;

struct CipherContextDeleter {
    void operator()(EVP_CIPHER_CTX* context) const { EVP_CIPHER_CTX_free(context); }
};

ECKey newP256Key()
{
    return ECKey { EC_KEY_new_by_curve_name(NID_X9_62_prime256v1) };
}

// An uncompressed point (0x04 || x || y) on the key's curve, or null. OpenSSL
// refuses points that are not on the curve.
ECPoint pointFromBytes(const EC_KEY& key, std::span<const uint8_t> bytes)
{
    if (bytes.size() != p256dhPublicKeyLength)
        return nullptr;
    auto* group = EC_KEY_get0_group(&key);
    ECPoint point { EC_POINT_new(group) };
    if (!point || EC_POINT_oct2point(group, point.get(), bytes.data(), bytes.size(), nullptr) != 1)
        return nullptr;
    return point;
}

} // namespace

P256DHKeyPair P256DHKeyPair::generate(void)
{
    auto key = newP256Key();
    RELEASE_ASSERT(key && EC_KEY_generate_key(key.get()) == 1);

    Vector<uint8_t> publicKey(p256dhPublicKeyLength);
    auto publicKeyLength = EC_POINT_point2oct(EC_KEY_get0_group(key.get()), EC_KEY_get0_public_key(key.get()), POINT_CONVERSION_UNCOMPRESSED, publicKey.mutableSpan().data(), publicKey.size(), nullptr);
    RELEASE_ASSERT(publicKeyLength == p256dhPublicKeyLength);

    Vector<uint8_t> privateKey(p256dhPrivateKeyLength);
    auto privateKeyLength = BN_bn2binpad(EC_KEY_get0_private_key(key.get()), privateKey.mutableSpan().data(), privateKey.size());
    RELEASE_ASSERT(privateKeyLength == static_cast<int>(p256dhPrivateKeyLength));

    return P256DHKeyPair { WTF::move(publicKey), WTF::move(privateKey) };
}

bool validateP256DHPublicKey(std::span<const uint8_t> publicKey)
{
    auto key = newP256Key();
    if (!key)
        return false;
    auto point = pointFromBytes(*key, publicKey);
    return point && EC_KEY_set_public_key(key.get(), point.get()) == 1 && EC_KEY_check_key(key.get()) == 1;
}

std::optional<Vector<uint8_t>> computeP256DHSharedSecret(std::span<const uint8_t> publicKey, const P256DHKeyPair& keyPair)
{
    if (publicKey.size() != p256dhPublicKeyLength || keyPair.publicKey.size() != p256dhPublicKeyLength || keyPair.privateKey.size() != p256dhPrivateKeyLength)
        return std::nullopt;

    auto key = newP256Key();
    if (!key)
        return std::nullopt;
    Bignum privateKey { BN_bin2bn(keyPair.privateKey.span().data(), keyPair.privateKey.size(), nullptr) };
    auto ownPoint = pointFromBytes(*key, keyPair.publicKey.span());
    if (!privateKey || !ownPoint || EC_KEY_set_private_key(key.get(), privateKey.get()) != 1 || EC_KEY_set_public_key(key.get(), ownPoint.get()) != 1)
        return std::nullopt;

    auto peerPoint = pointFromBytes(*key, publicKey);
    if (!peerPoint)
        return std::nullopt;

    Vector<uint8_t> sharedSecret(p256dhSharedSecretLength);
    if (ECDH_compute_key(sharedSecret.mutableSpan().data(), sharedSecret.size(), peerPoint.get(), key.get(), nullptr) != static_cast<int>(p256dhSharedSecretLength))
        return std::nullopt;
    return sharedSecret;
}

Vector<uint8_t> hmacSHA256(std::span<const uint8_t> key, std::span<const uint8_t> message)
{
    Vector<uint8_t> result(sha256DigestLength);
    unsigned resultLength = result.size();
    if (!HMAC(EVP_sha256(), key.data(), key.size(), message.data(), message.size(), result.mutableSpan().data(), &resultLength) || resultLength != sha256DigestLength)
        return { };
    return result;
}

std::optional<Vector<uint8_t>> decryptAES128GCM(std::span<const uint8_t> key, std::span<const uint8_t> iv, std::span<const uint8_t> cipherTextWithTag)
{
    if (key.size() != 16 || iv.empty() || cipherTextWithTag.size() < aes128GCMTagLength)
        return std::nullopt;

    std::unique_ptr<EVP_CIPHER_CTX, CipherContextDeleter> context { EVP_CIPHER_CTX_new() };
    if (!context
        || EVP_DecryptInit_ex(context.get(), EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_IVLEN, iv.size(), nullptr) != 1
        || EVP_DecryptInit_ex(context.get(), nullptr, nullptr, key.data(), iv.data()) != 1)
        return std::nullopt;

    auto cipherText = cipherTextWithTag.first(cipherTextWithTag.size() - aes128GCMTagLength);
    auto tag = cipherTextWithTag.subspan(cipherText.size());
    Vector<uint8_t> plainText(cipherText.size());
    int length = 0;
    if (!cipherText.empty() && EVP_DecryptUpdate(context.get(), plainText.mutableSpan().data(), &length, cipherText.data(), cipherText.size()) != 1)
        return std::nullopt;
    if (EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_TAG, tag.size(), const_cast<uint8_t*>(tag.data())) != 1)
        return std::nullopt;
    int finalLength = 0;
    // Fails when the tag does not match: the message was not for these keys
    // or was altered.
    if (EVP_DecryptFinal_ex(context.get(), plainText.mutableSpan().subspan(length).data(), &finalLength) != 1)
        return std::nullopt;
    plainText.shrink(length + finalLength);
    return plainText;
}

ALLOW_DEPRECATED_DECLARATIONS_END

#elif !PLATFORM(COCOA)

P256DHKeyPair P256DHKeyPair::generate(void)
{
    return { };
}

bool validateP256DHPublicKey(std::span<const uint8_t>)
{
    return false;
}

std::optional<Vector<uint8_t>> computeP256DHSharedSecret(std::span<const uint8_t>, const P256DHKeyPair&)
{
    return std::nullopt;
}

Vector<uint8_t> hmacSHA256(std::span<const uint8_t>, std::span<const uint8_t>)
{
    return { };
}

std::optional<Vector<uint8_t>> decryptAES128GCM(std::span<const uint8_t>, std::span<const uint8_t>, std::span<const uint8_t>)
{
    return std::nullopt;
}

#endif // PLATFORM(HAIKU)

} // namespace WebCore::PushCrypto
