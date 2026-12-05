/*
 * Copyright (C) 2026 air/OS contributors.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHORS BE LIABLE
 * FOR ANY DAMAGES ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE.
 */

#pragma once

#if USE(SKIA) && USE(SUMMIT)

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkSamplingOptions.h>
#include <skia/core/SkShader.h>
// Skia's private headers: its source root is a public include directory of
// the Skia target. SkImageShader keeps the sampling it was made with.
#include "src/shaders/SkImageShader.h"
#include "src/shaders/SkLocalMatrixShader.h"
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

// The sampling of an image shader (createPattern() of a canvas or an image),
// for the copy that draws a borrowed texture of the same image (summit#307):
// a pattern drawn with a nearest-neighbour filter (imageSmoothingEnabled
// false, image-rendering: pixelated) stays sharp. Linear when the shader is
// not an image shader.
inline SkSamplingOptions imageShaderSamplingSummit(const SkShader* shader)
{
    for (int depth = 0; shader && depth < 4; ++depth) {
        auto* base = as_SB(shader);
        switch (base->type()) {
        case SkShaderBase::ShaderType::kImage:
            return static_cast<const SkImageShader*>(base)->sampling();
        case SkShaderBase::ShaderType::kLocalMatrix:
            shader = static_cast<const SkLocalMatrixShader*>(base)->wrappedShader().get();
            break;
        default:
            shader = nullptr;
            break;
        }
    }
    return SkSamplingOptions(SkFilterMode::kLinear);
}

} // namespace WebCore

#endif // USE(SKIA) && USE(SUMMIT)
