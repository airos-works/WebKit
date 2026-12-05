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

#include <WebCore/WebGPU.h>
#include <wtf/RefCounted.h>
#include <wtf/TZoneMalloc.h>

namespace WebGPU::Dawn {
class Instance;
}

namespace WebCore {

// The root of WebGPU on Dawn (Summit's backend, in the web process). The Dawn objects implement
// the WebGPU C++ API (::WebGPU::Dawn); this adds the WebCore side: the compositor integration
// that reads the canvas frames back, and the commands that take WebCore sources.
class WebGPUIntegrationDawn final : public WebGPUIntegration, public RefCounted<WebGPUIntegrationDawn> {
    WTF_MAKE_TZONE_ALLOCATED(WebGPUIntegrationDawn);
public:
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    static Ref<WebGPUIntegrationDawn> create(Ref<::WebGPU::Dawn::Instance>&&);

    ~WebGPUIntegrationDawn();

    void destroy() final;
    void requestAdapter(const ::WebGPU::RequestAdapterOptions&, CompletionHandler<void(RefPtr<::WebGPU::Adapter>&&)>&&) final;
    RefPtr<::WebGPU::PresentationContext> createPresentationContext(const WebGPUPresentationContextDescriptor&) final;
    RefPtr<WebGPUCompositorIntegration> createCompositorIntegration() final;
    void copyExternalImageToTexture(::WebGPU::Queue&, const WebGPUExternalImageSource&, const WebGPUImageCopyTextureTagged& destination, const ::WebGPU::Extent3D& copySize) final;
    RefPtr<NativeImage> nativeImage(::WebGPU::Queue&, VideoFrame&) final;
    RefPtr<::WebGPU::ExternalTexture> importExternalTexture(::WebGPU::Device&, const WebGPUExternalTextureDescriptor&) final;

private:
    explicit WebGPUIntegrationDawn(Ref<::WebGPU::Dawn::Instance>&&);

    const Ref<::WebGPU::Dawn::Instance> m_instance;
};

} // namespace WebCore

#endif // USE(DAWN)
