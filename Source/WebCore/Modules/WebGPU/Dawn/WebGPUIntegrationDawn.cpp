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
#include "WebGPUIntegrationDawn.h"

#if USE(DAWN)

#include "DawnInstance.h"
#include "DawnPresentationContext.h"
#include "NativeImage.h"
#include "WebGPUCompositorIntegrationDawn.h"
#include "WebGPUCreateDawn.h"
#include "WebGPUPresentationContextDescriptor.h"
#include <wtf/MainThread.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebGPUIntegrationDawn);

Ref<WebGPUIntegrationDawn> WebGPUIntegrationDawn::create(Ref<::WebGPU::Dawn::Instance>&& instance)
{
    return adoptRef(*new WebGPUIntegrationDawn(WTF::move(instance)));
}

WebGPUIntegrationDawn::WebGPUIntegrationDawn(Ref<::WebGPU::Dawn::Instance>&& instance)
    : m_instance(WTF::move(instance))
{
}

WebGPUIntegrationDawn::~WebGPUIntegrationDawn() = default;

void WebGPUIntegrationDawn::destroy()
{
    // The Dawn instance belongs to the process, and lives as long as it.
}

void WebGPUIntegrationDawn::requestAdapter(const ::WebGPU::RequestAdapterOptions& options, CompletionHandler<void(RefPtr<::WebGPU::Adapter>&&)>&& callback)
{
    m_instance->requestAdapter(options, WTF::move(callback));
}

RefPtr<::WebGPU::PresentationContext> WebGPUIntegrationDawn::createPresentationContext(const WebGPUPresentationContextDescriptor& descriptor)
{
    Ref presentationContext = ::WebGPU::Dawn::PresentationContext::create();
    downcast<WebGPUCompositorIntegrationDawn>(descriptor.compositorIntegration.get()).setPresentationContext(presentationContext);
    return presentationContext;
}

RefPtr<WebGPUCompositorIntegration> WebGPUIntegrationDawn::createCompositorIntegration()
{
    return WebGPUCompositorIntegrationDawn::create();
}

void WebGPUIntegrationDawn::copyExternalImageToTexture(::WebGPU::Queue&, const WebGPUExternalImageSource&, const WebGPUImageCopyTextureTagged&, const ::WebGPU::Extent3D&)
{
    // Not on Dawn yet: copyExternalImageToTexture() leaves the texture as it was.
}

RefPtr<NativeImage> WebGPUIntegrationDawn::nativeImage(::WebGPU::Queue&, VideoFrame&)
{
    return nullptr;
}

RefPtr<::WebGPU::ExternalTexture> WebGPUIntegrationDawn::importExternalTexture(::WebGPU::Device&, const WebGPUExternalTextureDescriptor&)
{
    // Not on Dawn yet: importExternalTexture() fails.
    return nullptr;
}

RefPtr<WebGPUIntegration> createDawnGPU()
{
    ASSERT(isMainThread());
    RefPtr instance = ::WebGPU::Dawn::Instance::processInstance();
    if (!instance)
        return nullptr;
    return WebGPUIntegrationDawn::create(instance.releaseNonNull());
}

} // namespace WebCore

#endif // USE(DAWN)
