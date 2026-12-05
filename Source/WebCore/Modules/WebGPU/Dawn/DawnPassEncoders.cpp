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
#include "DawnPassEncoders.h"

#if USE(DAWN)

#include "DawnBuffer.h"
#include "DawnCommandEncoder.h"
#include "DawnConversions.h"
#include "DawnObjects.h"
#include "DawnRenderBundleEncoder.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(ComputePassEncoder);

ComputePassEncoder::ComputePassEncoder(WebGPUPtr<WGPUComputePassEncoder>&& computePassEncoder)
    : m_backing(WTF::move(computePassEncoder))
{
}

ComputePassEncoder::~ComputePassEncoder() = default;

void ComputePassEncoder::setPipeline(const WebGPU::ComputePipeline& computePipeline)
{
    wgpuComputePassEncoderSetPipeline(m_backing.get(), downcast<ComputePipeline>(computePipeline).backing());
}

void ComputePassEncoder::dispatch(uint32_t workgroupCountX, uint32_t workgroupCountY, uint32_t workgroupCountZ)
{
    wgpuComputePassEncoderDispatchWorkgroups(m_backing.get(), workgroupCountX, workgroupCountY, workgroupCountZ);
}

void ComputePassEncoder::dispatchIndirect(const WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset)
{
    wgpuComputePassEncoderDispatchWorkgroupsIndirect(m_backing.get(), downcast<Buffer>(indirectBuffer).backing(), indirectOffset);
}

void ComputePassEncoder::end()
{
    wgpuComputePassEncoderEnd(m_backing.get());
}

void ComputePassEncoder::setBindGroup(uint32_t index, const WebGPU::BindGroup* bindGroup, std::optional<std::span<const uint32_t>> dynamicOffsets)
{
    auto offsets = dynamicOffsets.value_or(std::span<const uint32_t> { });
    wgpuComputePassEncoderSetBindGroup(m_backing.get(), index, bindGroup ? downcast<BindGroup>(*bindGroup).backing() : nullptr, offsets.size(), offsets.data());
}

void ComputePassEncoder::setImmediates(uint32_t rangeOffset, std::span<const uint8_t> data)
{
    wgpuComputePassEncoderSetImmediates(m_backing.get(), rangeOffset, data.data(), data.size());
}

void ComputePassEncoder::pushDebugGroup(String&& groupLabel)
{
    wgpuComputePassEncoderPushDebugGroup(m_backing.get(), toBackingStringView(groupLabel));
}

void ComputePassEncoder::popDebugGroup()
{
    wgpuComputePassEncoderPopDebugGroup(m_backing.get());
}

void ComputePassEncoder::insertDebugMarker(String&& markerLabel)
{
    wgpuComputePassEncoderInsertDebugMarker(m_backing.get(), toBackingStringView(markerLabel));
}

void ComputePassEncoder::setLabel(String&& label)
{
    wgpuComputePassEncoderSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderPassEncoder);

RenderPassEncoder::RenderPassEncoder(WebGPUPtr<WGPURenderPassEncoder>&& renderPassEncoder, CommandEncoder& parent)
    : m_backing(WTF::move(renderPassEncoder))
    , m_parent(parent)
{
}

RenderPassEncoder::~RenderPassEncoder() = default;

void RenderPassEncoder::setPipeline(const WebGPU::RenderPipeline& renderPipeline)
{
    wgpuRenderPassEncoderSetPipeline(m_backing.get(), downcast<RenderPipeline>(renderPipeline).backing());
}

void RenderPassEncoder::setIndexBuffer(WebGPU::Buffer& buffer, IndexFormat indexFormat, uint64_t offset, std::optional<uint64_t> size)
{
    wgpuRenderPassEncoderSetIndexBuffer(m_backing.get(), downcast<Buffer>(buffer).backing(), toWGPU(indexFormat), offset, size.value_or(WGPU_WHOLE_SIZE));
}

void RenderPassEncoder::setVertexBuffer(uint32_t slot, WebGPU::Buffer* buffer, uint64_t offset, std::optional<uint64_t> size)
{
    wgpuRenderPassEncoderSetVertexBuffer(m_backing.get(), slot, buffer ? downcast<Buffer>(*buffer).backing() : nullptr, offset, size.value_or(WGPU_WHOLE_SIZE));
}

void RenderPassEncoder::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
{
    wgpuRenderPassEncoderDraw(m_backing.get(), vertexCount, instanceCount, firstVertex, firstInstance);
}

void RenderPassEncoder::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance)
{
    wgpuRenderPassEncoderDrawIndexed(m_backing.get(), indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
}

void RenderPassEncoder::drawIndirect(WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset)
{
    wgpuRenderPassEncoderDrawIndirect(m_backing.get(), downcast<Buffer>(indirectBuffer).backing(), indirectOffset);
}

void RenderPassEncoder::drawIndexedIndirect(WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset)
{
    wgpuRenderPassEncoderDrawIndexedIndirect(m_backing.get(), downcast<Buffer>(indirectBuffer).backing(), indirectOffset);
}

void RenderPassEncoder::setBindGroup(uint32_t index, const WebGPU::BindGroup* bindGroup, std::optional<std::span<const uint32_t>> dynamicOffsets)
{
    auto offsets = dynamicOffsets.value_or(std::span<const uint32_t> { });
    wgpuRenderPassEncoderSetBindGroup(m_backing.get(), index, bindGroup ? downcast<BindGroup>(*bindGroup).backing() : nullptr, offsets.size(), offsets.data());
}

void RenderPassEncoder::setImmediates(uint32_t rangeOffset, std::span<const uint8_t> data)
{
    wgpuRenderPassEncoderSetImmediates(m_backing.get(), rangeOffset, data.data(), data.size());
}

void RenderPassEncoder::pushDebugGroup(String&& groupLabel)
{
    wgpuRenderPassEncoderPushDebugGroup(m_backing.get(), toBackingStringView(groupLabel));
}

void RenderPassEncoder::popDebugGroup()
{
    wgpuRenderPassEncoderPopDebugGroup(m_backing.get());
}

void RenderPassEncoder::insertDebugMarker(String&& markerLabel)
{
    wgpuRenderPassEncoderInsertDebugMarker(m_backing.get(), toBackingStringView(markerLabel));
}

void RenderPassEncoder::setViewport(float x, float y, float width, float height, float minDepth, float maxDepth)
{
    wgpuRenderPassEncoderSetViewport(m_backing.get(), x, y, width, height, minDepth, maxDepth);
}

void RenderPassEncoder::setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    wgpuRenderPassEncoderSetScissorRect(m_backing.get(), x, y, width, height);
}

void RenderPassEncoder::setBlendConstant(const Color& color)
{
    auto backingColor = toWGPU(color);
    wgpuRenderPassEncoderSetBlendConstant(m_backing.get(), &backingColor);
}

void RenderPassEncoder::setStencilReference(uint32_t stencilReference)
{
    wgpuRenderPassEncoderSetStencilReference(m_backing.get(), stencilReference);
}

void RenderPassEncoder::beginOcclusionQuery(uint32_t queryIndex)
{
    wgpuRenderPassEncoderBeginOcclusionQuery(m_backing.get(), queryIndex);
}

void RenderPassEncoder::endOcclusionQuery()
{
    wgpuRenderPassEncoderEndOcclusionQuery(m_backing.get());
}

void RenderPassEncoder::executeBundles(std::span<const Ref<WebGPU::RenderBundle>> renderBundles)
{
    auto backingBundles = WTF::map(renderBundles, [](auto& renderBundle) {
        return downcast<RenderBundle>(renderBundle.get()).backing();
    });
    wgpuRenderPassEncoderExecuteBundles(m_backing.get(), backingBundles.size(), backingBundles.span().data());
}

void RenderPassEncoder::end()
{
    wgpuRenderPassEncoderEnd(m_backing.get());
}

void RenderPassEncoder::makeInvalid(String&& error)
{
    // Recorded while the pass is open, the error makes the encoder report that it is locked by the
    // pass; either way finishing it is a validation error.
    m_parent->makeInvalid(WTF::move(error));
}

void RenderPassEncoder::setLabel(String&& label)
{
    wgpuRenderPassEncoderSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
