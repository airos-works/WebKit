/*
 * Copyright (C) 2026 Haiku, Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "MediaDecoderSelectionHaiku.h"

#include "MediaTrackSeekHaiku.h"
#include <FindDirectory.h>
#include <MediaFormats.h>
#include <Path.h>
#include <interface/Screen.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <image.h>
#include <mutex>
#include <private/media/DecoderPlugin.h>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <wtf/Threading.h>

#if CPU(ARM64)
#include <arm_neon.h>
#endif

namespace WebCore {

namespace {

// Reads the bits of a NAL unit's payload, with its emulation prevention bytes
// (00 00 03) already removed.
class BitReader {
public:
    explicit BitReader(std::vector<uint8_t>&& bytes)
        : m_bytes(std::move(bytes))
    {
    }

    bool failed() const { return m_failed; }

    unsigned bit()
    {
        if (m_position >= m_bytes.size() * 8) {
            m_failed = true;
            return 0;
        }
        unsigned value = (m_bytes[m_position / 8] >> (7 - m_position % 8)) & 1;
        ++m_position;
        return value;
    }

    unsigned bits(unsigned count)
    {
        unsigned value = 0;
        while (count--)
            value = (value << 1) | bit();
        return value;
    }

    // Exp-Golomb, ue(v).
    unsigned unsignedGolomb()
    {
        unsigned zeros = 0;
        while (!bit()) {
            if (m_failed || ++zeros > 31) {
                m_failed = true;
                return 0;
            }
        }
        return (1u << zeros) - 1 + bits(zeros);
    }

    int signedGolomb()
    {
        unsigned value = unsignedGolomb();
        return value & 1 ? static_cast<int>((value + 1) / 2) : -static_cast<int>(value / 2);
    }

private:
    std::vector<uint8_t> m_bytes;
    size_t m_position { 0 };
    bool m_failed { false };
};

bool skipScalingList(BitReader& reader, unsigned size)
{
    int lastScale = 8;
    int nextScale = 8;
    for (unsigned i = 0; i < size && !reader.failed(); ++i) {
        if (nextScale) {
            int delta = reader.signedGolomb();
            // delta_scale is se(v), constrained to [-128, 127]. Check it
            // before addition: a malformed Golomb value can reach INT_MAX.
            if (delta < -128 || delta > 127)
                return false;
            nextScale = (lastScale + delta + 256) % 256;
        }
        lastScale = nextScale ? nextScale : lastScale;
    }
    return !reader.failed();
}

// Section 7.3.2.1.1 of ITU-T H.264, as far as frame_mbs_only_flag.
std::optional<H264SequenceInfoHaiku> sequenceInfoFromSPS(std::span<const uint8_t> nal)
{
    if (nal.size() < 4 || (nal[0] & 0x1f) != 7)
        return std::nullopt;
    std::vector<uint8_t> payload;
    payload.reserve(nal.size());
    unsigned zeros = 0;
    for (size_t i = 1; i < nal.size(); ++i) {
        if (zeros >= 2 && nal[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = nal[i] ? 0 : zeros + 1;
        payload.push_back(nal[i]);
    }
    BitReader reader(std::move(payload));
    H264SequenceInfoHaiku info;
    info.profile = reader.bits(8);
    reader.bits(16); // constraint flags, level
    reader.unsignedGolomb(); // seq_parameter_set_id
    static constexpr unsigned highProfiles[] = { 100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135 };
    if (std::find(std::begin(highProfiles), std::end(highProfiles), info.profile) != std::end(highProfiles)) {
        info.chromaFormat = reader.unsignedGolomb();
        if (info.chromaFormat == 3)
            reader.bit(); // separate_colour_plane_flag
        info.bitDepthLuma = 8 + reader.unsignedGolomb();
        info.bitDepthChroma = 8 + reader.unsignedGolomb();
        reader.bit(); // qpprime_y_zero_transform_bypass_flag
        if (reader.bit()) { // seq_scaling_matrix_present_flag
            for (unsigned i = 0; i < (info.chromaFormat == 3 ? 12u : 8u); ++i) {
                if (reader.bit() && !skipScalingList(reader, i < 6 ? 16 : 64))
                    return std::nullopt;
            }
        }
    }
    reader.unsignedGolomb(); // log2_max_frame_num_minus4
    unsigned pictureOrderCountType = reader.unsignedGolomb();
    if (!pictureOrderCountType)
        reader.unsignedGolomb(); // log2_max_pic_order_cnt_lsb_minus4
    else if (pictureOrderCountType == 1) {
        reader.bit(); // delta_pic_order_always_zero_flag
        reader.signedGolomb(); // offset_for_non_ref_pic
        reader.signedGolomb(); // offset_for_top_to_bottom_field
        unsigned cycle = reader.unsignedGolomb();
        if (cycle > 255)
            return std::nullopt;
        for (unsigned i = 0; i < cycle; ++i)
            reader.signedGolomb();
    }
    info.maxReferenceFrames = reader.unsignedGolomb();
    reader.bit(); // gaps_in_frame_num_value_allowed_flag
    reader.unsignedGolomb(); // pic_width_in_mbs_minus1
    reader.unsignedGolomb(); // pic_height_in_map_units_minus1
    info.frameMbsOnly = reader.bit();
    if (reader.failed())
        return std::nullopt;
    return info;
}

unsigned hardwareDecoderReferenceLimit()
{
    // 17 pictures: the references, the one being decoded and one waiting to
    // be shown. Measured on the X399: 15 reference frames play all 300
    // pictures of a clip, 16 play 22.
    static const unsigned limit = [] {
        if (const char* value = std::getenv("SUMMIT_NVDEC_MAX_REFERENCES")) {
            char* end = nullptr;
            unsigned long parsed = std::strtoul(value, &end, 10);
            if (end != value && !*end && parsed <= 32)
                return static_cast<unsigned>(parsed);
        }
        return 15u;
    }();
    return limit;
}

std::mutex s_softwareDecoderLock;
std::optional<media_codec_info> s_softwareDecoder;

// The ffmpeg add-on's codec numbers (AV_CODEC_ID_*), which name the formats
// of the media kit's 'ffmp' family.
constexpr uint32 ffmpegCodecH264 = 27;
constexpr uint32 ffmpegCodecHEVC = 173;
constexpr uint32 ffmpegCodecVP9 = 167;
constexpr uint32 ffmpegCodecAV1 = 226;

// A decoder add-on loaded by name, and what it is known to decode.
struct NamedDecoderAddOn {
    const char* leafName;
    uint32 codec;
    unsigned maxWidth;
    unsigned maxHeight;
    unsigned maxArea;
    bool nativeRGB;
    unsigned decoderIndex;
    bool recoversAfterDeviceReset;
    // A device the add-on needs; where it is missing the add-on is not
    // loaded (the arm64 packages carry every board's add-ons).
    const char* device;
    // Its decoders can be kept across seeks (AddOnVideoDecoderHaiku::
    // keptAcrossSeeks()).
    bool keptAcrossSeeks;
    // Its pictures can be had as NV12 (for the compositor) or B_RGB32 (the
    // add-on converts them itself), as the caller prefers.
    bool nv12OrRGB { false };
    BPrivate::media::DecoderPlugin* plugin { nullptr };
    // Whether it gives ten-bit pictures as eight-bit NV12 when asked to.
    // amduvd before it decoded VP9 and AV1 copied their 16-bit samples into
    // an NV12 buffer half as large; such an add-on is asked for RGB for
    // HEVC Main 10 (see namedAddOnFor()).
    bool tenBitNV12 { true };
    std::atomic<bool> broken { false };
    std::atomic<unsigned> closing { 0 };
    // Eight-bit VP9 only (profile 0): NVDEC on the GTX 1070's GP104, which
    // refuses ten-bit streams. One whose codec configuration or codec string
    // says profile 2 goes to software from the start.
    bool vp9EightBitOnly { false };
    // Its pictures come only as planes: NV12 or I420, and ten-bit ones only
    // as P010 (rpi_hevc). See AddOnVideoDecoderHaiku::create().
    bool planesOnly { false };
};

// rpi_mmal of air/OS: the VideoCore firmware's decoder of the Raspberry Pi,
// eight-bit 4:2:0 progressive H.264 up to 1920x1088 (either way round).
// sunxi_cedar: the video engine of the Allwinner A733 (Radxa Cubie A7S), its
// decoder 1 (the engine alone: Summit falls back to software itself). The
// media kit would pick it too, but the Raspberry Pi's add-on, installed on
// every arm64 board and named first, failed each stream there before that.
// It hands out B_RGB32, converted on the processor (NEON, 0.3 of an A55 for
// 720p60): on the Cubie's GPU, three texture reads a pixel cost more than
// that conversion and the larger upload together (a 720p frame drawn from
// I420 planes took 37 ms of the GPU, from RGB 24; the compositor fell from
// 40 frames a second to 25). SUMMIT_CEDAR_PLANES=1 sends planes instead.
static bool cedarPlanesRequested()
{
    const char* value = std::getenv("SUMMIT_CEDAR_PLANES");
    return value && !std::strcmp(value, "1");
}

NamedDecoderAddOn s_namedAddOns[] = {
    // amduvd validates the complete SPS/PPS and the device before accepting
    // the stream. RGB conversion there honours per-picture VUI range/matrix.
#if CPU(X86_64)
    // Its pictures come as NV12 for the compositor (air/OS's VA-API add-on
    // from jmgasper/haiku@b8f1a18638) or as RGB it converts itself; see
    // amdNV12Wanted().
    { "amduvd", ffmpegCodecH264, 4096, 4096, 4096 * 4096, false, 0, true, nullptr, false, true },
    { "amduvd", ffmpegCodecHEVC, 4096, 4096, 4096 * 4096, false, 1, true, nullptr, false, true },
    // VP9 profiles 0 and 2 (decoder 2) and AV1 Main (decoder 3), YouTube's
    // codecs, where the GPU decodes them (VCN 1 and later VP9, VCN 3 and
    // later AV1: the Framework 13's Radeon 760M both, the WX 5100's UVD 6
    // neither); the add-on fails the stream elsewhere and it goes to
    // software. An add-on from before them has no decoders 2 and 3, and
    // these entries stay unused (namedAddOnFor()). On the 760M a 2160p60
    // VP9 stream took 0.26 of a core this way, 1.46 in libavcodec.
    { "amduvd", ffmpegCodecVP9, 4096, 4096, 4096 * 4096, false, 2, true, nullptr, false, true },
    { "amduvd", ffmpegCodecAV1, 4096, 4096, 4096 * 4096, false, 3, true, nullptr, false, true },
    // NVDEC (GeForce cards with nvidia_rm) decodes H.265 Main and Main 10,
    // but offers only H.264 to the media kit (a stream it refused would have
    // no other decoder), so the media kit's choice for HEVC is libavcodec.
    // It is loaded by name for H.265, as airTime does; H.264 stays with the
    // media kit's choice, which is NVDEC. Ten-bit pictures come as their top
    // eight bits.
    { "nvdec", ffmpegCodecHEVC, 8192, 8192, 8192 * 8192, false, 0, false, "/dev/nvidiactl", false, true },
    // VP9 profile 0 (decoder 2, air/OS with airos-works/haiku#48): up to
    // 4096x2304 on Pascal, YouTube's codec for 1080p60 and everything above.
    // The GP104 (GTX 1070, 1080) has no ten-bit VP9; the add-on refuses such
    // a stream at its first frame and it goes to software. On the X399's
    // GTX 1070 a 2160p60 frame takes the engine 7.9 ms. An add-on from before
    // VP9 makes a decoder for any index; see namedAddOnFor().
    { "nvdec", ffmpegCodecVP9, 4096, 2304, 4096 * 2304, false, 2, false, "/dev/nvidiactl", false, true },
#endif
#if CPU(ARM64)
    // Each of its decoders allocates its pictures as physically contiguous
    // memory below 4 GB, which hours of uptime fragment: kept across seeks,
    // YouTube's page asks for one set instead of two (it seeks just after
    // it starts) and keeps the engine where a new set would no longer fit.
    { "sunxi_cedar", ffmpegCodecH264, 4096, 4096, 4096 * 2304, !cedarPlanesRequested(), 1, false, "/dev/misc/sunxi_ve", true },
    // VP9 profiles 0 and 2 (air/OS from 8bf4a07850): YouTube's only codec
    // for 1440p and 2160p. A 2160p60 picture takes the engine 10 ms.
    { "sunxi_cedar", ffmpegCodecVP9, 4096, 4096, 4096 * 2304, !cedarPlanesRequested(), 1, false, "/dev/misc/sunxi_ve", true },
#endif
    { "rpi_mmal", ffmpegCodecH264, 1920, 1920, 1920 * 1088, false, 0, false, nullptr, false },
#if CPU(ARM64)
    // rpi_hevc of air/OS (from jmgasper/haiku@de6fa6c39e): H.265 Main and
    // Main 10 on the Raspberry Pi 4's own HEVC block, up to 4096x2304 here
    // (the block's 4Kp60). Like rpi_mmal it registers no format, so the media
    // kit's choice for HEVC is libavcodec, which on the Pi's A72s plays 1080p
    // at a few pictures a second. The block writes its column ("SAND")
    // layout and the add-on converts that on the processor: NV12 is the
    // cheapest of its outputs (the chroma pairs are copied as they are),
    // which the compositor takes as two planes; I420 where RGB is wanted (the
    // conversion to RGB here is vectorised for I420); ten-bit pictures come
    // only as P010, narrowed here to NV12.
    { "rpi_hevc", ffmpegCodecHEVC, 4096, 4096, 4096 * 2304, false, 0, false, "/dev/misc/rpi_hevc", false },
#endif
};

// What dynamic_cast<void*> does, which the engine (built without RTTI) cannot:
// the start of the object a polymorphic subobject belongs to, from the offset
// to top in its virtual table (Itanium C++ ABI). A decoder add-on's plugin
// class derives from DecoderPlugin first, so that is where it starts; the
// offset of DecoderPlugin's virtual base, MediaPlugin, confirms it.
BPrivate::media::DecoderPlugin* decoderPluginOf(BPrivate::media::MediaPlugin* plugin)
{
    if (!plugin)
        return nullptr;
    auto* table = *reinterpret_cast<const ptrdiff_t* const*>(plugin);
    auto* start = reinterpret_cast<char*>(plugin) + table[-2];
    auto* startTable = *reinterpret_cast<const ptrdiff_t* const*>(start);
    if (start + startTable[-3] != reinterpret_cast<char*>(plugin))
        return nullptr;
    return reinterpret_cast<BPrivate::media::DecoderPlugin*>(start);
}

// The firmware's decoder service can stop answering for good: when the
// firmware's memory runs out, or after a picture could not be handed over
// (the VCHIQ driver needs about 3 MB of contiguous memory below 1 GB for a
// 1080p picture, which a full system may not have). Every request then waits
// 5 s. Once a decoder timed out, or took that long to close, the add-on is
// not used again until the system restarts: in this process at once, in the
// others through a marker that names this boot.
std::string brokenMarker(const NamedDecoderAddOn& addOn)
{
    return std::string("/tmp/Summit hardware video failed ") + addOn.leafName;
}

long long bootTimeSeconds()
{
    return static_cast<long long>(real_time_clock()) - system_time() / 1000000;
}

bool addOnMarkedBroken(NamedDecoderAddOn& addOn)
{
    if (addOn.broken || addOn.closing)
        return true;
    // The AMD kernel keeps lost files permanently unusable, but accepts new
    // decoders once automatic recovery finishes. An old boot-wide marker
    // must not suppress those fresh clients. Creation remains bounded and
    // fails back to software while the device is unavailable.
    if (addOn.recoversAfterDeviceReset)
        return false;
    FILE* marker = std::fopen(brokenMarker(addOn).c_str(), "r");
    if (!marker)
        return false;
    long long boot = 0;
    bool thisBoot = std::fscanf(marker, "%lld", &boot) == 1 && std::llabs(boot - bootTimeSeconds()) <= 5;
    std::fclose(marker);
    if (thisBoot) {
        addOn.broken = true;
        std::fprintf(stderr, "Summit media: %s failed earlier; this backend is disabled until the system restarts\n", addOn.leafName);
    }
    return thisBoot;
}

void markAddOnBroken(NamedDecoderAddOn& addOn, const char* reason)
{
    if (addOn.recoversAfterDeviceReset) {
        std::fprintf(stderr, "Summit media: %s: %s; retiring this decoder, fresh sessions may use the recovered device\n", addOn.leafName, reason);
        return;
    }
    if (addOn.broken.exchange(true))
        return;
    std::fprintf(stderr, "Summit media: %s: %s; this backend is disabled until the system restarts\n", addOn.leafName, reason);
    if (FILE* marker = std::fopen(brokenMarker(addOn).c_str(), "w")) {
        std::fprintf(marker, "%lld\n", bootTimeSeconds());
        std::fclose(marker);
    }
}

class NoChunks final : public BPrivate::media::ChunkProvider {
public:
    status_t GetNextChunk(const void**, size_t* size, media_header*) final
    {
        *size = 0;
        return B_LAST_BUFFER_ERROR;
    }
};

// Closes a decoder that failed on a thread of its own: closing waits for the
// firmware, which may not answer.
void closeFailedDecoder(NamedDecoderAddOn& addOn, std::unique_ptr<BPrivate::media::Decoder>&& decoder)
{
    if (!decoder)
        return;
    decoder->SetChunkProvider(new NoChunks);
    ++addOn.closing;
    Thread::create("Summit decoder close"_s, [&addOn, decoder = WTF::move(decoder)]() mutable {
        bigtime_t started = system_time();
        decoder = nullptr;
        if (system_time() - started > 4000000)
            markAddOnBroken(addOn, "the hardware video decoder took seconds to close");
        --addOn.closing;
    })->detach();
}

bool hardwareVideoAllowed()
{
    static const bool allowed = [] {
        const char* value = std::getenv("SUMMIT_HARDWARE_VIDEO");
        return !value || std::strcmp(value, "0");
    }();
    return allowed;
}

// The add-on that decodes `codec`, loaded the first time one is asked for.
// The first add-on directory that has one wins, as in the media kit.
NamedDecoderAddOn* namedAddOnFor(uint32 codec)
{
    static std::once_flag once;
    std::call_once(once, [] {
        if (!hardwareVideoAllowed())
            return;
        char** found = nullptr;
        size_t foundCount = 0;
        if (find_paths(B_FIND_PATH_ADD_ONS_DIRECTORY, "media/plugins", &found, &foundCount) != B_OK)
            return;
        // SUMMIT_HARDWARE_VIDEO_ADDONS=DIR is looked in first: for trying a
        // new add-on in one copy of Summit before installing it.
        std::vector<const char*> paths;
        if (const char* directory = std::getenv("SUMMIT_HARDWARE_VIDEO_ADDONS"); directory && *directory)
            paths.push_back(directory);
        paths.insert(paths.end(), found, found + foundCount);
        const size_t count = paths.size();
        for (auto& addOn : s_namedAddOns) {
            if (addOn.device && access(addOn.device, F_OK))
                continue;
            for (size_t i = 0; i < count && !addOn.plugin; ++i) {
                // air/OS names the Cubie A7S's add-on 00_sunxi_cedar (from
                // 55b22d0a76) so that the media kit tries it before FFmpeg.
                BPath path(paths[i], addOn.leafName);
                struct stat info;
                if (path.InitCheck() == B_OK && stat(path.Path(), &info))
                    path.SetTo(paths[i], (std::string("00_") + addOn.leafName).c_str());
                if (path.InitCheck() != B_OK || stat(path.Path(), &info) || !S_ISREG(info.st_mode))
                    continue;
                image_id image = load_add_on(path.Path());
                if (image < 0)
                    continue;
                BPrivate::media::MediaPlugin* (*instantiate)() = nullptr;
                if (get_image_symbol(image, "instantiate_plugin", B_SYMBOL_TYPE_TEXT, reinterpret_cast<void**>(&instantiate)) != B_OK || !instantiate) {
                    unload_add_on(image);
                    continue;
                }
                auto* plugin = instantiate();
                addOn.plugin = decoderPluginOf(plugin);
                if (!addOn.plugin) {
                    std::fprintf(stderr, "Summit media: %s is not a decoder add-on\n", path.Path());
                    delete plugin;
                    unload_add_on(image);
                    break;
                }
                // An add-on older than a codec it is listed for here has no
                // decoder for it (amduvd before VP9 and AV1).
                auto hasDecoder = [&](unsigned index) {
                    auto* decoder = addOn.plugin->NewDecoder(index);
                    delete decoder;
                    return !!decoder;
                };
                // The NVDEC add-on before VP9 made a decoder for every index
                // (and refused VP9 in Setup()); the one with VP9 knows three.
                bool olderNVDEC = !std::strcmp(addOn.leafName, "nvdec") && addOn.codec == ffmpegCodecVP9
                    && hasDecoder(7);
                if (!hasDecoder(addOn.decoderIndex) || olderNVDEC) {
                    addOn.plugin = nullptr;
                    delete plugin;
                    unload_add_on(image);
                    break;
                }
                if (!std::strcmp(addOn.leafName, "amduvd"))
                    addOn.tenBitNV12 = hasDecoder(3);
                if (!std::strcmp(addOn.leafName, "nvdec"))
                    addOn.vp9EightBitOnly = true;
                if (!std::strcmp(addOn.leafName, "rpi_hevc"))
                    addOn.planesOnly = true;
            }
        }
        free(found);
    });
    for (auto& addOn : s_namedAddOns) {
        if (addOn.plugin && addOn.codec == codec && !addOnMarkedBroken(addOn))
            return &addOn;
    }
    return nullptr;
}

std::optional<uint32> ffmpegCodecOf(const media_format& format)
{
    media_format_description description;
    BMediaFormats formats;
    if (formats.InitCheck() != B_OK || formats.GetCodeFor(format, B_MISC_FORMAT_FAMILY, &description) != B_OK
        || description.u.misc.file_format != 'ffmp')
        return std::nullopt;
    return description.u.misc.codec;
}

// The VP9 profile its codec configuration names: an MP4 vpcC box (VP codec
// ISO media file format binding 2.2: version 1, flags, profile) or WebM's
// CodecPrivate (feature ID 1, length 1, profile, ...), which usually is
// absent (nullopt).
std::optional<unsigned> vp9ProfileOf(std::span<const uint8_t> codecConfig)
{
    if (codecConfig.size() >= 8 && codecConfig[0] == 1 && !codecConfig[1] && !codecConfig[2] && !codecConfig[3])
        return codecConfig[4];
    for (size_t i = 0; i + 2 < codecConfig.size(); i += 2 + codecConfig[i + 1]) {
        if (codecConfig[i] == 1 && codecConfig[i + 1] == 1)
            return codecConfig[i + 2];
    }
    return std::nullopt;
}

// The add-on for this stream, if one is installed and the stream is of the
// kind it decodes (progressive 4:2:0 H.264 or HEVC within its size).
// Without `configKnown` the stream's codec configuration is not checked.
NamedDecoderAddOn* namedAddOnForStream(const media_format& encoded, std::span<const uint8_t> codecConfig, bool configKnown = true)
{
    if (encoded.type != B_MEDIA_ENCODED_VIDEO)
        return nullptr;
    auto codec = ffmpegCodecOf(encoded);
    if (!codec)
        return nullptr;
    auto* addOn = namedAddOnFor(*codec);
    if (!addOn)
        return nullptr;
    const auto& display = encoded.u.encoded_video.output.display;
    if (!display.line_width || !display.line_count || display.line_width > addOn->maxWidth
        || display.line_count > addOn->maxHeight || display.line_width * display.line_count > addOn->maxArea)
        return nullptr;
#if CPU(X86_64)
    // Each VA-API picture is read back through a buffer the driver allocates
    // for it, and those allocations take a lock of the whole process: the
    // six 640x360 videos of getartcraft.com took 9 to 23 ms each per picture
    // (one 1080p video 4) and held up everything else that touched new memory,
    // tile painting most (tiles of 100-270 ms, a scrolled page stalled for
    // seconds). Small pictures cost less to decode in software, which took
    // the page from 1.1 cores to 0.4. SUMMIT_HARDWARE_VIDEO_MIN_PIXELS=N
    // (0 for every size).
    static const unsigned minimumArea = [] {
        const char* value = std::getenv("SUMMIT_HARDWARE_VIDEO_MIN_PIXELS");
        return value && *value ? static_cast<unsigned>(std::strtoul(value, nullptr, 10)) : 1280u * 720u;
    }();
    if (!std::strcmp(addOn->leafName, "amduvd") && display.line_width * display.line_count < minimumArea)
        return nullptr;
#endif
    if (!configKnown)
        return addOn;
    if (*codec == ffmpegCodecH264) {
        auto info = h264SequenceInfo(codecConfig);
        if (!info || info->chromaFormat != 1 || info->bitDepthLuma != 8 || info->bitDepthChroma != 8 || !info->frameMbsOnly
            || (info->profile != 66 && info->profile != 77 && info->profile != 100) || info->maxReferenceFrames > 16)
            return nullptr;
    } else if (*codec == ffmpegCodecHEVC) {
        // hvcC describes Main/Main 10, 4:2:0 and matching 8/10-bit planes.
        // The addon still validates all SPS/PPS syntax and device limits.
        if (codecConfig.size() < 23 || codecConfig[0] != 1 || (codecConfig[1] >> 6)
            || (codecConfig[16] & 3) != 1 || (codecConfig[17] & 7) != (codecConfig[18] & 7))
            return nullptr;
        unsigned profile = codecConfig[1] & 31;
        unsigned depthMinus8 = codecConfig[17] & 7;
        if ((profile != 1 && profile != 2) || (depthMinus8 != 0 && depthMinus8 != 2)
            || (profile == 1 && depthMinus8))
            return nullptr;
    } else if (*codec == ffmpegCodecVP9) {
        // Profiles 0 and 2 (4:2:0, 8 and 10 bits), where the record says.
        auto profile = vp9ProfileOf(codecConfig);
        if (profile && *profile != 0 && (*profile != 2 || addOn->vp9EightBitOnly))
            return nullptr;
    } else if (*codec == ffmpegCodecAV1) {
        // av1C (AV1 ISOBMFF binding 2.3; WebM's CodecPrivate is the same):
        // Main profile, 8 or 10 bits.
        if (codecConfig.size() >= 3 && (codecConfig[0] != 0x81 || (codecConfig[1] >> 5) || (codecConfig[2] & 0x20)))
            return nullptr;
    }
    return addOn;
}

// Whether the stream's pictures have more than eight bits, as far as its
// codec configuration says.
bool tenBitStream(const media_format& encoded, std::span<const uint8_t> codecConfig)
{
    auto codec = ffmpegCodecOf(encoded);
    if (!codec)
        return false;
    if (*codec == ffmpegCodecHEVC)
        return codecConfig.size() >= 23 && (codecConfig[17] & 7);
    if (*codec == ffmpegCodecAV1)
        return codecConfig.size() >= 3 && (codecConfig[2] & 0x40);
    if (*codec == ffmpegCodecVP9)
        return vp9ProfileOf(codecConfig).value_or(0) >= 2;
    return false;
}

// AMD's pictures as NV12 for the compositor: SUMMIT_AMD_NV12=0 asks the
// add-on for RGB instead (as before 30 October). Converting to RGB there is
// one thread's work: 2160p60 VP9 came at 61 pictures a second, NV12 at 137.
bool amdNV12Wanted()
{
    static const bool wanted = [] {
        const char* value = std::getenv("SUMMIT_AMD_NV12");
        return !value || std::strcmp(value, "0");
    }();
    return wanted;
}

// Not among Haiku's colour spaces: three planes, luma and then Cb and Cr with
// half the rows of half the length (the Raspberry Pi add-on's).
constexpr color_space colorSpaceI420 = static_cast<color_space>(0x49343230); // 'I420'
// NV12 with sixteen-bit samples, the value in their upper ten bits (rpi_hevc's
// ten-bit pictures).
constexpr color_space colorSpaceP010 = static_cast<color_space>(0x50303130); // 'P010'

// P010 rows (`sourceRowBytes` apart) to NV12 rows of `layout`: the top eight
// bits of each sample. The luma rows and then the rows of Cb and Cr pairs
// follow one another in both.
void narrowP010ToNV12(const uint8_t* source, size_t sourceRowBytes, uint8_t* target, const AddOnVideoDecoderHaiku::I420Layout& layout)
{
    const unsigned rows = layout.height + (layout.height + 1) / 2;
    const unsigned samples = (layout.width + 1) & ~1u;
    for (unsigned row = 0; row < rows; ++row) {
        auto* from = reinterpret_cast<const uint16_t*>(source + row * sourceRowBytes);
        uint8_t* to = target + row * layout.lumaRowBytes;
        unsigned x = 0;
#if CPU(ARM64)
        for (; x + 16 <= samples; x += 16)
            vst1q_u8(to + x, vcombine_u8(vshrn_n_u16(vld1q_u16(from + x), 8), vshrn_n_u16(vld1q_u16(from + x + 8), 8)));
#endif
        for (; x < samples; ++x)
            to[x] = from[x] >> 8;
    }
}

// Limited-range YCbCr to RGB in sixths of 64 (Q6): BT.709 for pictures of
// 720 lines and more, BT.601 below, which is what streams that say nothing
// else mean in practice.
struct YCbCrToRGB {
    int16_t y;
    int16_t crToR;
    int16_t cbToG;
    int16_t crToG;
    int16_t cbToB;
};
constexpr YCbCrToRGB bt601 { 75, 102, 25, 52, 129 };
constexpr YCbCrToRGB bt709 { 75, 115, 14, 34, 135 };

inline uint8_t clampQ6(int value)
{
    value = (value + 32) >> 6;
    return value < 0 ? 0 : value > 255 ? 255 : value;
}

void convertRowI420(const uint8_t* luma, const uint8_t* cb, const uint8_t* cr, uint8_t* bgra, unsigned width, const YCbCrToRGB& matrix)
{
    unsigned x = 0;
#if CPU(ARM64)
    // Sixteen pixels a step: the luma term and the chroma terms in 16 bits,
    // added with saturation (only results above 255 saturate, and those are
    // clamped to it anyway), then shifted and narrowed with rounding. The
    // pixels are interleaved with zips and stored as four vectors: built in
    // a uint8x16x4_t for st4, GCC 13 sends the channels through the stack.
    const uint8x8_t chromaZero = vdup_n_u8(128);
    const uint8x16_t lumaZero = vdupq_n_u8(16);
    const uint8x16_t alpha = vdupq_n_u8(255);
    for (; x + 16 <= width; x += 16) {
        uint8x16_t y = vld1q_u8(luma + x);
        int16x8_t u = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(cb + x / 2), chromaZero));
        int16x8_t v = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(cr + x / 2), chromaZero));
        int16x8_t r = vmulq_n_s16(v, matrix.crToR);
        int16x8_t g = vmlaq_n_s16(vmulq_n_s16(u, matrix.cbToG), v, matrix.crToG);
        int16x8_t b = vmulq_n_s16(u, matrix.cbToB);
        int16x8_t yLow = vmulq_n_s16(vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(y), vget_low_u8(lumaZero))), matrix.y);
        int16x8_t yHigh = vmulq_n_s16(vreinterpretq_s16_u16(vsubl_high_u8(y, lumaZero)), matrix.y);
        uint8x16_t blue = vcombine_u8(vqrshrun_n_s16(vqaddq_s16(yLow, vzip1q_s16(b, b)), 6), vqrshrun_n_s16(vqaddq_s16(yHigh, vzip2q_s16(b, b)), 6));
        uint8x16_t green = vcombine_u8(vqrshrun_n_s16(vqsubq_s16(yLow, vzip1q_s16(g, g)), 6), vqrshrun_n_s16(vqsubq_s16(yHigh, vzip2q_s16(g, g)), 6));
        uint8x16_t red = vcombine_u8(vqrshrun_n_s16(vqaddq_s16(yLow, vzip1q_s16(r, r)), 6), vqrshrun_n_s16(vqaddq_s16(yHigh, vzip2q_s16(r, r)), 6));
        uint16x8_t blueGreenLow = vreinterpretq_u16_u8(vzip1q_u8(blue, green));
        uint16x8_t blueGreenHigh = vreinterpretq_u16_u8(vzip2q_u8(blue, green));
        uint16x8_t redAlphaLow = vreinterpretq_u16_u8(vzip1q_u8(red, alpha));
        uint16x8_t redAlphaHigh = vreinterpretq_u16_u8(vzip2q_u8(red, alpha));
        uint8_t* out = bgra + x * 4;
        vst1q_u8(out, vreinterpretq_u8_u16(vzip1q_u16(blueGreenLow, redAlphaLow)));
        vst1q_u8(out + 16, vreinterpretq_u8_u16(vzip2q_u16(blueGreenLow, redAlphaLow)));
        vst1q_u8(out + 32, vreinterpretq_u8_u16(vzip1q_u16(blueGreenHigh, redAlphaHigh)));
        vst1q_u8(out + 48, vreinterpretq_u8_u16(vzip2q_u16(blueGreenHigh, redAlphaHigh)));
    }
#endif
    for (; x < width; ++x) {
        int y = (luma[x] - 16) * matrix.y;
        int u = cb[x / 2] - 128;
        int v = cr[x / 2] - 128;
        bgra[x * 4] = clampQ6(y + matrix.cbToB * u);
        bgra[x * 4 + 1] = clampQ6(y - matrix.cbToG * u - matrix.crToG * v);
        bgra[x * 4 + 2] = clampQ6(y + matrix.crToR * v);
        bgra[x * 4 + 3] = 255;
    }
}

// The same from NV12: Cb and Cr in pairs, for an even width. libyuv's
// NV12ToARGBMatrix is faster, but gave saturated BT.709 blues 9 to 12
// levels darker than NVDEC's own conversion and the compositor's shader;
// this takes about 3.4 ms a 1080p picture, only for what paints a video
// itself (a canvas, WebGL, a video not composited).
void convertRowNV12(const uint8_t* luma, const uint8_t* pairs, uint8_t* bgra, unsigned width, const YCbCrToRGB& matrix)
{
    for (unsigned x = 0; x + 1 < width; x += 2) {
        int u = pairs[x] - 128;
        int v = pairs[x + 1] - 128;
        int r = matrix.crToR * v;
        int g = matrix.cbToG * u + matrix.crToG * v;
        int b = matrix.cbToB * u;
        for (unsigned i = 0; i < 2; ++i) {
            int y = (luma[x + i] - 16) * matrix.y;
            uint8_t* out = bgra + (x + i) * 4;
            out[0] = clampQ6(y + b);
            out[1] = clampQ6(y - g);
            out[2] = clampQ6(y + r);
            out[3] = 255;
        }
    }
}

} // namespace

std::optional<H264SequenceInfoHaiku> h264SequenceInfo(std::span<const uint8_t> avcC)
{
    if (avcC.size() < 8 || avcC[0] != 1)
        return std::nullopt;
    unsigned sequenceParameterSets = avcC[5] & 0x1f;
    if (!sequenceParameterSets)
        return std::nullopt;
    size_t length = (size_t(avcC[6]) << 8) | avcC[7];
    if (8 + length > avcC.size())
        return std::nullopt;
    return sequenceInfoFromSPS(avcC.subspan(8, length));
}

std::optional<unsigned> h264MaxReferenceFrames(std::span<const uint8_t> avcC)
{
    auto info = h264SequenceInfo(avcC);
    return info ? std::optional { info->maxReferenceFrames } : std::nullopt;
}

std::optional<media_format> encodedVideoFormatHaiku(StringView codec, unsigned width, unsigned height)
{
    uint32 ffmpegCodec = codec.startsWith("avc1"_s) || codec.startsWith("avc3"_s) ? ffmpegCodecH264
        : codec.startsWith("hvc1"_s) || codec.startsWith("hev1"_s) ? ffmpegCodecHEVC
        : codec.startsWith("vp09"_s) ? ffmpegCodecVP9 : codec.startsWith("av01"_s) ? ffmpegCodecAV1 : 0;
    if (!ffmpegCodec)
        return std::nullopt;
    media_format format;
    media_format_description description;
    description.family = B_MISC_FORMAT_FAMILY;
    description.u.misc.file_format = 'ffmp';
    description.u.misc.codec = ffmpegCodec;
    BMediaFormats formats;
    if (formats.InitCheck() != B_OK || formats.GetFormatFor(description, &format) != B_OK)
        return std::nullopt;
    format.type = B_MEDIA_ENCODED_VIDEO;
    format.u.encoded_video.output.display.line_width = width;
    format.u.encoded_video.output.display.line_count = height;
    format.u.encoded_video.output.field_rate = 30;
    format.u.encoded_video.output.pixel_width_aspect = 1;
    format.u.encoded_video.output.pixel_height_aspect = 1;
    return format;
}

// Whether a named add-on would take this codec at this size, without its
// codec configuration (media capabilities' powerEfficient). A size the
// caller does not give is taken as 1080p.
bool namedHardwareVideoDecoderHaiku(StringView codec, unsigned width, unsigned height)
{
    auto format = encodedVideoFormatHaiku(codec, width ? width : 1920, height ? height : 1080);
    auto* addOn = format ? namedAddOnForStream(*format, { }, false) : nullptr;
    // "vp09.PP.LL.DD": an add-on of eight-bit VP9 is not one for other
    // profiles (YouTube's HDR streams are vp09.02).
    if (addOn && addOn->vp9EightBitOnly && codec.startsWith("vp09."_s) && codec.length() >= 7
        && codec.substring(5, 2) != "00"_s)
        return false;
    return !!addOn;
}

// A hardware decoder for VP9: a named add-on that lists VP9 among its formats
// (a sunxi_cedar from before VP9 does not).
bool hardwareVP9DecoderHaiku()
{
    static const bool available = [] {
        auto* addOn = namedAddOnFor(ffmpegCodecVP9);
        media_format* formats = nullptr;
        size_t count = 0;
        if (!addOn || addOn->plugin->GetSupportedFormats(&formats, &count) != B_OK)
            return false;
        for (size_t i = 0; i < count; ++i) {
            if (ffmpegCodecOf(formats[i]) == ffmpegCodecVP9)
                return true;
        }
        return false;
    }();
    return available;
}

// Pictures at least twice as wide and high as the screen (in its pixels)
// are asked for at half size. A decoder that can (sunxi_cedar) makes them
// so in the pass that copies them anyway: a quarter of the samples to
// convert, copy and scale. Packed at full size, YouTube's 2160p60 VP9 kept
// the Cubie A7S's eight cores busy and still fell behind, dropping nearly
// every picture. Others give the full size, which is used as it comes.
// SUMMIT_VIDEO_HALF=0 never asks, =1 asks for every size that allows it.
bool halfSizeVideoHaiku(unsigned width, unsigned height)
{
    if (!width || !height || width % 4 || height % 4)
        return false;
    static const int mode = [] {
        const char* value = std::getenv("SUMMIT_VIDEO_HALF");
        return value && *value ? std::atoi(value) : -1;
    }();
    if (mode >= 0)
        return mode;
    BScreen screen(B_MAIN_SCREEN_ID);
    if (!screen.IsValid())
        return false;
    using DeviceScaleFunction = float (*)(BScreen*);
    static const auto deviceScale = reinterpret_cast<DeviceScaleFunction>(
        dlsym(RTLD_DEFAULT, "_ZN7BScreen11DeviceScaleEv"));
    float scale = deviceScale ? deviceScale(&screen) : 1;
    BRect frame = screen.Frame();
    return width >= 2 * (frame.Width() + 1) * scale && height >= 2 * (frame.Height() + 1) * scale;
}

bool hardwareDecoderCannotDecodeHaiku(const media_codec_info& decoder, std::span<const uint8_t> avcC)
{
    if (std::strcmp(decoder.short_name, "nvdec h264"))
        return false;
    auto references = h264MaxReferenceFrames(avcC);
    return references && *references > hardwareDecoderReferenceLimit();
}

bool videoPlanesWantedHaiku()
{
    static const bool wanted = [] {
        const char* value = std::getenv("SUMMIT_VIDEO_PLANES");
        return !value || std::strcmp(value, "0");
    }();
    return wanted;
}

bool nv12PlanesWantedHaiku()
{
    static const bool wanted = [] {
        const char* value = std::getenv("SUMMIT_NVDEC_NV12");
        if (value && !std::strcmp(value, "0"))
            return false;
        // Converting here would cost more than the add-on's own conversion.
        value = std::getenv("SUMMIT_VIDEO_PLANES");
        return !value || std::strcmp(value, "0");
    }();
    return wanted;
}

bool nvdecNV12WantedHaiku(const media_codec_info& decoder)
{
    return nv12PlanesWantedHaiku() && !std::strncmp(decoder.short_name, "nvdec", 5);
}

std::optional<AddOnVideoDecoderHaiku::I420Layout> nv12LayoutHaiku(const media_format& format)
{
    if (format.type != B_MEDIA_RAW_VIDEO)
        return std::nullopt;
    const auto& display = format.u.raw_video.display;
    // Pairs of Cb and Cr cover two columns: an odd width would need a
    // chroma row longer than the luma's.
    if (display.format != colorSpaceNV12Haiku || !display.line_width || !display.line_count || (display.line_width & 1)
        || display.line_width > 8192 || display.line_count > 8192 || display.bytes_per_row < display.line_width
        || display.bytes_per_row > 8192 || display.pixel_offset || display.line_offset)
        return std::nullopt;
    AddOnVideoDecoderHaiku::I420Layout layout;
    layout.width = display.line_width;
    layout.height = display.line_count;
    layout.lumaRowBytes = display.bytes_per_row;
    layout.nv12 = true;
    return layout;
}

status_t setSoftwareDecoderHaiku(BMediaDecoder& decoder, const media_format& format, const void* info, size_t infoSize, media_codec_info* chosen)
{
    auto accepts = [&](const media_codec_info& candidate) {
        media_format input = format;
        if (decoder.SetTo(&candidate) != B_OK || decoder.SetInputFormat(&input, info, infoSize) != B_OK)
            return false;
        media_codec_info name = { };
        if (decoder.GetDecoderInfo(&name) != B_OK || !std::strncmp(name.short_name, "nvdec", 5))
            return false;
        if (chosen)
            *chosen = name;
        return true;
    };

    {
        std::lock_guard guard(s_softwareDecoderLock);
        if (s_softwareDecoder && accepts(*s_softwareDecoder))
            return B_OK;
    }
    // BMediaDecoder::SetTo(const media_codec_info*) finds the add-on by the
    // identifier Haiku gives it in its list of encoders, and libavcodec's
    // add-on is the one that both encodes and decodes.
    int32 cookie = 0;
    media_codec_info candidate;
    std::set<int32> tried;
    while (get_next_encoder(&cookie, &candidate) == B_OK) {
        if (!tried.insert(candidate.id).second)
            continue;
        if (accepts(candidate)) {
            std::lock_guard guard(s_softwareDecoderLock);
            s_softwareDecoder = candidate;
            return B_OK;
        }
    }
    return B_ENTRY_NOT_FOUND;
}

class AddOnVideoDecoderHaiku::Forwarder final : public BPrivate::media::ChunkProvider {
public:
    explicit Forwarder(AddOnVideoDecoderHaiku& decoder)
        : m_decoder(decoder)
    {
    }
    status_t GetNextChunk(const void** chunk, size_t* size, media_header* header) final { return m_decoder.m_source(chunk, size, header); }

private:
    AddOnVideoDecoderHaiku& m_decoder;
};

bool AddOnVideoDecoderHaiku::canDecode(const media_format& encoded, std::span<const uint8_t> codecConfig)
{
    return namedAddOnForStream(encoded, codecConfig);
}

std::unique_ptr<AddOnVideoDecoderHaiku> AddOnVideoDecoderHaiku::create(const media_format& encoded, std::span<const uint8_t> codecConfig, ChunkSource&& source, bool preferPlanes, bool allowHalfSize)
{
    auto* addOn = namedAddOnForStream(encoded, codecConfig);
    if (!addOn)
        return nullptr;
    auto* decoder = addOn->plugin->NewDecoder(addOn->decoderIndex);
    if (!decoder)
        return nullptr;
    std::unique_ptr<AddOnVideoDecoderHaiku> result(new AddOnVideoDecoderHaiku(decoder, WTF::move(source)));
    decoder->GetCodecInfo(&result->m_codecInfo);
    media_format input = encoded;
    status_t status = decoder->Setup(&input, codecConfig.data(), codecConfig.size());
    // NVDEC names itself after the codec it was set up for.
    if (status == B_OK)
        decoder->GetCodecInfo(&result->m_codecInfo);
    media_format output { };
    const bool amd = !std::strcmp(addOn->leafName, "amduvd");
    // An add-on of planes only gives ten-bit pictures as P010, which become
    // NV12 here (decodeNative()).
    const bool p010 = addOn->planesOnly && tenBitStream(encoded, codecConfig);
    const bool nv12 = (addOn->nv12OrRGB && preferPlanes && nv12PlanesWantedHaiku() && (!amd || amdNV12Wanted())
        && (addOn->tenBitNV12 || !tenBitStream(encoded, codecConfig)))
        || (addOn->planesOnly && !p010 && preferPlanes && videoPlanesWantedHaiku());
    const auto colorSpace = p010 ? colorSpaceP010 : nv12 ? colorSpaceNV12Haiku : addOn->nativeRGB || addOn->nv12OrRGB ? B_RGB32 : colorSpaceI420;
    if (status == B_OK) {
        output.type = B_MEDIA_RAW_VIDEO;
        output.u.raw_video = media_raw_video_format::wildcard;
        output.u.raw_video.display.format = colorSpace;
        if (allowHalfSize && halfSizeVideoHaiku(encoded.u.encoded_video.output.display.line_width, encoded.u.encoded_video.output.display.line_count)) {
            output.u.raw_video.display.line_width = encoded.u.encoded_video.output.display.line_width / 2;
            output.u.raw_video.display.line_count = encoded.u.encoded_video.output.display.line_count / 2;
        }
        // Decodes the first picture: it tells how large they are.
        status = decoder->NegotiateOutputFormat(&output);
    }
    const auto& display = output.u.raw_video.display;
    // An NVDEC add-on from before NV12 answers with RGB32.
    const bool rgb = display.format == B_RGB32 && (colorSpace == B_RGB32 || nv12);
    if (status == B_OK && (output.type != B_MEDIA_RAW_VIDEO || (display.format != colorSpace && !rgb) || !display.line_width
        || !display.line_count || display.line_width > addOn->maxWidth || display.line_count > addOn->maxHeight
        || uint64_t(display.line_width) * display.line_count > addOn->maxArea
        || display.bytes_per_row < display.line_width * (rgb ? 4u : 1u)
        || display.bytes_per_row > addOn->maxWidth * 4u || (!rgb && (display.bytes_per_row & 1))
        || (!rgb && (nv12 || p010) && (display.line_width & 1))
        || (p010 && (display.bytes_per_row < display.line_width * 2u || (display.bytes_per_row & 3)))))
        status = B_MEDIA_BAD_FORMAT;
    // The source stopped (a seek): nothing is wrong with the decoder.
    if (status == B_CANCELED)
        return nullptr;
    if (status != B_OK) {
        std::fprintf(stderr, "Summit media: %s did not take the stream (%s)\n", result->m_codecInfo.pretty_name, strerror(status));
        if (status == B_TIMED_OUT)
            markAddOnBroken(*addOn, "the hardware video decoder did not answer");
        closeFailedDecoder(*addOn, std::exchange(result->m_decoder, nullptr));
        return nullptr;
    }
    result->m_backend = addOn - s_namedAddOns;
    result->m_nativeRGB = rgb;
    result->m_nv12 = !rgb && (nv12 || p010);
    result->m_width = display.line_width;
    result->m_height = display.line_count;
    result->m_planesRowBytes = display.bytes_per_row;
    if (p010) {
        // The add-on writes P010 here; what the caller gets is NV12 with
        // rows of half the bytes.
        result->m_p010RowBytes = display.bytes_per_row;
        result->m_planesRowBytes = display.bytes_per_row / 2;
        result->m_p010Planes.grow(size_t(display.bytes_per_row) * (display.line_count + (display.line_count + 1) / 2));
    }
    result->m_planes.grow(result->m_nativeRGB ? size_t(display.bytes_per_row) * display.line_count : result->layout().byteSize());
    return result;
}

AddOnVideoDecoderHaiku::AddOnVideoDecoderHaiku(BPrivate::media::Decoder* decoder, ChunkSource&& source)
    : m_source(WTF::move(source))
    , m_decoder(decoder)
{
    m_decoder->SetChunkProvider(new Forwarder(*this));
}

AddOnVideoDecoderHaiku::~AddOnVideoDecoderHaiku() = default;

status_t AddOnVideoDecoderHaiku::decodePlanes(void* planes, int64* count, media_header* header, media_decode_info* info)
{
    if (m_nativeRGB)
        return B_NOT_SUPPORTED;
    return decodeNative(planes, count, header, info);
}

status_t AddOnVideoDecoderHaiku::decodeNative(void* buffer, int64* count, media_header* header, media_decode_info* info)
{
    if (!m_decoder)
        return B_NO_INIT;
    *count = 0;
    status_t status = m_decoder->Decode(m_p010RowBytes ? m_p010Planes.mutableSpan().data() : buffer, count, header, info);
    if (status == B_TIMED_OUT)
        markAddOnBroken(s_namedAddOns[m_backend], "the hardware video decoder did not answer");
    if (status != B_OK && status != B_LAST_BUFFER_ERROR && status != B_CANCELED && status != B_INTERRUPTED)
        closeFailedDecoder(s_namedAddOns[m_backend], std::exchange(m_decoder, nullptr));
    // A picture the caller will not show (it is seeking) was not copied.
    if (m_p010RowBytes && status == B_OK && *count == 1 && !(info && info->time_to_decode < 0 && header->start_time < -info->time_to_decode))
        narrowP010ToNV12(m_p010Planes.span().data(), m_p010RowBytes, static_cast<uint8_t*>(buffer), layout());
    return status;
}

status_t AddOnVideoDecoderHaiku::decode(void* bgra, size_t rowBytes, int64* count, media_header* header, media_decode_info* info)
{
    if (rowBytes < size_t(m_width) * 4)
        return B_BAD_VALUE;
    // RGB addons already produce the caller's exact row layout. Decode into
    // its owned frame instead of copying an additional full HD RGB image.
    const bool directRGB = m_nativeRGB && rowBytes == m_planesRowBytes;
    status_t status = decodeNative(directRGB ? bgra : m_planes.mutableSpan().data(), count, header, info);
    if (status != B_OK || !*count)
        return status;
    if (*count != 1)
        return B_MEDIA_BAD_FORMAT;
    // A picture the caller will not show (it is seeking) is not converted;
    // the add-on has not filled the planes for it either.
    if (info && info->time_to_decode < 0 && header->start_time < -info->time_to_decode)
        return B_OK;
    if (directRGB)
        return B_OK;
    if (m_nativeRGB) {
        for (unsigned y = 0; y < m_height; ++y)
            std::memcpy(static_cast<uint8_t*>(bgra) + y * rowBytes, m_planes.span().data() + y * m_planesRowBytes, size_t(m_width) * 4);
    } else
        convertToBGRA(m_planes.span().data(), layout(), static_cast<uint8_t*>(bgra), rowBytes);
    return B_OK;
}

void AddOnVideoDecoderHaiku::convertToBGRA(const uint8_t* planes, const I420Layout& layout, uint8_t* bgra, size_t rowBytes)
{
    if (layout.nv12) {
        const uint8_t* chroma = planes + layout.chromaOffset(1);
        const auto& matrix = layout.bt709() ? bt709 : bt601;
        for (unsigned row = 0; row < layout.height; ++row) {
            convertRowNV12(planes + row * layout.lumaRowBytes, chroma + (row / 2) * layout.chromaRowBytes(),
                bgra + row * rowBytes, layout.width, matrix);
        }
        return;
    }
    const size_t chromaRowBytes = layout.lumaRowBytes / 2;
    const uint8_t* cb = planes + layout.chromaOffset(1);
    const uint8_t* cr = planes + layout.chromaOffset(2);
    const auto& matrix = layout.bt709() ? bt709 : bt601;
    for (unsigned row = 0; row < layout.height; ++row) {
        convertRowI420(planes + row * layout.lumaRowBytes, cb + (row / 2) * chromaRowBytes, cr + (row / 2) * chromaRowBytes,
            bgra + row * rowBytes, layout.width, matrix);
    }
}

bool AddOnVideoDecoderHaiku::keptAcrossSeeks() const
{
    return m_decoder && s_namedAddOns[m_backend].keptAcrossSeeks;
}

status_t AddOnVideoDecoderHaiku::seekedTo(int64 frame, bigtime_t time)
{
    if (!m_decoder)
        return B_NO_INIT;
    status_t status = m_decoder->SeekedTo(frame, time);
    if (status == B_TIMED_OUT)
        markAddOnBroken(s_namedAddOns[m_backend], "the hardware video decoder did not answer during seek");
    if (status != B_OK)
        closeFailedDecoder(s_namedAddOns[m_backend], std::exchange(m_decoder, nullptr));
    return status;
}

std::unique_ptr<SubstituteVideoDecoderHaiku> SubstituteVideoDecoderHaiku::createIfNeeded(BMediaTrack& track, const media_format& decodedFormat, bool acceptPlanes)
{
    media_format encoded;
    media_codec_info native = { };
    if (track.EncodedFormat(&encoded) != B_OK || track.GetCodecInfo(&native) != B_OK)
        return nullptr;
    auto* meta = static_cast<const uint8_t*>(encoded.MetaData());
    std::span<const uint8_t> codecConfig { meta, meta ? static_cast<size_t>(encoded.MetaDataSize()) : 0 };
    const bool addOn = AddOnVideoDecoderHaiku::canDecode(encoded, codecConfig);
    if (!addOn && (!meta || !hardwareDecoderCannotDecodeHaiku(native, codecConfig)))
        return nullptr;
    // libavcodec learns the picture format by decoding the first chunk it is
    // given, and a track taken again from its file carries on from wherever
    // the last one stopped: start it from the beginning. Callers seek it to
    // the time they want afterwards.
    bigtime_t start = 0;
    seekTrackToTimeHaiku(track, &start);
    std::unique_ptr<SubstituteVideoDecoderHaiku> decoder(new SubstituteVideoDecoderHaiku(track, encoded));
    if (addOn && decoder->setUpAddOn(decodedFormat, acceptPlanes)) {
        std::fprintf(stderr, "Summit media: video decoded by %s instead of %s\n", decoder->m_addOn->codecInfo().pretty_name, native.pretty_name);
        return decoder;
    }
    if (!meta || !hardwareDecoderCannotDecodeHaiku(native, codecConfig)) {
        // The add-on refused the stream after all; the track's own decoder
        // starts it again from the beginning.
        start = 0;
        seekTrackToTimeHaiku(track, &start);
        return nullptr;
    }
    start = 0;
    if (seekTrackToTimeHaiku(track, &start) != B_OK)
        return nullptr;
    if (decoder->setUp(decodedFormat) != B_OK) {
        std::fprintf(stderr, "Summit media: %s cannot decode this H.264 stream and no other decoder took it\n", native.pretty_name);
        return nullptr;
    }
    media_codec_info chosen = { };
    decoder->GetDecoderInfo(&chosen);
    std::fprintf(stderr, "Summit media: H.264 with %u reference frames decoded by %s instead of %s\n",
        h264MaxReferenceFrames(codecConfig).value_or(0), chosen.pretty_name, native.pretty_name);
    return decoder;
}

std::unique_ptr<SubstituteVideoDecoderHaiku> SubstituteVideoDecoderHaiku::createForTrackWithoutDecoder(BMediaTrack& track, const media_format& decodedFormat, bool acceptPlanes)
{
    media_format encoded;
    if (track.EncodedFormat(&encoded) != B_OK || encoded.type != B_MEDIA_ENCODED_VIDEO)
        return nullptr;
    bigtime_t start = 0;
    seekTrackToTimeHaiku(track, &start);
    std::unique_ptr<SubstituteVideoDecoderHaiku> decoder(new SubstituteVideoDecoderHaiku(track, encoded));
    if (decoder->setUpAddOn(decodedFormat, acceptPlanes)) {
        std::fprintf(stderr, "Summit media: the decoder the media kit chose failed; video decoded by %s\n", decoder->m_addOn->codecInfo().pretty_name);
        return decoder;
    }
    start = 0;
    seekTrackToTimeHaiku(track, &start);
    if (decoder->setUp(decodedFormat) != B_OK) {
        std::fprintf(stderr, "Summit media: no decoder add-on takes this video track\n");
        return nullptr;
    }
    media_codec_info chosen = { };
    decoder->GetDecoderInfo(&chosen);
    std::fprintf(stderr, "Summit media: the decoder the media kit chose failed; video decoded by %s\n", chosen.pretty_name);
    return decoder;
}

SubstituteVideoDecoderHaiku::SubstituteVideoDecoderHaiku(BMediaTrack& track, const media_format& encodedFormat)
    : m_track(track)
    , m_encodedFormat(encodedFormat)
{
    double rate = encodedFormat.u.encoded_video.output.field_rate;
    if (rate > 0 && std::isfinite(rate))
        m_frameRate = rate;
    m_firstFrame = track.CurrentFrame();
}

bool SubstituteVideoDecoderHaiku::setUpAddOn(const media_format& requested, bool acceptPlanes)
{
    if (requested.type != B_MEDIA_RAW_VIDEO || (requested.u.raw_video.display.format != B_RGB32 && requested.u.raw_video.display.format != 0))
        return false;
    auto* meta = static_cast<const uint8_t*>(m_encodedFormat.MetaData());
    std::span<const uint8_t> codecConfig { meta, meta ? static_cast<size_t>(m_encodedFormat.MetaDataSize()) : 0 };
    // A caller that cannot take NV12 planes gets B_RGB32 from an add-on
    // that can convert (NVDEC).
    m_addOn = AddOnVideoDecoderHaiku::create(m_encodedFormat, codecConfig, [this](const void** chunk, size_t* size, media_header* header) {
        return GetNextChunk(chunk, size, header);
    }, acceptPlanes);
    if (!m_addOn)
        return false;
    m_acceptPlanes = acceptPlanes;
    media_format output = requested;
    auto& raw = output.u.raw_video;
    raw.display.format = B_RGB32;
    raw.display.line_width = m_addOn->width();
    raw.display.line_count = m_addOn->height();
    raw.display.bytes_per_row = m_addOn->width() * 4;
    raw.display.pixel_offset = 0;
    raw.display.line_offset = 0;
    raw.first_active = 0;
    raw.last_active = m_addOn->height() - 1;
    raw.orientation = B_VIDEO_TOP_LEFT_RIGHT;
    if (!raw.pixel_width_aspect || !raw.pixel_height_aspect) {
        raw.pixel_width_aspect = m_encodedFormat.u.encoded_video.output.pixel_width_aspect;
        raw.pixel_height_aspect = m_encodedFormat.u.encoded_video.output.pixel_height_aspect;
    }
    if (!(raw.field_rate > 0))
        raw.field_rate = m_encodedFormat.u.encoded_video.output.field_rate;
    m_decodedFormat = output;
    return true;
}

status_t SubstituteVideoDecoderHaiku::setUp(const media_format& requested)
{
    status_t status = setSoftwareDecoderHaiku(*this, m_encodedFormat, m_encodedFormat.MetaData(), m_encodedFormat.MetaDataSize());
    if (status != B_OK)
        return status;
    media_format output = requested;
    status = SetOutputFormat(&output);
    if (status == B_OK)
        m_decodedFormat = output;
    return status;
}

status_t SubstituteVideoDecoderHaiku::setUpMatchingOutput()
{
    const media_format previous = m_decodedFormat;
    status_t status = setUp(previous);
    const auto& oldDisplay = previous.u.raw_video.display;
    const auto& newDisplay = m_decodedFormat.u.raw_video.display;
    // The caller owns a bitmap allocated for the original format. Preserve
    // that contract even after failure, and latch rejection before Decode
    // can write into it on this or any subsequent read.
    if (status == B_OK && (m_decodedFormat.type != B_MEDIA_RAW_VIDEO
        || newDisplay.format != oldDisplay.format || newDisplay.line_width != oldDisplay.line_width
        || newDisplay.line_count != oldDisplay.line_count || newDisplay.bytes_per_row != oldDisplay.bytes_per_row
        || newDisplay.pixel_offset != oldDisplay.pixel_offset || newDisplay.line_offset != oldDisplay.line_offset
        || m_decodedFormat.u.raw_video.orientation != previous.u.raw_video.orientation))
        status = B_MEDIA_BAD_FORMAT;
    m_decodedFormat = previous;
    m_decodeStatus = status;
    return status;
}

status_t SubstituteVideoDecoderHaiku::GetNextChunk(const void** chunk, size_t* size, media_header* header)
{
    char* buffer = nullptr;
    int32 length = 0;
    status_t status = m_track.ReadChunk(&buffer, &length, header);
    *chunk = buffer;
    if (status == B_OK && (length < 0 || (!buffer && length)))
        status = B_BAD_DATA;
    *size = status == B_OK ? static_cast<size_t>(length) : 0;
    return status;
}

status_t SubstituteVideoDecoderHaiku::resumeInSoftware(status_t failure)
{
    std::fprintf(stderr, "Summit media: %s failed (%s); resuming this track in software\n", m_addOn->codecInfo().pretty_name, strerror(failure));
    m_addOn = nullptr;
    // The extractor has read ahead. Rebuild software references from
    // the keyframe preceding the next output frame.
    int64 resumeFrame = m_firstFrame + m_framesDecoded;
    int64 keyFrame = resumeFrame;
    status_t status = seekTrackToFrameHaiku(m_track, &keyFrame, B_MEDIA_SEEK_CLOSEST_BACKWARD);
    if (status != B_OK || keyFrame < 0 || keyFrame > resumeFrame) {
        m_decodeStatus = status == B_OK ? B_MEDIA_BAD_FORMAT : status;
        return m_decodeStatus;
    }
    if (setUpMatchingOutput() != B_OK)
        return m_decodeStatus;
    m_firstFrame = keyFrame;
    m_framesDecoded = 0;
    // Persist preroll across an interrupted read. Returning an old
    // picture on the retry would duplicate output after fallback.
    m_framesToDiscard = resumeFrame - keyFrame;
    return B_OK;
}

std::optional<AddOnVideoDecoderHaiku::I420Layout> SubstituteVideoDecoderHaiku::planesLayout() const
{
    // I420 too (the Raspberry Pi's rpi_mmal), where the caller takes planes.
    if (!m_acceptPlanes || !m_addOn || !m_addOn->hasPlanes())
        return std::nullopt;
    return m_addOn->layout();
}

status_t SubstituteVideoDecoderHaiku::readPlanes(void* planes, int64* count, media_header* header)
{
    *count = 0;
    if (m_decodeStatus != B_OK)
        return m_decodeStatus;
    if (!planesLayout())
        return B_NOT_ALLOWED;
    media_header ignored { };
    status_t status = m_addOn->decodePlanes(planes, count, header ? header : &ignored);
    if (status != B_OK && status != B_LAST_BUFFER_ERROR && status != B_CANCELED && status != B_INTERRUPTED) {
        // Software from here on, as B_RGB32: the caller reads with readFrame().
        *count = 0;
        return resumeInSoftware(status);
    }
    if (status != B_OK) {
        *count = 0;
        if (status != B_LAST_BUFFER_ERROR && status != B_CANCELED && status != B_INTERRUPTED)
            m_decodeStatus = status;
        return status;
    }
    if (*count < 0 || *count > 1) {
        *count = 0;
        m_decodeStatus = B_MEDIA_BAD_FORMAT;
        return m_decodeStatus;
    }
    if (*count)
        ++m_framesDecoded;
    return B_OK;
}

status_t SubstituteVideoDecoderHaiku::readFrame(void* buffer, int64* count, media_header* header)
{
    *count = 0;
    if (m_decodeStatus != B_OK)
        return m_decodeStatus;
    media_header ignored { };
    media_decode_info info { };
    for (;;) {
        status_t status = m_addOn
            ? m_addOn->decode(buffer, m_decodedFormat.u.raw_video.display.bytes_per_row, count, header ? header : &ignored, &info)
            : Decode(buffer, count, header ? header : &ignored, &info);
        if (m_addOn && status != B_OK && status != B_LAST_BUFFER_ERROR && status != B_CANCELED && status != B_INTERRUPTED) {
            *count = 0;
            if (resumeInSoftware(status) != B_OK)
                return m_decodeStatus;
            continue;
        }
        if (status != B_OK) {
            *count = 0;
            if (status == B_LAST_BUFFER_ERROR && m_framesToDiscard)
                status = B_MEDIA_BAD_FORMAT;
            if (status != B_LAST_BUFFER_ERROR && status != B_CANCELED && status != B_INTERRUPTED)
                m_decodeStatus = status;
            return status;
        }
        if (*count < 0 || *count > 1) {
            *count = 0;
            m_decodeStatus = B_MEDIA_BAD_FORMAT;
            return m_decodeStatus;
        }
        if (!*count)
            return B_OK;
        ++m_framesDecoded;
        if (!m_framesToDiscard)
            return B_OK;
        --m_framesToDiscard;
        *count = 0;
    }
}

status_t SubstituteVideoDecoderHaiku::seekToTime(bigtime_t* time)
{
    status_t status = seekTrackToTimeHaiku(m_track, time);
    if (status != B_OK) {
        m_decodeStatus = status;
        return status;
    }
    m_firstFrame = m_track.CurrentFrame();
    m_framesDecoded = 0;
    m_framesToDiscard = 0;
    // Nothing from before the seek may come out of either decoder. A failed
    // hardware reset must not leave playback tied to that failed decoder.
    if (m_addOn) {
        status = m_addOn->seekedTo(m_firstFrame, *time);
        if (status == B_OK) {
            m_decodeStatus = B_OK;
            return B_OK;
        }
        std::fprintf(stderr, "Summit media: %s seek reset failed (%s); resuming in software\n", m_addOn->codecInfo().pretty_name, strerror(status));
        m_addOn = nullptr;
    }
    return setUpMatchingOutput();
}

bigtime_t SubstituteVideoDecoderHaiku::currentTime() const
{
    if (!(m_frameRate > 0))
        return m_track.CurrentTime();
    return static_cast<bigtime_t>((m_firstFrame + m_framesDecoded) * 1000000.0 / m_frameRate);
}

bool SubstituteVideoDecoderHaiku::seekTargetReached(bigtime_t target) const
{
    if (!m_framesDecoded)
        return false;
    // The frame counter names the end of the picture just returned. At an
    // exact boundary the target belongs to the next picture, so equality
    // still needs one more decode. Native track timestamps name its start.
    return m_frameRate > 0 ? currentTime() > target : currentTime() >= target;
}

void SubstituteVideoDecoderHaiku::codecInfo(media_codec_info* info)
{
    if (m_addOn) {
        *info = m_addOn->codecInfo();
        return;
    }
    GetDecoderInfo(info);
}

} // namespace WebCore
