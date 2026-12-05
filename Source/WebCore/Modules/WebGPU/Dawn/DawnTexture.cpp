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
#include "DawnTexture.h"

#if USE(DAWN)

#include "DawnConversions.h"
#include "DawnDevice.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Texture);

Texture::Texture(WebGPUPtr<WGPUTexture>&& texture, const TextureInfo& info, Device& device)
    : m_backing(WTF::move(texture))
    , m_info(info)
    , m_device(device)
{
}

Texture::~Texture() = default;

WebGPU::Device& Texture::device() const
{
    return m_device.get();
}

RefPtr<WebGPU::TextureView> Texture::createView(const std::optional<TextureViewDescriptor>& descriptor)
{
    if (!descriptor)
        return TextureView::create(adoptWebGPU(wgpuTextureCreateView(m_backing.get(), nullptr)));

    auto label = toBackingStringView(descriptor->label);
    WGPUTextureViewDescriptor backingDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.format = descriptor->format ? toWGPU(*descriptor->format) : WGPUTextureFormat_Undefined;
    backingDescriptor.dimension = descriptor->dimension ? toWGPU(*descriptor->dimension) : WGPUTextureViewDimension_Undefined;
    backingDescriptor.baseMipLevel = descriptor->baseMipLevel;
    backingDescriptor.mipLevelCount = descriptor->mipLevelCount.value_or(WGPU_MIP_LEVEL_COUNT_UNDEFINED);
    backingDescriptor.baseArrayLayer = descriptor->baseArrayLayer;
    backingDescriptor.arrayLayerCount = descriptor->arrayLayerCount.value_or(WGPU_ARRAY_LAYER_COUNT_UNDEFINED);
    backingDescriptor.aspect = toWGPU(descriptor->aspect);
    backingDescriptor.usage = toWGPU(descriptor->usage);

    // Dawn validates a swizzle against the texture-component-swizzle feature, as the spec does.
    WGPUTextureComponentSwizzleDescriptor swizzle = WGPU_TEXTURE_COMPONENT_SWIZZLE_DESCRIPTOR_INIT;
    if (!descriptor->swizzle.isIdentity()) {
        swizzle.swizzle.r = toWGPU(descriptor->swizzle.r);
        swizzle.swizzle.g = toWGPU(descriptor->swizzle.g);
        swizzle.swizzle.b = toWGPU(descriptor->swizzle.b);
        swizzle.swizzle.a = toWGPU(descriptor->swizzle.a);
        backingDescriptor.nextInChain = &swizzle.chain;
    }

    return TextureView::create(adoptWebGPU(wgpuTextureCreateView(m_backing.get(), &backingDescriptor)));
}

RefPtr<WebGPU::TextureView> Texture::createInvalidView()
{
    Ref device = m_device;
    device->pauseAllErrorReporting(true);
    auto view = adoptWebGPU(wgpuTextureCreateErrorView(m_backing.get(), nullptr));
    device->pauseAllErrorReporting(false);
    return TextureView::create(WTF::move(view));
}

void Texture::destroy()
{
    wgpuTextureDestroy(m_backing.get());
}

void Texture::undestroy()
{
    // Dawn textures cannot come back; only the Cocoa canvas asks for this.
}

void Texture::setLabel(String&& label)
{
    wgpuTextureSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(TextureView);

TextureView::TextureView(WebGPUPtr<WGPUTextureView>&& textureView)
    : m_backing(WTF::move(textureView))
{
}

TextureView::~TextureView() = default;

void TextureView::setLabel(String&& label)
{
    wgpuTextureViewSetLabel(m_backing.get(), toBackingStringView(label));
}

WGPUTextureView defaultView(const WebGPU::Texture& texture, Vector<WebGPUPtr<WGPUTextureView>>& defaultViews)
{
    defaultViews.append(adoptWebGPU(wgpuTextureCreateView(downcast<Texture>(texture).backing(), nullptr)));
    return defaultViews.last().get();
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
