// Copyright (C) 2026 Summit contributors. BSD-2-Clause.
#if __has_include("config.h")
#include "config.h"
#endif
#include "CencCryptoHaiku.h"
#include <openssl/evp.h>
#include <algorithm>
#include <climits>
#include <memory>

namespace SummitMP4 {

bool decryptCenc(std::span<const uint8_t> input, const CencSample& sample,
    const std::array<uint8_t, 16>& key, std::vector<uint8_t>& output)
{
    if (!validCencSample(sample, input.size())) return false;
    bool cbc = sample.scheme == CencScheme::CBC1 || sample.scheme == CencScheme::CBCS;
    bool pattern = sample.scheme == CencScheme::CENS || sample.scheme == CencScheme::CBCS;
    unsigned crypt = sample.cryptByteBlock, skip = sample.skipByteBlock;
    if (pattern && !crypt) {
        // 0:0 encrypts every block (cbcs audio); 0:N would encrypt nothing.
        if (skip) return false;
        crypt = 1;
    }
    // 8-byte IVs are the high half of the counter block (CTR) or are
    // zero-padded (CBC), ISO/IEC 23001-7 9.1.
    std::array<uint8_t, 16> iv { };
    std::copy(sample.iv.begin(), sample.iv.end(), iv.begin());
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!context || EVP_DecryptInit_ex(context.get(), cbc ? EVP_aes_128_cbc() : EVP_aes_128_ctr(), nullptr, key.data(), iv.data()) != 1)
        return false;
    if (cbc && EVP_CIPHER_CTX_set_padding(context.get(), 0) != 1)
        return false;
    std::vector<uint8_t> result(input.begin(), input.end());
    auto decrypt = [&](size_t at, size_t count) {
        if (!count) return true;
        int written = 0;
        return count <= INT_MAX && EVP_DecryptUpdate(context.get(), result.data() + at, &written, input.data() + at, int(count)) == 1 && written == int(count);
    };
    // One protected range. CBC leaves a trailing partial block clear, and a
    // pattern covers whole blocks only; the last group may be short.
    auto decryptRange = [&](size_t at, size_t count) {
        if (!pattern)
            return decrypt(at, cbc ? count - count % 16 : count);
        for (size_t blocks = count / 16; blocks;) {
            size_t encrypted = std::min<size_t>(crypt, blocks);
            if (!decrypt(at, encrypted * 16)) return false;
            at += encrypted * 16;
            blocks -= encrypted;
            size_t skipped = std::min<size_t>(skip, blocks);
            at += skipped * 16;
            blocks -= skipped;
        }
        return true;
    };
    if (sample.subsamples.empty()) {
        if (!decryptRange(0, input.size())) return false;
    } else {
        size_t at = 0;
        for (const auto& entry : sample.subsamples) {
            at += entry.clearBytes;
            // 'cbcs' starts every subsample's chain from the constant IV;
            // the other schemes continue across subsamples.
            if (sample.scheme == CencScheme::CBCS && EVP_DecryptInit_ex(context.get(), nullptr, nullptr, nullptr, iv.data()) != 1)
                return false;
            if (!decryptRange(at, entry.encryptedBytes)) return false;
            at += entry.encryptedBytes;
        }
    }
    std::array<uint8_t, 32> finalBytes { };
    int written = 0;
    if (EVP_DecryptFinal_ex(context.get(), finalBytes.data(), &written) != 1 || written) return false;
    output = std::move(result);
    return true;
}
} // namespace SummitMP4
