/*
 * Copyright (C) 2026 Haiku, Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR OR ITS CONTRIBUTORS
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

#include "GPU.h"
#include "GPUCanvasConfiguration.h"
#include "GPUCanvasContext.h"
#include "GPUCompositorIntegration.h"
#include "GPUPresentationContext.h"
#include "GPUTexture.h"
#include "GraphicsLayerContentsDisplayDelegate.h"
#include "HTMLCanvasElement.h"
#include "OffscreenCanvas.h"
#include <wtf/Ref.h>
#include <wtf/RefPtr.h>

namespace WebCore {

class Document;
class NativeImage;

// A "webgpu" canvas context on WebGPU's Dawn backend (Modules/WebGPU/Dawn). Each frame is a
// texture that is read back into a picture when the canvas is prepared for display; the picture
// becomes the contents of the canvas's coordinated graphics layer.
class GPUCanvasContextDawn final : public GPUCanvasContext {
    WTF_MAKE_TZONE_ALLOCATED(GPUCanvasContextDawn);
public:
    static std::unique_ptr<GPUCanvasContextDawn> create(CanvasBase&, GPU&, Document*);

    ~GPUCanvasContextDawn();

    // CanvasRenderingContext.
    ColorSpace colorSpace() const final { return ColorSpace::SRGB(); }
    bool compositingResultsNeedUpdating() const final { return m_compositingResultsNeedsUpdating; }
    RefPtr<GraphicsLayerContentsDisplayDelegate> layerContentsDisplayDelegate() final;
    bool needsPreparationForDisplay() const final { return true; }
    void prepareForDisplay() final;
    PixelFormat pixelFormat() const final;
    bool isOpaque() const final;
    void didUpdateCanvasSizeProperties(bool) final;
    RefPtr<ImageBuffer> surfaceBufferToImageBuffer(SurfaceBuffer) final;
    RefPtr<NativeImage> surfaceBufferToNativeImage(SurfaceBuffer) final;
    bool isSurfaceBufferTransparentBlack(SurfaceBuffer) const final { return false; }
    RefPtr<ImageBuffer> transferToImageBuffer() final;

    // GPUCanvasContext.
    CanvasType canvas() final;
    ExceptionOr<void> configure(GPUCanvasConfiguration&&) final;
    void unconfigure() final;
    std::optional<GPUCanvasConfiguration> getConfiguration() const final;
    GPUDevice* device() const final { return m_configuration ? m_configuration->device.ptr() : nullptr; }
    ExceptionOr<Ref<GPUTexture>> getCurrentTexture() final;

private:
    GPUCanvasContextDawn(CanvasBase&, Ref<GPUCompositorIntegration>&&, Ref<GPUPresentationContext>&&);

    CanvasType htmlOrOffscreenCanvas() const;
    ExceptionOr<void> configure(GPUCanvasConfiguration&&, bool dueToReshape);
    // Reads the frame drawn since the last one back from the GPU, and ends it.
    void presentPendingFrame();
    RefPtr<NativeImage> displayImage();
    void updateMemoryCost() const;

    struct Configuration {
        Ref<GPUDevice> device;
        GPUTextureFormat format { GPUTextureFormat::Bgra8unorm };
        GPUTextureUsageFlags usage { GPUTextureUsage::RENDER_ATTACHMENT };
        Vector<GPUTextureFormat> viewFormats;
        PredefinedColorSpace colorSpace { PredefinedColorSpace::SRGB };
        GPUCanvasToneMapping toneMapping;
        GPUCanvasAlphaMode compositingAlphaMode { GPUCanvasAlphaMode::Opaque };
    };
    std::optional<Configuration> m_configuration;

    const Ref<GraphicsLayerContentsDisplayDelegate> m_layerContentsDisplayDelegate;
    const Ref<GPUCompositorIntegration> m_compositorIntegration;
    const Ref<GPUPresentationContext> m_presentationContext;
    RefPtr<GPUTexture> m_currentTexture;
    GPUIntegerCoordinate m_width { 0 };
    GPUIntegerCoordinate m_height { 0 };
    uint32_t m_frameIndex { 0 };
    bool m_compositingResultsNeedsUpdating { false };
};

} // namespace WebCore

#endif // USE(DAWN)
