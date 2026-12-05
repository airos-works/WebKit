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

class Device;

class Buffer final : public WebGPU::Buffer {
    WTF_MAKE_TZONE_ALLOCATED(Buffer);
public:
    static Ref<Buffer> create(WebGPUPtr<WGPUBuffer>&& backing, uint64_t size, OptionSet<WebGPU::BufferUsage> usage, Device& device)
    {
        return adoptRef(*new Buffer(WTF::move(backing), size, usage, device));
    }

    ~Buffer();

    WGPUBuffer backing() const { return m_backing.get(); }

    void mapAsync(OptionSet<WebGPU::MapMode>, uint64_t offset, std::optional<uint64_t> size, CompletionHandler<void(bool)>&&) final;
    void getMappedRange(uint64_t offset, std::optional<uint64_t> size, NOESCAPE const Function<void(std::span<uint8_t>)>&) final;
    std::span<uint8_t> persistentMappedRange(uint64_t offset, std::optional<uint64_t> size) final;
    void unmap() final;
    void destroy() final;
    std::span<uint8_t> getBufferContents() final { return { }; }
    void copyFrom(std::span<const uint8_t>, size_t offset) final;
    WebGPU::Device& device() const final;
    uint64_t size() const final { return m_size; }
    OptionSet<WebGPU::BufferUsage> usage() const final { return m_usage; }
    WebGPU::BufferMapState mapState() const final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    Buffer(WebGPUPtr<WGPUBuffer>&&, uint64_t size, OptionSet<WebGPU::BufferUsage>, Device&);

    uint64_t mappedSize(uint64_t offset, std::optional<uint64_t> size) const;

    const WebGPUPtr<WGPUBuffer> m_backing;
    const uint64_t m_size;
    const OptionSet<WebGPU::BufferUsage> m_usage;
    const Ref<Device> m_device;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Buffer)
    static bool isType(const WebGPU::Buffer&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
