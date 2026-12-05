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
#include "DawnCommandEncoder.h"

#if USE(DAWN)

#include "DawnBuffer.h"
#include "DawnConversions.h"
#include "DawnObjects.h"
#include "DawnPassEncoders.h"
#include "DawnTexture.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(CommandEncoder);

CommandEncoder::CommandEncoder(WebGPUPtr<WGPUCommandEncoder>&& commandEncoder)
    : m_backing(WTF::move(commandEncoder))
{
}

CommandEncoder::~CommandEncoder() = default;

// The API lets an attachment name a texture instead of a view (the GPUTexture shorthand); Dawn
// takes views only, so such a texture stands for its default view.
static WGPUTextureView attachmentView(const RenderPassAttachmentView& view, Vector<WebGPUPtr<WGPUTextureView>>& defaultViews)
{
    if (auto* textureView = std::get_if<Ref<WebGPU::TextureView>>(&view))
        return downcast<TextureView>(textureView->get()).backing();
    return defaultView(std::get<Ref<WebGPU::Texture>>(view).get(), defaultViews);
}

static WGPUPassTimestampWrites toWGPU(const PassTimestampWrites& timestampWrites)
{
    return {
        .nextInChain = nullptr,
        .querySet = downcast<QuerySet>(timestampWrites.querySet.get()).backing(),
        .beginningOfPassWriteIndex = timestampWrites.beginningOfPassWriteIndex.value_or(WGPU_QUERY_SET_INDEX_UNDEFINED),
        .endOfPassWriteIndex = timestampWrites.endOfPassWriteIndex.value_or(WGPU_QUERY_SET_INDEX_UNDEFINED),
    };
}

static WGPUTexelCopyBufferInfo toWGPU(const TexelCopyBufferInfo& info)
{
    return {
        .layout = {
            .offset = info.layout.offset,
            .bytesPerRow = info.layout.bytesPerRow.value_or(WGPU_COPY_STRIDE_UNDEFINED),
            .rowsPerImage = info.layout.rowsPerImage.value_or(WGPU_COPY_STRIDE_UNDEFINED),
        },
        .buffer = downcast<Buffer>(info.buffer.get()).backing(),
    };
}

static WGPUTexelCopyTextureInfo toWGPU(const TexelCopyTextureInfo& info)
{
    return {
        .texture = downcast<Texture>(info.texture.get()).backing(),
        .mipLevel = info.mipLevel,
        .origin = toWGPU(info.origin),
        .aspect = toWGPU(info.aspect),
    };
}

RefPtr<WebGPU::RenderPassEncoder> CommandEncoder::beginRenderPass(const RenderPassDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    Vector<WebGPUPtr<WGPUTextureView>> defaultViews;

    // A missing attachment is a hole: no view.
    auto colorAttachments = WTF::map(descriptor.colorAttachments, [&](const auto& colorAttachment) -> WGPURenderPassColorAttachment {
        if (!colorAttachment)
            return WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        return {
            .nextInChain = nullptr,
            .view = attachmentView(colorAttachment->view, defaultViews),
            .depthSlice = toWGPUDepthSlice(colorAttachment->depthSlice),
            .resolveTarget = colorAttachment->resolveTarget ? attachmentView(*colorAttachment->resolveTarget, defaultViews) : nullptr,
            .loadOp = toWGPU(colorAttachment->loadOp),
            .storeOp = toWGPU(colorAttachment->storeOp),
            .clearValue = toWGPU(colorAttachment->clearValue),
        };
    });

    std::optional<WGPURenderPassDepthStencilAttachment> depthStencilAttachment;
    if (auto& attachment = descriptor.depthStencilAttachment) {
        depthStencilAttachment = WGPURenderPassDepthStencilAttachment {
            .nextInChain = nullptr,
            .view = attachmentView(attachment->view, defaultViews),
            .depthLoadOp = attachment->depthLoadOp ? toWGPU(*attachment->depthLoadOp) : WGPULoadOp_Undefined,
            .depthStoreOp = attachment->depthStoreOp ? toWGPU(*attachment->depthStoreOp) : WGPUStoreOp_Undefined,
            .depthClearValue = attachment->depthClearValue,
            .depthReadOnly = attachment->depthReadOnly,
            .stencilLoadOp = attachment->stencilLoadOp ? toWGPU(*attachment->stencilLoadOp) : WGPULoadOp_Undefined,
            .stencilStoreOp = attachment->stencilStoreOp ? toWGPU(*attachment->stencilStoreOp) : WGPUStoreOp_Undefined,
            .stencilClearValue = attachment->stencilClearValue,
            .stencilReadOnly = attachment->stencilReadOnly,
        };
    }

    std::optional<WGPUPassTimestampWrites> timestampWrites;
    if (descriptor.timestampWrites)
        timestampWrites = toWGPU(*descriptor.timestampWrites);

    WGPURenderPassMaxDrawCount maxDrawCount = WGPU_RENDER_PASS_MAX_DRAW_COUNT_INIT;
    if (descriptor.maxDrawCount)
        maxDrawCount.maxDrawCount = *descriptor.maxDrawCount;

    WGPURenderPassDescriptor backingDescriptor {
        .nextInChain = descriptor.maxDrawCount ? &maxDrawCount.chain : nullptr,
        .label = label,
        .colorAttachmentCount = colorAttachments.size(),
        .colorAttachments = colorAttachments.size() ? colorAttachments.span().data() : nullptr,
        .depthStencilAttachment = depthStencilAttachment ? &depthStencilAttachment.value() : nullptr,
        .occlusionQuerySet = descriptor.occlusionQuerySet ? downcast<QuerySet>(*descriptor.occlusionQuerySet).backing() : nullptr,
        .timestampWrites = timestampWrites ? &timestampWrites.value() : nullptr,
    };

    return RenderPassEncoder::create(adoptWebGPU(wgpuCommandEncoderBeginRenderPass(m_backing.get(), &backingDescriptor)), *this);
}

RefPtr<WebGPU::ComputePassEncoder> CommandEncoder::beginComputePass(const std::optional<ComputePassDescriptor>& descriptor)
{
    auto label = toBackingStringView(descriptor ? descriptor->label : emptyString());

    std::optional<WGPUPassTimestampWrites> timestampWrites;
    if (descriptor && descriptor->timestampWrites)
        timestampWrites = toWGPU(*descriptor->timestampWrites);

    WGPUComputePassDescriptor backingDescriptor {
        .nextInChain = nullptr,
        .label = label,
        .timestampWrites = timestampWrites ? &timestampWrites.value() : nullptr,
    };

    return ComputePassEncoder::create(adoptWebGPU(wgpuCommandEncoderBeginComputePass(m_backing.get(), &backingDescriptor)));
}

void CommandEncoder::copyBufferToBuffer(const WebGPU::Buffer& source, uint64_t sourceOffset, WebGPU::Buffer& destination, uint64_t destinationOffset, uint64_t size)
{
    wgpuCommandEncoderCopyBufferToBuffer(m_backing.get(), downcast<Buffer>(source).backing(), sourceOffset, downcast<Buffer>(destination).backing(), destinationOffset, size);
}

void CommandEncoder::copyBufferToTexture(const TexelCopyBufferInfo& source, const TexelCopyTextureInfo& destination, const Extent3D& copySize)
{
    auto backingSource = toWGPU(source);
    auto backingDestination = toWGPU(destination);
    auto backingCopySize = toWGPU(copySize);
    wgpuCommandEncoderCopyBufferToTexture(m_backing.get(), &backingSource, &backingDestination, &backingCopySize);
}

void CommandEncoder::copyTextureToBuffer(const TexelCopyTextureInfo& source, const TexelCopyBufferInfo& destination, const Extent3D& copySize)
{
    auto backingSource = toWGPU(source);
    auto backingDestination = toWGPU(destination);
    auto backingCopySize = toWGPU(copySize);
    wgpuCommandEncoderCopyTextureToBuffer(m_backing.get(), &backingSource, &backingDestination, &backingCopySize);
}

void CommandEncoder::copyTextureToTexture(const TexelCopyTextureInfo& source, const TexelCopyTextureInfo& destination, const Extent3D& copySize)
{
    auto backingSource = toWGPU(source);
    auto backingDestination = toWGPU(destination);
    auto backingCopySize = toWGPU(copySize);
    wgpuCommandEncoderCopyTextureToTexture(m_backing.get(), &backingSource, &backingDestination, &backingCopySize);
}

void CommandEncoder::clearBuffer(WebGPU::Buffer& buffer, uint64_t offset, std::optional<uint64_t> size)
{
    wgpuCommandEncoderClearBuffer(m_backing.get(), downcast<Buffer>(buffer).backing(), offset, size.value_or(WGPU_WHOLE_SIZE));
}

void CommandEncoder::pushDebugGroup(String&& groupLabel)
{
    wgpuCommandEncoderPushDebugGroup(m_backing.get(), toBackingStringView(groupLabel));
}

void CommandEncoder::popDebugGroup()
{
    wgpuCommandEncoderPopDebugGroup(m_backing.get());
}

void CommandEncoder::insertDebugMarker(String&& markerLabel)
{
    wgpuCommandEncoderInsertDebugMarker(m_backing.get(), toBackingStringView(markerLabel));
}

void CommandEncoder::writeTimestamp(WebGPU::QuerySet& querySet, uint32_t queryIndex)
{
    wgpuCommandEncoderWriteTimestamp(m_backing.get(), downcast<QuerySet>(querySet).backing(), queryIndex);
}

void CommandEncoder::resolveQuerySet(const WebGPU::QuerySet& querySet, uint32_t firstQuery, uint32_t queryCount, WebGPU::Buffer& destination, uint64_t destinationOffset)
{
    wgpuCommandEncoderResolveQuerySet(m_backing.get(), downcast<QuerySet>(querySet).backing(), firstQuery, queryCount, downcast<Buffer>(destination).backing(), destinationOffset);
}

RefPtr<WebGPU::CommandBuffer> CommandEncoder::finish(const CommandBufferDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    WGPUCommandBufferDescriptor backingDescriptor {
        .nextInChain = nullptr,
        .label = label,
    };
    return CommandBuffer::create(adoptWebGPU(wgpuCommandEncoderFinish(m_backing.get(), &backingDescriptor)));
}

// Dawn reports the errors of an encoder when it is finished, so an invalid pass is an injected
// error and a pass that Dawn rejects (one with no attachments), which the error makes an error pass.
RefPtr<WebGPU::RenderPassEncoder> CommandEncoder::beginInvalidRenderPass(String&& error)
{
    makeInvalid(WTF::move(error));
    WGPURenderPassDescriptor descriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    return RenderPassEncoder::create(adoptWebGPU(wgpuCommandEncoderBeginRenderPass(m_backing.get(), &descriptor)), *this);
}

RefPtr<WebGPU::ComputePassEncoder> CommandEncoder::beginInvalidComputePass(String&& error)
{
    makeInvalid(WTF::move(error));
    return ComputePassEncoder::create(adoptWebGPU(wgpuCommandEncoderBeginComputePass(m_backing.get(), nullptr)));
}

void CommandEncoder::makeInvalid(String&& error)
{
    wgpuCommandEncoderInjectValidationError(m_backing.get(), toBackingStringView(error));
}

void CommandEncoder::setLabel(String&& label)
{
    wgpuCommandEncoderSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(CommandBuffer);

CommandBuffer::CommandBuffer(WebGPUPtr<WGPUCommandBuffer>&& commandBuffer)
    : m_backing(WTF::move(commandBuffer))
{
}

CommandBuffer::~CommandBuffer() = default;

void CommandBuffer::setLabel(String&& label)
{
    wgpuCommandBufferSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
