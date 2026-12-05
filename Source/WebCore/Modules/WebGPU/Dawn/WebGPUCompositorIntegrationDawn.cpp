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

#include "config.h"
#include "WebGPUCompositorIntegrationDawn.h"

#if USE(DAWN)

#include "DawnPresentationContext.h"
#include "NativeImage.h"
#include <wtf/MonotonicTime.h>
#include <wtf/TZoneMallocInlines.h>

#if ENABLE(MEDIA_STREAM) || ENABLE(WEB_CODECS)
#include "VideoFrame.h"
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebGPUCompositorIntegrationDawn);

WebGPUCompositorIntegrationDawn::WebGPUCompositorIntegrationDawn() = default;

WebGPUCompositorIntegrationDawn::~WebGPUCompositorIntegrationDawn() = default;

void WebGPUCompositorIntegrationDawn::setPresentationContext(::WebGPU::Dawn::PresentationContext& presentationContext)
{
    m_presentationContext = &presentationContext;
}

void WebGPUCompositorIntegrationDawn::configureRenderBuffers(int width, int height, AlphaPremultiplication alphaMode, bool isOpaque)
{
    m_displayImage = nullptr;
    if (RefPtr presentationContext = m_presentationContext)
        presentationContext->setSize(std::max(width, 0), std::max(height, 0), alphaMode, isOpaque);
}

void WebGPUCompositorIntegrationDawn::prepareForDisplay(uint32_t frameIndex, CompletionHandler<void()>&& completionHandler)
{
    if (RefPtr presentationContext = m_presentationContext) {
        auto start = MonotonicTime::now();
        if (RefPtr image = presentationContext->readCurrentFrame())
            m_displayImage = WTF::move(image);
        m_lastFrameGPUCost = MonotonicTime::now() - start;
        presentationContext->setLastFrameGPUCost(m_lastFrameGPUCost);
        // The frame is read: it ends here.
        presentationContext->present(frameIndex);
    }
    completionHandler();
}

RefPtr<NativeImage> WebGPUCompositorIntegrationDawn::copyNativeImage(uint32_t)
{
    // The picture is never drawn to, so it can be shared.
    return m_displayImage;
}

#if ENABLE(MEDIA_STREAM) || ENABLE(WEB_CODECS)
RefPtr<VideoFrame> WebGPUCompositorIntegrationDawn::copyVideoFrame(uint32_t)
{
    // The Dawn canvas does not make video frames of its pictures (GPUCanvasContextDawn has no
    // surfaceBufferToVideoFrame()).
    return nullptr;
}
#endif

} // namespace WebCore

#endif // USE(DAWN)
