// Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
namespace WebCore {
// Packed, straight-alpha sRGB RGBA. The codec never opens a file or launches
// a program; bounded memory streams serve both the container and bitstream.
struct JPEGXRImage {
    unsigned width = 0, height = 0;
    bool hasAlpha = false;
    std::vector<uint8_t> pixels, colorProfile;
};
std::optional<JPEGXRImage> decodeJPEGXR(std::span<const uint8_t>, bool onlySize = false);
std::vector<uint8_t> encodeJPEGXR(std::span<const uint8_t>, unsigned width, unsigned height,
    unsigned stride, std::optional<double> quality);
}
