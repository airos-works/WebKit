/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "DashManifestHaiku.h"
#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace SummitHLS {
// HTTP Live Streaming (RFC 8216) for the native player. Playlists are
// translated into the DASH player's model: each variant and audio rendition
// becomes a representation, each discontinuity sequence a period, and live
// playlists are reloaded and re-anchored by media sequence number so that
// segment times stay stable while the window slides. Portable: no WebCore or
// Haiku types, and no exceptions.
bool isPlaylist(std::string_view);
// AES-128-CBC with PKCS#7 padding, in place (METHOD=AES-128).
bool decryptAES128(std::vector<uint8_t>&, const std::array<uint8_t, 16>& key, const std::array<uint8_t, 16>& iv);
std::array<uint8_t, 16> sequenceIV(uint64_t mediaSequence);

class Presentation {
public:
    // The first response: a multivariant playlist or a media playlist.
    bool start(std::string_view text, const std::string& url, std::string& error);
    // Media playlists to load now: all of them at first, then the live ones.
    std::vector<std::pair<size_t, std::string>> playlistsToLoad();
    bool update(size_t index, std::string_view text, const std::string& url, std::string& error);
    bool isComplete() const;
    std::optional<SummitDASH::Manifest> manifest(std::string& error) const;

    struct Segment {
        SummitDASH::Resource resource;
        std::optional<SummitDASH::Resource> map;
        double duration {0}, start {0}, programTime {0};
        bool hasProgramTime {false};
        uint64_t sequence {0}, discontinuity {0};
    };
private:
    struct Playlist {
        std::string url;
        bool audio {false}, muxedAudio {false}, tracksKnown {true};
        bool loaded {false}, ended {false}, changed {false};
        uint64_t bandwidth {0};
        unsigned width {0}, height {0};
        std::string codecs, language;
        SummitDASH::Container container {SummitDASH::Container::MPEG2TS};
        double targetDuration {0}, holdBack {0};
        std::vector<Segment> segments;
    };
    bool anchor(size_t index, std::vector<Segment>&, double targetDuration) const;
    std::vector<Playlist> m_playlists;
    // Discontinuity sequence -> period start, and the load round that set it.
    // A period's start must not move once published, or the player would
    // take the stable timeline for a new period.
    std::map<uint64_t, std::pair<double, unsigned>> m_periods;
    unsigned m_round {0};
};
}
