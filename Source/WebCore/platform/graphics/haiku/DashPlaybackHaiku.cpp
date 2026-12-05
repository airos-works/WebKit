/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "DashPlaybackHaiku.h"
#include "HLSPlaylistHaiku.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace SummitDASH {
namespace {
class MP4SegmentParser final : public SegmentParser {
public:
    MP4SegmentParser()
    {
        m_parser.onInitSegment = [this](SummitMP4::InitSegment&& init) { if (onInitSegment) onInitSegment(std::move(init)); };
        m_parser.onSample = [this](SummitMP4::Sample&& sample) { if (onSample) onSample(std::move(sample)); };
        m_parser.onProtectionSystemHeaders = [this](std::vector<uint8_t>&& headers) { if (onProtectionSystemHeaders) onProtectionSystemHeaders(std::move(headers)); };
    }
    bool append(const uint8_t* data, size_t size) final { return m_parser.append(data, size); }
private:
    SummitMP4::Parser m_parser;
};
}

Player::Player(Hooks hooks) : m_hooks(std::move(hooks)) { }
bool Player::supported(const Representation& rep) const
{
    // Asked for every representation on every tick (seekable range, track
    // selection): remember the media engine's answers.
    auto key = rep.mimeType + ';' + rep.codecs + (rep.encrypted ? ";encrypted" : "");
    if (auto found = m_supported.find(key); found != m_supported.end()) return found->second;
    bool result = m_hooks.supports(rep);
    if (m_supported.size() < 256) m_supported.emplace(std::move(key), result);
    return result;
}
Player::~Player() { stop(); }
void Player::start(const std::string& url, double nowUTC, double monotonicTime)
{
    stop(); m_manifest.reset(); m_hls.reset(); m_keys.clear(); m_supported.clear(); m_url = url; m_startUTC = nowUTC;
    m_startMono = m_now = monotonicTime; m_bandwidth = 0; m_position = m_initialTime = 0;
    m_muxed = m_probingTracks = m_videoAbsent = false;
    m_stopped = false; loadManifest();
}
void Player::stop()
{
    m_stopped = true;
    auto requests = std::move(m_requests); m_requests.clear(); m_manifestRequest = 0; m_pendingPlaylists = m_pendingIndexes = 0;
    for (const auto& [id, request] : requests) m_hooks.cancel(id);
    for (auto& track : m_tracks) {
        track.request = 0; track.packets.clear(); track.parser.reset(); track.initialization.reset();
        track.configuration.reset(); track.representation.reset();
        track.enabled = track.ended = track.parseFailed = track.haveData = false;
    }
    m_timelineOffsets.clear(); m_indexInitializations.clear();
}
void Player::fail(const std::string& message, bool network)
{
    if (m_stopped) return;
    stop(); m_hooks.error(message, network);
}
void Player::loadManifest()
{
    if (m_stopped) return;
    if (m_hls) { loadPlaylists(); return; }
    if (m_manifestRequest) return;
    const auto id = ++m_identifier; m_manifestRequest = id;
    m_requests.emplace(id, Request {RequestKind::Manifest, 0, {}, {}, {}});
    m_hooks.request(id, {m_url, {}, {}}, 4 * 1024 * 1024);
}
void Player::loadPlaylists()
{
    if (m_stopped || !m_hls || m_pendingPlaylists) return;
    auto playlists = m_hls->playlistsToLoad();
    if (playlists.empty()) { applyPlaylists(); return; }
    for (auto& [index, url] : playlists) {
        const auto id = ++m_identifier; ++m_pendingPlaylists;
        m_requests.emplace(id, Request {RequestKind::Playlist, 0, {}, {}, {url, {}, {}}, index});
        m_hooks.request(id, {url, {}, {}}, 4 * 1024 * 1024);
    }
}
void Player::applyPlaylists()
{
    std::string error;
    auto manifest = m_hls->manifest(error);
    if (!manifest) {
        if (!m_manifest) { fail(error); return; }
        m_nextRefresh = m_now + m_manifest->updatePeriod;
        return;
    }
    applyManifest(std::move(*manifest));
}
void Player::applyManifest(Manifest&& manifest)
{
    // Periods may change their track sets (an ad with video only, a period
    // without video). A kind is enabled if any period has it; across a period
    // without it, select() moves that track on to the next period that has
    // it, so its renderer waits there (audio plays silence, video keeps the
    // last picture) instead of stalling playback. A period with other codecs
    // gets a new parser here and a new decoder in the renderer.
    bool first = !m_manifest; m_manifest = std::move(manifest); ++m_catalogVersion;
    m_nextRefresh = m_now + m_manifest->updatePeriod;
    if (first) {
        // SegmentBase: load every playable representation's index first.
        for (size_t p = 0; p < m_manifest->periods.size(); ++p) {
            auto& period = m_manifest->periods[p];
            for (size_t r = 0; r < period.representations.size(); ++r) {
                auto& rep = period.representations[r];
                if (!rep.index || !rep.segments.empty() || !supported(rep)) continue;
                // WebM Cues need the initialization's Segment offset and
                // timecode scale: fetch that first (track 1 marks it).
                bool webm = rep.container == Container::WebM;
                const auto id = ++m_identifier; ++m_pendingIndexes;
                auto resource = webm ? rep.initialization : *rep.index;
                m_requests.emplace(id, Request {RequestKind::Index, webm ? 1u : 0u, {}, {}, resource, p, r});
                m_hooks.request(id, resource, 4 * 1024 * 1024);
            }
        }
        if (!m_pendingIndexes) startPresentation();
        return;
    }
    m_hooks.changed(); pump();
}
void Player::startPresentation()
{
    m_initialTime = isLive() ? std::max(seekableStart(), seekableEnd() - m_manifest->liveDelay) : seekableStart();
    const auto* video = select(0, m_initialTime);
    m_muxed = video && video->muxedAudio;
    m_probingTracks = video && !video->tracksKnown;
    m_tracks[0].enabled = video; m_tracks[1].enabled = m_muxed || select(1, m_initialTime);
    if (!hasVideo() && !hasAudio()) { fail(m_hls ? "The HLS presentation has no playable audio or video" : "The DASH presentation has no playable audio or video"); return; }
    resetTracks(m_initialTime);
    m_hooks.changed(); pump();
}
void Player::resetParser(unsigned index)
{
    auto& track = m_tracks[index];
    track.initialization.reset(); track.configuration.reset(); track.parser.reset();
    if (!index && m_muxed) m_tracks[1].configuration.reset();
    const auto container = track.representation ? track.representation->container : Container::MP4;
    if (container == Container::MP4) track.parser = std::make_unique<MP4SegmentParser>();
    else if (m_hooks.createParser) track.parser = m_hooks.createParser(container);
    if (!track.parser) return;
    track.parser->onProtectionSystemHeaders = [this](std::vector<uint8_t>&& headers) {
        if (m_hooks.protectionSystemHeaders) m_hooks.protectionSystemHeaders(std::move(headers));
    };
    track.parser->onInitSegment = [this, index](SummitMP4::InitSegment&& initialization) {
        if (m_hooks.protectionSystemHeaders && !initialization.protectionSystemHeaders.empty())
            m_hooks.protectionSystemHeaders(std::move(initialization.protectionSystemHeaders));
        if (m_hooks.webmKeyID) {
            for (auto& keyID : initialization.webmKeyIDs)
                m_hooks.webmKeyID(std::vector<uint8_t>(keyID.begin(), keyID.end()));
        }
        auto& track = m_tracks[index];
        // Muxed HLS: track 0's segments carry both kinds.
        auto* audio = index ? &track : muxed() ? &m_tracks[1] : nullptr;
        auto* video = index ? nullptr : &track;
        if (video) video->configuration.reset();
        if (audio) audio->configuration.reset();
        for (auto& info : initialization.tracks) {
            if (!info.timescale) continue;
            if (video && !video->configuration && info.kind == SummitMP4::TrackInfo::Kind::Video)
                video->configuration = std::make_shared<SummitMP4::TrackInfo>(info);
            else if (audio && !audio->configuration && info.kind == SummitMP4::TrackInfo::Kind::Audio)
                audio->configuration = std::make_shared<SummitMP4::TrackInfo>(info);
        }
        if (!index && std::exchange(m_probingTracks, false)) {
            m_videoAbsent = !track.configuration;
            if (muxed() && !m_tracks[1].configuration) { m_tracks[1].enabled = false; m_muxed = false; }
            m_hooks.changed();
        }
        track.parseFailed = !track.configuration && !(audio && audio->configuration);
    };
    track.parser->onSample = [this, index](SummitMP4::Sample&& sample) {
        auto& carrier = m_tracks[index];
        Track* target = nullptr;
        if (carrier.configuration && sample.trackID == carrier.configuration->id) target = &carrier;
        else if (!index && muxed() && m_tracks[1].configuration && sample.trackID == m_tracks[1].configuration->id) target = &m_tracks[1];
        if (!target) return;
        if (target->packets.size() >= 200000) { carrier.parseFailed = true; return; }
        double offset = sampleOffset(carrier, *target->configuration, sample);
        ++m_segmentSamples;
        target->packets.push_back({target->configuration, std::move(sample), offset});
    };
}
double Player::sampleOffset(Track& carrier, const SummitMP4::TrackInfo& info, const SummitMP4::Sample& sample)
{
    const auto& rep = *carrier.representation;
    if (!rep.mediaTimeline) return rep.periodStart - rep.presentationTimeOffset;
    // HLS gives no media times: map the first sample of a discontinuity
    // sequence to its segment's playlist time, and keep that offset for the
    // sequence so that audio and video stay in step. A segment whose first
    // sample lands far from its playlist time (a clock wrap, or a stream
    // that restarted without a discontinuity tag) sets the offset again.
    double time = double(sample.presentationTime) / info.timescale;
    auto found = m_timelineOffsets.find(rep.discontinuity);
    bool check = std::exchange(carrier.firstSample, false);
    if (found == m_timelineOffsets.end()
        || (check && (time + found->second < carrier.segmentStart - 10 || time + found->second > carrier.segmentEnd + 10))) {
        if (found == m_timelineOffsets.end() && m_timelineOffsets.size() >= 64) m_timelineOffsets.erase(m_timelineOffsets.begin());
        found = m_timelineOffsets.insert_or_assign(rep.discontinuity, carrier.segmentStart - time).first;
    }
    return found->second;
}
void Player::resetTracks(double position)
{
    for (auto& track : m_tracks) {
        if (track.request) { auto id = track.request; m_requests.erase(id); track.request = 0; m_hooks.cancel(id); }
        track.ended = track.parseFailed = track.haveData = false;
        track.nextTime = track.bufferedStart = track.bufferedEnd = position;
        if (!isLive() && position >= duration() && duration() > 0)
            track.nextTime = std::max(0.0, duration() - 0.01);
        track.representation.reset(); track.configuration.reset(); track.packets.clear();
        track.parser.reset(); track.initialization.reset();
    }
    // Both tracks start again from new segments: learn the offsets again
    // from whichever arrives first.
    m_timelineOffsets.clear();
    m_position = position; m_hooks.reset(position); m_hooks.changed();
}
void Player::seek(double time)
{
    if (!m_manifest || m_stopped || !std::isfinite(time)) return;
    time = std::clamp(time, seekableStart(), seekableEnd());
    resetTracks(time); pump();
}
void Player::tick(double mediaTime, double monotonicTime)
{
    if (m_stopped || !std::isfinite(mediaTime) || !std::isfinite(monotonicTime)) return;
    m_position = mediaTime; m_now = monotonicTime;
    if (isLive() && m_now >= m_nextRefresh) loadManifest();
    pump();
}
const Segment* Player::segment(const Representation& rep, double position) const
{
    auto found = std::partition_point(rep.segments.begin(), rep.segments.end(),
        [&](const Segment& segment) { return segment.start + segment.duration <= position + 0.001; });
    return found == rep.segments.end() ? nullptr : &*found;
}
const Representation* Player::select(unsigned track, double position) const
{
    if (!m_manifest) return nullptr;
    for (const auto& period : m_manifest->periods) {
        if (period.duration && period.start + period.duration <= position + 0.001) continue;
        const Representation* lowest = nullptr;
        const Representation* chosen = nullptr;
        std::string adaptation;
        const double budget = m_bandwidth * 0.65;
        for (const auto& rep : period.representations) {
            if ((track ? !rep.audio : !rep.video) || !supported(rep) || !segment(rep, position)) continue;
            if (adaptation.empty()) adaptation = rep.adaptationID;
            if (adaptation != rep.adaptationID) continue;
            if (!lowest || rep.bandwidth < lowest->bandwidth) lowest = &rep;
            if (rep.bandwidth <= budget && (!chosen || rep.bandwidth > chosen->bandwidth)) chosen = &rep;
        }
        if (lowest) return chosen ? chosen : lowest;
    }
    return nullptr;
}
void Player::request(unsigned index, RequestKind kind, const Resource& resource, const Segment& media)
{
    auto& track = m_tracks[index];
    const auto id = ++m_identifier;
    track.request = id;
    if (resource.key && !m_keys.contains(resource.key->url)) {
        // Fetched like the media, with the element's credentials and CORS mode.
        Resource key {resource.key->url, {}, {}};
        m_requests.emplace(id, Request {RequestKind::Key, index, track.representation, media, key});
        m_hooks.request(id, key, 1024);
        return;
    }
    m_requests.emplace(id, Request {kind, index, track.representation, media, resource});
    m_hooks.request(id, resource, 64 * 1024 * 1024);
}
void Player::pump()
{
    if (m_stopped || !m_manifest || m_pumping) return;
    m_pumping = true;
    for (unsigned index = 0; index < m_tracks.size() && !m_stopped; ++index) {
        auto& track = m_tracks[index];
        if (!track.enabled || track.ended) continue;
        for (unsigned count = 0; count < 64 && !track.packets.empty(); ++count) {
            // Audio that ends before the playback position would only fill
            // the renderer's queue. An HLS audio rendition's segments need
            // not line up with the video's, so the segment that holds the
            // start position can be almost all before it, and while that
            // queue is full playback cannot start.
            auto& front = track.packets.front();
            if (index && front.configuration->timescale
                && double(front.sample.presentationTime + front.sample.duration) / front.configuration->timescale + front.offset < m_position - 0.2) {
                track.packets.pop_front();
                continue;
            }
            if (!m_hooks.canEnqueue(index)) break;
            auto packet = std::move(track.packets.front()); track.packets.pop_front();
            m_hooks.enqueue(index, *packet.configuration, std::move(packet.sample), packet.offset);
        }
        // Muxed HLS audio arrives with track 0's segments, and ends with them.
        if (index && muxed()) {
            if (m_tracks[0].ended && track.packets.empty()) { track.ended = true; m_hooks.endTrack(1); m_hooks.changed(); }
            continue;
        }
        if (track.request || !track.packets.empty() || track.bufferedEnd - m_position >= 8) continue;
        auto* desired = select(index, track.nextTime);
        if (!desired) {
            if (!isLive()) {
                track.ended = true;
                if (index || !m_videoAbsent) m_hooks.endTrack(index);
                m_hooks.changed();
            }
            continue;
        }
        bool changed = !track.representation || desired->id != track.representation->id
            || desired->periodStart != track.representation->periodStart
            || desired->initialization.url != track.representation->initialization.url;
        if (changed && track.representation && desired->periodStart == track.representation->periodStart) {
            const auto* next = segment(*desired, track.nextTime);
            if (next && std::abs(next->start - track.nextTime) > 0.01) {
                // Quality changes require a shared segment boundary. Keep
                // the current representation when its timelines differ.
                desired = track.representation.get(); changed = false;
            }
        }
        if (changed || track.catalogVersion != m_catalogVersion) {
            track.representation = std::make_shared<Representation>(*desired);
            track.catalogVersion = m_catalogVersion;
        }
        if (changed) {
            resetParser(index);
            if (!track.parser) { m_pumping = false; fail("Segments of this kind cannot be demuxed"); return; }
        }
        const auto& rep = *track.representation;
        const auto* next = segment(rep, track.nextTime);
        const Resource& initialization = next && next->initialization ? *next->initialization : rep.initialization;
        if (!initialization.url.empty() && (!track.initialization || !sameResource(*track.initialization, initialization))) {
            request(index, RequestKind::Initialization, initialization, next ? *next : Segment {});
            continue;
        }
        if (next) request(index, RequestKind::Media, next->resource, *next);
    }
    m_pumping = false;
}
void Player::complete(uint64_t identifier, std::vector<uint8_t> data, const std::string& finalURL, double elapsedSeconds)
{
    auto found = m_requests.find(identifier); if (found == m_requests.end() || m_stopped) return;
    auto request = std::move(found->second); m_requests.erase(found);
    if (request.kind == RequestKind::Manifest) {
        m_manifestRequest = 0;
        std::string error;
        std::string_view text {reinterpret_cast<const char*>(data.data()), data.size()};
        if (!m_manifest && SummitHLS::isPlaylist(text)) {
            m_hls = std::make_unique<SummitHLS::Presentation>();
            if (!m_hls->start(text, finalURL, error)) { fail(error); return; }
            loadPlaylists(); return;
        }
        auto manifest = parseManifest(text, finalURL, m_startUTC + m_now - m_startMono, error);
        if (!manifest) { fail(error); return; }
        m_url = finalURL;
        applyManifest(std::move(*manifest)); return;
    }
    if (request.kind == RequestKind::Playlist) {
        if (m_pendingPlaylists) --m_pendingPlaylists;
        std::string error;
        if (!m_hls->update(request.playlist, {reinterpret_cast<const char*>(data.data()), data.size()}, finalURL, error) && !m_manifest) {
            fail(error); return;
        }
        if (!m_pendingPlaylists) applyPlaylists();
        return;
    }
    if (request.kind == RequestKind::Index) {
        if (!m_manifest || request.playlist >= m_manifest->periods.size() || request.item >= m_manifest->periods[request.playlist].representations.size()) return;
        auto& period = m_manifest->periods[request.playlist];
        auto& rep = period.representations[request.item];
        auto key = std::make_pair(request.playlist, request.item);
        if (request.track) {
            m_indexInitializations[key] = std::move(data);
            const auto id = ++m_identifier;
            m_requests.emplace(id, Request {RequestKind::Index, 0, {}, {}, *rep.index, request.playlist, request.item});
            m_hooks.request(id, *rep.index, 4 * 1024 * 1024);
            return;
        }
        std::string error;
        auto initialization = m_indexInitializations.extract(key);
        if (!indexSegments(rep, period.duration, initialization ? initialization.mapped() : std::vector<uint8_t> { }, data, error)) { fail(error); return; }
        if (m_pendingIndexes && !--m_pendingIndexes) startPresentation();
        return;
    }
    auto& track = m_tracks[request.track]; track.request = 0;
    if (request.kind == RequestKind::Key) {
        if (data.size() != 16) { fail("HLS key is not 16 bytes"); return; }
        if (m_keys.size() >= 32) m_keys.erase(m_keys.begin());
        std::copy(data.begin(), data.end(), m_keys[request.resource.url].begin());
        pump(); return;
    }
    if (data.empty() || data.size() > 64 * 1024 * 1024) { fail("DASH segment size is invalid"); return; }
    if (const auto& key = request.resource.key) {
        auto bytes = m_keys.find(key->url);
        if (bytes == m_keys.end()) { pump(); return; } // Evicted meanwhile: fetch it again.
        if (!SummitHLS::decryptAES128(data, bytes->second, key->iv ? *key->iv : SummitHLS::sequenceIV(request.segment.number))) {
            fail("HLS segment could not be decrypted"); return;
        }
    }
    if (!track.parser) { fail("Segments of this kind cannot be demuxed"); return; }
    if (request.kind == RequestKind::Initialization) {
        if (!track.parser->append(data.data(), data.size()) || track.parseFailed) { fail("DASH initialization segment could not be parsed"); return; }
        if (!track.configuration && !(request.track == 0 && muxed() && m_tracks[1].configuration)) {
            fail("DASH initialization segment has no playable track"); return;
        }
        track.initialization = request.resource;
        pump(); return;
    }
    track.segmentStart = request.segment.start; track.segmentEnd = request.segment.start + request.segment.duration;
    track.firstSample = true; m_segmentSamples = 0;
    if (!track.parser->append(data.data(), data.size()) || !track.parser->endSegment() || track.parseFailed) {
        fail(request.representation && request.representation->container == Container::MPEG2TS ? "HLS transport stream segment could not be parsed" : "DASH MP4 segment could not be parsed");
        return;
    }
    if (!m_segmentSamples) { fail("DASH media segment has no samples"); return; }
    if (std::isfinite(elapsedSeconds) && elapsedSeconds > 0) {
        double bandwidth = data.size() * 8.0 / std::max(elapsedSeconds, 0.005);
        // A sudden slowdown must take effect immediately; averaging a
        // fast local/CDN burst for several segments causes long stalls.
        // Increase conservatively after capacity improves again.
        m_bandwidth = !m_bandwidth || bandwidth < m_bandwidth ? bandwidth : m_bandwidth * 0.75 + bandwidth * 0.25;
    }
    track.nextTime = request.segment.start + request.segment.duration;
    track.bufferedEnd = track.nextTime;
    track.haveData = true;
    if (!request.track && muxed()) {
        auto& audio = m_tracks[1];
        audio.nextTime = audio.bufferedEnd = track.nextTime; audio.haveData = true;
    }
    m_hooks.changed();
    pump();
}
void Player::failed(uint64_t identifier)
{
    auto found = m_requests.find(identifier);
    if (found == m_requests.end()) return;
    if (found->second.kind == RequestKind::Playlist && m_manifest) {
        // A live playlist reload can fail now and then; try again later.
        m_requests.erase(found);
        if (m_pendingPlaylists && !--m_pendingPlaylists) applyPlaylists();
        return;
    }
    fail(m_hls ? "Could not load an HLS resource" : "Could not load a DASH resource", true);
}
bool Player::hasEnqueueablePackets() const
{
    for (unsigned i = 0; i < m_tracks.size(); ++i) {
        if (!m_tracks[i].packets.empty() && m_hooks.canEnqueue(i))
            return true;
    }
    return false;
}
bool Player::hasEnded() const
{
    return !m_stopped && m_manifest && !isLive() && (!hasVideo() || m_tracks[0].ended) && (!hasAudio() || m_tracks[1].ended);
}
bool Player::hasCurrentData() const
{
    if (m_stopped || (!hasVideo() && !hasAudio())) return false;
    // A track that has ended (its kind is in no later period) does not hold
    // up the other.
    for (const auto& track : m_tracks)
        if (track.enabled && !track.ended && (!track.haveData || track.bufferedEnd + 0.001 < m_position)) return false;
    return true;
}
double Player::duration() const { return !m_manifest ? 0 : isLive() ? std::numeric_limits<double>::infinity() : m_manifest->duration; }
double Player::seekableStart() const
{
    if (!m_manifest) return 0;
    std::array<double, 2> starts {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    for (const auto& period : m_manifest->periods) for (const auto& rep : period.representations)
        if (supported(rep) && !rep.segments.empty()) {
            auto& start = starts[rep.audio ? 1 : 0]; start = std::min(start, rep.segments.front().start);
        }
    // Live: where both kinds can be fetched. Static: where the presentation
    // starts, even if one kind only begins in a later period.
    double result = isLive() ? 0 : std::numeric_limits<double>::infinity();
    for (double start : starts) if (std::isfinite(start)) result = isLive() ? std::max(result, start) : std::min(result, start);
    return std::isfinite(result) ? result : 0;
}
double Player::seekableEnd() const
{
    if (!m_manifest) return 0;
    if (!isLive()) return m_manifest->duration;
    std::array<double, 2> ends {0, 0};
    for (const auto& period : m_manifest->periods) for (const auto& rep : period.representations)
        if (supported(rep) && !rep.segments.empty()) {
            auto& end = ends[rep.audio ? 1 : 0]; end = std::max(end, rep.segments.back().start + rep.segments.back().duration);
        }
    return ends[0] && ends[1] ? std::min(ends[0], ends[1]) : std::max(ends[0], ends[1]);
}
double Player::bufferedStart() const
{
    return std::max(seekableStart(), m_position);
}
double Player::bufferedEnd() const
{
    double result = duration();
    for (const auto& track : m_tracks) if (track.enabled && !(track.ended && !isLive())) result = std::min(result, track.bufferedEnd);
    return result;
}
}
