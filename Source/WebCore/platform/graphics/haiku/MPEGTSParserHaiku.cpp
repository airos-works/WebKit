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

#if __has_include("config.h")
#include "config.h"
#endif
#include "MPEGTSParserHaiku.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/mem.h>
}
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <variant>

namespace SummitMPEGTS {
namespace {

// These are installed public headers, never private copies of FFmpeg structs.
// Loading only their exact ABI versions avoids interpreting a newer layout.
static_assert(LIBAVFORMAT_VERSION_MAJOR == 60 && LIBAVCODEC_VERSION_MAJOR == 60 && LIBAVUTIL_VERSION_MAJOR == 58);
#define FORMAT_FUNCTIONS(F) F(avformat_version) F(avformat_alloc_context) F(avio_alloc_context) F(avformat_open_input) F(av_find_input_format) F(avformat_find_stream_info) F(av_read_frame) F(avformat_close_input) F(avio_context_free)
#define CODEC_FUNCTIONS(F) F(avcodec_version) F(av_packet_alloc) F(av_packet_free) F(av_packet_unref) F(av_get_audio_frame_duration2)
#define UTIL_FUNCTIONS(F) F(avutil_version) F(av_malloc) F(av_free) F(av_dict_set) F(av_dict_free)
struct API {
#define DECLARE(name) decltype(&::name) name { nullptr };
    FORMAT_FUNCTIONS(DECLARE)
    CODEC_FUNCTIONS(DECLARE)
    UTIL_FUNCTIONS(DECLARE)
#undef DECLARE
    bool ready { false };
    API()
    {
        auto* format = dlopen("libavformat.so.60", RTLD_NOW | RTLD_LOCAL);
        auto* codec = dlopen("libavcodec.so.60", RTLD_NOW | RTLD_LOCAL);
        auto* util = dlopen("libavutil.so.58", RTLD_NOW | RTLD_LOCAL);
        if (!format || !codec || !util)
            return;
#define LOAD_FORMAT(name) name = reinterpret_cast<decltype(name)>(dlsym(format, #name)); if (!name) return;
#define LOAD_CODEC(name) name = reinterpret_cast<decltype(name)>(dlsym(codec, #name)); if (!name) return;
#define LOAD_UTIL(name) name = reinterpret_cast<decltype(name)>(dlsym(util, #name)); if (!name) return;
        FORMAT_FUNCTIONS(LOAD_FORMAT)
        CODEC_FUNCTIONS(LOAD_CODEC)
        UTIL_FUNCTIONS(LOAD_UTIL)
#undef LOAD_FORMAT
#undef LOAD_CODEC
#undef LOAD_UTIL
        ready = (avformat_version() >> 16) == 60 && (avcodec_version() >> 16) == 60 && (avutil_version() >> 16) == 58;
    }
};
#undef FORMAT_FUNCTIONS
#undef CODEC_FUNCTIONS
#undef UTIL_FUNCTIONS
API& api()
{
    static API instance;
    return instance;
}

constexpr size_t maxPacketBytes = 16 * 1024 * 1024;
constexpr size_t maxOutputBytes = 32 * 1024 * 1024;
constexpr uint32_t audioRates[] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };

std::optional<int64_t> rescale(int64_t value, AVRational source, uint32_t destination)
{
    if (value == AV_NOPTS_VALUE || source.num <= 0 || source.den <= 0 || !destination)
        return std::nullopt;
    __int128 numerator = static_cast<__int128>(value) * source.num * destination;
    numerator += numerator >= 0 ? source.den / 2 : -source.den / 2;
    __int128 result = numerator / source.den;
    if (result <= INT64_MIN || result >= INT64_MAX)
        return std::nullopt;
    return static_cast<int64_t>(result);
}

// Annex B to length-prefixed access units. Keeping avcC and this sample layout
// lets the existing Media Kit NVDEC/Raspberry Pi H.264 paths take TS streams.
std::vector<std::vector<uint8_t>> nalUnits(const uint8_t* bytes, size_t size)
{
    std::vector<std::vector<uint8_t>> units;
    auto startCode = [&](size_t position) -> size_t {
        if (position + 3 <= size && !bytes[position] && !bytes[position + 1]) {
            if (bytes[position + 2] == 1)
                return 3;
            if (position + 4 <= size && !bytes[position + 2] && bytes[position + 3] == 1)
                return 4;
        }
        return 0;
    };
    size_t position = 0;
    while (position < size && !startCode(position)) {
        if (bytes[position++])
            return { };
    }
    while (position < size) {
        size_t begin = position + startCode(position);
        position = begin;
        while (position < size && !startCode(position))
            ++position;
        size_t end = position;
        while (end > begin && !bytes[end - 1])
            --end;
        if (end == begin || units.size() >= 4096)
            return { };
        units.emplace_back(bytes + begin, bytes + end);
    }
    return units;
}

bool makeAVCConfiguration(const uint8_t* bytes, size_t size, std::vector<uint8_t>& output)
{
    auto units = nalUnits(bytes, size);
    std::vector<std::vector<uint8_t>> sps, pps;
    for (auto& unit : units) {
        if (unit.size() > 65535)
            return false;
        if ((unit[0] & 31) == 7)
            sps.push_back(std::move(unit));
        else if ((unit[0] & 31) == 8)
            pps.push_back(std::move(unit));
    }
    if (sps.empty() || pps.empty() || sps.size() > 31 || pps.size() > 255 || sps.front().size() < 4)
        return false;
    output = { 1, sps[0][1], sps[0][2], sps[0][3], 0xff, static_cast<uint8_t>(0xe0 | sps.size()) };
    auto append = [&](auto& list) {
        for (auto& unit : list) {
            output.push_back(unit.size() >> 8);
            output.push_back(unit.size() & 255);
            output.insert(output.end(), unit.begin(), unit.end());
        }
    };
    append(sps);
    output.push_back(pps.size());
    append(pps);
    return true;
}

bool lengthPrefixAVC(std::vector<uint8_t>& bytes)
{
    auto units = nalUnits(bytes.data(), bytes.size());
    if (units.empty())
        return false;
    std::vector<uint8_t> result;
    result.reserve(bytes.size() + units.size());
    for (auto& unit : units) {
        uint32_t size = unit.size();
        result.insert(result.end(), { static_cast<uint8_t>(size >> 24), static_cast<uint8_t>(size >> 16), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size) });
        result.insert(result.end(), unit.begin(), unit.end());
    }
    bytes = std::move(result);
    return true;
}

// Validate transport structure before handing it to a demuxer that deliberately
// tolerates broadcast damage. MSE requires append errors for damaged transport
// packets, multiple programs, incomplete PES/PSI, missing PTS and missing PCR.
class TransportValidator {
public:
    explicit TransportValidator(bool lenient = false) : m_lenient(lenient) { }

    bool append(const uint8_t* bytes, size_t size, std::vector<uint8_t>& output, std::vector<size_t>& boundaries)
    {
        if (m_failed || (size && !bytes))
            return false;
        while (size) {
            size_t amount = std::min(size, m_packet.size() - m_packetSize);
            std::memcpy(m_packet.data() + m_packetSize, bytes, amount);
            m_packetSize += amount;
            bytes += amount;
            size -= amount;
            if (m_packetSize == m_packet.size()) {
                m_packetSize = 0;
                m_duplicate = m_discontinuity = false;
                if (!packet()) {
                    m_failed = true;
                    return false;
                }
                if (!m_duplicate) {
                    if (m_discontinuity)
                        boundaries.push_back(output.size());
                    output.insert(output.end(), m_packet.begin(), m_packet.end());
                }
            }
        }
        return true;
    }

    bool finish()
    {
        if (m_failed || m_packetSize || !m_havePAT || !m_havePMT)
            return false;
        for (auto& [pid, state] : m_pids) {
            if (!state.section.empty() || (state.pesStarted && (!state.headerComplete
                || (state.pesLength && state.pesBytes != state.pesLength))))
                return m_lenient;
        }
        return true;
    }

    void reset()
    {
        m_packetSize = 0;
        m_failed = m_duplicate = m_havePCR = false;
        m_pids.clear();
    }

    std::vector<uint8_t> initializationBytes() const
    {
        std::vector<uint8_t> result;
        auto append = [&](uint16_t pid, const std::vector<uint8_t>& section) {
            size_t position = 0;
            uint8_t counter = 0;
            while (position < section.size()) {
                std::array<uint8_t, 188> packet;
                packet.fill(0xff);
                packet[0] = 0x47;
                packet[1] = static_cast<uint8_t>(pid >> 8) | (!position ? 0x40 : 0);
                packet[2] = static_cast<uint8_t>(pid);
                packet[3] = 0x10 | (counter++ & 15);
                size_t offset = 4;
                if (!position)
                    packet[offset++] = 0; // PSI pointer field.
                size_t amount = std::min(section.size() - position, packet.size() - offset);
                std::copy_n(section.data() + position, amount, packet.data() + offset);
                position += amount;
                result.insert(result.end(), packet.begin(), packet.end());
            }
        };
        append(0, m_committedPAT);
        append(m_pmtPID, m_committedPMT);
        return result;
    }

private:
    bool m_lenient { false };

    struct PIDState {
        bool counterKnown { false };
        uint8_t counter { 0 };
        std::array<uint8_t, 188> previous { };
        std::vector<uint8_t> section;
        size_t sectionLength { 0 };
        std::array<uint8_t, 264> pesHeader { };
        size_t headerBytes { 0 };
        size_t headerLength { 0 };
        size_t pesBytes { 0 };
        size_t pesLength { 0 };
        bool pesStarted { false };
        bool headerComplete { false };
    };

    static uint32_t crc(const std::vector<uint8_t>& bytes)
    {
        uint32_t value = 0xffffffff;
        for (auto byte : bytes) {
            value ^= uint32_t(byte) << 24;
            for (unsigned bit = 0; bit < 8; ++bit)
                value = value & 0x80000000 ? value << 1 ^ 0x04c11db7 : value << 1;
        }
        return value;
    }

    bool section(uint16_t pid, const std::vector<uint8_t>& bytes)
    {
        if (bytes.size() < 12 || !(bytes[1] & 0x80) || (bytes[1] & 0x40) || crc(bytes))
            return false;
        if (!(bytes[5] & 1))
            return true; // A future table is not the active initialization.
        if (bytes[6] || bytes[7])
            return false;
        size_t end = bytes.size() - 4;
        if (!pid) {
            if (bytes[0] || (end - 8) % 4)
                return false;
            unsigned programs = 0;
            uint16_t program = 0, pmt = 0;
            for (size_t position = 8; position < end; position += 4) {
                uint16_t number = uint16_t(bytes[position]) << 8 | bytes[position + 1];
                if (!number)
                    continue; // Network information table.
                if (++programs > 1)
                    return false;
                program = number;
                pmt = uint16_t(bytes[position + 2] & 31) << 8 | bytes[position + 3];
            }
            if (programs != 1 || pmt < 16 || pmt == 8191)
                return false;
            // Repeated identical PSI is common (including at every frame).
            if (m_havePAT && (program != m_program || pmt != m_pmtPID))
                return false; // Requires a new parser initialization.
            m_program = program;
            m_pmtPID = pmt;
            m_havePAT = true;
            m_committedPAT = bytes;
            return true;
        }
        if (!m_havePAT || pid != m_pmtPID || bytes[0] != 2 || end < 12
            || (uint16_t(bytes[3]) << 8 | bytes[4]) != m_program)
            return false;
        uint16_t pcr = uint16_t(bytes[8] & 31) << 8 | bytes[9];
        size_t position = 12 + (size_t(bytes[10] & 15) << 8 | bytes[11]);
        if (position > end)
            return false;
        std::map<uint16_t, uint8_t> streams;
        while (position < end) {
            if (end - position < 5 || streams.size() >= 32)
                return false;
            uint8_t type = bytes[position];
            uint16_t id = uint16_t(bytes[position + 1] & 31) << 8 | bytes[position + 2];
            size_t descriptors = size_t(bytes[position + 3] & 15) << 8 | bytes[position + 4];
            if (id < 16 || id == 8191 || id == m_pmtPID || descriptors > end - position - 5 || !streams.emplace(id, type).second)
                return false;
            position += 5 + descriptors;
        }
        if (streams.empty() || pcr == 8191)
            return false;
        if (m_havePMT && (pcr != m_pcrPID || streams != m_streams))
            return false; // A changed track topology requires a new init.
        m_streams = std::move(streams);
        m_pcrPID = pcr;
        m_havePMT = true;
        m_committedPMT = bytes;
        return true;
    }

    bool psi(uint16_t pid, PIDState& state, const uint8_t* bytes, size_t size, bool start)
    {
        if (start) {
            if (!size || bytes[0] > size - 1)
                return false;
            size_t pointer = *bytes++;
            --size;
            if (!state.section.empty()) {
                if (!psi(pid, state, bytes, pointer, false) || !state.section.empty())
                    return false;
            }
            bytes += pointer;
            size -= pointer;
        } else if (state.section.empty())
            return true;
        while (size) {
            if (state.section.empty() && *bytes == 0xff)
                return std::all_of(bytes, bytes + size, [](auto value) { return value == 0xff; });
            state.section.push_back(*bytes++);
            --size;
            if (state.section.size() == 3) {
                state.sectionLength = 3 + (size_t(state.section[1] & 15) << 8 | state.section[2]);
                if (state.sectionLength < 12 || state.sectionLength > 1024)
                    return false;
            }
            if (state.sectionLength && state.section.size() == state.sectionLength) {
                if (!section(pid, state.section))
                    return false;
                state.section.clear();
                state.sectionLength = 0;
            }
        }
        return true;
    }

    bool pes(PIDState& state, const uint8_t* bytes, size_t size, bool start)
    {
        if (start) {
            if (state.pesStarted && (!state.headerComplete || (state.pesLength && state.pesBytes != state.pesLength)) && !m_lenient)
                return false;
            if (!m_havePCR && !m_lenient)
                return false;
            state.pesStarted = true;
            state.headerComplete = false;
            state.headerBytes = state.headerLength = state.pesBytes = state.pesLength = 0;
        }
        if (!state.pesStarted)
            return m_lenient;
        if (size > maxPacketBytes - state.pesBytes)
            return false;
        state.pesBytes += size;
        for (size_t position = 0; !state.headerComplete && position < size; ++position) {
            if (state.headerBytes == state.pesHeader.size())
                return false;
            state.pesHeader[state.headerBytes++] = bytes[position];
            auto* header = state.pesHeader.data();
            if (state.headerBytes == 9) {
                if (header[0] || header[1] || header[2] != 1 || (header[6] & 0xc0) != 0x80
                    || (header[7] & 0xc0) < 0x80 || header[8] < ((header[7] & 0xc0) == 0xc0 ? 10 : 5))
                    return false;
                size_t length = size_t(header[4]) << 8 | header[5];
                state.pesLength = length ? length + 6 : 0;
                state.headerLength = 9 + header[8];
                if (state.pesLength && state.headerLength > state.pesLength)
                    return false;
            }
            if (state.headerLength && state.headerBytes == state.headerLength) {
                unsigned prefix = header[7] >> 6;
                if ((header[9] >> 4) != prefix || !(header[9] & 1) || !(header[11] & 1) || !(header[13] & 1))
                    return false;
                if (prefix == 3 && ((header[14] >> 4) != 1 || !(header[14] & 1) || !(header[16] & 1) || !(header[18] & 1)))
                    return false;
                state.headerComplete = true;
            }
        }
        return !state.pesLength || state.pesBytes <= state.pesLength || m_lenient;
    }

    bool packet()
    {
        auto* bytes = m_packet.data();
        if (bytes[0] != 0x47 || (bytes[1] & 0x80) || (bytes[3] & 0xc0))
            return false;
        uint16_t pid = uint16_t(bytes[1] & 31) << 8 | bytes[2];
        unsigned control = bytes[3] >> 4 & 3;
        if (!control)
            return false;
        size_t offset = 4;
        bool discontinuity = false, pcr = false;
        if (control & 2) {
            size_t length = bytes[offset++];
            if (length > 188 - offset || (control == 2 && length != 183))
                return false;
            if (length) {
                unsigned flags = bytes[offset];
                discontinuity = flags & 0x80;
                pcr = flags & 0x10;
                size_t position = offset + 1, end = offset + length;
                // The six reserved bits between a clock's base and extension
                // are not checked: some HLS packagers (Mux's test streams)
                // write them as zeros, and FFmpeg ignores them too.
                auto clock = [&] {
                    if (end - position < 6
                        || (!m_lenient && ((unsigned(bytes[position + 4] & 1) << 8) | bytes[position + 5]) >= 300))
                        return false;
                    position += 6;
                    return true;
                };
                if ((pcr && !clock()) || ((flags & 8) && !clock()))
                    return false;
                if (flags & 4) {
                    if (position == end)
                        return false;
                    ++position;
                }
                for (unsigned flag : { 2u, 1u }) {
                    if (!(flags & flag))
                        continue;
                    if (position == end)
                        return false;
                    size_t size = bytes[position++];
                    if (size > end - position)
                        return false;
                    position += size;
                }
            }
            offset += length;
        }
        bool isPSI = !pid || (m_havePAT && pid == m_pmtPID);
        bool isMedia = m_havePMT && m_streams.contains(pid);
        if (!isPSI && !isMedia && (!m_havePMT || pid != m_pcrPID))
            return true;
        auto& state = m_pids[pid];
        if ((control & 1) && state.counterKnown && (bytes[3] & 15) == state.counter && state.previous == m_packet) {
            m_duplicate = true;
            return true;
        }
        if (discontinuity && pid == m_pcrPID && m_havePCR) {
            // Finish the old access units before FFmpeg sees a new clock epoch.
            // A discontinuity cannot hide an incomplete declared PES/section.
            if (!finish())
                return false;
            m_discontinuity = true;
        }
        if (discontinuity) {
            state.counterKnown = false;
            if (pid == m_pcrPID)
                m_havePCR = false;
        }
        if (pcr && m_havePMT && pid == m_pcrPID)
            m_havePCR = true;
        if (!(control & 1))
            return true;
        if (offset == 188)
            return m_lenient; // A payload flag with no payload room.
        uint8_t counter = bytes[3] & 15;
        if (state.counterKnown) {
            if (counter == state.counter && state.previous == m_packet) {
                m_duplicate = true;
                return true;
            }
            if (counter != ((state.counter + 1) & 15) && !m_lenient)
                return false;
        }
        state.counterKnown = true;
        state.counter = counter;
        state.previous = m_packet;
        bool start = bytes[1] & 0x40;
        if (isPSI)
            return psi(pid, state, bytes + offset, 188 - offset, start);
        if (isMedia) {
            auto type = m_streams[pid];
            // Sections such as SCTE-35 are SI rather than PES media data.
            if (type == 0x05 || type == 0x0b || type == 0x0d || type == 0x86)
                return true;
            return pes(state, bytes + offset, 188 - offset, start);
        }
        return true;
    }

    std::array<uint8_t, 188> m_packet { };
    size_t m_packetSize { 0 };
    bool m_failed { false };
    bool m_duplicate { false };
    bool m_discontinuity { false };
    bool m_havePAT { false };
    bool m_havePMT { false };
    bool m_havePCR { false };
    uint16_t m_program { 0 };
    uint16_t m_pmtPID { 0 };
    uint16_t m_pcrPID { 0 };
    std::map<uint16_t, uint8_t> m_streams;
    std::map<uint16_t, PIDState> m_pids;
    std::vector<uint8_t> m_committedPAT;
    std::vector<uint8_t> m_committedPMT;
};

} // namespace

struct Parser::Impl {
    ~Impl()
    {
        {
            std::lock_guard guard(lock);
            cancelled = true;
            ready.notify_all();
        }
        worker.join();
    }

    using Event = std::variant<SummitMP4::InitSegment, SummitMP4::Sample>;
    struct Track {
        SummitMP4::TrackInfo info;
        AVRational timeBase { 0, 1 };
        uint32_t defaultDuration { 0 };
        std::optional<int64_t> nextAudioTime;
    };

    struct RestoreState {
        TransportValidator transport;
        std::map<int, Track> tracks;
    };

    explicit Impl(Parser& parser, bool hls, std::optional<RestoreState> restored = std::nullopt)
        : owner(parser)
        , lenient(hls)
        , transport(restored ? std::move(restored->transport) : TransportValidator(hls))
        , initialization(transport.initializationBytes())
        , restoredTracks(restored ? std::move(restored->tracks) : std::map<int, Track>())
        , worker([this] { run(); })
    {
    }

    std::optional<RestoreState> restoreState()
    {
        std::lock_guard guard(lock);
        if (tracks.empty())
            return std::nullopt;
        RestoreState state { transport, tracks };
        state.transport.reset();
        return state;
    }

    Parser& owner;
    const bool lenient;
    TransportValidator transport;
    std::vector<uint8_t> initialization;
    size_t initializationOffset { 0 };
    std::map<int, Track> restoredTracks;
    std::mutex lock;
    std::condition_variable ready;
    const uint8_t* input { nullptr }; // Borrowed only while append waits below.
    size_t inputSize { 0 };
    bool idle { false };
    bool eof { false };
    bool flushed { false };
    bool cancelled { false };
    bool done { false };
    bool failed { false };
    std::vector<Event> events;
    size_t outputBytes { 0 };
    std::map<int, Track> tracks;
    std::optional<int64_t> decodeReference90k;
    int64_t timestampOffset90k { 0 };
    std::optional<int64_t> maximumEnd90k;
    std::optional<int64_t> discontinuityTarget90k;
    std::vector<SummitMP4::Sample> discontinuitySamples;
    std::set<uint32_t> discontinuityTracks;
    size_t discontinuityBytes { 0 };
    std::thread worker; // Starts after every field used by the worker.

    static int read(void* context, uint8_t* target, int capacity)
    {
        auto& self = *static_cast<Impl*>(context);
        std::unique_lock guard(self.lock);
        if (self.initializationOffset < self.initialization.size()) {
            size_t amount = std::min<size_t>(capacity, self.initialization.size() - self.initializationOffset);
            std::memcpy(target, self.initialization.data() + self.initializationOffset, amount);
            self.initializationOffset += amount;
            return amount;
        }
        while (!self.inputSize && !self.eof && !self.cancelled) {
            self.idle = true;
            self.ready.notify_all();
            self.ready.wait(guard);
        }
        self.idle = false;
        if (self.cancelled)
            return AVERROR_EXIT;
        if (!self.inputSize)
            return AVERROR_EOF;
        size_t amount = std::min<size_t>(capacity, self.inputSize);
        std::memcpy(target, self.input, amount);
        self.input += amount;
        self.inputSize -= amount;
        return amount;
    }

    bool deliver()
    {
        // The producer only calls this while the worker is idle/flushed/done.
        auto pending = std::move(events);
        events.clear();
        outputBytes = 0;
        for (auto& event : pending) {
            if (auto* init = std::get_if<SummitMP4::InitSegment>(&event)) {
                if (owner.onInitSegment)
                    owner.onInitSegment(std::move(*init));
            } else if (owner.onSample)
                owner.onSample(std::move(std::get<SummitMP4::Sample>(event)));
        }
        return !failed;
    }

    bool append(const uint8_t* bytes, size_t size)
    {
        if (size && !bytes)
            return false;
        std::unique_lock guard(lock);
        if (done || failed)
            return false;
        while (size) {
            size_t amount = std::min<size_t>(size, 65536);
            std::vector<uint8_t> validated;
            std::vector<size_t> boundaries;
            if (!transport.append(bytes, amount, validated, boundaries))
                return false;
            bytes += amount;
            size -= amount;
            size_t position = 0;
            boundaries.push_back(validated.size());
            for (size_t boundary : boundaries) {
                if (boundary > position) {
                    // An ended MediaSource may reopen and append more bytes.
                    eof = flushed = idle = false;
                    input = validated.data() + position;
                    inputSize = boundary - position;
                    ready.notify_all();
                    ready.wait(guard, [&] { return idle || done; });
                    if (!deliver())
                        return false;
                }
                if (boundary < validated.size()) {
                    if (!flushWorker(guard))
                        return false;
                    discontinuityTarget90k = maximumEnd90k;
                    decodeReference90k.reset();
                    for (auto& [index, track] : tracks)
                        track.nextAudioTime.reset();
                }
                position = boundary;
            }
        }
        return true;
    }

    bool finish()
    {
        if (!transport.finish())
            return false;
        std::unique_lock guard(lock);
        if (done || failed)
            return false;
        return flushWorker(guard);
    }

    bool flushWorker(std::unique_lock<std::mutex>& guard)
    {
        eof = true;
        ready.notify_all();
        ready.wait(guard, [&] { return flushed || done; });
        return deliver();
    }

    bool resetTimestampOffset()
    {
        std::lock_guard guard(lock);
        // Called between appends, with the demuxer waiting for input.
        decodeReference90k.reset();
        timestampOffset90k = 0;
        maximumEnd90k.reset();
        discontinuityTarget90k.reset();
        for (auto& sample : discontinuitySamples) {
            auto track = std::find_if(tracks.begin(), tracks.end(), [&](auto& entry) { return entry.second.info.id == sample.trackID; });
            if (track == tracks.end() || !emitSample(std::move(sample), track->second.info.timescale))
                return false;
        }
        discontinuitySamples.clear();
        discontinuityTracks.clear();
        discontinuityBytes = 0;
        for (auto& [index, track] : tracks)
            track.nextAudioTime.reset();
        return deliver();
    }

    bool initialize(AVFormatContext& context)
    {
        if (!context.nb_streams || context.nb_streams > 32)
            return false;
        SummitMP4::InitSegment init;
        for (unsigned index = 0; index < context.nb_streams; ++index) {
            auto& stream = *context.streams[index];
            auto& codec = *stream.codecpar;
            Track track;
            auto& info = track.info;
            info.id = stream.id;
            track.timeBase = stream.time_base;
            if (codec.codec_type != AVMEDIA_TYPE_AUDIO && codec.codec_type != AVMEDIA_TYPE_VIDEO)
                continue;
            if (codec.extradata_size < 0 || codec.extradata_size > 1024 * 1024)
                return false;
            if (codec.extradata_size)
                info.codecConfig.assign(codec.extradata, codec.extradata + codec.extradata_size);
            if (codec.codec_type == AVMEDIA_TYPE_VIDEO) {
                info.kind = SummitMP4::TrackInfo::Kind::Video;
                info.timescale = 90000;
                if (codec.width <= 0 || codec.height <= 0 || codec.width > 16384 || codec.height > 16384)
                    return false;
                info.width = codec.width;
                info.height = codec.height;
                if (codec.codec_id == AV_CODEC_ID_H264) {
                    info.codec = "avc1";
                    if (!makeAVCConfiguration(codec.extradata, codec.extradata_size, info.codecConfig))
                        return false;
                } else if (codec.codec_id == AV_CODEC_ID_HEVC)
                    info.codec = "hvc1";
                else
                    return false;
                auto rate = stream.avg_frame_rate.num ? stream.avg_frame_rate : stream.r_frame_rate;
                auto duration = rescale(1, { rate.den, rate.num }, 90000);
                track.defaultDuration = duration && *duration > 0 && *duration < UINT32_MAX ? *duration : 3000;
            } else {
                info.kind = SummitMP4::TrackInfo::Kind::Audio;
                if (codec.sample_rate < 7350 || codec.sample_rate > 192000 || codec.ch_layout.nb_channels < 1 || codec.ch_layout.nb_channels > 8) {
                    if (lenient)
                        continue; // HLS: play the video of a segment whose audio the probe could not read.
                    return false;
                }
                info.sampleRate = info.timescale = codec.sample_rate;
                info.channels = codec.ch_layout.nb_channels;
                info.packetTimedAudio = true;
                info.seekPreRoll = codec.codec_id == AV_CODEC_ID_MP3 ? 500000000 : 80000000;
                switch (codec.codec_id) {
                case AV_CODEC_ID_AAC: {
                    info.codec = "mp4a";
                    info.objectTypeIndication = 0x40;
                    // HE-AAC (SBR, and v2's parametric stereo) in ADTS: FFmpeg
                    // reports the decoded rate and channels, the ADTS headers
                    // the AAC-LC core's, which the decoder extends itself
                    // (implicit signalling). Profiles 4 and 28 are FFmpeg's
                    // AV_PROFILE_AAC_HE and AV_PROFILE_AAC_HE_V2.
                    if ((codec.profile == 4 || codec.profile == 28) && !(info.sampleRate % 2) && info.sampleRate / 2 >= 7350) {
                        info.sampleRate = info.timescale = info.sampleRate / 2;
                        if (codec.profile == 28 && info.channels == 2)
                            info.channels = 1;
                    }
                    auto* found = std::find(std::begin(audioRates), std::end(audioRates), info.sampleRate);
                    if (found == std::end(audioRates) || info.channels == 7)
                        return false;
                    unsigned rateIndex = found - std::begin(audioRates);
                    unsigned channels = info.channels == 8 ? 7 : info.channels;
                    info.codecConfig = { static_cast<uint8_t>(2 << 3 | rateIndex >> 1), static_cast<uint8_t>((rateIndex & 1) << 7 | channels << 3) };
                    break;
                }
                case AV_CODEC_ID_MP1: info.codec = "mp1"; break;
                case AV_CODEC_ID_MP2: info.codec = "mp2"; break;
                case AV_CODEC_ID_MP3: info.codec = "mp3"; break;
                case AV_CODEC_ID_AC3: info.codec = "ac-3"; break;
                case AV_CODEC_ID_EAC3: info.codec = "ec-3"; break;
                default: return false;
                }
            }
            init.tracks.push_back(info);
            tracks.emplace(index, std::move(track));
        }
        if (init.tracks.empty())
            return false;
        events.emplace_back(std::move(init));
        return true;
    }

    bool sample(AVFormatContext& context, AVPacket& packet)
    {
        auto found = tracks.find(packet.stream_index);
        if (found == tracks.end())
            return true;
        if (packet.size <= 0 || static_cast<size_t>(packet.size) > maxPacketBytes)
            return false;
        if (packet.flags & AV_PKT_FLAG_CORRUPT)
            return false;
        auto& track = found->second;
        auto& info = track.info;
        SummitMP4::Sample sample;
        sample.trackID = info.id;
        sample.isSync = packet.flags & AV_PKT_FLAG_KEY;
        // PTS/DTS are 33-bit clocks. Choose the representation nearest the
        // most recent decode time across tracks; audio and B-frame read-ahead
        // can straddle the rollover without shifting one track by 26 hours.
        constexpr int64_t period = int64_t(1) << 33;
        auto unwrap = [&](int64_t value, int64_t reference) -> std::optional<int64_t> {
            int64_t delta = (value & (period - 1)) - (reference & (period - 1));
            if (delta > period / 2)
                delta -= period;
            else if (delta < -period / 2)
                delta += period;
            __int128 result = static_cast<__int128>(reference) + delta;
            if (result <= INT64_MIN || result >= INT64_MAX)
                return std::nullopt;
            return static_cast<int64_t>(result);
        };
        auto pts90k = rescale(packet.pts, track.timeBase, 90000);
        auto dts90k = rescale(packet.dts, track.timeBase, 90000);
        if (dts90k || pts90k) {
            int64_t rawDecode = dts90k ? *dts90k : *pts90k;
            auto decode = unwrap(rawDecode, decodeReference90k.value_or(rawDecode & (period - 1)));
            if (!decode)
                return false;
            if (dts90k)
                dts90k = decode;
            if (pts90k)
                pts90k = unwrap(*pts90k, *decode);
            decodeReference90k = decodeReference90k ? std::max(*decodeReference90k, *decode) : *decode;
        }
        auto pts = pts90k ? rescale(*pts90k, { 1, 90000 }, info.timescale) : std::nullopt;
        auto dts = dts90k ? rescale(*dts90k, { 1, 90000 }, info.timescale) : std::nullopt;
        auto duration = rescale(packet.duration, track.timeBase, info.timescale);
        sample.data.assign(packet.data, packet.data + packet.size);
        if (info.kind == SummitMP4::TrackInfo::Kind::Audio) {
            int frames = api().av_get_audio_frame_duration2(context.streams[packet.stream_index]->codecpar, packet.size);
            if (info.codec == "mp4a") {
                const auto* bytes = packet.data;
                if (packet.size < 7 || bytes[0] != 0xff || (bytes[1] & 0xf6) != 0xf0 || (bytes[2] >> 6) != 1)
                    return false;
                unsigned index = bytes[2] >> 2 & 15;
                unsigned channels = (bytes[2] & 1) << 2 | bytes[3] >> 6;
                unsigned length = (bytes[3] & 3) << 11 | bytes[4] << 3 | bytes[5] >> 5;
                if (index >= std::size(audioRates) || audioRates[index] != info.sampleRate
                    || (channels == 7 ? 8 : channels) != info.channels || length != static_cast<unsigned>(packet.size))
                    return false;
                frames = 1024 * ((bytes[6] & 3) + 1);
            } else if (info.codec == "ec-3") {
                // E-AC-3 has 1, 2, 3 or 6 blocks; the generic public duration
                // helper returns zero before codec analysis fills frame_size.
                const auto* bytes = packet.data;
                if (packet.size < 7 || bytes[0] != 0x0b || bytes[1] != 0x77 || (bytes[2] >> 6) == 3
                    || (bytes[5] >> 3) < 11 || (bytes[5] >> 3) > 16)
                    return false;
                unsigned size = (((unsigned(bytes[2]) & 7) << 8 | bytes[3]) + 1) * 2;
                unsigned rateCode = bytes[4] >> 6;
                unsigned blockCode = bytes[4] >> 4 & 3;
                static constexpr unsigned rates[] = { 48000, 44100, 32000 };
                static constexpr unsigned blocks[] = { 1, 2, 3, 6 };
                if (size > static_cast<unsigned>(packet.size) || size < 7 || (rateCode == 3 && blockCode == 3))
                    return false;
                unsigned rate = rateCode == 3 ? rates[blockCode] / 2 : rates[rateCode];
                if (rate != info.sampleRate)
                    return false;
                frames = 256 * (rateCode == 3 ? 6 : blocks[blockCode]);
            }
            if (frames <= 0)
                return false;
            // The first analyzed packets can lack duration and PTS. A PES's
            // first timestamp anchors the exact sample clock for its frames.
            if (track.nextAudioTime && (packet.pos < 0 || !pts || (static_cast<__int128>(*pts) - *track.nextAudioTime >= -2 && static_cast<__int128>(*pts) - *track.nextAudioTime <= 2)))
                pts = track.nextAudioTime;
            if (!pts || *pts > INT64_MAX - frames)
                return false;
            sample.presentationTime = sample.decodeTime = *pts;
            sample.duration = frames;
            track.nextAudioTime = *pts + frames;
            sample.isSync = true;
        } else {
            if (!pts || !dts)
                return false;
            sample.presentationTime = *pts;
            sample.decodeTime = *dts;
            sample.duration = duration && *duration > 0 && *duration < UINT32_MAX ? *duration : track.defaultDuration;
            if (info.codec == "avc1" && !lengthPrefixAVC(sample.data))
                return false;
        }
        if (discontinuityTarget90k) {
            if (discontinuitySamples.size() >= 65536 || sample.data.size() > maxOutputBytes - discontinuityBytes)
                return false;
            discontinuityBytes += sample.data.size();
            discontinuityTracks.insert(sample.trackID);
            discontinuitySamples.push_back(std::move(sample));
            return discontinuityTracks.size() != tracks.size() || finishDiscontinuity();
        }
        return emitSample(std::move(sample), info.timescale);
    }

    bool emitSample(SummitMP4::Sample&& sample, uint32_t timescale)
    {
        auto offset = rescale(timestampOffset90k, { 1, 90000 }, timescale);
        if (!offset)
            return false;
        auto adjust = [&](int64_t& value) {
            __int128 result = static_cast<__int128>(value) + *offset;
            if (result <= INT64_MIN || result >= INT64_MAX)
                return false;
            value = static_cast<int64_t>(result);
            return true;
        };
        if (!adjust(sample.presentationTime) || !adjust(sample.decodeTime)
            || sample.presentationTime > INT64_MAX - sample.duration)
            return false;
        auto end = rescale(sample.presentationTime + sample.duration, { 1, static_cast<int>(timescale) }, 90000);
        if (!end)
            return false;
        maximumEnd90k = maximumEnd90k ? std::max(*maximumEnd90k, *end) : *end;
        if (events.size() >= 65536 || sample.data.size() > maxOutputBytes - outputBytes)
            return false;
        outputBytes += sample.data.size();
        events.emplace_back(std::move(sample));
        return true;
    }

    bool finishDiscontinuity()
    {
        if (!discontinuityTarget90k || discontinuitySamples.empty())
            return true;
        auto scale = [&](uint32_t id) {
            auto found = std::find_if(tracks.begin(), tracks.end(), [&](auto& entry) { return entry.second.info.id == id; });
            return found == tracks.end() ? 0 : found->second.info.timescale;
        };
        int64_t first = INT64_MAX;
        for (auto& sample : discontinuitySamples) {
            auto time = rescale(sample.presentationTime, { 1, static_cast<int>(scale(sample.trackID)) }, 90000);
            if (!time)
                return false;
            first = std::min(first, *time);
        }
        __int128 offset = static_cast<__int128>(*discontinuityTarget90k) - first;
        if (offset <= INT64_MIN || offset >= INT64_MAX)
            return false;
        timestampOffset90k = static_cast<int64_t>(offset);
        discontinuityTarget90k.reset();
        for (auto& sample : discontinuitySamples) {
            uint32_t timescale = scale(sample.trackID);
            if (!emitSample(std::move(sample), timescale))
                return false;
        }
        discontinuitySamples.clear();
        discontinuityTracks.clear();
        discontinuityBytes = 0;
        return true;
    }

    bool restoreConfigurations(AVFormatContext& context)
    {
        for (unsigned index = 0; index < context.nb_streams; ++index) {
            auto& stream = *context.streams[index];
            auto& codec = *stream.codecpar;
            auto found = std::find_if(restoredTracks.begin(), restoredTracks.end(), [&](auto& item) {
                return item.second.info.id == static_cast<uint32_t>(stream.id);
            });
            if (found == restoredTracks.end())
                continue;
            auto& info = found->second.info;
            if (info.kind != SummitMP4::TrackInfo::Kind::Video)
                continue; // ADTS/MPEG/AC-3 carry their format in each frame.
            std::vector<uint8_t> extra;
            if (info.codec == "avc1" && codec.codec_id == AV_CODEC_ID_H264) {
                auto& config = info.codecConfig;
                if (config.size() < 7 || config[0] != 1)
                    return false;
                size_t position = 6;
                auto appendNALs = [&](unsigned count) {
                    while (count--) {
                        if (config.size() - position < 2)
                            return false;
                        size_t size = size_t(config[position]) << 8 | config[position + 1];
                        position += 2;
                        if (!size || size > config.size() - position)
                            return false;
                        extra.insert(extra.end(), { 0, 0, 0, 1 });
                        extra.insert(extra.end(), config.begin() + position, config.begin() + position + size);
                        position += size;
                    }
                    return true;
                };
                if (!appendNALs(config[5] & 31) || position >= config.size())
                    return false;
                unsigned pps = config[position++];
                if (!appendNALs(pps))
                    return false;
            } else if (info.codec == "hvc1" && codec.codec_id == AV_CODEC_ID_HEVC)
                extra = info.codecConfig;
            else
                continue;
            auto* bytes = static_cast<uint8_t*>(api().av_malloc(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE));
            if (!bytes)
                return false;
            std::memcpy(bytes, extra.data(), extra.size());
            std::memset(bytes + extra.size(), 0, AV_INPUT_BUFFER_PADDING_SIZE);
            api().av_free(codec.extradata);
            codec.extradata = bytes;
            codec.extradata_size = extra.size();
            codec.width = info.width;
            codec.height = info.height;
        }
        return true;
    }

    void run()
    {
        auto& api = SummitMPEGTS::api();
        AVFormatContext* context = nullptr;
        AVIOContext* io = nullptr;
        AVPacket* packet = nullptr;
        bool ok = api.ready;
        if (ok) {
            context = api.avformat_alloc_context();
            auto* buffer = static_cast<uint8_t*>(api.av_malloc(4096));
            if (buffer)
                io = api.avio_alloc_context(buffer, 4096, 0, this, read, nullptr, nullptr);
            if (!io)
                api.av_free(buffer);
            ok = context && io;
        }
        if (ok) {
            context->pb = io;
            context->flags |= AVFMT_FLAG_CUSTOM_IO;
            // A whole HLS segment is there to probe: some packagers put the
            // first audio well after half a second of video.
            context->probesize = lenient ? 8 * 1024 * 1024 : 256 * 1024;
            context->max_analyze_duration = lenient ? 15000000 : 500000;
            context->fps_probe_size = 0;
            context->max_probe_packets = lenient ? 4096 : 128;
            context->max_index_size = 65536;
            context->max_streams = 32;
            context->correct_ts_overflow = 0;
            AVDictionary* options = nullptr;
            api.av_dict_set(&options, "scan_all_pmts", "1", 0);
            ok = api.avformat_open_input(&context, nullptr, api.av_find_input_format("mpegts"), &options) >= 0;
            api.av_dict_free(&options);
        }
        if (ok)
            ok = restoreConfigurations(*context) && api.avformat_find_stream_info(context, nullptr) >= 0 && initialize(*context);
        if (ok) {
            packet = api.av_packet_alloc();
            ok = packet;
        }
        while (ok) {
            int status = api.av_read_frame(context, packet);
            if (status >= 0) {
                // HLS: a packet the checks refuse is dropped, as players do. A
                // segment cut inside an audio PES ends with a partial frame.
                ok = sample(*context, *packet) || lenient;
                api.av_packet_unref(packet);
                continue;
            }
            std::unique_lock guard(lock);
            if (cancelled)
                break;
            if (status != AVERROR_EOF || !eof) {
                ok = false;
                break;
            }
            if (!finishDiscontinuity()) {
                ok = false;
                break;
            }
            flushed = true;
            ready.notify_all();
            ready.wait(guard, [&] { return !eof || cancelled; });
            if (cancelled)
                break;
            io->eof_reached = 0;
            io->error = 0;
        }
        if (packet)
            api.av_packet_free(&packet);
        if (context)
            api.avformat_close_input(&context);
        if (io) {
            api.av_free(io->buffer);
            api.avio_context_free(&io);
        }
        std::lock_guard guard(lock);
        failed = !ok;
        done = true;
        ready.notify_all();
    }
};

Parser::Parser(Mode mode) : m_mode(mode), m_impl(std::make_unique<Impl>(*this, mode == Mode::HLS)) { }
Parser::~Parser() = default;
bool Parser::available() { return api().ready; }
bool Parser::append(const uint8_t* bytes, size_t size) { return m_impl->append(bytes, size); }
bool Parser::finish() { return m_impl->finish(); }
bool Parser::resetTimestampOffset() { return m_impl->resetTimestampOffset(); }
void Parser::reset()
{
    auto restored = m_impl->restoreState();
    m_impl.reset(); // Cancels blocked reads and joins before replacing state.
    m_impl = std::make_unique<Impl>(*this, m_mode == Mode::HLS, std::move(restored));
}

} // namespace SummitMPEGTS
