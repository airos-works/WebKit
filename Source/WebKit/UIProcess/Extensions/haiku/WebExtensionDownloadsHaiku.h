/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "SummitHaikuTypes.h"
#include "WebExtensionEventListenerType.h"
#include <expected>
#include <memory>
#include <optional>
#include <wtf/CompletionHandler.h>
#include <wtf/Function.h>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/Vector.h>
#include <wtf/WallTime.h>
#include <wtf/WeakPtr.h>
#include <wtf/text/WTFString.h>

namespace WebCore { class ResourceRequest; }

namespace WebKit {

class DownloadRegistryHaiku;
class WebExtensionContext;
class WebExtensionController;
class WebPageProxy;
class WebsiteDataStore;
struct DownloadRegistryEventHaiku;

// Bridges the context-owned native download registry to the downloads
// extension API. It observes every download of its browser context (as other
// browsers expose them to extensions with the "downloads" permission) and keeps
// a history, saved in the controller's storage directory (not for a private
// context) and read again on the next launch. Items have their own identifiers,
// as the engine's start again each launch. Confined to the WTF main RunLoop.
class WebExtensionDownloadsHaiku final {
    WTF_MAKE_TZONE_ALLOCATED(WebExtensionDownloadsHaiku);
public:
    explicit WebExtensionDownloadsHaiku(WebExtensionController&);
    ~WebExtensionDownloadsHaiku();

    // Starts a download continuing a paused one (WebViewContextHaiku::resumeDownload):
    // url, path, validator, expected size, the download it continues, the new identifier.
    using Resumer = Function<status_t(const String&, const String&, const String&, int64_t, uint64_t, uint64_t&)>;
    void attach(const std::shared_ptr<DownloadRegistryHaiku>&, bool incognito, Resumer&& = nullptr);
    void shutdown();

    // destination: a DownloadRegistryHaiku::Destination.
    // dataStore: the cookies to send (Firefox's cookieStoreId), the page's
    // when null; cookieStoreIdentifier: the item's, in Firefox's form.
    std::expected<uint64_t, String> start(WebExtensionContext&, WebPageProxy&, WebCore::ResourceRequest&&, const String& filename, uint8_t destination,
        bool allowHTTPErrors = false, WebsiteDataStore* = nullptr, const String& cookieStoreIdentifier = { });
    std::expected<Ref<JSON::Array>, String> search(const JSON::Object& query) const;
    std::expected<Vector<uint64_t>, String> erase(const JSON::Object& query);
    std::expected<void, String> cancel(uint64_t identifier);
    std::expected<void, String> pause(uint64_t identifier);
    std::expected<void, String> resume(uint64_t identifier);
    std::expected<void, String> removeFile(uint64_t identifier);
    std::expected<String, String> pathForShow(uint64_t identifier) const;
    // A complete download's file, for open() and getFileIcon().
    std::expected<String, String> completedFile(uint64_t identifier) const;
    std::expected<void, String> acceptDanger(uint64_t identifier) const;
    String directory() const;

    // Registry notifications, delivered on the WTF main RunLoop.
    void observe(const DownloadRegistryEventHaiku&);

    // Downloads the browser runs itself, outside the registry (WPE: the
    // pages' downloads, which the app reports with observe()): their engine
    // identifiers carry this bit, and cancel() asks the browser to stop them.
    // They cannot be paused or resumed.
    static constexpr uint64_t externalDownloadBit = 1ull << 62;
    void setExternalCanceller(Function<void(uint64_t engine)>&& canceller) { m_externalCanceller = WTF::move(canceller); }

private:
    struct Item {
        uint64_t identifier { 0 };
        uint64_t order { 0 };
        String url;
        String finalURL;
        String filename;
        String mimeType;
        WallTime startTime;
        std::optional<WallTime> endTime;
        String state;
        String error;
        uint64_t bytesReceived { 0 };
        int64_t totalBytes { -1 };
        int64_t fileSize { -1 };
        bool exists { false };
        bool paused { false };
        bool canResume { false };
        String byExtensionIdentifier;
        String byExtensionName;
    };
    // Also beside the item: its referrer and (Firefox's) cookie store.
    struct Details {
        String referrer;
        String cookieStoreIdentifier;
    };
    const Details& details(const Item&) const;
    // Kept beside the item (whose size HashMap bounds).
    struct Transfer {
        // The download transferring for the item now, or last: its first
        // identifier, or a resumed one's (0 for an item of an earlier launch).
        uint64_t engine { 0 };
        String validator;
        // Resume once the transfer has stopped (resume() during a pause).
        bool resumeWhenPaused { false };
    };
    struct Initiator {
        String identifier;
        String name;
        String cookieStoreIdentifier;
    };
    // downloads.onDeterminingFilename, asked by the registry.
    void determineFilename(uint64_t engine, const String& suggestedFilename, CompletionHandler<void(String, std::optional<uint8_t>)>&&);

    void dispatch(WebExtensionEventListenerType, const String& argumentJSON);
    void dispatchChanges(const Item& previous, const Item&);
    static String interruptReason(const DownloadRegistryEventHaiku&, bool beforeWriting);
    std::expected<void, String> startResume(Item&);
    Item* itemForEngine(uint64_t engine);
    Transfer& transfer(const Item&);
    Ref<JSON::Object> toJSON(const Item&) const;
    std::expected<Vector<const Item*>, String> query(const JSON::Object&) const;
    String historyPath() const;
    void loadHistory();
    void scheduleSave();
    void saveHistory();

    WeakPtr<WebExtensionController> m_controller;
    std::weak_ptr<DownloadRegistryHaiku> m_registry;
    bool m_incognito { false };
    uint64_t m_nextOrder { 0 };
    uint64_t m_lastIdentifier { 0 };
    // By item identifier.
    HashMap<uint64_t, Item> m_items;
    // By the engine's download identifier.
    HashMap<uint64_t, Initiator> m_initiators;
    // By item identifier.
    HashMap<uint64_t, Transfer> m_transfers;
    HashMap<uint64_t, Details> m_details;
    // A transferring download's identifier (its first, or a resumed one's) -> its item.
    HashMap<uint64_t, uint64_t> m_engineItems;
    bool m_saveScheduled { false };
    // The item resume() is starting: its Started notification comes synchronously.
    uint64_t m_resuming { 0 };
    Resumer m_resumer;
    Function<void(uint64_t)> m_externalCanceller;
};

} // namespace WebKit

#endif
