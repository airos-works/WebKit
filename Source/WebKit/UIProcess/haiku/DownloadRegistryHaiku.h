/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "SummitHaikuTypes.h"
#include <memory>
#include <unordered_map>
#include <wtf/CompletionHandler.h>
#include <wtf/Function.h>
#include <wtf/Ref.h>
#include <wtf/text/WTFString.h>

namespace API { class DownloadClient; }
namespace WebCore { class ResourceError; class ResourceResponse; }

namespace WebKit {

class DownloadProxy;
enum class AllowOverwrite : bool;

// A value-only view of a registry notification, delivered synchronously on the
// WTF main RunLoop together with the listener message of the same kind. The
// observer must not call back into the registry synchronously.
struct DownloadRegistryEventHaiku {
    enum class Type : uint8_t { Started, Progress, Finished };
    Type type { Type::Started };
    uint64_t identifier { 0 };
    String url;
    String finalURL;
    String path;
    String mimeType;
    uint64_t currentSize { 0 };
    int64_t expectedSize { -1 };
    // B_WEBKIT_DOWNLOAD_SUCCEEDED/FAILED/CANCELLED; meaningful for Finished only.
    uint32_t result { 0 };
    int32_t error { 0 };
    // "HTTP" for an error status (error: the status), the network
    // library's or the registry's own ("HaikuDownload") otherwise.
    String errorDomain;
    String errorDescription;
    // The request's Referer.
    String referrer;
    // What a later resume sends as If-Range, once the server has answered.
    String validator;
    // The download continues a partial file (BWebKitContext::ResumeDownload).
    bool resumed { false };
};

// Every method and all engine references are confined to the application's
// WTF main RunLoop. Clients weakly reference this registry; cancellation replies
// retain it until shutdown has removed every registered download.
class DownloadRegistryHaiku final : public std::enable_shared_from_this<DownloadRegistryHaiku> {
public:
    static std::shared_ptr<DownloadRegistryHaiku> create();
    ~DownloadRegistryHaiku();
    Ref<API::DownloadClient> createClient();

    status_t setListener(const BMessenger&);
    status_t setDirectory(const char*);
    status_t setKeepFailedDownloads(bool);
    bool hasPendingDownloads() const;
    void cancel(uint64_t);
    void cancelAll();
    // Like cancel, but the partial file stays (BWebKitContext::PauseDownload).
    void pause(uint64_t);
    void pauseAll();
    void shutdown();

    // A download continuing in a partial file (BWebKitContext::ResumeDownload).
    struct Resume {
        String path;
        // The file's size when the download was registered: the Range start.
        uint64_t offset { 0 };
        bool hasValidator { false };
        int64_t expectedSize { -1 };
        // The identifier of the download this one continues, when known; the
        // host learns it from the notifications' "continues" field.
        uint64_t continues { 0 };
    };
    // Checks a host's partial file and fills resume (its offset); path may be
    // empty for a download that never had a file.
    status_t prepareResume(const String& path, const String& validator, int64_t expectedSize, Resume&) const;

    // Where a new download goes: a free name in the download directory
    // (Unique), the name even if a file has it (Overwrite), the host asks the
    // user when a file has the name (Prompt) or always (Ask:
    // B_WEBKIT_DOWNLOAD_DESTINATION, answered by setDestination).
    enum class Destination : uint8_t { Unique, Overwrite, Prompt, Ask };
    // requestedFilename, when not empty, replaces the engine's suggested name.
    // It is sanitized and uniquified like every other destination.
    void registerDownload(DownloadProxy&, const BMessenger& = { }, const String& requestedFilename = { }, const Resume* = nullptr,
        Destination = Destination::Unique);
    // The host's answer to B_WEBKIT_DOWNLOAD_DESTINATION; an empty path cancels.
    void setDestination(uint64_t, const String& path);
    // One observer (the native extension downloads bridge). Null clears it.
    void setObserver(Function<void(const DownloadRegistryEventHaiku&)>&&);
    const String& directory() const { return m_directory; }
    bool isActive(uint64_t identifier) const { return m_downloads.contains(identifier); }
    void decideDestination(DownloadProxy&, const WebCore::ResourceResponse&, const String&, CompletionHandler<void(AllowOverwrite, String&&)>&&);
    // A download that stops on an HTTP error status instead of saving the
    // error page (extensions' downloads, unless allowHttpErrors).
    void setFailOnHTTPErrors(uint64_t identifier, bool);
    // Asked once per new download (not a resumed one) before its destination
    // is chosen, with the name it would get: the answer may give another
    // name, with folders, relative to the download directory, and how a
    // taken name is handled (extensions' downloads.onDeterminingFilename).
    // An empty name keeps the download's own.
    using FilenameDeterminer = Function<void(uint64_t identifier, const String& suggestedFilename, CompletionHandler<void(String, std::optional<Destination>)>&&)>;
    void setFilenameDeterminer(FilenameDeterminer&&);
    void didCreateDestination(DownloadProxy&, const String&);
    void didReceiveData(DownloadProxy&, uint64_t);
    void didFinish(DownloadProxy&);
    void didFail(DownloadProxy&, const WebCore::ResourceError&);
    void processDidCrash(DownloadProxy&);

private:
    DownloadRegistryHaiku() = default;
    struct Entry;
    Entry* entry(uint64_t);
    void requestCancel(uint64_t, uint32_t result, int32_t error, const String& description, bool keepFile = false);
    void finish(uint64_t, uint32_t result, const String& domain = { }, int32_t error = 0, const String& description = { });
    status_t notify(Entry&, uint32_t what, uint32_t result = 0, const String& domain = { }, int32_t error = 0, const String& description = { });
    String chooseDestination(const Entry&, const String&) const;
    // Asks the host where to save the download; false when it cannot be asked.
    bool askDestination(Entry&, const String& suggestedFilename, CompletionHandler<void(AllowOverwrite, String&&)>&&);

    BMessenger m_listener;
    Function<void(const DownloadRegistryEventHaiku&)> m_observer;
    FilenameDeterminer m_filenameDeterminer;
    String m_directory;
    bool m_shuttingDown { false };
    bool m_keepFailedDownloads { false };
    std::unordered_map<uint64_t, std::unique_ptr<Entry>> m_downloads;
};

} // namespace WebKit
