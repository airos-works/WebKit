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

#include "config.h"
#include "MediaTrackSeekHaiku.h"

// The track's extractor, stream and position are private to BMediaTrack, and
// this file alone sees them. It is compiled on its own, outside the unified
// sources and the precompiled header, so MediaTrack.h is first read here,
// through the media kit's plugin headers MediaExtractor.h includes. What those
// include besides each other is read before, as it is.
#include <MediaFormats.h>
#include <SupportDefs.h>
#define private public
#include <private/media/MediaExtractor.h>
#include <MediaTrack.h>
#undef private

namespace WebCore {

// What BMediaTrack's seek does with a decoder, without one: the extractor
// moves the stream and says where it landed.
static status_t seekWithoutDecoder(BMediaTrack& track, uint32 seekTo, int64* frame, bigtime_t* time)
{
    if (track.fDecoder || !track.fExtractor)
        return B_NO_INIT;
    status_t status = track.fExtractor->Seek(track.fStream, seekTo, frame, time);
    if (status != B_OK)
        return status;
    track.fCurrentFrame = *frame;
    track.fCurrentTime = *time;
    return B_OK;
}

status_t seekTrackToTimeHaiku(BMediaTrack& track, bigtime_t* time, int32 flags)
{
    status_t status = track.SeekToTime(time, flags);
    if (status != B_NO_INIT || !time)
        return status;
    int64 frame = 0;
    return seekWithoutDecoder(track, (flags & B_MEDIA_SEEK_DIRECTION_MASK) | B_MEDIA_SEEK_TO_TIME, &frame, time);
}

status_t seekTrackToFrameHaiku(BMediaTrack& track, int64* frame, int32 flags)
{
    status_t status = track.SeekToFrame(frame, flags);
    if (status != B_NO_INIT || !frame)
        return status;
    bigtime_t time = 0;
    return seekWithoutDecoder(track, (flags & B_MEDIA_SEEK_DIRECTION_MASK) | B_MEDIA_SEEK_TO_FRAME, frame, &time);
}

} // namespace WebCore
