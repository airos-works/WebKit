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
#include <wtf/ThreadSafeWeakPtr.h>
#include <wtf/TypeCasts.h>

namespace WebGPU::Dawn {

class Device;

class Queue final : public WebGPU::Queue {
    WTF_MAKE_TZONE_ALLOCATED(Queue);
public:
    static Ref<Queue> create(WebGPUPtr<WGPUQueue>&& backing, Device& device)
    {
        return adoptRef(*new Queue(WTF::move(backing), device));
    }

    ~Queue();

    WGPUQueue backing() const { return m_backing.get(); }

    RefPtr<WebGPU::Device> device() const final;
    void submit(Vector<Ref<WebGPU::CommandBuffer>>&&) final;
    void onSubmittedWorkDone(CompletionHandler<void(bool)>&&) final;
    void writeBuffer(WebGPU::Buffer&, uint64_t bufferOffset, std::span<const uint8_t> data) final;
    void writeTexture(const WebGPU::TexelCopyTextureInfo& destination, std::span<const uint8_t> data, const WebGPU::TexelCopyBufferLayout&, const WebGPU::Extent3D& writeSize) final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    Queue(WebGPUPtr<WGPUQueue>&&, Device&);

    const WebGPUPtr<WGPUQueue> m_backing;
    // The device keeps its queue.
    const ThreadSafeWeakPtr<Device> m_device;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Queue)
    static bool isType(const WebGPU::Queue&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
