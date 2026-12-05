/*
 * Copyright (C) 2026 Haiku, Inc. All rights reserved.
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

#include <MediaDefs.h>
#include <SupportDefs.h>

class BMediaTrack;

namespace WebCore {

// BMediaTrack::SeekToTime() and SeekToFrame() as they are, except for a track
// the media kit gave no decoder (its chosen add-on failed to set up, as the
// air/OS images' NVDEC add-on does for H.264 on a machine without a GeForce):
// the media kit refuses to move such a track (B_NO_INIT), although it still
// reads its chunks for SubstituteVideoDecoderHaiku. That track is moved
// through its extractor, as BMediaTrack's own seek does before it tells the
// decoder, and keeps its CurrentFrame() and CurrentTime(). `flags` takes the
// B_MEDIA_SEEK_CLOSEST_* direction.
status_t seekTrackToTimeHaiku(BMediaTrack&, bigtime_t* time, int32 flags = 0);
status_t seekTrackToFrameHaiku(BMediaTrack&, int64* frame, int32 flags = 0);

} // namespace WebCore
