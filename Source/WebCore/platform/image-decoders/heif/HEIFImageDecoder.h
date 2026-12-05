// Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "ScalableImageDecoder.h"
#if USE(HEIF)
namespace WebCore {
// The primary still image, including HEIF crops, rotation and alpha. libheif
// validates item graphs and decodes HEVC; ImageBackingStore owns final pixels.
class HEIFImageDecoder final : public ScalableImageDecoder {
public:
    static Ref<ScalableImageDecoder> create(AlphaOption alpha, GammaAndColorProfileOption color)
    {
        return adoptRef(*new HEIFImageDecoder(alpha, color));
    }
    String filenameExtension() const final { return "heic"_s; }
    ScalableImageDecoderFrame* frameBufferAtIndex(size_t) final;
private:
    HEIFImageDecoder(AlphaOption alpha, GammaAndColorProfileOption color) : ScalableImageDecoder(alpha, color) { }
    void tryDecodeSize(bool allDataReceived) final { decode(true, allDataReceived); }
    void decode(bool onlySize, bool allDataReceived);
};
}
#endif
