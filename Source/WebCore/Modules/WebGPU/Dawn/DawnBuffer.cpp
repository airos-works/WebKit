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
#include "DawnBuffer.h"

#if USE(DAWN)

#include "DawnConversions.h"
#include "DawnDevice.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Buffer);

Buffer::Buffer(WebGPUPtr<WGPUBuffer>&& buffer, uint64_t size, OptionSet<BufferUsage> usage, Device& device)
    : m_backing(WTF::move(buffer))
    , m_size(size)
    , m_usage(usage)
    , m_device(device)
{
}

Buffer::~Buffer() = default;

WebGPU::Device& Buffer::device() const
{
    return m_device.get();
}

uint64_t Buffer::mappedSize(uint64_t offset, std::optional<uint64_t> size) const
{
    if (size)
        return *size;
    auto bufferSize = wgpuBufferGetSize(m_backing.get());
    return bufferSize > offset ? (bufferSize - offset) : 0;
}

void Buffer::mapAsync(OptionSet<MapMode> mapMode, uint64_t offset, std::optional<uint64_t> size, CompletionHandler<void(bool)>&& callback)
{
    auto usedSize = mappedSize(offset, size);
    wgpuBufferMapAsync(m_backing.get(), toWGPU(mapMode), static_cast<size_t>(offset), static_cast<size_t>(usedSize), makeDawnCallbackInfo<WGPUBufferMapCallbackInfo>([callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPUMapAsyncStatus status, WGPUStringView) mutable {
        callback(status == WGPUMapAsyncStatus_Success);
    }));
}

void Buffer::getMappedRange(uint64_t offset, std::optional<uint64_t> size, NOESCAPE const Function<void(std::span<uint8_t>)>& callback)
{
    auto usedSize = mappedSize(offset, size);
    // The const range is there for both read and write mappings. GPUBuffer copies it into the
    // ArrayBuffer it hands out, and writes that back with copyFrom() before unmapping.
    auto* data = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(m_backing.get(), static_cast<size_t>(offset), static_cast<size_t>(usedSize)));
    if (!data) {
        callback({ });
        return;
    }
    callback(unsafeMakeSpan(const_cast<uint8_t*>(data), static_cast<size_t>(usedSize)));
}

std::span<uint8_t> Buffer::persistentMappedRange(uint64_t offset, std::optional<uint64_t> size)
{
    auto usedSize = mappedSize(offset, size);
    auto* data = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(m_backing.get(), static_cast<size_t>(offset), static_cast<size_t>(usedSize)));
    if (!data)
        return { };
    return unsafeMakeSpan(const_cast<uint8_t*>(data), static_cast<size_t>(usedSize));
}

void Buffer::copyFrom(std::span<const uint8_t> data, size_t offset)
{
    // Only a buffer mapped for writing (or at creation) has a writable range; for a read mapping
    // what the page changed is dropped, as the spec says.
    if (data.empty())
        return;
    auto* destination = static_cast<uint8_t*>(wgpuBufferGetMappedRange(m_backing.get(), offset, data.size()));
    if (!destination)
        return;
    memcpySpan(unsafeMakeSpan(destination, data.size()), data);
}

void Buffer::unmap()
{
    wgpuBufferUnmap(m_backing.get());
}

void Buffer::destroy()
{
    wgpuBufferDestroy(m_backing.get());
}

BufferMapState Buffer::mapState() const
{
    switch (wgpuBufferGetMapState(m_backing.get())) {
    case WGPUBufferMapState_Pending:
        return BufferMapState::Pending;
    case WGPUBufferMapState_Mapped:
        return BufferMapState::Mapped;
    default:
        return BufferMapState::Unmapped;
    }
}

void Buffer::setLabel(String&& label)
{
    wgpuBufferSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
