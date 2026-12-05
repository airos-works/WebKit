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

#pragma once

#include "CurlFormDataStream.h"
#include "CurlMultipartHandle.h"
#include "CurlMultipartHandleClient.h"
#if PLATFORM(HAIKU) && USE(SUMMIT)
#include "CurlNetworkSettingsHaiku.h"
#endif
#include "CurlRequestSchedulerClient.h"
#include "CurlResponse.h"
#include "ProtectionSpace.h"
#include "ResourceRequest.h"

#include <wtf/FileSystem.h>
#if PLATFORM(HAIKU)
#include <atomic>
#endif
#include <wtf/MonotonicTime.h>
#include <wtf/Noncopyable.h>
#include <wtf/TZoneMalloc.h>

namespace WebCore {

#if PLATFORM(HAIKU)
class ContentDecoderHaiku;
#if PLATFORM(HAIKU) && USE(SUMMIT)
class CurlNetworkSettingsHaiku;
#endif
#endif

class CurlRequestClient;
class NetworkLoadMetrics;
class ResourceError;

class CurlRequest final : public ThreadSafeRefCounted<CurlRequest>, public CurlRequestSchedulerClient, public CurlMultipartHandleClient, public CanMakeThreadSafeCheckedPtr<CurlRequest> {
    WTF_MAKE_TZONE_ALLOCATED(CurlRequest);
    WTF_MAKE_NONCOPYABLE(CurlRequest);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(CurlRequest);
public:
    enum class CaptureNetworkLoadMetrics : uint8_t {
        Basic,
        Extended
    };

    static Ref<CurlRequest> create(const ResourceRequest& request, CurlRequestClient& client, CaptureNetworkLoadMetrics captureMetrics = CaptureNetworkLoadMetrics::Basic)
    {
        return adoptRef(*new CurlRequest(request, &client, captureMetrics));
    }

    WEBCORE_EXPORT ~CurlRequest();

    WEBCORE_EXPORT void invalidateClient();
    WEBCORE_EXPORT void setAuthenticationScheme(ProtectionSpace::AuthenticationScheme);
    WEBCORE_EXPORT void setUserPass(const String&, const String&);
    bool isServerTrustEvaluationDisabled() { return m_shouldDisableServerTrustEvaluation; }
    void disableServerTrustEvaluation() { m_shouldDisableServerTrustEvaluation = true; }
#if USE(SUMMIT)
    const Vector<uint8_t>& pinnedServerCertificateHaiku() const { return m_pinnedCertificateHaiku; }
    void pinServerCertificateHaiku(Vector<uint8_t>&& leafSHA256) { m_pinnedCertificateHaiku = WTF::move(leafSHA256); }
#endif
    void enableLocalhostAlias() { m_localhostAlias = CurlHandle::LocalhostAlias::Enable; }

    WEBCORE_EXPORT void start();
    WEBCORE_EXPORT void cancel();
    WEBCORE_EXPORT void suspend();
    WEBCORE_EXPORT void resume();

    const ResourceRequest& resourceRequest() const LIFETIME_BOUND { return m_request; }
    bool isCancelled();
    bool isCompletedOrCancelled();
    Seconds timeoutInterval() const;

    const String& user() const LIFETIME_BOUND { return m_user; }
    const String& password() const LIFETIME_BOUND { return m_password; }

    // Processing for DidReceiveResponse
    WEBCORE_EXPORT void completeDidReceiveResponse();

#if PLATFORM(HAIKU)
    // Connects (DNS, TCP, TLS) and stops before sending the request: libcurl
    // keeps an HTTP/2 connection stopped that way in its pool for the loads
    // that follow. Completes without a response.
    void setPreconnectOnly() { m_preconnectOnlyHaiku = true; }
#if USE(SUMMIT)
    // The request is checked for a tracker behind an alias of its host
    // (CurlCloakedTrackersHaiku, #341); the page's blocker is on.
    void setChecksCloakedTrackersHaiku(bool checks) { m_checksCloakedTrackersHaiku = checks; }
    // The network session's proxy, DNS and partitioning (#327, #329, #338);
    // partition is the request's (CurlNetworkSettingsHaiku::partitionFor).
    void setNetworkSettingsHaiku(RefPtr<const CurlNetworkSettingsHaiku>&& settings, const String& partition)
    {
        m_networkSettingsHaiku = WTF::move(settings);
        m_partitionHaiku = partition.isolatedCopy();
    }
    // A session that should have settings has none (#413): nothing loads.
    void refuseWithoutNetworkSettingsHaiku() { m_noNetworkSettingsHaiku = true; }
    // The canonical name of the tracker the request was stopped for.
    const String& cloakedByHaiku() const LIFETIME_BOUND { return m_cloakedByHaiku; }
#endif
    // Whether connecting ahead of a load to this URL's server can help: it
    // uses https, and its connections have not been seen to be HTTP/1.1 (a
    // transfer that stops before its request leaves libcurl no choice but to
    // close those).
    WEBCORE_EXPORT static bool canPreconnectHaiku(const URL&);
    // The Accept-Encoding a request gets when it has none (webRequest shows it, #372).
    WEBCORE_EXPORT static String acceptedEncodingsHaiku();
    // The transfer became a download: it fails (a timeout) once no data has
    // come for stallTimeout while it is not paused, and its connection is
    // closed, so that resuming it does not wait on a dead connection too.
    // A page's load may wait on its server for as long as it likes; a
    // download that has stopped would otherwise sit "active" for ever,
    // because Haiku's TCP never gives up on a dead connection.
    void watchDownloadStallsHaiku(Seconds stallTimeout);
#endif

    // Download
    void enableDownloadToFile();
    const String& getDownloadedFilePath();
    void setDownloadedFilePath(const String& path) { m_downloadFilePath = path; }

private:
    WEBCORE_EXPORT CurlRequest(const ResourceRequest&, CurlRequestClient*, CaptureNetworkLoadMetrics);

    // CheckedPtr interface
    uint32_t checkedPtrCount() const final { return CanMakeThreadSafeCheckedPtr::checkedPtrCount(); }
    uint32_t checkedPtrCountWithoutThreadCheck() const final { return CanMakeThreadSafeCheckedPtr::checkedPtrCountWithoutThreadCheck(); }
    void incrementCheckedPtrCount() const final { CanMakeThreadSafeCheckedPtr::incrementCheckedPtrCount(); }
    void decrementCheckedPtrCount() const final { CanMakeThreadSafeCheckedPtr::decrementCheckedPtrCount(); }
    void setDidBeginCheckedPtrDeletion() final { CanMakeThreadSafeCheckedPtr::setDidBeginCheckedPtrDeletion(); }

    void retain() override { ref(); }
    void release() override { deref(); }
    CURL* handle() override { return m_curlHandle ? m_curlHandle->handle() : nullptr; }

    void startWithJobManager();

    void callClient(Function<void(CurlRequest&, CurlRequestClient&)>&&);
    void runOnMainThread(Function<void()>&&);
    void runOnWorkerThreadIfRequired(Function<void()>&&);

    // Transfer processing of Request body, Response header/body
    // Called by worker thread in case of async, main thread in case of sync.
    CURL* setupTransfer() override;
    size_t willSendData(char*, size_t, size_t);
    size_t didReceiveHeader(String&&);
    size_t didReceiveData(std::span<const uint8_t>);
    void didReceiveHeaderFromMultipart(Vector<String>&&) override;
    void didReceiveDataFromMultipart(std::span<const uint8_t>) override;
    void didCompleteFromMultipart() override;
    void didCompleteTransfer(CURLcode) override;
    void didCancelTransfer() override;
    void finalizeTransfer();
    void invokeCancel();

    int didReceiveDebugInfo(curl_infotype, std::span<const char>);

    // For setup 
    void appendAcceptLanguageHeaderIfNeeded(HTTPHeaderMap&);
    void setupPOST();
    void setupPUT();

    // Processing for DidReceiveResponse
    bool needToInvokeDidReceiveResponse() const { return m_didReceiveResponse && !m_didNotifyResponse; }
    bool needToInvokeDidCancelTransfer() const { return m_didNotifyResponse && !m_didReturnFromNotify && m_mustInvokeCancelTransfer; }
    void invokeDidReceiveResponseForFile(const URL&);
    void invokeDidReceiveResponse(const CurlResponse&, Function<void()>&& completionHandler = { });
    void setRequestPaused(bool);
    void setCallbackPaused(bool);
    void pausedStatusChanged();
    void resumeStreamBody();
    void stopWatchingStreamBody();
    bool shouldBePaused() const { return m_isPausedOfRequest || m_isPausedOfCallback; };
    void updateHandlePauseState(bool);
    bool isHandlePaused() const;

    NetworkLoadMetrics networkLoadMetrics();
    std::optional<long long> getContentLength();

    // Download
    void writeDataToDownloadFileIfEnabled(std::span<const unsigned char>);
    void closeDownloadFile();
    void cleanupDownloadFile();

    // Callback functions for curl
    static size_t willSendDataCallback(char*, size_t, size_t, void*);
    static int willRewindDataCallback(void*, curl_off_t, int);
    static size_t didReceiveHeaderCallback(char*, size_t, size_t, void*);
    static size_t didReceiveDataCallback(char*, size_t, size_t, void*);
    static int didReceiveDebugInfoCallback(CURL*, curl_infotype, char*, size_t, void*);
#if PLATFORM(HAIKU)
    static int willSendRequestCallbackHaiku(void*, char*, char*, int, int);
#if USE(SUMMIT)
    static int cloakCheckCallbackHaiku(void*, char*, char*, int, int);
#endif
    static int progressCallbackHaiku(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t);
    bool retryOnFreshConnectionHaiku(CURLcode);
#endif


    CurlRequestClient* m_client { };
    Lock m_statusMutex;
    bool m_cancelled { false };
    bool m_completed { false };

    ResourceRequest m_request;
    String m_user;
    String m_password;
    unsigned long m_authType { CURLAUTH_ANY };
    bool m_shouldDisableServerTrustEvaluation { false };
#if USE(SUMMIT)
    Vector<uint8_t> m_pinnedCertificateHaiku;
#endif
    CurlHandle::LocalhostAlias m_localhostAlias { CurlHandle::LocalhostAlias::Disable };

    enum class StartState : uint8_t { StartSuspended, WaitingForStart, DidStart };
    StartState m_startState;
    
    std::unique_ptr<CurlHandle> m_curlHandle;
    CurlFormDataStream m_formDataStream;
    std::unique_ptr<CurlMultipartHandle> m_multipartHandle;

    CurlResponse m_response;
    bool m_didReceiveResponse { false };
    bool m_didNotifyResponse { false };
    bool m_didReturnFromNotify { false };
    bool m_mustInvokeCancelTransfer { false };
    Function<void()> m_responseCompletionHandler;

    bool m_isPausedOfRequest { false };
    bool m_isPausedOfCallback { false };
    Lock m_pauseStateMutex;
    // Following `m_isHandlePaused` is actual paused state of CurlHandle. It's required because pause
    // request coming from main thread has a time lag until it invokes and receive callback can
    // change the state by returning a special value. So that is must be managed by this flag.
    // Unfortunately libcurl doesn't have an interface to check the state.
    // There's also no need to protect this flag by the mutex because it is and MUST BE accessed only
    // within worker thread. The access must be using accessor to detect irregular usage.
    // [TODO] When libcurl is updated to fetch paused state, remove this state variable and
    // setter/getter above.
    bool m_isHandlePaused { false };
    // A streamed request body (#178): sending waits for the page's next
    // chunk; receiving may be paused at the same time for the response.
    bool m_streamBodyPaused { false };
    bool m_receivePausedForResponse { false };

    Lock m_downloadMutex;
    bool m_isEnabledDownloadToFile { false };
    String m_downloadFilePath;
    FileSystem::FileHandle m_downloadFileHandle;

    bool m_captureExtraMetrics;
    size_t m_requestHeaderSize { 0 };
    HTTPHeaderMap m_requestHeaders;
    MonotonicTime m_performStartTime;
    size_t m_totalReceivedSize { 0 };
#if PLATFORM(HAIKU)
    MonotonicTime m_netTraceQueuedAtHaiku;
    bool m_preconnectOnlyHaiku { false };
#if USE(SUMMIT)
    bool m_checksCloakedTrackersHaiku { false };
    RefPtr<const CurlNetworkSettingsHaiku> m_networkSettingsHaiku;
    String m_partitionHaiku;
    // Names went through DNS over HTTPS; Automatic fell back to the system
    // resolver after the provider failed.
    bool m_usedSecureDNSHaiku { false };
    bool m_secureDNSFallbackHaiku { false };
    String m_cloakedByHaiku;
    // A .onion address outside a Tor session (#331): refused before any lookup.
    bool m_onionBlockedHaiku { false };
    bool m_noNetworkSettingsHaiku { false };
#endif
    // The response's Content-Encoding, undone here: libcurl decodes only
    // gzip and deflate, and the system's libcurl has no brotli or zstd.
    bool m_decodesContentHaiku { false };
    std::unique_ptr<ContentDecoderHaiku> m_contentDecoderHaiku;
    // Set on the worker thread when the connection is up (preconnects).
    bool m_preconnectedHaiku { false };
    bool m_preconnectedMultiplexedHaiku { false };
    // Times this request was sent again after an HTTP/2 error
    // (retryOnFreshConnectionHaiku): 1 on a fresh connection, 2 over HTTP/1.1.
    unsigned m_http2RetriesHaiku { 0 };
    // Sent again after failing on a dead connection: one whose local address
    // went away, or one that brought no response in time.
    bool m_deadConnectionRetriedHaiku { false };
    // The page set no timeout (setupTransfer); for progressCallbackHaiku,
    // on the worker thread: the bytes moved so far, and when they last did.
    bool m_usesDefaultTimeoutHaiku { false };
    curl_off_t m_progressBytesHaiku { -1 };
    MonotonicTime m_lastProgressHaiku;
    // watchDownloadStallsHaiku, in milliseconds (0: not a download).
    std::atomic<double> m_downloadStallTimeoutHaiku { 0 };
#endif
};

} // namespace WebCore
