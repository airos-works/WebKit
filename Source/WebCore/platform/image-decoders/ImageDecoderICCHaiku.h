/*
 * Copyright (C) 2026 Summit contributors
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHORS OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if USE(LCMS) && PLATFORM(HAIKU)

#include "LCMSUniquePtr.h"
#include <span>
#include <wtf/RefPtr.h>
#include <wtf/ThreadSafeRefCounted.h>

namespace WebCore {

// A color transform from an embedded ICC profile to sRGB, made with
// cmsFLAGS_NOCACHE so that decoders on several threads can use it at once.
class SharedLCMSTransformHaiku : public ThreadSafeRefCounted<SharedLCMSTransformHaiku> {
public:
    explicit SharedLCMSTransformHaiku(LCMSTransformPtr&& transform)
        : m_transform(WTF::move(transform)) { }
    void* get() const { return m_transform.get(); }
private:
    LCMSTransformPtr m_transform;
};

// The transform for an embedded profile, shared by every decoder (PNG, JPEG,
// JPEG XL) that meets the same profile bytes. Null when no transform is
// needed (the profile is sRGB) or none can be made (not an RGB profile, or a
// broken one): the pixels are then used as they are. Defined in
// PNGImageDecoder.cpp.
RefPtr<SharedLCMSTransformHaiku> sharedICCTransformHaiku(std::span<const uint8_t> profileBytes);

} // namespace WebCore

#endif // USE(LCMS) && PLATFORM(HAIKU)
