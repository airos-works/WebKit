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

class CommandEncoder final : public WebGPU::CommandEncoder {
    WTF_MAKE_TZONE_ALLOCATED(CommandEncoder);
public:
    static Ref<CommandEncoder> create(WebGPUPtr<WGPUCommandEncoder>&& backing)
    {
        return adoptRef(*new CommandEncoder(WTF::move(backing)));
    }

    ~CommandEncoder();

    WGPUCommandEncoder backing() const { return m_backing.get(); }

    RefPtr<WebGPU::RenderPassEncoder> beginRenderPass(const WebGPU::RenderPassDescriptor&) final;
    RefPtr<WebGPU::ComputePassEncoder> beginComputePass(const std::optional<WebGPU::ComputePassDescriptor>&) final;
    void copyBufferToBuffer(const WebGPU::Buffer& source, uint64_t sourceOffset, WebGPU::Buffer& destination, uint64_t destinationOffset, uint64_t size) final;
    void copyBufferToTexture(const WebGPU::TexelCopyBufferInfo& source, const WebGPU::TexelCopyTextureInfo& destination, const WebGPU::Extent3D& copySize) final;
    void copyTextureToBuffer(const WebGPU::TexelCopyTextureInfo& source, const WebGPU::TexelCopyBufferInfo& destination, const WebGPU::Extent3D& copySize) final;
    void copyTextureToTexture(const WebGPU::TexelCopyTextureInfo& source, const WebGPU::TexelCopyTextureInfo& destination, const WebGPU::Extent3D& copySize) final;
    void clearBuffer(WebGPU::Buffer&, uint64_t offset = 0, std::optional<uint64_t> size = std::nullopt) final;
    void pushDebugGroup(String&& groupLabel) final;
    void popDebugGroup() final;
    void insertDebugMarker(String&& markerLabel) final;
    void writeTimestamp(WebGPU::QuerySet&, uint32_t queryIndex) final;
    void resolveQuerySet(const WebGPU::QuerySet&, uint32_t firstQuery, uint32_t queryCount, WebGPU::Buffer& destination, uint64_t destinationOffset) final;
    RefPtr<WebGPU::CommandBuffer> finish(const WebGPU::CommandBufferDescriptor&) final;
    RefPtr<WebGPU::RenderPassEncoder> beginInvalidRenderPass(String&& error) final;
    RefPtr<WebGPU::ComputePassEncoder> beginInvalidComputePass(String&& error) final;
    void makeInvalid(String&& error) final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit CommandEncoder(WebGPUPtr<WGPUCommandEncoder>&&);

    const WebGPUPtr<WGPUCommandEncoder> m_backing;
};

class CommandBuffer final : public WebGPU::CommandBuffer {
    WTF_MAKE_TZONE_ALLOCATED(CommandBuffer);
public:
    static Ref<CommandBuffer> create(WebGPUPtr<WGPUCommandBuffer>&& backing)
    {
        return adoptRef(*new CommandBuffer(WTF::move(backing)));
    }

    ~CommandBuffer();

    WGPUCommandBuffer backing() const { return m_backing.get(); }

    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit CommandBuffer(WebGPUPtr<WGPUCommandBuffer>&&);

    const WebGPUPtr<WGPUCommandBuffer> m_backing;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::CommandEncoder)
    static bool isType(const WebGPU::CommandEncoder&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::CommandBuffer)
    static bool isType(const WebGPU::CommandBuffer&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
