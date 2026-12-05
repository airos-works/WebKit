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
#include <WebCore/WebGPUCppAPI.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/TypeCasts.h>

namespace WebGPU::Dawn {

class CommandEncoder;

class ComputePassEncoder final : public WebGPU::ComputePassEncoder {
    WTF_MAKE_TZONE_ALLOCATED(ComputePassEncoder);
public:
    static Ref<ComputePassEncoder> create(WebGPUPtr<WGPUComputePassEncoder>&& backing)
    {
        return adoptRef(*new ComputePassEncoder(WTF::move(backing)));
    }

    ~ComputePassEncoder();

    WGPUComputePassEncoder backing() const { return m_backing.get(); }

    void setPipeline(const WebGPU::ComputePipeline&) final;
    void dispatch(uint32_t workgroupCountX, uint32_t workgroupCountY = 1, uint32_t workgroupCountZ = 1) final;
    void dispatchIndirect(const WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset) final;
    void end() final;
    void setBindGroup(uint32_t index, const WebGPU::BindGroup*, std::optional<std::span<const uint32_t>> dynamicOffsets) final;
    void setImmediates(uint32_t rangeOffset, std::span<const uint8_t> data) final;
    void pushDebugGroup(String&& groupLabel) final;
    void popDebugGroup() final;
    void insertDebugMarker(String&& markerLabel) final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit ComputePassEncoder(WebGPUPtr<WGPUComputePassEncoder>&&);

    const WebGPUPtr<WGPUComputePassEncoder> m_backing;
};

class RenderPassEncoder final : public WebGPU::RenderPassEncoder {
    WTF_MAKE_TZONE_ALLOCATED(RenderPassEncoder);
public:
    static Ref<RenderPassEncoder> create(WebGPUPtr<WGPURenderPassEncoder>&& backing, CommandEncoder& parent)
    {
        return adoptRef(*new RenderPassEncoder(WTF::move(backing), parent));
    }

    ~RenderPassEncoder();

    WGPURenderPassEncoder backing() const { return m_backing.get(); }

    void setPipeline(const WebGPU::RenderPipeline&) final;
    void setIndexBuffer(WebGPU::Buffer&, WebGPU::IndexFormat, uint64_t offset, std::optional<uint64_t> size) final;
    void setVertexBuffer(uint32_t slot, WebGPU::Buffer*, uint64_t offset, std::optional<uint64_t> size) final;
    void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) final;
    void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) final;
    void drawIndirect(WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset) final;
    void drawIndexedIndirect(WebGPU::Buffer& indirectBuffer, uint64_t indirectOffset) final;
    void setBindGroup(uint32_t index, const WebGPU::BindGroup*, std::optional<std::span<const uint32_t>> dynamicOffsets) final;
    void setImmediates(uint32_t rangeOffset, std::span<const uint8_t> data) final;
    void pushDebugGroup(String&& groupLabel) final;
    void popDebugGroup() final;
    void insertDebugMarker(String&& markerLabel) final;
    void setViewport(float x, float y, float width, float height, float minDepth, float maxDepth) final;
    void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height) final;
    void setBlendConstant(const WebGPU::Color&) final;
    void setStencilReference(uint32_t) final;
    void beginOcclusionQuery(uint32_t queryIndex) final;
    void endOcclusionQuery() final;
    void executeBundles(std::span<const Ref<WebGPU::RenderBundle>>) final;
    void end() final;
    void makeInvalid(String&& error) final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    RenderPassEncoder(WebGPUPtr<WGPURenderPassEncoder>&&, CommandEncoder&);

    const WebGPUPtr<WGPURenderPassEncoder> m_backing;
    // Dawn reports the errors of a pass when its encoder is finished.
    const Ref<CommandEncoder> m_parent;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::ComputePassEncoder)
    static bool isType(const WebGPU::ComputePassEncoder&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::RenderPassEncoder)
    static bool isType(const WebGPU::RenderPassEncoder&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
