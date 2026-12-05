/*
 * Copyright (C) 2018 Sony Interactive Entertainment Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "NetworkDataTaskCurl.h"

#include "APIError.h"
#include "AuthenticationChallengeDisposition.h"
#include "AuthenticationManager.h"
#include "Download.h"
#include "NetworkProcess.h"
#include "NetworkSessionCurl.h"
#include "NetworkStorageSession.h"
#include "PrivateRelayed.h"
#include "WebErrors.h"
#include <WebCore/AuthenticationChallenge.h>
#include <WebCore/Cookie.h>
#include <WebCore/CookieJar.h>
#include <WebCore/CookieUtil.h>
#include <WebCore/CurlRequest.h>
#if USE(SUMMIT)
#include <WebCore/CurlSSLVerifier.h>
#endif
#if PLATFORM(HAIKU) && USE(SUMMIT)
#include "MessageSenderInlines.h"
#include "NetworkProcessProxyMessages.h"
#include <WebCore/CurlCloakedTrackersHaiku.h>
#include <WebCore/RegistrableDomain.h>
#endif
#if PLATFORM(HAIKU)
#include <WebCore/MIMESniffer.h>
#endif
#include <WebCore/NetworkLoadMetrics.h>
#include <WebCore/NotImplemented.h>
#include <WebCore/OriginAccessPatterns.h>
#include <WebCore/ParsedContentRange.h>
#include <WebCore/ResourceError.h>
#include <WebCore/SameSiteInfo.h>
#include <WebCore/SharedBuffer.h>
#include <WebCore/ShouldRelaxThirdPartyCookieBlocking.h>
#include <WebCore/TimingAllowOrigin.h>
#include <pal/text/TextEncoding.h>
#include <wtf/FileSystem.h>
#if PLATFORM(HAIKU)
#include <wtf/text/StringToIntegerConversion.h>
#endif

namespace WebKit {

using namespace WebCore;

#if PLATFORM(HAIKU)
// N of the "Range: bytes=N-" a paused download continues with.
static std::optional<uint64_t> requestedRangeStartHaiku(const ResourceRequest& request)
{
    auto range = request.httpHeaderField(HTTPHeaderName::Range);
    if (!range.startsWith("bytes="_s) || !range.endsWith('-'))
        return std::nullopt;
    return parseInteger<uint64_t>(StringView(range).substring(6, range.length() - 7));
}
#endif

NetworkDataTaskCurl::NetworkDataTaskCurl(NetworkSession& session, NetworkDataTaskClient& client, const NetworkLoadParameters& parameters)
    : NetworkDataTask(session, client, parameters.request, parameters.storedCredentialsPolicy, parameters.shouldClearReferrerOnHTTPSToHTTPRedirect, parameters.isMainFrameNavigation, parameters.isInitiatedByWorker)
    , m_frameID(parameters.webFrameID)
    , m_webPageProxyID(parameters.webPageProxyID)
    , m_navigationLosesFrameSpecificStorageAccess(parameters.navigationLosesFrameSpecificStorageAccess)
    , m_sourceOrigin(parameters.sourceOrigin)
{
    auto request = parameters.request;
    auto url = request.url();
    if (m_storedCredentialsPolicy == StoredCredentialsPolicy::Use && url.protocolIsInHTTPFamily()) {
        m_user = url.user();
        m_password = url.password();
        request.removeCredentials();
        url = request.url();

        if (CheckedPtr storageSession = m_session->networkStorageSession()) {
            if (m_user.isEmpty() && m_password.isEmpty())
                m_initialCredential = storageSession->credentialStorage().get(m_partition, url);
            else
                storageSession->credentialStorage().set(m_partition, Credential(m_user, m_password, CredentialPersistence::None), url);
        }
    }

    if (shouldBlockCookies(request))
        blockCookies();
    restrictRequestReferrerToOriginIfNeeded(request);

#if PLATFORM(HAIKU)
    m_preconnectOnlyHaiku = parameters.shouldPreconnectOnly == PreconnectOnly::Yes;
    // Nothing to gain (plain http, or a server seen to use HTTP/1.1): the
    // preconnect completes as soon as it is resumed.
    if (m_preconnectOnlyHaiku && !CurlRequest::canPreconnectHaiku(request.url()))
        return;
#endif

    m_curlRequest = createCurlRequest(WTF::move(request));
    if (!m_initialCredential.isEmpty()) {
        m_curlRequest->setUserPass(m_initialCredential.user(), m_initialCredential.password());
        m_curlRequest->setAuthenticationScheme(ProtectionSpace::AuthenticationScheme::HTTPBasic);
    }
#if ENABLE(INSPECTOR_NETWORK_THROTTLING)
    // Emulated latency (Web Inspector throttling) holds the request back
    // until resume(): started here, it would be sent at once.
    if (m_session->emulatedConditions().second > 0_s)
        m_curlRequest->suspend();
#endif
    m_curlRequest->start();
}

NetworkDataTaskCurl::~NetworkDataTaskCurl()
{
    invalidateAndCancel();
}

void NetworkDataTaskCurl::resume()
{
    ASSERT(m_state != State::Running);
    if (m_state == State::Canceling || m_state == State::Completed)
        return;

    m_state = State::Running;

    if (m_curlRequest)
        m_curlRequest->resume();
#if PLATFORM(HAIKU)
    else if (m_preconnectOnlyHaiku) {
        RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
            if (state() == State::Canceling || state() == State::Completed || !m_client)
                return;
            m_client->didCompleteWithError({ }, { });
        });
    }
#endif
}

void NetworkDataTaskCurl::cancel()
{
    if (m_state == State::Canceling || m_state == State::Completed)
        return;

    m_state = State::Canceling;

    if (m_curlRequest)
        m_curlRequest->cancel();

    if (isDownload()) {
#if PLATFORM(HAIKU)
        // The UI process's download registry removes the partial file, or
        // keeps it for a paused download to continue in.
        m_downloadDestinationFile = { };
#else
        deleteDownloadFile();
#endif
    }
}

void NetworkDataTaskCurl::invalidateAndCancel()
{
    cancel();

    if (m_curlRequest)
        m_curlRequest->invalidateClient();
}

NetworkDataTask::State NetworkDataTaskCurl::state() const
{
    return m_state;
}

Ref<CurlRequest> NetworkDataTaskCurl::createCurlRequest(ResourceRequest&& request, RequestStatus status)
{
    bool preconnectOnly = false;
#if PLATFORM(HAIKU)
    preconnectOnly = m_preconnectOnlyHaiku;
#endif
    // A preconnect sends no request: it needs no cookies.
    bool mayHaveCookies = !m_blockingCookies;
#if PLATFORM(HAIKU)
    // A cross-site request whose cookies tracking prevention blocks still
    // sends its partitioned (CHIPS) cookies (appendCookieHeader).
    mayHaveCookies = request.allowCookies() && m_storedCredentialsPolicy == WebCore::StoredCredentialsPolicy::Use;
#endif
    if (status == RequestStatus::NewRequest && mayHaveCookies && !preconnectOnly)
        appendCookieHeader(request);
#if PLATFORM(HAIKU) && USE(SUMMIT)
    // Downloads the browser starts come here without a resource loader.
    if (RefPtr settings = NetworkProcess::singleton().networkSettingsHaiku(m_session->sessionID()); settings && settings->sendsGlobalPrivacyControl()
        && request.url().protocolIsInHTTPFamily() && !preconnectOnly)
        request.addHTTPHeaderFieldIfNotPresent(WebCore::HTTPHeaderName::SecGPC, "1"_s);
#endif

    // Creates a CurlRequest in suspended state.
    // Then, NetworkDataTaskCurl::resume() will be called and communication resumes.
    const auto captureMetrics = shouldCaptureExtraNetworkLoadMetrics() ? CurlRequest::CaptureNetworkLoadMetrics::Extended : CurlRequest::CaptureNetworkLoadMetrics::Basic;
    auto curlRequest = CurlRequest::create(request, *this, captureMetrics);

    if (protect(NetworkProcess::singleton())->localhostAliasesForTesting().contains<StringViewHashTranslator>(curlRequest->resourceRequest().url().host()))
        curlRequest->enableLocalhostAlias();
#if PLATFORM(HAIKU)
    if (preconnectOnly)
        curlRequest->setPreconnectOnly();
#endif
#if PLATFORM(HAIKU) && USE(SUMMIT)
    curlRequest->setChecksCloakedTrackersHaiku(NetworkProcess::singleton().checksCloakedTrackersHaiku(m_webPageProxyID.asOptional()));
    if (RefPtr settings = NetworkProcess::singleton().networkSettingsHaiku(m_session->sessionID())) {
        auto partition = settings->partitionFor(curlRequest->resourceRequest().url(), curlRequest->resourceRequest().firstPartyForCookies());
        curlRequest->setNetworkSettingsHaiku(settings.releaseNonNull(), partition);
    } else if (m_session->sessionID().isEphemeral())
        curlRequest->refuseWithoutNetworkSettingsHaiku(); // A private or Tor session fails closed (#413).
#endif

    return curlRequest;
}

#if PLATFORM(HAIKU) && USE(SUMMIT)
// The type B_WEBKIT_PROTECTION_EVENT gives a request the network process
// stopped or whose cookies it refused (the web process knows it; this is
// the request's own say).
static ASCIILiteral protectionTypeHaiku(const ResourceRequest& request)
{
    switch (request.requester()) {
    case ResourceRequestRequester::XHR:
    case ResourceRequestRequester::Fetch:
    case ResourceRequestRequester::EventSource:
        return "fetch"_s;
    case ResourceRequestRequester::Media:
        return "media"_s;
    case ResourceRequestRequester::Ping:
    case ResourceRequestRequester::Beacon:
        return "ping"_s;
    case ResourceRequestRequester::ImportScripts:
        return "script"_s;
    default:
        break;
    }
    auto accept = request.httpHeaderField(HTTPHeaderName::Accept);
    if (accept.startsWith("image/"_s))
        return "image"_s;
    if (accept.startsWith("text/css"_s))
        return "style-sheet"_s;
    if (accept.startsWith("text/html"_s))
        return "child-document"_s;
    return "other"_s;
}

void NetworkDataTaskCurl::sendProtectionEventHaiku(ASCIILiteral kind, const ResourceRequest& request, const String& canonicalName)
{
    if (!m_webPageProxyID)
        return;
    URL url = request.url();
    url.removeCredentials();
    NetworkProcess::singleton().send(Messages::NetworkProcessProxy::ProtectionEventHaiku(*m_webPageProxyID, kind, url, canonicalName, protectionTypeHaiku(request)), 0);
}
#endif

void NetworkDataTaskCurl::curlDidSendData(CurlRequest&, unsigned long long totalBytesSent, unsigned long long totalBytesExpectedToSend)
{
    Ref protectedThis { *this };
    if (state() == State::Canceling || state() == State::Completed || !m_client)
        return;

    m_client->didSendData(totalBytesSent, totalBytesExpectedToSend);
}

#if PLATFORM(HAIKU)
void NetworkDataTaskCurl::curlDidReceiveInformationalResponse(CurlRequest&, CurlResponse&& receivedResponse)
{
    Ref protectedThis { *this };
    if (state() == State::Canceling || state() == State::Completed || !m_client)
        return;
    didReceiveInformationalResponse(ResourceResponse(receivedResponse));
}
#endif

void NetworkDataTaskCurl::curlDidReceiveResponse(CurlRequest& request, CurlResponse&& receivedResponse)
{
    Ref protectedThis { *this };
    if (state() == State::Canceling || state() == State::Completed || !m_client)
        return;

    m_response = ResourceResponse(receivedResponse);
#if PLATFORM(HAIKU)
    m_remoteIPHaiku = receivedResponse.primaryIPHaiku;
#endif

    updateNetworkLoadMetrics(receivedResponse.networkLoadMetrics);
    m_response.setDeprecatedNetworkLoadMetrics(Box<NetworkLoadMetrics>::create(WTF::move(receivedResponse.networkLoadMetrics)));

    handleCookieHeaders(request.resourceRequest(), receivedResponse);

    if (m_response.shouldRedirect()) {
        willPerformHTTPRedirection();
        return;
    }

    // A streamed request body (fetch with a ReadableStream) has gone and cannot
    // be sent again with credentials: fail, as the Cocoa port does (#178).
    if (hasPendingStreamBody() && (m_response.isUnauthorized() || m_response.isProxyAuthenticationRequired())) {
        cancel();
        if (m_client)
            m_client->didCompleteWithError(ResourceError { errorDomainWebKitInternal, 0, firstRequest().url(), "Fetch upload streams cannot handle 401"_s, ResourceError::Type::Cancellation });
        return;
    }

    if (m_response.isUnauthorized() && receivedResponse.availableHttpAuth) {
        tryHttpAuthentication(AuthenticationChallenge(receivedResponse, m_authFailureCount, m_response));
        m_authFailureCount++;
        return;
    }

    if (m_response.isProxyAuthenticationRequired() && receivedResponse.availableProxyAuth) {
        tryProxyAuthentication(AuthenticationChallenge(receivedResponse, 0, m_response));
        return;
    }

#if PLATFORM(HAIKU)
    if (shouldSniffHaiku()) {
        // Let the data come (CurlRequest holds it until the response is answered).
        m_sniffStateHaiku = SniffStateHaiku::Buffering;
        if (m_curlRequest)
            m_curlRequest->completeDidReceiveResponse();
        return;
    }
#endif
    invokeDidReceiveResponse();
}

void NetworkDataTaskCurl::curlDidReceiveData(CurlRequest&, Ref<SharedBuffer>&& buffer)
{
    Ref protectedThis { *this };
    if (state() == State::Canceling || state() == State::Completed || (!m_client && !isDownload()))
        return;

#if PLATFORM(HAIKU)
    if (m_sniffStateHaiku != SniffStateHaiku::None) {
        m_sniffBufferHaiku.append(buffer.get());
        if (m_sniffStateHaiku == SniffStateHaiku::Buffering && m_sniffBufferHaiku.size() >= 1445)
            finishSniffingHaiku();
        return;
    }
#endif

    if (isDownload()) {
        auto* download = protect(NetworkProcess::singleton())->downloadManager().download(*m_pendingDownloadID);
        RELEASE_ASSERT(download);
        uint64_t bytesWritten = 0;
        for (auto& segment : buffer.get()) {
            if (!m_downloadDestinationFile.write(segment.segment->span())) {
                download->didFail(ResourceError(CURLE_WRITE_ERROR, m_response.url()), { });
                invalidateAndCancel();
                return;
            }

            bytesWritten += segment.segment->size();
        }
        download->didReceiveData(bytesWritten, 0, 0);
        return;
    }

    m_client->didReceiveData(buffer.get());
}

void NetworkDataTaskCurl::curlDidComplete(CurlRequest&, NetworkLoadMetrics&& networkLoadMetrics)
{
    if (state() == State::Canceling || state() == State::Completed || (!m_client && !isDownload()))
        return;

#if PLATFORM(HAIKU)
    if (m_sniffStateHaiku != SniffStateHaiku::None) {
        m_sniffCompletionHaiku = WTF::move(networkLoadMetrics);
        if (m_sniffStateHaiku == SniffStateHaiku::Buffering)
            finishSniffingHaiku();
        return;
    }
#endif

    if (isDownload()) {
        auto* download = protect(NetworkProcess::singleton())->downloadManager().download(*m_pendingDownloadID);
        RELEASE_ASSERT(download);
        m_downloadDestinationFile = { };
        download->didFinish();
        return;
    }

    updateNetworkLoadMetrics(networkLoadMetrics);

    m_client->didCompleteWithError({ }, WTF::move(networkLoadMetrics));
}

void NetworkDataTaskCurl::curlDidFailWithError(CurlRequest& request, ResourceError&& resourceError, CertificateInfo&& certificateInfo)
{
    if (state() == State::Canceling || state() == State::Completed || (!m_client && !isDownload()))
        return;

    bool preconnectOnly = false;
#if PLATFORM(HAIKU)
    preconnectOnly = m_preconnectOnlyHaiku;
#endif
#if PLATFORM(HAIKU) && USE(SUMMIT)
    // A tracker behind an alias of the host, stopped (#341): the shield
    // panel shows both names.
    if (!request.cloakedByHaiku().isEmpty())
        sendProtectionEventHaiku("cloaked"_s, request.resourceRequest(), request.cloakedByHaiku());
#endif
    // A preconnect asks nobody about a certificate: the load that follows will.
#if PLATFORM(HAIKU)
    // HTTPS-First (#160): a certificate that doesn't fit an address the user
    // asked for over http is no reason to warn; the load goes back to http.
    if (resourceError.isCertificationVerificationError() && !preconnectOnly
        && request.resourceRequest().wasSchemeOptimisticallyUpgraded()) {
        if (m_client)
            m_client->didCompleteWithError(resourceError);
        return;
    }
#endif
    if (resourceError.isCertificationVerificationError() && !preconnectOnly) {
        tryServerTrustEvaluation(AuthenticationChallenge(request.resourceRequest().url(), certificateInfo, resourceError));
        return;
    }

    if (isDownload()) {
#if PLATFORM(HAIKU)
        m_downloadDestinationFile = { };
#else
        deleteDownloadFile();
#endif
        if (m_client)
            m_client->didCompleteWithError(resourceError);
        else {
            auto* download = protect(NetworkProcess::singleton())->downloadManager().download(*m_pendingDownloadID);
            RELEASE_ASSERT(download);
            download->didFail(resourceError, { });
        }
        return;
    }

    m_client->didCompleteWithError(resourceError);
}

bool NetworkDataTaskCurl::shouldRedirectAsGET(const ResourceRequest& request, bool crossOrigin)
{
    if (request.httpMethod() == "GET"_s || request.httpMethod() == "HEAD"_s)
        return false;

    if (!request.url().protocolIsInHTTPFamily())
        return true;

    if (m_response.isSeeOther())
        return true;

    if ((m_response.isMovedPermanently() || m_response.isFound()) && (request.httpMethod() == "POST"_s))
        return true;

    if (crossOrigin && (request.httpMethod() == "DELETE"_s))
        return true;

    return false;
}

void NetworkDataTaskCurl::invokeDidReceiveResponse()
{
    didReceiveResponse(ResourceResponse(m_response), NegotiatedLegacyTLS::No, PrivateRelayed::No, std::nullopt, [this, protectedThis = Ref { *this }](PolicyAction policyAction) {
        if (m_state == State::Canceling || m_state == State::Completed)
            return;

        switch (policyAction) {
        case PolicyAction::Use:
#if PLATFORM(HAIKU)
            if (m_sniffStateHaiku != SniffStateHaiku::None) {
                replaySniffedHaiku();
                break;
            }
#endif
            if (m_curlRequest)
                m_curlRequest->completeDidReceiveResponse();
            break;
        case PolicyAction::Ignore:
            invalidateAndCancel();
            break;
        case PolicyAction::Download: {
#if PLATFORM(HAIKU)
            // A destination the UI process lets us write to is a paused
            // download's partial file: the rest of it (206 from the offset
            // asked for) is appended; a whole file (200) replaces it.
            std::optional<uint64_t> resumeOffset;
            if (m_allowOverwriteDownload && m_response.httpStatusCode() == 206) {
                auto asked = requestedRangeStartHaiku(m_curlRequest ? m_curlRequest->resourceRequest() : m_firstRequest);
                ParsedContentRange range(m_response.httpHeaderField(HTTPHeaderName::ContentRange));
                if (asked && range.isValid() && static_cast<uint64_t>(range.firstBytePosition()) == *asked) {
                    m_downloadDestinationFile = FileSystem::openFile(m_pendingDownloadLocation, FileSystem::FileOpenMode::ReadWrite);
                    auto size = m_downloadDestinationFile ? m_downloadDestinationFile.size() : std::nullopt;
                    if (!size || *size < *asked || !m_downloadDestinationFile.truncate(*asked)
                        || m_downloadDestinationFile.seek(*asked, FileSystem::FileSeekOrigin::Beginning) != asked)
                        m_downloadDestinationFile = { };
                    resumeOffset = asked;
                }
                if (!resumeOffset) {
                    if (m_client)
                        m_client->didCompleteWithError(ResourceError(CURLE_RANGE_ERROR, m_response.url()));
                    invalidateAndCancel();
                    return;
                }
            } else
#endif
            m_downloadDestinationFile = FileSystem::openFile(m_pendingDownloadLocation, FileSystem::FileOpenMode::Truncate, FileSystem::FileAccessPermission::All, { }, !m_allowOverwriteDownload);
            if (!m_downloadDestinationFile) {
                if (m_client)
                    m_client->didCompleteWithError(ResourceError(CURLE_WRITE_ERROR, m_response.url()));
                invalidateAndCancel();
                return;
            }

            CheckedRef downloadManager = NetworkProcess::singleton().downloadManager();
            Ref download = Download::create(downloadManager, *m_pendingDownloadID, *this, *m_session, suggestedFilename());
            downloadManager->dataTaskBecameDownloadTask(*m_pendingDownloadID, download.copyRef());
            download->didCreateDestination(m_pendingDownloadLocation);
#if PLATFORM(HAIKU)
            // A download that stops getting data fails, to be resumed
            // (the browser does so by itself) instead of waiting for ever
            // on a dead connection. One its server cannot resume would
            // start over, so it is given longer.
            if (m_curlRequest) {
                bool resumable = m_response.httpStatusCode() == 206;
                for (auto unit : m_response.httpHeaderField(HTTPHeaderName::AcceptRanges).split(','))
                    resumable = resumable || equalLettersIgnoringASCIICase(unit.trim(isASCIIWhitespace<char16_t>), "bytes"_s);
                m_curlRequest->watchDownloadStallsHaiku(resumable ? 30_s : 120_s);
            }
            // Data held to type the response goes into the file first.
            if (m_sniffStateHaiku != SniffStateHaiku::None) {
                replaySniffedHaiku();
                break;
            }
#endif
            if (m_curlRequest)
                m_curlRequest->completeDidReceiveResponse();
            break;
        }
        default:
            notImplemented();
            break;
        }
    });
}

#if PLATFORM(HAIKU)
// MIME Sniffing's rules for identifying an unknown MIME type
// (https://mimesniff.spec.whatwg.org/#rules-for-identifying-an-unknown-mime-type).
static String sniffedMIMETypeHaiku(std::span<const uint8_t> data, bool sniffScriptable)
{
    auto startsWith = [&](std::span<const uint8_t> bytes, std::span<const uint8_t> pattern, bool ignoringCase) {
        if (bytes.size() < pattern.size())
            return false;
        for (size_t i = 0; i < pattern.size(); ++i) {
            if (ignoringCase ? toASCIIUpper(bytes[i]) != pattern[i] : bytes[i] != pattern[i])
                return false;
        }
        return true;
    };
    auto bytes = [](const char* literal, size_t length) {
        return std::span<const uint8_t> { reinterpret_cast<const uint8_t*>(literal), length };
    };
#define SNIFF_PATTERN(literal) bytes(literal, sizeof(literal) - 1)

    if (sniffScriptable) {
        size_t start = 0;
        while (start < data.size() && (data[start] == 0x09 || data[start] == 0x0A || data[start] == 0x0C || data[start] == 0x0D || data[start] == 0x20))
            ++start;
        auto rest = data.subspan(start);
        static const char* const tags[] = { "<!DOCTYPE HTML", "<HTML", "<HEAD", "<SCRIPT", "<IFRAME", "<H1", "<DIV", "<FONT", "<TABLE", "<A", "<STYLE", "<TITLE", "<B", "<BODY", "<BR", "<P", "<!--" };
        for (auto* tag : tags) {
            auto pattern = bytes(tag, strlen(tag));
            if (rest.size() > pattern.size() && startsWith(rest, pattern, true) && (rest[pattern.size()] == 0x20 || rest[pattern.size()] == 0x3E))
                return "text/html"_s;
        }
        if (startsWith(rest, SNIFF_PATTERN("<?xml"), false))
            return "text/xml"_s;
        if (startsWith(data, SNIFF_PATTERN("%PDF-"), false))
            return "application/pdf"_s;
    }
    if (startsWith(data, SNIFF_PATTERN("%!PS-Adobe-"), false))
        return "application/postscript"_s;
    if (startsWith(data, SNIFF_PATTERN("\xFE\xFF"), false) || startsWith(data, SNIFF_PATTERN("\xFF\xFE"), false) || startsWith(data, SNIFF_PATTERN("\xEF\xBB\xBF"), false))
        return "text/plain"_s;

    if (startsWith(data, SNIFF_PATTERN("GIF87a"), false) || startsWith(data, SNIFF_PATTERN("GIF89a"), false))
        return "image/gif"_s;
    if (startsWith(data, SNIFF_PATTERN("\x89PNG\r\n\x1A\n"), false))
        return "image/png"_s;
    if (startsWith(data, SNIFF_PATTERN("\xFF\xD8\xFF"), false))
        return "image/jpeg"_s;
    if (startsWith(data, SNIFF_PATTERN("BM"), false))
        return "image/bmp"_s;
    if (data.size() >= 14 && startsWith(data, SNIFF_PATTERN("RIFF"), false) && startsWith(data.subspan(8), SNIFF_PATTERN("WEBPVP"), false))
        return "image/webp"_s;
    if (startsWith(data, SNIFF_PATTERN("\x00\x00\x01\x00"), false) || startsWith(data, SNIFF_PATTERN("\x00\x00\x02\x00"), false))
        return "image/x-icon"_s;
    if (auto media = MIMESniffer::getMIMETypeFromContent(data); !media.isEmpty())
        return media;
    if (startsWith(data, SNIFF_PATTERN("\x1F\x8B\x08"), false))
        return "application/x-gzip"_s;
    if (startsWith(data, SNIFF_PATTERN("PK\x03\x04"), false))
        return "application/zip"_s;
    if (startsWith(data, SNIFF_PATTERN("Rar!\x1A\x07\x00"), false))
        return "application/x-rar-compressed"_s;
#undef SNIFF_PATTERN

    for (auto byte : data) {
        if (byte <= 0x08 || byte == 0x0B || (byte >= 0x0E && byte <= 0x1A) || (byte >= 0x1C && byte <= 0x1F))
            return "application/octet-stream"_s;
    }
    return "text/plain"_s;
}

bool NetworkDataTaskCurl::shouldSniffHaiku() const
{
    if (!m_response.mimeType().isEmpty() || !m_response.httpHeaderField(HTTPHeaderName::ContentType).isEmpty())
        return false;
    if (firstRequest().requester() != ResourceRequestRequester::Main || isDownload() || !m_response.url().protocolIsInHTTPFamily())
        return false;
    if (equalLettersIgnoringASCIICase(firstRequest().httpMethod(), "head"_s))
        return false;
    auto status = m_response.httpStatusCode();
    return status != 204 && status != 205 && status != 304;
}

void NetworkDataTaskCurl::finishSniffingHaiku()
{
    m_sniffStateHaiku = SniffStateHaiku::AwaitingPolicy;
    auto data = m_sniffBufferHaiku.copyBuffer()->makeContiguous();
    auto span = data->span();
    bool noSniff = equalLettersIgnoringASCIICase(m_response.httpHeaderField(HTTPHeaderName::XContentTypeOptions).trim(isASCIIWhitespace<char16_t>), "nosniff"_s);
    m_response.setMimeType(sniffedMIMETypeHaiku(span.first(std::min<size_t>(span.size(), 1445)), !noSniff));
    // More data waits in curl until the client has answered.
    if (!m_sniffCompletionHaiku && m_curlRequest)
        m_curlRequest->suspend();
    invokeDidReceiveResponse();
}

void NetworkDataTaskCurl::replaySniffedHaiku()
{
    Ref protectedThis { *this };
    bool wasSuspended = !m_sniffCompletionHaiku;
    m_sniffStateHaiku = SniffStateHaiku::None;
    auto completion = std::exchange(m_sniffCompletionHaiku, std::nullopt);
    RefPtr request = m_curlRequest;
    if (!request)
        return;
    if (!m_sniffBufferHaiku.isEmpty())
        curlDidReceiveData(*request, m_sniffBufferHaiku.takeBufferAsContiguous());
    if (completion)
        curlDidComplete(*request, WTF::move(*completion));
    else if (wasSuspended && state() != State::Canceling && state() != State::Completed)
        request->resume();
}
#endif

void NetworkDataTaskCurl::willPerformHTTPRedirection()
{
    static const int maxRedirects = 20;

    if (m_redirectCount++ > maxRedirects) {
        m_client->didCompleteWithError(ResourceError(CURLE_TOO_MANY_REDIRECTS, m_response.url()));
        return;
    }

    URL redirectedURL = URL(m_response.url(), m_response.httpHeaderField(HTTPHeaderName::Location));
    if (redirectedURL.protocolIsFile()) {
        m_client->didCompleteWithError(ResourceError(CURLE_FILE_COULDNT_READ_FILE, m_response.url()));
        return;
    }

    ResourceRequest request = m_firstRequest;
#if PLATFORM(HAIKU)
    // Headers extensions set for the first URL (NetworkResourceLoader decides
    // them again for the next one).
    request.removeHTTPHeaderField(HTTPHeaderName::Cookie);
    request.removeHTTPHeaderField(HTTPHeaderName::Host);
#endif
    if (!redirectedURL.hasFragmentIdentifier() && request.url().hasFragmentIdentifier())
        redirectedURL.setFragmentIdentifier(request.url().fragmentIdentifier());
    request.setURL(WTF::move(redirectedURL));

    m_hasCrossOriginRedirect = m_hasCrossOriginRedirect || !SecurityOrigin::create(m_response.url())->canRequest(request.url(), WebCore::EmptyOriginAccessPatterns::singleton());

    // Should not set Referer after a redirect from a secure resource to non-secure one.
    if (m_shouldClearReferrerOnHTTPSToHTTPRedirect && !request.url().protocolIs("https"_s) && protocolIs(request.httpReferrer(), "https"_s))
        request.clearHTTPReferrer();

    bool isCrossOrigin = !protocolHostAndPortAreEqual(m_firstRequest.url(), request.url());
    if (!equalLettersIgnoringASCIICase(request.httpMethod(), "get"_s)) {
        // Change request method to GET if change was made during a previous redirection or if current redirection says so.
        if (!request.url().protocolIsInHTTPFamily() || shouldRedirectAsGET(request, isCrossOrigin)) {
            request.setHTTPMethod("GET"_s);
            request.setHTTPBody(nullptr);
            request.clearHTTPContentType();
        }
    }

    bool didChangeCredential = false;
    const auto& url = request.url();
    m_user = url.user();
    m_password = url.password();
    m_lastHTTPMethod = request.httpMethod();
    request.removeCredentials();

    if (isCrossOrigin) {
        // The network layer might carry over some headers from the original request that
        // we want to strip here because the redirect is cross-origin.
        request.clearHTTPAuthorization();
        request.clearHTTPOrigin();
    } else if (m_storedCredentialsPolicy == StoredCredentialsPolicy::Use) {
        // Only consider applying authentication credentials if this is actually a redirect and the redirect
        // URL didn't include credentials of its own.
        if (m_user.isEmpty() && m_password.isEmpty()) {
            if (CheckedPtr storageSession = m_session->networkStorageSession()) {
                auto credential = storageSession->credentialStorage().get(m_partition, request.url());
                if (!credential.isEmpty()) {
                    m_initialCredential = credential;
                    didChangeCredential = true;
                }
            }
        }
    }

    if (!m_blockingCookies && shouldBlockCookies(request))
        blockCookies();
    auto response = ResourceResponse(m_response);
    m_client->willPerformHTTPRedirection(WTF::move(response), WTF::move(request), [this, protectedThis = Ref { *this }, didChangeCredential](const ResourceRequest& newRequest) {
        if (newRequest.isNull() || m_state == State::Canceling)
            return;

        if (m_curlRequest)
            m_curlRequest->cancel();

        auto requestCopy = newRequest;
        restrictRequestReferrerToOriginIfNeeded(requestCopy);
        m_curlRequest = createCurlRequest(WTF::move(requestCopy));
        if (didChangeCredential && !m_initialCredential.isEmpty()) {
            m_curlRequest->setUserPass(m_initialCredential.user(), m_initialCredential.password());
            m_curlRequest->setAuthenticationScheme(ProtectionSpace::AuthenticationScheme::HTTPBasic);
        }
        m_curlRequest->start();

        if (m_state != State::Suspended) {
            m_state = State::Suspended;
            resume();
        }
    });
}

void NetworkDataTaskCurl::tryHttpAuthentication(AuthenticationChallenge&& challenge)
{
    if (!m_user.isNull() && !m_password.isNull()) {
        auto persistence = m_storedCredentialsPolicy == WebCore::StoredCredentialsPolicy::Use ? WebCore::CredentialPersistence::ForSession : WebCore::CredentialPersistence::None;
        restartWithCredential(challenge.protectionSpace(), Credential(m_user, m_password, persistence));
        m_user = String();
        m_password = String();
        return;
    }

    if (m_storedCredentialsPolicy == StoredCredentialsPolicy::Use) {
        if (!m_initialCredential.isEmpty() || challenge.previousFailureCount()) {
            // The stored credential wasn't accepted, stop using it. There is a race condition
            // here, since a different credential might have already been stored by another
            // NetworkDataTask, but the observable effect should be very minor, if any.
            if (CheckedPtr storageSession = m_session->networkStorageSession())
                storageSession->credentialStorage().remove(m_partition, challenge.protectionSpace());
        }

        if (!challenge.previousFailureCount()) {
            if (CheckedPtr storageSession = m_session->networkStorageSession()) {
                auto credential = storageSession->credentialStorage().get(m_partition, challenge.protectionSpace());
                if (!credential.isEmpty() && credential != m_initialCredential) {
                    ASSERT(credential.persistence() == CredentialPersistence::None);
                    if (challenge.failureResponse().isUnauthorized()) {
                        // Store the credential back, possibly adding it as a default for this directory.
                        storageSession->credentialStorage().set(m_partition, credential, challenge.protectionSpace(), challenge.failureResponse().url());
                    }
                    restartWithCredential(challenge.protectionSpace(), credential);
                    return;
                }
            }
        }
    }

    m_client->didReceiveChallenge(AuthenticationChallenge(challenge), NegotiatedLegacyTLS::No, [this, protectedThis = Ref { *this }, challenge](AuthenticationChallengeDisposition disposition, const Credential& credential) {
        if (m_state == State::Canceling || m_state == State::Completed)
            return;

        if (disposition == AuthenticationChallengeDisposition::Cancel) {
            cancel();
            m_client->didCompleteWithError(cancelledError(m_curlRequest->resourceRequest()));
            return;
        }

        if (disposition == AuthenticationChallengeDisposition::UseCredential && !credential.isEmpty()) {
            if (m_storedCredentialsPolicy == StoredCredentialsPolicy::Use && (credential.persistence() == CredentialPersistence::ForSession || credential.persistence() == CredentialPersistence::Permanent)) {
                if (CheckedPtr storageSession = m_session->networkStorageSession())
                    storageSession->credentialStorage().set(m_partition, credential, challenge.protectionSpace(), challenge.failureResponse().url());
            }

            restartWithCredential(challenge.protectionSpace(), credential);
            return;
        }

        invokeDidReceiveResponse();
    });
}

void NetworkDataTaskCurl::tryProxyAuthentication(WebCore::AuthenticationChallenge&& challenge)
{
    m_client->didReceiveChallenge(AuthenticationChallenge(challenge), NegotiatedLegacyTLS::No, [this, protectedThis = Ref { *this }, challenge](AuthenticationChallengeDisposition disposition, const Credential& credential) {
        if (m_state == State::Canceling || m_state == State::Completed)
            return;

        if (disposition == AuthenticationChallengeDisposition::Cancel) {
            cancel();
            m_client->didCompleteWithError(cancelledError(m_curlRequest->resourceRequest()));
            return;
        }

        if (disposition == AuthenticationChallengeDisposition::UseCredential && !credential.isEmpty()) {
#if PLATFORM(HAIKU) && USE(SUMMIT)
            // The session's own proxy (#329) keeps its credentials.
            if (RefPtr settings = NetworkProcess::singleton().networkSettingsHaiku(m_session->sessionID()); settings && settings->usesProxy(m_firstRequest.url()))
                settings->setProxyCredential(credential.user(), credential.password());
            else
#endif
            {
                CurlContext::singleton().setProxyUserPass(credential.user(), credential.password());
                CurlContext::singleton().setDefaultProxyAuthMethod();
            }

            auto requestCredential = m_curlRequest ? Credential(m_curlRequest->user(), m_curlRequest->password(), CredentialPersistence::None) : Credential();
            restartWithCredential(challenge.protectionSpace(), requestCredential);
            return;
        }

        invokeDidReceiveResponse();
    });
}

void NetworkDataTaskCurl::tryServerTrustEvaluation(AuthenticationChallenge&& challenge)
{
    m_client->didReceiveChallenge(AuthenticationChallenge(challenge), NegotiatedLegacyTLS::No, [this, protectedThis = Ref { *this }, challenge](AuthenticationChallengeDisposition disposition, const Credential& credential) {
        if (m_state == State::Canceling || m_state == State::Completed)
            return;

        if (disposition == AuthenticationChallengeDisposition::UseCredential && !credential.isEmpty()) {
            auto requestCredential = m_curlRequest ? Credential(m_curlRequest->user(), m_curlRequest->password(), CredentialPersistence::None) : Credential();
            restartWithCredential(challenge.protectionSpace(), requestCredential);
            return;
        }

        cancel();
        m_client->didCompleteWithError(challenge.error());
    });
}

void NetworkDataTaskCurl::restartWithCredential(const ProtectionSpace& protectionSpace, const Credential& credential)
{
    ASSERT(m_curlRequest);

    auto previousRequest = m_curlRequest->resourceRequest();
#if USE(SUMMIT)
    // An accepted certificate warning trusts the certificate that was shown,
    // not whatever the next handshake presents: the restarted request (and a
    // later restart for a password) accepts only that leaf.
    auto pinnedCertificate = m_curlRequest->pinnedServerCertificateHaiku();
    if (protectionSpace.authenticationScheme() == ProtectionSpace::AuthenticationScheme::ServerTrustEvaluationRequested) {
        auto shownCertificate = CurlSSLVerifier::leafSHA256Haiku(protectionSpace.certificateInfo());
        // No certificate to pin, or the pinned one itself failed: don't retry.
        bool failed = shownCertificate.isEmpty() || shownCertificate == pinnedCertificate;
        pinnedCertificate = WTF::move(shownCertificate);
        if (failed) {
            auto error = ResourceError(CURLE_PEER_FAILED_VERIFICATION, previousRequest.url());
            cancel();
            if (m_client)
                m_client->didCompleteWithError(error);
            return;
        }
    }
    bool shouldDisableServerTrustEvaluation = false;
#else
    auto shouldDisableServerTrustEvaluation = protectionSpace.authenticationScheme() == ProtectionSpace::AuthenticationScheme::ServerTrustEvaluationRequested || m_curlRequest->isServerTrustEvaluationDisabled();
#endif
    m_curlRequest->cancel();

    m_curlRequest = createCurlRequest(WTF::move(previousRequest), RequestStatus::ReusedRequest);
    m_curlRequest->setAuthenticationScheme(protectionSpace.authenticationScheme());
    m_curlRequest->setUserPass(credential.user(), credential.password());
#if USE(SUMMIT)
    if (!pinnedCertificate.isEmpty())
        m_curlRequest->pinServerCertificateHaiku(WTF::move(pinnedCertificate));
#endif
    if (shouldDisableServerTrustEvaluation)
        m_curlRequest->disableServerTrustEvaluation();
    m_curlRequest->start();

    if (m_state != State::Suspended) {
        m_state = State::Suspended;
        resume();
    }
}

// The facts SameSite rules need about a request (NetworkStorageSessionCurl).
// A request no page made (a download the browser started) leaves them
// unspecified: it counts as same-site unless its first party is another
// site, as in libsoup. Requests of an extension's own pages count as
// same-site, as in Chrome: the extension has permission for the sites it
// fetches from.
static SameSiteInfo sameSiteInfoForCookies(const ResourceRequest& request)
{
    auto sameSiteInfo = SameSiteInfo::create(request);
#if PLATFORM(HAIKU)
    const auto& firstParty = request.firstPartyForCookies();
    if (request.isSameSiteUnspecified())
        sameSiteInfo.isSameSite = firstParty.isEmpty() || areRegistrableDomainsEqual(firstParty, request.url());
    if (firstParty.protocolIs("webkit-extension"_s) || firstParty.protocolIs("chrome-extension"_s) || firstParty.protocolIs("moz-extension"_s))
        sameSiteInfo.isSameSite = true;
#endif
    return sameSiteInfo;
}

#if PLATFORM(HAIKU)
String webRequestCookieHeaderHaiku(NetworkSession& session, const ResourceRequest& request, std::optional<FrameIdentifier> frameID, std::optional<WebPageProxyIdentifier> pageID, StoredCredentialsPolicy storedCredentialsPolicy)
{
    // As createCurlRequest() and appendCookieHeader() decide.
    if (!request.allowCookies() || storedCredentialsPolicy != StoredCredentialsPolicy::Use)
        return { };
    CheckedPtr storageSession = session.networkStorageSession();
    if (!storageSession)
        return { };
    auto relax = NetworkProcess::singleton().shouldRelaxThirdPartyCookieBlockingForPage(pageID);
    bool blocking = storageSession->shouldBlockCookies(request, frameID, pageID, relax, WebCore::IsKnownCrossSiteTracker::No);
    auto includeSecureCookies = request.url().protocolIs("https"_s) ? IncludeSecureCookies::Yes : IncludeSecureCookies::No;
#if USE(SUMMIT)
    if (request.url().protocolIs("http"_s) && WebCore::CurlNetworkSettingsHaiku::isOnionHost(request.url().host()))
        includeSecureCookies = IncludeSecureCookies::Yes;
#endif
    return storageSession->cookieRequestHeaderFieldValue(request.firstPartyForCookies(), sameSiteInfoForCookies(request), request.url(), frameID, pageID, includeSecureCookies,
        blocking ? ApplyTrackingPrevention::Yes : ApplyTrackingPrevention::No, relax, WebCore::IsKnownCrossSiteTracker::No).first;
}
#endif

void NetworkDataTaskCurl::appendCookieHeader(WebCore::ResourceRequest& request)
{
#if PLATFORM(HAIKU)
    // Extensions decided the Cookie header (NetworkResourceLoader's
    // webRequest and declarativeNetRequest handling): pages cannot set one.
    if (request.hasHTTPHeaderField(HTTPHeaderName::Cookie)) {
        if (request.httpHeaderField(HTTPHeaderName::Cookie).isEmpty())
            request.removeHTTPHeaderField(HTTPHeaderName::Cookie);
        return;
    }
#endif
    if (CheckedPtr storageSession = m_session->networkStorageSession()) {
        auto includeSecureCookies = request.url().protocolIs("https"_s) ? IncludeSecureCookies::Yes : IncludeSecureCookies::No;
#if PLATFORM(HAIKU) && USE(SUMMIT)
        // An onion service's http is a secure context (#331).
        if (request.url().protocolIs("http"_s) && WebCore::CurlNetworkSettingsHaiku::isOnionHost(request.url().host()))
            includeSecureCookies = IncludeSecureCookies::Yes;
#endif
#if PLATFORM(HAIKU)
        // Blocked (shouldBlockCookies): the storage session sends only the
        // partitioned cookies, deciding with this frame's storage access.
        auto applyTrackingPrevention = m_blockingCookies ? ApplyTrackingPrevention::Yes : ApplyTrackingPrevention::No;
        auto cookieHeaderField = storageSession->cookieRequestHeaderFieldValue(request.firstPartyForCookies(), sameSiteInfoForCookies(request), request.url(), frameIDForStorageAccess(), m_webPageProxyID, includeSecureCookies, applyTrackingPrevention, protect(NetworkProcess::singleton())->shouldRelaxThirdPartyCookieBlockingForPage(m_webPageProxyID), WebCore::IsKnownCrossSiteTracker::No).first;
#else
        auto cookieHeaderField = storageSession->cookieRequestHeaderFieldValue(request.firstPartyForCookies(), sameSiteInfoForCookies(request), request.url(), std::nullopt, std::nullopt, includeSecureCookies, ApplyTrackingPrevention::Yes, WebCore::ShouldRelaxThirdPartyCookieBlocking::No, WebCore::IsKnownCrossSiteTracker::No).first;
#endif
        if (!cookieHeaderField.isEmpty())
            request.addHTTPHeaderField(HTTPHeaderName::Cookie, cookieHeaderField);
    }
}

void NetworkDataTaskCurl::handleCookieHeaders(const WebCore::ResourceRequest& request, const CurlResponse& response)
{
    static constexpr auto setCookieHeader = "set-cookie: "_s;

#if PLATFORM(HAIKU)
    // Only same-site requests and top-level navigations may set SameSite=Lax
    // or Strict cookies (RFC 6265bis 5.7, step 23): a cross-site image,
    // fetch or frame cannot.
    auto sameSiteInfo = sameSiteInfoForCookies(request);
    bool maySetSameSiteCookies = sameSiteInfo.isSameSite || sameSiteInfo.isTopSite;
    // Tracking prevention (shouldBlockCookies): a blocked cross-site
    // response stores only partitioned cookies; a stateless one none.
    if (!request.allowCookies() || m_storedCredentialsPolicy != WebCore::StoredCredentialsPolicy::Use)
        return;
#endif
#if PLATFORM(HAIKU) && USE(SUMMIT)
    // ITP's CNAME cloaking defence (#341): cookies set by a name of the site
    // that is an alias of another site's host last 7 days at most.
    String cloakedCanonicalName;
    bool refusedCookies = false;
    bool checkedAlias = false;
#endif
    if (auto* storageSession = m_session->networkStorageSession()) {
        for (auto header : response.headers) {
            if (header.startsWithIgnoringASCIICase(setCookieHeader)) {
                String setCookieString = header.right(header.length() - setCookieHeader.length());
#if PLATFORM(HAIKU)
                if (!maySetSameSiteCookies) {
                    auto cookie = CookieUtil::parseCookieHeader(setCookieString);
                    if (cookie && cookie->sameSite != Cookie::SameSitePolicy::None)
                        continue;
                }
                if (m_blockingCookies) {
                    bool partitioned = false;
                    if (!CookieUtil::parseCookieHeader(setCookieString, &partitioned) || !partitioned) {
#if USE(SUMMIT)
                        refusedCookies = true;
#endif
                        continue;
                    }
                }
#endif
#if PLATFORM(HAIKU) && USE(SUMMIT)
                if (!checkedAlias) {
                    checkedAlias = true;
                    if (RegistrableDomain { response.url } == RegistrableDomain { request.firstPartyForCookies() })
                        cloakedCanonicalName = CloakedTrackersHaiku::otherSiteCanonicalName(response.url.host().toString());
                }
                if (!cloakedCanonicalName.isNull()) {
                    static constexpr double sevenDaysMS = 7 * 24 * 3600 * 1000.0;
                    auto cookie = CookieUtil::parseCookieHeader(setCookieString);
                    if (cookie && !cookie->session && cookie->expires && *cookie->expires > WallTime::now().secondsSinceEpoch().milliseconds() + sevenDaysMS)
                        setCookieString = makeString(setCookieString, "; Max-Age=604800"_s);
                }
#endif
                storageSession->setCookiesFromHTTPResponse(request.firstPartyForCookies(), response.url, setCookieString);
            }
        }
    }
#if PLATFORM(HAIKU) && USE(SUMMIT)
    // Tracking prevention refused a cross-site response's cookies (#342).
    if (refusedCookies)
        sendProtectionEventHaiku("cookies"_s, request, { });
#endif
}

void NetworkDataTaskCurl::blockCookies()
{
    m_blockingCookies = true;
}

void NetworkDataTaskCurl::unblockCookies()
{
    m_blockingCookies = false;
}

// A frame navigation that drops the frame's storage access (another site
// navigates the frame, or the frame goes to another origin) must already
// load without it: the grant is only removed when the new document commits.
std::optional<WebCore::FrameIdentifier> NetworkDataTaskCurl::frameIDForStorageAccess() const
{
    if (m_navigationLosesFrameSpecificStorageAccess)
        return std::nullopt;
    return m_frameID;
}

bool NetworkDataTaskCurl::shouldBlockCookies(const WebCore::ResourceRequest& request)
{
    bool shouldBlockCookies = m_storedCredentialsPolicy == WebCore::StoredCredentialsPolicy::EphemeralStateless;

    if (!shouldBlockCookies && m_session->networkStorageSession())
        shouldBlockCookies = protect(m_session->networkStorageSession())->shouldBlockCookies(request, frameIDForStorageAccess(), m_webPageProxyID, protect(NetworkProcess::singleton())->shouldRelaxThirdPartyCookieBlockingForPage(m_webPageProxyID), WebCore::IsKnownCrossSiteTracker::No);

    if (shouldBlockCookies)
        return true;
    return false;
}

bool NetworkDataTaskCurl::isThirdPartyRequest(const WebCore::ResourceRequest& request)
{
    return !WebCore::areRegistrableDomainsEqual(request.url(), request.firstPartyForCookies());
}

void NetworkDataTaskCurl::updateNetworkLoadMetrics(WebCore::NetworkLoadMetrics& networkLoadMetrics)
{
    if (!m_startTime)
        m_startTime = networkLoadMetrics.fetchStart;

    networkLoadMetrics.redirectStart = m_startTime;
    networkLoadMetrics.redirectCount = m_redirectCount;
    networkLoadMetrics.failsTAOCheck = m_failsTAOCheck;
    networkLoadMetrics.hasCrossOriginRedirect = m_hasCrossOriginRedirect;
}

void NetworkDataTaskCurl::setTimingAllowFailedFlag()
{
    m_failsTAOCheck = true;
}

void NetworkDataTaskCurl::setPendingDownloadLocation(const String& filename, SandboxExtension::Handle&& sandboxExtensionHandle, bool allowOverwrite)
{
    NetworkDataTask::setPendingDownloadLocation(filename, WTF::move(sandboxExtensionHandle), allowOverwrite);
    m_allowOverwriteDownload = allowOverwrite;
}

String NetworkDataTaskCurl::suggestedFilename() const
{
    if (!m_suggestedFilename.isEmpty())
        return m_suggestedFilename;

    String suggestedFilename = m_response.suggestedFilename();
    if (!suggestedFilename.isEmpty())
        return suggestedFilename;

    return PAL::decodeURLEscapeSequences(m_response.url().lastPathComponent());
}

void NetworkDataTaskCurl::deleteDownloadFile()
{
    if (m_downloadDestinationFile) {
        m_downloadDestinationFile = { };
        FileSystem::deleteFile(m_pendingDownloadLocation);
    }
}

} // namespace WebKit
