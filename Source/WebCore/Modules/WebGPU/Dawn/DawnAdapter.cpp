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
#include "DawnAdapter.h"

#if USE(DAWN)

#include "DawnConversions.h"
#include "DawnDevice.h"
#include "DawnInstance.h"
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/MakeString.h>

namespace WebGPU::Dawn {

static Vector<WGPUFeatureName> adapterFeatures(WGPUAdapter adapter)
{
    WGPUSupportedFeatures features = WGPU_SUPPORTED_FEATURES_INIT;
    wgpuAdapterGetFeatures(adapter, &features);
    Vector<WGPUFeatureName> result(unsafeMakeSpan(features.features, features.featureCount));
    wgpuSupportedFeaturesFreeMembers(features);
    return result;
}

static Vector<FeatureName> supportedFeatures(const Vector<WGPUFeatureName>& features)
{
    Vector<FeatureName> result;
    for (auto feature : features) {
        if (auto name = fromWGPU(feature))
            result.append(*name);
    }
    return result;
}

static Limits adapterLimits(WGPUAdapter adapter)
{
    WGPUCompatibilityModeLimits compatibilityLimits = WGPU_COMPATIBILITY_MODE_LIMITS_INIT;
    WGPULimits limits = WGPU_LIMITS_INIT;
    limits.nextInChain = &compatibilityLimits.chain;
    if (wgpuAdapterGetLimits(adapter, &limits) != WGPUStatus_Success) {
        limits = WGPU_LIMITS_INIT;
        wgpuAdapterGetLimits(adapter, &limits);
        compatibilityLimits.maxStorageBuffersInVertexStage = limits.maxStorageBuffersPerShaderStage;
        compatibilityLimits.maxStorageBuffersInFragmentStage = limits.maxStorageBuffersPerShaderStage;
        compatibilityLimits.maxStorageTexturesInVertexStage = limits.maxStorageTexturesPerShaderStage;
        compatibilityLimits.maxStorageTexturesInFragmentStage = limits.maxStorageTexturesPerShaderStage;
    }

    // https://www.w3.org/TR/webgpu/#devices
    // maxStorageBuffersPerShaderStage = max(perStage, inVertex, inFragment), and the per-stage
    // limits are the combined one.
    auto maxStorageBuffers = std::max({ limits.maxStorageBuffersPerShaderStage, compatibilityLimits.maxStorageBuffersInVertexStage, compatibilityLimits.maxStorageBuffersInFragmentStage });
    auto maxStorageTextures = std::max({ limits.maxStorageTexturesPerShaderStage, compatibilityLimits.maxStorageTexturesInVertexStage, compatibilityLimits.maxStorageTexturesInFragmentStage });

    return {
        .maxTextureDimension1D = limits.maxTextureDimension1D,
        .maxTextureDimension2D = limits.maxTextureDimension2D,
        .maxTextureDimension3D = limits.maxTextureDimension3D,
        .maxTextureArrayLayers = limits.maxTextureArrayLayers,
        .maxBindGroups = limits.maxBindGroups,
        .maxBindGroupsPlusVertexBuffers = limits.maxBindGroupsPlusVertexBuffers,
        .maxBindingsPerBindGroup = limits.maxBindingsPerBindGroup,
        .maxDynamicUniformBuffersPerPipelineLayout = limits.maxDynamicUniformBuffersPerPipelineLayout,
        .maxDynamicStorageBuffersPerPipelineLayout = limits.maxDynamicStorageBuffersPerPipelineLayout,
        .maxSampledTexturesPerShaderStage = limits.maxSampledTexturesPerShaderStage,
        .maxSamplersPerShaderStage = limits.maxSamplersPerShaderStage,
        .maxStorageBuffersPerShaderStage = maxStorageBuffers,
        .maxStorageTexturesPerShaderStage = maxStorageTextures,
        .maxUniformBuffersPerShaderStage = limits.maxUniformBuffersPerShaderStage,
        .maxUniformBufferBindingSize = limits.maxUniformBufferBindingSize,
        .maxStorageBufferBindingSize = limits.maxStorageBufferBindingSize,
        .minUniformBufferOffsetAlignment = limits.minUniformBufferOffsetAlignment,
        .minStorageBufferOffsetAlignment = limits.minStorageBufferOffsetAlignment,
        .maxVertexBuffers = limits.maxVertexBuffers,
        .maxBufferSize = limits.maxBufferSize,
        .maxVertexAttributes = limits.maxVertexAttributes,
        .maxVertexBufferArrayStride = limits.maxVertexBufferArrayStride,
        .maxInterStageShaderVariables = limits.maxInterStageShaderVariables,
        .maxColorAttachments = limits.maxColorAttachments,
        .maxColorAttachmentBytesPerSample = limits.maxColorAttachmentBytesPerSample,
        .maxComputeWorkgroupStorageSize = limits.maxComputeWorkgroupStorageSize,
        .maxComputeInvocationsPerWorkgroup = limits.maxComputeInvocationsPerWorkgroup,
        .maxComputeWorkgroupSizeX = limits.maxComputeWorkgroupSizeX,
        .maxComputeWorkgroupSizeY = limits.maxComputeWorkgroupSizeY,
        .maxComputeWorkgroupSizeZ = limits.maxComputeWorkgroupSizeZ,
        .maxComputeWorkgroupsPerDimension = limits.maxComputeWorkgroupsPerDimension,
        .maxStorageBuffersInFragmentStage = maxStorageBuffers,
        .maxStorageTexturesInFragmentStage = maxStorageTextures,
        .maxStorageBuffersInVertexStage = maxStorageBuffers,
        .maxStorageTexturesInVertexStage = maxStorageTextures,
        .maxImmediateSize = limits.maxImmediateSize,
    };
}

static AdapterInfo adapterInfo(WGPUAdapter adapter)
{
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(adapter, &info) != WGPUStatus_Success)
        return { };

    // GPUAdapterInfo exposes the first word of the name as the vendor, as on Cocoa
    // ("Apple M2" -> "apple"): name the vendor first.
    auto vendor = fromWGPUStringView(info.vendor);
    auto device = fromWGPUStringView(info.device);
    AdapterInfo result {
        .name = vendor.isEmpty() ? device : makeString(vendor, ' ', device),
        .isFallbackAdapter = info.adapterType == WGPUAdapterType_CPU,
        .subgroupMinSize = info.subgroupMinSize,
        .subgroupMaxSize = info.subgroupMaxSize,
        .hasUnifiedMemory = info.adapterType == WGPUAdapterType_IntegratedGPU || info.adapterType == WGPUAdapterType_CPU,
    };
    wgpuAdapterInfoFreeMembers(info);
    return result;
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(Adapter);

Adapter::Adapter(WebGPUPtr<WGPUAdapter>&& adapter, Instance& instance)
    : m_backing(WTF::move(adapter))
    , m_instance(instance)
    , m_backingFeatures(adapterFeatures(m_backing.get()))
    , m_features(supportedFeatures(m_backingFeatures))
    , m_limits(adapterLimits(m_backing.get()))
    , m_info(adapterInfo(m_backing.get()))
{
}

Adapter::~Adapter() = default;

RefPtr<WebGPU::Instance> Adapter::instance() const
{
    return m_instance.ptr();
}

void Adapter::requestDevice(const DeviceDescriptor& descriptor, CompletionHandler<void(std::expected<Ref<WebGPU::Device>, String>&&)>&& callback)
{
    // The DOM layer checked the features and limits against the adapter's, and added the features
    // that they imply. Dawn knows some features that the API does not, and the other way round.
    Vector<FeatureName> features;
    Vector<WGPUFeatureName> backingFeatures;
    for (auto feature : descriptor.requiredFeatures) {
        auto backingFeature = toWGPU(feature);
        if (!backingFeature || !m_backingFeatures.contains(*backingFeature) || backingFeatures.contains(*backingFeature))
            continue;
        features.append(feature);
        backingFeatures.append(*backingFeature);
    }

    auto limits = descriptor.requiredLimits.value_or(defaultLimits());
    // The default immediate size is the API's largest, which a Dawn adapter may not have.
    limits.maxImmediateSize = std::min(limits.maxImmediateSize, m_limits.maxImmediateSize);

    // Dawn has no per-stage storage limits in core mode: the combined one covers them.
    WGPULimits requiredLimits = WGPU_LIMITS_INIT;
    requiredLimits.maxTextureDimension1D = limits.maxTextureDimension1D;
    requiredLimits.maxTextureDimension2D = limits.maxTextureDimension2D;
    requiredLimits.maxTextureDimension3D = limits.maxTextureDimension3D;
    requiredLimits.maxTextureArrayLayers = limits.maxTextureArrayLayers;
    requiredLimits.maxBindGroups = limits.maxBindGroups;
    requiredLimits.maxBindGroupsPlusVertexBuffers = limits.maxBindGroupsPlusVertexBuffers;
    requiredLimits.maxBindingsPerBindGroup = limits.maxBindingsPerBindGroup;
    requiredLimits.maxDynamicUniformBuffersPerPipelineLayout = limits.maxDynamicUniformBuffersPerPipelineLayout;
    requiredLimits.maxDynamicStorageBuffersPerPipelineLayout = limits.maxDynamicStorageBuffersPerPipelineLayout;
    requiredLimits.maxSampledTexturesPerShaderStage = limits.maxSampledTexturesPerShaderStage;
    requiredLimits.maxSamplersPerShaderStage = limits.maxSamplersPerShaderStage;
    requiredLimits.maxStorageBuffersPerShaderStage = limits.maxStorageBuffersPerShaderStage;
    requiredLimits.maxStorageTexturesPerShaderStage = limits.maxStorageTexturesPerShaderStage;
    requiredLimits.maxUniformBuffersPerShaderStage = limits.maxUniformBuffersPerShaderStage;
    requiredLimits.maxUniformBufferBindingSize = limits.maxUniformBufferBindingSize;
    requiredLimits.maxStorageBufferBindingSize = limits.maxStorageBufferBindingSize;
    requiredLimits.minUniformBufferOffsetAlignment = limits.minUniformBufferOffsetAlignment;
    requiredLimits.minStorageBufferOffsetAlignment = limits.minStorageBufferOffsetAlignment;
    requiredLimits.maxVertexBuffers = limits.maxVertexBuffers;
    requiredLimits.maxBufferSize = limits.maxBufferSize;
    requiredLimits.maxVertexAttributes = limits.maxVertexAttributes;
    requiredLimits.maxVertexBufferArrayStride = limits.maxVertexBufferArrayStride;
    requiredLimits.maxInterStageShaderVariables = limits.maxInterStageShaderVariables;
    requiredLimits.maxColorAttachments = limits.maxColorAttachments;
    requiredLimits.maxColorAttachmentBytesPerSample = limits.maxColorAttachmentBytesPerSample;
    requiredLimits.maxComputeWorkgroupStorageSize = limits.maxComputeWorkgroupStorageSize;
    requiredLimits.maxComputeInvocationsPerWorkgroup = limits.maxComputeInvocationsPerWorkgroup;
    requiredLimits.maxComputeWorkgroupSizeX = limits.maxComputeWorkgroupSizeX;
    requiredLimits.maxComputeWorkgroupSizeY = limits.maxComputeWorkgroupSizeY;
    requiredLimits.maxComputeWorkgroupSizeZ = limits.maxComputeWorkgroupSizeZ;
    requiredLimits.maxComputeWorkgroupsPerDimension = limits.maxComputeWorkgroupsPerDimension;
    requiredLimits.maxImmediateSize = limits.maxImmediateSize;

    auto label = toBackingStringView(descriptor.label);
    Ref state = DeviceState::create();
    WGPUDeviceDescriptor backingDescriptor = WGPU_DEVICE_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.requiredFeatureCount = backingFeatures.size();
    backingDescriptor.requiredFeatures = backingFeatures.size() ? backingFeatures.span().data() : nullptr;
    backingDescriptor.requiredLimits = &requiredLimits;
    backingDescriptor.defaultQueue.label = toBackingStringView("queue"_s);
    state->fillCallbacks(backingDescriptor);

    wgpuAdapterRequestDevice(m_backing.get(), &backingDescriptor, makeDawnCallbackInfo<WGPURequestDeviceCallbackInfo>([protectedThis = Ref { *this }, state = WTF::move(state), features = WTF::move(features), limits, callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message) mutable {
        auto adoptedDevice = adoptWebGPU(device);
        // An adapter that has already handed out a device reports itself this way too.
        if (status != WGPURequestDeviceStatus_Success || !adoptedDevice) {
            auto error = fromWGPUStringView(message);
            WTFLogAlways("WebGPU: requestDevice failed (%d): %s", static_cast<int>(status), makeUTF8CString(error).legacyCStringPointer());
            callback(std::unexpected(WTF::move(error)));
            return;
        }
        callback(Ref<WebGPU::Device> { Device::create(WTF::move(adoptedDevice), protectedThis.get(), WTF::move(features), limits, WTF::move(state)) });
    }));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
