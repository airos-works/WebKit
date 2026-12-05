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
#include "DawnQueue.h"

#if USE(DAWN)

#include "DawnBuffer.h"
#include "DawnCommandEncoder.h"
#include "DawnConversions.h"
#include "DawnDevice.h"
#include "DawnTexture.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Queue);

Queue::Queue(WebGPUPtr<WGPUQueue>&& queue, Device& device)
    : m_backing(WTF::move(queue))
    , m_device(device)
{
}

Queue::~Queue() = default;

RefPtr<WebGPU::Device> Queue::device() const
{
    return m_device.get();
}

void Queue::submit(Vector<Ref<WebGPU::CommandBuffer>>&& commandBuffers)
{
    auto backingCommandBuffers = commandBuffers.map([](auto& commandBuffer) {
        return downcast<CommandBuffer>(commandBuffer.get()).backing();
    });
    wgpuQueueSubmit(m_backing.get(), backingCommandBuffers.size(), backingCommandBuffers.span().data());
}

void Queue::onSubmittedWorkDone(CompletionHandler<void(bool)>&& callback)
{
    wgpuQueueOnSubmittedWorkDone(m_backing.get(), makeDawnCallbackInfo<WGPUQueueWorkDoneCallbackInfo>([callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPUQueueWorkDoneStatus status, WGPUStringView) mutable {
        callback(status == WGPUQueueWorkDoneStatus_Success);
    }));
}

void Queue::writeBuffer(WebGPU::Buffer& buffer, uint64_t bufferOffset, std::span<const uint8_t> data)
{
    wgpuQueueWriteBuffer(m_backing.get(), downcast<Buffer>(buffer).backing(), bufferOffset, data.data(), data.size());
}

void Queue::writeTexture(const TexelCopyTextureInfo& destination, std::span<const uint8_t> data, const TexelCopyBufferLayout& dataLayout, const Extent3D& size)
{
    WGPUTexelCopyTextureInfo backingDestination {
        .texture = downcast<Texture>(destination.texture.get()).backing(),
        .mipLevel = destination.mipLevel,
        .origin = toWGPU(destination.origin),
        .aspect = toWGPU(destination.aspect),
    };
    WGPUTexelCopyBufferLayout backingDataLayout {
        .offset = dataLayout.offset,
        .bytesPerRow = dataLayout.bytesPerRow.value_or(WGPU_COPY_STRIDE_UNDEFINED),
        .rowsPerImage = dataLayout.rowsPerImage.value_or(WGPU_COPY_STRIDE_UNDEFINED),
    };
    auto backingSize = toWGPU(size);
    wgpuQueueWriteTexture(m_backing.get(), &backingDestination, data.data(), data.size(), &backingDataLayout, &backingSize);
}

void Queue::setLabel(String&& label)
{
    wgpuQueueSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
