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

// The Dawn instance of the web process, which every WebCore::WebGPUIntegrationDawn shares.
class Instance final : public WebGPU::Instance {
    WTF_MAKE_TZONE_ALLOCATED(Instance);
public:
    // Creates the instance the first time. nullptr when Dawn cannot create one.
    static RefPtr<Instance> processInstance();

    ~Instance();

    WGPUInstance backing() const { return m_backing.get(); }

    WebGPU::DispatchEventsResult dispatchEvents(Seconds timeout) final;
    void requestAdapter(const WebGPU::RequestAdapterOptions&, CompletionHandler<void(RefPtr<WebGPU::Adapter>&&)>&&) final;
    void setLabel(String&&) final { }
    bool isValid() const final { return !!m_backing; }
    void destroy() final;

private:
    explicit Instance(WebGPUPtr<WGPUInstance>&&);

    const WebGPUPtr<WGPUInstance> m_backing;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Instance)
    static bool isType(const WebGPU::Instance&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
