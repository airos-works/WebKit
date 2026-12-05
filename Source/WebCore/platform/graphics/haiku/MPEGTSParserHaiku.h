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
 * IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY DAMAGES ARISING FROM USE.
 */

#pragma once

#include "FragmentedMP4ParserHaiku.h"
#include <memory>

namespace SummitMPEGTS {

// Incremental MPEG-TS demuxing through the installed FFmpeg public API. Only
// this parser's worker enters FFmpeg; callbacks run synchronously on append's
// caller. The worker waits for input instead of treating an append boundary
// as end-of-stream, which would truncate a PES packet or an access unit.
class Parser {
public:
    enum class Mode { MediaSource, HLS };
    // HLS segments come whole and are judged the way FFmpeg judges them:
    // damaged or unusual transport (continuity counter jumps, PES lengths that
    // do not add up, clock fields with odd reserved bits) is demuxed rather
    // than refused, and the stream probe may read the whole segment.
    explicit Parser(Mode = Mode::MediaSource);
    ~Parser();
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;
    static bool available();
    std::function<void(SummitMP4::InitSegment&&)> onInitSegment;
    std::function<void(SummitMP4::Sample&&)> onSample;
    bool append(const uint8_t*, size_t);
    bool finish();
    void reset();
    bool resetTimestampOffset();

private:
    struct Impl;
    Mode m_mode;
    std::unique_ptr<Impl> m_impl;
};

} // namespace SummitMPEGTS
