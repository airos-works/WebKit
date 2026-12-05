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

#include "config.h"
#include "GPUCanvasContextDawn.h"

#if USE(DAWN)

#include "CoordinatedPlatformLayerBufferNativeImage.h"
#include "Document.h"
#include "GPUAdapter.h"
#include "GPUDevice.h"
#include "GPUPresentationContextDescriptor.h"
#include "GPUTextureDescriptor.h"
#include "GraphicsContext.h"
#include "GraphicsLayerContentsDisplayDelegateCoordinated.h"
#include "ImageBuffer.h"
#include "InspectorInstrumentation.h"
#include "NativeImage.h"
#include "WebGPUCompositorIntegration.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(GPUCanvasContextDawn);

std::unique_ptr<GPUCanvasContext> GPUCanvasContext::create(CanvasBase& canvas, GPU& gpu, Document* document)
{
    auto context = GPUCanvasContextDawn::create(canvas, gpu, document);
    if (context)
        context->suspendIfNeeded();
    return context;
}

std::unique_ptr<GPUCanvasContextDawn> GPUCanvasContextDawn::create(CanvasBase& canvas, GPU& gpu, Document*)
{
    Ref backing = gpu.backing();
    RefPtr compositorIntegration = GPU::createCompositorIntegration(backing);
    if (!compositorIntegration)
        return nullptr;
    RefPtr presentationContext = GPU::createPresentationContext(backing, GPUPresentationContextDescriptor { *compositorIntegration });
    if (!presentationContext)
        return nullptr;
    return std::unique_ptr<GPUCanvasContextDawn>(new GPUCanvasContextDawn(canvas, compositorIntegration.releaseNonNull(), presentationContext.releaseNonNull()));
}

GPUCanvasContextDawn::GPUCanvasContextDawn(CanvasBase& canvas, Ref<GPUCompositorIntegration>&& compositorIntegration, Ref<GPUPresentationContext>&& presentationContext)
    : GPUCanvasContext(canvas)
    , m_layerContentsDisplayDelegate(GraphicsLayerContentsDisplayDelegateCoordinated::create())
    , m_compositorIntegration(WTF::move(compositorIntegration))
    , m_presentationContext(WTF::move(presentationContext))
    , m_width(static_cast<GPUIntegerCoordinate>(canvas.size().width()))
    , m_height(static_cast<GPUIntegerCoordinate>(canvas.size().height()))
{
}

GPUCanvasContextDawn::~GPUCanvasContextDawn()
{
    CanvasRenderingContext::updateMemoryCost(0);
    if (auto configuration = std::exchange(m_configuration, std::nullopt))
        InspectorInstrumentation::didChangeGPUDeviceClientNodes(configuration->device);
}

GPUCanvasContext::CanvasType GPUCanvasContextDawn::htmlOrOffscreenCanvas() const
{
    if (RefPtr canvas = htmlCanvas())
        return canvas.releaseNonNull();
    return downcast<OffscreenCanvas>(canvasBase());
}

GPUCanvasContext::CanvasType GPUCanvasContextDawn::canvas()
{
    return htmlOrOffscreenCanvas();
}

RefPtr<GraphicsLayerContentsDisplayDelegate> GPUCanvasContextDawn::layerContentsDisplayDelegate()
{
    return m_layerContentsDisplayDelegate.ptr();
}

PixelFormat GPUCanvasContextDawn::pixelFormat() const
{
    return isOpaque() ? PixelFormat::BGRX8 : PixelFormat::BGRA8;
}

bool GPUCanvasContextDawn::isOpaque() const
{
    return !m_configuration || m_configuration->compositingAlphaMode == GPUCanvasAlphaMode::Opaque;
}

static bool isSupportedContextFormat(GPUTextureFormat format)
{
    return format == GPUTextureFormat::Bgra8unorm || format == GPUTextureFormat::Rgba8unorm || format == GPUTextureFormat::Rgba16float;
}

ExceptionOr<void> GPUCanvasContextDawn::configure(GPUCanvasConfiguration&& configuration)
{
    return configure(WTF::move(configuration), false);
}

ExceptionOr<void> GPUCanvasContextDawn::configure(GPUCanvasConfiguration&& configuration, bool dueToReshape)
{
    if (m_configuration)
        unconfigure();

    if (configuration.usage & GPUTextureUsage::TRANSIENT_ATTACHMENT)
        return Exception { ExceptionCode::TypeError, "GPUCanvasContext.configure: Can not configure a canvas with a transient backing"_s };

    if (auto error = protect(configuration.device)->errorValidatingSupportedFormat(configuration.format))
        return Exception { ExceptionCode::TypeError, makeString("GPUCanvasContext.configure: Unsupported texture format: "_s, *error) };

    for (auto viewFormat : configuration.viewFormats) {
        if (auto error = protect(configuration.device)->errorValidatingSupportedFormat(viewFormat))
            return Exception { ExceptionCode::TypeError, makeString("Unsupported texture view format: "_s, *error) };
    }

    if (!isSupportedContextFormat(configuration.format))
        return Exception { ExceptionCode::TypeError, "GPUCanvasContext.configure: Unsupported context format."_s };

    // No HDR: the frame is read back as 8-bit sRGB.
    configuration.toneMapping.mode = GPUCanvasToneMappingMode::Standard;

    bool isOpaque = configuration.alphaMode == GPUCanvasAlphaMode::Opaque;
    m_compositorIntegration->backing().configureRenderBuffers(m_width, m_height, AlphaPremultiplication::Premultiplied, isOpaque);

    if (!m_presentationContext->configure(configuration, m_width, m_height, !dueToReshape))
        return Exception { ExceptionCode::InvalidStateError, "GPUCanvasContext.configure: Unable to configure."_s };

    m_configuration = Configuration {
        configuration.device,
        configuration.format,
        configuration.usage,
        configuration.viewFormats,
        configuration.colorSpace,
        configuration.toneMapping,
        configuration.alphaMode,
    };
    if (!dueToReshape)
        InspectorInstrumentation::didChangeGPUDeviceClientNodes(m_configuration->device);
    return { };
}

void GPUCanvasContextDawn::unconfigure()
{
    m_presentationContext->unconfigure();
    auto configuration = std::exchange(m_configuration, std::nullopt);
    if (RefPtr currentTexture = std::exchange(m_currentTexture, nullptr))
        currentTexture->destroy();
    m_compositingResultsNeedsUpdating = false;
    updateMemoryCost();
    if (configuration)
        InspectorInstrumentation::didChangeGPUDeviceClientNodes(configuration->device);
}

std::optional<GPUCanvasConfiguration> GPUCanvasContextDawn::getConfiguration() const
{
    if (!m_configuration)
        return std::nullopt;
    return GPUCanvasConfiguration {
        m_configuration->device,
        m_configuration->format,
        m_configuration->usage,
        m_configuration->viewFormats,
        m_configuration->colorSpace,
        m_configuration->toneMapping,
        m_configuration->compositingAlphaMode,
    };
}

void GPUCanvasContextDawn::didUpdateCanvasSizeProperties(bool)
{
    auto newSize = canvasBase().size();
    auto newWidth = static_cast<GPUIntegerCoordinate>(newSize.width());
    auto newHeight = static_cast<GPUIntegerCoordinate>(newSize.height());
    if (m_width == newWidth && m_height == newHeight && !m_currentTexture)
        return;

    m_width = newWidth;
    m_height = newHeight;

    // Resizing ends the frame and starts the next one at the new size, as reconfiguring does.
    auto configuration = std::exchange(m_configuration, std::nullopt);
    unconfigure();
    if (configuration) {
        GPUCanvasConfiguration canvasConfiguration {
            configuration->device,
            configuration->format,
            configuration->usage,
            configuration->viewFormats,
            configuration->colorSpace,
            configuration->toneMapping,
            configuration->compositingAlphaMode,
        };
        if (configure(WTF::move(canvasConfiguration), true).hasException())
            InspectorInstrumentation::didChangeGPUDeviceClientNodes(configuration->device);
    }
}

ExceptionOr<Ref<GPUTexture>> GPUCanvasContextDawn::getCurrentTexture()
{
    if (!m_configuration)
        return Exception { ExceptionCode::InvalidStateError, "GPUCanvasContext.getCurrentTexture: canvas is not configured"_s };

    if (RefPtr currentTexture = m_currentTexture)
        return currentTexture.releaseNonNull();

    RefPtr texture = m_presentationContext->getCurrentTexture(m_frameIndex);
    if (!texture)
        return Exception { ExceptionCode::OperationError, "GPUCanvasContext.getCurrentTexture: no texture"_s };

    // The texture stays the current one until the canvas is presented in the next rendering
    // update (https://gpuweb.github.io/gpuweb/#abstract-opdef-expire-the-current-texture).
    m_currentTexture = texture;
    m_compositingResultsNeedsUpdating = true;
    willUpdateCanvasContents();
    updateMemoryCost();
    return texture.releaseNonNull();
}

void GPUCanvasContextDawn::presentPendingFrame()
{
    if (!m_configuration || !m_compositingResultsNeedsUpdating)
        return;
    m_compositingResultsNeedsUpdating = false;
    // Reads the frame back and ends it (WebGPUCompositorIntegrationDawn).
    m_compositorIntegration->backing().prepareForDisplay(m_frameIndex, [] { });
    m_presentationContext->present();
    ++m_frameIndex;
    if (RefPtr currentTexture = std::exchange(m_currentTexture, nullptr))
        currentTexture->destroy();
    updateMemoryCost();
}

RefPtr<NativeImage> GPUCanvasContextDawn::displayImage()
{
    // There are no render buffers: every buffer index is the last frame read back.
    return m_compositorIntegration->copyNativeImage(0);
}

void GPUCanvasContextDawn::prepareForDisplay()
{
    if (!m_compositingResultsNeedsUpdating)
        return;
    presentPendingFrame();
    if (RefPtr image = displayImage())
        m_layerContentsDisplayDelegate->setDisplayBuffer(CoordinatedPlatformLayerBufferNativeImage::create(image.releaseNonNull(), nullptr));
}

RefPtr<NativeImage> GPUCanvasContextDawn::surfaceBufferToNativeImage(SurfaceBuffer sourceBuffer)
{
    // The drawing buffer is the frame being drawn: present it so that it can be read, as
    // toDataURL() and drawImage() of a canvas that was just drawn into must see it.
    if (sourceBuffer == SurfaceBuffer::DrawingBuffer && m_compositingResultsNeedsUpdating)
        prepareForDisplay();
    return displayImage();
}

RefPtr<ImageBuffer> GPUCanvasContextDawn::surfaceBufferToImageBuffer(SurfaceBuffer sourceBuffer)
{
    RefPtr scriptExecutionContext = protect(canvasBase())->scriptExecutionContext();
    if (!scriptExecutionContext)
        return nullptr;
    auto size = canvasBase().size();
    if (size.isEmpty())
        return nullptr;
    RefPtr buffer = ImageBuffer::create(size, RenderingMode::Unaccelerated, RenderingPurpose::Canvas, 1, colorSpace(), PixelFormat::BGRA8, scriptExecutionContext->graphicsClient());
    if (!buffer)
        return nullptr;
    if (RefPtr image = surfaceBufferToNativeImage(sourceBuffer)) {
        auto& context = buffer->context();
        context.drawNativeImage(*image, FloatRect { { }, buffer->logicalSize() }, FloatRect { { }, image->size() }, { CompositeOperator::Copy });
    }
    return buffer;
}

RefPtr<ImageBuffer> GPUCanvasContextDawn::transferToImageBuffer()
{
    // transferToImageBitmap() of an OffscreenCanvas: the frame ends here.
    RefPtr buffer = surfaceBufferToImageBuffer(SurfaceBuffer::DrawingBuffer);
    if (RefPtr currentTexture = std::exchange(m_currentTexture, nullptr))
        currentTexture->destroy();
    return buffer;
}

void GPUCanvasContextDawn::updateMemoryCost() const
{
    size_t cost = 0;
    if (m_currentTexture)
        cost += m_currentTexture->memoryCost();
    // The read-back picture.
    cost += static_cast<size_t>(m_width) * m_height * 4;
    CanvasRenderingContext::updateMemoryCost(cost);
}

} // namespace WebCore

#endif // USE(DAWN)
