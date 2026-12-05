// Copyright (C) 2026 Summit contributors. BSD-2-Clause.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace SummitMP4 {
struct CencSubsample {
    uint32_t clearBytes { 0 };
    uint32_t encryptedBytes { 0 };
};
// ISO/IEC 23001-7 protection schemes. WebM encryption is CENC with an 8-byte
// IV and (for partitioned frames) subsamples.
enum class CencScheme : uint8_t { CENC, CBC1, CENS, CBCS };
struct CencSample {
    std::array<uint8_t, 16> keyID { };
    std::vector<uint8_t> iv;
    std::vector<CencSubsample> subsamples;
    CencScheme scheme { CencScheme::CENC };
    // Pattern encryption ('cens', 'cbcs'): of every cryptByteBlock +
    // skipByteBlock 16-byte blocks, the first cryptByteBlock are encrypted.
    // 0:0 means every block is.
    uint8_t cryptByteBlock { 0 };
    uint8_t skipByteBlock { 0 };
};
// AES-128 CTR ('cenc', 'cens') or CBC ('cbc1', 'cbcs'). Clear bytes do not
// consume the keystream or the CBC chain. Failure leaves output unchanged,
// and never exposes a partially decrypted sample to a decoder.
bool decryptCenc(std::span<const uint8_t> input, const CencSample&,
    const std::array<uint8_t, 16>& key, std::vector<uint8_t>& output);
inline bool validCencSample(const CencSample& sample, size_t size)
{
    if ((sample.iv.size() != 8 && sample.iv.size() != 16) || size > 64 * 1024 * 1024 || sample.subsamples.size() > 65535)
        return false;
    if (sample.cryptByteBlock > 15 || sample.skipByteBlock > 15)
        return false;
    if (sample.subsamples.empty()) return true;
    size_t remaining = size;
    for (const auto& entry : sample.subsamples) {
        if (entry.clearBytes > remaining) return false;
        remaining -= entry.clearBytes;
        if (entry.encryptedBytes > remaining) return false;
        remaining -= entry.encryptedBytes;
    }
    return !remaining;
}

} // namespace SummitMP4
