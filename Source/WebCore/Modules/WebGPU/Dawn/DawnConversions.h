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

#include <WebCore/WebGPUCppAPI.h>
#include <optional>
#include <webgpu/webgpu.h>

// Conversions between the WebGPU C++ API's types and Dawn's.
namespace WebGPU::Dawn {

WGPUAddressMode toWGPU(WebGPU::AddressMode);
WGPUBlendFactor toWGPU(WebGPU::BlendFactor);
WGPUBlendOperation toWGPU(WebGPU::BlendOperation);
WGPUBufferBindingType toWGPU(WebGPU::BufferBindingType);
WGPUCompareFunction toWGPU(WebGPU::CompareFunction);
WGPUCompilationMessageType toWGPU(WebGPU::CompilationMessageType);
WGPUComponentSwizzle toWGPU(WebGPU::ComponentSwizzle);
WGPUCullMode toWGPU(WebGPU::CullMode);
WGPUErrorFilter toWGPU(WebGPU::ErrorFilter);
// std::nullopt for the features that Dawn does not have.
std::optional<WGPUFeatureName> toWGPU(WebGPU::FeatureName);
WGPUFilterMode toWGPU(WebGPU::FilterMode);
WGPUMipmapFilterMode toWGPU(WebGPU::MipmapFilterMode);
WGPUFrontFace toWGPU(WebGPU::FrontFace);
WGPUIndexFormat toWGPU(WebGPU::IndexFormat);
WGPULoadOp toWGPU(WebGPU::LoadOp);
WGPUPowerPreference toWGPU(WebGPU::PowerPreference);
WGPUPrimitiveTopology toWGPU(WebGPU::PrimitiveTopology);
WGPUQueryType toWGPU(WebGPU::QueryType);
WGPUSamplerBindingType toWGPU(WebGPU::SamplerBindingType);
WGPUStencilOperation toWGPU(WebGPU::StencilOperation);
WGPUStorageTextureAccess toWGPU(WebGPU::StorageTextureAccess);
WGPUStoreOp toWGPU(WebGPU::StoreOp);
WGPUTextureAspect toWGPU(WebGPU::TextureAspect);
WGPUTextureDimension toWGPU(WebGPU::TextureDimension);
WGPUTextureFormat toWGPU(WebGPU::TextureFormat);
WGPUTextureSampleType toWGPU(WebGPU::TextureSampleType);
WGPUTextureViewDimension toWGPU(WebGPU::TextureViewDimension);
WGPUVertexFormat toWGPU(WebGPU::VertexFormat);
WGPUVertexStepMode toWGPU(WebGPU::VertexStepMode);

WGPUBufferUsage toWGPU(OptionSet<WebGPU::BufferUsage>);
WGPUColorWriteMask toWGPU(OptionSet<WebGPU::ColorWrite>);
WGPUMapMode toWGPU(OptionSet<WebGPU::MapMode>);
WGPUShaderStage toWGPU(OptionSet<WebGPU::ShaderStage>);
WGPUTextureUsage toWGPU(OptionSet<WebGPU::TextureUsage>);

WGPUOptionalBool toWGPU(std::optional<bool>);
uint32_t toWGPUDepthSlice(std::optional<uint32_t>);
WGPUColor toWGPU(const WebGPU::Color&);
WGPUExtent3D toWGPU(const WebGPU::Extent3D&);
WGPUOrigin3D toWGPU(const WebGPU::Origin3D&);

// std::nullopt for the Dawn features that the API does not have.
std::optional<WebGPU::FeatureName> fromWGPU(WGPUFeatureName);
WebGPU::CompilationMessageType fromWGPU(WGPUCompilationMessageType);
// std::nullopt for WGPUErrorType_NoError.
std::optional<WebGPU::ErrorType> fromWGPU(WGPUErrorType);

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
