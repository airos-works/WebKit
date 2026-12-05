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

#if ENABLE(WEB_CODECS) && USE(LIBWEBRTC) && PLATFORM(HAIKU)

#include "VideoDecoder.h"
#include "VideoEncoder.h"

namespace WebCore {

// WebCodecs' VideoDecoder and VideoEncoder on the codecs WebRTC uses here
// (createVideoDecoderFactoryHaiku, createVideoEncoderFactoryHaiku): VP8 and
// VP9 through libvpx, H.264 decoding through FFmpeg and encoding through
// OpenH264 when the system has them. Codecs they lack fail to be created,
// which isConfigSupported() reports.
void createLibWebRTCVideoDecoderHaiku(const String& codecName, const VideoDecoder::Config&, VideoDecoder::CreateCallback&&, VideoDecoder::OutputCallback&&);
void createLibWebRTCVideoEncoderHaiku(const String& codecName, const VideoEncoder::Config&, VideoEncoder::CreateCallback&&, VideoEncoder::DescriptionCallback&&, VideoEncoder::OutputCallback&&);

} // namespace WebCore

#endif // ENABLE(WEB_CODECS) && USE(LIBWEBRTC) && PLATFORM(HAIKU)
