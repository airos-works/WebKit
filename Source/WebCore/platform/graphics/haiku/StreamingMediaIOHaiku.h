/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include <DataIO.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <curl/curl.h>
#if USE(SUMMIT)
#include "CurlNetworkSettingsHaiku.h"
#endif
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <strings.h>
#include <thread>
#include <utility>
#include <vector>

namespace WebCore {

// The origin of a URL as "scheme://host[:port]", the form
// MediaRequestContext::corsOrigin has it.
inline std::string mediaURLOrigin(const char* url)
{
    std::string origin;
    CURLU* parsed = curl_url();
    char* scheme = nullptr;
    char* host = nullptr;
    char* port = nullptr;
    if (parsed && curl_url_set(parsed, CURLUPART_URL, url, 0) == CURLUE_OK
        && curl_url_get(parsed, CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK
        && curl_url_get(parsed, CURLUPART_HOST, &host, 0) == CURLUE_OK) {
        origin = std::string(scheme) + "://" + host;
        if (curl_url_get(parsed, CURLUPART_PORT, &port, CURLU_NO_DEFAULT_PORT) == CURLUE_OK)
            origin += std::string(":") + port;
        std::transform(origin.begin(), origin.end(), origin.begin(), [](unsigned char c) { return std::tolower(c); });
    }
    curl_free(scheme);
    curl_free(host);
    curl_free(port);
    curl_url_cleanup(parsed);
    return origin;
}

// The addresses a media element's responses came from, one for each origin,
// every step of every redirect included. MediaPlayer judged whether a page
// may read the frames (canvas, WebGL) by the address the page gave alone, so
// a same-origin address that redirected to another site handed that site's
// video to the page; MediaPlayerPrivate::isCrossOrigin() asks about all of
// these instead. Filled by the fetching threads, read on the page thread.
class MediaResponseURLs {
public:
    void add(const char* url)
    {
        auto origin = mediaURLOrigin(url);
        std::lock_guard lock(m_lock);
        if (std::find(m_origins.begin(), m_origins.end(), origin) != m_origins.end())
            return;
        m_origins.push_back(std::move(origin));
        m_urls.emplace_back(url);
    }

    std::vector<std::string> urls() const
    {
        std::lock_guard lock(m_lock);
        return m_urls;
    }

private:
    mutable std::mutex m_lock;
    std::vector<std::string> m_origins;
    std::vector<std::string> m_urls;
};

// What a media element's requests carry from its page, and where their
// responses report back to.
//
// A media element with a crossorigin attribute may hand its frames to WebGL
// and canvas only when its media passed a CORS check. Media is fetched here
// with libcurl, not through WebCore, so nothing checked and every such video
// stayed cross-origin: getartcraft.com draws 35 CDN videos into WebGL, each
// texImage2D() threw SecurityError and the cells stayed grey. The requests
// now carry the page's origin and every response the bytes come through,
// each step of a redirect included, must allow it; one that does not ends
// the transfer, as it fails the load in other browsers.
// The top-level page's address of the media being loaded on this thread
// (MediaFirstPartyScopeHaiku), for MediaRequestContext::firstParty.
inline std::string& mediaFirstPartyHaiku()
{
    static thread_local std::string firstParty;
    return firstParty;
}

struct MediaFirstPartyScopeHaiku {
    explicit MediaFirstPartyScopeHaiku(const std::string& firstParty) { mediaFirstPartyHaiku() = firstParty; }
    ~MediaFirstPartyScopeHaiku() { mediaFirstPartyHaiku().clear(); }
};

struct MediaRequestContext {
    // The page's origin when the element has a crossorigin attribute; empty
    // when it has none and nothing is checked.
    std::string corsOrigin;
    bool corsWithCredentials { false };
    // Null when nobody asks where the responses came from.
    std::shared_ptr<MediaResponseURLs> responseURLs;
    // The top-level page's address: a Tor session's circuit is its site's.
    std::string firstParty { mediaFirstPartyHaiku() };

    bool corsRequired() const { return !corsOrigin.empty(); }
};

// Follows the responses of one transfer (a redirect chain) for a
// MediaRequestContext: header() takes each header line as libcurl hands it
// over, passes() notes where the response came from and decides at the blank
// line that ends its headers whether the page may have it.
class MediaResponseCheck {
public:
    explicit MediaResponseCheck(const MediaRequestContext& context)
        : m_context(context)
    {
    }

    void header(std::string_view line)
    {
        if (line.starts_with("HTTP/")) {
            m_allowOrigin.clear();
            m_allowOriginCount = 0;
            m_allowCredentials = false;
            return;
        }
        if (auto value = headerValue(line, "access-control-allow-origin")) {
            m_allowOrigin = *value;
            ++m_allowOriginCount;
        } else if (auto value = headerValue(line, "access-control-allow-credentials"))
            m_allowCredentials = *value == "true";
    }

    bool passes(CURL* request, long status)
    {
        // An informational response (103 Early Hints) is followed by the real one.
        if (status < 200)
            return true;
        char* url = nullptr;
        if (curl_easy_getinfo(request, CURLINFO_EFFECTIVE_URL, &url) != CURLE_OK)
            url = nullptr;
        if (url && m_context.responseURLs)
            m_context.responseURLs->add(url);
        if (!m_context.corsRequired())
            return true;
        // Once a redirect has left the page's origin, every later response
        // needs the server's permission, even one back at the page's origin.
        if (!m_crossOrigin && (!url || mediaURLOrigin(url) != m_context.corsOrigin))
            m_crossOrigin = true;
        if (!m_crossOrigin)
            return true;
        if (m_allowOriginCount != 1)
            return false;
        if (m_context.corsWithCredentials)
            return m_allowOrigin == m_context.corsOrigin && m_allowCredentials;
        return m_allowOrigin == "*" || m_allowOrigin == m_context.corsOrigin;
    }

private:
    static std::optional<std::string_view> headerValue(std::string_view line, std::string_view name)
    {
        if (line.size() <= name.size() || strncasecmp(line.data(), name.data(), name.size()) || line[name.size()] != ':')
            return std::nullopt;
        auto value = line.substr(name.size() + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
            value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n'))
            value.remove_suffix(1);
        return value;
    }

    const MediaRequestContext& m_context;
    std::string m_allowOrigin;
    unsigned m_allowOriginCount { 0 };
    bool m_allowCredentials { false };
    bool m_crossOrigin { false };
};

// The headers of a request made for a MediaRequestContext: the Origin when
// CORS applies, and Accept-Encoding: identity, as for every range request of
// a media element (Fetch, #179); media bytes are never decoded here.
inline curl_slist* mediaRequestHeaders(const MediaRequestContext& context)
{
    curl_slist* list = curl_slist_append(nullptr, "Accept-Encoding: identity");
    if (context.corsRequired())
        list = curl_slist_append(list, ("Origin: " + context.corsOrigin).c_str());
    return list;
}

// The page's session's proxy, secure DNS and Sec-GPC (#325, #329, #338), as
// its other requests in the network process have them. Returns the list to
// free after the transfer (or null).
inline curl_slist* applyMediaNetworkSettings(CURL* request, const char* url, curl_slist*& headers, const MediaRequestContext& context)
{
#if USE(SUMMIT)
    if (auto settings = CurlNetworkSettingsHaiku::processDefaultHaiku())
        return settings->applyToPlainHandle(request, URL { String::fromUTF8(url) }, headers, URL { String::fromUTF8(context.firstParty.c_str()) });
#else
    UNUSED_PARAM(request);
    UNUSED_PARAM(url);
    UNUSED_PARAM(headers);
    UNUSED_PARAM(context);
#endif
    return nullptr;
}

// An onion page's address is not sent to another host (as the network
// process's stripOnionReferrerHaiku).
inline bool mediaReferrerAllowed(const std::string& referrer, const char* url)
{
#if USE(SUMMIT)
    URL from { String::fromUTF8(referrer.c_str()) };
    URL to { String::fromUTF8(url) };
    return !from.isValid() || !CurlNetworkSettingsHaiku::isOnionHost(from.host()) || equalIgnoringASCIICase(from.host(), to.host());
#else
    UNUSED_PARAM(referrer);
    UNUSED_PARAM(url);
    return true;
#endif
}

// Media Kit reads a file through BPositionIO. Downloading the whole file
// first made a video wait for its last byte before its first frame. This
// fetches it with range requests into memory, from wherever the demuxer reads:
// the start, the index at the end of an MP4 that keeps it there, the point a
// seek jumps to. A read blocks only until its own bytes have arrived.
// SUMMIT_MEDIA_STREAMING=0 downloads whole files again.
class StreamingMediaIO final : public BPositionIO {
public:
    static constexpr off_t chunkSize = 256 * 1024;
    static constexpr off_t maximumSize = 512 * 1024 * 1024;
    // Beyond this distance past the download, a read starts a new request
    // instead of waiting for the current one to get there.
    static constexpr off_t reachAhead = 2 * 1024 * 1024;

    // Null when the server does not say how large the file is, or refuses
    // the page under context's CORS check.
    // Requests carry the page's user agent and referrer: some media hosts
    // refuse anything else.
    // progress, when given, is set whenever bytes arrive (the element's
    // 'progress' events).
    static std::unique_ptr<StreamingMediaIO> open(const char* url, std::atomic<bool>& abort,
        const std::string& userAgent = { }, const std::string& referrer = { }, const MediaRequestContext& context = { },
        std::atomic<bool>* progress = nullptr)
    {
        std::unique_ptr<StreamingMediaIO> io(new StreamingMediaIO(url, abort));
        io->m_progress = progress;
        io->m_userAgent = userAgent;
        io->m_referrer = referrer;
        io->m_context = context;
        io->m_thread = std::thread([raw = io.get()] { raw->run(); });
        std::unique_lock lock(io->m_lock);
        while (!io->m_sizeKnown && !io->m_failed && !abort)
            io->m_changed.wait_for(lock, std::chrono::milliseconds(50));
        if (!io->m_sizeKnown || abort)
            return nullptr;
        return io;
    }

    ~StreamingMediaIO()
    {
        {
            std::lock_guard lock(m_lock);
            m_stopping = true;
            if (m_multi)
                curl_multi_wakeup(m_multi);
        }
        m_changed.notify_all();
        if (m_thread.joinable())
            m_thread.join();
    }

    ssize_t ReadAt(off_t position, void* buffer, size_t size) override
    {
        if (position < 0)
            return B_BAD_VALUE;
        if (position >= m_size || !size)
            return 0;
        size = std::min<off_t>(size, m_size - position);
        size_t first = position / chunkSize;
        size_t last = (position + size - 1) / chunkSize;
        std::unique_lock lock(m_lock);
        while (true) {
            // Only the bytes this read wants: the 44-byte header of a WAV
            // that trickles in must not wait for a whole chunk.
            size_t missing = first;
            while (missing <= last && covered(missing, std::min<off_t>(chunkSize, position + size - off_t(missing) * chunkSize)))
                ++missing;
            if (missing > last)
                break;
            if (m_stopping || m_abort)
                return B_INTERRUPTED;
            if (m_failed)
                return B_IO_ERROR;
            off_t wanted = off_t(missing) * chunkSize + m_fill[missing];
            // The running request gets there soon enough; otherwise ask for it.
            if (m_acceptsRanges && (wanted < m_streamStart || wanted > m_head + reachAhead) && m_wanted != wanted) {
                m_wanted = wanted;
                if (m_multi)
                    curl_multi_wakeup(m_multi);
            }
            m_changed.wait_for(lock, std::chrono::milliseconds(50));
        }
        auto* output = static_cast<uint8_t*>(buffer);
        size_t copied = 0;
        while (copied < size) {
            off_t offset = position + copied;
            size_t index = offset / chunkSize;
            size_t within = offset % chunkSize;
            size_t length = std::min<size_t>(size - copied, chunkSize - within);
            std::memcpy(output + copied, m_chunks[index].get() + within, length);
            copied += length;
        }
        return copied;
    }

    ssize_t WriteAt(off_t, const void*, size_t) override { return B_NOT_ALLOWED; }
    off_t Seek(off_t position, uint32 mode) override
    {
        off_t base = mode == SEEK_CUR ? m_position : mode == SEEK_END ? m_size : 0;
        if (base + position < 0)
            return B_BAD_VALUE;
        m_position = base + position;
        return m_position;
    }
    off_t Position() const override { return m_position; }
    status_t GetSize(off_t* size) const override
    {
        *size = m_size;
        return B_OK;
    }
    status_t SetSize(off_t) override { return B_NOT_ALLOWED; }

private:
    StreamingMediaIO(std::string url, std::atomic<bool>& abort)
        : m_url(std::move(url))
        , m_abort(abort)
    {
    }

    // Whether chunk index holds its bytes up to end (from the chunk's start).
    bool covered(size_t index, off_t end) const
    {
        return index < m_fill.size() && m_fill[index] >= end;
    }

    bool complete(size_t index) const
    {
        if (index >= m_fill.size())
            return false;
        off_t expected = std::min<off_t>(chunkSize, m_size - off_t(index) * chunkSize);
        return m_fill[index] >= expected;
    }

    std::optional<off_t> nextStart()
    {
        if (m_wanted)
            return std::exchange(m_wanted, std::nullopt);
        // From the first missing byte: a server that answers a range with
        // fewer bytes than asked must not get the same request forever.
        for (size_t index = 0; index < m_fill.size(); ++index) {
            if (!complete(index))
                return off_t(index) * chunkSize + m_fill[index];
        }
        return std::nullopt;
    }

    void run()
    {
        off_t start = 0;
        int failures = 0;
        while (true) {
            bool progressed = fetch(start);
            std::lock_guard lock(m_lock);
            if (m_stopping || m_abort)
                break;
            failures = progressed ? 0 : failures + 1;
            auto next = m_sizeKnown && failures < 3 ? nextStart() : std::nullopt;
            if (!next) {
                // Either everything is here or the server keeps failing.
                if (!m_sizeKnown || failures)
                    m_failed = true;
                m_changed.notify_all();
                break;
            }
            start = *next;
            if (!m_acceptsRanges && start) {
                m_failed = true;
                m_changed.notify_all();
                break;
            }
        }
    }

    // One request from start to the end of the file, or until a read wants
    // a part it will not reach soon. True when it delivered any bytes.
    bool fetch(off_t start)
    {
        struct Transfer {
            StreamingMediaIO& io;
            off_t start;
            off_t offset;
            CURL* request { nullptr };
            MediaResponseCheck responses;
            long status { 0 };
            off_t total { -1 };
            off_t length { -1 };
            off_t rangeStart { -1 };
            off_t skip { 0 };
            bool delivered { false };
        } transfer { *this, start, start, nullptr, MediaResponseCheck { m_context } };

        CURL* request = curl_easy_init();
        if (!request)
            return false;
        transfer.request = request;
        curl_slist* headers = mediaRequestHeaders(m_context);
        curl_slist* resolve = applyMediaNetworkSettings(request, m_url.c_str(), headers, m_context);
        if (headers)
            curl_easy_setopt(request, CURLOPT_HTTPHEADER, headers);
        char range[64];
        std::snprintf(range, sizeof(range), "%lld-", static_cast<long long>(start));
        curl_easy_setopt(request, CURLOPT_URL, m_url.c_str());
        curl_easy_setopt(request, CURLOPT_RANGE, range);
        if (!m_userAgent.empty())
            curl_easy_setopt(request, CURLOPT_USERAGENT, m_userAgent.c_str());
        if (!m_referrer.empty() && mediaReferrerAllowed(m_referrer, m_url.c_str()))
            curl_easy_setopt(request, CURLOPT_REFERER, m_referrer.c_str());
        curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(request, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(request, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(request, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(request, CURLOPT_LOW_SPEED_TIME, 30L);
        curl_easy_setopt(request, CURLOPT_HEADERDATA, &transfer);
        curl_easy_setopt(request, CURLOPT_HEADERFUNCTION, +[](char* bytes, size_t size, size_t count, void* context) -> size_t {
            auto& transfer = *static_cast<Transfer*>(context);
            size_t length = size * count;
            std::string_view line(bytes, length);
            transfer.responses.header(line);
            // Each response of a redirect chain starts with its status line.
            if (line.starts_with("HTTP/")) {
                auto space = line.find(' ');
                transfer.status = space == std::string_view::npos ? 0 : std::strtol(line.data() + space + 1, nullptr, 10);
                transfer.total = transfer.length = transfer.rangeStart = -1;
                transfer.skip = 0;
            } else if (line.size() > 15 && !strncasecmp(line.data(), "content-range:", 14)) {
                auto slash = line.find('/');
                if (slash != std::string_view::npos && line[slash + 1] != '*')
                    transfer.total = std::strtoll(line.data() + slash + 1, nullptr, 10);
                // "bytes A-B/T": where the bytes start.
                auto digit = line.find_first_of("0123456789", 14);
                if (digit != std::string_view::npos && (slash == std::string_view::npos || digit < slash))
                    transfer.rangeStart = std::strtoll(line.data() + digit, nullptr, 10);
            } else if (line.size() > 16 && !strncasecmp(line.data(), "content-length:", 15))
                transfer.length = std::strtoll(line.data() + 15, nullptr, 10);
            else if (line == "\r\n" || line == "\n") {
                if (!transfer.responses.passes(transfer.request, transfer.status)) {
                    char* url = nullptr;
                    curl_easy_getinfo(transfer.request, CURLINFO_EFFECTIVE_URL, &url);
                    std::fprintf(stderr, "Summit media: %s does not allow %s to read it (CORS)\n",
                        url ? mediaURLOrigin(url).c_str() : "?", transfer.io.m_context.corsOrigin.c_str());
                    return 0;
                }
                // A 206 may start before the asked offset (Fetch's range
                // rewrites): the bytes before it are already here and are
                // dropped. One that starts after it cannot fill the gap.
                if (transfer.status == 206 && transfer.rangeStart >= 0) {
                    if (transfer.rangeStart > transfer.start)
                        return 0;
                    transfer.skip = transfer.start - transfer.rangeStart;
                }
                if (transfer.status == 200 || transfer.status == 206)
                    transfer.io.didReceiveHeaders(transfer.status, transfer.status == 206 ? transfer.total : transfer.length);
            }
            return length;
        });
        curl_easy_setopt(request, CURLOPT_WRITEDATA, &transfer);
        curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, +[](char* bytes, size_t size, size_t count, void* context) -> size_t {
            auto& transfer = *static_cast<Transfer*>(context);
            size_t length = size * count;
            // A server that ignores the range starts at the beginning again.
            if (transfer.status == 200 && transfer.start && transfer.offset == transfer.start)
                transfer.offset = 0;
            if (transfer.status != 200 && transfer.status != 206)
                return 0;
            if (transfer.skip) {
                size_t dropped = std::min<off_t>(transfer.skip, length);
                transfer.skip -= dropped;
                if (dropped == length)
                    return length;
                if (!transfer.io.store(transfer.offset, bytes + dropped, length - dropped))
                    return 0;
                transfer.offset += length - dropped;
                transfer.delivered = true;
                return length;
            }
            if (!transfer.io.store(transfer.offset, bytes, length))
                return 0;
            transfer.offset += length;
            transfer.delivered = true;
            return length;
        });

        bool delivered = false;
        CURLM* multi = curl_multi_init();
        if (multi && curl_multi_add_handle(multi, request) == CURLM_OK) {
            {
                std::lock_guard lock(m_lock);
                m_multi = multi;
                m_streamStart = start;
                m_head = start;
            }
            int running = 0;
            CURLMcode result = curl_multi_perform(multi, &running);
            while (result == CURLM_OK && running) {
                {
                    std::lock_guard lock(m_lock);
                    if (m_stopping || m_abort || (m_wanted && (*m_wanted < m_streamStart || *m_wanted > m_head + reachAhead)))
                        break;
                }
                int descriptors = 0;
                result = curl_multi_poll(multi, nullptr, 0, 100, &descriptors);
                if (result == CURLM_OK)
                    result = curl_multi_perform(multi, &running);
            }
            {
                std::lock_guard lock(m_lock);
                m_multi = nullptr;
            }
            curl_multi_remove_handle(multi, request);
        }
        delivered = transfer.delivered;
        if (multi)
            curl_multi_cleanup(multi);
        curl_easy_cleanup(request);
        curl_slist_free_all(headers);
        curl_slist_free_all(resolve);
        return delivered;
    }

    void didReceiveHeaders(long status, off_t size)
    {
        std::lock_guard lock(m_lock);
        if (m_sizeKnown)
            return;
        if (size > 0 && size <= maximumSize) {
            m_size = size;
            m_acceptsRanges = status == 206;
            size_t count = (size + chunkSize - 1) / chunkSize;
            m_chunks.resize(count);
            m_fill.assign(count, 0);
            m_sizeKnown = true;
        } else
            m_failed = true;
        m_changed.notify_all();
    }

    bool store(off_t offset, const char* bytes, size_t length)
    {
        std::lock_guard lock(m_lock);
        if (m_stopping || m_abort || !m_sizeKnown || offset + off_t(length) > m_size)
            return false;
        size_t written = 0;
        while (written < length) {
            off_t position = offset + written;
            size_t index = position / chunkSize;
            size_t within = position % chunkSize;
            size_t part = std::min<size_t>(length - written, chunkSize - within);
            if (!m_chunks[index])
                m_chunks[index].reset(new (std::nothrow) uint8_t[chunkSize]);
            if (!m_chunks[index])
                return false;
            std::memcpy(m_chunks[index].get() + within, bytes + written, part);
            // A request always starts on a chunk boundary and then runs on, so
            // the chunk holds everything up to here.
            m_fill[index] = std::max<uint32_t>(m_fill[index], within + part);
            written += part;
        }
        m_head = offset + length;
        if (m_progress)
            m_progress->store(true);
        m_changed.notify_all();
        return true;
    }

    const std::string m_url;
    std::string m_userAgent;
    std::string m_referrer;
    MediaRequestContext m_context;
    std::atomic<bool>& m_abort;
    std::atomic<bool>* m_progress { nullptr };
    off_t m_position { 0 };
    std::thread m_thread;

    mutable std::mutex m_lock;
    std::condition_variable m_changed;
    off_t m_size { -1 };
    bool m_sizeKnown { false };
    bool m_acceptsRanges { false };
    bool m_failed { false };
    bool m_stopping { false };
    std::vector<std::unique_ptr<uint8_t[]>> m_chunks;
    std::vector<uint32_t> m_fill;
    off_t m_streamStart { 0 };
    off_t m_head { 0 };
    std::optional<off_t> m_wanted;
    CURLM* m_multi { nullptr };
};

} // namespace WebCore
