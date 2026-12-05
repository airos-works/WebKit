/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebViewContextHaiku.h"
#if ENABLE(WEBUSB)
#include "WebUSBBrokerHaiku.h"
#endif
#if ENABLE(WEB_BLUETOOTH)
#include "WebBluetoothBrokerHaiku.h"
#endif
#include "BrowserCommandBrokerHaiku.h"
#include "BrowserTabRegistryHaiku.h"
#include "ContextualIdentitiesHaiku.h"

#include "APIDownloadClient.h"
#include "APIPageConfiguration.h"
#include "DownloadProxy.h"
#include "DownloadRegistryHaiku.h"
#include "ExtensionPermissionPromptHaiku.h"
#include "ExtensionPackageRegistryHaiku.h"
#include "NetworkProcessProxy.h"
#include <wtf/JSONValues.h>
#include "ScriptTrackingPrivacyFilter.h"
#include "SummitFingerprinting.h"
#include "SitePermissionsHaiku.h"
#include "APIProcessPoolConfiguration.h"
#include "StoragePathsHaiku.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#include "WebProcessMessages.h"
#include "WebProcessProxy.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataStoreClient.h"
#include "WebsiteDataStoreConfiguration.h"
#if ENABLE(WK_WEB_EXTENSIONS)
#include "WebExtensionController.h"
#include "WebExtensionControllerConfiguration.h"
#include "haiku/WebExtensionDownloadsHaiku.h"
#include "haiku/WebExtensionStagingDirectoryHaiku.h"
#include "WebExtensionCookieStoreIdentifier.h"
#endif
#include "WebProcessPool.h"
#if ENABLE(REMOTE_INSPECTOR)
#include "AutomationClientHaiku.h"
#include <JavaScriptCore/RemoteInspectorServer.h>
#endif
#include <WebCore/HTTPHeaderNames.h>
#include <WebCore/RegistrableDomain.h>
#include <WebCore/ResourceRequest.h>
#include <pal/SessionID.h>
#include <pal/crypto/CryptoDigest.h>
#include <Message.h>
#include <cstdlib>
#include <limits>
#include <cstring>
#include <cstring>
#include <wtf/CryptographicallyRandomNumber.h>
#include <wtf/FileSystem.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/URL.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

// Web processes of sites navigated away from are kept for a while (up to
// four per GB of memory, at most 32), so going back to a site needs no new
// process and finds its caches warm, as in Safari and WebKitGTK.
// SUMMIT_WEBPROCESS_CACHE=0 turns it off.
static Ref<API::ProcessPoolConfiguration> processPoolConfigurationHaiku()
{
    auto configuration = API::ProcessPoolConfiguration::create();
    const char* cache = std::getenv("SUMMIT_WEBPROCESS_CACHE");
    configuration->setUsesWebProcessCache(!cache || std::strcmp(cache, "0"));
    return configuration;
}

#if ENABLE(WK_WEB_EXTENSIONS)
static Ref<WebExtensionController> createNativeExtensionController(WebsiteDataStore& store, const String& storageDirectory)
{
    auto configuration = store.isPersistent() ? WebExtensionControllerConfiguration::createDefault() : WebExtensionControllerConfiguration::createNonPersistent();
    if (store.isPersistent()) {
        ASSERT(!storageDirectory.isEmpty());
        configuration->setStorageDirectory(storageDirectory);
    }
    configuration->setDefaultWebsiteDataStore(&store);
    return WebExtensionController::create(WTF::move(configuration));
}
#endif

#if ENABLE(WK_WEB_EXTENSIONS)
// The browser commands of service workers (BrowserCommandBrokerHaiku owner).
static constexpr uint64_t serviceWorkerCommandOwnerHaiku = std::numeric_limits<uint64_t>::max() - 1;

// clients.openWindow() of a service worker, which a click on its notification
// calls (a push message's, Summit #148): the host opens the page in a tab,
// as for an extension's tabs.create(), in the store's container, and raises
// its window. WebKit's default client opens nothing, so the click did nothing.
class WebsiteDataStoreClientHaiku final : public WebsiteDataStoreClient {
public:
    WebsiteDataStoreClientHaiku(std::weak_ptr<BrowserCommandBrokerHaiku> commands, std::weak_ptr<BrowserTabRegistryHaiku> tabs, uint32_t container)
        : m_commands(WTF::move(commands))
        , m_tabs(WTF::move(tabs))
        , m_container(container)
    {
    }

    void openWindowFromServiceWorker(const String& url, const WebCore::SecurityOriginData&, CompletionHandler<void(WebPageProxy*)>&& completion) final
    {
        auto commands = m_commands.lock();
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        bool complete = commands && commands->hasListener()
            && message.AddUInt32("command", B_WEBKIT_BROWSER_OPEN_TAB) == B_OK
            && message.AddString("url", makeUTF8CString(url).legacyCStringPointer()) == B_OK
            && message.AddBool("active", true) == B_OK
            && message.AddInt32("index", -1) == B_OK
            && (!m_container || message.AddUInt32("container", m_container) == B_OK);
        if (!complete) {
            completion(nullptr);
            return;
        }
        commands->request(serviceWorkerCommandOwnerHaiku, WTF::move(message), [commands = m_commands, tabs = m_tabs, completion = WTF::move(completion)](BrowserCommandBrokerHaiku::Result&& result) mutable {
            RefPtr page = result.status == B_OK && !result.createdPages.isEmpty() ? WebProcessProxy::webPage(result.createdPages.first()) : nullptr;
            if (page)
                focusWindowOfPage(commands, tabs, *page);
            completion(page.get());
        });
    }

private:
    static void focusWindowOfPage(const std::weak_ptr<BrowserCommandBrokerHaiku>& weakCommands, const std::weak_ptr<BrowserTabRegistryHaiku>& weakTabs, WebPageProxy& page)
    {
        auto commands = weakCommands.lock();
        auto tabs = weakTabs.lock();
        auto tab = tabs ? tabs->tab(page.identifier()) : std::nullopt;
        auto window = tab ? tabs->window(tab->windowIdentifier) : std::nullopt;
        if (!commands || !window)
            return;
        BMessage focus(B_WEBKIT_BROWSER_COMMAND);
        focus.AddUInt32("command", B_WEBKIT_BROWSER_FOCUS_WINDOW);
        focus.AddMessenger("window", window->messenger);
        focus.AddUInt64("window_identifier", window->identifier);
        commands->request(serviceWorkerCommandOwnerHaiku, WTF::move(focus), [](BrowserCommandBrokerHaiku::Result&&) { });
    }

    const std::weak_ptr<BrowserCommandBrokerHaiku> m_commands;
    const std::weak_ptr<BrowserTabRegistryHaiku> m_tabs;
    const uint32_t m_container;
};
#endif

// Safari's tracking prevention (Summit #141), which is WebKit's own:
// Intelligent Tracking Prevention's statistics and its third-party cookie
// blocking (ThirdPartyCookieBlockingMode::All: a cross-site frame or request
// has only its partitioned cookies unless the user grants it storage access
// when it asks, document.requestStorageAccess()). On unless the host turns
// it off ("cross-site-tracking" 0 for "*"; SUMMIT_TRACKING_PREVENTION=0 for
// testing). The host's "cross-site-cookies" sites are exceptions, given as
// the store's persisted sites: their pages' third parties keep their cookies
// and tracking prevention leaves their website data alone (the network
// process, NetworkStorageSession.cpp).
static void applyTrackingPreventionHaiku(WebsiteDataStore& store, const HashMap<String, HashMap<String, int32_t>>& policies)
{
    bool enabled = true;
    if (auto policy = policies.find("cross-site-tracking"_s); policy != policies.end()) {
        if (auto value = policy->value.find("*"_s); value != policy->value.end())
            enabled = value->value;
    }
    if (const char* setting = getenv("SUMMIT_TRACKING_PREVENTION"); setting && *setting)
        enabled = strcmp(setting, "0");
    HashSet<URL> sites;
    if (auto policy = policies.find("cross-site-cookies"_s); policy != policies.end()) {
        for (auto& [site, value] : policy->value) {
            if (value <= 0 || site == "*"_s)
                continue;
            URL url { site.contains("://"_s) ? site : makeString("https://"_s, site) };
            if (url.isValid() && url.protocolIsInHTTPFamily() && !url.host().isEmpty())
                sites.add(WTF::move(url));
        }
    }
    store.setTrackingPreventionEnabled(enabled);
    store.setPersistedSiteURLs(WTF::move(sites));
}

WebViewContextHaiku::WebViewContextHaiku(Ref<WebsiteDataStore>&& dataStore, [[maybe_unused]] String extensionStorageDirectory)
    : m_dataStore(WTF::move(dataStore))
    , m_processPool(WebProcessPool::create(processPoolConfigurationHaiku()))
    , m_downloads(DownloadRegistryHaiku::create())
#if ENABLE(WK_WEB_EXTENSIONS)
    , m_extensionController(createNativeExtensionController(m_dataStore.get(), extensionStorageDirectory))
    , m_extensionPackages(ExtensionPackageRegistryHaiku::create(m_extensionController.copyRef(), !m_dataStore->isPersistent()))
    , m_browserTabs(m_extensionController->nativeBrowserTabs())
#else
    , m_browserTabs(std::make_shared<BrowserTabRegistryHaiku>())
#endif
    , m_sitePermissions(SitePermissionsHaiku::create(m_processPool.get(), !m_dataStore->isPersistent()))
#if ENABLE(WEBUSB)
    , m_usb(WebUSBBrokerHaiku::create(m_sitePermissions))
#endif
#if ENABLE(WEB_BLUETOOTH)
    , m_bluetooth(WebBluetoothBrokerHaiku::create(m_sitePermissions))
#endif
{
    ASSERT(RunLoop::isMain());
    m_processPool->setLegacyDownloadClient(m_downloads->createClient());
#if ENABLE(WK_WEB_EXTENSIONS)
    // Extensions with the downloads permission observe and start this
    // context's downloads; a private context keeps its own separate history.
    // Their resume() continues a paused download as the host's would.
    m_extensionController->nativeDownloads().attach(m_downloads, !m_dataStore->isPersistent(),
        [this](const String& url, const String& path, const String& validator, int64_t expectedSize, uint64_t continues, uint64_t& identifier) {
            return resumeDownload(url, path, validator, expectedSize, { }, identifier, continues);
        });
    if (m_dataStore->isPersistent())
        m_dataStore->setClient(makeUniqueRef<WebsiteDataStoreClientHaiku>(browserCommands(), m_browserTabs, 0));
#endif
}

WebViewContextHaiku::WebViewContextHaiku(Ref<WebsiteDataStore>&& dataStore, std::shared_ptr<WebViewContextHaiku> extensionOwner)
    : m_dataStore(WTF::move(dataStore))
    , m_processPool(WebProcessPool::create(processPoolConfigurationHaiku()))
    , m_downloads(DownloadRegistryHaiku::create())
#if ENABLE(WK_WEB_EXTENSIONS)
    , m_extensionController(extensionOwner->m_extensionController.copyRef())
    , m_extensionPackages(extensionOwner->m_extensionPackages)
#endif
    , m_browserTabs(extensionOwner->m_browserTabs)
    , m_extensionOwner(WTF::move(extensionOwner))
    , m_sitePermissions(SitePermissionsHaiku::create(m_processPool.get(), true))
#if ENABLE(WEBUSB)
    , m_usb(WebUSBBrokerHaiku::create(m_sitePermissions))
#endif
#if ENABLE(WEB_BLUETOOTH)
    , m_bluetooth(WebBluetoothBrokerHaiku::create(m_sitePermissions))
#endif
{
    ASSERT(RunLoop::isMain());
    // Downloads of private pages stay out of extensions' downloads API.
    m_processPool->setLegacyDownloadClient(m_downloads->createClient());
}

WebViewContextHaiku::WebViewContextHaiku(Ref<WebsiteDataStore>&& dataStore, std::shared_ptr<WebViewContextHaiku> owner, uint32_t container)
    : m_dataStore(WTF::move(dataStore))
    , m_processPool(owner->m_processPool.copyRef())
    , m_downloads(owner->m_downloads)
#if ENABLE(WK_WEB_EXTENSIONS)
    , m_extensionController(owner->m_extensionController.copyRef())
    , m_extensionPackages(owner->m_extensionPackages)
#endif
    , m_browserTabs(owner->m_browserTabs)
    , m_extensionOwner(WTF::move(owner))
    , m_container(container)
    , m_sitePermissions(m_extensionOwner->m_sitePermissions)
#if ENABLE(WEBUSB)
    , m_usb(m_extensionOwner->m_usb)
#endif
#if ENABLE(WEB_BLUETOOTH)
    , m_bluetooth(m_extensionOwner->m_bluetooth)
#endif
{
    ASSERT(RunLoop::isMain());
    // One process pool serves the profile and its containers: WebKit keeps
    // web processes of different stores apart, and downloads, site
    // permissions and extensions' native objects stay the profile's.
#if ENABLE(WK_WEB_EXTENSIONS)
    if (m_dataStore->isPersistent())
        m_dataStore->setClient(makeUniqueRef<WebsiteDataStoreClientHaiku>(browserCommands(), m_browserTabs, m_container));
#endif
}

WebViewContextHaiku::~WebViewContextHaiku()
{
    ASSERT(RunLoop::isMain());
    // Everything but the store is the owner's.
    if (m_container)
        return;
#if ENABLE(WEBUSB)
    m_usb->shutdown();
#endif
#if ENABLE(WEB_BLUETOOTH)
    m_bluetooth->shutdown();
#endif
    m_sitePermissions->shutdown();
    if (m_extensionOwner) {
        // The extensions, their prompts and commands are the owner's.
        m_downloads->shutdown();
        return;
    }
#if ENABLE(WK_WEB_EXTENSIONS)
    m_extensionController->nativeDownloads().shutdown();
#endif
    m_downloads->shutdown();
#if ENABLE(WK_WEB_EXTENSIONS)
    m_extensionPackages->shutdown();
#endif
    if (auto prompts = permissionPrompts())
        prompts->shutdown();
    if (auto commands = browserCommands())
        commands->shutdown();
}

void WebViewContextHaiku::allowServerCertificate(const String& host, const String& sha256)
{
    ASSERT(RunLoop::isMain());
    // The user's decisions are the profile's, in every container.
    if (m_container) {
        m_extensionOwner->allowServerCertificate(host, sha256);
        return;
    }
    if (host.isEmpty() || sha256.isEmpty())
        return;
    m_allowedServerCertificates.ensure(host.convertToASCIILowercase(), [] {
        return HashSet<String> { };
    }).iterator->value.add(sha256.convertToASCIILowercase());
}

void WebViewContextHaiku::forgetServerCertificates(const String& host)
{
    ASSERT(RunLoop::isMain());
    if (m_container) {
        m_extensionOwner->forgetServerCertificates(host);
        return;
    }
    if (host.isEmpty())
        m_allowedServerCertificates.clear();
    else
        m_allowedServerCertificates.remove(host.convertToASCIILowercase());
}

bool WebViewContextHaiku::allowsServerCertificate(const String& host, const String& sha256) const
{
    ASSERT(RunLoop::isMain());
    if (m_container)
        return m_extensionOwner->allowsServerCertificate(host, sha256);
    auto iterator = m_allowedServerCertificates.find(host.convertToASCIILowercase());
    return iterator != m_allowedServerCertificates.end()
        && iterator->value.contains(sha256.convertToASCIILowercase());
}

void WebViewContextHaiku::setSitePolicy(const String& policy, const String& origin, int32_t value)
{
    ASSERT(RunLoop::isMain());
    if (m_container) {
        m_extensionOwner->setSitePolicy(policy, origin, value);
        return;
    }
    if (policy.isEmpty() || origin.isEmpty())
        return;
    auto& origins = m_sitePolicies.ensure(policy, [] { return HashMap<String, int32_t> { }; }).iterator->value;
    if (value < 0)
        origins.remove(origin.convertToASCIILowercase());
    else
        origins.set(origin.convertToASCIILowercase(), value);
    if (policy == "cross-site-tracking"_s || policy == "cross-site-cookies"_s) {
        applyTrackingPreventionHaiku(m_dataStore.get(), m_sitePolicies);
        if (m_containers) {
            for (auto& identity : m_containers->identities()) {
                if (auto* store = m_containers->existingDataStore(identity.identifier))
                    applyTrackingPreventionHaiku(*store, m_sitePolicies);
            }
        }
    }
}

std::optional<int32_t> WebViewContextHaiku::sitePolicy(const String& policy, const String& origin) const
{
    ASSERT(RunLoop::isMain());
    if (m_container)
        return m_extensionOwner->sitePolicy(policy, origin);
    auto origins = m_sitePolicies.find(policy);
    if (origins == m_sitePolicies.end())
        return std::nullopt;
    if (auto found = origins->value.find(origin.convertToASCIILowercase()); found != origins->value.end())
        return found->value;
    if (auto fallback = origins->value.find("*"_s); fallback != origins->value.end())
        return fallback->value;
    return std::nullopt;
}

std::optional<int32_t> WebViewContextHaiku::sitePolicyForHost(const String& policy, const String& host) const
{
    ASSERT(RunLoop::isMain());
    if (m_container)
        return m_extensionOwner->sitePolicyForHost(policy, host);
    auto sites = m_sitePolicies.find(policy);
    if (sites == m_sitePolicies.end() || sites->value.isEmpty() || host.isEmpty())
        return std::nullopt;
    // example.com covers www.example.com and its other subdomains.
    String name = host.convertToASCIILowercase();
    while (true) {
        if (auto found = sites->value.find(name); found != sites->value.end())
            return found->value;
        auto dot = name.find('.');
        if (dot == notFound)
            return std::nullopt;
        name = name.substring(dot + 1);
    }
}

bool WebViewContextHaiku::contentBlockerOffFor(const String& host) const
{
    auto value = sitePolicyForHost("content-blocker"_s, host);
    return value && !*value;
}

bool WebViewContextHaiku::fingerprintingProtectionFor(const String& host) const
{
    ASSERT(RunLoop::isMain());
    // Tor windows (#330) are always protected: no site can turn it off there.
    if (m_isTorHaiku)
        return true;
    // SUMMIT_FINGERPRINTING_PROTECTION=0 or 1 overrides the host's choice
    // for every site (testing).
    static const std::optional<bool> forced = []() -> std::optional<bool> {
        const char* value = getenv("SUMMIT_FINGERPRINTING_PROTECTION");
        if (!value || !*value)
            return std::nullopt;
        return strcmp(value, "0");
    }();
    if (forced)
        return *forced;
    if (auto value = sitePolicyForHost("fingerprinting"_s, host))
        return *value > 0;
    auto value = sitePolicy("fingerprinting"_s, "*"_s);
    return value && *value > 0;
}

void WebViewContextHaiku::setNetworkSettings(String&& json)
{
    auto value = JSON::Value::parseJSON(json);
    RefPtr object = value ? value->asObject() : nullptr;
    m_sendsGlobalPrivacyControl = object && object->getBoolean("gpc"_s).value_or(false);
    // Once a Tor session, always one: its pages were made without WebRTC.
    if (object && object->getObject("tor"_s))
        m_isTorHaiku = true;
    NetworkProcessProxy::setNetworkSettingsHaiku(m_dataStore->sessionID(), WTF::move(json));
}

void WebViewContextHaiku::setFingerprintingScriptHosts(Vector<String>&& hosts)
{
    ASSERT(RunLoop::isMain());
    // Shared with WPE (Platform/summit/SummitFingerprinting.cpp): every web
    // process gets the list now, new ones when they start.
    setSummitFingerprintingScriptHosts(hosts);
}

ScriptTrackingPrivacyRules WebViewContextHaiku::fingerprintingScriptRules()
{
    return summitFingerprintingScriptRules();
}

std::optional<uint64_t> WebViewContextHaiku::fingerprintingSaltFor(const URL& url) const
{
    ASSERT(RunLoop::isMain());
    auto host = url.host().toString();
    if (host.isEmpty() || !fingerprintingProtectionFor(host))
        return std::nullopt;
    if (!m_fingerprintingSecret)
        m_fingerprintingSecret = makeSummitFingerprintingSecret();
    // HMAC-SHA256 of the site under this context's secret
    // (Platform/summit/SummitFingerprinting.cpp, shared with WPE).
    return summitFingerprintingSalt(*m_fingerprintingSecret, url);
}

WebsiteDataStore& WebViewContextHaiku::dataStore() const
{
    return m_dataStore.get();
}

status_t WebViewContextHaiku::enableRemoteAutomation(const String& address, uint16_t port, const String& browserName, const String& browserVersion)
{
    ASSERT(RunLoop::isMain());
#if ENABLE(REMOTE_INSPECTOR) && ENABLE(WEBDRIVER_MOUSE_INTERACTIONS) && ENABLE(WK_WEB_EXTENSIONS)
    // Only a profile's own context: its browsing contexts open as its tabs.
    if (m_extensionOwner)
        return B_NOT_ALLOWED;
    auto commands = browserCommands();
    if (!commands)
        return B_NOT_SUPPORTED;
    // The socket server takes one client, served by one process pool.
    if (Inspector::RemoteInspector::singleton().client())
        return B_BUSY;
    if (!Inspector::RemoteInspectorServer::singleton().isRunning()
        && !Inspector::RemoteInspectorServer::singleton().start(makeUTF8CString(address), port))
        return B_ERROR;
    m_processPool->setAutomationClient(makeUnique<AutomationClientHaiku>(m_processPool.get(), commands, m_browserTabs, browserName, browserVersion));
    return B_OK;
#else
    UNUSED_PARAM(address);
    UNUSED_PARAM(port);
    UNUSED_PARAM(browserName);
    UNUSED_PARAM(browserVersion);
    return B_NOT_SUPPORTED;
#endif
}

std::shared_ptr<BrowserCommandBrokerHaiku> WebViewContextHaiku::browserCommands() const
{
    ASSERT(RunLoop::isMain());
#if ENABLE(WK_WEB_EXTENSIONS)
    return m_extensionController->nativeBrowserCommands();
#else
    return nullptr;
#endif
}

std::shared_ptr<ExtensionPermissionPromptHaiku> WebViewContextHaiku::permissionPrompts() const
{
    ASSERT(RunLoop::isMain());
#if ENABLE(WK_WEB_EXTENSIONS)
    return m_extensionController->nativePermissionPrompts();
#else
    return nullptr;
#endif
}

std::shared_ptr<ExtensionPackageRegistryHaiku> WebViewContextHaiku::extensionPackages() const
{
    ASSERT(RunLoop::isMain());
#if ENABLE(WK_WEB_EXTENSIONS)
    return m_extensionPackages;
#else
    return nullptr;
#endif
}

std::shared_ptr<WebViewContextHaiku> WebViewContextHaiku::adopt(WebViewContextHaiku* created)
{
    return { created, [](WebViewContextHaiku* context) {
        if (RunLoop::isMain())
            delete context;
        else
            RunLoop::mainSingleton().dispatch([context] { delete context; });
    } };
}

std::shared_ptr<WebViewContextHaiku> WebViewContextHaiku::adopt(Ref<WebsiteDataStore>&& dataStore, String extensionStorageDirectory)
{
    return adopt(new WebViewContextHaiku(WTF::move(dataStore), WTF::move(extensionStorageDirectory)));
}

std::shared_ptr<WebViewContextHaiku> WebViewContextHaiku::createPrivate(std::shared_ptr<WebViewContextHaiku> extensionOwner)
{
    ASSERT(RunLoop::isMain());
    if (!extensionOwner || !extensionOwner->m_dataStore->isPersistent())
        return nullptr;
    Ref store = WebsiteDataStore::createNonPersistent();
    applyTrackingPreventionHaiku(store.get(), { });
    return adopt(new WebViewContextHaiku(WTF::move(store), WTF::move(extensionOwner)));
}

std::shared_ptr<WebViewContextHaiku> WebViewContextHaiku::createContainer(std::shared_ptr<WebViewContextHaiku> owner, uint32_t container)
{
    ASSERT(RunLoop::isMain());
    if (!owner || owner->m_container || !owner->m_containers || !container)
        return nullptr;
    RefPtr store = owner->m_containers->dataStore(container);
    if (!store)
        return nullptr;
    return adopt(new WebViewContextHaiku(store.releaseNonNull(), WTF::move(owner), container));
}

const std::shared_ptr<ContextualIdentitiesHaiku>& WebViewContextHaiku::containers() const
{
    return m_container ? m_extensionOwner->m_containers : m_containers;
}

// A persistent store with its directories under profile (Cache, Data), as
// for the profile itself and for each of its containers.
static RefPtr<WebsiteDataStore> createPersistentDataStoreHaiku(const String& profile, PAL::SessionID session, status_t& status)
{
    auto cache = storageDirectoryPathHaiku(true, profile, "Cache"_s, true);
    auto data = storageDirectoryPathHaiku(false, profile, "Data"_s, true);
    if (cache.isEmpty() || data.isEmpty()) {
        status = B_IO_ERROR;
        return nullptr;
    }

    // Use WebKit's complete directory initialization so new storage backends
    // inherit these same profile roots. Curl's cookie path is not initialized
    // by the common non-Cocoa implementation, so supply it explicitly.
    auto configuration = WebsiteDataStoreConfiguration::createWithBaseDirectories(cache, data);
    // Compiled scripts kept between visits (CachedScriptSourceProviderHaiku.cpp):
    // web processes inherit this, the first persistent profile's.
    setenv("WEBKIT_HAIKU_BYTECODE_CACHE", makeUTF8CString(FileSystem::pathByAppendingComponent(cache, "JavaScript"_s)).legacyCStringPointer(), 0);
    configuration->setCookieStorageFile(FileSystem::pathByAppendingComponent(data, "Cookies.db"_s));
    configuration->setSearchFieldHistoryDirectory(storageDirectoryPathHaiku(false, data, "SearchFieldHistory"_s, true));
    configuration->setEnhancedSecurityDirectory(storageDirectoryPathHaiku(false, data, "EnhancedSecurity"_s, true));
    if (auto type = FileSystem::fileTypeFollowingSymlinks(configuration->cookieStorageFile()); type && *type != FileSystem::FileType::Regular) {
        status = B_BAD_VALUE;
        return nullptr;
    }

    const auto& paths = configuration->directories();
    // Directory creation failure must not silently turn one backend into an
    // in-memory store or cause it to fall back to another profile's defaults.
    for (const auto* path : {
        &paths.alternativeServicesDirectory, &paths.cacheStorageDirectory,
        &paths.cookieStorageFile, &paths.deviceIdHashSaltsStorageDirectory,
#if ENABLE(ENCRYPTED_MEDIA)
        &paths.mediaKeysHashSaltsStorageDirectory,
#endif
        &paths.generalStorageDirectory, &paths.hstsStorageDirectory,
        &paths.indexedDBDatabaseDirectory, &paths.isolatedSitesDirectory,
        &paths.localStorageDirectory, &paths.mediaCacheDirectory,
        &paths.mediaKeysStorageDirectory, &paths.networkCacheDirectory,
        &paths.resourceLoadStatisticsDirectory, &paths.searchFieldHistoryDirectory,
        &paths.serviceWorkerRegistrationDirectory, &paths.webSQLDatabaseDirectory,
#if ENABLE(CONTENT_EXTENSIONS)
        &paths.resourceMonitorThrottlerDirectory,
#endif
        &paths.enhancedSecurityDirectory,
    }) {
        if (path->isEmpty()) {
            status = B_IO_ERROR;
            return nullptr;
        }
    }
    status = B_OK;
    return WebsiteDataStore::create(WTF::move(configuration), session);
}

std::shared_ptr<WebViewContextHaiku> WebViewContextHaiku::create(const char* profilePath, bool privateBrowsing, status_t& status)
{
    ASSERT(RunLoop::isMain());
    status = B_OK;
    if (privateBrowsing) {
        Ref store = WebsiteDataStore::createNonPersistent();
        applyTrackingPreventionHaiku(store.get(), { });
        return adopt(WTF::move(store));
    }

    String requestedPath = String::fromUTF8(profilePath);
    if (profilePath && (requestedPath.isEmpty() || !requestedPath.startsWith('/'))) {
        status = B_BAD_VALUE;
        return nullptr;
    }
    auto profile = storageDirectoryPathHaiku(false, requestedPath, emptyString(), true);
    if (profile.isEmpty()) {
        status = B_IO_ERROR;
        return nullptr;
    }
    RefPtr store = createPersistentDataStoreHaiku(profile, PAL::SessionID::generatePersistentSessionID(), status);
    if (!store)
        return nullptr;
    applyTrackingPreventionHaiku(*store, { });
    // JavaScriptConfiguration is a Cocoa-only configuration input. Its common
    // Haiku default stays empty instead of enabling an unrelated configuration.
    String extensionStorageDirectory;
#if ENABLE(WK_WEB_EXTENSIONS)
    extensionStorageDirectory = storageDirectoryPathHaiku(false, profile, "WebExtensions"_s, true);
    if (extensionStorageDirectory.isEmpty()) {
        status = B_IO_ERROR;
        return nullptr;
    }
    // Stage extension packages beside the profile they belong to. The system
    // temporary directory can be on a different, much smaller volume, where a
    // failed copy would silently leave every extension unloaded.
    setWebExtensionStagingDirectoryHaiku(profile);
#endif
    auto context = adopt(store.releaseNonNull(), WTF::move(extensionStorageDirectory));
    // Firefox's containers (contextualIdentities), each a store of its own
    // under Containers/. SUMMIT_CONTAINERS=0 leaves the profile without them.
    if (const char* setting = getenv("SUMMIT_CONTAINERS"); !setting || strcmp(setting, "0")) {
        context->m_containers = ContextualIdentitiesHaiku::create(profile, [weakContext = std::weak_ptr<WebViewContextHaiku>(context)](const String& directory, uint32_t container) -> RefPtr<WebsiteDataStore> {
#if ENABLE(WK_WEB_EXTENSIONS)
            auto session = webExtensionContainerSessionID(container);
#else
            UNUSED_PARAM(container);
            auto session = PAL::SessionID::generatePersistentSessionID();
#endif
            status_t status;
            RefPtr store = createPersistentDataStoreHaiku(directory, session, status);
            // A container's pages are protected as the profile's are.
            if (store) {
                auto context = weakContext.lock();
                applyTrackingPreventionHaiku(*store, context ? context->m_sitePolicies : HashMap<String, HashMap<String, int32_t>> { });
            }
            return store;
        });
#if ENABLE(WK_WEB_EXTENSIONS)
        if (context->m_containers)
            context->m_extensionController->setNativeContainersHaiku(context->m_containers);
#endif
    }
    return context;
}

std::shared_ptr<WebViewContextHaiku> WebViewContextHaiku::defaultContext(status_t& status)
{
    ASSERT(RunLoop::isMain());
    static NeverDestroyed<std::weak_ptr<WebViewContextHaiku>> weakContext;
    auto context = weakContext.get().lock();
    if (context) {
        status = B_OK;
        return context;
    }
    context = create(nullptr, false, status);
    weakContext.get() = context;
    return context;
}

void WebViewContextHaiku::configure(API::PageConfiguration& configuration) const
{
    ASSERT(RunLoop::isMain());
    configuration.setProcessPool(m_processPool.copyRef());
    configuration.setWebsiteDataStore(m_dataStore.copyRef());
#if ENABLE(WK_WEB_EXTENSIONS)
    configuration.setWebExtensionController(m_extensionController.copyRef());
#endif
}

void WebViewContextHaiku::download(WebPageProxy& page, const WebCore::ResourceRequest& request, const BMessenger& view)
{
    ASSERT(RunLoop::isMain());
    Ref download = m_processPool->download(m_dataStore.get(), &page, request, { });
    // Register before a DidStart/error reply so the explicit operation has the
    // same native client and lifetime rules as a navigation-triggered download.
    m_downloads->registerDownload(download.get(), view);
}

status_t WebViewContextHaiku::resumeDownload(const String& address, const String& path, const String& validator, int64_t expectedSize,
    const BMessenger& view, uint64_t& identifier, uint64_t continues)
{
    ASSERT(RunLoop::isMain());
    URL url { address };
    if (!url.isValid() || !url.protocolIsInHTTPFamily())
        return B_BAD_VALUE;
    // A header value: ETags and dates are printable ASCII.
    for (auto character : StringView(validator).codeUnits()) {
        if (character < 0x20 || character > 0x7e)
            return B_BAD_VALUE;
    }
    DownloadRegistryHaiku::Resume resume;
    if (auto status = m_downloads->prepareResume(path, validator, expectedSize, resume); status != B_OK)
        return status;
    resume.continues = continues;
    WebCore::ResourceRequest request(WTF::move(url));
    if (resume.offset) {
        request.setHTTPHeaderField(WebCore::HTTPHeaderName::Range, makeString("bytes="_s, resume.offset, '-'));
        if (!validator.isEmpty())
            request.setHTTPHeaderField(WebCore::HTTPHeaderName::IfRange, validator);
    }
    Ref download = m_processPool->download(m_dataStore.get(), nullptr, request, std::nullopt);
    identifier = download->downloadID().toUInt64();
    m_downloads->registerDownload(download.get(), view, { }, &resume);
    return B_OK;
}

} // namespace WebKit
