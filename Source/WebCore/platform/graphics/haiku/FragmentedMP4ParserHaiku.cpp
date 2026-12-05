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

#include "FragmentedMP4ParserHaiku.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>

namespace SummitMP4 {

namespace {

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }

bool isType(const char* type, const char* expected) { return !std::memcmp(type, expected, 4); }
// saiz/saio aux_info_type: the protection scheme's four-character code.
bool isProtectionScheme(const uint8_t* type)
{
    for (const char* scheme : { "cenc", "cbc1", "cens", "cbcs" }) {
        if (!std::memcmp(type, scheme, 4))
            return true;
    }
    return false;
}

// Calls visit(type, payload, payloadSize) for each complete box in [data, data + size).
// Returns false if a box header is malformed or visit returns false.
template<typename Visitor>
bool forEachBox(const uint8_t* data, size_t size, Visitor&& visit)
{
    size_t at = 0;
    while (at + 8 <= size) {
        uint64_t boxSize = be32(data + at);
        const char* type = reinterpret_cast<const char*>(data + at + 4);
        size_t header = 8;
        if (boxSize == 1) {
            if (at + 16 > size)
                return false;
            boxSize = be64(data + at + 8);
            header = 16;
        } else if (!boxSize)
            boxSize = size - at;
        if (boxSize < header || boxSize > size - at)
            return false;
        if (!visit(type, data + at + header, size_t(boxSize - header)))
            return false;
        at += size_t(boxSize);
    }
    return at == size;
}

bool appendPSSH(const uint8_t* payload, size_t size, std::vector<uint8_t>& result)
{
    if (size < 24 || size > 1024 * 1024 - 8 || result.size() > 1024 * 1024 - size - 8 || payload[0] > 1 || (be32(payload) & 0xffffff)) return false;
    size_t at = 20;
    if (payload[0] == 1) {
        auto count = be32(payload + at);
        at += 4;
        if (count > (size - at) / 16) return false;
        at += size_t(count) * 16;
    }
    if (size - at < 4 || be32(payload + at) != size - at - 4) return false;
    uint32_t boxSize = uint32_t(size + 8);
    for (int shift = 24; shift >= 0; shift -= 8) result.push_back(uint8_t(boxSize >> shift));
    result.insert(result.end(), { 'p', 's', 's', 'h' });
    result.insert(result.end(), payload, payload + size);
    return true;
}

// An IV size of 0 keeps the constant IV already in the sample ('cbcs').
bool readCencAuxiliary(const uint8_t* data, size_t size, uint8_t ivSize, bool subsamples, CencSample& encryption, size_t& consumed)
{
    if ((ivSize != 8 && ivSize != 16 && (ivSize || encryption.iv.empty())) || size < ivSize) return false;
    if (ivSize)
        encryption.iv.assign(data, data + ivSize);
    consumed = ivSize;
    if (!subsamples) return true;
    if (size - consumed < 2) return false;
    uint16_t count = be16(data + consumed);
    consumed += 2;
    if (count > (size - consumed) / 6) return false;
    for (unsigned i = 0; i < count; ++i) {
        encryption.subsamples.push_back({ be16(data + consumed), be32(data + consumed + 2) });
        consumed += 6;
    }
    return true;
}

// ISO 14496-1 descriptor length: up to four bytes, seven bits each.
bool readDescriptorLength(const uint8_t* data, size_t size, size_t& at, size_t& length)
{
    length = 0;
    for (int i = 0; i < 4; ++i) {
        if (at >= size)
            return false;
        uint8_t byte = data[at++];
        length = length << 7 | (byte & 0x7f);
        if (!(byte & 0x80))
            return true;
    }
    return true;
}

void parseElementaryStreamDescriptor(const uint8_t* data, size_t size, TrackInfo& info)
{
    // esds is a full box: version and flags come first.
    if (size < 4)
        return;
    size_t at = 4;
    while (at < size) {
        uint8_t tag = data[at++];
        size_t length;
        if (!readDescriptorLength(data, size, at, length) || at + length > size)
            return;
        size_t end = at + length;
        if (tag == 0x03) {
            // ES_Descriptor: ES_ID, flags, then nested descriptors.
            if (at + 3 > end)
                return;
            uint8_t flags = data[at + 2];
            at += 3;
            if (flags & 0x80)
                at += 2;
            if (flags & 0x40) {
                if (at >= end)
                    return;
                at += 1 + data[at];
            }
            if (flags & 0x20)
                at += 2;
            continue;
        }
        if (tag == 0x04) {
            // DecoderConfigDescriptor, then DecoderSpecificInfo inside it.
            if (at + 13 > end)
                return;
            info.objectTypeIndication = data[at];
            at += 13;
            continue;
        }
        if (tag == 0x05) {
            info.codecConfig.assign(data + at, data + end);
            return;
        }
        at = end;
    }
}

} // namespace

bool Parser::append(const uint8_t* data, size_t size)
{
    if (m_failed)
        return false;
    if (!size) return true;
    if (!data) { m_failed = true; return false; }
    constexpr size_t maximumBuffer = 128 * 1024 * 1024;
    if (size > maximumBuffer - m_buffer.size()) {
        m_failed = true;
        m_buffer.clear();
        m_pendingRuns.clear();
        return false;
    }
    m_buffer.insert(m_buffer.end(), data, data + size);

    size_t at = m_parseOffset;
    uint64_t keepFrom = m_pendingMoofOffset != UINT64_MAX ? m_pendingMoofOffset : m_bufferOffset;
    while (at + 8 <= m_buffer.size()) {
        uint64_t boxSize = be32(m_buffer.data() + at);
        char type[4];
        std::memcpy(type, m_buffer.data() + at + 4, 4);
        size_t header = 8;
        if (boxSize == 1) {
            if (at + 16 > m_buffer.size())
                break;
            boxSize = be64(m_buffer.data() + at + 8);
            header = 16;
        }
        if (boxSize < header || boxSize > maximumBuffer) {
            m_failed = true;
            break;
        }
        if (boxSize > m_buffer.size() - at)
            break; // Wait for the rest of the box.

        uint64_t streamOffset = m_bufferOffset + at;
        if (!parseTopLevelBox(m_buffer.data() + at + header, boxSize - header, type, streamOffset, header)) {
            m_failed = true;
            break;
        }
        at += size_t(boxSize);
        keepFrom = m_pendingMoofOffset != UINT64_MAX ? m_pendingMoofOffset : m_bufferOffset + at;
    }

    if (m_failed) {
        m_buffer.clear();
        m_pendingRuns.clear();
        m_pendingMoofOffset = UINT64_MAX;
        return false;
    }

    // Keep only what a pending moof still refers to and the incomplete box.
    size_t discard = size_t(std::min<uint64_t>(keepFrom - m_bufferOffset, m_buffer.size()));
    if (discard) {
        m_buffer.erase(m_buffer.begin(), m_buffer.begin() + discard);
        m_bufferOffset += discard;
    }
    m_parseOffset = at - discard;
    return true;
}

void Parser::reset()
{
    m_buffer.clear();
    m_bufferOffset = 0;
    m_parseOffset = 0;
    m_failed = false;
    m_pendingRuns.clear();
    m_pendingMoofOffset = UINT64_MAX;
}

uint32_t Parser::timescaleForTrack(uint32_t trackID) const
{
    auto* info = track(trackID);
    return info ? info->timescale : 0;
}

const TrackInfo* Parser::track(uint32_t trackID) const
{
    for (auto& info : m_init.tracks) {
        if (info.id == trackID)
            return &info;
    }
    return nullptr;
}

bool Parser::parseTopLevelBox(const uint8_t* payload, uint64_t size, const char type[4], uint64_t streamOffset, size_t header)
{
    if (isType(type, "moov"))
        return parseMovie(payload, size_t(size));
    if (isType(type, "moof")) {
        m_pendingRuns.clear();
        m_pendingMoofOffset = streamOffset;
        if (!m_haveInit)
            return false;
        return parseMovieFragment(payload, size_t(size), streamOffset);
    }
    if (isType(type, "mdat")) {
        if (m_pendingMoofOffset == UINT64_MAX)
            return true; // Data nobody pointed at.
        bool ok = emitSamples(streamOffset + header, streamOffset + header + size);
        m_pendingRuns.clear();
        m_pendingMoofOffset = UINT64_MAX;
        return ok;
    }
    // ftyp, styp, sidx, emsg, free, skip, prft, uuid: nothing to play.
    return true;
}

bool Parser::parseMovie(const uint8_t* data, size_t size)
{
    InitSegment init;
    std::map<uint32_t, TrackInfo> defaults;
    uint64_t fragmentDuration = 0;
    bool ok = forEachBox(data, size, [&](const char* type, const uint8_t* payload, size_t length) {
        if (isType(type, "pssh"))
            return appendPSSH(payload, length, init.protectionSystemHeaders);
        if (isType(type, "mvhd")) {
            if (length < 4)
                return false;
            if (payload[0] == 1) {
                if (length < 32)
                    return false;
                init.movieTimescale = be32(payload + 20);
                init.duration = be64(payload + 24);
            } else {
                if (length < 20)
                    return false;
                init.movieTimescale = be32(payload + 12);
                init.duration = be32(payload + 16);
                if (init.duration == UINT32_MAX)
                    init.duration = 0;
            }
            return true;
        }
        if (isType(type, "trak")) {
            TrackInfo info;
            if (!parseTrack(payload, length, info))
                return false;
            if (info.id)
                init.tracks.push_back(std::move(info));
            return true;
        }
        if (isType(type, "mvex")) {
            return forEachBox(payload, length, [&](const char* childType, const uint8_t* child, size_t childLength) {
                if (isType(childType, "trex") && childLength >= 24) {
                    TrackInfo& info = defaults[be32(child + 4)];
                    info.defaultSampleDescriptionIndex = be32(child + 8);
                    info.defaultSampleDuration = be32(child + 12);
                    info.defaultSampleSize = be32(child + 16);
                    info.defaultSampleFlags = be32(child + 20);
                } else if (isType(childType, "mehd") && childLength >= 8)
                    fragmentDuration = child[0] == 1 && childLength >= 12 ? be64(child + 4) : be32(child + 4);
                return true;
            });
        }
        return true;
    });
    if (!ok)
        return false;
    for (auto& info : init.tracks) {
        auto found = defaults.find(info.id);
        if (found == defaults.end())
            continue;
        info.defaultSampleDescriptionIndex = found->second.defaultSampleDescriptionIndex;
        info.defaultSampleDuration = found->second.defaultSampleDuration;
        info.defaultSampleSize = found->second.defaultSampleSize;
        info.defaultSampleFlags = found->second.defaultSampleFlags;
    }
    if (!init.duration)
        init.duration = fragmentDuration;

    m_init = init;
    m_haveInit = true;
    if (onInitSegment)
        onInitSegment(std::move(init));
    return true;
}

bool Parser::parseTrack(const uint8_t* data, size_t size, TrackInfo& info)
{
    return forEachBox(data, size, [&](const char* type, const uint8_t* payload, size_t length) {
        if (isType(type, "tkhd")) {
            if (!length || payload[0] > 1) return false;
            size_t idOffset = payload[0] == 1 ? 20 : 12;
            if (length < idOffset + 4)
                return false;
            info.id = be32(payload + idOffset);
            return true;
        }
        if (!isType(type, "mdia"))
            return true;
        return forEachBox(payload, length, [&](const char* mediaType, const uint8_t* media, size_t mediaLength) {
            if (isType(mediaType, "mdhd")) {
                if (!mediaLength || media[0] > 1) return false;
                size_t scaleOffset = media[0] == 1 ? 20 : 12;
                if (mediaLength < scaleOffset + 4)
                    return false;
                info.timescale = be32(media + scaleOffset);
            } else if (isType(mediaType, "hdlr")) {
                if (mediaLength < 12)
                    return false;
                const char* handler = reinterpret_cast<const char*>(media + 8);
                if (isType(handler, "vide"))
                    info.kind = TrackInfo::Kind::Video;
                else if (isType(handler, "soun"))
                    info.kind = TrackInfo::Kind::Audio;
            } else if (isType(mediaType, "minf")) {
                return forEachBox(media, mediaLength, [&](const char* infoType, const uint8_t* mediaInfo, size_t infoLength) {
                    if (!isType(infoType, "stbl"))
                        return true;
                    return forEachBox(mediaInfo, infoLength, [&](const char* tableType, const uint8_t* table, size_t tableLength) {
                        if (isType(tableType, "stsd"))
                            return parseSampleDescription(table, tableLength, info);
                        return true;
                    });
                });
            }
            return true;
        });
    });
}

bool Parser::parseSampleDescription(const uint8_t* data, size_t size, TrackInfo& info)
{
    // Full box header, entry count, then the sample entries. Several entries
    // are accepted only as protected and clear descriptions of one stream
    // (a clear lead), never as a codec change within the track.
    if (size < 16)
        return false;
    uint32_t count = be32(data + 4);
    if (!count || count > 8)
        return false;
    size_t at = 8;
    std::optional<TrackInfo> first;
    std::optional<TrackInfo> protection;
    uint32_t clear = 0;
    for (uint32_t index = 0; index < count; ++index) {
        if (size - at < 8)
            return false;
        size_t entrySize = be32(data + at);
        if (entrySize < 8 || entrySize > size - at)
            return false;
        TrackInfo entry;
        entry.kind = info.kind;
        if (!parseSampleEntry(data + at, entrySize, entry))
            return false;
        at += entrySize;
        if (!first)
            first = entry;
        else if (entry.codec != first->codec || entry.codecConfig != first->codecConfig || entry.width != first->width
            || entry.height != first->height || entry.channels != first->channels || entry.sampleRate != first->sampleRate
            || entry.objectTypeIndication != first->objectTypeIndication)
            return false;
        if (!entry.encrypted) {
            clear |= 1u << index;
            continue;
        }
        if (protection && (protection->scheme != entry.scheme || protection->defaultIVSize != entry.defaultIVSize
            || protection->defaultKeyID != entry.defaultKeyID || protection->cryptByteBlock != entry.cryptByteBlock
            || protection->skipByteBlock != entry.skipByteBlock || protection->constantIV != entry.constantIV))
            return false;
        protection = entry;
    }
    auto id = info.id;
    auto timescale = info.timescale;
    info = protection ? *protection : *first;
    info.id = id;
    info.timescale = timescale;
    info.clearDescriptions = clear;
    info.descriptionCount = count;
    return true;
}

bool Parser::parseSampleEntry(const uint8_t* entry, size_t entrySize, TrackInfo& info)
{
    info.codec.assign(reinterpret_cast<const char*>(entry + 4), 4);
    const uint8_t* payload = entry + 8;
    size_t length = entrySize - 8;

    bool protectedEntry = info.codec == "encv" || info.codec == "enca";
    if (protectedEntry && (info.kind == TrackInfo::Kind::Video ? info.codec != "encv" : info.codec != "enca")) return false;
    bool haveProtection = false;
    bool valid = true;
    if (info.kind == TrackInfo::Kind::Video) {
        if (length < 78)
            return false;
        info.width = be16(payload + 24);
        info.height = be16(payload + 26);
        valid = forEachBox(payload + 78, length - 78, [&](const char* type, const uint8_t* child, size_t childLength) {
            if (isType(type, "sinf")) {
                if (haveProtection || !protectedEntry) return false;
                haveProtection = true;
                return parseProtection(child, childLength, info);
            }
            if (isType(type, "avcC") || isType(type, "hvcC") || isType(type, "vpcC") || isType(type, "av1C"))
                info.codecConfig.assign(child, child + childLength);
            return true;
        });
    }
    if (info.kind == TrackInfo::Kind::Audio) {
        if (length < 28)
            return false;
        uint16_t version = be16(payload + 8);
        info.channels = be16(payload + 16);
        info.sampleRate = be32(payload + 24) >> 16;
        size_t childrenAt = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
        if (childrenAt > length)
            return false;
        valid = forEachBox(payload + childrenAt, length - childrenAt, [&](const char* type, const uint8_t* child, size_t childLength) {
            if (isType(type, "sinf")) {
                if (haveProtection || !protectedEntry) return false;
                haveProtection = true;
                return parseProtection(child, childLength, info);
            }
            if (isType(type, "esds"))
                parseElementaryStreamDescriptor(child, childLength, info);
            else if (isType(type, "dOps"))
                info.codecConfig.assign(child, child + childLength);
            return true;
        });
    }
    return valid && protectedEntry == haveProtection;
}

bool Parser::parseProtection(const uint8_t* data, size_t size, TrackInfo& info)
{
    bool haveFormat = false, haveScheme = false, haveTenc = false;
    bool valid = forEachBox(data, size, [&](const char* type, const uint8_t* child, size_t length) {
        if (isType(type, "frma")) {
            if (haveFormat || length != 4) return false;
            haveFormat = true;
            info.codec.assign(reinterpret_cast<const char*>(child), 4);
            if (info.kind == TrackInfo::Kind::Video)
                return info.codec == "avc1" || info.codec == "avc3" || info.codec == "hvc1" || info.codec == "hev1" || info.codec == "vp09" || info.codec == "av01";
            return info.codec == "mp4a" || info.codec == "Opus";
        }
        if (isType(type, "schm")) {
            if (haveScheme || length < 12 || be32(child) || be32(child + 8) != 0x10000) return false;
            if (!std::memcmp(child + 4, "cenc", 4))
                info.scheme = CencScheme::CENC;
            else if (!std::memcmp(child + 4, "cbc1", 4))
                info.scheme = CencScheme::CBC1;
            else if (!std::memcmp(child + 4, "cens", 4))
                info.scheme = CencScheme::CENS;
            else if (!std::memcmp(child + 4, "cbcs", 4))
                info.scheme = CencScheme::CBCS;
            else
                return false;
            haveScheme = true;
        }
        if (isType(type, "schi")) {
            return forEachBox(child, length, [&](const char* type, const uint8_t* tenc, size_t length) {
                if (!isType(type, "tenc")) return true;
                // Version 1 adds the pattern (crypt:skip blocks) in byte 5.
                // An IV size of 0 means a constant IV follows the key ID.
                if (haveTenc || length < 24 || tenc[0] > 1 || (be32(tenc) & 0xffffff) || tenc[4] || (!tenc[0] && tenc[5]) || tenc[6] != 1
                    || (tenc[7] && tenc[7] != 8 && tenc[7] != 16))
                    return false;
                size_t expected = 24;
                if (!tenc[7]) {
                    if (length < 25 || (tenc[24] != 8 && tenc[24] != 16)) return false;
                    expected = 25 + tenc[24];
                    info.constantIV.assign(tenc + 25, tenc + std::min(length, expected));
                }
                if (length != expected) return false;
                haveTenc = true;
                info.encrypted = true;
                info.defaultIVSize = tenc[7];
                info.cryptByteBlock = tenc[5] >> 4;
                info.skipByteBlock = tenc[5] & 0xf;
                std::copy(tenc + 8, tenc + 24, info.defaultKeyID.begin());
                return true;
            });
        }
        return true;
    });
    if (!valid || !haveFormat || !haveScheme || !haveTenc)
        return false;
    // Patterns belong to 'cens' and 'cbcs'; a constant IV to 'cbcs'; CBC
    // needs whole 16-byte IVs ISO/IEC 23001-7 10.2-10.4.
    bool pattern = info.scheme == CencScheme::CENS || info.scheme == CencScheme::CBCS;
    if (!pattern && (info.cryptByteBlock || info.skipByteBlock))
        return false;
    if (pattern && !info.cryptByteBlock && info.skipByteBlock)
        return false;
    if (!info.defaultIVSize && info.scheme != CencScheme::CBCS)
        return false;
    if (info.scheme == CencScheme::CBC1 && info.defaultIVSize != 16)
        return false;
    return true;
}

bool Parser::parseMovieFragment(const uint8_t* data, size_t size, uint64_t moofOffset)
{
    return forEachBox(data, size, [&](const char* type, const uint8_t* payload, size_t length) {
        if (isType(type, "traf"))
            return parseTrackFragment(payload, length, moofOffset);
        if (isType(type, "pssh")) {
            std::vector<uint8_t> headers;
            if (!appendPSSH(payload, length, headers)) return false;
            if (onProtectionSystemHeaders) onProtectionSystemHeaders(std::move(headers));
        }
        return true;
    });
}

bool Parser::parseTrackFragment(const uint8_t* data, size_t size, uint64_t moofOffset)
{
    uint32_t trackID = 0;
    uint64_t base = moofOffset;
    uint32_t defaultDuration = 0, defaultSize = 0, defaultFlags = 0, descriptionIndex = 1;
    bool haveDefaults = false;
    std::optional<uint64_t> baseDecodeTime;
    const TrackInfo* info = nullptr;
    uint64_t nextDataOffset = 0;
    bool firstRun = true;
    uint64_t decodeTime = 0;
    size_t firstRunIndex = m_pendingRuns.size();
    size_t totalSamples = 0;
    for (const auto& run : m_pendingRuns) totalSamples += run.entries.size();

    bool ok = forEachBox(data, size, [&](const char* type, const uint8_t* payload, size_t length) {
        if (isType(type, "tfhd")) {
            if (length < 8 || payload[0])
                return false;
            uint32_t flags = be32(payload) & 0xffffff;
            trackID = be32(payload + 4);
            info = track(trackID);
            if (!info)
                return true;
            defaultDuration = info->defaultSampleDuration;
            defaultSize = info->defaultSampleSize;
            defaultFlags = info->defaultSampleFlags;
            descriptionIndex = info->defaultSampleDescriptionIndex;
            size_t at = 8;
            auto need = [&](size_t bytes) { return at + bytes <= length; };
            if (flags & 0x1) {
                if (!need(8))
                    return false;
                base = be64(payload + at);
                at += 8;
            }
            if (flags & 0x2) {
                if (!need(4)) return false;
                descriptionIndex = be32(payload + at);
                at += 4;
            }
            if (!descriptionIndex || descriptionIndex > info->descriptionCount) return false;
            if (flags & 0x8) {
                if (!need(4))
                    return false;
                defaultDuration = be32(payload + at);
                at += 4;
            }
            if (flags & 0x10) {
                if (!need(4))
                    return false;
                defaultSize = be32(payload + at);
                at += 4;
            }
            if (flags & 0x20) {
                if (!need(4))
                    return false;
                defaultFlags = be32(payload + at);
                at += 4;
            }
            if (at != length) return false;
            haveDefaults = true;
            return true;
        }
        if (!info)
            return true;
        if (isType(type, "tfdt")) {
            if (length < 8 || payload[0] > 1 || length != (payload[0] ? 12u : 8u)) return false;
            baseDecodeTime = payload[0] ? be64(payload + 4) : be32(payload + 4);
            return true;
        }
        if (!isType(type, "trun"))
            return true;
        if (!haveDefaults || length < 8)
            return false;

        uint8_t version = payload[0];
        if (version > 1) return false;
        uint32_t flags = be32(payload) & 0xffffff;
        uint32_t count = be32(payload + 4);
        if (count > 200000 - totalSamples) return false;
        totalSamples += count;
        size_t at = 8;
        uint64_t dataOffset = firstRun ? base : nextDataOffset;
        if (flags & 0x1) {
            if (at + 4 > length)
                return false;
            int64_t offset = int32_t(be32(payload + at));
            if ((offset < 0 && uint64_t(-offset) > base) || (offset >= 0 && uint64_t(offset) > UINT64_MAX - base)) return false;
            dataOffset = offset < 0 ? base - uint64_t(-offset) : base + uint64_t(offset);
            at += 4;
        }
        std::optional<uint32_t> firstSampleFlags;
        if (flags & 0x4) {
            if (at + 4 > length)
                return false;
            firstSampleFlags = be32(payload + at);
            at += 4;
        }
        size_t perSample = ((flags & 0x100) ? 4 : 0) + ((flags & 0x200) ? 4 : 0) + ((flags & 0x400) ? 4 : 0) + ((flags & 0x800) ? 4 : 0);
        if (perSample && count > (length - at) / perSample)
            return false;

        if (firstRun)
            decodeTime = baseDecodeTime.value_or(0);
        Run run;
        run.trackID = trackID;
        run.baseDecodeTime = decodeTime;
        run.entries.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            Run::Entry entry;
            entry.duration = defaultDuration;
            entry.size = defaultSize;
            uint32_t sampleFlags = i == 0 && firstSampleFlags ? *firstSampleFlags : defaultFlags;
            if (flags & 0x100) {
                entry.duration = be32(payload + at);
                at += 4;
            }
            if (flags & 0x200) {
                entry.size = be32(payload + at);
                at += 4;
            }
            if (flags & 0x400) {
                sampleFlags = be32(payload + at);
                at += 4;
            }
            if (flags & 0x800) {
                uint32_t value = be32(payload + at);
                entry.compositionOffset = version ? int64_t(int32_t(value)) : int64_t(value);
                at += 4;
            }
            if (entry.size > 64 * 1024 * 1024 || entry.size > UINT64_MAX - dataOffset) return false;
            entry.offset = dataOffset;
            dataOffset += entry.size;
            entry.isSync = info->kind == TrackInfo::Kind::Audio || !((sampleFlags >> 16) & 1);
            run.entries.push_back(entry);
        }
        nextDataOffset = dataOffset;
        firstRun = false;
        for (auto& entry : run.entries) {
            if (decodeTime > INT64_MAX || entry.duration > uint64_t(INT64_MAX) - decodeTime) return false;
            decodeTime += entry.duration;
        }
        m_pendingRuns.push_back(std::move(run));
        return true;
    });
    if (ok && info) {
        const uint8_t* senc = nullptr;
        size_t sencSize = 0;
        std::vector<uint8_t> auxiliarySizes;
        std::optional<uint64_t> auxiliaryOffset;
        bool haveSizes = false;
        // 'seig' sample groups: per-sample key IDs, IV sizes, patterns and
        // clear samples (key rotation). Only the fragment's own descriptions
        // (indexes above 0x10000) are supported.
        struct Group {
            bool isProtected { true };
            uint8_t ivSize { 0 };
            CencSample encryption;
        };
        std::vector<Group> groups;
        std::vector<std::pair<uint32_t, uint32_t>> groupRuns;
        bool haveGroups = false, haveGroupRuns = false;
        ok = forEachBox(data, size, [&](const char* type, const uint8_t* payload, size_t length) {
            if (isType(type, "sgpd") && length >= 8 && !std::memcmp(payload + 4, "seig", 4)) {
                if (haveGroups || payload[0] < 1 || payload[0] > 2) return false;
                haveGroups = true;
                size_t at = 8;
                uint32_t defaultLength = 0;
                if (length < at + 4) return false;
                defaultLength = be32(payload + at);
                at += 4;
                if (payload[0] >= 2) at += 4; // default_sample_description_index
                if (length < at + 4) return false;
                uint32_t count = be32(payload + at);
                at += 4;
                if (count > 1024) return false;
                for (uint32_t i = 0; i < count; ++i) {
                    uint32_t entryLength = defaultLength;
                    if (!entryLength) {
                        if (length - at < 4) return false;
                        entryLength = be32(payload + at);
                        at += 4;
                    }
                    if (entryLength < 20 || entryLength > length - at) return false;
                    const uint8_t* entry = payload + at;
                    Group group;
                    group.encryption = defaultEncryption(*info);
                    group.encryption.iv.clear();
                    group.encryption.cryptByteBlock = entry[1] >> 4;
                    group.encryption.skipByteBlock = entry[1] & 0xf;
                    group.isProtected = entry[2];
                    group.ivSize = entry[3];
                    std::copy(entry + 4, entry + 20, group.encryption.keyID.begin());
                    size_t expected = 20;
                    if (entry[2] > 1 || (group.ivSize && group.ivSize != 8 && group.ivSize != 16)) return false;
                    if (group.isProtected && !group.ivSize) {
                        if (entryLength < 21 || (entry[20] != 8 && entry[20] != 16)) return false;
                        expected = 21 + entry[20];
                        if (entryLength < expected) return false;
                        group.encryption.iv.assign(entry + 21, entry + expected);
                    }
                    if (entryLength != expected) return false;
                    bool pattern = info->scheme == CencScheme::CENS || info->scheme == CencScheme::CBCS;
                    if (!pattern && (group.encryption.cryptByteBlock || group.encryption.skipByteBlock)) return false;
                    if (group.isProtected && !group.ivSize && info->scheme != CencScheme::CBCS) return false;
                    groups.push_back(std::move(group));
                    at += entryLength;
                }
                return at == length;
            }
            if (isType(type, "sbgp") && length >= 8 && !std::memcmp(payload + 4, "seig", 4)) {
                if (haveGroupRuns || payload[0] > 1) return false;
                haveGroupRuns = true;
                size_t at = payload[0] ? 12 : 8;
                if (length < at + 4) return false;
                uint32_t count = be32(payload + at);
                at += 4;
                if (count > (length - at) / 8 || length - at != size_t(count) * 8) return false;
                for (uint32_t i = 0; i < count; ++i, at += 8)
                    groupRuns.emplace_back(be32(payload + at), be32(payload + at + 4));
                return true;
            }
            if (isType(type, "senc")) {
                if (senc || length < 8 || payload[0] || (be32(payload) & ~2u)) return false;
                senc = payload;
                sencSize = length;
            } else if (isType(type, "saiz")) {
                if (haveSizes || length < 9 || payload[0] || (be32(payload) & ~1u)) return false;
                haveSizes = true;
                size_t at = 4;
                if (be32(payload) & 1) {
                    if (length < 17 || !isProtectionScheme(payload + at) || be32(payload + at + 4)) return false;
                    at += 8;
                }
                uint8_t defaultSize = payload[at++];
                uint32_t count = be32(payload + at);
                at += 4;
                if (count > 200000) return false;
                if ((!defaultSize && length - at != count) || (defaultSize && length != at)) return false;
                auxiliarySizes.resize(count, defaultSize);
                if (!defaultSize) std::copy(payload + at, payload + length, auxiliarySizes.begin());
            } else if (isType(type, "saio")) {
                if (auxiliaryOffset || length < 12 || payload[0] > 1 || (be32(payload) & 0xfffffe)) return false;
                size_t at = 4;
                if (be32(payload) & 1) {
                    if (length < 20 || !isProtectionScheme(payload + at) || be32(payload + at + 4)) return false;
                    at += 8;
                }
                if (be32(payload + at) != 1 || length != at + (payload[0] ? 12u : 8u)) return false;
                at += 4;
                uint64_t offset = payload[0] ? be64(payload + at) : be32(payload + at);
                if (offset > UINT64_MAX - base) return false;
                auxiliaryOffset = base + offset;
            }
            return true;
        });
        bool encryptedFragment = info->encrypted && !(info->clearDescriptions & (1u << (descriptionIndex - 1)));
        if (ok && encryptedFragment) {
            size_t count = 0;
            for (size_t i = firstRunIndex; i < m_pendingRuns.size(); ++i) count += m_pendingRuns[i].entries.size();
            ok = count <= 200000 && (!senc || be32(senc + 4) == count)
                && (haveSizes == bool(auxiliaryOffset)) && (!haveSizes || auxiliarySizes.size() == count)
                && (senc || haveSizes || !info->defaultIVSize || haveGroups);
            if (haveGroupRuns != haveGroups) ok = false;
            size_t at = 8, index = 0, groupRun = 0;
            uint32_t groupRunLeft = groupRuns.empty() ? 0 : groupRuns[0].first;
            uint64_t aux = auxiliaryOffset.value_or(0);
            for (size_t i = firstRunIndex; ok && i < m_pendingRuns.size(); ++i) {
                for (auto& entry : m_pendingRuns[i].entries) {
                    // The sample's description: the track default, or its
                    // 'seig' group (0 means the default).
                    while (groupRun < groupRuns.size() && !groupRunLeft && ++groupRun < groupRuns.size())
                        groupRunLeft = groupRuns[groupRun].first;
                    uint32_t group = 0;
                    if (groupRun < groupRuns.size()) {
                        group = groupRuns[groupRun].second;
                        --groupRunLeft;
                    }
                    const Group* override = nullptr;
                    if (group) {
                        if (group <= 0x10000 || group - 0x10000 > groups.size()) { ok = false; break; }
                        override = &groups[group - 0x10001];
                    }
                    bool sampleProtected = !override || override->isProtected;
                    uint8_t ivSize = override ? override->ivSize : info->defaultIVSize;
                    CencSample encryption = override ? override->encryption : defaultEncryption(*info);
                    if (!sampleProtected) encryption.iv = { 0 }; // Lets an empty senc entry parse; discarded.
                    if (senc) {
                        size_t consumed = 0;
                        if (at > sencSize || !readCencAuxiliary(senc + at, sencSize - at, ivSize, be32(senc) & 2, encryption, consumed)
                            || (sampleProtected && !validCencSample(encryption, entry.size))) { ok = false; break; }
                        uint64_t absolute = m_bufferOffset + size_t(senc + at - m_buffer.data());
                        if (haveSizes && (auxiliarySizes[index] != consumed || aux != absolute)) { ok = false; break; }
                        at += consumed;
                    } else if (haveSizes) {
                        if (auxiliarySizes[index] < ivSize) { ok = false; break; }
                        if (sampleProtected) {
                            entry.auxiliaryOffset = aux;
                            entry.auxiliarySize = auxiliarySizes[index];
                        }
                    } else if (sampleProtected && (ivSize || !validCencSample(encryption, entry.size))) {
                        ok = false; break; // Neither IVs nor a constant IV.
                    }
                    entry.ivSize = ivSize;
                    if (sampleProtected)
                        entry.encryption = std::move(encryption);
                    if (haveSizes) {
                        if (auxiliarySizes[index] > UINT64_MAX - aux) { ok = false; break; }
                        aux += auxiliarySizes[index];
                    }
                    ++index;
                }
            }
            if (senc && at != sencSize) ok = false;
        } else if (ok && (senc || haveSizes || auxiliaryOffset || haveGroups || haveGroupRuns))
            ok = false; // Never treat signaled encrypted samples as clear.
    }
    if (!ok)
        m_pendingRuns.resize(firstRunIndex);
    return ok;
}

bool Parser::emitSamples(uint64_t mdatOffset, uint64_t mdatEnd)
{
    uint64_t bufferEnd = m_bufferOffset + m_buffer.size();
    for (auto& run : m_pendingRuns) {
        int64_t decodeTime = int64_t(run.baseDecodeTime);
        for (auto& entry : run.entries) {
            if (entry.offset < m_bufferOffset || entry.offset > bufferEnd || entry.size > bufferEnd - entry.offset
                || entry.offset < mdatOffset || entry.offset > mdatEnd || entry.size > mdatEnd - entry.offset)
                return false;
            if (entry.auxiliarySize) {
                uint64_t aux = entry.auxiliaryOffset;
                if (!entry.encryption || aux < m_bufferOffset || aux > bufferEnd || entry.auxiliarySize > bufferEnd - aux)
                    return false;
                size_t consumed = 0;
                auto* info = track(run.trackID);
                if (!info || !readCencAuxiliary(m_buffer.data() + (aux - m_bufferOffset), entry.auxiliarySize, entry.ivSize,
                        entry.auxiliarySize > entry.ivSize, *entry.encryption, consumed)
                    || consumed != entry.auxiliarySize || !validCencSample(*entry.encryption, entry.size))
                    return false;
            }
            Sample sample;
            sample.trackID = run.trackID;
            sample.decodeTime = decodeTime;
            if (entry.compositionOffset > 0 && decodeTime > INT64_MAX - entry.compositionOffset) return false;
            sample.presentationTime = decodeTime + entry.compositionOffset;
            sample.duration = entry.duration;
            sample.isSync = entry.isSync;
            const uint8_t* bytes = m_buffer.data() + (entry.offset - m_bufferOffset);
            sample.data.assign(bytes, bytes + entry.size);
            sample.encryption = entry.encryption;
            decodeTime += entry.duration;
            if (onSample)
                onSample(std::move(sample));
        }
    }
    return true;
}

} // namespace SummitMP4
