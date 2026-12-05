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

// The objects that are little more than their Dawn handle.
namespace WebGPU::Dawn {

class Device;

class Sampler final : public WebGPU::Sampler {
    WTF_MAKE_TZONE_ALLOCATED(Sampler);
public:
    static Ref<Sampler> create(WebGPUPtr<WGPUSampler>&& backing)
    {
        return adoptRef(*new Sampler(WTF::move(backing)));
    }

    ~Sampler();

    WGPUSampler backing() const { return m_backing.get(); }

    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit Sampler(WebGPUPtr<WGPUSampler>&&);

    const WebGPUPtr<WGPUSampler> m_backing;
};

class BindGroupLayout final : public WebGPU::BindGroupLayout {
    WTF_MAKE_TZONE_ALLOCATED(BindGroupLayout);
public:
    static Ref<BindGroupLayout> create(WebGPUPtr<WGPUBindGroupLayout>&& backing)
    {
        return adoptRef(*new BindGroupLayout(WTF::move(backing)));
    }

    ~BindGroupLayout();

    WGPUBindGroupLayout backing() const { return m_backing.get(); }

    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit BindGroupLayout(WebGPUPtr<WGPUBindGroupLayout>&&);

    const WebGPUPtr<WGPUBindGroupLayout> m_backing;
};

class BindGroup final : public WebGPU::BindGroup {
    WTF_MAKE_TZONE_ALLOCATED(BindGroup);
public:
    static Ref<BindGroup> create(WebGPUPtr<WGPUBindGroup>&& backing)
    {
        return adoptRef(*new BindGroup(WTF::move(backing)));
    }

    ~BindGroup();

    WGPUBindGroup backing() const { return m_backing.get(); }

    bool updateExternalTextures(WebGPU::ExternalTexture&) final { return false; }
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit BindGroup(WebGPUPtr<WGPUBindGroup>&&);

    const WebGPUPtr<WGPUBindGroup> m_backing;
};

// The "auto" layout (GPUDevice::createAutoPipelineLayout()) has no backing: a pipeline given it passes
// none, and Dawn makes the layout from the shaders.
class PipelineLayout final : public WebGPU::PipelineLayout {
    WTF_MAKE_TZONE_ALLOCATED(PipelineLayout);
public:
    static Ref<PipelineLayout> create(WebGPUPtr<WGPUPipelineLayout>&& backing)
    {
        return adoptRef(*new PipelineLayout(WTF::move(backing)));
    }

    ~PipelineLayout();

    WGPUPipelineLayout backing() const { return m_backing.get(); }

    void setLabel(String&&) final;
    // The auto layout is valid without a backing.
    bool isValid() const final { return true; }

private:
    explicit PipelineLayout(WebGPUPtr<WGPUPipelineLayout>&&);

    const WebGPUPtr<WGPUPipelineLayout> m_backing;
};

class QuerySet final : public WebGPU::QuerySet {
    WTF_MAKE_TZONE_ALLOCATED(QuerySet);
public:
    static Ref<QuerySet> create(WebGPUPtr<WGPUQuerySet>&& backing, uint32_t count, std::optional<WebGPU::QueryType> type)
    {
        return adoptRef(*new QuerySet(WTF::move(backing), count, type));
    }

    ~QuerySet();

    WGPUQuerySet backing() const { return m_backing.get(); }

    void destroy() final;
    uint32_t count() const final { return m_count; }
    std::optional<WebGPU::QueryType> type() const final { return m_type; }
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    QuerySet(WebGPUPtr<WGPUQuerySet>&&, uint32_t count, std::optional<WebGPU::QueryType>);

    const WebGPUPtr<WGPUQuerySet> m_backing;
    const uint32_t m_count;
    const std::optional<WebGPU::QueryType> m_type;
};

class ShaderModule final : public WebGPU::ShaderModule {
    WTF_MAKE_TZONE_ALLOCATED(ShaderModule);
public:
    static Ref<ShaderModule> create(WebGPUPtr<WGPUShaderModule>&& backing, Device& device)
    {
        return adoptRef(*new ShaderModule(WTF::move(backing), device));
    }

    ~ShaderModule();

    WGPUShaderModule backing() const { return m_backing.get(); }

    void compilationInfo(CompletionHandler<void(WebGPU::CompilationInfo&&)>&&) final;
    WebGPU::Device& device() const final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    ShaderModule(WebGPUPtr<WGPUShaderModule>&&, Device&);

    const WebGPUPtr<WGPUShaderModule> m_backing;
    const Ref<Device> m_device;
};

class ComputePipeline final : public WebGPU::ComputePipeline {
    WTF_MAKE_TZONE_ALLOCATED(ComputePipeline);
public:
    static Ref<ComputePipeline> create(WebGPUPtr<WGPUComputePipeline>&& backing)
    {
        return adoptRef(*new ComputePipeline(WTF::move(backing)));
    }

    ~ComputePipeline();

    WGPUComputePipeline backing() const { return m_backing.get(); }

    Ref<WebGPU::BindGroupLayout> getBindGroupLayout(uint32_t index) final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit ComputePipeline(WebGPUPtr<WGPUComputePipeline>&&);

    const WebGPUPtr<WGPUComputePipeline> m_backing;
};

class RenderPipeline final : public WebGPU::RenderPipeline {
    WTF_MAKE_TZONE_ALLOCATED(RenderPipeline);
public:
    static Ref<RenderPipeline> create(WebGPUPtr<WGPURenderPipeline>&& backing)
    {
        return adoptRef(*new RenderPipeline(WTF::move(backing)));
    }

    ~RenderPipeline();

    WGPURenderPipeline backing() const { return m_backing.get(); }

    Ref<WebGPU::BindGroupLayout> getBindGroupLayout(uint32_t index) final;
    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    explicit RenderPipeline(WebGPUPtr<WGPURenderPipeline>&&);

    const WebGPUPtr<WGPURenderPipeline> m_backing;
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Sampler)
    static bool isType(const WebGPU::Sampler&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::BindGroupLayout)
    static bool isType(const WebGPU::BindGroupLayout&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::BindGroup)
    static bool isType(const WebGPU::BindGroup&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::PipelineLayout)
    static bool isType(const WebGPU::PipelineLayout&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::QuerySet)
    static bool isType(const WebGPU::QuerySet&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::ShaderModule)
    static bool isType(const WebGPU::ShaderModule&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::ComputePipeline)
    static bool isType(const WebGPU::ComputePipeline&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::RenderPipeline)
    static bool isType(const WebGPU::RenderPipeline&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
