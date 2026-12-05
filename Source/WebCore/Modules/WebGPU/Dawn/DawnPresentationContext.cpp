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
#include "DawnPresentationContext.h"

#if USE(DAWN)

#include "DawnConversions.h"
#include "DawnDevice.h"
#include "DawnTexture.h"
#include "NativeImage.h"
#include <wtf/MathExtras.h>
#include <wtf/TZoneMallocInlines.h>

#if USE(SKIA)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkData.h>
#include <skia/core/SkImage.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#endif

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(PresentationContext);

PresentationContext::PresentationContext() = default;

PresentationContext::~PresentationContext() = default;

void PresentationContext::setSize(uint32_t width, uint32_t height, WebCore::AlphaPremultiplication alphaMode, bool isOpaque)
{
    m_width = width;
    m_height = height;
    m_alphaMode = alphaMode;
    m_isOpaque = isOpaque;
}

void PresentationContext::present(uint32_t)
{
    // The frame has been read back (or replaced): the canvas expires its texture, which destroys it.
    m_currentTexture = nullptr;
}

static uint32_t bytesPerPixel(WGPUTextureFormat format)
{
    return format == WGPUTextureFormat_RGBA16Float ? 8 : 4;
}

void PresentationContext::configure(const CanvasConfiguration& configuration)
{
    m_device = &downcast<Device>(configuration.device.get());
    m_format = configuration.format;
    m_backingFormat = toWGPU(configuration.format);
    // The frame is copied out for display, whatever the page asked to use it for.
    m_usage = configuration.usage | TextureUsage::CopySource;
    m_viewFormats = Vector<TextureFormat>(configuration.viewFormats);
    m_width = configuration.width;
    m_height = configuration.height;
    m_currentTexture = nullptr;
    m_readbackBuffer = nullptr;
    m_readbackBufferSize = 0;
}

void PresentationContext::unconfigure()
{
    m_device = nullptr;
    m_currentTexture = nullptr;
    m_readbackBuffer = nullptr;
    m_readbackBufferSize = 0;
}

RefPtr<WebGPU::Texture> PresentationContext::getCurrentTexture(uint32_t)
{
    RefPtr device = m_device;
    if (!device || !m_width || !m_height)
        return nullptr;

    if (!m_currentTexture) {
        auto viewFormats = WTF::map(m_viewFormats, [](auto format) {
            return toWGPU(format);
        });
        WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
        descriptor.label = toBackingStringView("canvas backing"_s);
        descriptor.usage = toWGPU(m_usage);
        descriptor.dimension = WGPUTextureDimension_2D;
        descriptor.size = { m_width, m_height, 1 };
        descriptor.format = m_backingFormat;
        descriptor.viewFormatCount = viewFormats.size();
        descriptor.viewFormats = viewFormats.size() ? viewFormats.span().data() : nullptr;
        TextureInfo info {
            .width = m_width,
            .height = m_height,
            .format = m_format,
            .usage = m_usage,
        };
        m_currentTexture = Texture::create(adoptWebGPU(wgpuDeviceCreateTexture(device->backing(), &descriptor)), info, *device);
    }
    return m_currentTexture;
}

static uint8_t halfToUnorm8(uint16_t half)
{
    uint32_t sign = half >> 15;
    uint32_t exponent = (half >> 10) & 0x1f;
    uint32_t mantissa = half & 0x3ff;
    float value;
    if (!exponent)
        value = std::ldexp(static_cast<float>(mantissa), -24);
    else if (exponent == 31)
        value = mantissa ? 0 : 1;
    else
        value = std::ldexp(static_cast<float>(mantissa | 0x400), static_cast<int>(exponent) - 25);
    if (sign)
        return 0;
    return static_cast<uint8_t>(std::clamp(value, 0.f, 1.f) * 255.f + 0.5f);
}

RefPtr<WebCore::NativeImage> PresentationContext::readCurrentFrame()
{
#if USE(SKIA)
    RefPtr device = m_device;
    RefPtr currentTexture = m_currentTexture;
    if (!currentTexture || !device || !m_width || !m_height)
        return nullptr;

    if (m_backingFormat != WGPUTextureFormat_BGRA8Unorm && m_backingFormat != WGPUTextureFormat_RGBA8Unorm && m_backingFormat != WGPUTextureFormat_RGBA16Float)
        return nullptr;

    uint32_t sourceBytesPerRow = roundUpToMultipleOf<256>(m_width * bytesPerPixel(m_backingFormat));
    uint64_t size = static_cast<uint64_t>(sourceBytesPerRow) * m_height;
    if (!m_readbackBuffer || m_readbackBufferSize < size) {
        WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
        descriptor.label = toBackingStringView("canvas read-back"_s);
        descriptor.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
        descriptor.size = size;
        m_readbackBuffer = adoptWebGPU(wgpuDeviceCreateBuffer(device->backing(), &descriptor));
        m_readbackBufferSize = size;
    }

    auto encoder = adoptWebGPU(wgpuDeviceCreateCommandEncoder(device->backing(), nullptr));
    WGPUTexelCopyTextureInfo source {
        .texture = currentTexture->backing(),
        .mipLevel = 0,
        .origin = { 0, 0, 0 },
        .aspect = WGPUTextureAspect_All,
    };
    WGPUTexelCopyBufferInfo destination {
        .layout = { .offset = 0, .bytesPerRow = sourceBytesPerRow, .rowsPerImage = m_height },
        .buffer = m_readbackBuffer.get(),
    };
    WGPUExtent3D copySize { m_width, m_height, 1 };
    wgpuCommandEncoderCopyTextureToBuffer(encoder.get(), &source, &destination, &copySize);
    auto commandBuffer = adoptWebGPU(wgpuCommandEncoderFinish(encoder.get(), nullptr));
    auto queue = adoptWebGPU(wgpuDeviceGetQueue(device->backing()));
    WGPUCommandBuffer commandBuffers[] = { commandBuffer.get() };
    wgpuQueueSubmit(queue.get(), 1, commandBuffers);

    WGPUMapAsyncStatus mapStatus = WGPUMapAsyncStatus_Error;
    WGPUBufferMapCallbackInfo callbackInfo = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    callbackInfo.mode = WGPUCallbackMode_WaitAnyOnly;
    callbackInfo.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* userdata, void*) {
        *static_cast<WGPUMapAsyncStatus*>(userdata) = status;
    };
    callbackInfo.userdata1 = &mapStatus;
    WGPUFutureWaitInfo waitInfo { wgpuBufferMapAsync(m_readbackBuffer.get(), WGPUMapMode_Read, 0, size, callbackInfo), false };
    // A frame that has not finished after a second is not worth waiting for.
    auto waitStatus = wgpuInstanceWaitAny(processDawnInstance(), 1, &waitInfo, 1'000'000'000);
    if (waitStatus != WGPUWaitStatus_Success || mapStatus != WGPUMapAsyncStatus_Success) {
        WTFLogAlways("WebGPU: canvas read-back failed (wait %d, map %d)", static_cast<int>(waitStatus), static_cast<int>(mapStatus));
        if (waitStatus != WGPUWaitStatus_Success) {
            // The map is still pending: drop the buffer rather than reuse it.
            m_readbackBuffer = nullptr;
            m_readbackBufferSize = 0;
        }
        return nullptr;
    }

    auto* mapped = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(m_readbackBuffer.get(), 0, size));
    if (!mapped) {
        wgpuBufferUnmap(m_readbackBuffer.get());
        return nullptr;
    }
    auto sourceBytes = unsafeMakeSpan(mapped, static_cast<size_t>(size));

    // Skia's N32 is BGRA on the CPUs Haiku runs on, as is the preferred canvas format.
    size_t destinationBytesPerRow = static_cast<size_t>(m_width) * 4;
    auto pixels = SkData::MakeUninitialized(destinationBytesPerRow * m_height);
    auto destinationBytes = unsafeMakeSpan(static_cast<uint8_t*>(pixels->writable_data()), pixels->size());
    for (uint32_t y = 0; y < m_height; ++y) {
        auto sourceRow = sourceBytes.subspan(static_cast<size_t>(y) * sourceBytesPerRow, sourceBytesPerRow);
        auto destinationRow = destinationBytes.subspan(static_cast<size_t>(y) * destinationBytesPerRow, destinationBytesPerRow);
        switch (m_backingFormat) {
        case WGPUTextureFormat_BGRA8Unorm:
            memcpySpan(destinationRow, sourceRow.first(destinationBytesPerRow));
            break;
        case WGPUTextureFormat_RGBA8Unorm:
            for (size_t x = 0; x < destinationBytesPerRow; x += 4) {
                destinationRow[x] = sourceRow[x + 2];
                destinationRow[x + 1] = sourceRow[x + 1];
                destinationRow[x + 2] = sourceRow[x];
                destinationRow[x + 3] = sourceRow[x + 3];
            }
            break;
        default: { // RGBA16Float
            auto halves = spanReinterpretCast<const uint16_t>(sourceRow.first(static_cast<size_t>(m_width) * 8));
            for (uint32_t x = 0; x < m_width; ++x) {
                destinationRow[x * 4] = halfToUnorm8(halves[x * 4 + 2]);
                destinationRow[x * 4 + 1] = halfToUnorm8(halves[x * 4 + 1]);
                destinationRow[x * 4 + 2] = halfToUnorm8(halves[x * 4]);
                destinationRow[x * 4 + 3] = halfToUnorm8(halves[x * 4 + 3]);
            }
            break;
        }
        }
        // An opaque canvas ignores what the page wrote into alpha.
        if (m_isOpaque) {
            for (size_t x = 3; x < destinationBytesPerRow; x += 4)
                destinationRow[x] = 255;
        }
    }
    wgpuBufferUnmap(m_readbackBuffer.get());

    auto info = SkImageInfo::MakeN32(m_width, m_height, m_isOpaque ? kOpaque_SkAlphaType : (m_alphaMode == WebCore::AlphaPremultiplication::Premultiplied ? kPremul_SkAlphaType : kUnpremul_SkAlphaType));
    auto image = SkImages::RasterFromData(info, WTF::move(pixels), destinationBytesPerRow);
    if (!image)
        return nullptr;
    return WebCore::NativeImage::create(WTF::move(image));
#else
    return nullptr;
#endif
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
