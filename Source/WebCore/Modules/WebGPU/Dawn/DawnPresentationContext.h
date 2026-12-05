/*
 * Copyright (C) 2023 Apple Inc. All rights reserved.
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

#pragma once

#if USE(DAWN)

#include "DawnUtilities.h"
#include <WebCore/AlphaPremultiplication.h>
#include <WebCore/WebGPUCppAPI.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/TypeCasts.h>

namespace WebCore {
class NativeImage;
}

namespace WebGPU::Dawn {

class Device;
class Texture;

// A WebGPU canvas on Dawn. There is no surface: each frame is an ordinary texture, which the
// compositor integration (WebCore::WebGPUCompositorIntegrationDawn) reads back into a picture when
// the canvas is prepared for display.
class PresentationContext final : public WebGPU::PresentationContext {
    WTF_MAKE_TZONE_ALLOCATED(PresentationContext);
public:
    static Ref<PresentationContext> create()
    {
        return adoptRef(*new PresentationContext);
    }

    ~PresentationContext();

    // What the canvas says through WebGPUCompositorIntegration::configureRenderBuffers().
    void setSize(uint32_t width, uint32_t height, WebCore::AlphaPremultiplication, bool isOpaque);

    // Copies the current frame into a picture, waiting for the GPU. nullptr when there is no
    // frame or the copy failed.
    RefPtr<WebCore::NativeImage> readCurrentFrame();

    void configure(const WebGPU::CanvasConfiguration&) final;
    void unconfigure() final;
    void present(uint32_t frameIndex) final;
    RefPtr<WebGPU::Texture> getCurrentTexture(uint32_t frameIndex) final;
    void renderBufferWasReplaced(uint32_t) final { }
    Seconds lastFrameGPUCost() const final { return m_lastFrameGPUCost; }
    Seconds lastFramePresentStall() const final { return 0_s; }
    void setLabel(String&&) final { }
    bool isValid() const final { return true; }

    void setLastFrameGPUCost(Seconds cost) { m_lastFrameGPUCost = cost; }

private:
    PresentationContext();

    RefPtr<Device> m_device;
    WebGPU::TextureFormat m_format { WebGPU::TextureFormat::Bgra8unorm };
    WGPUTextureFormat m_backingFormat { WGPUTextureFormat_BGRA8Unorm };
    OptionSet<WebGPU::TextureUsage> m_usage { WebGPU::TextureUsage::RenderAttachment };
    Vector<WebGPU::TextureFormat> m_viewFormats;
    uint32_t m_width { 0 };
    uint32_t m_height { 0 };
    WebCore::AlphaPremultiplication m_alphaMode { WebCore::AlphaPremultiplication::Premultiplied };
    bool m_isOpaque { true };

    RefPtr<Texture> m_currentTexture;

    // The read-back buffer, kept from frame to frame.
    WebGPUPtr<WGPUBuffer> m_readbackBuffer;
    uint64_t m_readbackBufferSize { 0 };

    Seconds m_lastFrameGPUCost;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::PresentationContext)
    static bool isType(const WebGPU::PresentationContext&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
