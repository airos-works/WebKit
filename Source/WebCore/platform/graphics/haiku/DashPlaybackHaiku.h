/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "DashManifestHaiku.h"
#include "FragmentedMP4ParserHaiku.h"
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <memory>

namespace SummitHLS { class Presentation; }

namespace SummitDASH {
// Demuxes one track's segments into the MP4 parser's track/sample model.
// MP4 is built in; the media player supplies MPEG-TS and WebM.
class SegmentParser {
public:
    virtual ~SegmentParser() = default;
    std::function<void(SummitMP4::InitSegment&&)> onInitSegment;
    std::function<void(SummitMP4::Sample&&)> onSample;
    std::function<void(std::vector<uint8_t>&&)> onProtectionSystemHeaders;
    virtual bool append(const uint8_t*, size_t) = 0;
    // After each complete media segment: emit what it held back.
    virtual bool endSegment() { return true; }
};

// Main-thread state machine for DASH manifests and HLS playlists. The native
// adapter uses WebCore media resources for transport and the existing Media
// Kit renderers for sample delivery. Transport callbacks must be
// asynchronous; no callback may destroy Player.
class Player {
public:
    struct Hooks {
        std::function<void(uint64_t, const Resource&, size_t)> request;
        std::function<void(uint64_t)> cancel;
        std::function<bool(const Representation&)> supports;
        std::function<bool(unsigned)> canEnqueue;
        std::function<void(unsigned, const SummitMP4::TrackInfo&, SummitMP4::Sample&&, double)> enqueue;
        std::function<void(unsigned)> endTrack;
        std::function<void(double)> reset;
        std::function<void()> changed;
        std::function<void(const std::string&, bool)> error;
        std::function<void(std::vector<uint8_t>&&)> protectionSystemHeaders { };
        // Encrypted WebM: each encrypted track's key ID ('webm' init data).
        std::function<void(std::vector<uint8_t>&&)> webmKeyID { };
        std::function<std::unique_ptr<SegmentParser>(Container)> createParser { };
    };
    explicit Player(Hooks);
    ~Player();
    void start(const std::string& url, double nowUTC, double monotonicTime);
    void stop();
    void seek(double time);
    void tick(double mediaTime, double monotonicTime);
    void complete(uint64_t request, std::vector<uint8_t>, const std::string& finalURL, double elapsedSeconds);
    void failed(uint64_t request);
    bool isStopped() const { return m_stopped; }
    // A playlist that does not list its codecs is known once its first
    // segment has been demuxed.
    bool hasMetadata() const { return m_manifest && !m_probingTracks && !m_pendingIndexes; }
    bool hasVideo() const { return m_tracks[0].enabled && !m_videoAbsent; }
    bool hasAudio() const { return m_tracks[1].enabled; }
    bool isLive() const { return m_manifest && m_manifest->dynamic; }
    bool isHLS() const { return bool(m_hls); }
    bool hasEnded() const;
    bool hasCurrentData() const;
    bool hasEnqueueablePackets() const;
    double duration() const;
    double seekableStart() const;
    double seekableEnd() const;
    double bufferedStart() const;
    double bufferedEnd() const;
    double initialTime() const { return m_initialTime; }
    uint64_t selectedBandwidth() const { return m_tracks[0].representation ? m_tracks[0].representation->bandwidth : 0; }
private:
    struct Packet { std::shared_ptr<const SummitMP4::TrackInfo> configuration; SummitMP4::Sample sample; double offset; };
    struct Track {
        bool enabled {false}, ended {false}, parseFailed {false}, haveData {false}, firstSample {false};
        uint64_t request {0}, catalogVersion {0};
        double nextTime {0}, bufferedStart {0}, bufferedEnd {0}, segmentStart {0}, segmentEnd {0};
        std::shared_ptr<const Representation> representation;
        std::shared_ptr<const SummitMP4::TrackInfo> configuration;
        std::unique_ptr<SegmentParser> parser;
        // The initialization segment the parser has, if any.
        std::optional<Resource> initialization;
        std::deque<Packet> packets;
    };
    enum class RequestKind { Manifest, Playlist, Index, Key, Initialization, Media };
    struct Request { RequestKind kind; unsigned track; std::shared_ptr<const Representation> representation; Segment segment; Resource resource; size_t playlist {0}, item {0}; };
    void pump();
    void loadManifest();
    void loadPlaylists();
    void applyPlaylists();
    void applyManifest(Manifest&&);
    void startPresentation();
    void fail(const std::string&, bool network = false);
    bool supported(const Representation&) const;
    const Representation* select(unsigned track, double position) const;
    const Segment* segment(const Representation&, double position) const;
    void request(unsigned, RequestKind, const Resource&, const Segment&);
    void resetParser(unsigned);
    void resetTracks(double);
    double sampleOffset(Track& carrier, const SummitMP4::TrackInfo&, const SummitMP4::Sample&);
    bool muxed() const { return m_muxed; }
    Hooks m_hooks;
    std::array<Track, 2> m_tracks;
    std::optional<Manifest> m_manifest;
    std::unique_ptr<SummitHLS::Presentation> m_hls;
    std::map<uint64_t, Request> m_requests;
    // HLS: AES-128 keys by URI, and each discontinuity sequence's offset from
    // media time to playlist time.
    std::map<std::string, std::array<uint8_t, 16>> m_keys;
    std::map<uint64_t, double> m_timelineOffsets;
    mutable std::map<std::string, bool> m_supported;
    // SegmentBase WebM: initialization bytes by (period, representation)
    // while their Cues load.
    std::map<std::pair<size_t, size_t>, std::vector<uint8_t>> m_indexInitializations;
    std::string m_url;
    uint64_t m_identifier {0}, m_manifestRequest {0}, m_catalogVersion {0}, m_segmentSamples {0};
    unsigned m_pendingPlaylists {0}, m_pendingIndexes {0};
    double m_now {0}, m_startUTC {0}, m_startMono {0}, m_nextRefresh {0}, m_position {0}, m_initialTime {0}, m_bandwidth {0};
    bool m_stopped {true}, m_pumping {false};
    // HLS variants whose segments also carry the audio (track 1 is then fed
    // by track 0's parser), and the probe of a playlist without CODECS.
    bool m_muxed {false}, m_probingTracks {false}, m_videoAbsent {false};
};
}
