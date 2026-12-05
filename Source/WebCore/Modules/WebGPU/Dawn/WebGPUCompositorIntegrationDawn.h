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

#include <WebCore/WebGPUCompositorIntegration.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/TypeCasts.h>

namespace WebGPU::Dawn {
class PresentationContext;
}

namespace WebCore {

// Hands the canvas its frames as pictures (NativeImage), read back from the GPU: the canvas
// (GPUCanvasContextDawn) gives them to its compositing layer, and draws them for toDataURL() and
// drawImage(). There are no render buffers, so every buffer index means the last frame.
class WebGPUCompositorIntegrationDawn final : public WebGPUCompositorIntegration {
    WTF_MAKE_TZONE_ALLOCATED(WebGPUCompositorIntegrationDawn);
public:
    static Ref<WebGPUCompositorIntegrationDawn> create()
    {
        return adoptRef(*new WebGPUCompositorIntegrationDawn);
    }

    ~WebGPUCompositorIntegrationDawn();

    // The presentation context made for this integration, which it reads the frames of.
    void setPresentationContext(::WebGPU::Dawn::PresentationContext&);

    void configureRenderBuffers(int width, int height, AlphaPremultiplication, bool isOpaque) final;
    void prepareForDisplay(uint32_t frameIndex, CompletionHandler<void()>&&) final;
    Seconds lastFrameGPUCost() const final { return m_lastFrameGPUCost; }
    RefPtr<NativeImage> copyNativeImage(uint32_t bufferIndex) final;
#if ENABLE(MEDIA_STREAM) || ENABLE(WEB_CODECS)
    RefPtr<VideoFrame> copyVideoFrame(uint32_t bufferIndex) final;
#endif
    void updateContentsHeadroom(float) final { }

private:
    WebGPUCompositorIntegrationDawn();

    RefPtr<::WebGPU::Dawn::PresentationContext> m_presentationContext;
    RefPtr<NativeImage> m_displayImage;
    Seconds m_lastFrameGPUCost;
};

} // namespace WebCore

// The Dawn integration makes every compositor integration of the Dawn build: neither the GPU
// process's proxies nor the WebGPU implementation's ones exist there.
SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::WebGPUCompositorIntegrationDawn)
    static bool isType(const WebCore::WebGPUCompositorIntegration& integration) { return !integration.isRemoteCompositorIntegrationProxy() && !integration.isWebGPUCompositorIntegrationImpl(); }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
