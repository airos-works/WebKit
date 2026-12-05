/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#if !PLATFORM(HAIKU)
#include "ExtensionActionPopupWPE.h"
#endif
#include "DownloadRegistryHaiku.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionPackageFamily.h"
#include "WebProcessProxy.h"
#include "WebsiteDataStore.h"
#include "WebExtensionController.h"
#include "WebExtensionDownloadsHaiku.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include "WebPageProxy.h"
#include "WebKitContext.h"
#if PLATFORM(HAIKU)
#include <Bitmap.h>
#include <BitmapStream.h>
#include <DataIO.h>
#include <Entry.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Roster.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>
#endif
#include <WebCore/FormData.h>
#include <WebCore/HTTPParsers.h>
#include <WebCore/ResourceRequest.h>
#include <wtf/Box.h>
#include <wtf/FileSystem.h>
#include <wtf/text/Base64.h>
#include <wtf/text/MakeString.h>

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/downloads

bool WebExtensionContext::isDownloadsMessageAllowed(IPC::Decoder& message)
{
    return isLoadedAndPrivilegedMessage(message) && hasPermission(WebExtensionPermission::downloads());
}

static std::optional<uint64_t> toDownloadIdentifier(double identifier)
{
    if (!std::isfinite(identifier) || std::trunc(identifier) != identifier || identifier < 1 || identifier > static_cast<double>(1ull << 53))
        return std::nullopt;
    return static_cast<uint64_t>(identifier);
}

static RefPtr<JSON::Object> parseObject(const String& json)
{
    RefPtr value = JSON::Value::parseJSON(json);
    return value ? value->asObject() : nullptr;
}

#if !PLATFORM(HAIKU)
// The app opens a downloaded file, or shows the downloads (Android has no
// folders to show): summitDownloadOpenWPE.
static std::expected<void, String> askEmbedderToOpen(const String& operation, const String& path)
{
    NativeBrowserCommand message(summitDownloadOpenWPE);
    if (message.AddString("operation", operation) != B_OK || message.AddString("path", path) != B_OK
        || NativeBrowserTarget { downloadsTargetWPE }.SendMessage(&message) != B_OK)
        return makeUnexpected("The browser could not open it"_s);
    return { };
}
#endif

static std::expected<void, String> openFolder(const String& path)
{
#if !PLATFORM(HAIKU)
    return askEmbedderToOpen("show"_s, path);
#else
    BEntry entry(makeUTF8CString(path).legacyCStringPointer(), true);
    entry_ref reference;
    if (entry.InitCheck() != B_OK || !entry.IsDirectory() || entry.GetRef(&reference) != B_OK)
        return makeUnexpected("The folder does not exist"_s);
    // Tracker opens a window for the folder. A running Tracker receives the
    // reference and answers B_ALREADY_RUNNING.
    auto status = be_roster->Launch(&reference);
    if (status != B_OK && status != B_ALREADY_RUNNING)
        return makeUnexpected("The folder could not be opened"_s);
    return { };
#endif
}

void WebExtensionContext::downloadsDownload(WebPageProxyIdentifier webPageProxyIdentifier, String&& optionsJSON, CompletionHandler<void(std::expected<double, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "downloads.download()"_s;
    auto fail = [&](const String& key, const String& reason) {
        completionHandler(toWebExtensionError(apiName, key, reason));
    };

    RefPtr controller = extensionController();
    RefPtr options = parseObject(optionsJSON);
    if (!controller || !options) {
        fail(nullString(), "the options are invalid"_s);
        return;
    }

    static constexpr ASCIILiteral knownKeys[] { "url"_s, "filename"_s, "conflictAction"_s, "saveAs"_s, "method"_s, "headers"_s, "body"_s, "incognito"_s, "allowHttpErrors"_s, "cookieStoreId"_s };
    for (auto& entry : *options) {
        if (std::ranges::find(knownKeys, entry.key) == std::end(knownKeys)) {
            fail(nullString(), makeString("the property '"_s, entry.key, "' is not supported"_s));
            return;
        }
    }
    auto member = [&](ASCIILiteral key) -> RefPtr<JSON::Value> {
        RefPtr value = options->getValue(key);
        return value && !value->isNull() ? value : nullptr;
    };

    // Relative URLs resolve against the extension, as in other browsers.
    RefPtr urlValue = member("url"_s);
    auto urlString = urlValue ? urlValue->asString() : String();
    URL url { baseURL(), urlString };
    if (urlString.isEmpty() || !url.isValid()) {
        fail("url"_s, "it must be a valid URL"_s);
        return;
    }
    if (url.protocolIsBlob()) {
        // Only the extension's own blobs; they are resolved against the
        // origin of the calling extension page.
        auto ownPrefix = makeString("blob:"_s, baseURL().protocol(), "://"_s, baseURL().host(), '/');
        if (!url.string().startsWith(ownPrefix)) {
            fail("url"_s, "a blob URL must belong to this extension"_s);
            return;
        }
    } else if (!url.protocolIsInHTTPFamily() && !url.protocolIsData()) {
        fail("url"_s, "only http, https, data and this extension's blob URLs can be downloaded"_s);
        return;
    }

    String filename;
    if (RefPtr value = member("filename"_s)) {
        filename = value->asString();
        // Chrome and Firefox reject absolute paths and back-references.
        if (filename.isEmpty() || filename.startsWith('/') || filename.contains('\0') || filename.contains('\\')) {
            fail("filename"_s, "it must be a non-empty relative path"_s);
            return;
        }
        for (auto component : StringView(filename).split('/')) {
            if (component == ".."_s || component == "."_s) {
                fail("filename"_s, "it must not contain '.' or '..' components"_s);
                return;
            }
        }
        // Folders in it are made in the download directory, as in Chrome.
        if (filename.endsWith('/')) {
            fail("filename"_s, "it must name a file"_s);
            return;
        }
    }

    // Where it goes: a free name (uniquify), the name itself (overwrite), or
    // the user chooses in a save panel: when the name is taken (prompt) or
    // always (saveAs).
    auto destination = DownloadRegistryHaiku::Destination::Unique;
    if (RefPtr value = member("conflictAction"_s)) {
        auto action = value->asString();
        if (action != "uniquify"_s && action != "overwrite"_s && action != "prompt"_s) {
            fail("conflictAction"_s, "it must be 'uniquify', 'overwrite' or 'prompt'"_s);
            return;
        }
        if (action == "overwrite"_s)
            destination = DownloadRegistryHaiku::Destination::Overwrite;
        else if (action == "prompt"_s)
            destination = DownloadRegistryHaiku::Destination::Prompt;
    }
    for (auto key : { "saveAs"_s, "allowHttpErrors"_s }) {
        if (RefPtr value = member(key); value && !value->asBoolean()) {
            fail(key, "it must be a boolean"_s);
            return;
        }
    }
    if (RefPtr value = member("saveAs"_s); value && *value->asBoolean())
        destination = DownloadRegistryHaiku::Destination::Ask;
    if (RefPtr value = member("incognito"_s)) {
        auto incognito = value->asBoolean();
        if (!incognito) {
            fail("incognito"_s, "it must be a boolean"_s);
            return;
        }
        if (*incognito && controller->storageIsPersistent()) {
            fail("incognito"_s, "private downloads must be started from a private browsing context"_s);
            return;
        }
    }

    // Firefox: the cookies of a container (or of private browsing) for the
    // request; the item remembers the store.
    RefPtr<WebsiteDataStore> dataStore;
    String cookieStoreIdentifier;
    if (RefPtr value = member("cookieStoreId"_s)) {
        auto string = value->asString();
        auto sessionID = string.isNull() ? std::nullopt : parseWebExtensionCookieStoreIdentifier(string);
        dataStore = sessionID ? controller->websiteDataStore(*sessionID) : nullptr;
        if (!dataStore) {
            fail("cookieStoreId"_s, "it is not a valid cookie store identifier"_s);
            return;
        }
        if (!dataStore->isPersistent() && !hasAccessToPrivateData()) {
            fail("cookieStoreId"_s, "this extension has no access to private browsing"_s);
            return;
        }
        cookieStoreIdentifier = webExtensionCookieStoreIdentifier(*sessionID, WebExtensionPackageFamily::Firefox);
    }
    bool allowHTTPErrors = false;
    if (RefPtr value = member("allowHttpErrors"_s))
        allowHTTPErrors = value->asBoolean().value_or(false);

    WebCore::ResourceRequest request { URL { url } };
    if (RefPtr value = member("method"_s)) {
        auto method = value->asString();
        if (method != "GET"_s && method != "POST"_s) {
            fail("method"_s, "it must be 'GET' or 'POST'"_s);
            return;
        }
        request.setHTTPMethod(method);
    }
    if (RefPtr value = member("headers"_s)) {
        RefPtr headers = value->asArray();
        if (!headers) {
            fail("headers"_s, "it must be an array of {name, value} objects"_s);
            return;
        }
        for (Ref header : *headers) {
            RefPtr object = header->asObject();
            auto name = object ? object->getString("name"_s) : String();
            auto headerValue = object ? object->getString("value"_s) : String();
            if (name.isNull() || headerValue.isNull() || !WebCore::isValidHTTPToken(name) || !WebCore::isValidHTTPHeaderValue(headerValue)) {
                fail("headers"_s, "it must be an array of valid {name, value} objects"_s);
                return;
            }
            if (WebCore::isForbiddenHeader(name, headerValue)) {
                fail("headers"_s, makeString("the header '"_s, name, "' is not allowed"_s));
                return;
            }
            request.addHTTPHeaderField(name, headerValue);
        }
    }
    if (RefPtr value = member("body"_s)) {
        auto body = value->asString();
        if (body.isNull() || request.httpMethod() != "POST"_s) {
            fail("body"_s, "it must be a string and requires the POST method"_s);
            return;
        }
        request.setHTTPBody(WebCore::FormData::create(makeUTF8CString(body).span()));
    }

    // Start the transfer as the calling extension page. That page owns the
    // blob URLs it created; a page of another extension or a web page is refused.
    RefPtr<WebPageProxy> initiatingPage;
    enumerateExtensionPages([&](WebPageProxy& page, bool& stop) {
        if (page.identifier() == webPageProxyIdentifier) {
            initiatingPage = &page;
            stop = true;
        }
    });
    if (!initiatingPage) {
        fail(nullString(), "downloads can be started only from this extension's pages"_s);
        return;
    }

    auto result = controller->nativeDownloads().start(*this, *initiatingPage, WTF::move(request), filename, static_cast<uint8_t>(destination), allowHTTPErrors, dataStore.get(), cookieStoreIdentifier);
    if (!result) {
        fail(nullString(), result.error());
        return;
    }
    completionHandler(static_cast<double>(*result));
}

void WebExtensionContext::downloadsSearch(String&& queryJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "downloads.search()"_s;
    RefPtr controller = extensionController();
    RefPtr query = parseObject(queryJSON);
    if (!controller || !query) {
        completionHandler(toWebExtensionError(apiName, "query"_s, "it must be an object"_s));
        return;
    }
    auto result = controller->nativeDownloads().search(*query);
    if (!result) {
        completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
        return;
    }
    completionHandler(result.value()->toJSONString());
}

void WebExtensionContext::downloadsErase(String&& queryJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "downloads.erase()"_s;
    RefPtr controller = extensionController();
    RefPtr query = parseObject(queryJSON);
    if (!controller || !query) {
        completionHandler(toWebExtensionError(apiName, "query"_s, "it must be an object"_s));
        return;
    }
    auto result = controller->nativeDownloads().erase(*query);
    if (!result) {
        completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
        return;
    }
    Ref identifiers = JSON::Array::create();
    for (auto identifier : *result)
        identifiers->pushDouble(static_cast<double>(identifier));
    completionHandler(identifiers->toJSONString());
}

void WebExtensionContext::downloadsCancel(double downloadIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "downloads.cancel()"_s;
    RefPtr controller = extensionController();
    auto identifier = toDownloadIdentifier(downloadIdentifier);
    if (!controller || !identifier) {
        completionHandler(toWebExtensionError(apiName, "downloadId"_s, "it is not a valid download identifier"_s));
        return;
    }
    auto result = controller->nativeDownloads().cancel(*identifier);
    if (!result) {
        completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
        return;
    }
    completionHandler({ });
}

void WebExtensionContext::downloadsShow(double downloadIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "downloads.show()"_s;
    RefPtr controller = extensionController();
    auto identifier = toDownloadIdentifier(downloadIdentifier);
    if (!controller || !identifier) {
        completionHandler(toWebExtensionError(apiName, "downloadId"_s, "it is not a valid download identifier"_s));
        return;
    }
    auto path = controller->nativeDownloads().pathForShow(*identifier);
    if (!path) {
        completionHandler(toWebExtensionError(apiName, nullString(), path.error()));
        return;
    }
    // Tracker shows the containing folder; the file is not selected.
    if (auto result = openFolder(FileSystem::parentPath(*path)); !result) {
        completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
        return;
    }
    completionHandler({ });
}

void WebExtensionContext::downloadsShowDefaultFolder(CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "downloads.showDefaultFolder()"_s;
    RefPtr controller = extensionController();
    auto directory = controller ? controller->nativeDownloads().directory() : String();
    if (directory.isEmpty()) {
        completionHandler(toWebExtensionError(apiName, nullString(), "the browser has no download directory configured"_s));
        return;
    }
    if (auto result = openFolder(directory); !result) {
        completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
        return;
    }
    completionHandler({ });
}

// The file's Tracker icon as a PNG data: URL.
static std::expected<String, String> fileIconURL(const String& path, int size)
{
#if !PLATFORM(HAIKU)
    UNUSED_PARAM(path);
    UNUSED_PARAM(size);
    return makeUnexpected("The file has no icon"_s);
#else
    BNode node(makeUTF8CString(path).legacyCStringPointer());
    BNodeInfo info(&node);
    if (node.InitCheck() != B_OK || info.InitCheck() != B_OK)
        return makeUnexpected("The downloaded file no longer exists"_s);
    auto* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
    if (bitmap->InitCheck() != B_OK || info.GetTrackerIcon(bitmap, static_cast<icon_size>(size)) != B_OK) {
        delete bitmap;
        return makeUnexpected("The file has no icon"_s);
    }
    BBitmapStream stream(bitmap);
    BMallocIO png;
    auto* roster = BTranslatorRoster::Default();
    auto status = roster ? roster->Translate(&stream, nullptr, nullptr, &png, B_PNG_FORMAT) : B_NO_INIT;
    stream.DetachBitmap(&bitmap);
    delete bitmap;
    if (status != B_OK || !png.BufferLength())
        return makeUnexpected("The icon could not be encoded"_s);
    std::span bytes { static_cast<const uint8_t*>(png.Buffer()), png.BufferLength() };
    return makeString("data:image/png;base64,"_s, base64EncodeToString(bytes));
#endif
}

void WebExtensionContext::downloadsItemAction(String&& action, double downloadIdentifier, String&& optionsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/downloads
    static constexpr ASCIILiteral actions[] { "pause"_s, "resume"_s, "open"_s, "removeFile"_s, "acceptDanger"_s, "getFileIcon"_s, "setUiOptions"_s };
    auto known = std::ranges::find(actions, action);
    if (known == std::end(actions)) {
        completionHandler(toWebExtensionError("downloads"_s, nullString(), "the action is not supported"_s));
        return;
    }
    if (action == "setUiOptions"_s) {
        // Chrome's downloads.ui permission; the browser keeps it per extension.
        static constexpr auto apiName = "downloads.setUiOptions()"_s;
        RefPtr options = parseObject(optionsJSON);
        RefPtr enabled = options ? options->getValue("enabled"_s) : nullptr;
        if (!hasPermission("downloads.ui"_s)) {
            completionHandler(toWebExtensionError(apiName, nullString(), "it requires the 'downloads.ui' permission"_s));
            return;
        }
        if (!enabled || !enabled->asBoolean()) {
            completionHandler(toWebExtensionError(apiName, "options"_s, "it must have a boolean 'enabled'"_s));
            return;
        }
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        if (message.AddUInt32("command", B_WEBKIT_BROWSER_DOWNLOADS_UI) != B_OK || message.AddBool("enabled", *enabled->asBoolean()) != B_OK) {
            completionHandler(toWebExtensionError(apiName, nullString(), "out of memory"_s));
            return;
        }
        sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [completionHandler = WTF::move(completionHandler)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                completionHandler(makeUnexpected(result.error()));
                return;
            }
            completionHandler(String { emptyString() });
        });
        return;
    }
    auto apiName = makeString("downloads."_s, *known, "()"_s);
    RefPtr controller = extensionController();
    auto identifier = toDownloadIdentifier(downloadIdentifier);
    if (!controller || !identifier) {
        completionHandler(toWebExtensionError(apiName, "downloadId"_s, "it is not a valid download identifier"_s));
        return;
    }
    auto& downloads = controller->nativeDownloads();
    auto reply = [&](std::expected<void, String>&& result) {
        if (!result) {
            completionHandler(toWebExtensionError(apiName, nullString(), result.error()));
            return;
        }
        completionHandler(String { emptyString() });
    };

    if (action == "pause"_s)
        return reply(downloads.pause(*identifier));
    if (action == "resume"_s)
        return reply(downloads.resume(*identifier));
    if (action == "removeFile"_s)
        return reply(downloads.removeFile(*identifier));
    if (action == "acceptDanger"_s)
        return reply(downloads.acceptDanger(*identifier));

    if (action == "open"_s) {
        // Chrome and Firefox ask for this permission besides "downloads".
        if (!hasPermission("downloads.open"_s)) {
            completionHandler(toWebExtensionError(apiName, nullString(), "it requires the 'downloads.open' permission"_s));
            return;
        }
        auto path = downloads.completedFile(*identifier);
        if (!path) {
            completionHandler(toWebExtensionError(apiName, nullString(), path.error()));
            return;
        }
#if !PLATFORM(HAIKU)
        if (auto result = askEmbedderToOpen("open"_s, *path); !result) {
#else
        // The file opens in its preferred application, as from Tracker.
        BEntry entry(makeUTF8CString(*path).legacyCStringPointer());
        entry_ref reference;
        auto status = entry.GetRef(&reference);
        if (status == B_OK)
            status = be_roster->Launch(&reference);
        if (status != B_OK && status != B_ALREADY_RUNNING) {
#endif
            completionHandler(toWebExtensionError(apiName, nullString(), "the file could not be opened"_s));
            return;
        }
        completionHandler(String { emptyString() });
        return;
    }

    // getFileIcon({size}): 16 or 32 pixels, 32 by default.
    int size = 32;
    if (RefPtr options = parseObject(optionsJSON)) {
        if (RefPtr value = options->getValue("size"_s)) {
            auto number = value->asDouble();
            if (!number || (*number != 16 && *number != 32)) {
                completionHandler(toWebExtensionError(apiName, "size"_s, "it must be 16 or 32"_s));
                return;
            }
            size = static_cast<int>(*number);
        }
    }
    auto path = downloads.pathForShow(*identifier);
    if (!path) {
        completionHandler(toWebExtensionError(apiName, nullString(), path.error()));
        return;
    }
#if !PLATFORM(HAIKU)
    // The desktop's icon for the file's type, which the browser draws: the
    // DOWNLOADS_UI command with icon_path and size, answered {"dataURL"}.
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_DOWNLOADS_UI) != B_OK || message.AddString("icon_path", *path) != B_OK
        || message.AddInt32("size", size) != B_OK) {
        completionHandler(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [apiName, completionHandler = WTF::move(completionHandler)](std::expected<String, WebExtensionError>&& result) mutable {
        if (!result) {
            completionHandler(makeUnexpected(result.error()));
            return;
        }
        RefPtr value = JSON::Value::parseJSON(*result);
        RefPtr object = value ? value->asObject() : nullptr;
        auto dataURL = object ? object->getString("dataURL"_s) : String();
        if (!dataURL.startsWith("data:image/"_s)) {
            completionHandler(toWebExtensionError(apiName, nullString(), "The file has no icon"_s));
            return;
        }
        completionHandler(JSON::Value::create(dataURL)->toJSONString());
    });
    return;
#endif
    auto icon = fileIconURL(*path, size);
    if (!icon) {
        completionHandler(toWebExtensionError(apiName, nullString(), icon.error()));
        return;
    }
    completionHandler(JSON::Value::create(*icon)->toJSONString());
}

void WebExtensionContext::determineDownloadFilenameHaiku(const String& itemJSON, CompletionHandler<void(String&&)>&& completion)
{
    constexpr auto type = WebExtensionEventListenerType::DownloadsOnDeterminingFilename;
    auto loadIdentifier = privilegedIdentifier();
    // The background owes the answer: it stays loaded until it suggests.
    auto tracked = trackBackgroundTaskHaiku(WTF::move(completion));
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, itemJSON, loadIdentifier, completion = WTF::move(tracked)]() mutable {
        if (!isLoaded() || privilegedIdentifier() != loadIdentifier || !hasPermission(WebExtensionPermission::downloads())) {
            completion({ });
            return;
        }
        auto targets = processes(type, WebExtensionContentWorldType::Main);
        if (targets.isEmpty()) {
            completion({ });
            return;
        }
        // The first suggestion answers; processes without one answer empty.
        auto pending = Box<size_t>::create(targets.size());
        auto shared = Box<CompletionHandler<void(String&&)>>::create(WTF::move(completion));
        for (auto& process : targets) {
            process->sendWithAsyncReply(Messages::WebExtensionContextProxy::DispatchDownloadsDeterminingFilenameHaiku(itemJSON), [pending, shared](String&& suggestion) {
                --*pending;
                if (!*shared)
                    return;
                if (!suggestion.isEmpty() || !*pending)
                    (*shared)(WTF::move(suggestion));
            }, identifier());
        }
    });
}

void WebExtensionContext::fireDownloadsEventIfNeeded(WebExtensionEventListenerType type, const String& argumentJSON)
{
    auto loadIdentifier = privilegedIdentifier();
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, type, argumentJSON, loadIdentifier] {
        if (!isLoaded() || privilegedIdentifier() != loadIdentifier || !hasPermission(WebExtensionPermission::downloads()))
            return;
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchDownloadsEvent(type, argumentJSON));
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
