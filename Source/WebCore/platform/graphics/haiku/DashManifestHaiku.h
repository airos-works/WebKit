/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace SummitDASH {
struct ByteRange { uint64_t first {0}, last {0}; };
// HLS AES-128 (whole-resource AES-CBC). Without an IV the segment's media
// sequence number is the IV (RFC 8216, 5.2).
struct Key { std::string url; std::optional<std::array<uint8_t, 16>> iv; };
struct Resource { std::string url; std::optional<ByteRange> range; std::shared_ptr<const Key> key; };
bool sameResource(const Resource&, const Resource&);
enum class Container : uint8_t { MP4, MPEG2TS, WebM };
struct Segment {
    Resource resource;
    double start {0}, duration {0}; // Presentation seconds, including period start.
    uint64_t number {0}, time {0};
    // HLS: EXT-X-MAP can change between segments of one playlist.
    std::optional<Resource> initialization;
};
struct Representation {
    std::string id, adaptationID, codecs, mimeType, language;
    bool audio {false}, video {false}, encrypted {false};
    Container container {Container::MP4};
    // HLS: a video representation whose segments also carry the audio, and
    // one whose playlist did not say which tracks it has (CODECS missing).
    bool muxedAudio {false}, tracksKnown {true};
    // HLS: sample times map to the playlist's timeline through an offset
    // learnt from the first sample of each discontinuity sequence.
    bool mediaTimeline {false};
    uint64_t discontinuity {0};
    uint64_t bandwidth {0};
    unsigned width {0}, height {0};
    double periodStart {0}, presentationTimeOffset {0};
    Resource initialization;
    // SegmentBase: segments come from this index (an MP4 sidx box or WebM
    // Cues) once the player has loaded it; until then the list is empty.
    std::optional<Resource> index;
    std::vector<Segment> segments;
};
struct Period {
    std::string id;
    double start {0}, duration {0};
    std::vector<Representation> representations;
};
struct Manifest {
    bool dynamic {false};
    bool hls {false};
    double duration {0}, updatePeriod {5}, timeShiftBufferDepth {120}, liveEdge {0};
    // How far behind the live edge playback starts.
    double liveDelay {6};
    std::vector<Period> periods;
};
// Fills a SegmentBase representation's segments from its index. WebM Cues
// also need the initialization bytes (the Segment's data offset and the
// timecode scale); MP4 ignores them.
bool indexSegments(Representation&, double periodDuration, const std::vector<uint8_t>& initialization,
    const std::vector<uint8_t>& index, std::string& error);
// Network URLs only; libxml external entities and DTDs are refused. The
// caller supplies the final response URL and UTC seconds for live manifests.
std::optional<Manifest> parseManifest(std::string_view xml, const std::string& responseURL,
    double nowUTC, std::string& error);
}
