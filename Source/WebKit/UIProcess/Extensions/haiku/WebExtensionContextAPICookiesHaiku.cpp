/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "APIHTTPCookieStore.h"
#include "ContextualIdentitiesHaiku.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionCookieHostAccess.h"
#include "WebExtensionCookieWriteParser.h"
#include "WebExtensionCookieQueryParser.h"
#include "WebExtensionCookiePartitionKey.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include "FrameTreeNodeData.h"
#include "WebExtensionFrameIdentifier.h"
#include "WebExtensionTab.h"
#include "WebPageProxy.h"
#include "WebsiteDataStore.h"
#if USE(CURL)
#include <WebCore/CookieUtil.h>
#else
#include <wtf/URL.h>
#endif
#include <algorithm>
#include <cmath>
#include <wtf/text/MakeString.h>
namespace WebKit {

// Whether a cookie of the domain is sent to the host (RFC 6265 domain
// matching, as libcurl's cookie store records domains: a leading dot for
// domain cookies).
static bool summitCookieDomainMatch(const String& cookieDomain, const String& host)
{
#if USE(CURL)
    return WebCore::CookieUtil::domainMatch(cookieDomain, host);
#else
    if (cookieDomain.isEmpty() || host.isEmpty())
        return false;
    if (cookieDomain == host)
        return true;
    auto domain = cookieDomain.startsWith('.') ? cookieDomain.substring(1) : cookieDomain;
    if (host == domain)
        return true;
    return host.length() > domain.length() && host.endsWith(makeString('.', domain)) && !URL::hostIsIPAddress(host);
#endif
}

static bool validCookieURL(const URL& url)
{
    return url.isValid() && url.protocolIsInHTTPFamily() && !url.host().isEmpty();
}
static bool hasCookieHostPermission(WebExtensionContext& context, const URL& url)
{
    if (!validCookieURL(url))
        return false;
    // Cookie access is profile-wide. Do not use tab metadata permissions or
    // temporary activeTab grants. Host permissions ignore match-pattern paths.
    auto& granted = context.grantedPermissionMatchPatterns();
    auto& denied = context.deniedPermissionMatchPatterns();
    return hasWebExtensionCookieHostAccess(url, granted, denied, WallTime::now());
}
static bool isCurrentCookieRequest(WebExtensionContext& context, WebsiteDataStore& store, WebExtensionContextIdentifier loadIdentifier, const URL& url)
{
    return context.isLoaded() && context.privilegedIdentifier() == loadIdentifier
        && context.hasPermission(WebExtensionPermission::cookies()) && context.websiteDataStore(store.sessionID()) == &store
        && (url.isEmpty() || hasCookieHostPermission(context, url));
}
static String normalizedCookieDomain(String domain)
{
    if (domain.startsWith('.'))
        domain = domain.substring(1);
    if (domain.startsWith('[') && domain.endsWith(']'))
        domain = domain.substring(1, domain.length() - 2);
    return domain.convertToASCIILowercase();
}
static URL cookieOrigin(const WebCore::Cookie& cookie)
{
    auto domain = normalizedCookieDomain(cookie.domain);
    if (domain.isEmpty() || domain.contains('/') || domain.contains('\\') || domain.contains('@')
        || domain.contains('?') || domain.contains('#') || domain.contains('\0'))
        return { };
    if (domain.contains(':'))
        domain = makeString('[', domain, ']');
    return URL { makeString(cookie.secure ? "https://"_s : "http://"_s, domain, '/') };
}
#if USE(SUMMIT_COOKIE_CHANGES)
void WebExtensionContext::cookiesDidChange(API::HTTPCookieStore& cookieStore, const Vector<WebCore::CookieChange>& changes)
{
    if (!isLoaded() || !hasPermission(WebExtensionPermission::cookies()))
        return;
    RefPtr store = websiteDataStore(cookieStore.sessionID());
    if (!store || &store->cookieStore() != &cookieStore)
        return;
    Vector<WebCore::CookieChange> permittedChanges;
    for (auto& change : changes) {
        if (hasCookieHostPermission(*this, cookieOrigin(change.cookie)))
            permittedChanges.append(change);
    }
    if (permittedChanges.isEmpty())
        return;
    auto loadIdentifier = privilegedIdentifier();
    constexpr auto type = WebExtensionEventListenerType::CookiesOnChanged;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, store = Ref { *store }, loadIdentifier, changes = WTF::move(permittedChanges)]() mutable {
        if (!isCurrentCookieRequest(*this, store.get(), loadIdentifier, { }))
            return;
        changes.removeAllMatching([&](auto& change) {
            return !hasCookieHostPermission(*this, cookieOrigin(change.cookie));
        });
        if (!changes.isEmpty())
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchCookiesChangedEvent(cookieStoreSessionHaiku(store.get()), changes));
    });
}
#else
void WebExtensionContext::cookiesDidChange(API::HTTPCookieStore&)
{
    // Changes come with their cookies (USE(SUMMIT_COOKIE_CHANGES)) or not at all.
}
#endif

WebsiteDataStore* WebExtensionContext::websiteDataStore(std::optional<PAL::SessionID> session) const
{
    RefPtr controller = extensionController();
    if (!controller || (session && !session->isValid()))
        return nullptr;
    RefPtr store = controller->websiteDataStore(session);
    if (store && !store->isPersistent() && !hasAccessToPrivateData()
        && store.get() != &controller->configuration().defaultWebsiteDataStore())
        return nullptr;
    return store.get();
}
PAL::SessionID WebExtensionContext::cookieStoreSessionHaiku(const WebsiteDataStore& store) const
{
    RefPtr controller = extensionController();
    if (controller && &store == &controller->configuration().defaultWebsiteDataStore())
        return webExtensionDefaultCookieStoreSessionID();
    return store.sessionID();
}

bool WebExtensionContext::isCookiesMessageAllowed(IPC::Decoder& message)
{
    return isLoadedAndPrivilegedMessage(message) && hasPermission(WebExtensionPermission::cookies());
}
void WebExtensionContext::fetchCookies(WebsiteDataStore& store, const URL& url, const WebExtensionCookieFilterParameters& filter, bool requireCookieHostPermission, CompletionHandler<void(std::expected<Vector<WebExtensionCookieParameters>, WebExtensionError>&&)>&& completion)
{
    if (!isLoaded() || !hasPermission(WebExtensionPermission::cookies()) || websiteDataStore(store.sessionID()) != &store
        || (!url.isEmpty() && !hasCookieHostPermission(*this, url))) {
        completion(toWebExtensionError("cookies"_s, nullString(), "cookie store or host permission is unavailable"_s));
        return;
    }
    if (filter.partitionKey && !isValidWebExtensionCookiePartitionKey(*filter.partitionKey)) {
        completion(toWebExtensionError("cookies"_s, nullString(), "invalid cookie partition key"_s));
        return;
    }
    for (auto* value : { &filter.name, &filter.domain, &filter.path }) {
        if (*value && (*value)->contains('\0')) {
            completion(toWebExtensionError("cookies"_s, nullString(), "invalid cookie filter"_s));
            return;
        }
    }
    auto loadIdentifier = privilegedIdentifier();
    auto received = [this, protectedThis = Ref { *this }, store = Ref { store }, url, filter, requireCookieHostPermission, loadIdentifier, completion = WTF::move(completion)](Vector<WebCore::Cookie>&& cookies) mutable {
        if (!isCurrentCookieRequest(*this, store.get(), loadIdentifier, url)) {
            completion(toWebExtensionError("cookies"_s, nullString(), "cookie access changed while the request was pending"_s));
            return;
        }
        Vector<WebExtensionCookieParameters> result;
        auto now = WallTime::now().secondsSinceEpoch().milliseconds();
        for (auto& cookie : cookies) {
            // An unpartitioned cookie's key is empty (curl) or null (soup).
            if ((filter.partitionKey && !(cookie.partitionKey.isEmpty() && filter.partitionKey->isEmpty()) && cookie.partitionKey != *filter.partitionKey)
                || (!cookie.session && (!cookie.expires || !std::isfinite(*cookie.expires) || *cookie.expires <= now)))
                continue;
            if (!url.isEmpty()) {
                auto path = url.path();
                if (!summitCookieDomainMatch(cookie.domain, url.host().toString())
                    || (cookie.secure && !url.protocolIs("https"_s))
                    || !(path == cookie.path || (path.startsWith(cookie.path)
                        && (cookie.path.endsWith('/') || (path.length() > cookie.path.length() && path[cookie.path.length()] == '/')))))
                    continue;
            }
            if ((filter.name && cookie.name != *filter.name) || (filter.path && cookie.path != *filter.path)
                || (filter.secure && cookie.secure != *filter.secure) || (filter.session && cookie.session != *filter.session))
                continue;
            if (filter.domain) {
                auto domain = normalizedCookieDomain(cookie.domain);
                auto requestedDomain = normalizedCookieDomain(*filter.domain);
                if (requestedDomain.isEmpty() || (domain != requestedDomain && !domain.endsWith(makeString('.', requestedDomain))))
                    continue;
            }
            if (requireCookieHostPermission && !hasCookieHostPermission(*this, cookieOrigin(cookie)))
                continue;
            result.append({ cookieStoreSessionHaiku(store.get()), WTF::move(cookie) });
        }
        std::stable_sort(result.begin(), result.end(), [](auto& first, auto& second) {
            if (first.cookie.path.length() != second.cookie.path.length())
                return first.cookie.path.length() > second.cookie.path.length();
            auto firstCreated = std::isfinite(first.cookie.created) ? first.cookie.created : 0;
            auto secondCreated = std::isfinite(second.cookie.created) ? second.cookie.created : 0;
            return firstCreated < secondCreated;
        });
        completion(WTF::move(result));
    };
    if (url.isEmpty() || !filter.partitionKey || !filter.partitionKey->isEmpty())
        protect(store.cookieStore())->cookies(WTF::move(received));
    else
        protect(store.cookieStore())->cookiesForURL(url.isolatedCopy(), WTF::move(received));
}
void WebExtensionContext::cookiesGetJSON(const String& details, CompletionHandler<void(std::expected<std::optional<WebExtensionCookieParameters>, WebExtensionError>&&)>&& completion)
{
    auto parsed = parseWebExtensionCookieQuery(JSON::Value::parseJSON(details).get(), WebExtensionCookieQueryKind::Get);
    if (!parsed) {
        completion(toWebExtensionError("cookies.get()"_s, nullString(), parsed.error()));
        return;
    }
    RefPtr store = websiteDataStore(parsed->session);
    if (!store) {
        completion(toWebExtensionError("cookies.get()"_s, nullString(), "invalid cookie store, name or URL"_s));
        return;
    }
    if (parsed->matchesNoCookie) {
        completion({ std::nullopt });
        return;
    }
    fetchCookies(*store, parsed->url, parsed->filter, false, [completion = WTF::move(completion)](auto&& result) mutable {
        if (!result)
            completion(std::unexpected(result.error()));
        else if (result->isEmpty())
            completion({ std::nullopt });
        else
            completion({ WTF::move(result->first()) });
    });
}
void WebExtensionContext::cookiesGetAll(std::optional<PAL::SessionID> session, IPC::Untrusted<URL>&& untrustedURL, const WebExtensionCookieFilterParameters& filter, CompletionHandler<void(std::expected<Vector<WebExtensionCookieParameters>, WebExtensionError>&&)>&& completion)
{
    // validCookieURL() below and fetchCookies()'s host permission check of
    // each cookie validate it.
    auto url = WTF::move(untrustedURL).unsafeExtractWithoutValidation(IPC::UnvalidatedReason::ValidatedElsewhere);
    RefPtr store = websiteDataStore(session);
    if (!store || (!url.isEmpty() && !validCookieURL(url))) {
        completion(toWebExtensionError("cookies.getAll()"_s, nullString(), "invalid cookie store or URL"_s));
        return;
    }
    fetchCookies(*store, url, filter, true, WTF::move(completion));
}
void WebExtensionContext::cookiesSetJSON(const String& details, CompletionHandler<void(std::expected<std::optional<WebExtensionCookieParameters>, WebExtensionError>&&)>&& completion)
{
    auto parsed = parseWebExtensionCookieWrite(JSON::Value::parseJSON(details).get());
    if (!parsed) {
        completion(toWebExtensionError("cookies.set()"_s, nullString(), parsed.error()));
        return;
    }
    RefPtr store = websiteDataStore(parsed->session);
    if (!store || !hasPermission(WebExtensionPermission::cookies()) || !hasCookieHostPermission(*this, parsed->url)) {
        completion(toWebExtensionError("cookies.set()"_s, nullString(), "cookie store or host permission is unavailable"_s));
        return;
    }
    auto loadIdentifier = privilegedIdentifier();
    store->cookieStore().setCookieWithResult(parsed->cookie, [this, protectedThis = Ref { *this }, store, loadIdentifier, url = parsed->url, completion = WTF::move(completion)](bool success, std::optional<WebCore::Cookie>&& cookie) mutable {
        if (!isCurrentCookieRequest(*this, *store, loadIdentifier, url)) {
            completion(toWebExtensionError("cookies.set()"_s, nullString(), "cookie access changed while the request was pending"_s));
            return;
        }
        if (!success) {
            completion(toWebExtensionError("cookies.set()"_s, nullString(), "cookie write could not be confirmed"_s));
            return;
        }
        if (!cookie)
            completion({ std::nullopt });
        else
            completion({ WebExtensionCookieParameters { cookieStoreSessionHaiku(*store), WTF::move(*cookie) } });
    });
}
void WebExtensionContext::cookiesRemoveJSON(const String& details, CompletionHandler<void(std::expected<std::optional<WebExtensionCookieParameters>, WebExtensionError>&&)>&& completion)
{
    auto parsed = parseWebExtensionCookieQuery(JSON::Value::parseJSON(details).get(), WebExtensionCookieQueryKind::Get);
    if (!parsed) {
        completion(toWebExtensionError("cookies.remove()"_s, nullString(), parsed.error()));
        return;
    }
    RefPtr store = websiteDataStore(parsed->session);
    if (!store) {
        completion(toWebExtensionError("cookies.remove()"_s, nullString(), "invalid cookie store, name or URL"_s));
        return;
    }
    if (parsed->matchesNoCookie) {
        completion({ std::nullopt });
        return;
    }
    auto loadIdentifier = privilegedIdentifier();
    fetchCookies(*store, parsed->url, parsed->filter, false, [this, protectedThis = Ref { *this }, store, url = parsed->url, loadIdentifier, completion = WTF::move(completion)](std::expected<Vector<WebExtensionCookieParameters>, WebExtensionError>&& result) mutable {
        if (!result) {
            completion(std::unexpected(result.error()));
            return;
        }
        if (!isCurrentCookieRequest(*this, *store, loadIdentifier, url)) {
            completion(toWebExtensionError("cookies.remove()"_s, nullString(), "cookie access changed while the request was pending"_s));
            return;
        }
        if (result->isEmpty()) {
            completion({ std::nullopt });
            return;
        }
        auto cookie = WTF::move(result->first());
        // Keep a distinct key copy: the callback captures the selected cookie.
        auto key = cookie.cookie;
        store->cookieStore().deleteCookieWithResult(key, [this, protectedThis = Ref { *this }, store, url, loadIdentifier, cookie = WTF::move(cookie), completion = WTF::move(completion)](bool success) mutable {
            if (!isCurrentCookieRequest(*this, *store, loadIdentifier, url))
                completion(toWebExtensionError("cookies.remove()"_s, nullString(), "cookie access changed while the request was pending"_s));
            else if (!success)
                completion(toWebExtensionError("cookies.remove()"_s, nullString(), "cookie deletion could not be confirmed"_s));
            else
                completion({ WTF::move(cookie) });
        });
    });
}
void WebExtensionContext::cookiesGetPartitionKeyHaiku(const String& detailsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    static constexpr auto apiName = "cookies.getPartitionKey()"_s;
    RefPtr value = JSON::Value::parseJSON(detailsJSON);
    RefPtr details = value ? value->asObject() : nullptr;
    if (!details) {
        completion(toWebExtensionError(apiName, "details"_s, "it must be an object"_s));
        return;
    }
    // The tab is required; the frame is its main frame unless frameId or
    // documentId names another.
    auto tabNumber = details->getValue("tabId"_s) ? details->getValue("tabId"_s)->asDouble() : std::nullopt;
    auto tabIdentifier = tabNumber ? toWebExtensionTabIdentifier(*tabNumber) : std::nullopt;
    RefPtr tab = tabIdentifier ? getTab(*tabIdentifier) : nullptr;
    RefPtr page = tab ? tab->nativePage() : nullptr;
    if (!page) {
        completion(toWebExtensionError(apiName, "tabId"_s, tabNumber ? "tab not found"_s : "it is required"_s));
        return;
    }
    std::optional<WebExtensionFrameIdentifier> frameIdentifier = WebExtensionFrameConstants::MainFrameIdentifier;
    if (RefPtr frameValue = details->getValue("frameId"_s)) {
        auto number = frameValue->asDouble();
        frameIdentifier = number ? toWebExtensionFrameIdentifier(*number) : std::nullopt;
        if (!frameIdentifier) {
            completion(toWebExtensionError(apiName, "frameId"_s, "it must be a frame identifier"_s));
            return;
        }
    }
    String documentIdentifier;
    if (RefPtr documentValue = details->getValue("documentId"_s)) {
        documentIdentifier = documentValue->asString();
        if (documentIdentifier.isEmpty()) {
            completion(toWebExtensionError(apiName, "documentId"_s, "it must be a document identifier"_s));
            return;
        }
    }
    page->getAllFrames([protectedThis = Ref { *this }, tab = tab.releaseNonNull(), frameIdentifier, documentIdentifier,
        completion = WTF::move(completion)](std::optional<FrameTreeNodeData>&& tree) mutable {
        if (!tree) {
            completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
            return;
        }
        // The frame, and the frames above it.
        Vector<const FrameTreeNodeData*> path;
        auto find = [&](auto&& self, const FrameTreeNodeData& node, bool root) -> bool {
            path.append(&node);
            bool matches = documentIdentifier.isEmpty()
                ? (root ? WebExtensionFrameConstants::MainFrameIdentifier : toWebExtensionFrameIdentifier(std::optional { node.info.frameID })) == *frameIdentifier
                : node.info.documentID && node.info.documentID->object().toString() == documentIdentifier;
            if (matches)
                return true;
            for (auto& child : node.children) {
                if (self(self, child, false))
                    return true;
            }
            path.removeLast();
            return false;
        };
        if (!find(find, *tree, true)) {
            completion(toWebExtensionError(apiName, nullString(), "frame not found"_s));
            return;
        }
        auto& frameURL = path.last()->info.request.url();
        if (!protectedThis->hasPermission(frameURL, tab.ptr())) {
            completion(toWebExtensionError(apiName, nullString(), "the extension has no access to the frame's address"_s));
            return;
        }
        WebCore::Site top { path.first()->info.request.url() };
        // Another site between the top and the frame (the frame itself
        // excluded), as Chrome's ancestor chain bit.
        bool crossSiteAncestor = false;
        for (size_t i = 1; i + 1 < path.size(); ++i)
            crossSiteAncestor |= WebCore::Site { path[i]->info.request.url() } != top;
        Ref key = JSON::Object::create();
        key->setString("topLevelSite"_s, top.toString());
        key->setBoolean("hasCrossSiteAncestor"_s, crossSiteAncestor);
        Ref result = JSON::Object::create();
        result->setObject("partitionKey"_s, WTF::move(key));
        completion(result->toJSONString());
    });
}

void WebExtensionContext::cookiesGetAllCookieStores(CompletionHandler<void(std::expected<HashMap<PAL::SessionID, Vector<WebExtensionTabIdentifier>>, WebExtensionError>&&)>&& completion)
{
    RefPtr controller = extensionController();
    if (!controller || !hasPermission(WebExtensionPermission::cookies())) {
        completion(toWebExtensionError("cookies.getAllCookieStores()"_s, nullString(), "cookie permission is unavailable"_s));
        return;
    }
    HashMap<PAL::SessionID, Vector<WebExtensionTabIdentifier>> stores;
    stores.set(webExtensionDefaultCookieStoreSessionID(), Vector<WebExtensionTabIdentifier> { });
    // Every container's store, as in Firefox, also those no tab uses.
    if (auto& containers = controller->nativeContainersHaiku()) {
        for (auto& identity : containers->identities())
            stores.set(webExtensionContainerSessionID(identity.identifier), Vector<WebExtensionTabIdentifier> { });
    }
    for (Ref tab : openTabs()) {
        if (!tab->isOpen() || !tab->extensionHasAccess())
            continue;
        RefPtr page = tab->nativePage();
        if (!page)
            continue;
        auto session = page->websiteDataStore().sessionID();
        if (websiteDataStore(session) != &page->websiteDataStore())
            continue;
        session = cookieStoreSessionHaiku(page->websiteDataStore());
        stores.ensure(session, [] { return Vector<WebExtensionTabIdentifier> { }; }).iterator->value.append(tab->identifier());
    }
    completion(WTF::move(stores));
}
}
#endif
