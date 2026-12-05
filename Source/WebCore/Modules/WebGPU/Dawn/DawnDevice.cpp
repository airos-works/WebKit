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
#include "DawnDevice.h"

#if USE(DAWN)

#include "DawnAdapter.h"
#include "DawnBuffer.h"
#include "DawnCommandEncoder.h"
#include "DawnConversions.h"
#include "DawnInstance.h"
#include "DawnObjects.h"
#include "DawnQueue.h"
#include "DawnRenderBundleEncoder.h"
#include "DawnTexture.h"
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/StringCommon.h>

namespace WebGPU::Dawn {

// DeviceState

void DeviceState::fillCallbacks(WGPUDeviceDescriptor& descriptor)
{
    // Dawn's reference, given back in deviceLostCallback().
    ref();
    DawnEventPump::deviceCreated();

    descriptor.deviceLostCallbackInfo = WGPU_DEVICE_LOST_CALLBACK_INFO_INIT;
    descriptor.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowProcessEvents;
    descriptor.deviceLostCallbackInfo.callback = deviceLostCallback;
    descriptor.deviceLostCallbackInfo.userdata1 = this;

    descriptor.uncapturedErrorCallbackInfo = WGPU_UNCAPTURED_ERROR_CALLBACK_INFO_INIT;
    descriptor.uncapturedErrorCallbackInfo.callback = uncapturedErrorCallback;
    descriptor.uncapturedErrorCallbackInfo.userdata1 = this;
}

void DeviceState::uncapturedErrorCallback(const WGPUDevice*, WGPUErrorType type, WGPUStringView message, void* userdata, void*)
{
    // Dawn reports an error in the call that makes it, which for the web process is on the main
    // thread.
    Ref state = *static_cast<DeviceState*>(userdata);
    auto errorType = fromWGPU(type);
    if (!errorType || state->m_paused || state->isLost())
        return;
    auto string = fromWGPUStringView(message);
    // Pages rarely listen for uncapturederror, so say it on the engine's log too (a few times).
    if (state->m_loggedErrors < 20) {
        ++state->m_loggedErrors;
        WTFLogAlways("WebGPU: uncaptured %s error: %s", type == WGPUErrorType_Validation ? "validation" : type == WGPUErrorType_OutOfMemory ? "out-of-memory" : "internal", makeUTF8CString(string).legacyCStringPointer());
    }
    if (state->m_uncapturedErrorCallback)
        state->m_uncapturedErrorCallback({ *errorType, WTF::move(string) });
}

void DeviceState::deviceLostCallback(const WGPUDevice*, WGPUDeviceLostReason reason, WGPUStringView message, void* userdata, void*)
{
    // Adopts Dawn's reference.
    Ref state = adoptRef(*static_cast<DeviceState*>(userdata));
    DawnEventPump::deviceDestroyed();
    auto string = fromWGPUStringView(message);
    if (reason != WGPUDeviceLostReason_Destroyed && reason != WGPUDeviceLostReason_CallbackCancelled)
        WTFLogAlways("WebGPU: device lost (%d): %s", static_cast<int>(reason), makeUTF8CString(string).legacyCStringPointer());
    state->m_lostReason = reason == WGPUDeviceLostReason_Destroyed ? DeviceLostReason::Destroyed : DeviceLostReason::Unknown;
    state->m_lostMessage = WTF::move(string);
    // A lost device reports no errors.
    state->m_uncapturedErrorCallback = nullptr;
    if (auto handler = std::exchange(state->m_lostHandler, nullptr))
        handler(*state->m_lostReason, String { state->m_lostMessage });
}

void DeviceState::setUncapturedErrorCallback(Function<void(Error&&)>&& callback)
{
    if (isLost()) {
        m_uncapturedErrorCallback = nullptr;
        return;
    }
    m_uncapturedErrorCallback = WTF::move(callback);
}

void DeviceState::resolveDeviceLostPromise(CompletionHandler<void(DeviceLostReason, String&&)>&& handler)
{
    if (auto previousHandler = std::exchange(m_lostHandler, nullptr))
        previousHandler(DeviceLostReason::Destroyed, String { emptyString() });
    if (!handler)
        return;
    if (m_lostReason) {
        handler(*m_lostReason, String { m_lostMessage });
        return;
    }
    m_lostHandler = WTF::move(handler);
}

// Device

WTF_MAKE_TZONE_ALLOCATED_IMPL(Device);

Device::Device(WebGPUPtr<WGPUDevice>&& device, Adapter& adapter, Vector<FeatureName>&& features, const Limits& limits, Ref<DeviceState>&& state)
    : m_backing(WTF::move(device))
    , m_adapter(adapter)
    , m_features(WTF::move(features))
    , m_limits(limits)
    , m_state(WTF::move(state))
{
}

Device::~Device() = default;

WebGPU::Adapter& Device::adapter() const
{
    return m_adapter.get();
}

RefPtr<WebGPU::Instance> Device::instance() const
{
    return m_adapter->instance();
}

Ref<WebGPU::Queue> Device::queue()
{
    if (!m_queue)
        m_queue = Queue::create(adoptWebGPU(wgpuDeviceGetQueue(m_backing.get())), *this);
    return Ref<WebGPU::Queue> { *m_queue };
}

void Device::destroy()
{
    m_state->setDestroyed();
    wgpuDeviceDestroy(m_backing.get());
}

RefPtr<WebGPU::Buffer> Device::createBuffer(const BufferDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    WGPUBufferDescriptor backingDescriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.usage = toWGPU(descriptor.usage);
    backingDescriptor.size = descriptor.size;
    backingDescriptor.mappedAtCreation = descriptor.mappedAtCreation;
    return Buffer::create(adoptWebGPU(wgpuDeviceCreateBuffer(m_backing.get(), &backingDescriptor)), descriptor.size, descriptor.usage, *this);
}

RefPtr<WebGPU::Texture> Device::createTexture(const TextureDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    auto viewFormats = WTF::map(descriptor.viewFormats, [](auto format) {
        return toWGPU(format);
    });

    WGPUTextureDescriptor backingDescriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.usage = toWGPU(descriptor.usage);
    backingDescriptor.dimension = toWGPU(descriptor.dimension);
    backingDescriptor.size = toWGPU(descriptor.size);
    backingDescriptor.format = toWGPU(descriptor.format);
    backingDescriptor.mipLevelCount = descriptor.mipLevelCount;
    backingDescriptor.sampleCount = descriptor.sampleCount;
    backingDescriptor.viewFormatCount = viewFormats.size();
    backingDescriptor.viewFormats = viewFormats.size() ? viewFormats.span().data() : nullptr;

    TextureInfo info {
        .width = descriptor.size.width,
        .height = descriptor.size.height,
        .depthOrArrayLayers = descriptor.size.depthOrArrayLayers,
        .mipLevelCount = descriptor.mipLevelCount,
        .sampleCount = descriptor.sampleCount,
        .dimension = descriptor.dimension,
        .format = descriptor.format,
        .usage = descriptor.usage,
    };
    return Texture::create(adoptWebGPU(wgpuDeviceCreateTexture(m_backing.get(), &backingDescriptor)), info, *this);
}

RefPtr<WebGPU::Sampler> Device::createSampler(const SamplerDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    WGPUSamplerDescriptor backingDescriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.addressModeU = toWGPU(descriptor.addressModeU);
    backingDescriptor.addressModeV = toWGPU(descriptor.addressModeV);
    backingDescriptor.addressModeW = toWGPU(descriptor.addressModeW);
    backingDescriptor.magFilter = toWGPU(descriptor.magFilter);
    backingDescriptor.minFilter = toWGPU(descriptor.minFilter);
    backingDescriptor.mipmapFilter = toWGPU(descriptor.mipmapFilter);
    backingDescriptor.lodMinClamp = descriptor.lodMinClamp;
    backingDescriptor.lodMaxClamp = descriptor.lodMaxClamp;
    backingDescriptor.compare = descriptor.compare ? toWGPU(*descriptor.compare) : WGPUCompareFunction_Undefined;
    backingDescriptor.maxAnisotropy = descriptor.maxAnisotropy;
    return Sampler::create(adoptWebGPU(wgpuDeviceCreateSampler(m_backing.get(), &backingDescriptor)));
}

RefPtr<WebGPU::BindGroupLayout> Device::createBindGroupLayout(const BindGroupLayoutDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);

    // An unused binding type is BindingNotUsed (zero) in Dawn, not Undefined (which means the
    // default type). An external texture entry has no Dawn equivalent here: left with no binding
    // type at all, it is a validation error.
    auto backingEntries = WTF::map(descriptor.entries, [](const BindGroupLayoutEntry& entry) {
        bool isTexture = !entry.externalTexture && entry.texture;
        WGPUBindGroupLayoutEntry backingEntry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        backingEntry.binding = entry.binding;
        backingEntry.visibility = toWGPU(entry.visibility);
        backingEntry.buffer.type = entry.buffer ? toWGPU(entry.buffer->type) : WGPUBufferBindingType_BindingNotUsed;
        backingEntry.buffer.hasDynamicOffset = entry.buffer && entry.buffer->hasDynamicOffset;
        backingEntry.buffer.minBindingSize = entry.buffer ? entry.buffer->minBindingSize : 0;
        backingEntry.sampler.type = entry.sampler ? toWGPU(entry.sampler->type) : WGPUSamplerBindingType_BindingNotUsed;
        backingEntry.texture.sampleType = isTexture ? toWGPU(entry.texture->sampleType) : WGPUTextureSampleType_BindingNotUsed;
        backingEntry.texture.viewDimension = isTexture ? toWGPU(entry.texture->viewDimension) : WGPUTextureViewDimension_Undefined;
        backingEntry.texture.multisampled = isTexture && entry.texture->multisampled;
        backingEntry.storageTexture.access = entry.storageTexture ? toWGPU(entry.storageTexture->access) : WGPUStorageTextureAccess_BindingNotUsed;
        backingEntry.storageTexture.format = entry.storageTexture ? toWGPU(entry.storageTexture->format) : WGPUTextureFormat_Undefined;
        backingEntry.storageTexture.viewDimension = entry.storageTexture ? toWGPU(entry.storageTexture->viewDimension) : WGPUTextureViewDimension_Undefined;
        return backingEntry;
    });

    WGPUBindGroupLayoutDescriptor backingDescriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.entryCount = backingEntries.size();
    backingDescriptor.entries = backingEntries.size() ? backingEntries.span().data() : nullptr;
    return BindGroupLayout::create(adoptWebGPU(wgpuDeviceCreateBindGroupLayout(m_backing.get(), &backingDescriptor)));
}

RefPtr<WebGPU::PipelineLayout> Device::createPipelineLayout(const PipelineLayoutDescriptor& descriptor)
{
    // The "auto" layout (GPUDevice::createAutoPipelineLayout(), the only one with an automatic
    // immediate size). Dawn makes it from the shaders when a pipeline is created without a layout,
    // so this one has no backing, and a pipeline given it passes none. An empty list of bind group
    // layouts from the page is an empty layout.
    if (descriptor.isAutogenerated && descriptor.isAutoImmediateSize)
        return PipelineLayout::create(nullptr);

    auto label = toBackingStringView(descriptor.label);
    auto bindGroupLayouts = WTF::map(descriptor.bindGroupLayouts, [](auto& bindGroupLayout) {
        return downcast<BindGroupLayout>(bindGroupLayout.get()).backing();
    });

    WGPUPipelineLayoutDescriptor backingDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.bindGroupLayoutCount = bindGroupLayouts.size();
    backingDescriptor.bindGroupLayouts = bindGroupLayouts.size() ? bindGroupLayouts.span().data() : nullptr;
    backingDescriptor.immediateSize = descriptor.immediateSize;
    return PipelineLayout::create(adoptWebGPU(wgpuDeviceCreatePipelineLayout(m_backing.get(), &backingDescriptor)));
}

RefPtr<WebGPU::BindGroup> Device::createBindGroup(const BindGroupDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);

    // A texture bound directly stands for its default view.
    Vector<WebGPUPtr<WGPUTextureView>> defaultViews;
    auto backingEntries = WTF::map(descriptor.entries, [&](const BindGroupEntry& entry) {
        WGPUBindGroupEntry backingEntry = WGPU_BIND_GROUP_ENTRY_INIT;
        backingEntry.binding = entry.binding;
        WTF::switchOn(entry.resource, [&](const BufferBinding& binding) {
            backingEntry.buffer = downcast<Buffer>(binding.buffer.get()).backing();
            backingEntry.offset = binding.offset;
            backingEntry.size = binding.size.value_or(WGPU_WHOLE_SIZE);
        }, [&](const Ref<WebGPU::Sampler>& sampler) {
            backingEntry.sampler = downcast<Sampler>(sampler.get()).backing();
        }, [&](const Ref<WebGPU::Texture>& texture) {
            backingEntry.textureView = defaultView(texture.get(), defaultViews);
        }, [&](const Ref<WebGPU::TextureView>& textureView) {
            backingEntry.textureView = downcast<TextureView>(textureView.get()).backing();
        }, [&](const Ref<WebGPU::ExternalTexture>&) {
            // No external textures yet (importExternalTexture() fails), so this cannot happen; an
            // entry with no resource is a validation error.
        });
        return backingEntry;
    });

    WGPUBindGroupDescriptor backingDescriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.layout = downcast<BindGroupLayout>(descriptor.layout.get()).backing();
    backingDescriptor.entryCount = backingEntries.size();
    backingDescriptor.entries = backingEntries.size() ? backingEntries.span().data() : nullptr;
    return BindGroup::create(adoptWebGPU(wgpuDeviceCreateBindGroup(m_backing.get(), &backingDescriptor)));
}

static WebGPUPtr<WGPUShaderModule> createWGSLShaderModule(WGPUDevice device, const String& labelString, const String& codeString)
{
    auto label = toBackingStringView(labelString);
    auto code = toBackingStringView(codeString);
    WGPUShaderSourceWGSL wgslSource = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgslSource.code = code;
    WGPUShaderModuleDescriptor backingDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    backingDescriptor.nextInChain = &wgslSource.chain;
    backingDescriptor.label = label;
    return adoptWebGPU(wgpuDeviceCreateShaderModule(device, &backingDescriptor));
}

RefPtr<WebGPU::ShaderModule> Device::createShaderModule(const ShaderModuleDescriptor& descriptor)
{
    // Compilation hints are only an optimization, and Dawn has none.
    return ShaderModule::create(createWGSLShaderModule(m_backing.get(), descriptor.label, descriptor.code), *this);
}

// Entry point and constant names reach Dawn as string views, but a name holding a null character is
// still not one Dawn could find. Reject such a name instead of compiling against a different one than
// was asked for.
static UTF8CString invalidName()
{
    return UTF8CString(""_s);
}

static bool hasNullCharacter(const UTF8CString& name)
{
    return WTF::contains(name.span(), u8'\0');
}

static bool containsOnlyValidUTF8Characters(StringView string)
{
    return !hasUnpairedSurrogate(string) && !string.contains('\0');
}

// A programmable stage as Dawn takes it, with the names that the Dawn structures borrow.
struct BackingStage {
    explicit BackingStage(const ProgrammableStage& stage)
        : module(downcast<ShaderModule>(stage.module.get()).backing())
    {
        if (!stage.entryPoint.isNull()) {
            entryPoint = makeUTF8CString(stage.entryPoint);
            if (hasNullCharacter(*entryPoint))
                entryPoint = invalidName();
        }
        constantNames = WTF::map(stage.constants, [](const ConstantEntry& constant) {
            return containsOnlyValidUTF8Characters(constant.key) ? makeUTF8CString(constant.key) : invalidName();
        });
        constants = Vector<WGPUConstantEntry>(stage.constants.size(), [&](size_t i) {
            return WGPUConstantEntry {
                .key = toWGPUStringView(constantNames[i]),
                .value = stage.constants[i].value,
            };
        });
    }

    WGPUStringView entryPointView() const
    {
        if (!entryPoint)
            return WGPU_STRING_VIEW_INIT;
        return toWGPUStringView(*entryPoint);
    }

    WGPUShaderModule module;
    std::optional<UTF8CString> entryPoint;
    Vector<UTF8CString> constantNames;
    Vector<WGPUConstantEntry> constants;
};

static WGPUPipelineLayout backingLayout(const WebGPU::PipelineLayout* layout)
{
    // The auto layout has no backing: Dawn makes it from the shaders.
    return layout ? downcast<PipelineLayout>(*layout).backing() : nullptr;
}

template<typename T>
static auto convertToBacking(const ComputePipelineDescriptor& descriptor, NOESCAPE T&& callback)
{
    auto label = toBackingStringView(descriptor.label);
    BackingStage compute { descriptor.compute };

    WGPUComputePipelineDescriptor backingDescriptor = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.layout = backingLayout(descriptor.layout.get());
    backingDescriptor.compute.module = compute.module;
    backingDescriptor.compute.entryPoint = compute.entryPointView();
    backingDescriptor.compute.constantCount = compute.constants.size();
    backingDescriptor.compute.constants = compute.constants.size() ? compute.constants.span().data() : nullptr;

    return callback(backingDescriptor);
}

template<typename T>
static auto convertToBacking(const RenderPipelineDescriptor& descriptor, NOESCAPE T&& callback)
{
    auto label = toBackingStringView(descriptor.label);
    BackingStage vertex { descriptor.vertex.stage };

    auto backingAttributes = WTF::map(descriptor.vertex.buffers, [](const std::optional<VertexBufferLayout>& buffer) -> Vector<WGPUVertexAttribute> {
        if (!buffer)
            return { };
        return WTF::map(buffer->attributes, [](const VertexAttribute& attribute) {
            return WGPUVertexAttribute {
                .nextInChain = nullptr,
                .format = toWGPU(attribute.format),
                .offset = attribute.offset,
                .shaderLocation = attribute.shaderLocation,
            };
        });
    });

    Vector<WGPUVertexBufferLayout> backingBuffers(descriptor.vertex.buffers.size(), [&](size_t i) {
        const auto& buffer = descriptor.vertex.buffers[i];
        // A missing buffer is a hole: step mode Undefined and no attributes.
        return WGPUVertexBufferLayout {
            .nextInChain = nullptr,
            .stepMode = buffer ? toWGPU(buffer->stepMode) : WGPUVertexStepMode_Undefined,
            .arrayStride = buffer ? buffer->arrayStride : 0,
            .attributeCount = backingAttributes[i].size(),
            .attributes = backingAttributes[i].size() ? backingAttributes[i].span().data() : nullptr,
        };
    });

    WGPUDepthStencilState depthStencilState = WGPU_DEPTH_STENCIL_STATE_INIT;
    if (auto& depthStencil = descriptor.depthStencil) {
        depthStencilState.format = toWGPU(depthStencil->format);
        depthStencilState.depthWriteEnabled = toWGPU(depthStencil->depthWriteEnabled);
        depthStencilState.depthCompare = depthStencil->depthCompare ? toWGPU(*depthStencil->depthCompare) : WGPUCompareFunction_Undefined;
        depthStencilState.stencilFront = {
            .compare = toWGPU(depthStencil->stencilFront.compare),
            .failOp = toWGPU(depthStencil->stencilFront.failOp),
            .depthFailOp = toWGPU(depthStencil->stencilFront.depthFailOp),
            .passOp = toWGPU(depthStencil->stencilFront.passOp),
        };
        depthStencilState.stencilBack = {
            .compare = toWGPU(depthStencil->stencilBack.compare),
            .failOp = toWGPU(depthStencil->stencilBack.failOp),
            .depthFailOp = toWGPU(depthStencil->stencilBack.depthFailOp),
            .passOp = toWGPU(depthStencil->stencilBack.passOp),
        };
        depthStencilState.stencilReadMask = depthStencil->stencilReadMask;
        depthStencilState.stencilWriteMask = depthStencil->stencilWriteMask;
        depthStencilState.depthBias = depthStencil->depthBias;
        depthStencilState.depthBiasSlopeScale = depthStencil->depthBiasSlopeScale;
        depthStencilState.depthBiasClamp = depthStencil->depthBiasClamp;
    }

    std::optional<BackingStage> fragment;
    Vector<std::optional<WGPUBlendState>> blendStates;
    Vector<WGPUColorTargetState> colorTargets;
    WGPUFragmentState fragmentState = WGPU_FRAGMENT_STATE_INIT;
    if (descriptor.fragment) {
        fragment.emplace(descriptor.fragment->stage);
        blendStates = WTF::map(descriptor.fragment->targets, [](const std::optional<ColorTargetState>& target) -> std::optional<WGPUBlendState> {
            if (!target || !target->blend)
                return std::nullopt;
            return WGPUBlendState {
                .color = {
                    .operation = toWGPU(target->blend->color.operation),
                    .srcFactor = toWGPU(target->blend->color.srcFactor),
                    .dstFactor = toWGPU(target->blend->color.dstFactor),
                },
                .alpha = {
                    .operation = toWGPU(target->blend->alpha.operation),
                    .srcFactor = toWGPU(target->blend->alpha.srcFactor),
                    .dstFactor = toWGPU(target->blend->alpha.dstFactor),
                },
            };
        });
        colorTargets = Vector<WGPUColorTargetState>(descriptor.fragment->targets.size(), [&](size_t i) {
            // A missing target is a hole: format Undefined.
            const auto& target = descriptor.fragment->targets[i];
            if (!target) {
                return WGPUColorTargetState {
                    .nextInChain = nullptr,
                    .format = WGPUTextureFormat_Undefined,
                    .blend = nullptr,
                    .writeMask = WGPUColorWriteMask_None,
                };
            }
            return WGPUColorTargetState {
                .nextInChain = nullptr,
                .format = toWGPU(target->format),
                .blend = blendStates[i] ? &*blendStates[i] : nullptr,
                .writeMask = toWGPU(target->writeMask),
            };
        });
        fragmentState.module = fragment->module;
        fragmentState.entryPoint = fragment->entryPointView();
        fragmentState.constantCount = fragment->constants.size();
        fragmentState.constants = fragment->constants.size() ? fragment->constants.span().data() : nullptr;
        fragmentState.targetCount = colorTargets.size();
        fragmentState.targets = colorTargets.size() ? colorTargets.span().data() : nullptr;
    }

    WGPURenderPipelineDescriptor backingDescriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.layout = backingLayout(descriptor.layout.get());
    backingDescriptor.vertex.module = vertex.module;
    backingDescriptor.vertex.entryPoint = vertex.entryPointView();
    backingDescriptor.vertex.constantCount = vertex.constants.size();
    backingDescriptor.vertex.constants = vertex.constants.size() ? vertex.constants.span().data() : nullptr;
    backingDescriptor.vertex.bufferCount = backingBuffers.size();
    backingDescriptor.vertex.buffers = backingBuffers.size() ? backingBuffers.span().data() : nullptr;
    backingDescriptor.primitive.topology = toWGPU(descriptor.primitive.topology);
    backingDescriptor.primitive.stripIndexFormat = descriptor.primitive.stripIndexFormat ? toWGPU(*descriptor.primitive.stripIndexFormat) : WGPUIndexFormat_Undefined;
    backingDescriptor.primitive.frontFace = toWGPU(descriptor.primitive.frontFace);
    backingDescriptor.primitive.cullMode = toWGPU(descriptor.primitive.cullMode);
    backingDescriptor.primitive.unclippedDepth = descriptor.primitive.unclippedDepth;
    backingDescriptor.depthStencil = descriptor.depthStencil ? &depthStencilState : nullptr;
    backingDescriptor.multisample.count = descriptor.multisample.count;
    backingDescriptor.multisample.mask = descriptor.multisample.mask;
    backingDescriptor.multisample.alphaToCoverageEnabled = descriptor.multisample.alphaToCoverageEnabled;
    backingDescriptor.fragment = descriptor.fragment ? &fragmentState : nullptr;

    return callback(backingDescriptor);
}

RefPtr<WebGPU::ComputePipeline> Device::createComputePipeline(const ComputePipelineDescriptor& descriptor)
{
    return convertToBacking(descriptor, [&](const WGPUComputePipelineDescriptor& backingDescriptor) {
        return ComputePipeline::create(adoptWebGPU(wgpuDeviceCreateComputePipeline(m_backing.get(), &backingDescriptor)));
    });
}

RefPtr<WebGPU::RenderPipeline> Device::createRenderPipeline(const RenderPipelineDescriptor& descriptor)
{
    return convertToBacking(descriptor, [&](const WGPURenderPipelineDescriptor& backingDescriptor) {
        return RenderPipeline::create(adoptWebGPU(wgpuDeviceCreateRenderPipeline(m_backing.get(), &backingDescriptor)));
    });
}

static PipelineError pipelineError(WGPUCreatePipelineAsyncStatus status, WGPUStringView message)
{
    return {
        .reason = status == WGPUCreatePipelineAsyncStatus_ValidationError ? PipelineErrorReason::Validation : PipelineErrorReason::Internal,
        .message = fromWGPUStringView(message),
    };
}

void Device::createComputePipelineAsync(const ComputePipelineDescriptor& descriptor, CompletionHandler<void(std::expected<Ref<WebGPU::ComputePipeline>, PipelineError>&&)>&& callback)
{
    convertToBacking(descriptor, [&](const WGPUComputePipelineDescriptor& backingDescriptor) {
        wgpuDeviceCreateComputePipelineAsync(m_backing.get(), &backingDescriptor, makeDawnCallbackInfo<WGPUCreateComputePipelineAsyncCallbackInfo>([callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPUCreatePipelineAsyncStatus status, WGPUComputePipeline pipeline, WGPUStringView message) mutable {
            auto adoptedPipeline = adoptWebGPU(pipeline);
            if (status != WGPUCreatePipelineAsyncStatus_Success || !adoptedPipeline) {
                callback(std::unexpected(pipelineError(status, message)));
                return;
            }
            callback(Ref<WebGPU::ComputePipeline> { ComputePipeline::create(WTF::move(adoptedPipeline)) });
        }));
    });
}

void Device::createRenderPipelineAsync(const RenderPipelineDescriptor& descriptor, CompletionHandler<void(std::expected<Ref<WebGPU::RenderPipeline>, PipelineError>&&)>&& callback)
{
    convertToBacking(descriptor, [&](const WGPURenderPipelineDescriptor& backingDescriptor) {
        wgpuDeviceCreateRenderPipelineAsync(m_backing.get(), &backingDescriptor, makeDawnCallbackInfo<WGPUCreateRenderPipelineAsyncCallbackInfo>([callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPUCreatePipelineAsyncStatus status, WGPURenderPipeline pipeline, WGPUStringView message) mutable {
            auto adoptedPipeline = adoptWebGPU(pipeline);
            if (status != WGPUCreatePipelineAsyncStatus_Success || !adoptedPipeline) {
                callback(std::unexpected(pipelineError(status, message)));
                return;
            }
            callback(Ref<WebGPU::RenderPipeline> { RenderPipeline::create(WTF::move(adoptedPipeline)) });
        }));
    });
}

// The Web Inspector's shader editing: Dawn cannot reuse another pipeline's layout, so the pipeline
// gets its own (the descriptor's).
void Device::createComputePipelineWithPipelineLayoutFromPipelineAsync(const ComputePipelineDescriptor& descriptor, const WebGPU::ComputePipeline&, CompletionHandler<void(std::expected<Ref<WebGPU::ComputePipeline>, PipelineError>&&)>&& callback)
{
    createComputePipelineAsync(descriptor, WTF::move(callback));
}

void Device::createRenderPipelineWithPipelineLayoutFromPipelineAsync(const RenderPipelineDescriptor& descriptor, const WebGPU::RenderPipeline&, CompletionHandler<void(std::expected<Ref<WebGPU::RenderPipeline>, PipelineError>&&)>&& callback)
{
    createRenderPipelineAsync(descriptor, WTF::move(callback));
}

RefPtr<WebGPU::CommandEncoder> Device::createCommandEncoder(const CommandEncoderDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    WGPUCommandEncoderDescriptor backingDescriptor {
        .nextInChain = nullptr,
        .label = label,
    };
    return CommandEncoder::create(adoptWebGPU(wgpuDeviceCreateCommandEncoder(m_backing.get(), &backingDescriptor)));
}

RefPtr<WebGPU::RenderBundleEncoder> Device::createRenderBundleEncoder(const RenderBundleEncoderDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    auto colorFormats = WTF::map(descriptor.colorFormats, [](const std::optional<TextureFormat>& colorFormat) {
        return colorFormat ? toWGPU(*colorFormat) : WGPUTextureFormat_Undefined;
    });

    WGPURenderBundleEncoderDescriptor backingDescriptor = WGPU_RENDER_BUNDLE_ENCODER_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.colorFormatCount = colorFormats.size();
    backingDescriptor.colorFormats = colorFormats.size() ? colorFormats.span().data() : nullptr;
    backingDescriptor.depthStencilFormat = descriptor.depthStencilFormat ? toWGPU(*descriptor.depthStencilFormat) : WGPUTextureFormat_Undefined;
    backingDescriptor.sampleCount = descriptor.sampleCount;
    backingDescriptor.depthReadOnly = descriptor.depthReadOnly;
    backingDescriptor.stencilReadOnly = descriptor.stencilReadOnly;
    return RenderBundleEncoder::create(adoptWebGPU(wgpuDeviceCreateRenderBundleEncoder(m_backing.get(), &backingDescriptor)));
}

RefPtr<WebGPU::QuerySet> Device::createQuerySet(const QuerySetDescriptor& descriptor)
{
    auto label = toBackingStringView(descriptor.label);
    WGPUQuerySetDescriptor backingDescriptor = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    backingDescriptor.label = label;
    backingDescriptor.type = toWGPU(descriptor.type);
    backingDescriptor.count = descriptor.count;
    return QuerySet::create(adoptWebGPU(wgpuDeviceCreateQuerySet(m_backing.get(), &backingDescriptor)), descriptor.count, descriptor.type);
}

RefPtr<WebGPU::XRBinding> Device::createXRBinding()
{
    // WebXR has no Dawn backing.
    return nullptr;
}

void Device::pushErrorScope(ErrorFilter errorFilter)
{
    wgpuDevicePushErrorScope(m_backing.get(), toWGPU(errorFilter));
}

void Device::popErrorScope(CompletionHandler<void(bool, std::optional<Error>&&)>&& callback)
{
    wgpuDevicePopErrorScope(m_backing.get(), makeDawnCallbackInfo<WGPUPopErrorScopeCallbackInfo>([callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPUPopErrorScopeStatus status, WGPUErrorType errorType, WGPUStringView message) mutable {
        switch (status) {
        case WGPUPopErrorScopeStatus_Success:
            break;
        case WGPUPopErrorScopeStatus_Error:
            // An empty error scope stack (the DOM layer rejects with OperationError).
            callback(false, std::nullopt);
            return;
        default:
            // Cancelled, as when the device goes away: as for a lost device.
            callback(true, std::nullopt);
            return;
        }
        auto type = fromWGPU(errorType);
        if (!type) {
            callback(true, std::nullopt);
            return;
        }
        callback(false, Error { *type, fromWGPUStringView(message) });
    }));
}

void Device::setUncapturedErrorCallback(Function<void(Error&&)>&& callback)
{
    m_state->setUncapturedErrorCallback(WTF::move(callback));
}

void Device::resolveDeviceLostPromise(CompletionHandler<void(DeviceLostReason, String&&)>&& callback)
{
    m_state->resolveDeviceLostPromise(WTF::move(callback));
}

bool Device::isLost() const
{
    return m_state->isLost();
}

void Device::pauseAllErrorReporting(bool pause)
{
    // Error scopes catch the errors made while reporting is paused, so that neither the page's
    // error scopes nor its uncapturederror listeners see them.
    static constexpr std::array filters { WGPUErrorFilter_Validation, WGPUErrorFilter_OutOfMemory, WGPUErrorFilter_Internal };
    if (pause) {
        if (m_errorReportingPauseCount++)
            return;
        for (auto filter : filters)
            wgpuDevicePushErrorScope(m_backing.get(), filter);
        m_state->setPaused(true);
        return;
    }
    if (!m_errorReportingPauseCount || --m_errorReportingPauseCount)
        return;
    for (size_t i = 0; i < filters.size(); ++i) {
        wgpuDevicePopErrorScope(m_backing.get(), makeDawnCallbackInfo<WGPUPopErrorScopeCallbackInfo>([pending = DawnPendingCallback { }](WGPUPopErrorScopeStatus, WGPUErrorType, WGPUStringView) {
        }));
    }
    m_state->setPaused(false);
}

// Invalid objects. Dawn makes one when it fails to create an object, which is what these ask it to
// do, with error reporting paused.

WebGPUPtr<WGPUBindGroupLayout> Device::createInvalidBindGroupLayoutBacking()
{
    // An entry with no binding type.
    WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    entry.binding = 0;
    entry.buffer.type = WGPUBufferBindingType_BindingNotUsed;
    entry.sampler.type = WGPUSamplerBindingType_BindingNotUsed;
    entry.texture.sampleType = WGPUTextureSampleType_BindingNotUsed;
    entry.storageTexture.access = WGPUStorageTextureAccess_BindingNotUsed;
    WGPUBindGroupLayoutDescriptor descriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    descriptor.entryCount = 1;
    descriptor.entries = &entry;
    return adoptWebGPU(wgpuDeviceCreateBindGroupLayout(m_backing.get(), &descriptor));
}

RefPtr<WebGPU::BindGroup> Device::createInvalidBindGroup()
{
    return withErrorReportingPaused([&] {
        // A bind group of an invalid layout.
        auto layout = createInvalidBindGroupLayoutBacking();
        WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        descriptor.layout = layout.get();
        return BindGroup::create(adoptWebGPU(wgpuDeviceCreateBindGroup(m_backing.get(), &descriptor)));
    });
}

RefPtr<WebGPU::BindGroupLayout> Device::createInvalidBindGroupLayout()
{
    return withErrorReportingPaused([&] {
        return BindGroupLayout::create(createInvalidBindGroupLayoutBacking());
    });
}

RefPtr<WebGPU::Buffer> Device::createInvalidBuffer()
{
    return withErrorReportingPaused([&] {
        WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
        descriptor.usage = WGPUBufferUsage_CopyDst;
        return Buffer::create(adoptWebGPU(wgpuDeviceCreateErrorBuffer(m_backing.get(), &descriptor)), 0, { }, *this);
    });
}

RefPtr<WebGPU::CommandBuffer> Device::createInvalidCommandBuffer()
{
    return withErrorReportingPaused([&] {
        // The command buffer of an invalid encoder.
        auto encoder = adoptWebGPU(wgpuDeviceCreateCommandEncoder(m_backing.get(), nullptr));
        wgpuCommandEncoderInjectValidationError(encoder.get(), toBackingStringView("Invalid command buffer"_s));
        return CommandBuffer::create(adoptWebGPU(wgpuCommandEncoderFinish(encoder.get(), nullptr)));
    });
}

RefPtr<WebGPU::CommandEncoder> Device::createInvalidCommandEncoder()
{
    // Its errors are reported when it is finished.
    Ref encoder = CommandEncoder::create(adoptWebGPU(wgpuDeviceCreateCommandEncoder(m_backing.get(), nullptr)));
    encoder->makeInvalid("Invalid command encoder"_s);
    return encoder;
}

RefPtr<WebGPU::ComputePipeline> Device::createInvalidComputePipeline()
{
    return withErrorReportingPaused([&] {
        return ComputePipeline::create(adoptWebGPU(wgpuDeviceCreateErrorComputePipeline(m_backing.get(), toBackingStringView("invalid"_s))));
    });
}

RefPtr<WebGPU::PipelineLayout> Device::createInvalidPipelineLayout()
{
    return withErrorReportingPaused([&] {
        // A layout with an invalid bind group layout.
        auto bindGroupLayout = createInvalidBindGroupLayoutBacking();
        WGPUBindGroupLayout bindGroupLayouts[] = { bindGroupLayout.get() };
        WGPUPipelineLayoutDescriptor descriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        descriptor.bindGroupLayoutCount = 1;
        descriptor.bindGroupLayouts = bindGroupLayouts;
        return PipelineLayout::create(adoptWebGPU(wgpuDeviceCreatePipelineLayout(m_backing.get(), &descriptor)));
    });
}

RefPtr<WebGPU::QuerySet> Device::createInvalidQuerySet()
{
    return withErrorReportingPaused([&] {
        // More queries than a query set can have (4096).
        WGPUQuerySetDescriptor descriptor = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        descriptor.type = WGPUQueryType_Occlusion;
        descriptor.count = 4097;
        return QuerySet::create(adoptWebGPU(wgpuDeviceCreateQuerySet(m_backing.get(), &descriptor)), 0, std::nullopt);
    });
}

RefPtr<WebGPU::RenderBundleEncoder> Device::createInvalidRenderBundleEncoder(String&& error)
{
    // Its errors are reported when it is finished.
    WGPUTextureFormat colorFormats[] = { WGPUTextureFormat_RGBA8Unorm };
    WGPURenderBundleEncoderDescriptor descriptor = WGPU_RENDER_BUNDLE_ENCODER_DESCRIPTOR_INIT;
    descriptor.colorFormatCount = 1;
    descriptor.colorFormats = colorFormats;
    Ref encoder = RenderBundleEncoder::create(adoptWebGPU(wgpuDeviceCreateRenderBundleEncoder(m_backing.get(), &descriptor)));
    encoder->makeInvalid(WTF::move(error));
    return encoder;
}

RefPtr<WebGPU::RenderPipeline> Device::createInvalidRenderPipeline()
{
    return withErrorReportingPaused([&] {
        return RenderPipeline::create(adoptWebGPU(wgpuDeviceCreateErrorRenderPipeline(m_backing.get(), toBackingStringView("invalid"_s))));
    });
}

RefPtr<WebGPU::Sampler> Device::createInvalidSampler()
{
    return withErrorReportingPaused([&] {
        // A negative level of detail.
        WGPUSamplerDescriptor descriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
        descriptor.lodMinClamp = -1;
        return Sampler::create(adoptWebGPU(wgpuDeviceCreateSampler(m_backing.get(), &descriptor)));
    });
}

RefPtr<WebGPU::ShaderModule> Device::createInvalidShaderModule()
{
    return withErrorReportingPaused([&] {
        // A module that does not compile.
        return ShaderModule::create(createWGSLShaderModule(m_backing.get(), emptyString(), "invalid"_s), *this);
    });
}

RefPtr<WebGPU::Texture> Device::createInvalidTexture()
{
    return withErrorReportingPaused([&] {
        WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
        descriptor.usage = WGPUTextureUsage_TextureBinding;
        descriptor.size = { 1, 1, 1 };
        descriptor.format = WGPUTextureFormat_RGBA8Unorm;
        return Texture::create(adoptWebGPU(wgpuDeviceCreateErrorTexture(m_backing.get(), &descriptor)), { }, *this);
    });
}

void Device::generateAValidationError(String&& message)
{
    wgpuDeviceInjectError(m_backing.get(), WGPUErrorType_Validation, toBackingStringView(message));
}

void Device::setLabel(String&& label)
{
    wgpuDeviceSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
