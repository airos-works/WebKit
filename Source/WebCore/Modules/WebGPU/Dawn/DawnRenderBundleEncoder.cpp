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
#include "DawnRenderBundleEncoder.h"

#if USE(DAWN)

#include "DawnBuffer.h"
#include "DawnConversions.h"
#include "DawnObjects.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderBundleEncoder);

RenderBundleEncoder::RenderBundleEncoder(WebGPUPtr<WGPURenderBundleEncoder>&& renderBundleEncoder)
    : m_backing(WTF::move(renderBundleEncoder))
{
}

RenderBundleEncoder::~RenderBundleEncoder() = default;

void RenderBundleEncoder::setPipeline(const WebGPU::RenderPipeline& renderPipeline)
{
    wgpuRenderBundleEncoderSetPipeline(m_backing.get(), downcast<RenderPipeline>(renderPipeline).backing());
}

void RenderBundleEncoder::setIndexBuffer(WebGPU::Buffer& buffer, IndexFormat indexFormat, uint64_t offset, std::optional<uint64_t> size)
{
    wgpuRenderBundleEncoderSetIndexBuffer(m_backing.get(), downcast<Buffer>(buffer).backing(), toWGPU(indexFormat), offset, size.value_or(WGPU_WHOLE_SIZE));
}

void RenderBundleEncoder::setVertexBuffer(uint32_t slot, WebGPU::Buffer* buffer, uint64_t offset, std::optional<uint64_t> size)
{
    wgpuRenderBundleEncoderSetVertexBuffer(m_backing.get(), slot, buffer ? downcast<Buffer>(*buffer).backing() : nullptr, offset, size.value_or(WGPU_WHOLE_SIZE));
}

void RenderBundleEncoder::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
{
    wgpuRenderBundleEncoderDraw(m_backing.get(), vertexCount, instanceCount, firstVertex, firstInstance);
}

void RenderBundleEncoder::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance)
{
    wgpuRenderBundleEncoderDrawIndexed(m_backing.get(), indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
}

void RenderBundleEncoder::drawIndirect(WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset)
{
    wgpuRenderBundleEncoderDrawIndirect(m_backing.get(), downcast<Buffer>(indirectBuffer).backing(), indirectOffset);
}

void RenderBundleEncoder::drawIndexedIndirect(WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset)
{
    wgpuRenderBundleEncoderDrawIndexedIndirect(m_backing.get(), downcast<Buffer>(indirectBuffer).backing(), indirectOffset);
}

void RenderBundleEncoder::setBindGroup(uint32_t index, const WebGPU::BindGroup* bindGroup, std::optional<std::span<const uint32_t>> dynamicOffsets)
{
    auto offsets = dynamicOffsets.value_or(std::span<const uint32_t> { });
    wgpuRenderBundleEncoderSetBindGroup(m_backing.get(), index, bindGroup ? downcast<BindGroup>(*bindGroup).backing() : nullptr, offsets.size(), offsets.data());
}

void RenderBundleEncoder::setImmediates(uint32_t rangeOffset, std::span<const uint8_t> data)
{
    wgpuRenderBundleEncoderSetImmediates(m_backing.get(), rangeOffset, data.data(), data.size());
}

void RenderBundleEncoder::pushDebugGroup(String&& groupLabel)
{
    wgpuRenderBundleEncoderPushDebugGroup(m_backing.get(), toBackingStringView(groupLabel));
}

void RenderBundleEncoder::popDebugGroup()
{
    wgpuRenderBundleEncoderPopDebugGroup(m_backing.get());
}

void RenderBundleEncoder::insertDebugMarker(String&& markerLabel)
{
    wgpuRenderBundleEncoderInsertDebugMarker(m_backing.get(), toBackingStringView(markerLabel));
}

RefPtr<WebGPU::RenderBundle> RenderBundleEncoder::finish(const RenderBundleDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    WGPURenderBundleDescriptor backingDescriptor {
        .nextInChain = nullptr,
        .label = label,
    };
    return RenderBundle::create(adoptWebGPU(wgpuRenderBundleEncoderFinish(m_backing.get(), &backingDescriptor)));
}

void RenderBundleEncoder::makeInvalid(String&&)
{
    // Dawn cannot inject an error into a bundle encoder, so record a command that is always invalid
    // (no device has that many vertex buffer slots): finishing the encoder is the validation error.
    wgpuRenderBundleEncoderSetVertexBuffer(m_backing.get(), std::numeric_limits<uint32_t>::max(), nullptr, 0, WGPU_WHOLE_SIZE);
}

void RenderBundleEncoder::setLabel(String&& label)
{
    wgpuRenderBundleEncoderSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderBundle);

RenderBundle::RenderBundle(WebGPUPtr<WGPURenderBundle>&& renderBundle)
    : m_backing(WTF::move(renderBundle))
{
}

RenderBundle::~RenderBundle() = default;

void RenderBundle::setLabel(String&& label)
{
    wgpuRenderBundleSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
