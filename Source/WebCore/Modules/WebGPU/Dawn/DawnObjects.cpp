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
#include "DawnObjects.h"

#if USE(DAWN)

#include "DawnConversions.h"
#include "DawnDevice.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Sampler);

Sampler::Sampler(WebGPUPtr<WGPUSampler>&& backing)
    : m_backing(WTF::move(backing))
{
}

Sampler::~Sampler() = default;

void Sampler::setLabel(String&& label)
{
    wgpuSamplerSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(BindGroupLayout);

BindGroupLayout::BindGroupLayout(WebGPUPtr<WGPUBindGroupLayout>&& backing)
    : m_backing(WTF::move(backing))
{
}

BindGroupLayout::~BindGroupLayout() = default;

void BindGroupLayout::setLabel(String&& label)
{
    wgpuBindGroupLayoutSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(BindGroup);

BindGroup::BindGroup(WebGPUPtr<WGPUBindGroup>&& backing)
    : m_backing(WTF::move(backing))
{
}

BindGroup::~BindGroup() = default;

void BindGroup::setLabel(String&& label)
{
    wgpuBindGroupSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(PipelineLayout);

PipelineLayout::PipelineLayout(WebGPUPtr<WGPUPipelineLayout>&& backing)
    : m_backing(WTF::move(backing))
{
}

PipelineLayout::~PipelineLayout() = default;

void PipelineLayout::setLabel(String&& label)
{
    if (!m_backing)
        return;
    wgpuPipelineLayoutSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(QuerySet);

QuerySet::QuerySet(WebGPUPtr<WGPUQuerySet>&& backing, uint32_t count, std::optional<QueryType> type)
    : m_backing(WTF::move(backing))
    , m_count(count)
    , m_type(type)
{
}

QuerySet::~QuerySet() = default;

void QuerySet::destroy()
{
    wgpuQuerySetDestroy(m_backing.get());
}

void QuerySet::setLabel(String&& label)
{
    wgpuQuerySetSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(ShaderModule);

ShaderModule::ShaderModule(WebGPUPtr<WGPUShaderModule>&& backing, Device& device)
    : m_backing(WTF::move(backing))
    , m_device(device)
{
}

ShaderModule::~ShaderModule() = default;

WebGPU::Device& ShaderModule::device() const
{
    return m_device.get();
}

void ShaderModule::compilationInfo(CompletionHandler<void(CompilationInfo&&)>&& callback)
{
    wgpuShaderModuleGetCompilationInfo(m_backing.get(), makeDawnCallbackInfo<WGPUCompilationInfoCallbackInfo>([callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPUCompilationInfoRequestStatus, const WGPUCompilationInfo* compilationInfo) mutable {
        CompilationInfo result;
        if (compilationInfo) {
            for (auto& message : unsafeMakeSpan(compilationInfo->messages, compilationInfo->messageCount)) {
                // Dawn counts lines and columns from 1 (0 when unknown), in UTF-8 code units, as
                // GPUCompilationMessage does.
                result.messages.append(CompilationMessage {
                    .message = fromWGPUStringView(message.message),
                    .type = fromWGPU(message.type),
                    .lineNum = message.lineNum,
                    .linePos = message.linePos,
                    .offset = message.offset,
                    .length = message.length,
                });
            }
        }
        callback(WTF::move(result));
    }));
}

void ShaderModule::setLabel(String&& label)
{
    wgpuShaderModuleSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(ComputePipeline);

ComputePipeline::ComputePipeline(WebGPUPtr<WGPUComputePipeline>&& backing)
    : m_backing(WTF::move(backing))
{
}

ComputePipeline::~ComputePipeline() = default;

Ref<WebGPU::BindGroupLayout> ComputePipeline::getBindGroupLayout(uint32_t index)
{
    // "A new GPUBindGroupLayout wrapper is returned each time"
    return BindGroupLayout::create(adoptWebGPU(wgpuComputePipelineGetBindGroupLayout(m_backing.get(), index)));
}

void ComputePipeline::setLabel(String&& label)
{
    wgpuComputePipelineSetLabel(m_backing.get(), toBackingStringView(label));
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderPipeline);

RenderPipeline::RenderPipeline(WebGPUPtr<WGPURenderPipeline>&& backing)
    : m_backing(WTF::move(backing))
{
}

RenderPipeline::~RenderPipeline() = default;

Ref<WebGPU::BindGroupLayout> RenderPipeline::getBindGroupLayout(uint32_t index)
{
    // "A new GPUBindGroupLayout wrapper is returned each time"
    return BindGroupLayout::create(adoptWebGPU(wgpuRenderPipelineGetBindGroupLayout(m_backing.get(), index)));
}

void RenderPipeline::setLabel(String&& label)
{
    wgpuRenderPipelineSetLabel(m_backing.get(), toBackingStringView(label));
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
