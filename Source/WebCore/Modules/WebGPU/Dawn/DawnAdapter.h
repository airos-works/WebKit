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
#include <wtf/Vector.h>

namespace WebGPU::Dawn {

class Instance;

class Adapter final : public WebGPU::Adapter {
    WTF_MAKE_TZONE_ALLOCATED(Adapter);
public:
    static Ref<Adapter> create(WebGPUPtr<WGPUAdapter>&& backing, Instance& instance)
    {
        return adoptRef(*new Adapter(WTF::move(backing), instance));
    }

    ~Adapter();

    WGPUAdapter backing() const { return m_backing.get(); }

    RefPtr<WebGPU::Instance> instance() const final;
    Vector<WebGPU::FeatureName> features() const final { return m_features; }
    const WebGPU::Limits& limits() const final { return m_limits; }
    WebGPU::AdapterInfo info() final { return m_info; }
    bool isXRCompatible() const final { return false; }
    void requestDevice(const WebGPU::DeviceDescriptor&, CompletionHandler<void(std::expected<Ref<WebGPU::Device>, String>&&)>&&) final;
    void setLabel(String&&) final { }
    bool isValid() const final { return !!m_backing; }

private:
    Adapter(WebGPUPtr<WGPUAdapter>&&, Instance&);

    const WebGPUPtr<WGPUAdapter> m_backing;
    const Ref<Instance> m_instance;
    // The features as Dawn names them, including the ones that the API does not have.
    Vector<WGPUFeatureName> m_backingFeatures;
    Vector<WebGPU::FeatureName> m_features;
    WebGPU::Limits m_limits;
    WebGPU::AdapterInfo m_info;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Adapter)
    static bool isType(const WebGPU::Adapter&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
