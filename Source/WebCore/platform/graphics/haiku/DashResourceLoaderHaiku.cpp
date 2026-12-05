/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#if ENABLE(MEDIA_SOURCE)
#include "DashResourceLoaderHaiku.h"
#include "ParsedContentRange.h"
#include "ResourceRequest.h"
#include "ResourceResponse.h"
#include "SecurityOrigin.h"
#include "OriginAccessPatterns.h"
#include <limits>
#include <wtf/MonotonicTime.h>
#include <wtf/RunLoop.h>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>

namespace WebCore {
static bool dashNetworkURL(const URL& url)
{
    return url.isValid() && url.protocolIsInHTTPFamily() && url.user().isEmpty() && url.password().isEmpty();
}
class DashResourceClientHaiku final : public PlatformMediaResourceClient {
public:
    using Completion = Function<void(bool, std::vector<uint8_t>&&, std::string&&, double)>;
    using SecurityResponse = Function<void(const URL&, bool, bool)>;
    static Ref<DashResourceClientHaiku> create(std::optional<SummitDASH::ByteRange> range, size_t limit, SecurityResponse&& securityResponse, Completion&& completion)
    { return adoptRef(*new DashResourceClientHaiku(range, limit, WTF::move(securityResponse), WTF::move(completion))); }
    void responseReceived(PlatformMediaResource& resource, const ResourceResponse& response, CompletionHandler<void(ShouldContinuePolicyCheck)>&& completion) final
    {
        bool valid = dashNetworkURL(response.url()) && response.httpStatusCode() == (m_range ? 206 : 200);
        if (m_range) {
            ParsedContentRange range(response.httpHeaderField(HTTPHeaderName::ContentRange));
            valid &= range.isValid() && range.firstBytePosition() >= 0 && range.lastBytePosition() >= 0
                && uint64_t(range.firstBytePosition()) == m_range->first && uint64_t(range.lastBytePosition()) == m_range->last;
        }
        auto length = response.expectedContentLength();
        valid &= length <= 0 || uint64_t(length) <= m_limit;
        if (m_range && length >= 0) valid &= uint64_t(length) == m_range->last - m_range->first + 1;
        if (valid) {
            m_securityResponse(response.url(), resource.didPassAccessControlCheck(), response.tainting() == ResourceResponse::Tainting::Opaque);
            m_receivedResponse = true;
            auto url = makeUTF8CString(response.url().string());
            m_finalURL.assign(url.legacyCStringPointer(), url.length());
        }
        completion(valid ? ShouldContinuePolicyCheck::Yes : ShouldContinuePolicyCheck::No);
        if (!valid) finish(false);
    }
    void redirectReceived(PlatformMediaResource&, ResourceRequest&& request, const ResourceResponse&, CompletionHandler<void(ResourceRequest&&)>&& completion) final
    {
        if (!dashNetworkURL(request.url())) { completion(ResourceRequest { }); finish(false); return; }
        if (m_range) request.setHTTPHeaderField(HTTPHeaderName::Range, makeString("bytes="_s, m_range->first, '-', m_range->last));
        completion(WTF::move(request));
    }
    bool shouldCacheResponse(PlatformMediaResource&, const ResourceResponse&) final { return false; }
    void dataReceived(PlatformMediaResource&, const SharedBuffer& buffer) final
    {
        if (!m_completion) return;
        if (!m_receivedResponse || buffer.size() > m_limit - m_data.size()) { finish(false); return; }
        buffer.forEachSegment([&](std::span<const uint8_t> bytes) { m_data.insert(m_data.end(), bytes.begin(), bytes.end()); });
    }
    void accessControlCheckFailed(PlatformMediaResource&, const ResourceError&) final { finish(false); }
    void loadFailed(PlatformMediaResource&, const ResourceError&) final { finish(false); }
    void loadFinished(PlatformMediaResource&, const NetworkLoadMetrics&) final
    { finish(m_receivedResponse && (!m_range || m_data.size() == m_range->last - m_range->first + 1)); }
private:
    DashResourceClientHaiku(std::optional<SummitDASH::ByteRange> range, size_t limit, SecurityResponse&& securityResponse, Completion&& completion)
        : m_range(range), m_limit(limit), m_securityResponse(WTF::move(securityResponse)), m_completion(WTF::move(completion)), m_started(MonotonicTime::now()) { }
    void finish(bool success)
    {
        if (auto completion = std::exchange(m_completion, nullptr)) {
            auto elapsed = (MonotonicTime::now() - m_started).seconds();
            RunLoop::mainSingleton().dispatch([completion = WTF::move(completion), success, data = WTF::move(m_data), url = WTF::move(m_finalURL), elapsed]() mutable {
                completion(success, WTF::move(data), WTF::move(url), elapsed);
            });
        }
    }
    std::optional<SummitDASH::ByteRange> m_range;
    size_t m_limit;
    SecurityResponse m_securityResponse;
    Completion m_completion;
    MonotonicTime m_started;
    std::vector<uint8_t> m_data;
    std::string m_finalURL;
    bool m_receivedResponse {false};
};

DashResourceLoaderHaiku::DashResourceLoaderHaiku(Ref<PlatformMediaResourceLoader>&& loader, Completion&& completion)
    : m_loader(WTF::move(loader)), m_completion(WTF::move(completion)) { }
DashResourceLoaderHaiku::~DashResourceLoaderHaiku() { cancelAll(); }
void DashResourceLoaderHaiku::request(uint64_t identifier, const SummitDASH::Resource& input, size_t limit)
{
    cancel(identifier);
    URL url { String::fromUTF8(input.url.c_str()) };
    bool valid = dashNetworkURL(url) && limit && limit <= 64 * 1024 * 1024;
    if (input.range) valid &= input.range->last >= input.range->first && input.range->last < uint64_t(std::numeric_limits<int64_t>::max())
        && input.range->last - input.range->first < limit;
    RefPtr<PlatformMediaResource> resource;
    if (valid) {
        ResourceRequest request { WTF::move(url) };
        request.setTimeoutInterval(30);
        if (input.range) request.setHTTPHeaderField(HTTPHeaderName::Range, makeString("bytes="_s, input.range->first, '-', input.range->last));
        resource = m_loader->requestResource(WTF::move(request), PlatformMediaResourceLoader::DisallowCaching);
    }
    m_resources.set(identifier, resource);
    if (!resource) {
        RunLoop::mainSingleton().dispatch([weakThis = WeakPtr { *this }, identifier] {
            if (RefPtr protectedThis = weakThis.get()) protectedThis->completed(identifier, false, { }, { }, 0);
        });
        return;
    }
    resource->setClient(DashResourceClientHaiku::create(input.range, limit,
        [weakThis = WeakPtr { *this }](const URL& url, bool passedCORS, bool opaque) {
            if (RefPtr loader = weakThis.get()) {
                auto origin = SecurityOrigin::create(url);
                if (!passedCORS && !loader->m_nonCORSOrigins.contains(origin->data())) {
                    if (loader->m_nonCORSOrigins.size() < 64)
                        loader->m_nonCORSOrigins.add(origin->data());
                    else
                        loader->m_hasOpaqueResponse = true;
                }
                loader->m_hasOpaqueResponse |= opaque;
                loader->m_hasInsecureResource |= !origin->isPotentiallyTrustworthy();
            }
        }, [weakThis = WeakPtr { *this }, identifier](bool success, auto&& data, auto&& url, double elapsed) {
        if (RefPtr protectedThis = weakThis.get()) protectedThis->completed(identifier, success, WTF::move(data), WTF::move(url), elapsed);
    }));
}
bool DashResourceLoaderHaiku::isCrossOrigin(const SecurityOrigin& origin) const
{
    if (m_hasOpaqueResponse)
        return true;
    for (auto& resourceOrigin : m_nonCORSOrigins) {
        if (!origin.canRequest(URL { resourceOrigin.toString() }, OriginAccessPatternsForWebProcess::singleton()))
            return true;
    }
    return false;
}
void DashResourceLoaderHaiku::completed(uint64_t identifier, bool success, std::vector<uint8_t>&& data, std::string&& url, double elapsed)
{
    if (!m_resources.contains(identifier)) return;
    cancel(identifier);
    m_completion(identifier, success, WTF::move(data), WTF::move(url), elapsed);
}
void DashResourceLoaderHaiku::cancel(uint64_t identifier)
{
    if (auto resource = m_resources.take(identifier)) { resource->setClient(nullptr); resource->shutdown(); }
}
void DashResourceLoaderHaiku::cancelAll()
{
    auto resources = std::exchange(m_resources, { });
    for (auto& resource : resources.values()) if (resource) { resource->setClient(nullptr); resource->shutdown(); }
}
}

#endif // ENABLE(MEDIA_SOURCE)
