/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionDownloadsHaiku.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "APIPageConfiguration.h"
#include "DownloadProxy.h"
#include "DownloadRegistryHaiku.h"
#if !PLATFORM(HAIKU)
#include "APIDownloadClient.h"
#endif
#include "WebExtension.h"
#include "WebExtensionContext.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionPackageFamily.h"
#include "WebProcessProxy.h"
#include "WebExtensionController.h"
#include "WebExtensionPermission.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebsiteDataStore.h"
#include <JavaScriptCore/RegularExpression.h>
#include <WebCore/ResourceRequest.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <sys/stat.h>
#include <tuple>
#include <wtf/NeverDestroyed.h>
#include <wtf/DateMath.h>
#include <wtf/FileSystem.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>
#include <wtf/URL.h>

namespace WebKit {

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebExtensionDownloadsHaiku);

// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/downloads
static constexpr auto stateInProgress = "in_progress"_s;
static constexpr auto stateInterrupted = "interrupted"_s;
static constexpr auto stateComplete = "complete"_s;
static constexpr size_t defaultSearchLimit = 1000;
// The newest items the saved history keeps.
static constexpr size_t maximumSavedItems = 5000;

WebExtensionDownloadsHaiku& WebExtensionController::nativeDownloads()
{
    if (!m_nativeDownloads)
        m_nativeDownloads = makeUnique<WebExtensionDownloadsHaiku>(*this);
    return *m_nativeDownloads;
}

static String isoTime(WallTime time)
{
    double milliseconds = std::floor(time.secondsSinceEpoch().milliseconds());
    time_t seconds = static_cast<time_t>(std::floor(milliseconds / 1000));
    struct tm parts { };
    if (!gmtime_r(&seconds, &parts))
        return emptyString();
    char buffer[32];
    if (!strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &parts))
        return emptyString();
    auto remainder = static_cast<unsigned>(milliseconds - static_cast<double>(seconds) * 1000);
    return makeString(String::fromLatin1(buffer), '.', pad('0', 3, remainder), 'Z');
}

static bool fileExists(const String& path)
{
    struct stat info;
    return !path.isEmpty() && !stat(makeUTF8CString(path).legacyCStringPointer(), &info) && S_ISREG(info.st_mode);
}

WebExtensionDownloadsHaiku::WebExtensionDownloadsHaiku(WebExtensionController& controller)
    : m_controller(controller)
{
}

WebExtensionDownloadsHaiku::~WebExtensionDownloadsHaiku()
{
    shutdown();
}

void WebExtensionDownloadsHaiku::attach(const std::shared_ptr<DownloadRegistryHaiku>& registry, bool incognito, Resumer&& resumer)
{
    ASSERT(RunLoop::isMain());
    shutdown();
    m_registry = registry;
    m_incognito = incognito;
    m_resumer = WTF::move(resumer);
    if (!registry)
        return;
    if (!m_lastIdentifier)
        loadHistory();
    // The controller owns this object and clears the observer before destroying it.
    registry->setObserver([weakController = m_controller](const DownloadRegistryEventHaiku& event) {
        if (RefPtr controller = weakController.get())
            controller->nativeDownloads().observe(event);
    });
    registry->setFilenameDeterminer([weakController = m_controller](uint64_t engine, const String& suggested, CompletionHandler<void(String, std::optional<DownloadRegistryHaiku::Destination>)>&& completion) {
        RefPtr controller = weakController.get();
        if (!controller) {
            completion({ }, std::nullopt);
            return;
        }
        controller->nativeDownloads().determineFilename(engine, suggested, [completion = WTF::move(completion)](String filename, std::optional<uint8_t> destination) mutable {
            completion(WTF::move(filename), destination ? std::optional { static_cast<DownloadRegistryHaiku::Destination>(*destination) } : std::nullopt);
        });
    });
}

// Chrome holds a download until every onDeterminingFilename listener has
// suggested (or returned without keeping suggest); a listener that never
// answers would hold it forever, so this waits a minute at most.
static constexpr Seconds maximumFilenameDetermination { 60_s };

void WebExtensionDownloadsHaiku::determineFilename(uint64_t engine, const String& suggestedFilename, CompletionHandler<void(String, std::optional<uint8_t>)>&& completion)
{
    RefPtr controller = m_controller.get();
    auto* item = itemForEngine(engine);
    if (!controller || !item) {
        completion({ }, std::nullopt);
        return;
    }
    Vector<Ref<WebExtensionContext>> contexts;
    for (Ref context : controller->extensionContexts()) {
        if (!context->isLoaded() || !context->hasPermission(WebExtensionPermission::downloads()) || (m_incognito && !context->hasAccessToPrivateData()))
            continue;
        // Listening now, or before its background was unloaded.
        if (context->processes(WebExtensionEventListenerType::DownloadsOnDeterminingFilename, WebExtensionContentWorldType::Main).isEmpty()
            && !context->backgroundContentListensToEventHaiku(WebExtensionEventListenerType::DownloadsOnDeterminingFilename))
            continue;
        contexts.append(WTF::move(context));
    }
    if (contexts.isEmpty()) {
        completion({ }, std::nullopt);
        return;
    }
    // The item as it will be, with only its name, as Chrome gives it here
    // (listeners suggest a path relative to the download directory, often
    // built from item.filename).
    Ref object = toJSON(*item);
    object->setString("filename"_s, FileSystem::pathFileName(suggestedFilename));
    auto itemJSON = object->toJSONString();

    // The last-installed extension's suggestion wins, as in Chrome.
    struct Determination : RefCounted<Determination> {
        Vector<String> suggestions;
        size_t pending { 0 };
        CompletionHandler<void(String, std::optional<uint8_t>)> completion;
        void finish()
        {
            if (!completion)
                return;
            for (size_t index = suggestions.size(); index--;) {
                auto& suggestion = suggestions[index];
                RefPtr value = suggestion.isEmpty() ? nullptr : JSON::Value::parseJSON(suggestion);
                RefPtr object = value ? value->asObject() : nullptr;
                auto filename = object ? object->getString("filename"_s) : String();
                if (filename.isEmpty())
                    continue;
                // Relative, inside the download directory, as Chrome requires.
                bool valid = !filename.startsWith('/') && !filename.contains('\\') && !filename.contains('\0');
                for (auto component : StringView(filename).split('/'))
                    valid = valid && component != ".."_s && component != "."_s;
                if (!valid)
                    continue;
                std::optional<uint8_t> destination;
                auto action = object->getString("conflictAction"_s);
                if (action == "overwrite"_s)
                    destination = static_cast<uint8_t>(DownloadRegistryHaiku::Destination::Overwrite);
                else if (action == "prompt"_s)
                    destination = static_cast<uint8_t>(DownloadRegistryHaiku::Destination::Prompt);
                else if (action == "uniquify"_s)
                    destination = static_cast<uint8_t>(DownloadRegistryHaiku::Destination::Unique);
                completion(filename, destination);
                return;
            }
            completion({ }, std::nullopt);
        }
    };
    Ref determination = adoptRef(*new Determination);
    determination->suggestions.resize(contexts.size());
    determination->pending = contexts.size();
    determination->completion = WTF::move(completion);
    RunLoop::mainSingleton().dispatchAfter(maximumFilenameDetermination, [determination] {
        determination->finish();
    });
    for (size_t index = 0; index < contexts.size(); ++index) {
        contexts[index]->determineDownloadFilenameHaiku(itemJSON, [determination, index](String&& suggestion) {
            determination->suggestions[index] = WTF::move(suggestion);
            if (!--determination->pending)
                determination->finish();
        });
    }
}

void WebExtensionDownloadsHaiku::shutdown()
{
    ASSERT(RunLoop::isMain());
    m_resumer = nullptr;
    if (auto registry = std::exchange(m_registry, { }).lock()) {
        registry->setObserver(nullptr);
        registry->setFilenameDeterminer(nullptr);
    }
    if (m_saveScheduled)
        saveHistory();
}

static bool canContinue(const String& url);

// Kept across launches, as Chrome and Firefox keep theirs.
String WebExtensionDownloadsHaiku::historyPath() const
{
    RefPtr controller = m_controller.get();
    if (!controller || m_incognito || !controller->configuration().storageIsPersistent())
        return { };
    return FileSystem::pathByAppendingComponent(controller->configuration().storageDirectory(), "DownloadsHistory.json"_s);
}

void WebExtensionDownloadsHaiku::loadHistory()
{
    auto path = historyPath();
    if (path.isEmpty())
        return;
    auto contents = FileSystem::readEntireFile(path);
    if (!contents)
        return;
    RefPtr value = JSON::Value::parseJSON(String::fromUTF8(contents->span()));
    RefPtr object = value ? value->asObject() : nullptr;
    RefPtr items = object ? object->getArray("items"_s) : nullptr;
    if (!items)
        return;
    auto number = [](const JSON::Object& entry, ASCIILiteral key, double fallback) {
        auto result = entry.getDouble(key);
        return result && std::isfinite(*result) ? *result : fallback;
    };
    auto string = [](const JSON::Object& entry, ASCIILiteral key) {
        auto result = entry.getString(key);
        return result.isNull() ? emptyString() : result;
    };
    m_lastIdentifier = static_cast<uint64_t>(std::max(0.0, number(*object, "lastIdentifier"_s, 0)));
    for (Ref itemValue : *items) {
        RefPtr entry = itemValue->asObject();
        if (!entry)
            continue;
        double identifier = number(*entry, "id"_s, 0);
        if (identifier < 1 || identifier > 9007199254740991.0 || std::trunc(identifier) != identifier)
            continue;
        Item item;
        item.identifier = static_cast<uint64_t>(identifier);
        item.state = string(*entry, "state"_s);
        if (m_items.contains(item.identifier) || (item.state != stateInProgress && item.state != stateInterrupted && item.state != stateComplete))
            continue;
        item.order = static_cast<uint64_t>(std::max(0.0, number(*entry, "order"_s, 0)));
        item.url = string(*entry, "url"_s);
        item.finalURL = string(*entry, "finalUrl"_s);
        item.filename = string(*entry, "filename"_s);
        item.mimeType = string(*entry, "mime"_s);
        item.startTime = WallTime::fromRawSeconds(number(*entry, "startTime"_s, 0) / 1000);
        if (auto endTime = entry->getDouble("endTime"_s); endTime && std::isfinite(*endTime))
            item.endTime = WallTime::fromRawSeconds(*endTime / 1000);
        item.error = string(*entry, "error"_s);
        item.bytesReceived = static_cast<uint64_t>(std::max(0.0, number(*entry, "bytesReceived"_s, 0)));
        item.totalBytes = static_cast<int64_t>(number(*entry, "totalBytes"_s, -1));
        item.fileSize = static_cast<int64_t>(number(*entry, "fileSize"_s, -1));
        item.byExtensionIdentifier = string(*entry, "byExtensionId"_s);
        item.byExtensionName = string(*entry, "byExtensionName"_s);
        item.exists = fileExists(item.filename);
        if (item.state == stateInProgress) {
            // Its transfer ended with the last launch. Quitting pauses a
            // download, keeping its partial file, so one that can continue is
            // paused; any other was interrupted by the shutdown.
            item.paused = item.canResume = item.exists && canContinue(item.url);
            if (item.paused) {
                struct stat info;
                if (!stat(makeUTF8CString(item.filename).legacyCStringPointer(), &info))
                    item.bytesReceived = static_cast<uint64_t>(info.st_size);
            } else {
                item.state = stateInterrupted;
                item.error = "USER_SHUTDOWN"_s;
            }
        }
        m_lastIdentifier = std::max(m_lastIdentifier, item.identifier);
        m_nextOrder = std::max(m_nextOrder, item.order);
        m_transfers.set(item.identifier, Transfer { 0, string(*entry, "validator"_s), false });
        m_details.set(item.identifier, Details { string(*entry, "referrer"_s), string(*entry, "cookieStoreId"_s) });
        m_items.set(item.identifier, WTF::move(item));
    }
}

void WebExtensionDownloadsHaiku::scheduleSave()
{
    if (m_incognito || m_saveScheduled)
        return;
    m_saveScheduled = true;
    // Once for the changes of this turn of the run loop.
    RunLoop::mainSingleton().dispatch([weakController = m_controller] {
        RefPtr controller = weakController.get();
        if (controller && controller->nativeDownloads().m_saveScheduled)
            controller->nativeDownloads().saveHistory();
    });
}

void WebExtensionDownloadsHaiku::saveHistory()
{
    m_saveScheduled = false;
    auto path = historyPath();
    if (path.isEmpty())
        return;
    Vector<const Item*> items;
    for (auto& entry : m_items)
        items.append(&entry.value);
    std::ranges::sort(items, [](const Item* a, const Item* b) { return a->order < b->order; });
    if (items.size() > maximumSavedItems)
        items.removeAt(0, items.size() - maximumSavedItems);

    Ref array = JSON::Array::create();
    for (auto* item : items) {
        Ref entry = JSON::Object::create();
        entry->setDouble("id"_s, static_cast<double>(item->identifier));
        entry->setDouble("order"_s, static_cast<double>(item->order));
        entry->setString("url"_s, item->url);
        entry->setString("finalUrl"_s, item->finalURL);
        entry->setString("filename"_s, item->filename);
        entry->setString("mime"_s, item->mimeType);
        entry->setDouble("startTime"_s, item->startTime.secondsSinceEpoch().milliseconds());
        if (item->endTime)
            entry->setDouble("endTime"_s, item->endTime->secondsSinceEpoch().milliseconds());
        entry->setString("state"_s, item->state);
        if (!item->error.isEmpty())
            entry->setString("error"_s, item->error);
        entry->setDouble("bytesReceived"_s, static_cast<double>(item->bytesReceived));
        entry->setDouble("totalBytes"_s, static_cast<double>(item->totalBytes));
        entry->setDouble("fileSize"_s, static_cast<double>(item->fileSize));
        if (!item->byExtensionIdentifier.isEmpty()) {
            entry->setString("byExtensionId"_s, item->byExtensionIdentifier);
            entry->setString("byExtensionName"_s, item->byExtensionName);
        }
        auto& itemDetails = details(*item);
        if (!itemDetails.referrer.isEmpty())
            entry->setString("referrer"_s, itemDetails.referrer);
        if (!itemDetails.cookieStoreIdentifier.isEmpty())
            entry->setString("cookieStoreId"_s, itemDetails.cookieStoreIdentifier);
        if (auto found = m_transfers.find(item->identifier); found != m_transfers.end() && !found->value.validator.isEmpty())
            entry->setString("validator"_s, found->value.validator);
        array->pushObject(WTF::move(entry));
    }
    Ref object = JSON::Object::create();
    object->setInteger("version"_s, 1);
    object->setDouble("lastIdentifier"_s, static_cast<double>(m_lastIdentifier));
    object->setArray("items"_s, WTF::move(array));

    // Written beside it and moved over it, so a crash never leaves half a file.
    FileSystem::makeAllDirectories(FileSystem::parentPath(path));
    auto temporaryPath = makeString(path, ".new"_s);
    auto json = makeUTF8CString(object->toJSONString());
    if (!FileSystem::overwriteEntireFile(temporaryPath, byteCast<uint8_t>(json.span())) || !FileSystem::moveFile(temporaryPath, path))
        FileSystem::deleteFile(temporaryPath);
}

String WebExtensionDownloadsHaiku::directory() const
{
    auto registry = m_registry.lock();
    return registry ? registry->directory() : String();
}

std::expected<uint64_t, String> WebExtensionDownloadsHaiku::start(WebExtensionContext& context, WebPageProxy& page, WebCore::ResourceRequest&& request, const String& filename, uint8_t destination,
    bool allowHTTPErrors, WebsiteDataStore* dataStore, const String& cookieStoreIdentifier)
{
    ASSERT(RunLoop::isMain());
    auto registry = m_registry.lock();
    if (!registry)
        return makeUnexpected("Downloads are not available in this browser context"_s);
    if (registry->directory().isEmpty())
        return makeUnexpected("The browser has no download directory configured"_s);

    // The initiating extension page supplies the session, first party and top
    // origin. The network process resolves a blob: URL against that origin, so
    // a blob created by the calling page remains readable by the transfer.
    Ref pool = page.configuration().processPool();
    Ref download = pool->download(dataStore ? *dataStore : page.websiteDataStore(), &page, request, std::nullopt, filename);
#if !PLATFORM(HAIKU)
    // The process pool's download client is the embedder's (the app's page
    // downloads); this one is the registry's. Its events come later, over IPC.
    download->setClient(registry->createClient());
#endif
    auto engine = download->downloadID().toUInt64();
    Ref extension = context.extension();
    m_initiators.set(engine, Initiator { context.uniqueIdentifier(), extension->displayName(), cookieStoreIdentifier });
    // Registration notifies Started synchronously, which records the item and
    // fires onCreated before the caller's promise resolves.
    registry->registerDownload(download.get(), { }, filename, nullptr, static_cast<DownloadRegistryHaiku::Destination>(destination));
    // Interrupted on an HTTP error, as in Chrome and Firefox, unless asked
    // to save the server's answer (Firefox's allowHttpErrors).
    registry->setFailOnHTTPErrors(engine, !allowHTTPErrors);
    m_initiators.remove(engine);
    for (auto& entry : m_transfers) {
        if (engine && entry.value.engine == engine)
            return entry.key;
    }
    return makeUnexpected("The download could not be started"_s);
}

// From the average rate since the download started, while it runs and its
// size is known.
static std::optional<WallTime> estimatedEndTime(const auto& item)
{
    if (item.state != "in_progress"_s || item.paused || item.totalBytes <= 0 || !item.bytesReceived)
        return std::nullopt;
    auto elapsed = WallTime::now() - item.startTime;
    if (elapsed <= 1_s || static_cast<int64_t>(item.bytesReceived) >= item.totalBytes)
        return std::nullopt;
    double rate = item.bytesReceived / elapsed.seconds();
    return WallTime::now() + Seconds { (item.totalBytes - item.bytesReceived) / rate };
}

auto WebExtensionDownloadsHaiku::details(const Item& item) const -> const Details&
{
    static NeverDestroyed<Details> none;
    auto found = m_details.find(item.identifier);
    return found == m_details.end() ? none.get() : found->value;
}

Ref<JSON::Object> WebExtensionDownloadsHaiku::toJSON(const Item& item) const
{
    auto& itemDetails = details(item);
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/downloads#type-DownloadItem
    Ref object = JSON::Object::create();
    object->setDouble("id"_s, static_cast<double>(item.identifier));
    object->setString("url"_s, item.url);
    object->setString("finalUrl"_s, item.finalURL);
    object->setString("referrer"_s, itemDetails.referrer.isNull() ? emptyString() : itemDetails.referrer);
    object->setString("filename"_s, item.filename);
    object->setBoolean("incognito"_s, m_incognito);
    object->setString("danger"_s, "safe"_s);
    object->setString("mime"_s, item.mimeType);
    object->setString("startTime"_s, isoTime(item.startTime));
    if (item.endTime)
        object->setString("endTime"_s, isoTime(*item.endTime));
    else if (auto estimate = estimatedEndTime(item))
        object->setString("estimatedEndTime"_s, isoTime(*estimate));
    // Firefox's; Chrome's extensions ignore it.
    object->setString("cookieStoreId"_s, !itemDetails.cookieStoreIdentifier.isEmpty() ? itemDetails.cookieStoreIdentifier : m_incognito ? "firefox-private"_s : "firefox-default"_s);
    object->setString("state"_s, item.state);
    object->setBoolean("paused"_s, item.paused);
    object->setBoolean("canResume"_s, item.canResume);
    if (!item.error.isEmpty())
        object->setString("error"_s, item.error);
    object->setDouble("bytesReceived"_s, static_cast<double>(item.bytesReceived));
    object->setDouble("totalBytes"_s, static_cast<double>(item.totalBytes));
    object->setDouble("fileSize"_s, static_cast<double>(item.fileSize));
    object->setBoolean("exists"_s, item.exists);
    if (!item.byExtensionIdentifier.isEmpty()) {
        object->setString("byExtensionId"_s, item.byExtensionIdentifier);
        object->setString("byExtensionName"_s, item.byExtensionName);
    }
    return object;
}

static void addStringDelta(JSON::Object& delta, ASCIILiteral key, const String& previous, const String& current)
{
    if (previous == current)
        return;
    Ref change = JSON::Object::create();
    if (!previous.isEmpty())
        change->setString("previous"_s, previous);
    change->setString("current"_s, current);
    delta.setObject(key, WTF::move(change));
}

static void addNumberDelta(JSON::Object& delta, ASCIILiteral key, int64_t previous, int64_t current)
{
    if (previous == current)
        return;
    Ref change = JSON::Object::create();
    change->setDouble("previous"_s, static_cast<double>(previous));
    change->setDouble("current"_s, static_cast<double>(current));
    delta.setObject(key, WTF::move(change));
}

static void addBooleanDelta(JSON::Object& delta, ASCIILiteral key, bool previous, bool current)
{
    if (previous == current)
        return;
    Ref change = JSON::Object::create();
    change->setBoolean("previous"_s, previous);
    change->setBoolean("current"_s, current);
    delta.setObject(key, WTF::move(change));
}

// Only HTTP transfers can be asked again (from where they stopped, or afresh).
static bool canContinue(const String& url)
{
    return URL { url }.protocolIsInHTTPFamily();
}

auto WebExtensionDownloadsHaiku::itemForEngine(uint64_t engine) -> Item*
{
    auto itemIdentifier = engine ? m_engineItems.getOptional(engine) : std::nullopt;
    if (!itemIdentifier)
        return nullptr;
    auto found = m_items.find(*itemIdentifier);
    return found == m_items.end() ? nullptr : &found->value;
}

auto WebExtensionDownloadsHaiku::transfer(const Item& item) -> Transfer&
{
    return m_transfers.ensure(item.identifier, [&] {
        return Transfer { 0, { }, false };
    }).iterator->value;
}

void WebExtensionDownloadsHaiku::observe(const DownloadRegistryEventHaiku& event)
{
    ASSERT(RunLoop::isMain());
    auto identifier = event.identifier;
    if (!identifier)
        return;

    if (event.type == DownloadRegistryEventHaiku::Type::Started) {
        if (m_engineItems.contains(identifier))
            return;
        // A resumed download continues its paused item: resume() starting it,
        // or the browser continuing the item's partial file.
        Item* continued = nullptr;
        if (m_resuming) {
            auto resuming = m_items.find(m_resuming);
            continued = resuming == m_items.end() ? nullptr : &resuming->value;
        } else if (event.resumed && !event.path.isEmpty()) {
            for (auto& entry : m_items) {
                if (entry.value.paused && entry.value.filename == event.path) {
                    continued = &entry.value;
                    break;
                }
            }
        }
        if (continued) {
            auto previous = *continued;
            m_engineItems.set(identifier, continued->identifier);
            transfer(*continued) = { identifier, { }, false };
            continued->paused = false;
            continued->bytesReceived = event.currentSize;
            if (!event.path.isEmpty())
                continued->filename = event.path;
            continued->exists = fileExists(continued->filename);
            dispatchChanges(previous, *continued);
            return;
        }
        Item item;
        item.identifier = ++m_lastIdentifier;
        item.order = ++m_nextOrder;
        item.url = event.url;
        item.finalURL = event.finalURL;
        item.filename = event.path;
        item.mimeType = event.mimeType;
        item.startTime = WallTime::now();
        item.state = stateInProgress;
        item.bytesReceived = event.currentSize;
        item.totalBytes = event.expectedSize;
        Details itemDetails { event.referrer, { } };
        if (auto initiator = m_initiators.getOptional(identifier)) {
            item.byExtensionIdentifier = initiator->identifier;
            item.byExtensionName = initiator->name;
            itemDetails.cookieStoreIdentifier = initiator->cookieStoreIdentifier;
        }
        m_details.set(item.identifier, WTF::move(itemDetails));
        auto json = toJSON(item)->toJSONString();
        auto itemIdentifier = item.identifier;
        m_items.set(itemIdentifier, WTF::move(item));
        m_transfers.set(itemIdentifier, Transfer { identifier, { }, false });
        m_engineItems.set(identifier, itemIdentifier);
        dispatch(WebExtensionEventListenerType::DownloadsOnCreated, json);
        return;
    }

    auto* found = itemForEngine(identifier);
    // Erased items stay erased; late notifications for them are ignored, as
    // are those of a transfer the item no longer follows.
    if (!found || transfer(*found).engine != identifier)
        return;
    auto& item = *found;
    auto& itemTransfer = transfer(item);
    auto previous = item;

    item.bytesReceived = event.currentSize;
    if (!event.path.isEmpty())
        item.filename = event.path;
    if (!event.finalURL.isEmpty())
        item.finalURL = event.finalURL;
    if (!event.mimeType.isEmpty())
        item.mimeType = event.mimeType;
    if (!event.validator.isEmpty())
        itemTransfer.validator = event.validator;
    if (event.expectedSize >= 0)
        item.totalBytes = event.expectedSize;

    bool resumeNow = false;
    if (event.type == DownloadRegistryEventHaiku::Type::Finished) {
        m_engineItems.remove(identifier);
        if (event.result == B_WEBKIT_DOWNLOAD_PAUSED) {
            // Paused, by the browser or pause(): still in progress, as in Chrome.
            item.paused = true;
            item.canResume = canContinue(item.url);
            item.exists = fileExists(item.filename);
            resumeNow = std::exchange(itemTransfer.resumeWhenPaused, false) && item.canResume;
        } else {
            item.paused = item.canResume = itemTransfer.resumeWhenPaused = false;
            item.endTime = WallTime::now();
            if (event.result == B_WEBKIT_DOWNLOAD_SUCCEEDED) {
                item.state = stateComplete;
                item.fileSize = static_cast<int64_t>(event.currentSize);
                if (item.totalBytes < 0)
                    item.totalBytes = item.fileSize;
                item.exists = fileExists(item.filename);
            } else {
                item.state = stateInterrupted;
                // The registry removes partial files on failure and cancellation.
                item.error = event.result == B_WEBKIT_DOWNLOAD_CANCELLED ? "USER_CANCELED"_s : interruptReason(event, item.filename.isEmpty());
                item.exists = fileExists(item.filename);
            }
        }
    } else if (!item.filename.isEmpty() && previous.filename.isEmpty())
        item.exists = true;

    dispatchChanges(previous, item);
    if (resumeNow) {
        // Not from within the registry's notification.
        RunLoop::mainSingleton().dispatch([weakController = m_controller, itemIdentifier = item.identifier] {
            if (RefPtr controller = weakController.get())
                std::ignore = controller->nativeDownloads().resume(itemIdentifier);
        });
    }
}

// Chrome's InterruptReason for a failed download.
// Documentation: https://developer.chrome.com/docs/extensions/reference/api/downloads#type-InterruptReason
String WebExtensionDownloadsHaiku::interruptReason(const DownloadRegistryEventHaiku& event, bool beforeWriting)
{
    if (event.errorDomain == "HTTP"_s) {
        switch (event.error) {
        case 401:
        case 407:
            return "SERVER_UNAUTHORIZED"_s;
        case 403:
            return "SERVER_FORBIDDEN"_s;
        case 404:
        case 410:
            return "SERVER_BAD_CONTENT"_s;
        default:
            return "SERVER_FAILED"_s;
        }
    }
    if (event.errorDomain.containsIgnoringASCIICase("curl"_s)) {
        // libcurl's CURLcode.
        switch (event.error) {
        case 28: // CURLE_OPERATION_TIMEDOUT
            return "NETWORK_TIMEOUT"_s;
        case 7: // CURLE_COULDNT_CONNECT
            return "NETWORK_SERVER_DOWN"_s;
        case 52: // CURLE_GOT_NOTHING
        case 55: // CURLE_SEND_ERROR
        case 56: // CURLE_RECV_ERROR
            return "NETWORK_DISCONNECTED"_s;
        case 23: // CURLE_WRITE_ERROR
            return "FILE_FAILED"_s;
        default:
            return "NETWORK_FAILED"_s;
        }
    }
    auto description = event.errorDescription.convertToASCIILowercase();
    if (description.contains("no space"_s) || description.contains("device full"_s) || description.contains("disk full"_s))
        return "FILE_NO_SPACE"_s;
    if (description.contains("permission denied"_s) || description.contains("not allowed"_s))
        return "FILE_ACCESS_DENIED"_s;
    if (description.contains("name too long"_s))
        return "FILE_NAME_TOO_LONG"_s;
#if PLATFORM(HAIKU)
    switch (event.error) {
    case B_DEVICE_FULL:
        return "FILE_NO_SPACE"_s;
    case B_PERMISSION_DENIED:
    case B_NOT_ALLOWED:
    case B_READ_ONLY_DEVICE:
        return "FILE_ACCESS_DENIED"_s;
    case B_NAME_TOO_LONG:
        return "FILE_NAME_TOO_LONG"_s;
    default:
        break;
    }
#endif
    if (beforeWriting && event.error == B_IO_ERROR)
        return "FILE_FAILED"_s;
    return "NETWORK_FAILED"_s;
}

void WebExtensionDownloadsHaiku::dispatchChanges(const Item& previous, const Item& item)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/downloads#type-DownloadDelta
    Ref delta = JSON::Object::create();
    addStringDelta(delta, "url"_s, previous.url, item.url);
    addStringDelta(delta, "finalUrl"_s, previous.finalURL, item.finalURL);
    addStringDelta(delta, "filename"_s, previous.filename, item.filename);
    addStringDelta(delta, "mime"_s, previous.mimeType, item.mimeType);
    addStringDelta(delta, "state"_s, previous.state, item.state);
    addStringDelta(delta, "error"_s, previous.error, item.error);
    if (item.endTime && !previous.endTime)
        addStringDelta(delta, "endTime"_s, { }, isoTime(*item.endTime));
    addNumberDelta(delta, "totalBytes"_s, previous.totalBytes, item.totalBytes);
    addNumberDelta(delta, "fileSize"_s, previous.fileSize, item.fileSize);
    addBooleanDelta(delta, "exists"_s, previous.exists, item.exists);
    addBooleanDelta(delta, "paused"_s, previous.paused, item.paused);
    addBooleanDelta(delta, "canResume"_s, previous.canResume, item.canResume);
    // bytesReceived is not part of a DownloadDelta; progress alone is silent.
    if (!delta->size())
        return;
    delta->setDouble("id"_s, static_cast<double>(item.identifier));
    dispatch(WebExtensionEventListenerType::DownloadsOnChanged, delta->toJSONString());
}

void WebExtensionDownloadsHaiku::dispatch(WebExtensionEventListenerType type, const String& argumentJSON)
{
    // Every change an extension hears of is one to keep.
    scheduleSave();
    RefPtr controller = m_controller.get();
    if (!controller)
        return;
    auto contexts = controller->extensionContexts();
    for (Ref context : contexts) {
        if (!context->isLoaded() || !context->hasPermission(WebExtensionPermission::downloads()))
            continue;
        if (m_incognito && !context->hasAccessToPrivateData())
            continue;
        context->fireDownloadsEventIfNeeded(type, argumentJSON);
    }
}

static std::optional<double> timeFilterValue(const JSON::Value& value)
{
    if (auto number = value.asDouble())
        return std::isfinite(*number) ? std::optional { *number } : std::nullopt;
    auto string = value.asString();
    if (string.isEmpty() || !string.containsOnlyASCII())
        return std::nullopt;
    auto latin1 = makeLatin1CString(string);
    auto milliseconds = WTF::parseDate(byteCast<Latin1Character>(latin1.span()));
    return std::isfinite(milliseconds) ? std::optional { milliseconds } : std::nullopt;
}

auto WebExtensionDownloadsHaiku::query(const JSON::Object& query) const -> std::expected<Vector<const Item*>, String>
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/downloads#type-DownloadQuery
    static constexpr ASCIILiteral known[] {
        "query"_s, "id"_s, "url"_s, "urlRegex"_s, "filename"_s, "filenameRegex"_s, "mime"_s, "state"_s, "danger"_s,
        "paused"_s, "error"_s, "exists"_s, "bytesReceived"_s, "totalBytes"_s, "fileSize"_s, "totalBytesGreater"_s,
        "totalBytesLess"_s, "startTime"_s, "endTime"_s, "startedBefore"_s, "startedAfter"_s, "endedBefore"_s,
        "endedAfter"_s, "limit"_s, "orderBy"_s, "finalUrl"_s, "finalUrlRegex"_s, "incognito"_s, "cookieStoreId"_s,
        "estimatedEndTime"_s, "canResume"_s, "byExtensionId"_s, "byExtensionName"_s, "referrer"_s
    };
    for (auto& entry : query) {
        if (std::ranges::find(known, entry.key) == std::end(known))
            return makeUnexpected(makeString("Unsupported download query property: "_s, entry.key));
    }

    auto value = [&](ASCIILiteral key) -> RefPtr<JSON::Value> {
        RefPtr result = query.getValue(key);
        return result && !result->isNull() ? result : nullptr;
    };
    auto typeError = [](ASCIILiteral key, ASCIILiteral type) {
        return makeUnexpected(makeString("The '"_s, key, "' value is invalid, because it must be "_s, type));
    };

    Vector<std::pair<String, bool>> terms;
    if (RefPtr terms_ = value("query"_s)) {
        RefPtr array = terms_->asArray();
        if (!array)
            return typeError("query"_s, "an array of strings"_s);
        for (Ref term : *array) {
            auto string = term->asString();
            if (string.isNull())
                return typeError("query"_s, "an array of strings"_s);
            bool negative = string.startsWith('-');
            auto text = negative ? string.substring(1) : string;
            if (!text.isEmpty())
                terms.append({ text.convertToASCIILowercase(), negative });
        }
    }

    struct StringFilter { ASCIILiteral key; String Item::* member; };
    Vector<std::pair<String Item::*, String>> exactStrings;
    for (auto filter : std::initializer_list<StringFilter> { { "url"_s, &Item::url }, { "finalUrl"_s, &Item::finalURL }, { "filename"_s, &Item::filename },
        { "mime"_s, &Item::mimeType }, { "state"_s, &Item::state }, { "error"_s, &Item::error }, { "byExtensionId"_s, &Item::byExtensionIdentifier },
        { "byExtensionName"_s, &Item::byExtensionName } }) {
        if (RefPtr filterValue = value(filter.key)) {
            auto string = filterValue->asString();
            if (string.isNull())
                return typeError(filter.key, "a string"_s);
            exactStrings.append({ filter.member, string });
        }
    }

    String referrer;
    if (RefPtr filterValue = value("referrer"_s)) {
        referrer = filterValue->asString();
        if (referrer.isNull())
            return typeError("referrer"_s, "a string"_s);
    }

    struct RegexFilter { ASCIILiteral key; String Item::* member; };
    Vector<std::pair<String Item::*, JSC::Yarr::RegularExpression>> expressions;
    for (auto filter : std::initializer_list<RegexFilter> { { "urlRegex"_s, &Item::url }, { "finalUrlRegex"_s, &Item::finalURL }, { "filenameRegex"_s, &Item::filename } }) {
        if (RefPtr filterValue = value(filter.key)) {
            auto string = filterValue->asString();
            if (string.isNull())
                return typeError(filter.key, "a string"_s);
            JSC::Yarr::RegularExpression expression(string);
            if (!expression.isValid())
                return makeUnexpected(makeString("The '"_s, filter.key, "' value is not a valid regular expression"_s));
            expressions.append({ filter.member, WTF::move(expression) });
        }
    }

    std::optional<double> identifier;
    if (RefPtr filterValue = value("id"_s)) {
        identifier = filterValue->asDouble();
        if (!identifier)
            return typeError("id"_s, "a number"_s);
    }

    // Firefox's store ids, in any of their forms ("0", "firefox-default").
    String cookieStore;
    if (RefPtr filterValue = value("cookieStoreId"_s)) {
        auto string = filterValue->asString();
        auto sessionID = string.isNull() ? std::nullopt : parseWebExtensionCookieStoreIdentifier(string);
        if (!sessionID)
            return typeError("cookieStoreId"_s, "a cookie store identifier"_s);
        cookieStore = webExtensionCookieStoreIdentifier(*sessionID, WebExtensionPackageFamily::Firefox);
    }

    std::optional<bool> exists, paused, incognito, canResume;
    for (auto [key, target] : std::initializer_list<std::pair<ASCIILiteral, std::optional<bool>*>> { { "exists"_s, &exists }, { "paused"_s, &paused }, { "incognito"_s, &incognito }, { "canResume"_s, &canResume } }) {
        if (RefPtr filterValue = value(key)) {
            *target = filterValue->asBoolean();
            if (!*target)
                return typeError(key, "a boolean"_s);
        }
    }
    String danger;
    if (RefPtr filterValue = value("danger"_s)) {
        danger = filterValue->asString();
        if (danger.isNull())
            return typeError("danger"_s, "a string"_s);
    }

    enum class NumberField : uint8_t { BytesReceived, TotalBytes, FileSize };
    enum class Comparison : uint8_t { Equal, Greater, Less };
    struct NumberFilter { NumberField field; Comparison comparison; double value; };
    Vector<NumberFilter> numbers;
    for (auto [key, field, comparison] : std::initializer_list<std::tuple<ASCIILiteral, NumberField, Comparison>> {
        { "bytesReceived"_s, NumberField::BytesReceived, Comparison::Equal }, { "totalBytes"_s, NumberField::TotalBytes, Comparison::Equal },
        { "fileSize"_s, NumberField::FileSize, Comparison::Equal }, { "totalBytesGreater"_s, NumberField::TotalBytes, Comparison::Greater },
        { "totalBytesLess"_s, NumberField::TotalBytes, Comparison::Less } }) {
        if (RefPtr filterValue = value(key)) {
            auto number = filterValue->asDouble();
            if (!number)
                return typeError(key, "a number"_s);
            numbers.append({ field, comparison, *number });
        }
    }

    enum class TimeField : uint8_t { Start, End };
    struct TimeFilter { TimeField field; Comparison comparison; double milliseconds; };
    Vector<TimeFilter> times;
    for (auto [key, field, comparison] : std::initializer_list<std::tuple<ASCIILiteral, TimeField, Comparison>> {
        { "startTime"_s, TimeField::Start, Comparison::Equal }, { "endTime"_s, TimeField::End, Comparison::Equal },
        { "startedBefore"_s, TimeField::Start, Comparison::Less }, { "startedAfter"_s, TimeField::Start, Comparison::Greater },
        { "endedBefore"_s, TimeField::End, Comparison::Less }, { "endedAfter"_s, TimeField::End, Comparison::Greater } }) {
        if (RefPtr filterValue = value(key)) {
            auto milliseconds = timeFilterValue(*filterValue);
            if (!milliseconds)
                return typeError(key, "a date string or a number of milliseconds"_s);
            times.append({ field, comparison, *milliseconds });
        }
    }

    size_t limit = defaultSearchLimit;
    if (RefPtr filterValue = value("limit"_s)) {
        auto number = filterValue->asDouble();
        if (!number || !std::isfinite(*number) || *number < 0 || std::trunc(*number) != *number)
            return typeError("limit"_s, "a non-negative integer"_s);
        limit = *number ? static_cast<size_t>(std::min(*number, 1e9)) : std::numeric_limits<size_t>::max();
    }

    Vector<std::pair<String, bool>> orderBy;
    if (RefPtr filterValue = value("orderBy"_s)) {
        RefPtr array = filterValue->asArray();
        if (!array)
            return typeError("orderBy"_s, "an array of strings"_s);
        for (Ref key : *array) {
            auto string = key->asString();
            if (string.isEmpty())
                return typeError("orderBy"_s, "an array of strings"_s);
            bool descending = string.startsWith('-');
            auto name = descending ? string.substring(1) : string;
            static constexpr ASCIILiteral sortable[] { "startTime"_s, "endTime"_s, "id"_s, "url"_s, "filename"_s, "bytesReceived"_s,
                "totalBytes"_s, "fileSize"_s, "state"_s, "mime"_s, "danger"_s, "paused"_s, "exists"_s, "error"_s, "finalUrl"_s,
                "referrer"_s, "incognito"_s, "canResume"_s, "estimatedEndTime"_s, "byExtensionId"_s, "byExtensionName"_s, "cookieStoreId"_s };
            if (std::ranges::find(sortable, name) == std::end(sortable))
                return makeUnexpected(makeString("Unsupported download orderBy property: "_s, name));
            orderBy.append({ name, descending });
        }
    }

    Vector<const Item*> matches;
    for (auto& entry : m_items) {
        auto& item = entry.value;
        if (identifier && static_cast<double>(item.identifier) != *identifier)
            continue;
        if (!std::ranges::all_of(exactStrings, [&](auto& filter) { return item.*(filter.first) == filter.second; }))
            continue;
        if (!referrer.isNull() && details(item).referrer != referrer)
            continue;
        if (!std::ranges::all_of(expressions, [&](auto& filter) { return filter.second.match(item.*(filter.first)) >= 0; }))
            continue;
        if (exists && item.exists != *exists)
            continue;
        if ((paused && *paused != item.paused) || (incognito && *incognito != m_incognito) || (!danger.isNull() && danger != "safe"_s)
            || (canResume && *canResume != item.canResume))
            continue;
        if (!cookieStore.isNull()) {
            auto& itemDetails = details(item);
            auto itemStore = !itemDetails.cookieStoreIdentifier.isEmpty() ? itemDetails.cookieStoreIdentifier : m_incognito ? "firefox-private"_s : "firefox-default"_s;
            if (itemStore != cookieStore)
                continue;
        }
        auto numberMatches = [&](const NumberFilter& filter) {
            double actual = filter.field == NumberField::BytesReceived ? static_cast<double>(item.bytesReceived)
                : filter.field == NumberField::TotalBytes ? static_cast<double>(item.totalBytes) : static_cast<double>(item.fileSize);
            return filter.comparison == Comparison::Equal ? actual == filter.value
                : filter.comparison == Comparison::Greater ? actual > filter.value : actual < filter.value;
        };
        if (!std::ranges::all_of(numbers, numberMatches))
            continue;
        auto timeMatches = [&](const TimeFilter& filter) {
            if (filter.field == TimeField::End && !item.endTime)
                return false;
            double actual = std::floor((filter.field == TimeField::Start ? item.startTime : *item.endTime).secondsSinceEpoch().milliseconds());
            return filter.comparison == Comparison::Equal ? actual == std::floor(filter.milliseconds)
                : filter.comparison == Comparison::Greater ? actual > filter.milliseconds : actual < filter.milliseconds;
        };
        if (!std::ranges::all_of(times, timeMatches))
            continue;
        if (!terms.isEmpty()) {
            auto haystack = makeString(item.url, '\n', item.filename).convertToASCIILowercase();
            if (!std::ranges::all_of(terms, [&](auto& term) { return haystack.contains(term.first) != term.second; }))
                continue;
        }
        matches.append(&item);
    }

    // Registration order is the default and final tie-breaker.
    std::ranges::sort(matches, [&](const Item* a, const Item* b) {
        for (auto& [name, descending] : orderBy) {
            int comparison = 0;
            auto compareNumbers = [](double x, double y) { return x < y ? -1 : x > y ? 1 : 0; };
            if (name == "startTime"_s)
                comparison = compareNumbers(a->startTime.secondsSinceEpoch().value(), b->startTime.secondsSinceEpoch().value());
            else if (name == "endTime"_s)
                comparison = compareNumbers(a->endTime ? a->endTime->secondsSinceEpoch().value() : -1, b->endTime ? b->endTime->secondsSinceEpoch().value() : -1);
            else if (name == "id"_s)
                comparison = compareNumbers(a->identifier, b->identifier);
            else if (name == "bytesReceived"_s)
                comparison = compareNumbers(a->bytesReceived, b->bytesReceived);
            else if (name == "totalBytes"_s)
                comparison = compareNumbers(a->totalBytes, b->totalBytes);
            else if (name == "fileSize"_s)
                comparison = compareNumbers(a->fileSize, b->fileSize);
            else if (name == "paused"_s)
                comparison = compareNumbers(a->paused, b->paused);
            else if (name == "exists"_s)
                comparison = compareNumbers(a->exists, b->exists);
            else if (name == "canResume"_s)
                comparison = compareNumbers(a->canResume, b->canResume);
            else if (name == "danger"_s || name == "incognito"_s)
                comparison = 0; // The same for every item: all "safe", one browser context.
            else if (name == "estimatedEndTime"_s) {
                auto x = estimatedEndTime(*a);
                auto y = estimatedEndTime(*b);
                comparison = compareNumbers(x ? x->secondsSinceEpoch().value() : -1, y ? y->secondsSinceEpoch().value() : -1);
            } else {
                auto member = [&](const Item* item) -> const String& {
                    if (name == "url"_s)
                        return item->url;
                    if (name == "filename"_s)
                        return item->filename;
                    if (name == "state"_s)
                        return item->state;
                    if (name == "error"_s)
                        return item->error;
                    if (name == "finalUrl"_s)
                        return item->finalURL;
                    if (name == "referrer"_s)
                        return details(*item).referrer;
                    if (name == "byExtensionId"_s)
                        return item->byExtensionIdentifier;
                    if (name == "byExtensionName"_s)
                        return item->byExtensionName;
                    if (name == "cookieStoreId"_s)
                        return details(*item).cookieStoreIdentifier;
                    return item->mimeType;
                };
                auto& x = member(a);
                auto& y = member(b);
                auto order = codePointCompare(x, y);
                comparison = is_lt(order) ? -1 : is_gt(order) ? 1 : 0;
            }
            if (comparison)
                return descending ? comparison > 0 : comparison < 0;
        }
        return a->order < b->order;
    });
    if (matches.size() > limit)
        matches.shrink(limit);
    return matches;
}

std::expected<Ref<JSON::Array>, String> WebExtensionDownloadsHaiku::search(const JSON::Object& queryObject) const
{
    auto matches = query(queryObject);
    if (!matches)
        return makeUnexpected(matches.error());
    Ref result = JSON::Array::create();
    for (auto* item : *matches)
        result->pushObject(toJSON(*item));
    return result;
}

std::expected<Vector<uint64_t>, String> WebExtensionDownloadsHaiku::erase(const JSON::Object& queryObject)
{
    auto matches = query(queryObject);
    if (!matches)
        return makeUnexpected(matches.error());
    Vector<uint64_t> identifiers;
    for (auto* item : *matches)
        identifiers.append(item->identifier);
    // Erasing removes history only. An active transfer keeps running; its
    // later notifications no longer reach extensions.
    for (auto identifier : identifiers) {
        m_items.remove(identifier);
        m_transfers.remove(identifier);
        m_details.remove(identifier);
        m_engineItems.removeIf([&](auto& entry) { return entry.value == identifier; });
        dispatch(WebExtensionEventListenerType::DownloadsOnErased, String::number(identifier));
    }
    return identifiers;
}

static String noSuchDownload(uint64_t identifier)
{
    return makeString("No download with the identifier "_s, identifier, " exists"_s);
}

std::expected<void, String> WebExtensionDownloadsHaiku::cancel(uint64_t identifier)
{
    auto found = m_items.find(identifier);
    if (found == m_items.end())
        return makeUnexpected(noSuchDownload(identifier));
    auto& item = found->value;
    // Cancelling a finished download is not an error.
    if (item.state != stateInProgress)
        return { };
    auto registry = m_registry.lock();
    auto& itemTransfer = transfer(item);
    if (registry && itemTransfer.engine && registry->isActive(itemTransfer.engine)) {
        itemTransfer.resumeWhenPaused = false;
        registry->cancel(itemTransfer.engine);
        return { };
    }
    if (itemTransfer.engine & externalDownloadBit) {
        // The browser's own download: it reports the cancellation (observe()).
        if (!m_externalCanceller)
            return makeUnexpected("The browser cannot cancel this download"_s);
        m_externalCanceller(itemTransfer.engine);
        return { };
    }
    if (!item.paused)
        return { };
    // A paused download has no transfer to stop: it ends here, without its partial file.
    auto previous = item;
    if (fileExists(item.filename))
        FileSystem::deleteFile(item.filename);
    item.state = stateInterrupted;
    item.error = "USER_CANCELED"_s;
    item.endTime = WallTime::now();
    item.paused = item.canResume = false;
    item.exists = fileExists(item.filename);
    dispatchChanges(previous, item);
    return { };
}

std::expected<void, String> WebExtensionDownloadsHaiku::pause(uint64_t identifier)
{
    auto found = m_items.find(identifier);
    if (found == m_items.end())
        return makeUnexpected(noSuchDownload(identifier));
    auto& item = found->value;
    if (item.state != stateInProgress)
        return makeUnexpected("The download is not in progress"_s);
    auto& itemTransfer = transfer(item);
    itemTransfer.resumeWhenPaused = false;
    if (item.paused)
        return { };
    if (itemTransfer.engine & externalDownloadBit)
        return makeUnexpected("This download cannot be paused"_s);
    auto registry = m_registry.lock();
    if (!registry || !itemTransfer.engine || !registry->isActive(itemTransfer.engine))
        return makeUnexpected("The download is not in progress"_s);
    if (!canContinue(item.url))
        return makeUnexpected("This download cannot be paused"_s);
    // Paused now, as Chrome reports it at once; the transfer stops shortly
    // and its partial file stays for resume().
    auto previous = item;
    item.paused = true;
    item.canResume = true;
    dispatchChanges(previous, item);
    registry->pause(itemTransfer.engine);
    return { };
}

std::expected<void, String> WebExtensionDownloadsHaiku::resume(uint64_t identifier)
{
    auto found = m_items.find(identifier);
    if (found == m_items.end())
        return makeUnexpected(noSuchDownload(identifier));
    auto& item = found->value;
    if (item.state != stateInProgress || !item.paused || !item.canResume)
        return makeUnexpected("The download is not paused"_s);
    auto registry = m_registry.lock();
    if (auto& itemTransfer = transfer(item); registry && itemTransfer.engine && registry->isActive(itemTransfer.engine)) {
        // Still stopping: it continues once it has.
        itemTransfer.resumeWhenPaused = true;
        return { };
    }
    return startResume(item);
}

auto WebExtensionDownloadsHaiku::startResume(Item& item) -> std::expected<void, String>
{
    if (!m_resumer)
        return makeUnexpected("Downloads cannot be resumed in this browser context"_s);
    auto itemIdentifier = item.identifier;
    uint64_t created = 0;
    m_resuming = itemIdentifier;
    auto& itemTransfer = transfer(item);
    auto status = m_resumer(item.url, fileExists(item.filename) ? item.filename : String(), itemTransfer.validator, item.totalBytes, itemTransfer.engine, created);
    m_resuming = 0;
    if (status != B_OK)
        return makeUnexpected(makeString("The download could not be resumed ("_s, String::fromUTF8(strerror(status)), ')'));
    // The Started notification linked the new transfer to the item.
    auto* resumed = itemForEngine(created);
    if (!resumed || resumed->identifier != itemIdentifier)
        return makeUnexpected("The download could not be resumed"_s);
    return { };
}

std::expected<void, String> WebExtensionDownloadsHaiku::removeFile(uint64_t identifier)
{
    auto found = m_items.find(identifier);
    if (found == m_items.end())
        return makeUnexpected(noSuchDownload(identifier));
    auto& item = found->value;
    if (item.state != stateComplete)
        return makeUnexpected("The download is not complete"_s);
    if (!fileExists(item.filename))
        return makeUnexpected("The downloaded file has already been removed"_s);
    if (!FileSystem::deleteFile(item.filename))
        return makeUnexpected("The downloaded file could not be removed"_s);
    auto previous = item;
    item.exists = false;
    dispatchChanges(previous, item);
    return { };
}

std::expected<String, String> WebExtensionDownloadsHaiku::completedFile(uint64_t identifier) const
{
    auto found = m_items.find(identifier);
    if (found == m_items.end())
        return makeUnexpected(noSuchDownload(identifier));
    if (found->value.state != stateComplete)
        return makeUnexpected("The download is not complete"_s);
    if (!fileExists(found->value.filename))
        return makeUnexpected("The downloaded file no longer exists"_s);
    return found->value.filename;
}

std::expected<void, String> WebExtensionDownloadsHaiku::acceptDanger(uint64_t identifier) const
{
    if (!m_items.contains(identifier))
        return makeUnexpected(noSuchDownload(identifier));
    // Summit marks no download dangerous ("danger": "safe").
    return makeUnexpected("The download is not dangerous"_s);
}

std::expected<String, String> WebExtensionDownloadsHaiku::pathForShow(uint64_t identifier) const
{
    auto found = m_items.find(identifier);
    if (found == m_items.end())
        return makeUnexpected(noSuchDownload(identifier));
    if (found->value.filename.isEmpty())
        return makeUnexpected("The download has no file yet"_s);
    return found->value.filename;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
