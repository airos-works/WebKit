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

// The values a texture was created with, which Dawn has no getter for in every case (an invalid
// texture has no format).
struct TextureInfo {
    uint32_t width { 0 };
    uint32_t height { 1 };
    uint32_t depthOrArrayLayers { 1 };
    uint32_t mipLevelCount { 1 };
    uint32_t sampleCount { 1 };
    WebGPU::TextureDimension dimension { WebGPU::TextureDimension::_2d };
    std::optional<WebGPU::TextureFormat> format;
    OptionSet<WebGPU::TextureUsage> usage;
};

class Texture final : public WebGPU::Texture {
    WTF_MAKE_TZONE_ALLOCATED(Texture);
public:
    static Ref<Texture> create(WebGPUPtr<WGPUTexture>&& backing, const TextureInfo& info, Device& device)
    {
        return adoptRef(*new Texture(WTF::move(backing), info, device));
    }

    ~Texture();

    WGPUTexture backing() const { return m_backing.get(); }

    WebGPU::Device& device() const final;
    RefPtr<WebGPU::TextureView> createView(const std::optional<WebGPU::TextureViewDescriptor>&) final;
    RefPtr<WebGPU::TextureView> createInvalidView() final;
    void destroy() final;
    void undestroy() final;
    uint32_t width() const final { return m_info.width; }
    uint32_t height() const final { return m_info.height; }
    uint32_t depthOrArrayLayers() const final { return m_info.depthOrArrayLayers; }
    uint32_t mipLevelCount() const final { return m_info.mipLevelCount; }
    uint32_t sampleCount() const final { return m_info.sampleCount; }
    WebGPU::TextureDimension dimension() const final { return m_info.dimension; }
    std::optional<WebGPU::TextureFormat> optionalFormat() const final { return m_info.format; }
    OptionSet<WebGPU::TextureUsage> usage() const final { return m_info.usage; }
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    Texture(WebGPUPtr<WGPUTexture>&&, const TextureInfo&, Device&);

    const WebGPUPtr<WGPUTexture> m_backing;
    const TextureInfo m_info;
    const Ref<Device> m_device;
};

class TextureView final : public WebGPU::TextureView {
    WTF_MAKE_TZONE_ALLOCATED(TextureView);
public:
    static Ref<TextureView> create(WebGPUPtr<WGPUTextureView>&& backing)
    {
        return adoptRef(*new TextureView(WTF::move(backing)));
    }

    ~TextureView();

    WGPUTextureView backing() const { return m_backing.get(); }

    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit TextureView(WebGPUPtr<WGPUTextureView>&&);

    const WebGPUPtr<WGPUTextureView> m_backing;
};

// A texture given where the API allows one in place of a view (attachments, bind group entries)
// stands for its default view, which Dawn needs: the view is appended to defaultViews, which keeps
// it until the Dawn call that takes it.
WGPUTextureView defaultView(const WebGPU::Texture&, Vector<WebGPUPtr<WGPUTextureView>>& defaultViews);

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Texture)
    static bool isType(const WebGPU::Texture&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::TextureView)
    static bool isType(const WebGPU::TextureView&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
