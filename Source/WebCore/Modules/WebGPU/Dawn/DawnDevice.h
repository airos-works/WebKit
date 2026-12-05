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
#include <wtf/RefCounted.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/TypeCasts.h>
#include <wtf/Vector.h>

namespace WebGPU::Dawn {

class Adapter;
class Queue;

// What a Dawn device reports through the callbacks given at its creation: uncaptured errors (any
// number of them) and its loss (once). Dawn holds a reference until it reports the loss, which it
// always does, also when the device is dropped (with reason Destroyed).
class DeviceState : public RefCounted<DeviceState> {
public:
    static Ref<DeviceState> create() { return adoptRef(*new DeviceState); }

    // Fills in the callback infos of a device descriptor and takes Dawn's reference.
    void fillCallbacks(WGPUDeviceDescriptor&);

    void setUncapturedErrorCallback(Function<void(WebGPU::Error&&)>&&);
    void resolveDeviceLostPromise(CompletionHandler<void(WebGPU::DeviceLostReason, String&&)>&&);
    bool isLost() const { return m_lostReason || m_destroyed; }
    void setDestroyed() { m_destroyed = true; }
    void setPaused(bool paused) { m_paused = paused; }

private:
    DeviceState() = default;

    static void uncapturedErrorCallback(const WGPUDevice*, WGPUErrorType, WGPUStringView, void*, void*);
    static void deviceLostCallback(const WGPUDevice*, WGPUDeviceLostReason, WGPUStringView, void*, void*);

    Function<void(WebGPU::Error&&)> m_uncapturedErrorCallback;
    CompletionHandler<void(WebGPU::DeviceLostReason, String&&)> m_lostHandler;
    std::optional<WebGPU::DeviceLostReason> m_lostReason;
    String m_lostMessage;
    bool m_destroyed { false };
    bool m_paused { false };
    unsigned m_loggedErrors { 0 };
};

class Device final : public WebGPU::Device {
    WTF_MAKE_TZONE_ALLOCATED(Device);
public:
    static Ref<Device> create(WebGPUPtr<WGPUDevice>&& backing, Adapter& adapter, Vector<WebGPU::FeatureName>&& features, const WebGPU::Limits& limits, Ref<DeviceState>&& state)
    {
        return adoptRef(*new Device(WTF::move(backing), adapter, WTF::move(features), limits, WTF::move(state)));
    }

    ~Device();

    WGPUDevice backing() const { return m_backing.get(); }

    WebGPU::Adapter& adapter() const final;
    RefPtr<WebGPU::Instance> instance() const final;
    Vector<WebGPU::FeatureName> features() const final { return m_features; }
    const WebGPU::Limits& limits() const final { return m_limits; }
    Ref<WebGPU::Queue> queue() final;
    void destroy() final;

    RefPtr<WebGPU::Buffer> createBuffer(const WebGPU::BufferDescriptor&) final;
    RefPtr<WebGPU::Texture> createTexture(const WebGPU::TextureDescriptor&) final;
    RefPtr<WebGPU::Sampler> createSampler(const WebGPU::SamplerDescriptor&) final;
    RefPtr<WebGPU::BindGroupLayout> createBindGroupLayout(const WebGPU::BindGroupLayoutDescriptor&) final;
    RefPtr<WebGPU::PipelineLayout> createPipelineLayout(const WebGPU::PipelineLayoutDescriptor&) final;
    RefPtr<WebGPU::BindGroup> createBindGroup(const WebGPU::BindGroupDescriptor&) final;
    RefPtr<WebGPU::ShaderModule> createShaderModule(const WebGPU::ShaderModuleDescriptor&) final;
    RefPtr<WebGPU::ComputePipeline> createComputePipeline(const WebGPU::ComputePipelineDescriptor&) final;
    RefPtr<WebGPU::RenderPipeline> createRenderPipeline(const WebGPU::RenderPipelineDescriptor&) final;
    void createComputePipelineAsync(const WebGPU::ComputePipelineDescriptor&, CompletionHandler<void(std::expected<Ref<WebGPU::ComputePipeline>, WebGPU::PipelineError>&&)>&&) final;
    void createRenderPipelineAsync(const WebGPU::RenderPipelineDescriptor&, CompletionHandler<void(std::expected<Ref<WebGPU::RenderPipeline>, WebGPU::PipelineError>&&)>&&) final;
    void createComputePipelineWithPipelineLayoutFromPipelineAsync(const WebGPU::ComputePipelineDescriptor&, const WebGPU::ComputePipeline&, CompletionHandler<void(std::expected<Ref<WebGPU::ComputePipeline>, WebGPU::PipelineError>&&)>&&) final;
    void createRenderPipelineWithPipelineLayoutFromPipelineAsync(const WebGPU::RenderPipelineDescriptor&, const WebGPU::RenderPipeline&, CompletionHandler<void(std::expected<Ref<WebGPU::RenderPipeline>, WebGPU::PipelineError>&&)>&&) final;
    RefPtr<WebGPU::CommandEncoder> createCommandEncoder(const WebGPU::CommandEncoderDescriptor&) final;
    RefPtr<WebGPU::RenderBundleEncoder> createRenderBundleEncoder(const WebGPU::RenderBundleEncoderDescriptor&) final;
    RefPtr<WebGPU::QuerySet> createQuerySet(const WebGPU::QuerySetDescriptor&) final;
    RefPtr<WebGPU::XRBinding> createXRBinding() final;

    void pushErrorScope(WebGPU::ErrorFilter) final;
    void popErrorScope(CompletionHandler<void(bool, std::optional<WebGPU::Error>&&)>&&) final;
    void setUncapturedErrorCallback(Function<void(WebGPU::Error&&)>&&) final;
    void resolveDeviceLostPromise(CompletionHandler<void(WebGPU::DeviceLostReason, String&&)>&&) final;
    bool isLost() const final;
    void pauseAllErrorReporting(bool pause) final;

    RefPtr<WebGPU::BindGroup> createInvalidBindGroup() final;
    RefPtr<WebGPU::BindGroupLayout> createInvalidBindGroupLayout() final;
    RefPtr<WebGPU::Buffer> createInvalidBuffer() final;
    RefPtr<WebGPU::CommandBuffer> createInvalidCommandBuffer() final;
    RefPtr<WebGPU::CommandEncoder> createInvalidCommandEncoder() final;
    RefPtr<WebGPU::ComputePipeline> createInvalidComputePipeline() final;
    RefPtr<WebGPU::PipelineLayout> createInvalidPipelineLayout() final;
    RefPtr<WebGPU::QuerySet> createInvalidQuerySet() final;
    RefPtr<WebGPU::RenderBundleEncoder> createInvalidRenderBundleEncoder(String&& error) final;
    RefPtr<WebGPU::RenderPipeline> createInvalidRenderPipeline() final;
    RefPtr<WebGPU::Sampler> createInvalidSampler() final;
    RefPtr<WebGPU::ShaderModule> createInvalidShaderModule() final;
    RefPtr<WebGPU::Texture> createInvalidTexture() final;
    void generateAValidationError(String&& message) final;

    void setLabel(String&&) final;
    bool isValid() const final { return !!m_backing; }

private:
    Device(WebGPUPtr<WGPUDevice>&&, Adapter&, Vector<WebGPU::FeatureName>&&, const WebGPU::Limits&, Ref<DeviceState>&&);

    // Runs the function with error reporting paused, for the objects that are made invalid on
    // purpose: Dawn makes an invalid object by failing to create one.
    template<typename Functor> auto withErrorReportingPaused(NOESCAPE Functor&& function)
    {
        pauseAllErrorReporting(true);
        auto result = function();
        pauseAllErrorReporting(false);
        return result;
    }
    WebGPUPtr<WGPUBindGroupLayout> createInvalidBindGroupLayoutBacking();

    const WebGPUPtr<WGPUDevice> m_backing;
    const Ref<Adapter> m_adapter;
    const Vector<WebGPU::FeatureName> m_features;
    const WebGPU::Limits m_limits;
    const Ref<DeviceState> m_state;
    RefPtr<Queue> m_queue;
    unsigned m_errorReportingPauseCount { 0 };
};

} // namespace WebGPU::Dawn

SPECIALIZE_TYPE_TRAITS_BEGIN(WebGPU::Dawn::Device)
    static bool isType(const WebGPU::Device&) { return true; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // USE(DAWN)
