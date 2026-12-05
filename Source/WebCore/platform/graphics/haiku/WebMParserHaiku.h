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

namespace SummitWebM {

// Incremental WebM demuxing, backed by the in-tree libwebm parser. It emits
// the same track/sample representation as the MP4 parser; decoding still
// belongs to Media Kit. No WebCore or Haiku types are needed by its tests.
class Parser {
public:
    Parser();
    ~Parser();
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    std::function<void(SummitMP4::InitSegment&&)> onInitSegment;
    std::function<void(SummitMP4::Sample&&)> onSample;

    bool append(const uint8_t*, size_t);
    // Finish complete video packets at an append boundary. An incomplete
    // EBML element or laced frame is retained for the next append.
    void flushPendingSamples();
    // Abort a partial append, preserving the last initialization segment so
    // an application can seek directly to another Cluster.
    void reset();

    // Vorbis packet timing uses libavcodec's public opaque parser API. Media
    // Kit already uses that library; don't advertise Vorbis if it is absent.
    static bool supportsVorbis();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace SummitWebM
