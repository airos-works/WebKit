/*
 * Copyright (C) 2025 Apple Inc. All rights reserved.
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

#include <WebCore/EventTarget.h>
#include <WebCore/EventTimingInteractionID.h>
#include <wtf/ReducedResolutionSeconds.h>
#include <wtf/WeakPtr.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

enum class EventType : uint16_t;

struct PerformanceEventTimingCandidate {
    EventType type { };
    bool cancelable { false };
    // Nonzero for an entry that waited for its interaction ID (a pointerdown
    // until the pointer is released, a keydown until its keyup) while a
    // rendering update gave it its duration: Performance's number for that
    // update. The update would have queued the entry had it not been waiting,
    // so observers registered after it can only get the entry as a buffered
    // one (Summit #261). It sits here to keep the size of the struct, which
    // is a hash map value in LocalDOMWindow.
    uint32_t heldDurationUpdate { 0 };
    ReducedResolutionSeconds startTime;
    ReducedResolutionSeconds processingStart;
    ReducedResolutionSeconds processingEnd;
    Seconds duration;
    WeakPtr<EventTarget, EventTarget::WeakPtrImplType> target;
    String targetSelector;
    EventTimingInteractionID interactionID;
};

}
