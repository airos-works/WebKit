// Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "ScalableImageDecoder.h"
#if USE(JPEGXR)
namespace WebCore {
class JPEGXRImageDecoder final : public ScalableImageDecoder {
public:
    static Ref<ScalableImageDecoder> create(AlphaOption alpha, GammaAndColorProfileOption color)
    { return adoptRef(*new JPEGXRImageDecoder(alpha, color)); }
    String filenameExtension() const final { return "jxr"_s; }
    ScalableImageDecoderFrame* frameBufferAtIndex(size_t) final;
private:
    JPEGXRImageDecoder(AlphaOption alpha, GammaAndColorProfileOption color) : ScalableImageDecoder(alpha, color) { }
    void tryDecodeSize(bool allDataReceived) final { decode(true, allDataReceived); }
    void decode(bool onlySize, bool allDataReceived);
};
}
#endif
