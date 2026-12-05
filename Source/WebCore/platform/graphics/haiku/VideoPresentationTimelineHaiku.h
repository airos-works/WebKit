/*
 * Copyright (C) 2026 Summit contributors.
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
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace WebCore {

// Media Kit's dav1d decoder lost the timestamp and its HEVC decoder returned
// the most recently read packet's timestamp, before frame reordering. Its
// H.264 software decoder did the same, with invalid timestamps on drain
// (air/OS before jmgasper/haiku@5e72aaf0fe, 21 October 2026). These decoders
// deliver pictures in presentation order. Retain the container's timestamps
// for the access units still inside the decoder, including seek preroll,
// until the decoder is seen to keep them (MediaPlayerPrivateHaikuMSE.cpp,
// containerTimestampsModeHaiku()).
class VideoPresentationTimelineHaiku {
public:
    bool append(int64_t timestamp)
    {
        if (m_timestamps.size() >= 256 || timestamp == std::numeric_limits<int64_t>::min()
            || timestamp == std::numeric_limits<int64_t>::max())
            return false;
        m_timestamps.insert(std::upper_bound(m_timestamps.begin(), m_timestamps.end(), timestamp), timestamp);
        return true;
    }

    std::optional<int64_t> take()
    {
        if (m_timestamps.empty())
            return std::nullopt;
        int64_t timestamp = m_timestamps.front();
        m_timestamps.erase(m_timestamps.begin());
        return timestamp;
    }

    void clear() { m_timestamps.clear(); }

private:
    std::vector<int64_t> m_timestamps;
};

} // namespace WebCore
