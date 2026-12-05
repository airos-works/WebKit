/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "DownloadRegistryHaiku.h"

#include "APIDownloadClient.h"
#include "DownloadFilenameHaiku.h"
#include "DownloadProxy.h"
#include "WebKitContext.h"
#include "SummitHaikuTypes.h"
#include <WebCore/HTTPHeaderNames.h>
#include <WebCore/ParsedContentRange.h>
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceResponse.h>
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <wtf/FileSystem.h>
#include <wtf/MonotonicTime.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {

// A separate client for every registered proxy makes late terminal callbacks
// harmless without keeping an ever-growing set of completed download IDs.
class DownloadClientHaiku final : public API::DownloadClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(DownloadClientHaiku);
public:
    explicit DownloadClientHaiku(std::weak_ptr<DownloadRegistryHaiku> registry)
        : m_registry(std::move(registry)) { }

private:
    void decideDestinationWithSuggestedFilename(DownloadProxy& download, const WebCore::ResourceResponse& response, const String& filename, CompletionHandler<void(AllowOverwrite, String&&)>&& completion) override
    {
        if (!m_terminal) {
            if (auto registry = m_registry.lock())
                return registry->decideDestination(download, response, filename, WTF::move(completion));
        }
        completion(AllowOverwrite::No, { });
    }

    void didCreateDestination(DownloadProxy& download, const String& path) override
    {
        if (!m_terminal) {
            if (auto registry = m_registry.lock())
                registry->didCreateDestination(download, path);
        }
    }

    void didReceiveData(DownloadProxy& download, uint64_t bytes, uint64_t, uint64_t) override
    {
        if (!m_terminal) {
            if (auto registry = m_registry.lock())
                registry->didReceiveData(download, bytes);
        }
    }

    void didFinish(DownloadProxy& download) override
    {
        if (std::exchange(m_terminal, true))
            return;
        if (auto registry = m_registry.lock())
            registry->didFinish(download);
    }

    void didFail(DownloadProxy& download, const WebCore::ResourceError& error, API::Data*) override
    {
        if (std::exchange(m_terminal, true))
            return;
        if (auto registry = m_registry.lock())
            registry->didFail(download, error);
    }

    void processDidCrash(DownloadProxy& download) override
    {
        // A finish received after cancel was issued deliberately retains the
        // registry entry until the cancel reply. Invalidation must release that
        // entry even though a previous terminal callback set m_terminal.
        m_terminal = true;
        if (auto registry = m_registry.lock())
            registry->processDidCrash(download);
    }

    const std::weak_ptr<DownloadRegistryHaiku> m_registry;
    bool m_terminal { false };
};

// WebProcessPool installs this client when it constructs each DownloadProxy.
// DidStart precedes response/redirect/data IPC in PendingDownload. Registering
// here also covers downloads whose originating page has already gone away.
class DownloadBootstrapClientHaiku final : public API::DownloadClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(DownloadBootstrapClientHaiku);
public:
    explicit DownloadBootstrapClientHaiku(std::weak_ptr<DownloadRegistryHaiku> registry)
        : m_registry(std::move(registry)) { }

private:
    void legacyDidStart(DownloadProxy& download) override
    {
        if (auto registry = m_registry.lock())
            registry->registerDownload(download);
        else
            download.cancel([](API::Data*) { });
    }

    void didFail(DownloadProxy& download, const WebCore::ResourceError& error, API::Data* data) override
    {
        if (auto registry = m_registry.lock()) {
            registry->registerDownload(download);
            download.client().didFail(download, error, data);
        }
    }

    void processDidCrash(DownloadProxy& download) override
    {
        if (auto registry = m_registry.lock()) {
            registry->registerDownload(download);
            download.client().processDidCrash(download);
        }
    }

    const std::weak_ptr<DownloadRegistryHaiku> m_registry;
};

// What If-Range can name: a strong ETag (a weak one never matches a range),
// else the Last-Modified date.
static String validatorOf(const WebCore::ResourceResponse& response)
{
    auto etag = response.httpHeaderField(WebCore::HTTPHeaderName::ETag).trim(isASCIIWhitespace<char16_t>);
    if (!etag.isEmpty() && !etag.startsWith("W/"_s))
        return etag;
    return response.httpHeaderField(WebCore::HTTPHeaderName::LastModified).trim(isASCIIWhitespace<char16_t>);
}

static bool acceptsByteRanges(const WebCore::ResourceResponse& response)
{
    if (response.httpStatusCode() == 206)
        return true;
    for (auto unit : response.httpHeaderField(WebCore::HTTPHeaderName::AcceptRanges).split(',')) {
        if (equalLettersIgnoringASCIICase(unit.trim(isASCIIWhitespace<char16_t>), "bytes"_s))
            return true;
    }
    return false;
}

// The size a 416 answer gives ("Content-Range: bytes */1234").
static std::optional<uint64_t> unsatisfiedRangeLength(const WebCore::ResourceResponse& response)
{
    auto value = response.httpHeaderField(WebCore::HTTPHeaderName::ContentRange).trim(isASCIIWhitespace<char16_t>);
    if (!value.startsWith("bytes */"_s))
        return std::nullopt;
    return parseInteger<uint64_t>(StringView(value).substring(8));
}

struct DownloadRegistryHaiku::Entry {
    explicit Entry(DownloadProxy& proxy, const BMessenger& listener, const String& directory)
        : download(proxy), target(listener), directory(directory) { }

    Ref<DownloadProxy> download;
    const BMessenger target;
    // The download directory, or a folder in it the requested name gave.
    String directory;
    BMessenger view;
    String requestedFilename;
    String destination;
    String responseURL;
    String mimeType;
    uint64_t currentSize { 0 };
    int64_t expectedSize { -1 };
    // The network process created the destination, or the host gave it (a
    // resumed download): it is removed unless kept for resuming.
    bool ownsFile { false };
    bool keepFile { false };
    bool partial { false };
    std::optional<Resume> resume;
    std::optional<uint64_t> resumedFrom;
    uint64_t continues { 0 };
    Destination choice { Destination::Unique };
    // The engine's question while the host chooses a destination.
    CompletionHandler<void(AllowOverwrite, String&&)> pendingDestination;
    bool restarted { false };
    bool answered { false };
    String validator;
    bool acceptsRanges { false };
    bool failOnHTTPError { false };
    bool filenameDetermined { false };
    MonotonicTime lastProgress;
    bool cancelling { false };
    bool cancelIssued { false };
    uint32_t cancelResult { B_WEBKIT_DOWNLOAD_CANCELLED };
    int32_t cancelError { B_CANCELED };
    String cancelDomain { "HaikuDownload"_s };
    String cancelDescription;
};

std::shared_ptr<DownloadRegistryHaiku> DownloadRegistryHaiku::create()
{
    ASSERT(RunLoop::isMain());
    return std::shared_ptr<DownloadRegistryHaiku>(new DownloadRegistryHaiku);
}

DownloadRegistryHaiku::~DownloadRegistryHaiku()
{
    ASSERT(RunLoop::isMain());
    ASSERT(m_downloads.empty());
}

Ref<API::DownloadClient> DownloadRegistryHaiku::createClient()
{
    ASSERT(RunLoop::isMain());
    return adoptRef(*new DownloadBootstrapClientHaiku(weak_from_this()));
}

status_t DownloadRegistryHaiku::setListener(const BMessenger& listener)
{
    ASSERT(RunLoop::isMain());
    if (m_shuttingDown)
        return B_NO_INIT;
    if (!m_downloads.empty())
        return B_BUSY;
    if (!listener.IsValid())
        return B_BAD_VALUE;
    m_listener = listener;
    return B_OK;
}

status_t DownloadRegistryHaiku::setDirectory(const char* directory)
{
    ASSERT(RunLoop::isMain());
    if (m_shuttingDown)
        return B_NO_INIT;
    if (!m_downloads.empty())
        return B_BUSY;
    if (!directory || directory[0] != '/' || String::fromUTF8(directory).isNull())
        return B_BAD_VALUE;
    std::unique_ptr<char, decltype(&std::free)> canonical(realpath(directory, nullptr), &std::free);
    if (!canonical)
        return errno == ENOENT ? B_ENTRY_NOT_FOUND : errno == EACCES ? B_PERMISSION_DENIED : B_IO_ERROR;
    struct stat info;
    if (stat(canonical.get(), &info) || !S_ISDIR(info.st_mode))
        return B_NOT_A_DIRECTORY;
    if (access(canonical.get(), W_OK | X_OK))
        return B_PERMISSION_DENIED;
    auto path = String::fromUTF8(canonical.get());
    if (path.isNull())
        return B_BAD_VALUE;
    m_directory = WTF::move(path);
    return B_OK;
}

status_t DownloadRegistryHaiku::setKeepFailedDownloads(bool keep)
{
    ASSERT(RunLoop::isMain());
    if (m_shuttingDown)
        return B_NO_INIT;
    if (!m_downloads.empty())
        return B_BUSY;
    m_keepFailedDownloads = keep;
    return B_OK;
}

status_t DownloadRegistryHaiku::prepareResume(const String& path, const String& validator, int64_t expectedSize, Resume& resume) const
{
    ASSERT(RunLoop::isMain());
    if (m_shuttingDown || m_directory.isEmpty())
        return B_NO_INIT;
    resume = { };
    resume.hasValidator = !validator.isEmpty();
    resume.expectedSize = expectedSize;
    if (path.isEmpty())
        return B_OK;
    // Only a file directly in the download directory, as every destination is.
    // Only a file in the download directory or a folder of it (an
    // extension's filename can name folders), as every destination is.
    auto parent = FileSystem::parentPath(path);
    bool inside = parent == m_directory || (parent.startsWith(makeString(m_directory, '/')) && !path.contains("/../"_s) && !path.contains("/./"_s));
    if (!inside || FileSystem::pathFileName(path).isEmpty())
        return B_BAD_VALUE;
    for (const auto& [identifier, other] : m_downloads) {
        if (other->destination == path)
            return B_BUSY;
    }
    struct stat info;
    if (lstat(makeUTF8CString(path).legacyCStringPointer(), &info)) {
        // Gone: the download starts afresh and chooses a free name again
        // rather than writing over whatever may appear at this one.
        return errno == ENOENT ? B_OK : B_IO_ERROR;
    }
    if (!S_ISREG(info.st_mode))
        return B_BAD_VALUE;
    resume.path = path;
    resume.offset = static_cast<uint64_t>(info.st_size);
    return B_OK;
}

bool DownloadRegistryHaiku::hasPendingDownloads() const
{
    ASSERT(RunLoop::isMain());
    return !m_downloads.empty();
}

DownloadRegistryHaiku::Entry* DownloadRegistryHaiku::entry(uint64_t identifier)
{
    auto found = m_downloads.find(identifier);
    return found == m_downloads.end() ? nullptr : found->second.get();
}

void DownloadRegistryHaiku::setObserver(Function<void(const DownloadRegistryEventHaiku&)>&& observer)
{
    ASSERT(RunLoop::isMain());
    m_observer = WTF::move(observer);
}

// "folder/name.txt": the folders, each made a safe name, are made in the
// download directory when the download starts writing.
static std::pair<String, String> splitRequestedFilename(const String& downloadDirectory, const String& requestedFilename)
{
    auto directory = downloadDirectory;
    auto filename = requestedFilename;
    if (!downloadDirectory.isEmpty() && filename.contains('/')) {
        auto parts = filename.split('/');
        filename = parts.isEmpty() ? String() : parts.takeLast();
        for (auto& part : parts) {
            if (part.isEmpty() || part == "."_s || part == ".."_s)
                continue;
            auto folder = String::fromUTF8(sanitizedDownloadFilename(BString(makeUTF8CString(part).legacyCStringPointer())).String());
            directory = FileSystem::pathByAppendingComponent(directory, folder);
        }
    }
    return { directory, filename };
}

void DownloadRegistryHaiku::setFailOnHTTPErrors(uint64_t identifier, bool fail)
{
    if (auto* item = entry(identifier))
        item->failOnHTTPError = fail;
}

void DownloadRegistryHaiku::setFilenameDeterminer(FilenameDeterminer&& determiner)
{
    m_filenameDeterminer = WTF::move(determiner);
}

void DownloadRegistryHaiku::registerDownload(DownloadProxy& download, const BMessenger& view, const String& requestedFilename, const Resume* resume,
    Destination choice)
{
    ASSERT(RunLoop::isMain());
    auto identifier = download.downloadID().toUInt64();
    if (auto* existing = entry(identifier)) {
        if (view.IsValid())
            existing->view = view;
        if (!requestedFilename.isEmpty() && existing->destination.isEmpty())
            existing->requestedFilename = requestedFilename;
        return;
    }
    auto [directory, filename] = splitRequestedFilename(m_directory, requestedFilename);
    auto item = std::make_unique<Entry>(download, m_listener, directory);
    item->view = view;
    item->requestedFilename = filename;
    item->choice = choice;
    if (resume)
        item->continues = resume->continues;
    if (resume && !resume->path.isEmpty()) {
        item->resume = *resume;
        item->destination = resume->path;
        item->currentSize = resume->offset;
        item->ownsFile = true;
    }
    auto* value = item.get();
    m_downloads.emplace(identifier, std::move(item));
    download.setClient(adoptRef(*new DownloadClientHaiku(weak_from_this())));
    auto delivered = notify(*value, B_WEBKIT_DOWNLOAD_STARTED);
    if (m_shuttingDown)
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_CANCELLED, B_CANCELED, "Download context closed"_s);
    else if (delivered != B_OK)
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, delivered, "Download listener is unavailable"_s);
    else if (value->directory.isEmpty())
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, B_NO_INIT, "Download directory is not configured"_s);
}

status_t DownloadRegistryHaiku::notify(Entry& item, uint32_t what, uint32_t result, const String& domain, int32_t error, const String& description)
{
    if (m_observer) {
        DownloadRegistryEventHaiku event;
        event.type = what == B_WEBKIT_DOWNLOAD_STARTED ? DownloadRegistryEventHaiku::Type::Started
            : what == B_WEBKIT_DOWNLOAD_FINISHED ? DownloadRegistryEventHaiku::Type::Finished : DownloadRegistryEventHaiku::Type::Progress;
        event.identifier = item.download->downloadID().toUInt64();
        event.url = item.download->request().url().string();
        event.finalURL = item.responseURL.isEmpty() ? event.url : item.responseURL;
        event.path = item.destination;
        event.mimeType = item.mimeType;
        event.currentSize = item.currentSize;
        event.expectedSize = item.expectedSize;
        event.result = result;
        event.error = error;
        event.errorDomain = domain;
        event.errorDescription = description;
        event.referrer = item.download->request().httpReferrer();
        event.validator = item.validator;
        event.resumed = item.resume.has_value();
        m_observer(event);
    }
    BMessage message(what);
    status_t status = B_OK;
    auto append = [&status](status_t result) {
        if (status == B_OK)
            status = result;
    };
    auto appendString = [&](const char* key, const String& value) {
        append(message.AddString(key, value.isEmpty() ? "" : makeUTF8CString(value).legacyCStringPointer()));
    };
    append(message.AddUInt64("identifier", item.download->downloadID().toUInt64()));
    appendString("url", item.responseURL.isEmpty() ? item.download->request().url().string() : item.responseURL);
    appendString("path", item.destination);
    appendString("filename", FileSystem::pathFileName(item.destination));
    append(message.AddUInt64("current_size", item.currentSize));
    append(message.AddInt64("expected_size", item.expectedSize));
    appendString("request_url", item.download->request().url().string());
    if (item.answered) {
        appendString("validator", item.validator);
        append(message.AddBool("accepts_ranges", item.acceptsRanges));
    }
    if (item.resumedFrom)
        append(message.AddUInt64("resumed_from", *item.resumedFrom));
    if (item.restarted)
        append(message.AddBool("restarted", true));
    if (item.continues)
        append(message.AddUInt64("continues", item.continues));
    if (item.view.IsValid())
        append(message.AddMessenger("view", item.view));
    if (what == B_WEBKIT_DOWNLOAD_FINISHED) {
        append(message.AddUInt32("result", result));
        appendString("error_domain", domain);
        append(message.AddInt32("error", error));
        appendString("error_description", description);
        append(message.AddBool("partial", item.partial));
    }
    if (status != B_OK)
        return status;
    // The receiving looper must not synchronously call back into WebKit. All
    // payloads are values; the registry does not expose an engine pointer.
    return item.target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

String DownloadRegistryHaiku::chooseDestination(const Entry& item, const String& suggestedFilename) const
{
    auto name = sanitizedDownloadFilename(BString(makeUTF8CString(suggestedFilename).legacyCStringPointer()));
    // This bound also avoids a UI-main-thread loop over an unbounded directory.
    for (uint32_t attempt = 0; attempt < 10000; ++attempt) {
        auto leaf = attempt ? downloadFilenameWithCounter(name, attempt - 1) : name;
        auto destination = FileSystem::pathByAppendingComponent(item.directory, String::fromUTF8(leaf.String()));
        bool reserved = false;
        for (const auto& [identifier, other] : m_downloads) {
            if (other.get() != &item && other->destination == destination) {
                reserved = true;
                break;
            }
        }
        if (reserved)
            continue;
        struct stat info;
        if (!lstat(makeUTF8CString(destination).legacyCStringPointer(), &info))
            continue;
        if (errno == ENOENT)
            return destination;
        return { };
    }
    return { };
}

void DownloadRegistryHaiku::decideDestination(DownloadProxy& download, const WebCore::ResourceResponse& response, const String& filename, CompletionHandler<void(AllowOverwrite, String&&)>&& completion)
{
    ASSERT(RunLoop::isMain());
    auto identifier = download.downloadID().toUInt64();
    auto* item = entry(identifier);
    if (!item || item->cancelling || m_shuttingDown) {
        completion(AllowOverwrite::No, { });
        return;
    }
    item->responseURL = response.url().string();
    item->mimeType = response.mimeType();
    item->expectedSize = response.expectedContentLength() < 0 ? -1 : response.expectedContentLength();
    item->validator = validatorOf(response);
    item->acceptsRanges = acceptsByteRanges(response);
    item->answered = true;
    if (item->resume) {
        // The network process appends a 206 answer from the asked offset to
        // the partial file and writes any other success over it.
        const auto& resume = *item->resume;
        auto status = response.httpStatusCode();
        String failure;
        bool complete = false;
        if (status == 206) {
            WebCore::ParsedContentRange range(response.httpHeaderField(WebCore::HTTPHeaderName::ContentRange));
            bool knownLength = range.isValid() && range.instanceLength() != WebCore::ParsedContentRange::unknownLength;
            if (!range.isValid() || static_cast<uint64_t>(range.firstBytePosition()) != resume.offset)
                failure = "The server sent a different part of the file"_s;
            else if (!resume.hasValidator && resume.expectedSize >= 0 && knownLength && range.instanceLength() != resume.expectedSize)
                failure = "The file changed on the server"_s;
            else {
                item->resumedFrom = resume.offset;
                item->currentSize = resume.offset;
                if (knownLength)
                    item->expectedSize = range.instanceLength();
                else if (item->expectedSize >= 0)
                    item->expectedSize += resume.offset;
            }
        } else if (status == 416 && resume.offset && unsatisfiedRangeLength(response) == resume.offset) {
            // The partial file was the whole file already.
            complete = true;
            item->currentSize = resume.offset;
            item->expectedSize = resume.offset;
        } else if (status >= 200 && status < 300) {
            item->resumedFrom = 0;
            item->restarted = resume.offset > 0;
            item->currentSize = 0;
        } else
            failure = makeString("The server could not continue the download (HTTP "_s, status, ')');
        if (complete || !failure.isNull()) {
            completion(AllowOverwrite::No, { });
            requestCancel(identifier, complete ? B_WEBKIT_DOWNLOAD_SUCCEEDED : B_WEBKIT_DOWNLOAD_FAILED, complete ? B_OK : B_ERROR, failure, true);
            return;
        }
        completion(AllowOverwrite::Yes, String { item->destination });
        return;
    }
    if (item->failOnHTTPError && response.httpStatusCode() >= 400) {
        // As Chrome and Firefox do with an extension's download: interrupted
        // (SERVER_*), not the error page saved.
        auto status = response.httpStatusCode();
        completion(AllowOverwrite::No, { });
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, static_cast<int32_t>(status), makeString("The server answered with HTTP "_s, status), false);
        if (auto* cancelled = entry(identifier))
            cancelled->cancelDomain = "HTTP"_s;
        return;
    }
    auto suggested = item->requestedFilename.isEmpty() ? filename : item->requestedFilename;
    if (m_filenameDeterminer && !item->filenameDetermined && item->destination.isEmpty()) {
        // Held until the host answers; the network process waits for it.
        item->filenameDetermined = true;
        m_filenameDeterminer(identifier, String::fromUTF8(sanitizedDownloadFilename(BString(makeUTF8CString(suggested).legacyCStringPointer())).String()),
            [weakThis = weak_from_this(), identifier, download = Ref { download }, response = WebCore::ResourceResponse { response }, filename, completion = WTF::move(completion)](String name, std::optional<Destination> choice) mutable {
                auto registry = weakThis.lock();
                auto* item = registry ? registry->entry(identifier) : nullptr;
                if (!item || item->cancelling) {
                    completion(AllowOverwrite::No, { });
                    return;
                }
                if (!name.isEmpty()) {
                    auto [directory, requested] = splitRequestedFilename(registry->m_directory, name);
                    if (!requested.isEmpty()) {
                        item->directory = directory;
                        item->requestedFilename = requested;
                    }
                }
                if (choice)
                    item->choice = *choice;
                registry->decideDestination(download, response, filename, WTF::move(completion));
            });
        return;
    }
    if (item->destination.isEmpty() && item->directory != m_directory && !FileSystem::makeAllDirectories(item->directory)) {
        completion(AllowOverwrite::No, { });
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, B_IO_ERROR, "Could not make the download's folder"_s);
        return;
    }
    if (item->destination.isEmpty() && item->choice != Destination::Unique) {
        auto name = String::fromUTF8(sanitizedDownloadFilename(BString(makeUTF8CString(suggested).legacyCStringPointer())).String());
        auto named = FileSystem::pathByAppendingComponent(item->directory, name);
        bool taken = FileSystem::fileExists(named);
        bool reserved = std::ranges::any_of(m_downloads, [&](auto& other) { return other.second.get() != item && other.second->destination == named; });
        if (item->choice == Destination::Ask || (item->choice == Destination::Prompt && (taken || reserved))) {
            if (askDestination(*item, name, WTF::move(completion)))
                return;
        } else if (item->choice == Destination::Overwrite && !reserved && !name.isEmpty()) {
            // As asked (Chrome's conflictAction "overwrite"); never a file
            // another download of this browser is writing.
            item->destination = named;
            completion(AllowOverwrite::Yes, String { item->destination });
            return;
        }
    }
    if (item->destination.isEmpty())
        item->destination = chooseDestination(*item, suggested);
    if (item->destination.isEmpty()) {
        completion(AllowOverwrite::No, { });
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, B_IO_ERROR, "Could not choose an unused download destination"_s);
        return;
    }
    // The NetworkProcess performs the actual O_EXCL open; a competing external
    // creation fails safely. Never pre-create this path or permit overwrite.
    completion(AllowOverwrite::No, String { item->destination });
}

bool DownloadRegistryHaiku::askDestination(Entry& item, const String& suggestedFilename, CompletionHandler<void(AllowOverwrite, String&&)>&& completion)
{
    BMessage message(B_WEBKIT_DOWNLOAD_DESTINATION);
    auto add = [&](const char* key, const String& value) {
        return message.AddString(key, value.isEmpty() ? "" : makeUTF8CString(value).legacyCStringPointer()) == B_OK;
    };
    if (message.AddUInt64("identifier", item.download->downloadID().toUInt64()) != B_OK
        || !add("suggested_filename", suggestedFilename) || !add("directory", item.directory)
        || !add("url", item.responseURL.isEmpty() ? item.download->request().url().string() : item.responseURL)
        || (item.view.IsValid() && message.AddMessenger("view", item.view) != B_OK))
        return false;
    item.pendingDestination = WTF::move(completion);
    if (item.target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) == B_OK)
        return true;
    // No one to ask: the caller picks a free name.
    completion = std::exchange(item.pendingDestination, nullptr);
    return false;
}

void DownloadRegistryHaiku::setDestination(uint64_t identifier, const String& path)
{
    ASSERT(RunLoop::isMain());
    auto* item = entry(identifier);
    if (!item || !item->pendingDestination)
        return;
    if (path.isEmpty()) {
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_CANCELLED, B_CANCELED, "Download cancelled"_s);
        return;
    }
    auto folder = FileSystem::parentPath(path);
    if (!path.startsWith('/') || FileSystem::pathFileName(path).isEmpty() || !FileSystem::fileTypeFollowingSymlinks(folder)
        || *FileSystem::fileTypeFollowingSymlinks(folder) != FileSystem::FileType::Directory) {
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, B_BAD_VALUE, "The chosen destination is not in a folder"_s);
        return;
    }
    item->destination = path;
    // The user chose this file, knowing it may exist.
    std::exchange(item->pendingDestination, nullptr)(AllowOverwrite::Yes, String { path });
}

void DownloadRegistryHaiku::didCreateDestination(DownloadProxy& download, const String& path)
{
    ASSERT(RunLoop::isMain());
    auto identifier = download.downloadID().toUInt64();
    auto* item = entry(identifier);
    if (!item || item->cancelling)
        return;
    item->destination = path;
    item->ownsFile = true;
    auto result = notify(*item, B_WEBKIT_DOWNLOAD_PROGRESS);
    if (result != B_OK)
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, result, "Download listener is unavailable"_s);
}

void DownloadRegistryHaiku::didReceiveData(DownloadProxy& download, uint64_t bytes)
{
    ASSERT(RunLoop::isMain());
    auto identifier = download.downloadID().toUInt64();
    auto* item = entry(identifier);
    if (!item || item->cancelling)
        return;
    if (bytes > std::numeric_limits<uint64_t>::max() - item->currentSize) {
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, B_BAD_DATA, "Download byte count overflow"_s);
        return;
    }
    item->currentSize += bytes;
    auto now = MonotonicTime::now();
    if (item->lastProgress && now - item->lastProgress < 100_ms)
        return;
    item->lastProgress = now;
    auto result = notify(*item, B_WEBKIT_DOWNLOAD_PROGRESS);
    if (result != B_OK)
        requestCancel(identifier, B_WEBKIT_DOWNLOAD_FAILED, result, "Download listener is unavailable"_s);
}

void DownloadRegistryHaiku::finish(uint64_t identifier, uint32_t result, const String& domain, int32_t error, const String& description)
{
    ASSERT(RunLoop::isMain());
    // Remove first: reentrancy and late finish/failure/cancel completions cannot
    // emit another terminal notification or release the same entry twice.
    auto found = m_downloads.find(identifier);
    if (found == m_downloads.end())
        return;
    auto item = std::move(found->second);
    m_downloads.erase(found);
    if (auto pending = std::exchange(item->pendingDestination, nullptr))
        pending(AllowOverwrite::No, { });
    // The network process leaves an incomplete file where it was: a paused
    // download continues in it, so may a failed one if the host wants that.
    if (item->ownsFile && !item->destination.isEmpty() && result != B_WEBKIT_DOWNLOAD_SUCCEEDED) {
        bool keep = result == B_WEBKIT_DOWNLOAD_PAUSED || item->keepFile
            || (result == B_WEBKIT_DOWNLOAD_FAILED && m_keepFailedDownloads);
        if (keep)
            item->partial = FileSystem::fileExists(item->destination);
        else
            FileSystem::deleteFile(item->destination);
    }
    notify(*item, B_WEBKIT_DOWNLOAD_FINISHED, result, domain, error, description);
}

void DownloadRegistryHaiku::didFinish(DownloadProxy& download)
{
    ASSERT(RunLoop::isMain());
    auto identifier = download.downloadID().toUInt64();
    auto* item = entry(identifier);
    if (!item)
        return;
    if (!item->cancelIssued) {
        // The engine completed before the queued cancellation ran. Its completed
        // file and success win; the queued request will find no entry.
        finish(identifier, B_WEBKIT_DOWNLOAD_SUCCEEDED);
        return;
    }
    // Completion can race an already-issued cancellation. Preserve the observed
    // success, but retain the entry until the cancellation reply removes the
    // proxy from DownloadProxyMap. HasPendingDownloads stays true meanwhile.
    item->cancelResult = B_WEBKIT_DOWNLOAD_SUCCEEDED;
    item->cancelDomain = { };
    item->cancelError = B_OK;
    item->cancelDescription = { };
}

void DownloadRegistryHaiku::didFail(DownloadProxy& download, const WebCore::ResourceError& error)
{
    ASSERT(RunLoop::isMain());
    auto identifier = download.downloadID().toUInt64();
    auto* item = entry(identifier);
    if (!item)
        return;
    if (!item->cancelIssued) {
        finish(identifier, B_WEBKIT_DOWNLOAD_FAILED, error.domain(), error.errorCode(), error.localizedDescription());
        return;
    }
    item->cancelResult = B_WEBKIT_DOWNLOAD_FAILED;
    item->cancelDomain = error.domain();
    item->cancelError = error.errorCode();
    item->cancelDescription = error.localizedDescription();
}

void DownloadRegistryHaiku::processDidCrash(DownloadProxy& download)
{
    ASSERT(RunLoop::isMain());
    // Release our proxy reference during invalidation. Holding it until a later
    // cancellation reply could let DownloadProxy try to remove it from the
    // already-cleared DownloadProxyMap. A crash is a failure, even after a user
    // requested cancellation; it does not prove that a partial file was removed.
    finish(download.downloadID().toUInt64(), B_WEBKIT_DOWNLOAD_FAILED, "HaikuDownload"_s, B_ERROR, "Download network process exited"_s);
}

void DownloadRegistryHaiku::requestCancel(uint64_t identifier, uint32_t result, int32_t error, const String& description, bool keepFile)
{
    ASSERT(RunLoop::isMain());
    auto* item = entry(identifier);
    if (!item || item->cancelling)
        return;
    item->cancelling = true;
    item->keepFile = keepFile;
    // A download waiting for its destination writes nothing.
    if (auto pending = std::exchange(item->pendingDestination, nullptr))
        pending(AllowOverwrite::No, { });
    item->cancelResult = result;
    item->cancelError = error;
    item->cancelDescription = description;
    if (result == B_WEBKIT_DOWNLOAD_SUCCEEDED)
        item->cancelDomain = { };
    // Defer the map mutation out of download callbacks, in particular the
    // DownloadProxyMap::invalidate iteration used during process shutdown.
    RunLoop::mainSingleton().dispatch([registry = shared_from_this(), identifier] {
        auto* item = registry->entry(identifier);
        if (!item)
            return;
        item->cancelIssued = true;
        item->download->cancel([registry, identifier](API::Data*) {
            auto* item = registry->entry(identifier);
            if (!item)
                return;
            registry->finish(identifier, item->cancelResult, item->cancelDomain, item->cancelError, item->cancelDescription);
        });
    });
}

void DownloadRegistryHaiku::cancel(uint64_t identifier)
{
    requestCancel(identifier, B_WEBKIT_DOWNLOAD_CANCELLED, B_CANCELED, "Download cancelled"_s);
}

void DownloadRegistryHaiku::cancelAll()
{
    ASSERT(RunLoop::isMain());
    for (const auto& [identifier, item] : m_downloads)
        cancel(identifier);
}

void DownloadRegistryHaiku::pause(uint64_t identifier)
{
    requestCancel(identifier, B_WEBKIT_DOWNLOAD_PAUSED, B_INTERRUPTED, "Download paused"_s, true);
}

void DownloadRegistryHaiku::pauseAll()
{
    ASSERT(RunLoop::isMain());
    for (const auto& [identifier, item] : m_downloads)
        pause(identifier);
}

void DownloadRegistryHaiku::shutdown()
{
    ASSERT(RunLoop::isMain());
    m_shuttingDown = true;
    cancelAll();
}

} // namespace WebKit
