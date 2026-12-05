/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "HLSPlaylistHaiku.h"
#include <libxml/xmlmemory.h>
#include <libxml/uri.h>
#include <openssl/evp.h>
#include <algorithm>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <set>
#include <strings.h>

namespace SummitHLS {
namespace {
using Attributes = std::map<std::string, std::string>;
constexpr size_t maxSegments = 100000;
constexpr size_t maxVariants = 6;

std::string_view trim(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
    return text;
}
std::vector<std::string_view> lines(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    std::vector<std::string_view> result;
    while (!text.empty()) {
        auto end = text.find('\n');
        auto line = trim(text.substr(0, end));
        if (!line.empty()) result.push_back(line);
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return result;
}
// Quoted values may contain commas (CODECS="avc1.64001f,mp4a.40.2").
Attributes attributes(std::string_view text)
{
    Attributes result;
    size_t at = 0;
    while (at < text.size() && result.size() < 64) {
        while (at < text.size() && (text[at] == ',' || text[at] == ' ')) ++at;
        auto equals = text.find('=', at);
        if (equals == std::string_view::npos) break;
        std::string name(trim(text.substr(at, equals - at)));
        at = equals + 1;
        std::string value;
        if (at < text.size() && text[at] == '"') {
            auto end = text.find('"', at + 1);
            if (end == std::string_view::npos) break;
            value = text.substr(at + 1, end - at - 1);
            at = end + 1;
        } else {
            auto end = text.find(',', at);
            if (end == std::string_view::npos) end = text.size();
            value = trim(text.substr(at, end - at));
            at = end;
        }
        result[std::move(name)] = std::move(value);
    }
    return result;
}
std::optional<uint64_t> integer(std::string_view text)
{
    text = trim(text);
    uint64_t value = 0;
    auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || result.ec != std::errc() || result.ptr != text.data() + text.size()) return {};
    return value;
}
std::optional<double> decimal(std::string_view text)
{
    std::string copy(trim(text));
    if (copy.empty() || copy.size() > 64) return {};
    char* end = nullptr;
    double value = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size() || !std::isfinite(value) || value < 0 || value > 86400 * 365) return {};
    return value;
}
std::optional<std::string> resolve(const std::string& base, std::string_view reference)
{
    if (reference.empty() || reference.size() > 4096) return {};
    std::string relative(reference);
    xmlChar* built = xmlBuildURI(BAD_CAST relative.c_str(), BAD_CAST base.c_str());
    if (!built) return {};
    std::string result(reinterpret_cast<const char*>(built));
    xmlFree(built);
    std::unique_ptr<xmlURI, decltype(&xmlFreeURI)> uri(xmlParseURI(result.c_str()), xmlFreeURI);
    if (!uri || !uri->scheme || !uri->server || uri->user) return {};
    std::string scheme(uri->scheme);
    if (scheme != "https" && scheme != "http") return {};
    return result;
}
std::optional<SummitDASH::ByteRange> byteRange(std::string_view text, std::optional<uint64_t> previousEnd)
{
    auto at = text.find('@');
    auto length = integer(text.substr(0, at));
    std::optional<uint64_t> offset = previousEnd;
    if (at != std::string_view::npos) offset = integer(text.substr(at + 1));
    if (!length || !*length || !offset || *length > 128 * 1024 * 1024 || *offset > UINT64_MAX - *length) return {};
    return SummitDASH::ByteRange { *offset, *offset + *length - 1 };
}
std::optional<std::array<uint8_t, 16>> hexIV(std::string_view text)
{
    if (!text.starts_with("0x") && !text.starts_with("0X")) return {};
    text.remove_prefix(2);
    if (text.empty() || text.size() > 32) return {};
    std::array<uint8_t, 16> iv { };
    // Right-aligned: a shorter value is the low-order bytes.
    size_t nibble = 32 - text.size();
    for (char c : text) {
        int value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (value < 0) return {};
        iv[nibble / 2] |= uint8_t(nibble % 2 ? value : value << 4);
        ++nibble;
    }
    return iv;
}
// EXT-X-PROGRAM-DATE-TIME: 2026-10-30T12:00:00.000Z, or with +hh:mm/+hhmm.
std::optional<double> dateTime(std::string_view text)
{
    std::string copy(trim(text));
    int y, m, d, h, minute, used = 0;
    double second;
    if (std::sscanf(copy.c_str(), "%4d-%2d-%2dT%2d:%2d:%lf%n", &y, &m, &d, &h, &minute, &second, &used) != 6
        || y < 1970 || m < 1 || m > 12 || d < 1 || d > 31 || h > 23 || minute > 59 || !(second >= 0 && second < 61))
        return {};
    std::string_view zone = std::string_view(copy).substr(used);
    int offset = 0;
    if (!zone.empty() && zone != "Z" && zone != "z") {
        if (zone[0] != '+' && zone[0] != '-') return {};
        std::string digits;
        for (char c : zone.substr(1)) if (c != ':') digits += c;
        auto value = integer(digits);
        if (!value || digits.size() != 4) return {};
        offset = int(*value / 100 * 3600 + *value % 100 * 60) * (zone[0] == '-' ? -1 : 1);
    }
    std::tm time { };
    time.tm_year = y - 1900; time.tm_mon = m - 1; time.tm_mday = d; time.tm_hour = h; time.tm_min = minute;
    return double(timegm(&time)) + second - offset;
}
bool hasPrefix(const std::string& codec, std::initializer_list<const char*> prefixes)
{
    for (auto* prefix : prefixes) if (codec.size() >= 4 && !strncasecmp(codec.c_str(), prefix, 4)) return true;
    return false;
}
bool videoCodec(const std::string& codec) { return hasPrefix(codec, { "avc1", "avc3", "hvc1", "hev1", "dvh1", "dvhe", "vp09", "vp08", "av01" }); }
bool audioCodec(const std::string& codec) { return hasPrefix(codec, { "mp4a", "ac-3", "ec-3", "opus", "flac", "mp3", "ac-4" }); }
std::vector<std::string> codecList(const std::string& codecs)
{
    std::vector<std::string> result;
    std::string_view rest(codecs);
    while (!rest.empty() && result.size() < 8) {
        auto end = rest.find(',');
        auto codec = trim(rest.substr(0, end));
        if (!codec.empty()) result.emplace_back(codec);
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return result;
}
// Old Apple tools wrote decimal AVC profile and level (avc1.66.30), and HLS
// lists HE-AAC (mp4a.40.5/.29), which FFmpeg's AAC decoder plays as AAC.
std::string normalizedCodec(std::string codec, SummitDASH::Container container)
{
    if ((codec.starts_with("avc1.") || codec.starts_with("avc3.")) && std::count(codec.begin(), codec.end(), '.') == 2) {
        auto dot = codec.find('.', 5);
        auto profile = integer(std::string_view(codec).substr(5, dot - 5)), level = integer(std::string_view(codec).substr(dot + 1));
        if (profile && level && *profile < 256 && *level < 256) {
            char buffer[16];
            std::snprintf(buffer, sizeof buffer, "%.4s.%02x00%02x", codec.c_str(), unsigned(*profile), unsigned(*level));
            return buffer;
        }
    }
    if (codec == "mp4a.40.5" || codec == "mp4a.40.29") return "mp4a.40.2";
    if (container == SummitDASH::Container::MPEG2TS && (codec == "mp4a.40.34" || codec == "mp4a.6B" || codec == "mp4a.6b")) return "mp3";
    return codec;
}

struct ParsedMedia {
    double targetDuration {0}, holdBack {0};
    bool ended {false};
    std::vector<Presentation::Segment> segments;
};
bool parseMedia(std::string_view text, const std::string& url, ParsedMedia& out, std::string& error)
{
    auto all = lines(text);
    if (all.empty() || all[0] != "#EXTM3U") { error = "Not an HLS playlist"; return false; }
    uint64_t sequence = 0, discontinuity = 0;
    std::optional<double> duration;
    std::optional<std::string_view> rangeText;
    std::shared_ptr<const SummitDASH::Key> key;
    std::optional<SummitDASH::Resource> map;
    std::string lastURL;
    std::optional<uint64_t> lastEnd;
    double programTime = 0;
    bool hasProgramTime = false, gap = false, sawSegment = false;
    for (size_t index = 1; index < all.size(); ++index) {
        auto line = all[index];
        if (line[0] != '#') {
            if (!duration) { error = "HLS segment without EXTINF"; return false; }
            auto resolved = resolve(url, line);
            if (!resolved) { error = "HLS segment requires an HTTP URL without credentials"; return false; }
            Presentation::Segment segment;
            segment.resource.url = *resolved;
            if (rangeText) {
                auto range = byteRange(*rangeText, lastURL == *resolved ? lastEnd : std::nullopt);
                if (!range) { error = "Invalid HLS byte range"; return false; }
                segment.resource.range = range;
                lastEnd = range->last + 1;
            } else
                lastEnd.reset();
            lastURL = *resolved;
            segment.resource.key = key;
            segment.map = map;
            segment.duration = *duration;
            segment.sequence = sequence++;
            segment.discontinuity = discontinuity;
            segment.programTime = programTime;
            segment.hasProgramTime = hasProgramTime;
            if (!gap && *duration > 0) {
                if (out.segments.size() >= maxSegments) { error = "HLS playlist has too many segments"; return false; }
                out.segments.push_back(std::move(segment));
            }
            programTime += *duration;
            duration.reset(); rangeText.reset(); gap = false; sawSegment = true;
            continue;
        }
        if (!line.starts_with("#EXT")) continue;
        auto colon = line.find(':');
        auto tag = line.substr(0, colon);
        auto value = colon == std::string_view::npos ? std::string_view() : line.substr(colon + 1);
        if (tag == "#EXT-X-STREAM-INF" || tag == "#EXT-X-MEDIA") { error = "HLS media playlist contains variant tags"; return false; }
        if (tag == "#EXT-X-TARGETDURATION") {
            auto target = decimal(value);
            if (!target || *target > 3600) { error = "Invalid HLS target duration"; return false; }
            out.targetDuration = *target;
        } else if (tag == "#EXT-X-MEDIA-SEQUENCE" || tag == "#EXT-X-DISCONTINUITY-SEQUENCE") {
            auto number = integer(value);
            if (!number || sawSegment || *number > UINT64_MAX / 2) { error = "Invalid HLS sequence number"; return false; }
            (tag == "#EXT-X-MEDIA-SEQUENCE" ? sequence : discontinuity) = *number;
        } else if (tag == "#EXTINF") {
            duration = decimal(value.substr(0, value.find(',')));
            if (!duration) { error = "Invalid HLS segment duration"; return false; }
        } else if (tag == "#EXT-X-BYTERANGE")
            rangeText = value;
        else if (tag == "#EXT-X-DISCONTINUITY")
            ++discontinuity;
        else if (tag == "#EXT-X-ENDLIST")
            out.ended = true;
        else if (tag == "#EXT-X-GAP")
            gap = true;
        else if (tag == "#EXT-X-I-FRAMES-ONLY") {
            error = "HLS I-frame playlists are not playable"; return false;
        } else if (tag == "#EXT-X-PROGRAM-DATE-TIME") {
            if (auto time = dateTime(value)) { programTime = *time; hasProgramTime = true; }
        } else if (tag == "#EXT-X-SERVER-CONTROL") {
            auto list = attributes(value);
            if (auto holdBack = decimal(list["HOLD-BACK"])) out.holdBack = *holdBack;
        } else if (tag == "#EXT-X-KEY") {
            auto list = attributes(value);
            auto format = list["KEYFORMAT"];
            if (!format.empty() && format != "identity") {
                // A DRM system's key next to (or instead of) an identity key.
                if (list["METHOD"] != "NONE") { error = "HLS stream uses a DRM key system"; return false; }
                continue;
            }
            const auto& method = list["METHOD"];
            if (method == "NONE")
                key.reset();
            else if (method == "AES-128") {
                auto keyURL = resolve(url, list["URI"]);
                if (!keyURL) { error = "HLS key requires an HTTP URL without credentials"; return false; }
                auto newKey = std::make_shared<SummitDASH::Key>();
                newKey->url = *keyURL;
                if (!list["IV"].empty()) {
                    newKey->iv = hexIV(list["IV"]);
                    if (!newKey->iv) { error = "Invalid HLS key IV"; return false; }
                }
                key = std::move(newKey);
            } else {
                error = "HLS " + method + " encryption is not supported"; return false;
            }
        } else if (tag == "#EXT-X-MAP") {
            auto list = attributes(value);
            auto mapURL = resolve(url, list["URI"]);
            if (!mapURL) { error = "Invalid HLS initialization URL"; return false; }
            SummitDASH::Resource resource { *mapURL, std::nullopt, key };
            if (!list["BYTERANGE"].empty()) {
                resource.range = byteRange(list["BYTERANGE"], 0);
                if (!resource.range) { error = "Invalid HLS initialization byte range"; return false; }
            }
            map = std::move(resource);
        }
    }
    return true;
}
bool lessSequence(const Presentation::Segment& segment, uint64_t sequence) { return segment.sequence < sequence; }
const Presentation::Segment* findSequence(const std::vector<Presentation::Segment>& segments, uint64_t sequence)
{
    auto found = std::lower_bound(segments.begin(), segments.end(), sequence, lessSequence);
    return found != segments.end() && found->sequence == sequence ? &*found : nullptr;
}
} // namespace

bool isPlaylist(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    return text.starts_with("#EXTM3U");
}

bool decryptAES128(std::vector<uint8_t>& data, const std::array<uint8_t, 16>& key, const std::array<uint8_t, 16>& iv)
{
    if (data.empty() || data.size() % 16 || data.size() > INT_MAX - 16) return false;
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!context || EVP_DecryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr, key.data(), iv.data()) != 1) return false;
    std::vector<uint8_t> output(data.size() + 16);
    int written = 0, last = 0;
    if (EVP_DecryptUpdate(context.get(), output.data(), &written, data.data(), int(data.size())) != 1
        || EVP_DecryptFinal_ex(context.get(), output.data() + written, &last) != 1)
        return false;
    output.resize(size_t(written) + size_t(last));
    data = std::move(output);
    return true;
}

std::array<uint8_t, 16> sequenceIV(uint64_t sequence)
{
    std::array<uint8_t, 16> iv { };
    for (unsigned index = 0; index < 8; ++index) iv[15 - index] = uint8_t(sequence >> (index * 8));
    return iv;
}

bool Presentation::start(std::string_view text, const std::string& url, std::string& error)
{
    m_playlists.clear(); m_periods.clear(); m_round = 0;
    if (!isPlaylist(text)) { error = "Not an HLS playlist"; return false; }
    if (text.find("#EXT-X-STREAM-INF") == std::string_view::npos) {
        // A media playlist on its own says nothing about its tracks.
        Playlist playlist;
        playlist.url = url; playlist.muxedAudio = true; playlist.tracksKnown = false;
        m_playlists.push_back(std::move(playlist));
        return update(0, text, url, error);
    }
    struct Variant { std::string url, codecs, audioGroup; uint64_t bandwidth {0}; unsigned width {0}, height {0}; bool video {false}, audio {false}, unknown {false}; };
    struct Rendition { std::string url, group, language; bool isDefault {false}; };
    std::vector<Variant> variants;
    std::vector<Rendition> renditions;
    auto all = lines(text);
    std::optional<Attributes> pending;
    for (size_t index = 1; index < all.size(); ++index) {
        auto line = all[index];
        if (line.starts_with("#EXT-X-STREAM-INF:")) { pending = attributes(line.substr(18)); continue; }
        if (line.starts_with("#EXT-X-MEDIA:")) {
            auto list = attributes(line.substr(13));
            if (list["TYPE"] != "AUDIO" || renditions.size() >= 64) continue;
            Rendition rendition;
            if (!list["URI"].empty()) {
                auto resolved = resolve(url, list["URI"]);
                if (!resolved) continue;
                rendition.url = *resolved;
            }
            rendition.group = list["GROUP-ID"]; rendition.language = list["LANGUAGE"]; rendition.isDefault = list["DEFAULT"] == "YES";
            renditions.push_back(std::move(rendition));
            continue;
        }
        if (line[0] == '#') continue;
        if (!pending) continue;
        auto resolved = resolve(url, line);
        auto list = std::move(*pending);
        pending.reset();
        if (!resolved || variants.size() >= 64) continue;
        Variant variant;
        variant.url = *resolved; variant.codecs = list["CODECS"]; variant.audioGroup = list["AUDIO"];
        variant.bandwidth = integer(list["BANDWIDTH"]).value_or(0);
        auto resolution = list["RESOLUTION"];
        if (auto x = resolution.find('x'); x != std::string::npos) {
            variant.width = unsigned(std::min<uint64_t>(integer(std::string_view(resolution).substr(0, x)).value_or(0), 16384));
            variant.height = unsigned(std::min<uint64_t>(integer(std::string_view(resolution).substr(x + 1)).value_or(0), 16384));
        }
        for (auto& codec : codecList(variant.codecs)) { variant.video |= videoCodec(codec); variant.audio |= audioCodec(codec); }
        variant.unknown = codecList(variant.codecs).empty();
        if (std::none_of(variants.begin(), variants.end(), [&](auto& other) { return other.url == variant.url; }))
            variants.push_back(std::move(variant));
    }
    std::vector<Variant> chosen;
    for (auto& variant : variants) if (variant.video || variant.unknown) chosen.push_back(variant);
    bool audioOnly = chosen.empty();
    if (audioOnly) for (auto& variant : variants) if (variant.audio) chosen.push_back(variant);
    if (chosen.empty()) { error = "HLS playlist has no audio or video variants"; return false; }
    std::optional<Rendition> audio;
    if (!audioOnly) {
        // Variants that share the most common audio group; a different group
        // would need a second audio rendition.
        std::map<std::string, unsigned> groups;
        for (auto& variant : chosen) ++groups[variant.audioGroup];
        auto group = std::max_element(groups.begin(), groups.end(), [](auto& a, auto& b) { return a.second < b.second; })->first;
        std::erase_if(chosen, [&](auto& variant) { return variant.audioGroup != group; });
        if (!group.empty()) {
            // The default rendition (else the first); without a URI it is
            // the audio muxed into the variants.
            for (auto& rendition : renditions) if (rendition.group == group && (!audio || (rendition.isDefault && !audio->isDefault))) audio = rendition;
            if (audio && audio->url.empty()) audio.reset();
        }
        // 4K at most: larger pictures are beyond the decoders in use.
        if (std::any_of(chosen.begin(), chosen.end(), [](auto& variant) { return variant.height <= 2160; }))
            std::erase_if(chosen, [](auto& variant) { return variant.height > 2160; });
    }
    std::sort(chosen.begin(), chosen.end(), [](auto& a, auto& b) { return a.bandwidth < b.bandwidth; });
    if (chosen.size() > maxVariants) {
        // Live presentations reload every playlist, so keep a spread.
        std::vector<Variant> spread;
        for (size_t index = 0; index < maxVariants; ++index) spread.push_back(chosen[index * (chosen.size() - 1) / (maxVariants - 1)]);
        chosen = std::move(spread);
    }
    for (auto& variant : chosen) {
        Playlist playlist;
        playlist.url = variant.url; playlist.audio = audioOnly; playlist.bandwidth = variant.bandwidth;
        playlist.width = variant.width; playlist.height = variant.height;
        if (audio && !audioOnly) {
            for (auto& codec : codecList(variant.codecs)) if (!audioCodec(codec)) playlist.codecs += (playlist.codecs.empty() ? "" : ",") + codec;
        } else {
            playlist.codecs = variant.codecs;
            playlist.muxedAudio = !audioOnly && (variant.audio || variant.unknown);
            playlist.tracksKnown = !variant.unknown;
        }
        m_playlists.push_back(std::move(playlist));
    }
    if (audio) {
        Playlist playlist;
        playlist.url = audio->url; playlist.audio = true; playlist.language = audio->language;
        for (auto& codec : codecList(chosen.back().codecs)) if (audioCodec(codec)) playlist.codecs += (playlist.codecs.empty() ? "" : ",") + codec;
        m_playlists.push_back(std::move(playlist));
    }
    return true;
}

std::vector<std::pair<size_t, std::string>> Presentation::playlistsToLoad()
{
    std::vector<std::pair<size_t, std::string>> result;
    bool first = !m_round++;
    for (size_t index = 0; index < m_playlists.size(); ++index) {
        auto& playlist = m_playlists[index];
        if (first ? !playlist.loaded : !playlist.ended) result.emplace_back(index, playlist.url);
    }
    return result;
}

bool Presentation::isComplete() const
{
    return std::all_of(m_playlists.begin(), m_playlists.end(), [](auto& playlist) { return playlist.loaded; });
}

// The first load of a live playlist: line it up with one already loaded, by
// program date, then media sequence number, then the live edge.
bool Presentation::anchor(size_t index, std::vector<Segment>& segments, double targetDuration) const
{
    auto place = [&](size_t at, double start) {
        for (size_t k = at; k-- > 0;) start -= segments[k].duration;
        for (auto& segment : segments) { segment.start = start; start += segment.duration; }
        return true;
    };
    for (size_t other = 0; other < m_playlists.size(); ++other) {
        auto& reference = m_playlists[other];
        if (other == index || !reference.loaded || reference.segments.empty()) continue;
        auto dated = std::find_if(segments.begin(), segments.end(), [](auto& segment) { return segment.hasProgramTime; });
        auto referenceDated = std::find_if(reference.segments.begin(), reference.segments.end(), [](auto& segment) { return segment.hasProgramTime; });
        if (dated != segments.end() && referenceDated != reference.segments.end())
            return place(dated - segments.begin(), referenceDated->start + dated->programTime - referenceDated->programTime);
        if (std::abs(reference.targetDuration - targetDuration) < 0.5) {
            for (size_t k = 0; k < segments.size(); ++k)
                if (auto* match = findSequence(reference.segments, segments[k].sequence)) return place(k, match->start);
        }
        auto& last = reference.segments.back();
        return place(segments.size(), last.start + last.duration);
    }
    return false;
}

bool Presentation::update(size_t index, std::string_view text, const std::string& url, std::string& error)
{
    if (index >= m_playlists.size()) { error = "Unknown HLS playlist"; return false; }
    ParsedMedia parsed;
    if (!parseMedia(text, url, parsed, error)) return false;
    auto& playlist = m_playlists[index];
    auto& segments = parsed.segments;
    if (segments.empty() && (parsed.ended || !playlist.loaded)) { error = "HLS playlist has no segments"; return false; }
    if (!playlist.loaded && !segments.empty()) {
        auto& first = segments.front();
        auto path = (first.map ? first.map->url : first.resource.url);
        path = path.substr(0, path.find_first_of("?#"));
        auto extension = path.substr(std::min(path.size(), path.rfind('.') + 1));
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
        if (extension == "aac" || extension == "ac3" || extension == "ec3" || extension == "mp3") { error = "HLS packed audio segments are not supported"; return false; }
        if (extension == "webvtt" || extension == "vtt") { error = "HLS subtitle playlist"; return false; }
        playlist.container = first.map && extension != "ts" ? SummitDASH::Container::MP4 : SummitDASH::Container::MPEG2TS;
    }
    if (!segments.empty()) {
        double start = 0;
        if (playlist.loaded && !playlist.segments.empty()) {
            bool found = false;
            for (size_t k = 0; k < segments.size() && !found; ++k) {
                if (auto* match = findSequence(playlist.segments, segments[k].sequence)) {
                    start = match->start;
                    for (size_t j = k; j-- > 0;) start -= segments[j].duration;
                    found = true;
                }
            }
            if (!found) {
                // Reloaded too late for any overlap, or the sequence restarted.
                auto& last = playlist.segments.back();
                start = last.start + last.duration;
                if (segments.front().sequence > last.sequence)
                    start += double(std::min<uint64_t>(segments.front().sequence - last.sequence - 1, 10000)) * parsed.targetDuration;
            }
            for (auto& segment : segments) { segment.start = start; start += segment.duration; }
        } else if (parsed.ended || !anchor(index, segments, parsed.targetDuration))
            for (auto& segment : segments) { segment.start = start; start += segment.duration; }
    }
    playlist.changed = !playlist.loaded || parsed.ended != playlist.ended
        || (!segments.empty() && (playlist.segments.empty() || segments.back().sequence != playlist.segments.back().sequence));
    playlist.loaded = true; playlist.ended = parsed.ended;
    playlist.targetDuration = parsed.targetDuration; playlist.holdBack = parsed.holdBack;
    if (!segments.empty()) playlist.segments = std::move(segments);
    for (auto& segment : playlist.segments) {
        auto [found, inserted] = m_periods.try_emplace(segment.discontinuity, segment.start, m_round);
        if (!inserted && found->second.second == m_round && segment.start < found->second.first) found->second.first = segment.start;
    }
    if (isComplete()) {
        uint64_t oldest = UINT64_MAX;
        for (auto& other : m_playlists) if (!other.segments.empty()) oldest = std::min(oldest, other.segments.front().discontinuity);
        std::erase_if(m_periods, [&](auto& entry) { return entry.first < oldest; });
    }
    return true;
}

std::optional<SummitDASH::Manifest> Presentation::manifest(std::string& error) const
{
    if (!isComplete()) { error = "HLS playlists are still loading"; return {}; }
    SummitDASH::Manifest manifest;
    manifest.hls = true;
    double end = 0, target = 0, holdBack = 0;
    bool changed = false;
    std::set<uint64_t> present;
    for (auto& playlist : m_playlists) {
        manifest.dynamic |= !playlist.ended;
        changed |= playlist.changed;
        if (playlist.targetDuration > 0) target = target ? std::min(target, playlist.targetDuration) : playlist.targetDuration;
        holdBack = std::max(holdBack, playlist.holdBack);
        if (!playlist.segments.empty()) end = std::max(end, playlist.segments.back().start + playlist.segments.back().duration);
        for (auto& segment : playlist.segments) present.insert(segment.discontinuity);
    }
    if (!target) target = 6;
    manifest.duration = manifest.dynamic ? 0 : end;
    // RFC 8216 6.3.4: reload after the target duration, or half of it when
    // the playlist did not change.
    manifest.updatePeriod = std::clamp(changed ? target : target / 2, 1.0, 30.0);
    manifest.liveDelay = holdBack > 0 ? holdBack : 3 * target;
    std::vector<std::pair<uint64_t, double>> periods;
    for (auto& [discontinuity, entry] : m_periods) if (present.contains(discontinuity)) periods.emplace_back(discontinuity, entry.first);
    for (size_t p = 0; p < periods.size(); ++p) {
        SummitDASH::Period period;
        period.id = std::to_string(periods[p].first);
        period.start = periods[p].second;
        period.duration = p + 1 < periods.size() ? std::max(0.0, periods[p + 1].second - period.start)
            : manifest.dynamic ? 0 : std::max(0.0, end - period.start);
        for (size_t index = 0; index < m_playlists.size(); ++index) {
            auto& playlist = m_playlists[index];
            SummitDASH::Representation rep;
            rep.id = (playlist.audio ? "a" : "v") + std::to_string(index);
            rep.adaptationID = playlist.audio ? "audio" : "video";
            rep.audio = playlist.audio; rep.video = !playlist.audio;
            rep.container = playlist.container;
            rep.mimeType = playlist.container == SummitDASH::Container::MPEG2TS ? "video/mp2t" : playlist.audio ? "audio/mp4" : "video/mp4";
            for (auto& codec : codecList(playlist.codecs))
                rep.codecs += (rep.codecs.empty() ? "" : ",") + normalizedCodec(codec, playlist.container);
            rep.language = playlist.language;
            rep.bandwidth = playlist.bandwidth; rep.width = playlist.width; rep.height = playlist.height;
            rep.muxedAudio = playlist.muxedAudio; rep.tracksKnown = playlist.tracksKnown;
            rep.mediaTimeline = true; rep.discontinuity = periods[p].first; rep.periodStart = period.start;
            for (auto& segment : playlist.segments) {
                if (segment.discontinuity != periods[p].first) continue;
                if (rep.segments.empty() && segment.map) rep.initialization = *segment.map;
                rep.segments.push_back({ segment.resource, segment.start, segment.duration, segment.sequence, 0, segment.map });
            }
            period.representations.push_back(std::move(rep));
        }
        manifest.periods.push_back(std::move(period));
    }
    if (manifest.periods.empty()) { error = "HLS presentation has no segments"; return {}; }
    return manifest;
}
}
