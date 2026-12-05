/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include <Messenger.h>
#include <SupportDefs.h>
#include <array>
#include <memory>
#include <optional>
#include <wtf/Forward.h>
#include <wtf/HashMap.h>
#include <wtf/HashSet.h>
#include <wtf/Ref.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

class BWebKitNavigationFilter;
namespace API { class PageConfiguration; }
namespace WebCore { class ResourceRequest; }

namespace WebKit {

struct ScriptTrackingPrivacyRules;

class BrowserCommandBrokerHaiku;
class ContextualIdentitiesHaiku;
class BrowserTabRegistryHaiku;
class DownloadRegistryHaiku;
class ExtensionPermissionPromptHaiku;
class ExtensionPackageRegistryHaiku;
class SitePermissionsHaiku;
#if ENABLE(WEBUSB)
class WebUSBBrokerHaiku;
#endif
#if ENABLE(WEB_BLUETOOTH)
class WebBluetoothBrokerHaiku;
#endif
class WebExtensionController;
class WebPageProxy;
class WebProcessPool;
class WebsiteDataStore;

// References to WebKit objects are created, inspected and released on the
// application thread. The shared owner itself may travel across native loopers.
class WebViewContextHaiku final {
public:
    static std::shared_ptr<WebViewContextHaiku> create(const char*, bool, status_t&);
    static std::shared_ptr<WebViewContextHaiku> defaultContext(status_t&);
    // A private context whose pages are controlled by the extensions of
    // extensionOwner, as one extension runtime spans normal and private
    // windows in other browsers. Only extensions allowed in private browsing
    // see or act on its pages. It keeps extensionOwner alive.
    static std::shared_ptr<WebViewContextHaiku> createPrivate(std::shared_ptr<WebViewContextHaiku> extensionOwner);
    // The pages of one of owner's containers (contextualIdentities): its own
    // persistent website data store, everything else (process pool,
    // extensions, downloads, site permissions, trusted certificates) the
    // owner's. Null when owner has no such container.
    static std::shared_ptr<WebViewContextHaiku> createContainer(std::shared_ptr<WebViewContextHaiku> owner, uint32_t container);
    // The containers of a persistent profile (null for a private context);
    // a container context answers with its owner's.
    const std::shared_ptr<ContextualIdentitiesHaiku>& containers() const;
    // Zero, or the container whose store this context's pages use.
    uint32_t container() const { return m_container; }
    // Views of one browser window must share this: a profile's own context
    // and its containers' do, a private context has its own.
    const WebViewContextHaiku& tabFamily() const { return m_container ? *m_extensionOwner : *this; }
    ~WebViewContextHaiku();
    void configure(API::PageConfiguration&) const;
    const std::shared_ptr<DownloadRegistryHaiku>& downloads() const { return m_downloads; }
    const std::shared_ptr<BrowserTabRegistryHaiku>& browserTabs() const { return m_browserTabs; }
    WebsiteDataStore& dataStore() const;
    std::shared_ptr<ExtensionPermissionPromptHaiku> permissionPrompts() const;
    // Null when this build has no extension support.
    std::shared_ptr<BrowserCommandBrokerHaiku> browserCommands() const;
    std::shared_ptr<ExtensionPackageRegistryHaiku> extensionPackages() const;
    WebExtensionController& extensionController() const { return m_extensionController.get(); }
    void download(WebPageProxy&, const WebCore::ResourceRequest&, const BMessenger&);
    // BWebKitContext::ResumeDownload: a download with no page that continues
    // the partial file at path (or starts afresh). Application thread.
    // continues, when known, names the download it carries on.
    status_t resumeDownload(const String& url, const String& path, const String& validator, int64_t expectedSize,
        const BMessenger& view, uint64_t& identifier, uint64_t continues = 0);
    // Notifications and location: requests, the host's decisions, providers.
    const std::shared_ptr<SitePermissionsHaiku>& sitePermissions() const { return m_sitePermissions; }
#if ENABLE(WEBUSB)
    const std::shared_ptr<WebUSBBrokerHaiku>& usb() const { return m_usb; }
#endif
#if ENABLE(WEB_BLUETOOTH)
    const std::shared_ptr<WebBluetoothBrokerHaiku>& bluetooth() const { return m_bluetooth; }
#endif
    // Server certificates the user trusts for a host although they failed
    // verification, by SHA-256 of the DER leaf certificate (lower-case hex).
    // Application thread only.
    void allowServerCertificate(const String& host, const String& sha256);
    void forgetServerCertificates(const String& host);
    bool allowsServerCertificate(const String& host, const String& sha256) const;
    // What pages of an origin ("scheme://host[:port]", or "*" for every
    // origin without its own) may do without asking: "autoplay" (0 play
    // media, 1 only without sound, 2 nothing until the user interacts) and
    // "popups" (1 open windows without a click, 0 the usual rule). A
    // negative value removes the origin's entry. Applied to main-frame
    // navigations from then on. Application thread only.
    void setSitePolicy(const String& policy, const String& origin, int32_t value);
    std::optional<int32_t> sitePolicy(const String& policy, const String& origin) const;
    // The value of a host-name policy for host's site: its own entry or that
    // of a domain it is under ("example.com" covers www.example.com), else
    // none. The "*" entry is not consulted. Application thread only.
    std::optional<int32_t> sitePolicyForHost(const String& policy, const String& host) const;
    // Whether the user turned Summit's content blocker off for host's site
    // ("content-blocker" 0 for the host or a domain it is under, #318).
    bool contentBlockerOffFor(const String& host) const;
    // Fingerprinting protection (#322, #323): "fingerprinting" 1 for "*"
    // protects every site (0 or no entry: none), and 0 or 1 for a host name
    // ("example.com" covers its subdomains) excepts a site or protects it.
    // For a protected page, the noise salt of its site (registrable domain,
    // or host) and this context: the first eight bytes of HMAC-SHA256 of
    // the site under a random secret of the context, which lives as long as
    // the context does (Summit's run, a private session, a container).
    // Application thread only.
    bool fingerprintingProtectionFor(const String& host) const;
    std::optional<uint64_t> fingerprintingSaltFor(const URL&) const;
    // Known fingerprinting scripts (#323): sites (registrable domains)
    // whose scripts, as third parties on a protected page, get WebKit's
    // script tracking privacy. The list is the same for every context:
    // this sends it to the context's web processes, and new ones get it at
    // launch (fingerprintingScriptRules). Application thread only.
    void setFingerprintingScriptHosts(Vector<String>&&);
    // BWebKitContext::SetNetworkSettings (#325, #327, #329, #338): sent to
    // the network process for this context's session; GPC also reaches the
    // pages (navigator.globalPrivacyControl). Application thread.
    void setNetworkSettings(String&& json);
    bool sendsGlobalPrivacyControl() const { return m_sendsGlobalPrivacyControl; }
    // The session of Tor windows (Summit #330): network settings with "tor".
    bool isTorHaiku() const { return m_isTorHaiku; }
    // BWebKitContext::SetNavigationFilter (#324, #326). Application thread.
    void setNavigationFilter(std::shared_ptr<BWebKitNavigationFilter>&& filter) { m_navigationFilter = WTF::move(filter); }
    const std::shared_ptr<BWebKitNavigationFilter>& navigationFilter() const { return m_navigationFilter; }
    static ScriptTrackingPrivacyRules fingerprintingScriptRules();
    // BWebKitContext::EnableRemoteAutomation. Application thread.
    status_t enableRemoteAutomation(const String& address, uint16_t port, const String& browserName, const String& browserVersion);

private:
    explicit WebViewContextHaiku(Ref<WebsiteDataStore>&&, String extensionStorageDirectory);
    WebViewContextHaiku(Ref<WebsiteDataStore>&&, std::shared_ptr<WebViewContextHaiku> extensionOwner);
    WebViewContextHaiku(Ref<WebsiteDataStore>&&, std::shared_ptr<WebViewContextHaiku> owner, uint32_t container);
    static std::shared_ptr<WebViewContextHaiku> adopt(WebViewContextHaiku*);
    static std::shared_ptr<WebViewContextHaiku> adopt(Ref<WebsiteDataStore>&&, String extensionStorageDirectory = { });

    const Ref<WebsiteDataStore> m_dataStore;
    const Ref<WebProcessPool> m_processPool;
    const std::shared_ptr<DownloadRegistryHaiku> m_downloads;
#if ENABLE(WK_WEB_EXTENSIONS)
    const Ref<WebExtensionController> m_extensionController;
    const std::shared_ptr<ExtensionPackageRegistryHaiku> m_extensionPackages;
#endif
    const std::shared_ptr<BrowserTabRegistryHaiku> m_browserTabs;
    // Set when the extensions above are another context's.
    const std::shared_ptr<WebViewContextHaiku> m_extensionOwner;
    const uint32_t m_container { 0 };
    std::shared_ptr<ContextualIdentitiesHaiku> m_containers;
    HashMap<String, HashSet<String>> m_allowedServerCertificates;
    HashMap<String, HashMap<String, int32_t>> m_sitePolicies;
    mutable std::optional<std::array<uint8_t, 32>> m_fingerprintingSecret;
    bool m_sendsGlobalPrivacyControl { false };
    bool m_isTorHaiku { false };
    std::shared_ptr<BWebKitNavigationFilter> m_navigationFilter;
    const std::shared_ptr<SitePermissionsHaiku> m_sitePermissions;
#if ENABLE(WEBUSB)
    const std::shared_ptr<WebUSBBrokerHaiku> m_usb;
#endif
#if ENABLE(WEB_BLUETOOTH)
    const std::shared_ptr<WebBluetoothBrokerHaiku> m_bluetooth;
#endif
};

} // namespace WebKit
