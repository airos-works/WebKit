/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
// Summit's network-process side of the extension APIs beyond blocking
// webRequest (NetworkResourceLoader.cpp): Firefox's StreamFilter (#383),
// declarativeNetRequest response headers (#366), the headers libcurl adds
// shown to and decided by onBeforeSendHeaders (#372), cache hits (#372).
#include "config.h"
#include "NetworkResourceLoader.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "FormDataReference.h"
#include "Logging.h"
#include "NetworkConnectionToWebProcess.h"
#include "NetworkContentRuleListManager.h"
#include "NetworkLoad.h"
#include "NetworkLoadChecker.h"
#include "NetworkProcess.h"
#include "NetworkProcessProxyMessages.h"
#include "NetworkSession.h"
#include "NetworkStreamFilterHaiku.h"
#include "ResourceLoadInfo.h"
#include "WebErrors.h"
#include <WebCore/HTTPHeaderNames.h>
#include <WebCore/HTTPParsers.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/ResourceResponse.h>
#include <WebCore/SharedBuffer.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>

#if ENABLE(CONTENT_EXTENSIONS)
#include <WebCore/ContentExtensionActions.h>
#include <WebCore/ContentExtensionsBackend.h>
#endif

#if PLATFORM(HAIKU) && USE(CURL)
#include "NetworkDataTaskCurl.h"
#include <WebCore/CurlRequest.h>
#endif

#define LOADER_RELEASE_LOG(fmt, ...) RELEASE_LOG(Network, "%p - NetworkResourceLoader::" fmt, this, ##__VA_ARGS__)

namespace WebKit {
using namespace WebCore;

bool NetworkResourceLoader::attachStreamFilterHaiku(ProcessIdentifier process, uint64_t filterIdentifier)
{
    // A filter sees the whole body: it cannot join once body bytes have
    // reached the page, or once they have passed the earlier filters.
    if (isSynchronous() || m_numBytesReceived || m_streamFilterDeliveredDataHaiku || m_streamFilterFinishedLoadHaiku)
        return false;
    if (!m_streamFiltersHaiku) {
        m_streamFiltersHaiku = makeUnique<NetworkStreamFilterChainHaiku>(protect(NetworkProcess::singleton()), m_resourceLoadID.toUInt64(), NetworkStreamFilterChainHaiku::Client {
            [this](const FragmentedSharedBuffer& buffer) {
                deliverStreamFilterOutputHaiku(buffer);
            },
            [weakThis = WeakPtr { *this }] {
                // Not from inside the chain: finishing the load can destroy it.
                RunLoop::mainSingleton().dispatch([weakThis] {
                    if (RefPtr protectedThis = weakThis.get())
                        protectedThis->streamFiltersDidFinishHaiku();
                });
            }
        });
    }
    m_streamFiltersHaiku->addFilter(process, filterIdentifier);
    LOADER_RELEASE_LOG("attachStreamFilterHaiku: an extension filters the response body");
    return true;
}

void NetworkResourceLoader::deliverStreamFilterOutputHaiku(const FragmentedSharedBuffer& buffer)
{
    // The tail of didReceiveBuffer(), for what the filters wrote.
    m_streamFilterDeliveredDataHaiku = true;
    if (isCrossOriginPrefetch())
        return;
    if (m_bufferedData) {
        m_bufferedData.append(buffer);
        startBufferingTimerIfNeeded();
        return;
    }
    sendBuffer(buffer);
}

void NetworkResourceLoader::streamFiltersDidFinishHaiku()
{
    if (!m_streamFiltersHaiku || m_streamFilterFinishedLoadHaiku)
        return;
    m_streamFilterFinishedLoadHaiku = true;
    if (!m_streamFiltersHaiku->networkHasFinished()) {
        // A filter closed the response early: the page's body ends with what
        // was written. The rest is not needed, nor may the cache keep a part.
        LOADER_RELEASE_LOG("streamFiltersDidFinishHaiku: a filter closed the response before the network finished");
        m_bufferedDataForCache.reset();
        if (RefPtr networkLoad = std::exchange(m_networkLoad, nullptr))
            networkLoad->cancel();
        NetworkLoadMetrics metrics;
        metrics.markComplete();
        m_streamFilterMetricsHaiku = WTF::move(metrics);
    }
    if (auto metrics = std::exchange(m_streamFilterMetricsHaiku, std::nullopt))
        didFinishLoading(*metrics);
}

bool NetworkResourceLoader::shouldApplyDeclarativeNetRequestHaiku() const
{
#if ENABLE(CONTENT_EXTENSIONS)
    return m_parameters.pageHasLoadedWebExtensions && m_parameters.userContentControllerIdentifier && originalRequest().url().protocolIsInHTTPFamily();
#else
    return false;
#endif
}

#if ENABLE(CONTENT_EXTENSIONS)
static OptionSet<ContentExtensions::ResourceType> contentRuleListResourceTypeHaiku(const NetworkResourceLoadParameters& parameters, ResourceRequestRequester requester)
{
    using ContentExtensions::ResourceType;
    switch (requester) {
    case ResourceRequestRequester::XHR:
    case ResourceRequestRequester::Fetch:
        return ResourceType::Fetch;
    case ResourceRequestRequester::Ping:
    case ResourceRequestRequester::Beacon:
        return ResourceType::Ping;
    default:
        break;
    }
    switch (parameters.options.destination) {
    case FetchOptions::Destination::Document:
        return parameters.parentFrameID ? ResourceType::ChildDocument : ResourceType::TopDocument;
    case FetchOptions::Destination::Iframe:
        return ResourceType::ChildDocument;
    case FetchOptions::Destination::Script:
    case FetchOptions::Destination::Json:
    case FetchOptions::Destination::Worker:
    case FetchOptions::Destination::Sharedworker:
    case FetchOptions::Destination::Serviceworker:
        return ResourceType::Script;
    case FetchOptions::Destination::Style:
        return ResourceType::StyleSheet;
    case FetchOptions::Destination::Image:
        return ResourceType::Image;
    case FetchOptions::Destination::Font:
        return ResourceType::Font;
    case FetchOptions::Destination::Audio:
    case FetchOptions::Destination::Video:
    case FetchOptions::Destination::Track:
        return ResourceType::Media;
    case FetchOptions::Destination::Report:
        return ResourceType::CSPReport;
    default:
        return ResourceType::Other;
    }
}
#endif

Vector<ContentExtensions::ModifyHeadersAction> NetworkResourceLoader::declarativeNetRequestModifyHeadersHaiku(const ContentExtensions::ContentExtensionsBackend& backend, const ResourceRequest& request) const
{
    Vector<ContentExtensions::ModifyHeadersAction> result;
#if ENABLE(CONTENT_EXTENSIONS)
    auto type = contentRuleListResourceTypeHaiku(m_parameters, originalRequest().requester());
    bool isDocument = type.containsAny({ ContentExtensions::ResourceType::TopDocument, ContentExtensions::ResourceType::ChildDocument });
    URL mainDocumentURL = type.contains(ContentExtensions::ResourceType::TopDocument) ? request.url() : m_parameters.mainDocumentURL;
    URL frameURL = isDocument || !m_parameters.frameURL.isValid() ? request.url() : m_parameters.frameURL;
    ContentExtensions::ResourceLoadInfo info { request.url(), WTF::move(mainDocumentURL), WTF::move(frameURL), type, !m_parameters.parentFrameID,
        ContentExtensions::readRequestMethod(request.httpMethod()).value_or(ContentExtensions::RequestMethod::None) };
    // Summit's own lists ("summit-*") apply their header actions in the
    // WebProcess; only the extensions' rules are evaluated here.
    auto actions = backend.actionsForResourceLoad(info, [](const String& identifier) {
        // Extensions installed from packages are "summit-pkg-…".
        bool summitList = identifier.startsWith("summit-"_s) && !identifier.startsWith("summit-pkg-"_s);
        return summitList ? ContentExtensions::ContentExtensionsBackend::ShouldSkipRuleList::Yes : ContentExtensions::ContentExtensionsBackend::ShouldSkipRuleList::No;
    });
    // Chrome: the most recently installed extension's modifications win, and
    // within one extension the higher priority rule's.
    Ref networkProcess = NetworkProcess::singleton();
    // Header actions need the extension's host permission for the URL.
    actions.removeAllMatching([&](auto& list) {
        return !networkProcess->declarativeNetRequestAppliesHaiku(list.contentRuleListIdentifier, request.url());
    });
    auto& order = networkProcess->declarativeNetRequestOrderHaiku();
    auto rank = [&](const String& identifier) -> size_t {
        auto index = order.find(identifier);
        return index == notFound ? order.size() : index;
    };
    std::ranges::stable_sort(actions, { }, [&](auto& list) { return rank(list.contentRuleListIdentifier); });
    for (auto& list : actions) {
        Vector<ContentExtensions::ModifyHeadersAction> listActions;
        for (auto& action : list.actions) {
            if (auto* modify = std::get_if<ContentExtensions::ModifyHeadersAction>(&action.data()))
                listActions.append(*modify);
        }
        std::ranges::stable_sort(listActions, std::ranges::greater { }, &ContentExtensions::ModifyHeadersAction::priority);
        result.appendVector(WTF::move(listActions));
    }
#else
    UNUSED_PARAM(backend);
    UNUSED_PARAM(request);
#endif
    return result;
}

#if ENABLE(CONTENT_EXTENSIONS)
using HeaderOperationType = ContentExtensions::ModifyHeadersAction::ModifyHeadersOperationType;
using ModifyHeaderInfo = ContentExtensions::ModifyHeadersAction::ModifyHeaderInfo;

// Chrome's rules: the first operation on a header decides; a later append
// adds to an earlier set or append, nothing follows a remove or a set. Names
// are compared without case. Returns the value (null when removed).
template<typename Get, typename Set, typename Add, typename Remove>
static void applyHeaderOperationHaiku(const ModifyHeaderInfo& info, HashMap<String, HeaderOperationType>& applied, Get&& get, Set&& set, Add&& add, Remove&& remove)
{
    WTF::visit(WTF::makeVisitor([&](const ModifyHeaderInfo::AppendOperation& operation) {
        auto key = operation.header.convertToASCIILowercase();
        auto previous = applied.get(key);
        if (previous == HeaderOperationType::Remove || previous == HeaderOperationType::Set)
            return;
        add(operation.header, operation.value, get(operation.header));
        if (previous == HeaderOperationType::Unknown)
            applied.add(key, HeaderOperationType::Append);
    }, [&](const ModifyHeaderInfo::SetOperation& operation) {
        auto key = operation.header.convertToASCIILowercase();
        if (applied.contains(key))
            return;
        set(operation.header, operation.value);
        applied.add(key, HeaderOperationType::Set);
    }, [&](const ModifyHeaderInfo::RemoveOperation& operation) {
        auto key = operation.header.convertToASCIILowercase();
        if (applied.contains(key))
            return;
        remove(operation.header);
        applied.add(key, HeaderOperationType::Remove);
    }), info.operation);
}
#endif

void NetworkResourceLoader::applyDeclarativeNetRequestResponseHeadersHaiku(const ContentExtensions::ContentExtensionsBackend& backend, ResourceResponse& response) const
{
#if ENABLE(CONTENT_EXTENSIONS)
    auto request = m_networkLoad ? m_networkLoad->currentRequest() : originalRequest();
    auto actions = declarativeNetRequestModifyHeadersHaiku(backend, request);
    bool changed = false;
    auto originalContentType = response.httpHeaderField(HTTPHeaderName::ContentType);
    HashMap<String, HeaderOperationType> applied;
    for (auto& action : actions) {
        for (auto& info : action.responseHeaders) {
            applyHeaderOperationHaiku(info, applied, [&](const String& name) {
                return response.httpHeaderField(name);
            }, [&](const String& name, const String& value) {
                response.setHTTPHeaderField(name, value);
                changed = true;
            }, [&](const String& name, const String& value, const String& existing) {
                // A response header list joins repeated fields with ", ".
                response.setHTTPHeaderField(name, existing.isEmpty() ? value : makeString(existing, ", "_s, value));
                changed = true;
            }, [&](const String& name) {
                auto headers = response.httpHeaderFields();
                headers.remove(name);
                response.setHTTPHeaderFields(WTF::move(headers));
                changed = true;
            });
        }
    }
    if (!changed)
        return;
    LOADER_RELEASE_LOG("applyDeclarativeNetRequestResponseHeadersHaiku: an extension's modifyHeaders rule changed the response headers");
    auto contentType = response.httpHeaderField(HTTPHeaderName::ContentType);
    if (contentType != originalContentType && !contentType.isEmpty()) {
        response.setMimeType(extractMIMETypeFromMediaType(contentType));
        response.setTextEncodingName(extractCharsetFromMediaType(contentType).toString());
    }
#else
    UNUSED_PARAM(backend);
    UNUSED_PARAM(response);
#endif
}

#if PLATFORM(HAIKU) && USE(CURL)
static String hostHeaderHaiku(const URL& url)
{
    auto host = url.host().toString();
    if (auto port = url.port(); port && !isDefaultPortForProtocol(*port, url.protocol()))
        return makeString(host, ':', *port);
    return host;
}
#endif

void NetworkResourceLoader::prepareRequestHeadersForWebRequestHaiku(const ContentExtensions::ContentExtensionsBackend* backend, ResourceRequest& request, bool forListeners)
{
#if PLATFORM(HAIKU) && USE(CURL)
    // libcurl's data task adds Cookie (from the jar), Host and Accept-Encoding
    // after the request left the loader. declarativeNetRequest's Cookie rules
    // apply to the jar's value here (the WebProcess could not see it), and
    // onBeforeSendHeaders sees all three, as in Chrome with extraHeaders and in
    // Firefox.
    m_webRequestCookieHeaderHaiku = std::nullopt;
    m_webRequestShownCookieHaiku = { };
    m_webRequestShownHostHaiku = { };
    m_webRequestShownAcceptEncodingHaiku = { };
    CheckedPtr networkSession = protect(connectionToWebProcess())->networkSession();
    if (!networkSession || !request.url().protocolIsInHTTPFamily())
        return;
    // A Cookie header the WebProcess' rule engine set stands for the jar's.
    request.removeHTTPHeaderField(HTTPHeaderName::Cookie);
    Vector<ModifyHeaderInfo> cookieOperations;
#if ENABLE(CONTENT_EXTENSIONS)
    if (backend) {
        for (auto& action : declarativeNetRequestModifyHeadersHaiku(*backend, request)) {
            for (auto& info : action.requestHeaders) {
                auto* name = WTF::switchOn(info.operation, [](auto& operation) { return &operation.header; });
                if (equalLettersIgnoringASCIICase(*name, "cookie"_s))
                    cookieOperations.append(info);
            }
        }
    }
#else
    UNUSED_PARAM(backend);
#endif
    // Reading the jar costs: only when something uses the value.
    if (cookieOperations.isEmpty() && !forListeners)
        return;
    std::optional<FrameIdentifier> frameForStorageAccess;
    if (!m_parameters.navigationLosesFrameSpecificStorageAccess)
        frameForStorageAccess = m_parameters.webFrameID;
    auto storedCredentialsPolicy = m_networkLoadChecker->storedCredentialsPolicy();
    m_webRequestJarCookieHaiku = webRequestCookieHeaderHaiku(*networkSession, request, frameForStorageAccess, webPageProxyID(), storedCredentialsPolicy);
    String cookie = m_webRequestJarCookieHaiku;
#if ENABLE(CONTENT_EXTENSIONS)
    {
        HashMap<String, HeaderOperationType> applied;
        for (auto& info : cookieOperations) {
            {
                applyHeaderOperationHaiku(info, applied, [&](const String&) {
                    return cookie;
                }, [&](const String&, const String& value) {
                    cookie = value;
                }, [&](const String&, const String& value, const String& existing) {
                    cookie = existing.isEmpty() ? value : makeString(existing, "; "_s, value);
                }, [&](const String&) {
                    cookie = emptyString();
                });
            }
        }
    }
#endif
    if (cookie != m_webRequestJarCookieHaiku)
        m_webRequestCookieHeaderHaiku = std::pair { request.url(), cookie };
    if (!forListeners)
        return;
    m_webRequestShownCookieHaiku = cookie;
    m_webRequestShownHostHaiku = hostHeaderHaiku(request.url());
    if (!request.hasHTTPHeaderField(HTTPHeaderName::Host))
        request.setHTTPHeaderField(HTTPHeaderName::Host, m_webRequestShownHostHaiku);
    if (!request.hasHTTPHeaderField(HTTPHeaderName::AcceptEncoding)) {
        m_webRequestShownAcceptEncodingHaiku = request.hasHTTPHeaderField(HTTPHeaderName::Range) ? String { "identity"_s } : CurlRequest::acceptedEncodingsHaiku();
        request.setHTTPHeaderField(HTTPHeaderName::AcceptEncoding, m_webRequestShownAcceptEncodingHaiku);
    }
    if (!cookie.isEmpty())
        request.setHTTPHeaderField(HTTPHeaderName::Cookie, cookie);
#else
    UNUSED_PARAM(backend);
    UNUSED_PARAM(request);
    UNUSED_PARAM(forListeners);
#endif
}

void NetworkResourceLoader::finishRequestHeadersAfterWebRequestHaiku(ResourceRequest& request, bool listenersChangedHeaders)
{
#if PLATFORM(HAIKU) && USE(CURL)
    // Back from what the listeners saw to what the loader sends: the data task
    // adds the headers again unless a listener changed them.
    auto cookie = request.httpHeaderField(HTTPHeaderName::Cookie);
    request.removeHTTPHeaderField(HTTPHeaderName::Cookie);
    if (listenersChangedHeaders) {
        if (cookie != m_webRequestJarCookieHaiku)
            m_webRequestCookieHeaderHaiku = std::pair { request.url(), cookie };
        else
            m_webRequestCookieHeaderHaiku = std::nullopt;
    }
    if (!m_webRequestShownHostHaiku.isEmpty() && request.httpHeaderField(HTTPHeaderName::Host) == m_webRequestShownHostHaiku)
        request.removeHTTPHeaderField(HTTPHeaderName::Host);
    if (!m_webRequestShownAcceptEncodingHaiku.isEmpty()) {
        auto encoding = request.httpHeaderField(HTTPHeaderName::AcceptEncoding);
        if (encoding == m_webRequestShownAcceptEncodingHaiku)
            request.removeHTTPHeaderField(HTTPHeaderName::AcceptEncoding);
        else if (!request.hasHTTPHeaderField(HTTPHeaderName::AcceptEncoding))
            request.setHTTPHeaderField(HTTPHeaderName::AcceptEncoding, "identity"_s);
    }
#else
    UNUSED_PARAM(request);
    UNUSED_PARAM(listenersChangedHeaders);
#endif
}

void NetworkResourceLoader::notifyWebRequestOfCacheHitHaiku(const ResourceRequest& request, const ResourceResponse* response)
{
    // A disk cache hit: observers get onBeforeRequest/onSendHeaders and
    // onHeadersReceived/onResponseStarted (fromCache) as for a network load
    // (#372); onCompleted follows from sendResultForCacheEntry().
    if (!shouldSendResourceLoadMessages())
        return;
    RefPtr parent = protect(NetworkProcess::singleton())->parentProcessConnection();
    if (!parent)
        return;
    auto loadInfo = resourceLoadInfo();
    if (response) {
        loadInfo.loadedFromCache = true;
        parent->send(Messages::NetworkProcessProxy::ResourceLoadDidReceiveResponse(webPageProxyID(), loadInfo, *response), 0);
    } else
        parent->send(Messages::NetworkProcessProxy::ResourceLoadDidSendRequest(webPageProxyID(), loadInfo, request, std::nullopt), 0);
}

void NetworkResourceLoader::consultWebRequestForCacheHitHaiku(std::unique_ptr<NetworkCache::Entry>&& entry, ResourceRequest&& request)
{
    notifyWebRequestOfCacheHitHaiku(request, nullptr);
    if (!shouldConsultWebRequestHaiku(webExtensionWebRequestHeadersReceivedPhaseHaiku)) {
        notifyWebRequestOfCacheHitHaiku(request, &entry->response());
        didRetrieveCacheEntry(WTF::move(entry));
        return;
    }
    // Blocking onHeadersReceived for a response from the disk cache (#372).
    auto responseForExtensions = entry->response();
    responseForExtensions.setSource(ResourceResponse::Source::DiskCache);
    consultWebRequestHaiku(webExtensionWebRequestHeadersReceivedPhaseHaiku, request, &responseForExtensions, nullptr,
        [weakThis = WeakPtr { *this }, entry = WTF::move(entry), request](WebExtensionWebRequestGateResultHaiku&& result) mutable {
            RefPtr protectedThis = weakThis.get();
            if (!protectedThis)
                return;
            if (result.cancel) {
                protectedThis->didFailLoading(blockedByContentBlockerError(request));
                return;
            }
            if (result.redirectURL) {
                protectedThis->startWebRequestRedirectHaiku(WTF::move(request), *result.redirectURL);
                return;
            }
            auto response = entry->response();
            if (result.headers) {
                auto originalContentType = response.httpHeaderField(HTTPHeaderName::ContentType);
                HTTPHeaderMap headers;
                for (auto& header : *result.headers)
                    headers.add(header.first, header.second);
                response.setHTTPHeaderFields(WTF::move(headers));
                auto contentType = response.httpHeaderField(HTTPHeaderName::ContentType);
                if (contentType != originalContentType && !contentType.isEmpty()) {
                    response.setMimeType(extractMIMETypeFromMediaType(contentType));
                    response.setTextEncodingName(extractCharsetFromMediaType(contentType).toString());
                }
                protectedThis->m_cachedResponseOverrideHaiku = response;
            }
            protectedThis->notifyWebRequestOfCacheHitHaiku(request, &response);
            protectedThis->didRetrieveCacheEntry(WTF::move(entry));
        });
}

} // namespace WebKit

#endif
