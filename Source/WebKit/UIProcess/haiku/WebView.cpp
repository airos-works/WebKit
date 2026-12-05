/*
 * Copyright (C) 2013 Intel Corporation. All rights reserved.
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
#include "SummitWebPagePreferences.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "FrameInfoHaiku.h"
#include "WebViewPrivate.h"
#include <MessageRunner.h>
#include <Clipboard.h>
#include <InterfaceDefs.h>
#include <dlfcn.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <thread>

#include "APIData.h"
#include "APIContentWorld.h"
#include "APIFrameInfo.h"
#include "APIIconLoadingClient.h"
#include "BrowserCommandBrokerHaiku.h"
#include "BrowserTabRegistryHaiku.h"
#include "APIError.h"
#include "APINavigationAction.h"
#include "APINavigationClient.h"
#include "APINavigationResponse.h"
#include "DownloadRegistryHaiku.h"
#include "APIPageConfiguration.h"
#include "APIWebsitePolicies.h"
#include "ProcessTerminationReason.h"
#include "APINavigation.h"
#include "APIUIClient.h"
#include "DrawingAreaProxyHaiku.h"
#include "MDNSResponderHaiku.h"
#if USE(COORDINATED_GRAPHICS)
#include "AcceleratedBackingStore.h"
#endif
#if USE(COORDINATED_GRAPHICS)
#include "DrawingAreaProxyCoordinatedGraphics.h"
#endif
#include "FrameInfoData.h"
#include "JavaScriptDialogHaiku.h"
#include "WebExtensionDebuggerHaiku.h"
#include "NativeWebKeyboardEvent.h"
#include "NativeWebMouseEvent.h"
#include "NativeWebWheelEvent.h"
#include "EmbeddingHaiku.h"
#include "OpenPanelHaiku.h"
#include "PageLoadState.h"
#include "ProvisionalPageProxy.h"
#include "WKAPICast.h"
#include "WKPage.h"
#include "WebColorPicker.h"
#include "WebColorPickerHaiku.h"
#include "WebContextMenuProxy.h"
#include "WebContextMenuItem.h"
#include "WebContextMenuItemData.h"
#include "WebDataListSuggestionsDropdown.h"
#include "WebDataListSuggestionsDropdownHaiku.h"
#include "WebDateTimePicker.h"
#include "WebDateTimePickerHaiku.h"
#include "WebFindOptions.h"
#include "WebKitView.h"
#include "WebPageMessages.h"
#include "WebPopupMenuProxy.h"
#include "WebPopupMenuProxyHaiku.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "WebViewContextHaiku.h"
#if ENABLE(WEBUSB)
#include "WebUSBBrokerHaiku.h"
#include <wtf/JSONValues.h>
#endif
#if ENABLE(WEB_BLUETOOTH)
#include "WebBluetoothBrokerHaiku.h"
#include <wtf/JSONValues.h>
#endif
#include "SitePermissionsHaiku.h"
#include "StartupTraceHaiku.h"
#include "ContentBlockerHaiku.h"
#include "NetworkProcessProxy.h"
#if ENABLE(CONTENT_EXTENSIONS)
#include <WebCore/ContentRuleListResults.h>
#endif
#include "APISecurityOrigin.h"
#if ENABLE(MEDIA_STREAM)
#include "UserMediaPermissionRequestProxy.h"
#include <WebCore/MediaProducer.h>
#include <WebCore/SecurityOrigin.h>
#include <map>
#endif
#include <WebCore/PermissionState.h>
#include <WebCore/RegistrableDomain.h>
#include <WebCore/DragData.h>
#include <WebCore/SleepDisablerClient.h>
#include <WebCore/SpeechRecognizer.h>
#include "WebHitTestResultData.h"
#if ENABLE(WK_WEB_EXTENSIONS)
#include "WebExtension.h"
#include "WebExtensionContext.h"
#include "WebExtensionController.h"
#include "WebExtensionMenuItem.h"
#include "WebExtensionMenuItemContextParameters.h"
#include "WebExtensionMenuItemParser.h"
#include "haiku/WebExtensionContextMenusHaiku.h"
#include "WebExtensionPermission.h"
#endif
#include <WebCore/Cursor.h>
#include <WebCore/GraphicsContext.h>
#include <WebCore/ImageBuffer.h>
#include <WebCore/PixelBuffer.h>
#include <WebCore/WindowFeatures.h>
#include <WebCore/DOMPasteAccess.h>
#include <WebCore/PasteboardCustomData.h>
#include <WebCore/SharedBuffer.h>
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/FormData.h>
#include "AuthenticationChallengeDisposition.h"
#include "AuthenticationChallengeProxy.h"
#include "AuthenticationDecisionListener.h"
#include <WebCore/AuthenticationChallenge.h>
#include <WebCore/CertificateInfo.h>
#include <WebCore/CertificateSummary.h>
#include <WebCore/Credential.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <wtf/HexNumber.h>
#include <wtf/text/StringBuilder.h>
#include <OS.h>
#include <cstdio>
#include <wtf/MemoryPressureHandler.h>
#include <wtf/NeverDestroyed.h>
#include <string>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/CString.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebView);

// Pages that ask for the screen to stay on: a video with sound playing where
// it can be seen, or a screen wake lock. The web process sends the requests
// to the page's proxy (WebSleepDisablerClient), whose own SleepDisabler
// brings them here. The view's state then says "keepScreenAwake", and the
// browser keeps the screen on while it shows the page: this process has no
// way to do it for every embedder, and only the browser knows what is seen.
class ScreenAwakeRequestsHaiku final : public SleepDisablerClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(ScreenAwakeRequestsHaiku);
public:
    static ScreenAwakeRequestsHaiku& singleton()
    {
        ASSERT(RunLoop::isMain());
        static ScreenAwakeRequestsHaiku* requests;
        if (!requests) {
            auto client = makeUnique<ScreenAwakeRequestsHaiku>();
            requests = client.get();
            sleepDisablerClient() = WTF::move(client);
        }
        return *requests;
    }

    bool keepsScreenAwake(const WebPageProxy& page) const
    {
        for (auto& requester : m_requests.values()) {
            if (requester.get() == &page)
                return true;
        }
        return false;
    }

    void didCreateSleepDisabler(SleepDisablerIdentifier identifier, const String&, bool display, std::optional<PageIdentifier> pageID) final
    {
        // Display requests only: a hidden page's video asks for the system
        // to stay awake, which Haiku does anyway.
        RefPtr page = display && pageID ? WebProcessProxy::webPage(*pageID) : nullptr;
        if (!page)
            return;
        bool wasAwake = keepsScreenAwake(*page);
        m_requests.set(identifier, WeakPtr { *page });
        if (!wasAwake)
            notify(WeakPtr { *page });
    }

    void didDestroySleepDisabler(SleepDisablerIdentifier identifier, std::optional<PageIdentifier>) final
    {
        // Also called while a closing page lets go of its requests: the
        // page is looked at only later.
        if (WeakPtr page = m_requests.take(identifier))
            notify(WTF::move(page));
    }

    // A new document in the main frame starts without requests. Those of
    // the one before end with it, but not always here: after a process
    // swap the old page's messages go to its suspended page, which drops
    // them, and the screen would be kept on for good.
    void forgetPage(WebPageProxy& page)
    {
        if (m_requests.removeIf([&](auto& entry) { return entry.value.get() == &page; }))
            notify(WeakPtr { page });
    }

private:
    static void notify(WeakPtr<WebPageProxy>&& page)
    {
        RunLoop::mainSingleton().dispatch([page = WTF::move(page)] {
            if (RefPtr protectedPage = page.get(); protectedPage && protectedPage->pageClient())
                static_cast<WebView*>(protectedPage->pageClient())->notifyState();
        });
    }

    HashMap<SleepDisablerIdentifier, WeakPtr<WebPageProxy>> m_requests;
};

template<typename Completion> static JavaScriptDialogRequestsHaiku::Completion dialogCompletionOnMainHaiku(Completion&& completion)
{
    auto callback = std::make_shared<std::decay_t<Completion>>(std::forward<Completion>(completion));
    return [callback = std::move(callback)](bool accepted, std::string value) mutable {
        RunLoop::mainSingleton().dispatch([callback = std::move(callback), accepted, value = std::move(value)] {
            (*callback)(accepted, value);
        });
    };
}

static void sendCloseNotificationHaiku(std::weak_ptr<WebViewStateHaiku> weakState, BMessage message,
    uint64_t generation, bool isPrompt, Function<void(bool)>&& completion)
{
    ASSERT(RunLoop::isMain());
    auto state = weakState.lock();
    if (!state || state->closed || state->closeRequestGeneration != generation
        || (isPrompt && (!state->closeRequestPending || state->closeDecisionInFlight))) {
        completion(false);
        return;
    }
    BMessenger view;
    if (message.FindMessenger("view", &view) != B_OK || !view.IsValid()) {
        completion(false);
        return;
    }
    bool matchesView;
    {
        std::lock_guard guard(state->mutex);
        matchesView = state->view == view;
    }
    if (!matchesView) {
        completion(false);
        return;
    }
    auto result = state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    if (result == B_WOULD_BLOCK || result == B_TIMED_OUT) {
        RunLoop::mainSingleton().dispatchAfter(10_ms,
            [weakState, message = std::move(message), generation, isPrompt, completion = WTF::move(completion)]() mutable {
                sendCloseNotificationHaiku(weakState, std::move(message), generation, isPrompt, WTF::move(completion));
            });
        return;
    }
    completion(result == B_OK);
}

/* Whether the system has the dark appearance. air/OS has a dark mode switch
 * (Screen preferences; ui_dark_mode() in libbe), found at run time so that
 * the same engine runs on Haiku without it. Otherwise, and when it is off,
 * dark document colors chosen in Appearance count, as in the legacy BWebView.
 */
static bool systemAppearanceIsDarkHaiku()
{
    using DarkModeFunction = bool (*)();
    static DarkModeFunction darkMode = reinterpret_cast<DarkModeFunction>(
        dlsym(RTLD_DEFAULT, "_Z12ui_dark_modev"));
    if (darkMode && darkMode())
        return true;
    return ui_color(B_DOCUMENT_BACKGROUND_COLOR).Brightness() < 127;
}

bool WebView::effectiveAppearanceIsDark() const
{
    return systemAppearanceIsDarkHaiku();
}

enum class NavigationKindHaiku : bool { NewDocument, SameDocument };

static void navigationChangedHaiku(const std::shared_ptr<WebViewStateHaiku>& state, NavigationKindHaiku kind = NavigationKindHaiku::NewDocument)
{
    ASSERT(RunLoop::isMain());
    if (state->closed)
        return;
    ++state->navigationGeneration;
    ++state->nativeDropRequest;
    if (kind == NavigationKindHaiku::SameDocument) {
        // A page's own pushState/replaceState/fragment change keeps the document
        // whose unload handlers decided the close, so the decision still holds.
        // Vue Router's beforeunload handler calls history.replaceState, which
        // arrives here just before the TryClose answer it belongs to: treating
        // it as a navigation refused every close of such a page. Same-document
        // navigations the user starts (address, back/forward) invalidate the
        // close when they are issued, before reaching here.
        if (state->closeRequestApproved || state->closeRequestPending)
            state->closeNavigationGeneration = state->navigationGeneration;
        return;
    }
    if (state->closeRequestApproved || state->closeRequestPending) {
        state->closeApprovalInvalidated = true;
        state->closeRequestApproved = false;
        if (RefPtr client = state->client)
            client->notifyState();
    }
}

static bool closeApprovalMatchesNavigationHaiku(const WebViewStateHaiku& state)
{
    return !state.closeApprovalInvalidated
        && state.closeNavigationGeneration == state.navigationGeneration
        && state.closeDocumentIdentifier == state.documentIdentifier;
}

static void rememberNativeNavigationHaiku(WebViewStateHaiku& state, RefPtr<API::Navigation>&& navigation)
{
    state.nativeNavigationIdentifier = navigation ? std::optional { navigation->navigationID() } : std::nullopt;
}

static void notifyCloseDecisionHaiku(const std::shared_ptr<WebViewStateHaiku>& state, bool approved)
{
    ASSERT(RunLoop::isMain());
    if (state->closed || state->closeRequestApproved || state->closeDecisionInFlight
        || (!approved && !state->closeRequestPending))
        return;
    if (!state->closeRequestPending) {
        ++state->closeRequestGeneration;
        state->closeApprovalInvalidated = false;
        state->closeNavigationGeneration = state->navigationGeneration;
        state->closeDocumentIdentifier = state->documentIdentifier;
    }
    SUMMIT_QUIT_TRACE("close %s%s", approved ? "approved" : "refused",
        approved && !closeApprovalMatchesNavigationHaiku(*state) ? ", but the page navigated meanwhile" : "");
    approved = approved && closeApprovalMatchesNavigationHaiku(*state);
    state->closeRequestPending = true;
    state->closeDecisionInFlight = true;
    BMessage message(approved ? B_WEBKIT_CLOSE_REQUESTED : B_WEBKIT_CLOSE_CANCELLED);
    {
        std::lock_guard guard(state->mutex);
        message.AddMessenger("view", state->view);
    }
    std::weak_ptr weakState { state };
    auto generation = state->closeRequestGeneration;
    sendCloseNotificationHaiku(weakState, std::move(message), generation, false,
        [weakState, generation, approved](bool delivered) {
            if (auto state = weakState.lock(); state && state->closeRequestGeneration == generation) {
                state->closeDecisionInFlight = false;
                state->closeRequestPending = false;
                state->closeRequestApproved = delivered && approved && closeApprovalMatchesNavigationHaiku(*state);
            }
        });
}

static void notifyLoadStateHaiku(const std::shared_ptr<WebViewStateHaiku>& state)
{
    if (RefPtr client = state->client)
        client->notifyState();
}

static void clearLoadErrorHaiku(WebViewStateHaiku::LoadState& load)
{
    load.errorDescription = { };
    load.errorDomain = { };
    load.errorURL = { };
    load.errorCode = 0;
    load.errorProvisional = false;
    load.errorCertificate = std::nullopt;
    load.errorRequest = std::nullopt;
}

// What a user needs to see of a server certificate that failed verification:
// its identity (the SHA-256 fingerprint of the leaf, the key
// AllowServerCertificate() takes), subject, issuer, validity and why OpenSSL
// rejected it. The curl port keeps the chain's certificates as PEM text.
static String certificateNameHaiku(X509_NAME* name)
{
    if (!name)
        return { };
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio)
        return { };
    // "CN = UniFi, O = Ubiquiti Inc." with UTF-8 left as it is.
    X509_NAME_print_ex(bio, name, 0, XN_FLAG_ONELINE & ~ASN1_STRFLGS_ESC_MSB);
    char* data = nullptr;
    long length = BIO_get_mem_data(bio, &data);
    String result = length > 0 ? String::fromUTF8(std::string(data, static_cast<size_t>(length)).c_str()) : String();
    BIO_free(bio);
    return result;
}

static std::optional<WebViewStateHaiku::LoadState::Certificate> describeCertificateHaiku(
    const String& host, const CertificateInfo& certificateInfo)
{
    const auto& chain = certificateInfo.certificateChain();
    if (chain.isEmpty() || chain[0].isEmpty())
        return std::nullopt;
    const auto& encoded = chain[0];
    X509* x509 = nullptr;
    if (BIO* bio = BIO_new_mem_buf(encoded.span().data(), encoded.size())) {
        x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        BIO_free(bio);
    }
    if (!x509) {
        const unsigned char* data = encoded.span().data();
        x509 = d2i_X509(nullptr, &data, encoded.size());
    }
    if (!x509)
        return std::nullopt;
    WebViewStateHaiku::LoadState::Certificate certificate;
    certificate.host = host;
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned digestLength = 0;
    bool digested = X509_digest(x509, EVP_sha256(), digest, &digestLength) == 1;
    certificate.subject = certificateNameHaiku(X509_get_subject_name(x509));
    certificate.issuer = certificateNameHaiku(X509_get_issuer_name(x509));
    // The verify result curl reports is often "unspecified" (a router's
    // certificate failed that way), so say what is wrong with it.
    Vector<ASCIILiteral> problems;
    if (X509_check_issued(x509, x509) == X509_V_OK)
        problems.append("it is self-signed"_s);
    if (X509_cmp_current_time(X509_get0_notAfter(x509)) < 0)
        problems.append("it has expired"_s);
    else if (X509_cmp_current_time(X509_get0_notBefore(x509)) > 0)
        problems.append("it is not valid yet"_s);
    auto bareHost = host.startsWith('[') && host.endsWith(']') ? host.substring(1, host.length() - 2) : host;
    auto hostUTF8 = makeUTF8CString(bareHost);
    bool isAddress = URL::hostIsIPAddress(bareHost);
    if (isAddress ? X509_check_ip_asc(x509, hostUTF8.legacyCStringPointer(), 0) != 1 : X509_check_host(x509, hostUTF8.legacyCStringPointer(), hostUTF8.length(), 0, nullptr) != 1)
        problems.append("it is not issued for this address"_s);
    X509_free(x509);
    StringBuilder problemText;
    for (auto problem : problems)
        problemText.append(problemText.isEmpty() ? ""_s : ", "_s, problem);
    certificate.problem = problemText.toString();
    if (!digested)
        return std::nullopt;
    certificate.sha256 = toHexString(std::span<const uint8_t> { digest, digestLength }).convertToASCIILowercase();
    if (auto summary = certificateInfo.summary()) {
        certificate.validFrom = summary->validFrom.seconds();
        certificate.validUntil = summary->validUntil.seconds();
        StringBuilder names;
        for (const auto& name : summary->dnsNames)
            names.append(names.isEmpty() ? ""_s : ", "_s, name);
        for (const auto& address : summary->ipAddresses)
            names.append(names.isEmpty() ? ""_s : ", "_s, address);
        certificate.names = names.toString();
    }
    if (certificate.problem.isEmpty())
        certificate.problem = certificateInfo.verificationErrorDescription();
    return certificate;
}

static void beginUnidentifiedLoadHaiku(const std::shared_ptr<WebViewStateHaiku>& state)
{
    auto& load = state->load;
    ++load.generation;
    load.identified = false;
    load.pending = true;
    load.stopped = false;
    load.committed = false;
    load.sameDocumentIdentifier = std::nullopt;
    load.sameDocumentURL = { };
    load.outcome = "loading";
    clearLoadErrorHaiku(load);
}

static bool trackLoadHaiku(const std::shared_ptr<WebViewStateHaiku>& state, API::Navigation* navigation)
{
    if (!navigation || state->closed)
        return false;
    auto& load = state->load;
    auto identifier = navigation->navigationID().object().toUInt64();
    // API::Navigation allocates these IDs in the UI process with the
    // monotonically increasing ObjectIdentifierMainThreadAccessTraits.
    // In particular, a delayed policy/start for A must not supersede a newer
    // explicit API request B, even when both use the same URL.
    if (identifier < load.navigationIdentifier
        || (identifier == load.navigationIdentifier && !load.identified))
        return false;
    if (identifier == load.navigationIdentifier)
        return true;
    beginUnidentifiedLoadHaiku(state);
    load.navigationIdentifier = identifier;
    load.identified = true;
    notifyLoadStateHaiku(state);
    return true;
}

#if USE(SUMMIT)
// One of B_WEBKIT_PROTECTION_EVENT's events (#319, #342) to the view's target.
static void sendProtectionEventHaiku(WebViewStateHaiku& state, const String& kind, const URL& url, const String& list, const String& type,
    const String& cname, const URL& pageURL)
{
    if (state.closed)
        return;
    BMessage message(B_WEBKIT_PROTECTION_EVENT);
    {
        std::lock_guard guard(state.mutex);
        message.AddMessenger("view", state.view);
    }
    URL plain = url;
    plain.removeCredentials();
    URL plainPage = pageURL;
    plainPage.removeCredentials();
    message.AddString("kind", makeUTF8CString(kind).legacyCStringPointer());
    message.AddString("url", makeUTF8CString(plain.string()).legacyCStringPointer());
    message.AddString("list", makeUTF8CString(list).legacyCStringPointer());
    message.AddString("type", makeUTF8CString(type).legacyCStringPointer());
    message.AddString("cname", makeUTF8CString(cname).legacyCStringPointer());
    message.AddString("page_url", makeUTF8CString(plainPage.string()).legacyCStringPointer());
    state.target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}
#endif

static bool matchesLoadHaiku(const WebViewStateHaiku& state, API::Navigation* navigation)
{
    return !state.closed && state.load.pending && state.load.identified && navigation
        && state.load.navigationIdentifier == navigation->navigationID().object().toUInt64();
}

static void finishLoadHaiku(const std::shared_ptr<WebViewStateHaiku>& state, WebPageProxy& page)
{
    auto& load = state->load;
    load.pending = false;
    load.outcome = load.stopped ? "cancelled" : "succeeded";
    clearLoadErrorHaiku(load);
    if (!load.stopped) {
        ++load.successSequence;
        load.successURL = page.pageLoadState().url().string();
        load.successTitle = page.pageLoadState().title();
    }
    notifyLoadStateHaiku(state);
}

static void failLoadHaiku(const std::shared_ptr<WebViewStateHaiku>& state,
    const URL& requestURL, const ResourceError& error, bool provisional, const ResourceRequest* request = nullptr)
{
    auto& load = state->load;
    load.pending = false;
    // A download/policy handoff uses a general ResourceError, not the
    // Cancellation type. It leaves the previous document alive.
    bool cancelled = load.stopped || error.isCancellation()
        || (error.domain() == API::Error::webKitNetworkErrorDomain()
            && error.errorCode() == API::Error::Network::Cancelled)
        || (error.domain() == API::Error::webKitPolicyErrorDomain()
            && error.errorCode() == API::Error::Policy::FrameLoadInterruptedByPolicyChange);
    load.outcome = cancelled ? "cancelled" : "failed";
    clearLoadErrorHaiku(load);
    if (!cancelled) {
        load.errorDescription = error.localizedDescription();
        if (load.errorDescription.isEmpty())
            load.errorDescription = "The page could not be loaded."_s;
        load.errorDomain = error.domain();
        load.errorCode = error.errorCode();
        load.errorURL = (error.failingURL().isEmpty() ? requestURL : error.failingURL()).string();
        load.errorProvisional = provisional;
        if (error.isCertificationVerificationError()) {
            if (request && request->url().string() == load.errorURL)
                load.errorRequest = *request;
            // The challenge that rejected the certificate described it; the
            // error only says that verification failed.
            auto host = URL { load.errorURL }.host().toString();
            for (auto& rejected : state->rejectedCertificates) {
                if (equalIgnoringASCIICase(rejected.host, host))
                    load.errorCertificate = rejected;
            }
        }
    }
    notifyLoadStateHaiku(state);
}

static void stopLoadHaiku(const std::shared_ptr<WebViewStateHaiku>& state)
{
    // Stop also withdraws approval of a certificate failure whose network
    // request has already ended, before a delayed host response can retry it.
    state->load.stopped = true;
    if (!state->load.pending)
        return;
    state->load.pending = false;
    state->load.outcome = "cancelled";
    notifyLoadStateHaiku(state);
}

static void documentChangedLoadHaiku(const std::shared_ptr<WebViewStateHaiku>& state)
{
    beginUnidentifiedLoadHaiku(state);
    state->load.pending = false;
    state->load.outcome = "idle";
    notifyLoadStateHaiku(state);
}

// The host's check of main-frame navigations (BWebKitSetNavigationCheck,
// Summit #150): held for the whole call, so that a check removed is never
// called after BWebKitSetNavigationCheck returns.
struct NavigationCheckHaiku {
    std::mutex mutex;
    BWebKitNavigationCheck check { nullptr };
    void* cookie { nullptr };
};

static NavigationCheckHaiku& navigationCheckHaiku()
{
    static NeverDestroyed<NavigationCheckHaiku> check;
    return check.get();
}

// Why the host stops a navigation to url ("phishing", "malware"), or empty.
static std::string blockedNavigationReasonHaiku(const URL& url)
{
    auto& holder = navigationCheckHaiku();
    std::lock_guard guard(holder.mutex);
    if (!holder.check)
        return { };
    const char* reason = holder.check(makeUTF8CString(url.string()).legacyCStringPointer(), holder.cookie);
    return reason ? reason : "";
}

// Sends a notification about this view to its host, naming the view.
static status_t sendToHostHaiku(const std::shared_ptr<WebViewStateHaiku>& state, BMessage& message)
{
    {
        std::lock_guard guard(state->mutex);
        message.AddMessenger("view", state->view);
    }
    return state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

static void addTextHaiku(BMessage& message, const char* name, const String& text)
{
    if (!text.isEmpty())
        message.AddString(name, makeUTF8CString(text).legacyCStringPointer());
}

// Pages see the Command key as Control (see NativeWebEventsHaiku.cpp); hosts
// get the native modifier bits back.
static int32 nativeModifiersHaiku(OptionSet<WebEventModifier> modifiers)
{
    int32 result = 0;
    if (modifiers.contains(WebEventModifier::ShiftKey))
        result |= B_SHIFT_KEY;
    if (modifiers.contains(WebEventModifier::ControlKey))
        result |= B_COMMAND_KEY;
    if (modifiers.contains(WebEventModifier::AltKey))
        result |= B_CONTROL_KEY;
    if (modifiers.contains(WebEventModifier::MetaKey))
        result |= B_OPTION_KEY;
    return result;
}

static int32 nativeButtonHaiku(WebMouseEventButton button)
{
    switch (button) {
    case WebMouseEventButton::Left: return B_PRIMARY_MOUSE_BUTTON;
    case WebMouseEventButton::Right: return B_SECONDARY_MOUSE_BUTTON;
    case WebMouseEventButton::Middle: return B_TERTIARY_MOUSE_BUTTON;
    default: return 0;
    }
}

// Every tab gets its own web process, and so does every new site a tab goes
// to (WebKit swaps processes on cross-site navigations). Starting one on
// Haiku means loading and relocating the whole engine, then EGL, before the
// page can even be asked for: 0.15 s on a Ryzen laptop, more on a Raspberry
// Pi. WebKit's automatic prewarming is off for this port, so a spare process
// is started here, ready for the next tab or site: a second after a page has
// first painted or finished loading, and at once when the host expects a
// navigation (BWebKitView::PrewarmProcess, while the user types an address).
// The second's wait is for the page that just started: it goes on painting
// and running scripts, and on the Raspberry Pi 4 the spare process (0.6 s of
// a core to load its libraries, then EGL) started before the first page had
// its first frame. SUMMIT_PREWARM_PROCESS=0 turns it off.
void prewarmWebProcessHaiku(WebPageProxy& page, bool now)
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_PREWARM_PROCESS");
        return !value || std::strcmp(value, "0");
    }();
    if (!enabled)
        return;
    auto prewarm = [pool = Ref { page.configuration().processPool() }] {
        if (MemoryPressureHandler::singleton().isUnderMemoryPressure())
            return;
        pool->prewarmProcess();
    };
    if (now)
        prewarm();
    else
        RunLoop::mainSingleton().dispatchAfter(1_s, WTF::move(prewarm));
}

#if ENABLE(WEB_AUTHN)
// WebAuthenticatorCoordinatorProxyHaiku.cpp: a frame committed a new
// document, so the passkey requests of the old one end.
void withdrawPasskeyRequestsHaiku(WebPageProxy&, WebCore::FrameIdentifier, bool mainFrame);
#endif

// HTTP authentication challenges the host was asked about
// (B_WEBKIT_AUTHENTICATION_REQUESTED). They wait here, on the main thread,
// until the host answers or the page moves on.
struct PendingAuthenticationHaiku {
    std::weak_ptr<WebViewStateHaiku> state;
    Ref<AuthenticationChallengeProxy> challenge;
};

static std::unordered_map<uint64_t, PendingAuthenticationHaiku>& pendingAuthenticationsHaiku()
{
    static NeverDestroyed<std::unordered_map<uint64_t, PendingAuthenticationHaiku>> challenges;
    return challenges.get();
}

// The schemes a name and password answer; the others (Negotiate, Bearer...)
// keep the default handling.
static const char* authenticationSchemeNameHaiku(ProtectionSpace::AuthenticationScheme scheme)
{
    switch (scheme) {
    case ProtectionSpace::AuthenticationScheme::HTTPBasic:
        return "basic";
    case ProtectionSpace::AuthenticationScheme::HTTPDigest:
        return "digest";
    case ProtectionSpace::AuthenticationScheme::NTLM:
        return "ntlm";
    default:
        return nullptr;
    }
}

static bool askForAuthenticationHaiku(const std::shared_ptr<WebViewStateHaiku>& state, AuthenticationChallengeProxy& challenge)
{
    const auto& core = challenge.core();
    const auto& space = core.protectionSpace();
    const char* scheme = authenticationSchemeNameHaiku(space.authenticationScheme());
    if (!state || state->closed || !state->asksForAuthentication || !scheme)
        return false;
    static uint64_t lastIdentifier;
    uint64_t identifier = ++lastIdentifier;
    auto url = core.failureResponse().url();
    url.removeCredentials();
    BMessage message(B_WEBKIT_AUTHENTICATION_REQUESTED);
    message.AddUInt64("identifier", identifier);
    message.AddString("url", makeUTF8CString(url.string()).legacyCStringPointer());
    message.AddString("host", makeUTF8CString(space.host()).legacyCStringPointer());
    message.AddInt32("port", space.port());
    message.AddString("realm", makeUTF8CString(space.realm()).legacyCStringPointer());
    message.AddString("scheme", scheme);
    message.AddBool("secure", space.serverType() == ProtectionSpace::ServerType::HTTPS
        || space.serverType() == ProtectionSpace::ServerType::ProxyHTTPS);
    message.AddBool("proxy", space.isProxy());
    message.AddInt32("previous_failures", static_cast<int32>(core.previousFailureCount()));
    addTextHaiku(message, "user", core.proposedCredential().user());
    if (sendToHostHaiku(state, message) != B_OK)
        return false;
    pendingAuthenticationsHaiku().emplace(identifier, PendingAuthenticationHaiku { state, challenge });
    return true;
}

void answerAuthenticationHaiku(uint64_t identifier, AuthenticationAnswerHaiku answer, const String& user, const String& password, bool forSession)
{
    ASSERT(RunLoop::isMain());
    auto pending = pendingAuthenticationsHaiku().extract(identifier);
    if (pending.empty())
        return;
    Ref challenge = pending.mapped().challenge;
    switch (answer) {
    case AuthenticationAnswerHaiku::SignIn:
        challenge->listener().completeChallenge(AuthenticationChallengeDisposition::UseCredential,
            Credential(user, password, forSession ? CredentialPersistence::ForSession : CredentialPersistence::None));
        break;
    case AuthenticationAnswerHaiku::Continue:
        challenge->listener().completeChallenge(AuthenticationChallengeDisposition::PerformDefaultHandling);
        break;
    case AuthenticationAnswerHaiku::Cancel:
        challenge->listener().completeChallenge(AuthenticationChallengeDisposition::Cancel);
        break;
    }
}

// The view's page started another navigation, closed or lost its process:
// the requests that asked are going away, and so must the host's prompts.
static void withdrawAuthenticationsHaiku(const WebViewStateHaiku& state)
{
    Vector<uint64_t> identifiers;
    for (auto& [identifier, pending] : pendingAuthenticationsHaiku()) {
        auto owner = pending.state.lock();
        if (!owner || owner.get() == &state)
            identifiers.append(identifier);
    }
    for (auto identifier : identifiers) {
        auto pending = pendingAuthenticationsHaiku().extract(identifier);
        auto owner = pending.mapped().state.lock();
        Ref { pending.mapped().challenge }->listener().completeChallenge(AuthenticationChallengeDisposition::Cancel);
        if (owner && !owner->closed) {
            BMessage message(B_WEBKIT_AUTHENTICATION_REQUESTED);
            message.AddUInt64("identifier", identifier);
            message.AddBool("withdrawn", true);
            sendToHostHaiku(owner, message);
        }
    }
}

class CloseNavigationClientHaiku final : public API::NavigationClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(CloseNavigationClientHaiku);
public:
    explicit CloseNavigationClientHaiku(std::weak_ptr<WebViewStateHaiku> state) : m_state(std::move(state)) { }

    // A server certificate failed verification (the curl network task asks
    // before it gives up). Certificates the user trusted for the host through
    // BWebKitContext::AllowServerCertificate() proceed; the others are refused
    // and remembered, so that the failed load can tell the host which
    // certificate it was. A server asking for a name and password asks the
    // host when it wants that (B_WEBKIT_AUTHENTICATION_REQUESTED). Every
    // other challenge keeps the default handling.
    void didReceiveAuthenticationChallenge(WebPageProxy& page, AuthenticationChallengeProxy& challenge) override
    {
        const auto& protectionSpace = challenge.core().protectionSpace();
        if (protectionSpace.authenticationScheme() != ProtectionSpace::AuthenticationScheme::ServerTrustEvaluationRequested) {
            if (!askForAuthenticationHaiku(m_state.lock(), challenge))
                challenge.listener().completeChallenge(AuthenticationChallengeDisposition::PerformDefaultHandling);
            return;
        }
        auto state = m_state.lock();
        auto certificate = describeCertificateHaiku(protectionSpace.host(), protectionSpace.certificateInfo());
        // WebDriver's acceptInsecureCerts covers the session's pages (#187).
#if ENABLE(REMOTE_INSPECTOR)
        bool automationAccepts = page.isControlledByAutomation() && automationAcceptsInsecureCertsHaiku();
#else
        bool automationAccepts = false;
        UNUSED_PARAM(page);
#endif
        if (automationAccepts || (state && certificate && state->context
            && state->context->allowsServerCertificate(certificate->host, certificate->sha256))) {
            // The curl task restarts the request when given any non-empty
            // credential for a server trust challenge, accepting only this
            // certificate (its leaf's SHA-256) on the new connection.
            challenge.listener().completeChallenge(AuthenticationChallengeDisposition::UseCredential,
                Credential("accept server trust"_s, emptyString(), CredentialPersistence::None));
            return;
        }
        if (state && certificate) {
            auto& rejected = state->rejectedCertificates;
            rejected.erase(std::remove_if(rejected.begin(), rejected.end(), [&](const auto& item) {
                return equalIgnoringASCIICase(item.host, certificate->host);
            }), rejected.end());
            if (rejected.size() >= 8)
                rejected.erase(rejected.begin());
            rejected.push_back(WTF::move(*certificate));
        }
        challenge.listener().completeChallenge(AuthenticationChallengeDisposition::PerformDefaultHandling);
    }

    void decidePolicyForNavigationAction(WebPageProxy& page, Ref<API::NavigationAction>&& action, Ref<WebFramePolicyListenerProxy>&& listener) override
    {
        const auto& url = action->request().url();
#if ENABLE(WK_WEB_EXTENSIONS)
        // An extension's sign-in window reached its redirect address
        // (identity.launchWebAuthFlow), possibly by a server redirect.
        if (action->targetFrame() && action->targetFrame()->isMainFrame()) {
            if (RefPtr controller = page.webExtensionController(); controller && controller->interceptAuthFlowNavigationHaiku(page.identifier(), url)) {
                listener->ignore();
                return;
            }
        }
#endif
        const bool traceMainFrame = navigationTraceEnabledHaiku() && action->targetFrame() && action->targetFrame()->isMainFrame();
        if (traceMainFrame)
            SUMMIT_NAV_TRACE("navigation policy asked by web process %d (type %d%s): %s", page.legacyMainFrameProcess().processID(),
                static_cast<int>(action->navigationType()), action->isRedirect() ? ", redirect" : "", makeUTF8CString(url.string().left(160)).legacyCStringPointer());
        struct DecisionTrace {
            bool enabled;
            bigtime_t started { system_time() };
            ~DecisionTrace()
            {
                if (enabled)
                    SUMMIT_NAV_TRACE("navigation policy decided in %.1f ms", (system_time() - started) / 1000.0);
            }
        } decisionTrace { traceMainFrame };
        const bool external = url.isValid() && !url.protocolIsInHTTPFamily() && !url.protocolIsFile()
            && !url.protocolIsAbout() && !url.protocolIsData() && !url.protocolIsBlob()
            && !url.protocolIsJavaScript() && !url.protocolIs("webkit-extension"_s) && !url.protocolIs("chrome-extension"_s) && !url.protocolIs("moz-extension"_s)
            && !page.urlSchemeHandlerForScheme(url.protocol());
        if (external) {
            // Hand the link to the browser, which validates the source tab
            // and keeps a single native prompt outstanding. "trusted" means a
            // user action asked for it: a click (the gesture survives the
            // redirects of the navigation it started), or a main-frame load
            // the browser itself started (typed, or opened from another
            // application) and its server redirects, such as an OAuth
            // callback to an application's scheme. A main-frame navigation
            // a script started by itself still reaches the browser, which
            // asks every time; frames without a gesture are only reported.
            if (auto state = m_state.lock(); state && !state->closed) {
                const bool mainFrame = action->targetFrame() && action->targetFrame()->isMainFrame();
                RefPtr navigation = action->mainFrameNavigation();
                const bool clientNavigation = mainFrame && navigation
                    && state->nativeNavigationIdentifier == navigation->navigationID();
                const bool gesture = action->isProcessingUserGesture();
                BMessage message(B_WEBKIT_SCHEME_OPEN_REQUESTED);
                auto cleanURL = url;
                cleanURL.removeCredentials();
                message.AddString("url", makeUTF8CString(cleanURL.string()).legacyCStringPointer());
                message.AddString("source_url", makeUTF8CString(page.pageLoadState().activeURL().string()).legacyCStringPointer());
                message.AddString("committed_url", makeUTF8CString(page.pageLoadState().url().string()).legacyCStringPointer());
                message.AddBool("user_gesture", gesture);
                message.AddBool("trusted", gesture || clientNavigation);
                message.AddBool("main_frame", mainFrame);
                message.AddBool("redirect", action->isRedirect());
                sendToHostHaiku(state, message);
            }
            listener->ignore();
            return;
        }
        if (action->navigationType() == NavigationType::LinkClicked
            && (action->mouseButton() == WebMouseEventButton::Middle || action->modifiers().contains(WebEventModifier::ControlKey))) {
            // A middle click or Command-click on a link opens it in a new tab
            // (the host decides); the page itself stays where it is.
            if (auto state = m_state.lock(); state && !state->closed && action->request().url().isValid()) {
                BMessage message(B_WEBKIT_LINK_OPEN_REQUESTED);
                message.AddString("url", makeUTF8CString(action->request().url().string()).legacyCStringPointer());
                message.AddInt32("modifiers", nativeModifiersHaiku(action->modifiers()));
                message.AddInt32("button", nativeButtonHaiku(action->mouseButton()));
                if (sendToHostHaiku(state, message) == B_OK) {
                    listener->ignore();
                    return;
                }
            }
        }
#if USE(SUMMIT)
        // The host's navigation filter (#324 tracking parameters, #326
        // tracking redirects): a main-frame GET navigation over http(s) may
        // be replaced by another address before its request is sent.
        if (auto state = m_state.lock(); state && !state->closed && state->context && state->context->navigationFilter()
            && action->targetFrame() && action->targetFrame()->isMainFrame() && url.protocolIsInHTTPFamily()
            && !page.isControlledByAutomation() && action->navigationType() != NavigationType::FormResubmitted
            && action->navigationType() != NavigationType::BackForward && action->navigationType() != NavigationType::Reload) {
            // Form submissions are only reported (the user acted on the page).
            const bool formSubmission = action->navigationType() == NavigationType::FormSubmitted;
            const bool get = equalLettersIgnoringASCIICase(action->request().httpMethod(), "get"_s);
            RefPtr navigation = action->mainFrameNavigation();
            const bool browserInitiated = !action->isRedirect() && navigation && state->nativeNavigationIdentifier == navigation->navigationID();
            String source;
            if (action->isRedirect())
                source = action->data().redirectResponse.url().string();
            else if (!browserInitiated) {
                if (RefPtr sourceFrame = action->sourceFrame(); sourceFrame && !sourceFrame->request().url().isEmpty())
                    source = sourceFrame->request().url().string();
                else
                    source = page.pageLoadState().url().string();
            }
            const auto urlText = makeUTF8CString(url.string());
            const auto sourceText = makeUTF8CString(source);
            BWebKitNavigationFilterRequest request { urlText.legacyCStringPointer(), sourceText.legacyCStringPointer(), action->isRedirect(), browserInitiated,
                action->isProcessingUserGesture(), BMessenger(), formSubmission };
            {
                std::lock_guard guard(state->mutex);
                request.view = state->view;
            }
            std::string replacement;
            if (state->context->navigationFilter()->FilterNavigation(request, replacement) && !replacement.empty() && get && !formSubmission) {
                URL replacementURL { String::fromUTF8(replacement.c_str()) };
                if (replacementURL.isValid() && replacementURL != url && (replacementURL.protocolIsInHTTPFamily())) {
                    SUMMIT_NAV_TRACE("navigation filtered: %s -> %s", makeUTF8CString(url.string().left(160)).legacyCStringPointer(),
                        makeUTF8CString(replacementURL.string().left(160)).legacyCStringPointer());
                    listener->ignore();
                    auto newRequest = action->request();
                    newRequest.setURL(WTF::move(replacementURL));
                    // A skipped redirector does not learn where the user
                    // came from, nor does the destination (Brave drops the
                    // referrer with the redirector).
                    if (newRequest.url().host() != url.host() || !protocolHostAndPortAreEqual(newRequest.url(), url))
                        newRequest.clearHTTPReferrer();
                    RunLoop::mainSingleton().dispatch([weakPage = WeakPtr { page }, newRequest = WTF::move(newRequest)]() mutable {
                        if (RefPtr page = weakPage.get(); page && !page->isClosed())
                            page->loadRequest(WTF::move(newRequest));
                    });
                    return;
                }
            }
        }
#endif
        if (action->targetFrame() && action->targetFrame()->isMainFrame() && url.protocolIsInHTTPFamily()) {
            // A site on the host's list of fraudulent and malicious sites
            // (Summit #150): its request is never made, and the host shows a
            // warning where the page would be. Like an external scheme, the
            // navigation is not tracked as a load.
            if (auto reason = blockedNavigationReasonHaiku(url); !reason.empty()) {
                if (traceMainFrame)
                    SUMMIT_NAV_TRACE("navigation blocked by the host (%s)", reason.c_str());
                if (auto state = m_state.lock(); state && !state->closed) {
                    BMessage message(B_WEBKIT_NAVIGATION_BLOCKED);
                    auto cleanURL = url;
                    cleanURL.removeCredentials();
                    message.AddString("url", makeUTF8CString(cleanURL.string()).legacyCStringPointer());
                    message.AddString("reason", reason.c_str());
                    message.AddString("source_url", makeUTF8CString(page.pageLoadState().activeURL().string()).legacyCStringPointer());
                    message.AddBool("redirect", action->isRedirect());
                    sendToHostHaiku(state, message);
                }
                listener->ignore();
                return;
            }
        }
        if (auto state = m_state.lock(); state && action->targetFrame() && action->targetFrame()->isMainFrame()) {
            // LoadURL/back/forward/reload already advanced the generation when
            // issued. Their delayed policy callback must not cancel a close
            // requested in the meantime. Page-initiated requests still count
            // here; provisional starts and document commits are also tracked.
            RefPtr navigation = action->mainFrameNavigation();
            if (!navigation || state->nativeNavigationIdentifier != navigation->navigationID())
                navigationChangedHaiku(state);
            trackLoadHaiku(state, navigation.get());
#if ENABLE(WK_WEB_EXTENSIONS)
            const auto& requiredBaseURL = page.configuration().requiredWebExtensionBaseURL();
            if (!requiredBaseURL.isEmpty() && !protocolHostAndPortAreEqual(requiredBaseURL, action->request().url())) {
                // Extensions send their pages to web pages (1Password opens its sign-in page
                // this way). Browsers then show that page in the same tab, so ask the host to.
                if (action->request().url().protocolIsInHTTPFamily()) {
                    BMessage message(B_WEBKIT_EXTERNAL_NAVIGATION_REQUESTED);
                    {
                        std::lock_guard guard(state->mutex);
                        message.AddMessenger("view", state->view);
                    }
                    message.AddString("url", makeUTF8CString(action->request().url().string()).legacyCStringPointer());
                    if (state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) == B_OK) {
                        listener->ignore();
                        return;
                    }
                }
                failLoadHaiku(state, action->request().url(), ResourceError("WebExtensionNavigationError"_s,
                    B_NOT_ALLOWED, action->request().url(), "This view can only display pages belonging to its extension."_s), true);
                listener->ignore();
                return;
            }
#endif
        }
        // The host's autoplay and pop-up choices for the page's site
        // (BWebKitContext::SetSitePermission "autoplay" and "popups").
        std::optional<WebsiteAutoplayPolicy> autoplay;
        std::optional<WebsitePopUpPolicy> popUps;
        // Summit's content blocker is off for a site the user excepted
        // ("content-blocker"): the page and its frames load everything.
        bool contentBlockerOff = false;
#if USE(SUMMIT)
        // Summit's shields for the site (#319, #337): the blocking level
        // ("content-blocker" 1 Standard, 2 Aggressive; "*" the default),
        // cookie notices and the other annoyances shown ("cookie-notices",
        // "annoyances" 0), scripts off ("javascript" 0), HTTPS only
        // ("https-only" 1).
        int32_t blockingLevel = 1;
        bool cookieNoticesShown = false, annoyancesShown = false, scriptsOff = false, httpsOnly = false;
#endif
        // Fingerprinting protection ("fingerprinting", #322, #323): WebKit's
        // fingerprinting protections for the page, with the noise salt of
        // its site in this context. Never for WebDriver sessions, whose
        // tests compare exact pixels and values.
        std::optional<uint64_t> fingerprintingSalt;
        if (auto state = m_state.lock(); state && state->context && action->targetFrame() && action->targetFrame()->isMainFrame()
            && action->request().url().protocolIsInHTTPFamily()) {
            if (!page.isControlledByAutomation())
                fingerprintingSalt = state->context->fingerprintingSaltFor(action->request().url());
            const auto origin = SecurityOrigin::create(action->request().url())->toString();
            if (auto value = state->context->sitePolicy("autoplay"_s, origin))
                autoplay = *value >= 2 ? WebsiteAutoplayPolicy::Deny : *value == 1 ? WebsiteAutoplayPolicy::AllowWithoutSound : WebsiteAutoplayPolicy::Allow;
            if (auto value = state->context->sitePolicy("popups"_s, origin))
                popUps = *value > 0 ? WebsitePopUpPolicy::Allow : WebsitePopUpPolicy::Default;
            contentBlockerOff = state->context->contentBlockerOffFor(action->request().url().host().toString());
#if USE(SUMMIT)
            const auto host = action->request().url().host().toString();
            auto policyFor = [&](ASCIILiteral name) -> std::optional<int32_t> {
                if (auto value = state->context->sitePolicyForHost(name, host))
                    return value;
                return state->context->sitePolicy(name, "*"_s);
            };
            if (auto value = policyFor("content-blocker"_s))
                blockingLevel = *value;
            contentBlockerOff = !blockingLevel;
            cookieNoticesShown = policyFor("cookie-notices"_s) == 0;
            annoyancesShown = policyFor("annoyances"_s) == 0;
            scriptsOff = state->context->sitePolicyForHost("javascript"_s, host) == 0;
            httpsOnly = state->context->sitePolicyForHost("https-only"_s, host) == 1;
#endif
        }
        // WebDriver sessions' pages open pop-ups without a click, as Safari's
        // do, so harnesses and tests that open windows do not stall (#187);
        // their frames too (Safari's automation allows it page-wide): a test
        // in a cross-site frame opens a window of its site to set a cookie
        // (storage-access-api, #257).
        if (page.isControlledByAutomation() && action->targetFrame())
            popUps = WebsitePopUpPolicy::Allow;
        RefPtr<API::WebsitePolicies> policies;
        if (autoplay || popUps) {
            policies = page.configuration().defaultWebsitePolicies().copy();
            if (autoplay)
                policies->setAutoplayPolicy(*autoplay);
            if (popUps)
                policies->setPopUpPolicy(*popUps);
        }
#if ENABLE(CONTENT_EXTENSIONS)
#if USE(SUMMIT)
        // The lists a main-frame navigation leaves off: every one when the
        // blocker is off for the site; at Standard the "-aggressive" ones
        // and the marker that tells WebCore to spare the site's own
        // requests (ContentExtensionsBackend's Summit pass); the cookie
        // notice and annoyance groups where the user shows them. Frames and
        // subresources follow the main frame's choice.
        if (action->targetFrame() && action->targetFrame()->isMainFrame() && action->request().url().protocolIsInHTTPFamily()
            && !ContentBlockerHaiku::singleton().activeIdentifiers().isEmpty()) {
            HashSet<String> off;
            for (auto& identifier : ContentBlockerHaiku::singleton().activeIdentifiers()) {
                if (contentBlockerOff || (blockingLevel < 2 && identifier.endsWith("-aggressive"_s))
                    || (cookieNoticesShown && identifier.startsWith("summit-cookies-"_s))
                    || (annoyancesShown && identifier.startsWith("summit-annoyances-"_s)))
                    off.add(identifier);
            }
            if (!contentBlockerOff && blockingLevel < 2)
                off.add(ContentBlockerHaiku::standardLevelMarker());
            if (!policies)
                policies = page.configuration().defaultWebsitePolicies().copy();
            policies->setContentExtensionEnablement({ ContentExtensionDefaultEnablement::Enabled, WTF::move(off) });
        }
        // CNAME uncloaking in the network process follows the blocker (#341).
        if (action->targetFrame() && action->targetFrame()->isMainFrame() && action->request().url().protocolIsInHTTPFamily())
            NetworkProcessProxy::setCloakedTrackerCheckHaiku(page.identifier(), !contentBlockerOff);
#else
        if (contentBlockerOff && !ContentBlockerHaiku::singleton().activeIdentifiers().isEmpty()) {
            if (!policies)
                policies = page.configuration().defaultWebsitePolicies().copy();
            HashSet<String> off;
            for (auto& identifier : ContentBlockerHaiku::singleton().activeIdentifiers())
                off.add(identifier);
            policies->setContentExtensionEnablement({ ContentExtensionDefaultEnablement::Enabled, WTF::move(off) });
        }
#endif
#endif
#if USE(SUMMIT)
        if (scriptsOff || httpsOnly) {
            if (!policies)
                policies = page.configuration().defaultWebsitePolicies().copy();
            if (scriptsOff)
                policies->setAllowsContentJavaScript(AllowsContentJavaScript::No);
            if (httpsOnly) {
                policies->setAdvancedPrivacyProtections(policies->advancedPrivacyProtections() | AdvancedPrivacyProtections::HTTPSOnly);
                policies->setHTTPSByDefault(HTTPSByDefaultMode::UpgradeWithUserMediatedFallback);
            }
        }
        // Global Privacy Control (#325): navigator.globalPrivacyControl and
        // the header of the page's own loads.
        if (auto state = m_state.lock(); state && state->context && state->context->sendsGlobalPrivacyControl()
            && action->targetFrame() && action->targetFrame()->isMainFrame()) {
            if (!policies)
                policies = page.configuration().defaultWebsitePolicies().copy();
            policies->setGlobalPrivacyControlEnabled(true);
        }
        if (fingerprintingSalt) {
            if (!policies)
                policies = page.configuration().defaultWebsitePolicies().copy();
            // ScriptTrackingPrivacy: the scripts of known fingerprinters
            // (BWebKitContext::SetFingerprintingScriptHosts) lose canvas,
            // audio, screen and the other WebKit script-tracking categories.
            policies->setAdvancedPrivacyProtections(policies->advancedPrivacyProtections()
                | AdvancedPrivacyProtections::FingerprintingProtections | AdvancedPrivacyProtections::ScriptTrackingPrivacy);
            policies->setNoiseInjectionHashSalt(*fingerprintingSalt);
        }
#endif
#if ENABLE(WK_WEB_EXTENSIONS)
        // Tell the loads of this navigation where each extension may redirect
        // or modify requests (its host permissions), as Cocoa does.
        if (RefPtr controller = page.webExtensionController()) {
            if (!policies)
                policies = page.configuration().defaultWebsitePolicies().copy();
            controller->updateWebsitePoliciesForNavigation(*policies, action.get());
        }
#endif
        if (policies) {
            listener->use(policies.get());
            return;
        }
        listener->use();
    }

    void decidePolicyForNavigationResponse(WebPageProxy& page, Ref<API::NavigationResponse>&& navigation, Ref<WebFramePolicyListenerProxy>&& listener) override
    {
        const auto& response = navigation->response();
        if (navigation->frame().isMainFrame())
            SUMMIT_NAV_TRACE("response policy asked (status %d, %s, web process %d)", response.httpStatusCode(), makeUTF8CString(response.mimeType()).legacyCStringPointer(),
                page.provisionalPageProxy() ? page.provisionalPageProxy()->process().processID() : page.legacyMainFrameProcess().processID());
        // A frame inside the page only downloads what the server marks as an
        // attachment, and not an empty one. Its other content that cannot be
        // shown is dropped, as other browsers do: advertising pages load
        // hidden frames from user-sync addresses that answer with an empty
        // body of no known type, and every one of them became an empty file
        // in Downloads (for example on xbitlabs.com).
        // An empty one is dropped, not shown: an attachment never becomes
        // the frame's document (#191: committing it blanked the frame, and
        // the Navigation API saw the download as a navigation).
        const bool mainFrame = navigation->frame().isMainFrame();
        const bool attachment = response.isAttachment();
#if USE(SUMMIT)
        // The site's onion service (Onion-Location, #331): honoured only on
        // a main-frame https response, with an http(s) .onion address.
        if (mainFrame && response.url().protocolIs("https"_s) && !response.url().host().endsWithIgnoringASCIICase(".onion"_s)) {
            auto value = response.httpHeaderField("Onion-Location"_s).trim(isASCIIWhitespace<char16_t>);
            URL onion { value };
            if (!value.isEmpty() && onion.isValid() && onion.protocolIsInHTTPFamily() && onion.host().endsWithIgnoringASCIICase(".onion"_s)
                && !onion.hasCredentials()) {
                if (auto state = m_state.lock(); state && !state->closed) {
                    BMessage message(B_WEBKIT_ONION_LOCATION);
                    {
                        std::lock_guard guard(state->mutex);
                        message.AddMessenger("view", state->view);
                    }
                    message.AddString("url", makeUTF8CString(response.url().string()).legacyCStringPointer());
                    message.AddString("onion", makeUTF8CString(onion.string()).legacyCStringPointer());
                    state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
                }
            }
        }
#endif
        if (response.httpStatusCode() == 204 || response.httpStatusCode() == 205)
            listener->use();
        else if (attachment && !mainFrame && !response.expectedContentLength())
            listener->ignore();
        else if (navigation->request().url().protocolIsInHTTPFamily()
            && (attachment || (mainFrame && !navigation->canShowMIMEType())))
            listener->download();
        else if (navigation->canShowMIMEType())
            listener->use();
        else
            listener->ignore();
    }

    // The host shows what happened to the page and reloads it when the
    // user asks (WebKit would otherwise reload it by itself, once).
    bool processDidTerminate(WebPageProxy&, ProcessTerminationReason reason) override
    {
        auto state = m_state.lock();
        if (!state || state->closed)
            return true;
        withdrawAuthenticationsHaiku(*state);
        const char* name = "exited";
        switch (reason) {
        case ProcessTerminationReason::Crash:
        case ProcessTerminationReason::NonMainFrameWebContentProcessCrash:
            name = "crash";
            break;
        case ProcessTerminationReason::ExceededMemoryLimit:
            name = "memory";
            break;
        case ProcessTerminationReason::ExceededCPULimit:
            name = "cpu";
            break;
        case ProcessTerminationReason::RequestedByClient:
            name = "stopped";
            break;
        case ProcessTerminationReason::Unresponsive:
            name = "unresponsive";
            break;
        default:
            break;
        }
        BMessage message(B_WEBKIT_PROCESS_EXITED);
        message.AddString("reason", name);
        sendToHostHaiku(state, message);
        return true;
    }

    void renderingProgressDidChange(WebPageProxy& page, OptionSet<WebCore::LayoutMilestone> milestones) override
    {
        if (milestones.contains(WebCore::LayoutMilestone::DidFirstLayout))
            SUMMIT_NAV_TRACE("first layout");
        if (milestones.contains(WebCore::LayoutMilestone::DidFirstVisuallyNonEmptyLayout)) {
            SUMMIT_NAV_TRACE("first visually non-empty layout");
            // The page is on its way: get the next process ready without
            // waiting for its load to finish, which can take many seconds.
            prewarmWebProcessHaiku(page, false);
        }
        if (milestones.contains(WebCore::LayoutMilestone::DidFirstMeaningfulPaint))
            SUMMIT_NAV_TRACE("first meaningful paint");
    }

    void processDidBecomeUnresponsive(WebPageProxy&) override { notifyResponsiveness(false); }
    void processDidBecomeResponsive(WebPageProxy&) override { notifyResponsiveness(true); }

    void navigationActionDidBecomeDownload(WebPageProxy&, API::NavigationAction&, DownloadProxy& download) override { registerDownload(download); }
    void navigationResponseDidBecomeDownload(WebPageProxy&, API::NavigationResponse&, DownloadProxy& download) override { registerDownload(download); }
    void contextMenuDidCreateDownload(WebPageProxy&, DownloadProxy& download) override { registerDownload(download); }

    void didStartProvisionalNavigation(WebPageProxy& page, const ResourceRequest& request, API::Navigation* navigation, API::Object*) override
    {
        if (RefPtr provisional = page.provisionalPageProxy())
            SUMMIT_NAV_TRACE("provisional load started in new web process %d (was %d): %s", provisional->process().processID(),
                page.legacyMainFrameProcess().processID(), makeUTF8CString(request.url().string().left(160)).legacyCStringPointer());
        else
            SUMMIT_NAV_TRACE("provisional load started in web process %d: %s", page.legacyMainFrameProcess().processID(), makeUTF8CString(request.url().string().left(160)).legacyCStringPointer());
        if (auto state = m_state.lock()) {
            withdrawAuthenticationsHaiku(*state);
            navigationChangedHaiku(state);
            if (navigation)
                trackLoadHaiku(state, navigation);
            else if (!page.pageLoadState().pendingAPIRequest().navigationID) {
                // Some back/forward-cache loads have no Navigation object.
                // Invalidate older IDs; only a matching committed document
                // can identify their terminal callbacks below.
                beginUnidentifiedLoadHaiku(state);
                notifyLoadStateHaiku(state);
            }
        }
    }

    void didCommitNavigation(WebPageProxy& page, API::Navigation* navigation, API::Object*) override
    {
        if (navigationTraceEnabledHaiku()) {
            ++navigationTraceCommitsHaiku()[page.identifier().toUInt64()];
            SUMMIT_NAV_TRACE("committed in web process %d", page.legacyMainFrameProcess().processID());
        }
        if (auto state = m_state.lock(); state && matchesLoadHaiku(*state, navigation))
            state->load.committed = true;
        if (auto state = m_state.lock())
            state->blockedRequests = 0;
#if USE(SUMMIT)
        // The page's address was upgraded to HTTPS (HTTPS-first or the
        // site's HTTPS-only choice, #342).
        if (auto state = m_state.lock(); state && navigation) {
            const auto& original = navigation->originalRequest().url();
            const auto& current = navigation->currentRequest().url();
            if (original.protocolIs("http"_s) && current.protocolIs("https"_s) && original.host() == current.host())
                sendProtectionEventHaiku(*state, "https"_s, current, { }, "document"_s, { }, current);
        }
#endif
    }

#if ENABLE(CONTENT_EXTENSIONS)
#if USE(SUMMIT)
    // What Summit's lists did on the page (#319): to the view's target, one
    // B_WEBKIT_PROTECTION_EVENT each; WebCore's Summit pass adds the
    // request's type ("summit:type:"), a cookie notice hidden
    // ("summit:hidden") and a cloaked tracker ("summit:cloaked:<cname>").
    void contentRuleListNotification(WebPageProxy& page, URL&& url, ContentRuleListResults&& results) override
    {
        auto state = m_state.lock();
        if (!state)
            return;
        bool counted = false;
        for (auto& [identifier, result] : results.results) {
            // Not an extension's list ("summit-pkg-…" identifiers).
            if (!identifier.startsWith("summit-"_s) || identifier.startsWith("summit-pkg-"_s))
                continue;
            String kind, type, cname;
            for (auto& notification : result.notifications) {
                if (notification.startsWith("summit:type:"_s))
                    type = notification.substring(12);
                else if (notification == "summit:hidden"_s)
                    kind = "hidden"_s;
                else if (notification == "summit:cookies"_s)
                    kind = "cookies"_s;
                else if (notification.startsWith("summit:cloaked:"_s)) {
                    kind = "cloaked"_s;
                    cname = notification.substring(15);
                }
            }
            if (kind.isEmpty())
                kind = result.redirected ? "redirected"_s : result.blockedLoad ? "blocked"_s : String();
            if (kind.isEmpty())
                continue;
            if (kind != "hidden"_s && kind != "cookies"_s && !counted) {
                ++state->blockedRequests;
                counted = true;
            }
            // The network process's events name no list.
            bool fromNetworkProcess = identifier.startsWith("summit-network-"_s) && (kind == "cloaked"_s || kind == "cookies"_s);
            sendProtectionEventHaiku(*state, kind, url, fromNetworkProcess ? String() : identifier, type, cname, URL { page.currentURL() });
        }
    }
#else
    // A request Summit's content blocker stopped (extensions' lists are not
    // counted): the page's count for the host's diagnostics.
    void contentRuleListNotification(WebPageProxy&, URL&&, ContentRuleListResults&& results) override
    {
        for (auto& result : results.results) {
            if (result.second.blockedLoad && ContentBlockerHaiku::isBrowserList(result.first)) {
                if (auto state = m_state.lock())
                    ++state->blockedRequests;
                return;
            }
        }
    }
#endif
#endif

    void didCommitLoadForFrame(WebPageProxy& page, ResourceRequest&&, FrameInfoData&& frame) override
    {
#if ENABLE(WEBUSB)
        if (auto state = m_state.lock(); state && state->context) {
            ++state->usbGeneration;
            state->context->usb()->cancelPage(page.identifier().toUInt64());
        }
#endif
#if ENABLE(WEB_BLUETOOTH)
        if (auto state = m_state.lock(); state && state->context) {
            ++state->bluetoothGeneration;
            state->context->bluetooth()->cancelPage(page.identifier().toUInt64());
        }
#endif
#if ENABLE(WEB_AUTHN)
        // Passkey requests of the document that went (a conditional one
        // waiting in its sign-in field) end with it.
        withdrawPasskeyRequestsHaiku(page, frame.frameID, isMainFrameHaiku(frame, &page));
#endif
        if (!isMainFrameHaiku(frame, &page))
            return;
        ScreenAwakeRequestsHaiku::singleton().forgetPage(page);
        if (auto state = m_state.lock()) {
            state->documentIdentifier = frame.documentID ? std::optional { *frame.documentID } : std::nullopt;
            navigationChangedHaiku(state);
            if (!state->load.identified)
                state->load.committed = true;
        }
    }

    void didFailProvisionalNavigationWithError(WebPageProxy& page, FrameInfoData&& frame,
        API::Navigation* navigation, const URL& requestURL, const ResourceError& error, API::Object*) override
    {
        if (isMainFrameHaiku(frame, &page))
            SUMMIT_NAV_TRACE("provisional load failed (%d %s)", error.errorCode(), makeUTF8CString(error.localizedDescription()).legacyCStringPointer());
        if (auto state = m_state.lock(); state && isMainFrameHaiku(frame, &page) && matchesLoadHaiku(*state, navigation))
            failLoadHaiku(state, requestURL, error, true, &navigation->currentRequest());
        // An uncommitted failure without a Navigation ID has no document
        // identity. Do not attribute it to a newer same-URL request.
    }

    void didFailNavigationWithError(WebPageProxy& page, const FrameInfoData& frame,
        API::Navigation* navigation, const URL& requestURL, const ResourceError& error, API::Object*) override
    {
        if (auto state = m_state.lock(); state && isMainFrameHaiku(frame, &page)
            && (matchesLoadHaiku(*state, navigation) || (!navigation && matchesUnidentifiedDocument(*state, page, frame))))
            failLoadHaiku(state, requestURL, error, false, navigation ? &navigation->currentRequest() : nullptr);
    }

    void didFinishNavigation(WebPageProxy& page, API::Navigation* navigation, API::Object*) override
    {
        SUMMIT_NAV_TRACE("load finished");
        if (auto state = m_state.lock(); state && matchesLoadHaiku(*state, navigation))
            finishLoadHaiku(state, page);
        prewarmWebProcessHaiku(page, false);
    }

    void didFinishLoadForFrame(WebPageProxy& page, ResourceRequest&&, FrameInfoData&& frame) override
    {
        if (auto state = m_state.lock(); state && matchesUnidentifiedDocument(*state, page, frame))
            finishLoadHaiku(state, page);
    }

    void didSameDocumentNavigation(WebPageProxy& page, API::Navigation* navigation, SameDocumentNavigationType, API::Object*) override
    {
        if (auto state = m_state.lock()) {
            navigationChangedHaiku(state, NavigationKindHaiku::SameDocument);
            // Anchor callbacks carry the existing DocumentLoader's navigation
            // ID, rather than the new UI API request's ID. Match only an
            // explicitly requested fragment within that unchanged document.
            bool requestedFragment = state->load.pending && state->load.sameDocumentIdentifier
                && state->load.sameDocumentIdentifier == state->documentIdentifier
                && state->load.sameDocumentURL == page.pageLoadState().url().string();
            if (matchesLoadHaiku(*state, navigation) || requestedFragment
                || (!state->load.pending && !page.pageLoadState().pendingAPIRequest().navigationID)) {
                // Fragment/history API navigation succeeds without a main
                // resource load, but still updates the address and history.
                beginUnidentifiedLoadHaiku(state);
                finishLoadHaiku(state, page);
            }
        }
    }

private:
    void notifyResponsiveness(bool responsive)
    {
        if (auto state = m_state.lock(); state && !state->closed) {
            BMessage message(B_WEBKIT_RESPONSIVENESS_CHANGED);
            message.AddBool("responsive", responsive);
            sendToHostHaiku(state, message);
        }
    }

    void registerDownload(DownloadProxy& download)
    {
        if (auto state = m_state.lock(); state && state->context) {
            BMessenger view;
            {
                std::lock_guard guard(state->mutex);
                view = state->view;
            }
            state->context->downloads()->registerDownload(download, view);
        }
    }

    static bool matchesUnidentifiedDocument(const WebViewStateHaiku& state,
        WebPageProxy& page, const FrameInfoData& frame)
    {
        return !state.closed && state.load.pending && !state.load.identified && state.load.committed
            && isMainFrameHaiku(frame, &page) && frame.documentID && state.documentIdentifier
            && *frame.documentID == *state.documentIdentifier
            && !page.pageLoadState().pendingAPIRequest().navigationID
            && page.pageLoadState().provisionalURL().isEmpty();
    }

    const std::weak_ptr<WebViewStateHaiku> m_state;
};

// Pages opened by window.open() or a link with a target wait here, on the
// main thread, until the host makes a view for them (or declines).
struct PendingNewPageHaiku {
    Ref<API::PageConfiguration> configuration;
    CompletionHandler<void(RefPtr<WebPageProxy>&&)> completion;
};

static std::unordered_map<uint64_t, std::unique_ptr<PendingNewPageHaiku>>& pendingNewPagesHaiku()
{
    static NeverDestroyed<std::unordered_map<uint64_t, std::unique_ptr<PendingNewPageHaiku>>> pages;
    return pages.get();
}

static std::unique_ptr<PendingNewPageHaiku> takeNewPageHaiku(uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    auto found = pendingNewPagesHaiku().find(identifier);
    if (found == pendingNewPagesHaiku().end())
        return nullptr;
    auto pending = std::move(found->second);
    pendingNewPagesHaiku().erase(found);
    return pending;
}

void declineNewPageHaiku(uint64_t identifier)
{
    if (auto pending = takeNewPageHaiku(identifier))
        pending->completion(nullptr);
}

void openNewPageHaiku(std::shared_ptr<WebViewStateHaiku> state, uint64_t identifier, const BMessage& initialSettings)
{
    ASSERT(RunLoop::isMain());
    auto pending = takeNewPageHaiku(identifier);
    if (state->closed) {
        if (pending)
            pending->completion(nullptr);
        return;
    }
    if (!pending) {
        // The opener went away first: an ordinary empty page.
        state->client = WebView::create(state, &initialSettings);
        return;
    }
    Ref view = WebView::createWithConfiguration(state, WTF::move(pending->configuration), &initialSettings);
    state->client = view.ptr();
    RefPtr page = view->page();
    pending->completion(WTF::move(page));
}

// Loads one favicon per main-frame document and hands its bytes to the host,
// which decodes, caches and draws it. WebCore offers every <link rel=icon>
// (and /favicon.ico when a page names none); the host only needs the one
// closest to tab size in a format the Translation Kit can read, or an SVG
// one (which Summit draws itself) when the page offers nothing else.
class IconLoadingClientHaiku final : public API::IconLoadingClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(IconLoadingClientHaiku);
public:
    explicit IconLoadingClientHaiku(std::weak_ptr<WebViewStateHaiku> state) : m_state(std::move(state)) { }

    void getLoadDecisionForIcons(const Vector<std::pair<WebKit::CallbackID, WebCore::LinkIcon>>& icons, CompletionHandler<void(HashSet<WebKit::CallbackID>&&)>&& completionHandler) override
    {
        std::optional<WebKit::CallbackID> best;
        int bestScore = std::numeric_limits<int>::max();
        for (const auto& [identifier, icon] : icons) {
            if (icon.type != WebCore::LinkIconType::Favicon)
                continue;
            // An .ico without sizes usually holds both 16 and 32 pixel images.
            int score = icon.size ? std::abs(static_cast<int>(*icon.size) - 32) : 8;
            if (icon.size && *icon.size < 16)
                score += 64;
            // Haiku has no SVG translator: last.
            if (icon.mimeType.containsIgnoringASCIICase("svg"_s) || icon.url.path().endsWithIgnoringASCIICase(".svg"_s))
                score = 100000;
            if (score < bestScore) {
                bestScore = score;
                best = identifier;
            }
        }
        HashSet<WebKit::CallbackID> decisions;
        if (best) {
            decisions.add(*best);
            m_pageURL = { };
            if (auto state = m_state.lock()) {
                if (RefPtr client = state->client; client && client->page())
                    m_pageURL = client->page()->pageLoadState().activeURL();
            }
        }
        completionHandler(WTF::move(decisions));
    }

    void iconLoaded(const WebKit::CallbackID&, const WebCore::LinkIcon& icon, API::Data* data) override
    {
        auto state = m_state.lock();
        if (!state || state->closed || !data || data->span().empty() || data->span().size() > 1024 * 1024)
            return;
        BMessage message(B_WEBKIT_ICON_LOADED);
        message.AddString("url", makeUTF8CString(m_pageURL.string()).legacyCStringPointer());
        message.AddString("iconURL", makeUTF8CString(icon.url.string()).legacyCStringPointer());
        message.AddString("mimeType", makeUTF8CString(icon.mimeType).legacyCStringPointer());
        message.AddData("data", B_RAW_TYPE, data->span().data(), data->span().size());
        {
            std::lock_guard guard(state->mutex);
            message.AddMessenger("view", state->view);
        }
        state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
        // Tab.favIconUrl, and changeInfo.favIconUrl when it changes.
        RefPtr client = state->client;
        auto tabs = state->context ? state->context->browserTabs() : nullptr;
        if (client && client->page() && tabs && tabs->tab(client->page()->identifier())) {
            auto identifier = client->page()->identifier();
            auto& extras = tabs->extras(identifier);
            auto iconURL = icon.url.string();
            if (extras.iconURL != iconURL || extras.iconPageURL != m_pageURL.string()) {
                bool changed = extras.iconURL != iconURL;
                extras.iconURL = iconURL;
                extras.iconPageURL = m_pageURL.string();
                if (changed)
                    tabs->tabDidChange(identifier, BrowserTabRegistryHaiku::TabChangeIcon);
            }
        }
    }

private:
    const std::weak_ptr<WebViewStateHaiku> m_state;
    URL m_pageURL;
};

// Moves and resizes the view's window to frame (the UI client's
// windowFrame(): the window's Frame(), a pixel wider and taller since BRects
// are inclusive). The new frame is answered at once; the window follows.
static void setWindowFrameOfViewHaiku(const std::shared_ptr<WebViewStateHaiku>& state, const FloatRect& frame)
{
    auto rect = roundedIntRect(frame);
    if (!state || state->closed || rect.width() < 1 || rect.height() < 1)
        return;
    BMessenger view;
    {
        std::lock_guard guard(state->mutex);
        state->geometry.windowFrame = rect;
        view = state->view;
    }
    BMessage message(viewSetWindowFrameHaiku);
    message.AddRect("frame", BRect(rect.x(), rect.y(), rect.maxX() - 1, rect.maxY() - 1));
    view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

// The storage-access permissions a WebDriver session set, by (top site,
// embedded site): granted or denied (setAutomationStorageAccessHaiku). Main
// thread only.
static HashMap<std::pair<RegistrableDomain, RegistrableDomain>, bool>& automationStorageAccessHaiku()
{
    static NeverDestroyed<HashMap<std::pair<RegistrableDomain, RegistrableDomain>, bool>> permissions;
    return permissions;
}

class JavaScriptUIClientHaiku final : public API::UIClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(JavaScriptUIClientHaiku);
public:
    // Only browser tabs have a host that can open pages. An extension popup
    // has none: what the user opens from it with a link that has a target
    // goes to openInTab (a new browser tab, as in Firefox and Chrome);
    // window.open() without a click is declined.
    JavaScriptUIClientHaiku(std::weak_ptr<WebViewStateHaiku> state, bool hostsNewPages, Function<void(const URL&)>&& openInTab = { })
        : m_state(std::move(state)), m_hostsNewPages(hostsNewPages), m_openInTab(WTF::move(openInTab)) { }

#if ENABLE(WK_WEB_EXTENSIONS)
    // A service worker's client.focus(), which a click on its notification
    // calls (a push message's, Summit #148): the host selects the page's tab
    // and raises its window, with the browser commands of an extension's
    // tabs.update({active}) and windows.update({focused}). Answered at once;
    // the host shows the page right after.
    bool focusFromServiceWorker(WebPageProxy& page) override
    {
        static constexpr uint64_t serviceWorkerCommandOwner = std::numeric_limits<uint64_t>::max() - 1;
        auto state = m_state.lock();
        auto context = state ? state->context : nullptr;
        auto commands = context ? context->browserCommands() : nullptr;
        auto tabs = context ? context->browserTabs() : nullptr;
        auto* client = static_cast<WebView*>(page.pageClient());
        if (!commands || !tabs || !client || client->page() != &page)
            return false;
        auto tab = tabs->tab(page.identifier());
        auto window = tab ? tabs->window(tab->windowIdentifier) : std::nullopt;
        auto view = client->nativeView();
        if (!window || !view.IsValid())
            return false;
        BMessage activate(B_WEBKIT_BROWSER_COMMAND);
        activate.AddUInt32("command", B_WEBKIT_BROWSER_ACTIVATE_TAB);
        activate.AddMessenger("view", view);
        activate.AddUInt64("page_identifier", page.identifier().toUInt64());
        activate.AddMessenger("window", window->messenger);
        activate.AddUInt64("window_identifier", window->identifier);
        commands->request(serviceWorkerCommandOwner, WTF::move(activate), [](BrowserCommandBrokerHaiku::Result&&) { });
        BMessage focus(B_WEBKIT_BROWSER_COMMAND);
        focus.AddUInt32("command", B_WEBKIT_BROWSER_FOCUS_WINDOW);
        focus.AddMessenger("window", window->messenger);
        focus.AddUInt64("window_identifier", window->identifier);
        commands->request(serviceWorkerCommandOwner, WTF::move(focus), [](BrowserCommandBrokerHaiku::Result&&) { });
        return false;
    }
#endif

#if ENABLE(POINTER_LOCK)
    // Element.requestPointerLock() (Summit #143). WebCore asks only from a
    // user gesture in a focused, visible page; the view hides the pointer,
    // keeps it in place and sends movement (BWebKitView::MouseMoved). Escape
    // or the window losing focus ends it (viewPointerUnlockHaiku).
    void requestPointerLock(WebPageProxy* page, CompletionHandler<void(bool)>&& completion) override
    {
        auto state = m_state.lock();
        if (!page || !state || state->closed || !page->isViewFocused()) {
            completion(false);
            return;
        }
        BMessage message(viewPointerLockHaiku);
        message.AddBool("locked", true);
        sendPointerLockHaiku(state, message);
        BMessage notice(B_WEBKIT_POINTER_LOCK_CHANGED);
        notice.AddBool("locked", true);
        sendToHostHaiku(state, notice);
        completion(true);
    }

    void didLosePointerLock(WebPageProxy*) override
    {
        if (auto state = m_state.lock()) {
            BMessage message(viewPointerLockHaiku);
            message.AddBool("locked", false);
            sendPointerLockHaiku(state, message);
            BMessage notice(B_WEBKIT_POINTER_LOCK_CHANGED);
            notice.AddBool("locked", false);
            sendToHostHaiku(state, notice);
        }
    }

    static void sendPointerLockHaiku(const std::shared_ptr<WebViewStateHaiku>& state, BMessage& message)
    {
        BMessenger view;
        {
            std::lock_guard guard(state->mutex);
            view = state->view;
        }
        view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
#endif

    // window.print(): the host shows its print dialog
    // (BWebKitView::DrawPagesForPrinting). The page's script goes on at once.
    void printFrame(WebPageProxy&, WebFrameProxy& frame, const FloatSize&, CompletionHandler<void()>&& completion) override
    {
        if (auto state = m_state.lock(); state && !state->closed && m_hostsNewPages) {
            BMessage message(B_WEBKIT_PRINT_REQUESTED);
            message.AddBool("main_frame", frame.isMainFrame());
            message.AddUInt64("frame_identifier", frame.frameID().toUInt64());
            message.AddUInt64("generation", state->load.generation);
            sendToHostHaiku(state, message);
        }
        completion();
    }

    // WebDriver (WebAutomationSession) checks pointer positions against the
    // window's size and answers Get Window Rect with it. Other pages keep
    // their frame in the web process (SetWindowFrameHaiku).
    void windowFrame(WebPageProxy& page, Function<void(std::optional<FloatRect>)>&& completion) override
    {
        auto state = m_state.lock();
        if (!page.isControlledByAutomation() || !state || state->closed) {
            completion(std::nullopt);
            return;
        }
        WebCore::IntRect frame;
        {
            std::lock_guard guard(state->mutex);
            frame = state->geometry.windowFrame;
        }
        completion(FloatRect(frame));
    }

    // window.resizeTo() and friends move only a pop-up window's (#183), as
    // in other browsers: never a tab's window. The first request is WebCore
    // applying the window features at creation, which the host already did
    // with the new page's window.
    void setWindowFrame(WebPageProxy&, const FloatRect& frame) override
    {
        auto state = m_state.lock();
        if (!state || state->closed || !state->scriptSizedWindow)
            return;
        if (!std::exchange(state->windowFeaturesApplied, true))
            return;
        setWindowFrameOfViewHaiku(state, frame);
    }

    void createNewPage(WebPageProxy& page, Ref<API::PageConfiguration>&& configuration, Ref<API::NavigationAction>&& action, CompletionHandler<void(RefPtr<WebPageProxy>&&)>&& completion) override
    {
        auto state = m_state.lock();
        if (!m_hostsNewPages || !state || state->closed) {
            if (!m_hostsNewPages && m_openInTab && state && !state->closed && action->isProcessingUserGesture())
                m_openInTab(action->request().url());
            completion(nullptr);
            return;
        }
        // A WebDriver-controlled page's pop-ups are the session's too, as the
        // GTK port's related views are (#187).
        if (page.isControlledByAutomation())
            configuration->setControlledByAutomation(true);
        static uint64_t lastIdentifier;
        const uint64_t identifier = ++lastIdentifier;
        BMessage message(B_WEBKIT_NEW_PAGE_REQUESTED);
        message.AddUInt64("identifier", identifier);
        message.AddString("url", makeUTF8CString(action->request().url().string()).legacyCStringPointer());
        const auto& features = configuration->windowFeatures();
        message.AddBool("popup", features && features->wantsPopup());
        message.AddBool("user_gesture", action->isProcessingUserGesture());
        message.AddInt32("modifiers", nativeModifiersHaiku(action->modifiers()));
        message.AddInt32("button", nativeButtonHaiku(action->mouseButton()));
#if ENABLE(WK_WEB_EXTENSIONS)
        // A container page's new page is of its container: the host makes the
        // view with that container's context.
        if (auto* store = configuration->websiteDataStoreIfExists()) {
            if (auto container = webExtensionContainerIdentifier(store->sessionID()))
                message.AddUInt32("container", *container);
        }
#endif
        if (features && features->width && features->height) {
            message.AddFloat("width", *features->width);
            message.AddFloat("height", *features->height);
            if (features->x && features->y) {
                message.AddFloat("x", *features->x);
                message.AddFloat("y", *features->y);
            }
        }
        pendingNewPagesHaiku().emplace(identifier, std::make_unique<PendingNewPageHaiku>(PendingNewPageHaiku { WTF::move(configuration), WTF::move(completion) }));
        if (sendToHostHaiku(state, message) != B_OK)
            declineNewPageHaiku(identifier);
    }

    void mouseDidMoveOverElement(WebPageProxy&, const WebHitTestResultData& data, OptionSet<WebEventModifier>) override
    {
        auto state = m_state.lock();
        if (!state || state->closed || data.absoluteLinkURL == m_hoveredLink)
            return;
        m_hoveredLink = data.absoluteLinkURL;
        BMessage message(B_WEBKIT_LINK_HOVERED);
        message.AddString("url", makeUTF8CString(m_hoveredLink).legacyCStringPointer());
        addTextHaiku(message, "title", data.linkTitle);
        sendToHostHaiku(state, message);
    }

    void runJavaScriptAlert(WebPageProxy& page, const String& message, WebFrameProxy*, FrameInfoData&& frame, Function<void()>&& completion) override
    {
        show(page, JavaScriptDialogKindHaiku::Alert, message, { }, frame, dialogCompletionOnMainHaiku(
            [completion = WTF::move(completion)](bool, const std::string&) { completion(); }));
    }

    void runJavaScriptConfirm(WebPageProxy& page, const String& message, WebFrameProxy*, FrameInfoData&& frame, Function<void(bool)>&& completion) override
    {
        show(page, JavaScriptDialogKindHaiku::Confirm, message, { }, frame, dialogCompletionOnMainHaiku(
            [completion = WTF::move(completion)](bool accepted, const std::string&) { completion(accepted); }));
    }

    void runJavaScriptPrompt(WebPageProxy& page, const String& message, const String& defaultValue, WebFrameProxy*, FrameInfoData&& frame, Function<void(const String&)>&& completion) override
    {
        show(page, JavaScriptDialogKindHaiku::Prompt, message, defaultValue, frame, dialogCompletionOnMainHaiku(
            [completion = WTF::move(completion)](bool accepted, const std::string& value) {
                completion(accepted ? String::fromUTF8WithLatin1Fallback(std::span<const char> { value.data(), value.size() }) : String());
            }));
    }

    void close(WebPageProxy*) override
    {
        if (auto state = m_state.lock())
            notifyCloseDecisionHaiku(state, true);
    }

    void didCancelClose(WebPageProxy*) override
    {
        if (auto state = m_state.lock())
            notifyCloseDecisionHaiku(state, false);
    }

    void didExplicitOpen(WebPageProxy*) override
    {
        if (auto state = m_state.lock()) {
            navigationChangedHaiku(state);
            documentChangedLoadHaiku(state);
        }
    }

    // <input type=file> gets a native file panel.
    bool runOpenPanel(WebPageProxy&, WebFrameProxy*, FrameInfoData&&, API::OpenPanelParameters* parameters, WebOpenPanelResultListenerProxy* listener) override
    {
        return runOpenPanelHaiku(parameters, listener);
    }

    bool canRunBeforeUnloadConfirmPanel() const override { return true; }

    void runBeforeUnloadConfirmPanel(WebPageProxy& page, String&& message, WebFrameProxy*, FrameInfoData&& frame, Function<void(bool)>&& completion) override
    {
        // Hosts such as Electron's runtime can answer without asking.
        if (answerBeforeUnloadHaiku(page, completion))
            return;
        show(page, JavaScriptDialogKindHaiku::BeforeUnload, message, { }, frame, dialogCompletionOnMainHaiku(
            [completion = WTF::move(completion)](bool accepted, const std::string&) { completion(accepted); }));
    }

private:
    static status_t addText(BMessage& message, const char* name, const String& text)
    {
        auto utf8 = makeUTF8CString(text);
        // Retain embedded NULs as well as an accepted empty prompt value.
        return message.AddData(name, B_RAW_TYPE, utf8.data() ? reinterpret_cast<const char*>(utf8.data()) : "", utf8.length() + 1);
    }

    void show(WebPageProxy& page, JavaScriptDialogKindHaiku kind, const String& text, const String& defaultValue,
        const FrameInfoData& frame, JavaScriptDialogRequestsHaiku::Completion completion)
    {
        auto state = m_state.lock();
        if (!state || state->closed) {
            completion(false, { });
            return;
        }
#if ENABLE(WK_WEB_EXTENSIONS)
        // A chrome.debugger session on the page hears the dialog open and
        // close, and may answer it (WebExtensionDebuggerHaiku.h).
        auto dialog = std::make_shared<uint64_t>(0);
        completion = [completion = std::move(completion), pageIdentifier = page.identifier(), dialog](bool accepted, std::string value) {
            RunLoop::mainSingleton().dispatch([pageIdentifier, dialog = *dialog, accepted, value] {
                if (RefPtr page = WebProcessProxy::webPage(pageIdentifier))
                    debuggerJavaScriptDialogClosedHaiku(*page, dialog, accepted, String::fromUTF8WithLatin1Fallback(std::span<const char> { value.data(), value.size() }));
            });
            completion(accepted, std::move(value));
        };
#endif
        uint64 identifier = state->dialogs->add(std::move(completion));
        if (!identifier)
            return;
#if ENABLE(WK_WEB_EXTENSIONS)
        *dialog = identifier;
        static constexpr std::array types { "alert"_s, "confirm"_s, "prompt"_s, "beforeunload"_s };
        debuggerJavaScriptDialogOpeningHaiku(page, identifier, types[static_cast<size_t>(kind)], text, defaultValue, frame.request.url().string(),
            [weakState = std::weak_ptr { state }, identifier](bool accept, const String& promptText) {
                auto state = weakState.lock();
                if (!state)
                    return;
                BMessage answer(javaScriptDialogAnswerHaiku);
                answer.AddUInt64("identifier", identifier);
                answer.AddBool("accept", accept);
                answer.AddString("value", makeUTF8CString(promptText).legacyCStringPointer());
                BMessenger view;
                {
                    std::lock_guard guard(state->mutex);
                    view = state->view;
                }
                if (view.SendMessage(&answer, static_cast<BHandler*>(nullptr), 0) != B_OK)
                    state->dialogs->complete(identifier, accept, std::string(makeUTF8CString(promptText).legacyCStringPointer()));
            });
#endif
        BMessage message(javaScriptDialogShowHaiku);
        BMessenger view;
        {
            std::lock_guard guard(state->mutex);
            view = state->view;
        }
        auto frameOrigin = securityOriginHaiku(frame);
        auto frameTopOrigin = topOriginHaiku(frame);
        String origin = frameOrigin.isOpaque() ? "Opaque origin"_s : frameOrigin.toString();
        String topOrigin = frameTopOrigin.isOpaque() ? "Opaque origin"_s : frameTopOrigin.toString();
        if (message.AddUInt64("identifier", identifier) != B_OK
            || message.AddInt32("kind", static_cast<int32>(kind)) != B_OK
            || addText(message, "origin", origin) != B_OK
            || addText(message, "topOrigin", origin == topOrigin ? emptyString() : topOrigin) != B_OK
            || addText(message, "message", text) != B_OK
            || addText(message, "defaultValue", defaultValue) != B_OK) {
            state->dialogs->complete(identifier, false);
            return;
        }
        if (kind == JavaScriptDialogKindHaiku::BeforeUnload && state->closeRequestPending) {
            // The browser window and its view share a looper. Announce the real
            // beforeunload request first so a hidden tab can become visible
            // before the queued native dialog is considered for display.
            BMessage prompt(B_WEBKIT_CLOSE_PROMPT);
            if (prompt.AddMessenger("view", view) != B_OK) {
                state->dialogs->complete(identifier, false);
                return;
            }
            std::weak_ptr weakState { state };
            sendCloseNotificationHaiku(weakState, std::move(prompt), state->closeRequestGeneration, true,
                [weakState, view, message = std::move(message), identifier](bool delivered) mutable {
                    if (auto state = weakState.lock()) {
                        if (!delivered || state->closed || !state->dialogs->contains(identifier)
                            || view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK)
                            state->dialogs->complete(identifier, false);
                    }
                });
            return;
        }
        if (view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK)
            state->dialogs->complete(identifier, false);
    }

    // Notifications and location: answered by the host's saved decision or by
    // asking it (SitePermissionsHaiku). Extension popups have no host to ask.
    void decidePolicyForNotificationPermissionRequest(WebPageProxy&, API::SecurityOrigin& origin, CompletionHandler<void(bool)>&& completion) override
    {
        auto state = m_state.lock();
        if (!m_hostsNewPages || !state || state->closed || !state->context || !state->context->sitePermissions()) {
            completion(false);
            return;
        }
        BMessenger view;
        {
            std::lock_guard guard(state->mutex);
            view = state->view;
        }
        state->context->sitePermissions()->request(SitePermissionsHaiku::Kind::Notifications, origin.securityOrigin().toString(), view, WTF::move(completion));
    }

    // document.requestStorageAccess() from a cross-site frame that tracking
    // prevention keeps from its cookies (Summit #141): WebKit asks only after
    // a click in the frame, for a site the user has visited. The host asks
    // the user, or answers from its saved decision for the site pair. A
    // WebDriver session's pages are answered from the permission the session
    // set (#257): nobody is there to answer a prompt.
    void requestStorageAccessConfirm(WebPageProxy& page, WebFrameProxy*, const WebCore::RegistrableDomain& requestingDomain, const WebCore::RegistrableDomain& currentDomain, std::optional<WebCore::OrganizationStorageAccessPromptQuirk>&&, CompletionHandler<void(bool)>&& completion) override
    {
        if (page.isControlledByAutomation()) {
            if (auto granted = automationStorageAccessHaiku().getOptional({ currentDomain, requestingDomain })) {
                completion(*granted);
                return;
            }
        }
        auto state = m_state.lock();
        if (!m_hostsNewPages || !state || state->closed || !state->context || !state->context->sitePermissions()) {
            completion(false);
            return;
        }
        BMessenger view;
        {
            std::lock_guard guard(state->mutex);
            view = state->view;
        }
        state->context->sitePermissions()->requestStorageAccess(currentDomain.string(), requestingDomain.string(), view, WTF::move(completion));
    }

#if ENABLE(GEOLOCATION)
    void decidePolicyForGeolocationPermissionRequest(WebPageProxy&, WebFrameProxy&, const FrameInfoData& frame, Function<void(bool)>& handler) override
    {
        auto state = m_state.lock();
        auto completion = std::exchange(handler, nullptr);
        if (!m_hostsNewPages || !state || state->closed || !state->context || !state->context->sitePermissions()) {
            completion(false);
            return;
        }
        BMessenger view;
        {
            std::lock_guard guard(state->mutex);
            view = state->view;
        }
        // Decided for the site in the address bar, as other browsers do.
        auto topOrigin = topOriginHaiku(frame);
        auto origin = topOrigin.isNull() ? securityOriginHaiku(frame) : topOrigin;
        state->context->sitePermissions()->request(SitePermissionsHaiku::Kind::Geolocation, origin.toString(), view,
            [completion = WTF::move(completion)](bool allowed) mutable { completion(allowed); });
    }
#endif

#if ENABLE(MEDIA_STREAM)
    // getUserMedia() and getDisplayMedia(): the camera and microphone from the
    // host's saved decisions or its prompt, a screen chosen by the user every
    // time. Decided for the site in the address bar, as other browsers do.
    void decidePolicyForUserMediaPermissionRequest(WebPageProxy&, WebFrameProxy&, API::SecurityOrigin&, API::SecurityOrigin& topOrigin, UserMediaPermissionRequestProxy& request) override
    {
        auto state = m_state.lock();
        if (!m_hostsNewPages || !state || state->closed || !state->context || !state->context->sitePermissions()) {
            request.deny(UserMediaPermissionRequestProxy::UserMediaAccessDenialReason::PermissionDenied);
            return;
        }
        BMessenger view;
        {
            std::lock_guard guard(state->mutex);
            view = state->view;
        }
        SitePermissionsHaiku::MediaRequest media;
        media.screen = request.requiresDisplayCapture();
        // The page asked for sound and the computer's sound can be recorded
        // (the web process offered it, HaikuSystemAudioCaptureSource).
        media.screenAudio = media.screen && request.requiresDisplayCaptureWithAudio()
            && request.audioDevice().type() == WebCore::CaptureDevice::DeviceType::SystemAudio;
        media.camera = request.requiresVideoCapture();
        media.microphone = !media.screen && request.requiresAudioCapture();
        if (media.screen) {
            for (auto& device : request.eligibleVideoDevices())
                media.screens.append({ device.persistentId(), device.label() });
        }
        Ref protectedRequest = request;
        bool screen = media.screen;
        state->context->sitePermissions()->requestMedia(topOrigin.securityOrigin().toString(), view, WTF::move(media),
            [protectedRequest, screen](bool allowed, const String& deviceId, bool shareAudio) {
                if (!protectedRequest->isPending())
                    return;
                if (!allowed) {
                    protectedRequest->deny(UserMediaPermissionRequestProxy::UserMediaAccessDenialReason::PermissionDenied);
                    return;
                }
                if (screen) {
                    // The screen the user picked, and the computer's sound
                    // when the user shares it too.
                    auto& devices = protectedRequest->eligibleVideoDevices();
                    auto index = devices.findIf([&](auto& device) { return device.persistentId() == deviceId; });
                    if (index == notFound) {
                        protectedRequest->deny(UserMediaPermissionRequestProxy::UserMediaAccessDenialReason::PermissionDenied);
                        return;
                    }
                    Vector<WebCore::CaptureDevice> audioDevices;
                    if (auto audioDevice = protectedRequest->audioDevice(); shareAudio && audioDevice.type() == WebCore::CaptureDevice::DeviceType::SystemAudio)
                        audioDevices.append(WTF::move(audioDevice));
                    String audioDeviceId = audioDevices.isEmpty() ? String() : audioDevices[0].persistentId();
                    protectedRequest->setEligibleVideoDevices({ devices[index] });
                    protectedRequest->setEligibleAudioDevices(WTF::move(audioDevices));
                    protectedRequest->allow(audioDeviceId, deviceId);
                    return;
                }
                auto audioDevices = protectedRequest->audioDeviceUIDs();
                auto videoDevices = protectedRequest->videoDeviceUIDs();
                protectedRequest->allow(audioDevices.isEmpty() ? String() : audioDevices[0], videoDevices.isEmpty() ? String() : videoDevices[0]);
            });
    }
#endif

    void queryPermission(const String& name, API::SecurityOrigin& origin, CompletionHandler<void(std::optional<WebCore::PermissionState>)>&& completion) override
    {
        auto state = m_state.lock();
        auto kind = SitePermissionsHaiku::kindForName(name);
        if (!kind || !state || !state->context || !state->context->sitePermissions()) {
            // Camera, microphone and the rest: nothing granted, nothing refused.
            completion(WebCore::PermissionState::Prompt);
            return;
        }
        completion(state->context->sitePermissions()->query(*kind, origin.securityOrigin().toString()));
    }

    const std::weak_ptr<WebViewStateHaiku> m_state;
    const bool m_hostsNewPages;
    Function<void(const URL&)> m_openInTab;
    String m_hoveredLink;
};

static void sendCloseCommitResultHaiku(BMessenger target, BMessage message)
{
    if (!target.IsValid())
        return;
    auto result = target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    if (result == B_WOULD_BLOCK || result == B_TIMED_OUT) {
        RunLoop::mainSingleton().dispatchAfter(10_ms, [target, message = std::move(message)]() mutable {
            sendCloseCommitResultHaiku(target, std::move(message));
        });
    }
}

void commitViewCloseHaiku(std::vector<std::shared_ptr<WebViewStateHaiku>> states, BMessenger target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    bool approved = target.IsValid();
    for (const auto& state : states) {
        if (!state || state->closed || state->closeRequestPending || state->closeDecisionInFlight
            || (state->client && (!state->closeRequestApproved || !closeApprovalMatchesNavigationHaiku(*state)))) {
            approved = false;
            break;
        }
    }
    // No main-loop turn occurs between validating the complete set and closing
    // its engine pages. Later navigation IPC cannot replace a closed proxy.
    if (approved) {
        for (const auto& state : states) {
            state->closed = true;
            state->dialogs->cancelAll(true);
            state->presenter.close();
            if (RefPtr client = state->client)
                client->close();
        }
    }
    SUMMIT_QUIT_TRACE("close of %zu page(s) committed: %s", states.size(), approved ? "closed" : "kept");
    BMessage result(B_WEBKIT_CLOSE_COMMITTED);
    result.AddUInt64("identifier", identifier);
    result.AddBool("closed", approved);
    sendCloseCommitResultHaiku(target, std::move(result));
}

WebViewStateHaiku::WebViewStateHaiku(BMessenger target)
    : target(target)
{
}

WebViewStateHaiku::~WebViewStateHaiku()
{
    ASSERT(!client);
}

void dispatchViewMessageHaiku(std::shared_ptr<WebViewStateHaiku> state, BMessage&& message)
{
    RunLoop::mainSingleton().dispatch([state = std::move(state), message = std::move(message), sentAt = system_time()] {
        if (message.what == viewLoadHaiku)
            SUMMIT_NAV_TRACE("load request reached the main loop after %.1f ms: %s", (system_time() - sentAt) / 1000.0, message.FindString("url"));
        if (!state->closed) {
            if (RefPtr client = state->client)
                client->handleMessage(message);
        }
    });
}

Ref<WebView> WebView::create(std::shared_ptr<WebViewStateHaiku> state, const BMessage* initialSettings)
{
    auto view = adoptRef(*new WebView(std::move(state)));
    view->initialize(nullptr, initialSettings);
    return view;
}

Ref<WebView> WebView::createWithConfiguration(std::shared_ptr<WebViewStateHaiku> state, Ref<API::PageConfiguration>&& configuration, const BMessage* initialSettings)
{
    Ref view = adoptRef(*new WebView(std::move(state)));
    view->initialize(WTF::move(configuration), initialSettings);
    return view;
}

#if ENABLE(WK_WEB_EXTENSIONS)
Ref<WebView> WebView::createForExtensionPage(std::shared_ptr<WebViewStateHaiku> state, Ref<API::PageConfiguration>&& configuration)
{
    Ref view = adoptRef(*new WebView(std::move(state)));
    view->initialize(WTF::move(configuration));
    return view;
}

Ref<WebView> WebView::createForExtensionPopup(std::shared_ptr<WebViewStateHaiku> state, Ref<API::PageConfiguration>&& configuration,
    Function<void(const URL&)>&& openInTab)
{
    ASSERT(RunLoop::isMain());
    Ref view = adoptRef(*new WebView(std::move(state)));
    auto& pool = configuration->processPool();
    view->m_page = pool.createWebPage(view.get(), WTF::move(configuration));
    view->m_page->setUIClient(makeUnique<JavaScriptUIClientHaiku>(view->m_state, false, WTF::move(openInTab)));
    auto& pageConfiguration = view->m_page->configuration();
    view->m_page->initializeWebPage(pageConfiguration.openedSite(), pageConfiguration.initialSandboxFlags(), pageConfiguration.initialReferrerPolicy());
    view->m_page->setIntrinsicDeviceScaleFactor(displayScaleFactorHaiku());
    view->updateGeometry();
    return view;
}

Ref<WebView> WebView::createForExtensionBackground(Ref<API::PageConfiguration>&& configuration)
{
    ASSERT(RunLoop::isMain());
    auto state = std::make_shared<WebViewStateHaiku>(BMessenger { });
    state->status = B_OK;
    Ref view = adoptRef(*new WebView(WTF::move(state)));
    auto& pool = configuration->processPool();
    view->m_page = pool.createWebPage(view.get(), WTF::move(configuration));
    auto& pageConfiguration = view->m_page->configuration();
    view->m_page->initializeWebPage(pageConfiguration.openedSite(), pageConfiguration.initialSandboxFlags(), pageConfiguration.initialReferrerPolicy());
    // Nothing is shown, but pages choose image sizes from devicePixelRatio.
    view->m_page->setIntrinsicDeviceScaleFactor(displayScaleFactorHaiku());
    view->updateGeometry();
    return view;
}
#endif

// SUMMIT_PREF_OFF=name,name...: turn single Safari-gap preferences (#147)
// off again, for comparing their cost.
// Every WebView, for focusedWebPageForInputHaiku (main thread only).
static Vector<WebView*>& liveWebViewsHaiku()
{
    static NeverDestroyed<Vector<WebView*>> views;
    return views;
}

void forEachLiveWebPageHaiku(const Function<void(WebPageProxy&)>& apply)
{
    ASSERT(RunLoop::isMain());
    for (auto* view : liveWebViewsHaiku()) {
        if (RefPtr page = view->page())
            apply(*page);
    }
}

WebPageProxy* focusedWebPageForInputHaiku()
{
    ASSERT(RunLoop::isMain());
    for (auto* view : liveWebViewsHaiku()) {
        PageClient& client = *view;
        if (client.isViewFocused() && client.isViewWindowActive() && client.isActiveViewVisible()) {
            if (auto* page = view->page())
                return page;
        }
    }
    return nullptr;
}

void markPageAutomatedHaiku(WebPageProxy& page, bool automated)
{
    ASSERT(RunLoop::isMain());
#if ENABLE(MEDIA_STREAM)
    // WebDriver sessions capture from WebKit's mock camera and microphone
    // without asking, as Safari's and the GTK/WPE MiniBrowser's do, so capture
    // tests do not depend on the machine's devices or a prompt (#188).
    // Pages may share their configuration's preferences: change this one's.
    if (page.preferences().mockCaptureDevicesEnabled() != automated) {
        Ref preferences = page.preferences().copy();
        preferences->setMockCaptureDevicesEnabled(automated);
        preferences->setMockCaptureDevicesPromptEnabled(!automated);
        page.setPreferences(preferences);
    }
#endif
    for (auto* view : liveWebViewsHaiku()) {
        if (view->page() != &page)
            continue;
        auto& state = view->stateHaiku();
        if (state->automated.exchange(automated) == automated)
            continue;
        view->nativeView().SendMessage(viewAutomatedHaiku);
    }
}

// WebDriver's Set Window Rect (#187), from WebAutomationSession: any of the
// session's windows. A page's own requests go through the UI client's
// setWindowFrame, which moves only pop-up windows.
void setAutomationWindowFrameHaiku(WebPageProxy& page, const FloatRect& frame)
{
    ASSERT(RunLoop::isMain());
    for (auto* view : liveWebViewsHaiku()) {
        if (view->page() == &page)
            setWindowFrameOfViewHaiku(view->stateHaiku(), frame);
    }
}

// WebDriver's Set Permission for "storage-access" (#257), from
// WebAutomationSession: granted or denied for a frame's site under its top
// site, or back to prompt (nullopt). It answers the automated pages'
// document.requestStorageAccess() in place of the host's prompt, which
// nobody answers in a WebDriver session (requestStorageAccessConfirm). The
// network process keeps its own record of the grant (no user gesture needed),
// but on Haiku it leaves every request to the host. Main thread.
void setAutomationStorageAccessHaiku(const RegistrableDomain& topSite, const RegistrableDomain& embeddedSite, std::optional<bool> granted)
{
    ASSERT(RunLoop::isMain());
    if (granted)
        automationStorageAccessHaiku().set({ topSite, embeddedSite }, *granted);
    else
        automationStorageAccessHaiku().remove({ topSite, embeddedSite });
}

// The WebDriver session ended: its permissions go with it.
void clearAutomationStorageAccessHaiku()
{
    ASSERT(RunLoop::isMain());
    automationStorageAccessHaiku().clear();
}

std::shared_ptr<const BitmapPresenterHaiku::Frame> presentedFrameForPageHaiku(const WebPageProxy& page)
{
    ASSERT(RunLoop::isMain());
    for (auto* view : liveWebViewsHaiku()) {
        if (view->page() == &page)
            return view->presentedFrameHaiku();
    }
    return nullptr;
}

WebView::WebView(std::shared_ptr<WebViewStateHaiku> state)
    : m_state(std::move(state))
{
    liveWebViewsHaiku().append(this);
    // Before any page exists: a request made without the client could not
    // be ended once it is there (SleepDisabler has no identifier then).
    ScreenAwakeRequestsHaiku::singleton();
}

// The preferences Summit gives web pages on every system
// (Platform/summit/SummitWebPagePreferences.cpp), then the ones that depend on
// this one. Extension pages get them too (WebExtensionContext::
// webViewConfiguration), so that all the pages in an extension's process
// agree on the ones the network process checks (#305).
void applyHaikuWebPagePreferences(WebPreferences& preferences)
{
    applySummitWebPagePreferences(preferences);
#if ENABLE(MEDIA_STREAM)
#if USE(LIBWEBRTC)
    // Host candidates hidden behind random .local names need an mDNS
    // responder to answer for them. air/OS has one (mdns_server); stock Haiku
    // has none, so neither this machine nor the other peer could resolve
    // them: there the default route's address is given instead, as browsers
    // did before mDNS candidates. SUMMIT_WEBRTC_MDNS=0 does the same on air/OS.
    if (!isMDNSResponderAvailable())
        preferences.setICECandidateFilteringEnabled(false);
#endif
    // SpeechRecognition (Summit #159) on the system's recogniser, a Whisper
    // model the Neural Kit runs on this machine, through the microphone
    // permission (WebCore/Modules/speech/haiku). The interface is there
    // where the system has the recogniser, so that pages do not offer
    // dictation that cannot work (stock Haiku, air/OS before the kit).
    // SUMMIT_RECOGNITION=1 shows it anyway (start() then fails with
    // service-not-allowed), SUMMIT_RECOGNITION=0 never.
    {
        const char* recognition = std::getenv("SUMMIT_RECOGNITION");
        bool enabled = recognition && *recognition ? !!std::strcmp(recognition, "0") : WebCore::SpeechRecognizer::platformRecognizerAvailable();
        preferences.setSpeechRecognitionEnabled(enabled && !summitPreferenceOff("recognition"));
    }
#endif
}

void WebView::initialize(RefPtr<API::PageConfiguration> configuration, const BMessage* initialSettings)
{
    ASSERT(RunLoop::isMain());
    if (!m_state->context) {
        status_t status;
        m_state->context = WebViewContextHaiku::defaultContext(status);
        if (!m_state->context) {
            m_state->status = status;
            BMessage message(B_WEBKIT_PROCESS_EXITED);
            message.AddInt32("error", status);
            {
                std::lock_guard guard(m_state->mutex);
                message.AddMessenger("view", m_state->view);
            }
            m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            return;
        }
    }
    if (!configuration) {
        configuration = API::PageConfiguration::create();
        m_state->context->configure(*configuration);
    }
    // Tab moves through links as well as fields, as in Firefox, Chrome and
    // WebKitGTK (Safari leaves links to Option-Tab); it is how keyboard and
    // screen reader users move through a page (#226).
    configuration->preferences().setTabsToLinks(true);
#if USE(COORDINATED_GRAPHICS)
    // The coordinated layer tree is the whole point of this configuration: it
    // is what paints tiles, and SkiaPaintingEngine paints those on a worker
    // pool. Without compositing the drawing area falls back to its
    // non-composited renderer, which paints the page on one thread.
    configuration->preferences().setAcceleratedCompositingEnabled(true);
    configuration->preferences().setForceCompositingMode(true);
    // A hidden page's timer chains (nested five deep, such as polling loops)
    // fire at most once a second, as on Cocoa and GTK (WebCore's hidden page
    // DOM timer throttling; the preference is off on other ports). It does
    // not reach timers started from animation frames or message events, such
    // as Jira's render loop (#173). SUMMIT_HIDDEN_TIMER_THROTTLING=0 turns it
    // off.
    if (const char* throttling = std::getenv("SUMMIT_HIDDEN_TIMER_THROTTLING"); !throttling || std::strcmp(throttling, "0"))
        configuration->preferences().setHiddenPageDOMTimerThrottlingEnabled(true);
    configuration->preferences().setThreadedScrollingEnabled(true);
#if ENABLE(DAMAGE_TRACKING)
    // Frames carry what changed, so the readback and app_server copy only
    // that. SUMMIT_DAMAGE_TRACKING=0 goes back to whole frames.
    // The compositor also redraws only the damage, as GTK and WPE do.
    if (const char* damage = std::getenv("SUMMIT_DAMAGE_TRACKING"); !damage || std::strcmp(damage, "0")) {
        configuration->preferences().setPropagateDamagingInformation(true);
        configuration->preferences().setUseDamagingInformationForCompositing(true);
        // One bounding box per frame made two small animations in opposite
        // corners (a ticker and an ad) damage the whole 7 Mpx frame at 200%,
        // read back and redrawn 60 times a second. Separate rectangles keep
        // them small. SUMMIT_UNIFY_DAMAGE=1 goes back to the bounding box.
        const char* unify = std::getenv("SUMMIT_UNIFY_DAMAGE");
        configuration->preferences().setUnifyDamagedRegions(unify && !std::strcmp(unify, "1"));
    }
#endif
#else
    configuration->preferences().setAcceleratedCompositingEnabled(false);
    configuration->preferences().setForceCompositingMode(false);
    configuration->preferences().setThreadedScrollingEnabled(false);
#endif
    applyHaikuWebPagePreferences(configuration->preferences());
#if USE(SUMMIT)
    if (m_state->context->isTorHaiku()) {
        // Tor windows (#330): WebRTC would connect around tor and tell the
        // page the machine's addresses (DNS prefetch is refused by the
        // network process). Preferences of their own, not the profile's.
        Ref preferences = configuration->preferences().copy();
#if ENABLE(WEB_RTC)
        preferences->setPeerConnectionEnabled(false);
#endif
        // WebTransport is QUIC, which a SOCKS proxy does not carry.
        preferences->setWebTransportEnabled(false);
        configuration->setPreferences(WTF::move(preferences));
    }
#endif
    auto& pool = configuration->processPool();
    const auto& features = configuration->windowFeatures();
    m_state->scriptSizedWindow = features && features->wantsPopup();
    m_page = pool.createWebPage(*this, configuration.releaseNonNull());
#if ENABLE(CONTENT_EXTENSIONS)
    // Summit's content blocker, before the page loads anything (#318).
    ContentBlockerHaiku::singleton().addPage(*m_page);
#endif
    // A WebDriver session's pop-up (createNewPage): automated from the start.
    if (m_page->isControlledByAutomation()) {
        m_state->automated = true;
        markPageAutomatedHaiku(*m_page, true);
    }
    if (initialSettings)
        applyPageSettingsHaiku(*m_page, *initialSettings);
    m_page->setUIClient(makeUnique<JavaScriptUIClientHaiku>(m_state, true));
    m_page->setNavigationClient(makeUniqueRef<CloseNavigationClientHaiku>(m_state));
    m_page->setIconLoadingClient(makeUnique<IconLoadingClientHaiku>(m_state));
    auto& pageConfiguration = m_page->configuration();
    m_page->initializeWebPage(pageConfiguration.openedSite(), pageConfiguration.initialSandboxFlags(), pageConfiguration.initialReferrerPolicy());
    m_page->setIntrinsicDeviceScaleFactor(geometry().scale);
    WKPageStateClientV0 observer { };
    observer.base.clientInfo = this;
    auto changed = [](const void* context) { static_cast<const WebView*>(context)->scheduleNotifyStateHaiku(); };
    observer.didChangeIsLoading = changed;
    observer.didChangeTitle = changed;
    observer.didChangeActiveURL = changed;
    observer.didChangeEstimatedProgress = changed;
    observer.didChangeCanGoBack = changed;
    observer.didChangeCanGoForward = changed;
    observer.didChangeHasOnlySecureContent = changed;
    observer.didChangeWebProcessIsResponsive = changed;
    WKPageSetPageStateClient(toAPI(m_page.get()), &observer.base);
    updateGeometry();
    notifyState();
}

WebView::~WebView()
{
    ASSERT(RunLoop::isMain());
    liveWebViewsHaiku().removeFirst(this);
    ASSERT(!m_page);
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
}

void WebView::didChangeContentSize(const WebCore::IntSize& size)
{
    ASSERT(RunLoop::isMain());
    if (auto callback = m_state->contentSizeChanged)
        callback->run(size);
}

void WebView::close()
{
    ASSERT(RunLoop::isMain());
    Ref protectedThis { *this };
#if ENABLE(WEBUSB)
    ++m_state->usbGeneration;
    if (m_page && m_state->context)
        m_state->context->usb()->cancelPage(m_page->identifier().toUInt64());
#endif
#if ENABLE(WEB_BLUETOOTH)
    ++m_state->bluetoothGeneration;
    if (m_page && m_state->context)
        m_state->context->bluetooth()->cancelPage(m_page->identifier().toUInt64());
#endif
    m_state->contentSizeChanged = nullptr;
    m_state->inspectionWorld = nullptr;
    m_state->dialogs->cancelAll(true);
    withdrawAuthenticationsHaiku(*m_state);
    BMessage dismissDialogs(javaScriptDialogsCancelHaiku);
    sendToView(dismissDialogs);
    m_state->presenter.close();
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
    if (m_page) {
        WKPageSetPageStateClient(toAPI(m_page.get()), nullptr);
        if (m_state->context)
            m_state->context->browserTabs()->removePage(m_page->identifier());
        m_page->close();
        m_page = nullptr;
    }
    m_undoController.clearAllEditCommands();
}

WebViewGeometryHaiku WebView::geometry() const
{
    std::lock_guard guard(m_state->mutex);
    return m_state->geometry;
}

#if ENABLE(DRAG_SUPPORT)
void WebView::startDragHaiku(WebCore::PasteboardCustomData&& data, OptionSet<WebCore::DragOperation> operations,
    RefPtr<WebCore::ShareableBitmap>&& image, const WebCore::IntPoint& hotspot, const String& title)
{
    BMessage message(viewStartDragHaiku);
    message.AddUInt32("operations", operations.toRaw());
    message.AddString("summit:title", makeUTF8CString(title).legacyCStringPointer());
    message.AddPoint("hotspot", BPoint(hotspot.x(), hotspot.y()));
    // The private payload preserves same-origin custom types. Native apps see
    // standard MIME fields only; private browser bookkeeping is never sourced
    // from arbitrary DataTransfer field names.
    if (auto png = data.readBuffer("image/png"_s); png && png->size() <= 16 * 1024 * 1024)
        message.AddData("image/png", B_MIME_TYPE, png->span().data(), png->size());
    data.clear("image/png"_s);
    size_t textBytes = 0;
    data.forEachPlatformString([&](const String&, const String& text) { textBytes += makeUTF8CString(text).length(); });
    auto serialized = data.createSharedBuffer();
    if (serialized->size() + textBytes > 1024 * 1024) {
        m_page->dragCancelled();
        return;
    }
    message.AddData("org.webkit.drag-data", B_RAW_TYPE, serialized->span().data(), serialized->size());
    data.forEachPlatformString([&](const String& type, const String& text) {
        if (type == "text/plain"_s || type == "text/html"_s || type == "text/uri-list"_s) {
            auto bytes = makeUTF8CString(text);
            message.AddData(makeUTF8CString(type).legacyCStringPointer(), B_MIME_TYPE, bytes.data(), bytes.length());
        }
    });
    if (image && image->size().width() <= 2048 && image->size().height() <= 2048
        && image->pixelFormat() == WebCore::PixelFormat::BGRA8) {
        message.AddInt32("width", image->size().width());
        message.AddInt32("height", image->size().height());
        message.AddInt32("stride", image->bytesPerRow());
        message.AddData("preview", B_RAW_TYPE, image->span().data(), image->span().size());
    }
    if (nativeView().SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK)
        m_page->dragCancelled();
}

void WebView::didPerformDragOperation(bool handled)
{
    if (m_dropSession && m_dropSource.IsValid()) {
        BMessage reply(viewNativeDragReplyHaiku);
        reply.AddUInt64("session", m_dropSession);
        reply.AddPoint("screen", m_dropScreenPoint);
        auto operation = handled ? m_page->currentDragOperation().value_or(WebCore::DragOperation::Copy) : static_cast<WebCore::DragOperation>(0);
        reply.AddUInt32("operation", static_cast<uint32_t>(operation));
        m_dropSource.SendMessage(&reply, static_cast<BHandler*>(nullptr), 0);
    }
    m_dropSource = { };
    m_dropSession = 0;
    m_dragFiles.clear();
    m_dragData.clear();
    m_page->resetCurrentDragInformation();
}
#endif

void WebView::sendToView(BMessage& message) const
{
    BMessenger view;
    {
        std::lock_guard guard(m_state->mutex);
        view = m_state->view;
    }
    view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

#if ENABLE(CUSTOM_PROTOCOL_HANDLERS)
void WebView::protocolHandlerRequested(const String& scheme, const URL& url, bool remove)
{
    if (!m_page || m_state->closed)
        return;
    BMessage message(B_WEBKIT_SCHEME_REGISTRATION);
    message.AddString("scheme", makeUTF8CString(scheme).legacyCStringPointer());
    message.AddString("url", makeUTF8CString(url.string()).legacyCStringPointer());
    message.AddString("source_url", makeUTF8CString(m_page->pageLoadState().activeURL().string()).legacyCStringPointer());
    message.AddBool("remove", remove);
    sendToHostHaiku(m_state, message);
}
#endif

#if ENABLE(WEBUSB)
void WebView::usbRequest(uint64_t frame, const String& origin, const String& arguments, Vector<uint8_t>&& bytes,
    CompletionHandler<void(String&&, Vector<uint8_t>&&)>&& completion)
{
    if (!m_page || m_state->closed || !m_state->context) {
        completion("{\"error\":\"AbortError\"}"_s, { });
        return;
    }
    auto parsed = JSON::Value::parseJSON(arguments);
    auto args = parsed ? parsed->asObject() : nullptr;
    auto document = args ? args->getString("document"_s) : String { };
    if (document.isEmpty() || document.length() > 64) {
        completion("{\"error\":\"TypeError\"}"_s, { });
        return;
    }
    auto page = m_page->identifier().toUInt64();
    auto generation = m_state->usbGeneration;
    auto owner = makeString(page, '/', frame, '/', document);
    m_state->context->usb()->request(page, owner, origin, nativeView(), arguments, WTF::move(bytes),
        [state = std::weak_ptr { m_state }, generation] {
            auto current = state.lock();
            return current && !current->closed && current->usbGeneration == generation;
        }, WTF::move(completion));
}
#endif
#if ENABLE(WEB_BLUETOOTH)
void WebView::bluetoothFrameDisconnected()
{
    ++m_state->bluetoothGeneration;
    if (m_page && m_state->context)
        m_state->context->bluetooth()->cancelPage(m_page->identifier().toUInt64());
}

void WebView::bluetoothRequest(uint64_t frame, const String& origin, const String& arguments, Vector<uint8_t>&& bytes,
    CompletionHandler<void(String&&, Vector<uint8_t>&&)>&& completion)
{
    if (!m_page || m_state->closed || !m_state->context) {
        completion("{\"error\":\"AbortError\"}"_s, { });
        return;
    }
    auto parsed = JSON::Value::parseJSON(arguments);
    auto args = parsed ? parsed->asObject() : nullptr;
    auto document = args ? args->getString("document"_s) : String { };
    if (document.isEmpty() || document.length() > 64) {
        completion("{\"error\":\"TypeError\"}"_s, { });
        return;
    }
    auto page = m_page->identifier().toUInt64();
    auto generation = m_state->bluetoothGeneration;
    auto owner = makeString(page, '/', frame, '/', document);
    m_state->context->bluetooth()->request(page, owner, origin, nativeView(), arguments, WTF::move(bytes),
        [state = std::weak_ptr { m_state }, generation] {
            auto current = state.lock();
            return current && !current->closed && current->bluetoothGeneration == generation;
        }, WTF::move(completion));
}
#endif

void WebView::didFallBackToSoftwareRenderingHaiku()
{
    m_state->softwareRendering = true;
    notifyState();
}

// air/OS's screen reader (summit#226): the view keeps the page's
// accessibility tree (AccessibilityMirrorHaiku) and asks for it again.
void WebView::accessibilityChangedHaiku(uint64_t focusedNode, const String& announcement, bool assertive, const String& nodes, bool treeChanged)
{
    BMessage message(viewAccessibilityChangedHaiku);
    message.AddUInt64("focus", focusedNode);
    message.AddBool("tree", treeChanged);
    if (!nodes.isEmpty())
        message.AddString("nodes", makeUTF8CString(nodes).legacyCStringPointer());
    if (!announcement.isEmpty()) {
        message.AddString("announce", makeUTF8CString(announcement).legacyCStringPointer());
        message.AddBool("interrupt", assertive);
    }
    sendToView(message);
}

// Another document, or another web process (which knows nothing of the
// screen reader yet): the view's copy of the tree starts again.
void WebView::resetAccessibilityHaiku()
{
    BMessage message(viewAccessibilityChangedHaiku);
    message.AddBool("reset", true);
    sendToView(message);
}

void WebView::scheduleNotifyStateHaiku() const
{
    if (m_stateNotificationPendingHaiku)
        return;
    m_stateNotificationPendingHaiku = true;
    RunLoop::mainSingleton().dispatch([protectedThis = Ref { const_cast<WebView&>(*this) }] {
        // A state message sent meanwhile already had these changes.
        if (protectedThis->m_stateNotificationPendingHaiku)
            protectedThis->notifyState();
    });
}

void WebView::notifyState(uint32_t what) const
{
    if (what == B_WEBKIT_STATE_CHANGED)
        m_stateNotificationPendingHaiku = false;
    if (!m_page || m_state->closed)
        return;
    const auto& state = m_page->pageLoadState();
    BMessage message(what);
    // A navigation the page started itself shows its address only once it
    // commits: until then the old document is on screen, and a load meant to
    // stall would put another site's address over it. Those the browser
    // asked for (typed, bookmarks, history, reload) show theirs at once, as
    // in the GLib ports (webkitWebViewWillStartLoad).
    const bool browserLoad = !state.pendingAPIRequestURL().isNull()
        || (m_state->load.identified && m_state->nativeNavigationIdentifier
            && m_state->load.navigationIdentifier == m_state->nativeNavigationIdentifier->object().toUInt64());
    const URL& shownURL = state.isProvisional() && !browserLoad && state.unreachableURL().isEmpty() ? state.url() : state.activeURL();
    message.AddString("url", makeUTF8CString(shownURL.string()).legacyCStringPointer());
    message.AddString("title", makeUTF8CString(state.title()).legacyCStringPointer());
    message.AddBool("loading", state.isLoading());
    message.AddDouble("progress", state.estimatedProgress());
    message.AddBool("canGoBack", state.canGoBack());
    message.AddBool("canGoForward", state.canGoForward());
    message.AddBool("softwareRendering", m_state->softwareRendering);
    // Describe the certificate from the committed main resource, never a
    // separate probe of the address. In particular a provisional navigation
    // must not display the previous document's certificate beside its URL.
    if (!state.isProvisional() && state.url().protocolIs("https"_s)) {
        auto host = state.url().host().toString();
        const auto& chain = state.certificateInfo().certificateChain();
        auto leaf = chain.isEmpty() ? std::span<const uint8_t> { } : chain[0].span();
        // Described again for another leaf or host, and once a minute (its
        // validity is checked against the clock).
        if (host != m_describedCertificateHostHaiku || !equalSpans(leaf, m_describedCertificateLeafHaiku.span())
            || MonotonicTime::now() - m_describedCertificateTimeHaiku > 60_s) {
            m_describedCertificateHaiku = describeCertificateHaiku(host, state.certificateInfo());
            m_describedCertificateHostHaiku = host;
            m_describedCertificateLeafHaiku = Vector<uint8_t>(leaf);
            m_describedCertificateTimeHaiku = MonotonicTime::now();
        }
        if (const auto& certificate = m_describedCertificateHaiku) {
            BMessage details;
            details.AddString("url", makeUTF8CString(state.url().string()).legacyCStringPointer());
            details.AddString("host", makeUTF8CString(certificate->host).legacyCStringPointer());
            details.AddString("subject", makeUTF8CString(certificate->subject).legacyCStringPointer());
            details.AddString("issuer", makeUTF8CString(certificate->issuer).legacyCStringPointer());
            details.AddString("names", makeUTF8CString(certificate->names).legacyCStringPointer());
            details.AddString("sha256", makeUTF8CString(certificate->sha256).legacyCStringPointer());
            details.AddDouble("validFrom", certificate->validFrom);
            details.AddDouble("validUntil", certificate->validUntil);
            const bool exception = m_state->context && m_state->context->allowsServerCertificate(certificate->host, certificate->sha256);
            const bool verified = !exception && !state.certificateInfo().verificationError();
            details.AddBool("verified", verified);
            details.AddBool("exception", exception);
            details.AddBool("mixedContent", !state.hasOnlySecureContent());
            details.AddString("problem", verified ? "" : makeUTF8CString(certificate->problem).legacyCStringPointer());
            message.AddMessage("connectionCertificate", &details);
        }
    }
    message.AddDouble("pageZoom", m_page->pageZoomFactor());
    message.AddDouble("textZoom", m_page->textZoomFactor());
    message.AddBool("closeApprovalInvalidated", m_state->closeApprovalInvalidated);
    message.AddBool("playingAudio", m_page->isPlayingAudio());
    message.AddBool("audioMuted", m_page->isAudioMuted());
    // Extensions hear of the tab's sound, muting and capture in tabs.onUpdated
    // (audible, mutedInfo, sharingState). A change of muting the extension
    // made itself was recorded with its reason already (WebExtensionTab::setMuted).
    if (auto tabs = m_state->context ? m_state->context->browserTabs() : nullptr; tabs && tabs->tab(m_page->identifier())) {
        auto& extras = tabs->extras(m_page->identifier());
        uint32_t changes = 0;
        if (extras.reportedAudible != m_page->isPlayingAudio()) {
            extras.reportedAudible = m_page->isPlayingAudio();
            changes |= BrowserTabRegistryHaiku::TabChangeAudible;
        }
        if (extras.reportedMuted != m_page->isAudioMuted()) {
            extras.reportedMuted = m_page->isAudioMuted();
            extras.mutedReason = "user"_s;
            extras.mutedExtension = { };
            changes |= BrowserTabRegistryHaiku::TabChangeMuted;
        }
        auto media = m_page->reportedMediaState();
        uint8_t sharing = (media.containsAny({ WebCore::MediaProducerMediaState::HasActiveVideoCaptureDevice, WebCore::MediaProducerMediaState::HasMutedVideoCaptureDevice }) ? 1 : 0)
            | (media.containsAny({ WebCore::MediaProducerMediaState::HasActiveAudioCaptureDevice, WebCore::MediaProducerMediaState::HasMutedAudioCaptureDevice }) ? 2 : 0)
            | (media.containsAny({ WebCore::MediaProducerMediaState::HasActiveScreenCaptureDevice, WebCore::MediaProducerMediaState::HasActiveWindowCaptureDevice,
                WebCore::MediaProducerMediaState::HasMutedScreenCaptureDevice, WebCore::MediaProducerMediaState::HasMutedWindowCaptureDevice }) ? 4 : 0);
        if (extras.reportedSharing != sharing) {
            extras.reportedSharing = sharing;
            changes |= BrowserTabRegistryHaiku::TabChangeSharing;
        }
        tabs->tabDidChange(m_page->identifier(), changes);
    }
    message.AddBool("keepScreenAwake", ScreenAwakeRequestsHaiku::singleton().keepsScreenAwake(*m_page));
#if ENABLE(MEDIA_STREAM)
    auto mediaState = m_page->reportedMediaState();
    message.AddBool("capturingCamera", mediaState.containsAny({ WebCore::MediaProducerMediaState::HasActiveVideoCaptureDevice, WebCore::MediaProducerMediaState::HasMutedVideoCaptureDevice }));
    message.AddBool("capturingMicrophone", mediaState.containsAny({ WebCore::MediaProducerMediaState::HasActiveAudioCaptureDevice, WebCore::MediaProducerMediaState::HasMutedAudioCaptureDevice }));
    message.AddBool("capturingScreen", mediaState.containsAny({ WebCore::MediaProducerMediaState::HasActiveScreenCaptureDevice, WebCore::MediaProducerMediaState::HasActiveWindowCaptureDevice,
        WebCore::MediaProducerMediaState::HasMutedScreenCaptureDevice, WebCore::MediaProducerMediaState::HasMutedWindowCaptureDevice,
        WebCore::MediaProducerMediaState::HasActiveSystemAudioCaptureDevice, WebCore::MediaProducerMediaState::HasMutedSystemAudioCaptureDevice }));
#endif
    const auto& load = m_state->load;
    message.AddUInt64("loadGeneration", load.generation);
    message.AddString("loadOutcome", load.outcome);
    message.AddBool("loadError", !load.errorDescription.isEmpty());
    message.AddString("loadErrorDescription", makeUTF8CString(load.errorDescription).legacyCStringPointer());
    message.AddString("loadErrorDomain", makeUTF8CString(load.errorDomain).legacyCStringPointer());
    message.AddString("loadErrorURL", makeUTF8CString(load.errorURL).legacyCStringPointer());
    message.AddInt32("loadErrorCode", load.errorCode);
    message.AddBool("loadErrorProvisional", load.errorProvisional);
    message.AddBool("loadErrorCertificate", !!load.errorCertificate);
    if (const auto& certificate = load.errorCertificate) {
        message.AddString("loadErrorCertificateHost", makeUTF8CString(certificate->host).legacyCStringPointer());
        message.AddString("loadErrorCertificateSHA256", makeUTF8CString(certificate->sha256).legacyCStringPointer());
        message.AddString("loadErrorCertificateSubject", makeUTF8CString(certificate->subject).legacyCStringPointer());
        message.AddString("loadErrorCertificateIssuer", makeUTF8CString(certificate->issuer).legacyCStringPointer());
        message.AddString("loadErrorCertificateProblem", makeUTF8CString(certificate->problem).legacyCStringPointer());
        message.AddString("loadErrorCertificateNames", makeUTF8CString(certificate->names).legacyCStringPointer());
        message.AddDouble("loadErrorCertificateValidFrom", certificate->validFrom);
        message.AddDouble("loadErrorCertificateValidUntil", certificate->validUntil);
    }
    message.AddUInt64("loadSuccessSequence", load.successSequence);
    message.AddString("loadSuccessURL", makeUTF8CString(load.successURL).legacyCStringPointer());
    message.AddString("loadSuccessTitle", makeUTF8CString(load.successTitle).legacyCStringPointer());
    // Which web process shows the page, and the page's identifier there,
    // for the host's debugging tools (BWebKitProcessDiagnostics).
    message.AddInt32("processID", m_page->legacyMainFrameProcess().processID());
    message.AddUInt64("pageIdentifier", m_page->webPageIDInMainFrameProcess().toUInt64());
    {
        std::lock_guard guard(m_state->mutex);
        message.AddMessenger("view", m_state->view);
    }
    m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

void WebView::handleMessage(const BMessage& message)
{
    if (message.what == viewResetCloseHaiku) {
        if (!m_state->closeRequestPending && !m_state->closeDecisionInFlight) {
            m_state->closeRequestApproved = false;
            m_state->closeApprovalInvalidated = false;
            ++m_state->closeRequestGeneration;
        }
        return;
    }
    if (message.what == viewRequestCloseHaiku) {
        if (m_state->closeRequestPending || m_state->closeRequestApproved)
            return;
        // Stop an existing load before the ordered TryClose IPC assesses the
        // current document. Failed/stalled loads must not trap the close path.
        // A new observed navigation after this point still invalidates it.
        if (m_page && m_page->pageLoadState().isLoading()) {
            stopLoadHaiku(m_state);
            m_page->stopLoading();
        }
        SUMMIT_QUIT_TRACE("close requested (%s)", m_page && m_page->pageLoadState().isLoading() ? "loading" : "loaded");
        m_state->closeRequestPending = true;
        m_state->closeApprovalInvalidated = false;
        m_state->closeNavigationGeneration = m_state->navigationGeneration;
        m_state->closeDocumentIdentifier = m_state->documentIdentifier;
        ++m_state->closeRequestGeneration;
        if (!m_page || m_page->tryClose())
            notifyCloseDecisionHaiku(m_state, true);
        return;
    }
    if (!m_page)
        return;
    switch (message.what) {
    case viewPreconnectHaiku: {
        URL url { String::fromUTF8(message.FindString("url")) };
        if (url.isValid() && url.protocolIs("https"_s))
            m_page->preconnectTo(ResourceRequest(WTF::move(url)));
        break;
    }
    case viewContinueCertificateHaiku:
    case viewLoadHaiku: {
        URL url;
        std::optional<ResourceRequest> retryRequest;
        if (message.what == viewContinueCertificateHaiku) {
            // Validation, trust and retry share the engine thread with all
            // navigation. Never rely on a host's possibly stale state copy.
            const auto& load = m_state->load;
            if (!message.GetUInt64("generation", 0)
                || message.GetUInt64("generation", 0) != load.generation
                || load.pending || load.stopped || strcmp(load.outcome, "failed")
                || !load.errorCertificate || !m_state->context)
                break;
            url = URL { load.errorURL };
            const auto& certificate = *load.errorCertificate;
            if (!url.isValid() || !url.protocolIs("https"_s)
                || !equalIgnoringASCIICase(url.host(), certificate.host)
                || certificate.sha256.isEmpty())
                break;
            m_state->context->allowServerCertificate(certificate.host, certificate.sha256);
            retryRequest = load.errorRequest;
            ++m_state->findRequestIdentifier;
            ++m_state->nativeDropRequest;
        } else
            url = URL { String::fromUTF8(message.FindString("url")) };
        const char* formData = message.GetString("formData", nullptr);
        if (formData && (!url.protocolIsInHTTPFamily() || strlen(formData) > 1024 * 1024))
            break;
        if (url.isValid()) {
            ResourceRequest request = retryRequest ? WTF::move(*retryRequest) : ResourceRequest(URL { url });
            if (formData) {
                request.setHTTPMethod("POST"_s);
                request.setHTTPContentType("application/x-www-form-urlencoded"_s);
                request.setHTTPBody(FormData::create(std::span { reinterpret_cast<const uint8_t*>(formData), strlen(formData) }));
            }
            auto fragmentDocument = request.httpMethod() == "GET"_s && url.hasFragmentIdentifier()
                && equalIgnoringFragmentIdentifier(url, m_page->pageLoadState().url())
                ? m_state->documentIdentifier : std::nullopt;
            String fragmentURL = fragmentDocument ? url.string() : String();
            navigationChangedHaiku(m_state);
            beginUnidentifiedLoadHaiku(m_state);
            const bigtime_t started = system_time();
            RefPtr navigation = m_page->loadRequest(WTF::move(request));
            SUMMIT_NAV_TRACE("loadRequest took %.1f ms (navigation %llu, web process %d)", (system_time() - started) / 1000.0,
                navigation ? static_cast<unsigned long long>(navigation->navigationID().object().toUInt64()) : 0ULL, m_page->legacyMainFrameProcess().processID());
            trackLoadHaiku(m_state, navigation.get());
            m_state->load.sameDocumentIdentifier = fragmentDocument;
            m_state->load.sameDocumentURL = WTF::move(fragmentURL);
            rememberNativeNavigationHaiku(*m_state, WTF::move(navigation));
            notifyState();
        }
        break;
    }
    case viewDownloadHaiku: {
        URL url { String::fromUTF8(message.FindString("url")) };
        if (url.isValid()) {
            BMessenger view;
            {
                std::lock_guard guard(m_state->mutex);
                view = m_state->view;
            }
            m_state->context->download(*m_page, ResourceRequest(WTF::move(url)), view);
        }
        break;
    }
#if ENABLE(POINTER_LOCK)
    case viewPointerUnlockHaiku:
        // The view gave the pointer back (Escape, focus lost).
        if (m_page)
            m_page->resetPointerLockState();
        break;
#endif
    case viewBackHaiku:
        // An entry further along, from the Back and Forward buttons' menus
        // (BWebKitView::GoToBackForwardItem).
        if (message.HasUInt64("item")) {
            if (RefPtr item = backForwardItemHaiku(*m_page, message.GetUInt64("item", 0))) {
                navigationChangedHaiku(m_state);
                beginUnidentifiedLoadHaiku(m_state);
                RefPtr navigation = m_page->goToBackForwardItem(*item);
                trackLoadHaiku(m_state, navigation.get());
                rememberNativeNavigationHaiku(*m_state, WTF::move(navigation));
                notifyState();
            }
            break;
        }
        if (m_page->pageLoadState().canGoBack()) {
            navigationChangedHaiku(m_state);
            beginUnidentifiedLoadHaiku(m_state);
            RefPtr navigation = m_page->goBack();
            trackLoadHaiku(m_state, navigation.get());
            rememberNativeNavigationHaiku(*m_state, WTF::move(navigation));
            notifyState();
        }
        break;
    case viewForwardHaiku:
        if (m_page->pageLoadState().canGoForward()) {
            navigationChangedHaiku(m_state);
            beginUnidentifiedLoadHaiku(m_state);
            RefPtr navigation = m_page->goForward();
            trackLoadHaiku(m_state, navigation.get());
            rememberNativeNavigationHaiku(*m_state, WTF::move(navigation));
            notifyState();
        }
        break;
    case viewReloadHaiku: {
        navigationChangedHaiku(m_state);
        beginUnidentifiedLoadHaiku(m_state);
        OptionSet<WebCore::ReloadOption> options;
        if (message.GetBool("from_origin", false))
            options.add(WebCore::ReloadOption::FromOrigin);
        RefPtr navigation = m_page->reload(options);
        trackLoadHaiku(m_state, navigation.get());
        rememberNativeNavigationHaiku(*m_state, WTF::move(navigation));
        notifyState();
        break;
    }
#if ENABLE(FULLSCREEN_API)
    case viewFullScreenResultHaiku:
        finishFullScreenRequest(message.GetUInt64("request", 0), message.GetBool("accepted", false));
        break;
    case viewExitFullScreenHaiku:
        if (auto* manager = m_page->fullScreenManager())
            manager->requestExitFullScreen();
        break;
#endif
    case viewStopHaiku:
        stopLoadHaiku(m_state);
        m_page->stopLoading();
        break;
    case viewAccessibilityRequestHaiku: {
        // The view's screen reader tree (AccessibilityMirrorHaiku) wants the
        // page's accessibility tree, or ("off") no more of it.
        const bool enabled = !message.GetBool("off", false);
        Ref process = m_page->legacyMainFrameProcess();
        process->sendWithAsyncReply(Messages::WebPage::AccessibilityTreeHaiku(enabled),
            [state = m_state, enabled, generation = message.GetUInt32("generation", 0)](String&& json) {
                if (!enabled)
                    return;
                // Also when there is no tree (or no web process): the
                // mirror waits for an answer before it asks again.
                BMessage tree(viewAccessibilityTreeHaiku);
                tree.AddString("json", json.isNull() ? "" : makeUTF8CString(json).legacyCStringPointer());
                tree.AddUInt32("generation", generation);
                BMessenger view;
                {
                    std::lock_guard guard(state->mutex);
                    view = state->view;
                }
                if (view.IsValid())
                    view.SendMessage(&tree, static_cast<BHandler*>(nullptr), 0);
            }, m_page->webPageIDInMainFrameProcess());
        break;
    }
    case viewAccessibilityActionHaiku:
        m_page->legacyMainFrameProcess().send(Messages::WebPage::AccessibilityActionHaiku(message.GetUInt64("node", 0),
            message.GetUInt32("action", 0)), m_page->webPageIDInMainFrameProcess());
        break;
    case viewEditHaiku: {
        uint32 command;
        if (message.FindUInt32("command", &command) != B_OK)
            break;
        String name;
        switch (command) {
        case B_CUT: name = "Cut"_s; break;
        case B_COPY: name = "Copy"_s; break;
        case B_PASTE: name = "Paste"_s; break;
        case B_SELECT_ALL: name = "SelectAll"_s; break;
        case B_UNDO: name = "Undo"_s; break;
        case B_REDO: name = "Redo"_s; break;
        default: break;
        }
        if (!name.isNull())
            m_page->executeEditCommand(name);
        break;
    }
    case viewZoomHaiku: {
        int32 direction;
        bool textOnly;
        if (message.FindInt32("direction", &direction) != B_OK
            || message.FindBool("textOnly", &textOnly) != B_OK
            || direction < -1 || direction > 1)
            break;
        if (!direction)
            m_page->setPageAndTextZoomFactors(1, 1);
        else {
            double current = textOnly ? m_page->textZoomFactor() : m_page->pageZoomFactor();
            double next = direction > 0 ? current * 1.1 : current / 1.1;
            if (std::isfinite(next) && next >= 0.5 && next <= 3) {
                if (textOnly)
                    m_page->setTextZoomFactor(next);
                else
                    m_page->setPageZoomFactor(next);
            }
        }
        notifyState();
        break;
    }
    case viewHideFindHaiku:
        m_page->hideFindUI();
        break;
    case viewFindHaiku: {
        uint64 identifier;
        const char* bytes;
        bool forward, caseSensitive, wrapSelection;
        if (message.FindUInt64("identifier", &identifier) != B_OK
            || message.FindString("query", &bytes) != B_OK
            || message.FindBool("forward", &forward) != B_OK
            || message.FindBool("caseSensitive", &caseSensitive) != B_OK
            || message.FindBool("wrapSelection", &wrapSelection) != B_OK)
            break;
        String query = String::fromUTF8(bytes);
        auto searchURL = m_page->pageLoadState().activeURL();
        auto reply = [state = m_state, identifier, query, searchURL](bool found, status_t error = B_OK) {
            if (state->closed || state->findRequestIdentifier != identifier)
                return;
            RefPtr client = state->client;
            if (!client || !client->page() || client->page()->pageLoadState().activeURL() != searchURL)
                return;
            if (error == B_OK && !client->page()->hasRunningProcess())
                error = B_NO_INIT;
            BMessage result(B_WEBKIT_FIND_RESULT);
            result.AddString("query", makeUTF8CString(query).legacyCStringPointer());
            result.AddUInt64("identifier", identifier);
            result.AddInt32("error", error);
            if (error == B_OK)
                result.AddBool("found", found);
            {
                std::lock_guard guard(state->mutex);
                result.AddMessenger("view", state->view);
            }
            state->target.SendMessage(&result, static_cast<BHandler*>(nullptr), 0);
        };
        if (query.isNull() || !m_page->hasRunningProcess()) {
            reply(false, query.isNull() ? B_BAD_VALUE : B_NO_INIT);
            break;
        }
        OptionSet<FindOptions> options { FindOptions::ShowHighlight };
        if (!forward)
            options.add(FindOptions::Backwards);
        if (!caseSensitive)
            options.add(FindOptions::CaseInsensitive);
        if (wrapSelection)
            options.add(FindOptions::WrapAround);
        m_page->findString(query, options, 1000, [reply = WTF::move(reply)](bool found) { reply(found); });
        break;
    }
    case viewGeometryHaiku: updateGeometry(); break;
    case viewAppearanceHaiku: m_page->effectiveAppearanceDidChange(); break;
    case viewDismissDataListHaiku:
        if (RefPtr picker = m_dataListSuggestions.get()) picker->close();
        break;
#if USE(COORDINATED_GRAPHICS)
    case viewDirectTargetHaiku:
        if (m_acceleratedBackingStore) {
            std::lock_guard guard(m_state->mutex);
            m_acceleratedBackingStore->setDirectTarget(m_state->directTarget);
        }
        break;
    case viewDirectRedisplayHaiku:
        if (m_acceleratedBackingStore)
            m_acceleratedBackingStore->requestDirectRedisplay();
        break;
#endif
    case viewPresentedHaiku: {
        uint64 identifier = 0;
        if (message.FindUInt64("identifier", &identifier) == B_OK)
            didPresent(identifier);
        break;
    }
#if ENABLE(DRAG_SUPPORT)
    case viewDragStartedHaiku:
        m_buttons = 0;
        m_page->didStartDrag();
        break;
    case viewDragEndedHaiku: {
        BPoint local = message.FindPoint("local"), screen = message.FindPoint("screen");
        m_page->dragEnded({ static_cast<int>(local.x), static_cast<int>(local.y) },
            { static_cast<int>(screen.x), static_cast<int>(screen.y) },
            OptionSet<WebCore::DragOperation>::fromRaw(message.GetUInt32("operation", 0)));
        m_buttons = 0;
        break;
    }
    case viewDragHaiku: {
        const char* phase = nullptr;
        if (message.FindString("phase", &phase) != B_OK || !phase)
            break;
        BPoint local = message.FindPoint("local"), screen = message.FindPoint("screen");
        if (!strcmp(phase, "entered") || !strcmp(phase, "drop")) {
            m_dragFiles.clear();
            m_dragData = { };
            const char* path = nullptr;
            for (int32 index = 0; message.FindString("path", index, &path) == B_OK; ++index)
                m_dragFiles.append(String::fromUTF8(path));
            const void* bytes = nullptr;
            ssize_t length = 0;
            if (message.FindData("org.webkit.drag-data", B_RAW_TYPE, &bytes, &length) == B_OK && length > 0 && length <= 1024 * 1024)
                m_dragData = WebCore::PasteboardCustomData::fromSharedBuffer(WebCore::SharedBuffer::create(std::span(static_cast<const uint8_t*>(bytes), length)).get());
            for (auto* type : { "text/plain", "text/html", "text/uri-list" }) {
                if (message.FindData(type, B_MIME_TYPE, &bytes, &length) == B_OK && length >= 0 && length <= 1024 * 1024)
                    m_dragData.writeString(String::fromLatin1(type), String::fromUTF8(std::span(static_cast<const char*>(bytes), length)));
            }
            for (auto* type : { "image/png", "image/jpeg", "image/gif", "image/webp" }) {
                if (message.FindData(type, B_MIME_TYPE, &bytes, &length) == B_OK && length > 0 && length <= 16 * 1024 * 1024)
                    m_dragData.writeData(String::fromLatin1(type), WebCore::SharedBuffer::create(std::span(static_cast<const uint8_t*>(bytes), length)));
            }
            // While a negotiated drag hovers, only its types are available.
            // WebCore's protected drag data store keeps these placeholders
            // unreadable until the actual MIME bytes arrive for the drop.
            if (!strcmp(phase, "entered")) {
                const char* offered = message.GetString("offeredType", "");
                if (!strcmp(offered, "image/png") || !strcmp(offered, "image/jpeg") || !strcmp(offered, "image/gif") || !strcmp(offered, "image/webp"))
                    m_dragData.writeData(String::fromLatin1(offered), WebCore::SharedBuffer::create());
                else if (!strcmp(offered, "text/plain") || !strcmp(offered, "text/html") || !strcmp(offered, "text/uri-list"))
                    m_dragData.writeString(String::fromLatin1(offered), emptyString());
            }
            m_dragOperations = OptionSet<WebCore::DragOperation>::fromRaw(message.GetUInt32("operations", static_cast<uint32_t>(WebCore::DragOperation::Copy)));
        }
        WebCore::DragData dragData(WebCore::IntPoint(local.x, local.y), WebCore::IntPoint(screen.x, screen.y), m_dragFiles, m_dragData,
            m_dragOperations, message.GetBool("copy", false) ? OptionSet { WebCore::DragApplicationFlags::IsCopyKeyDown } : OptionSet<WebCore::DragApplicationFlags> { },
            WebCore::anyDragDestinationAction(), m_page->webPageIDInMainFrameProcess());
        if (!strcmp(phase, "entered")) {
            m_page->resetCurrentDragInformation();
            m_page->dragEntered(dragData);
        } else if (!strcmp(phase, "updated"))
            m_page->dragUpdated(dragData);
        else if (!strcmp(phase, "exited")) {
            m_page->dragExited(dragData);
            m_page->resetCurrentDragInformation();
            m_dragFiles.clear();
            m_dragData.clear();
        } else if (!strcmp(phase, "drop")) {
            m_dropSource = { };
            message.FindMessenger("source", &m_dropSource);
            m_dropSession = message.GetUInt64("session", 0);
            m_dropScreenPoint = screen;
            m_page->performDragOperation(dragData, { }, { }, { });
        }
        break;
    }
#endif
    case viewInputHaiku: {
        BMessage native;
        if (message.FindMessage("event", &native) != B_OK)
            break;
        // SUMMIT_INPUT_DELAY_TRACE=1: input that waited over 20 ms for this
        // (the application) thread, which also runs every page's IPC.
        static const bool traceInputDelay = [] {
            const char* value = std::getenv("SUMMIT_INPUT_DELAY_TRACE");
            return value && value[0] == '1' && !value[1];
        }();
        if (traceInputDelay) {
            bigtime_t sentAt = message.GetInt64("summit:sentAt", 0);
            bigtime_t waited = sentAt ? system_time() - sentAt : 0;
            if (waited > 20000)
                std::fprintf(stderr, "Summit input delay: what=0x%08lx waited=%.1f ms\n", static_cast<unsigned long>(native.what), waited / 1000.0);
        }
        BPoint local = message.FindPoint("local"), screen = message.FindPoint("screen");
        if (auto key = NativeWebKeyboardEvent::create(native))
            m_page->handleKeyboardEvent(key.releaseNonNull());
        else if (auto wheel = NativeWebWheelEvent::create(native, local, screen))
            m_page->handleNativeWheelEvent(wheel.releaseNonNull());
        else if (auto mouse = NativeWebMouseEvent::create(native, local, screen, m_buttons, message.FindPoint("movement"))) {
            if (native.what == B_MOUSE_DOWN) {
                if (RefPtr picker = m_dataListSuggestions.get()) picker->close();
            }
            m_buttons = mouse->buttons();
            m_page->handleMouseEvent(mouse.releaseNonNull());
        }
        break;
    }
    default: break;
    }
}

Ref<DrawingAreaProxy> WebView::createDrawingAreaProxy(WebProcessProxy& process)
{
#if USE(COORDINATED_GRAPHICS)
    return DrawingAreaProxyCoordinatedGraphics::create(*m_page, process);
#else
    return DrawingAreaProxyHaiku::create(*m_page, process);
#endif
}

void WebView::updateGeometry()
{
    if (!m_page)
        return;
    auto current = geometry();
    // Geometry/focus changes can move the anchor or hide its tab.
    if (RefPtr picker = m_dataListSuggestions.get()) picker->close();
    m_page->legacyMainFrameProcess().send(Messages::WebPage::SetWindowFrameHaiku(FloatRect(current.windowFrame)), m_page->webPageIDInMainFrameProcess());
    // The screen's density changes when monitors are rearranged or rescaled.
    if (current.scale > 0)
        m_page->setIntrinsicDeviceScaleFactor(current.scale);
    if (auto* drawingArea = m_page->drawingArea())
        drawingArea->setSize(current.size);
    // IsVisuallyIdle (not shown) is what lets WebCore throttle a hidden
    // page's timers (Page::updateTimerThrottlingState).
    m_page->activityStateDidChange({ ActivityState::IsFocused, ActivityState::WindowIsActive,
        ActivityState::IsVisible, ActivityState::IsInWindow, ActivityState::IsVisuallyIdle });
    if (!current.visible && m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
    // A view hidden for ten minutes lets go of the frame it keeps for being
    // shown again at once (one buffer of the window's size: 9-20 MiB a tab).
    // Its web process released its own buffers long before (the compositor's
    // hidden release, after 30 s); shown again, the view is white for the
    // 40-140 ms its first new frame takes. SUMMIT_HIDDEN_FRAME_RELEASE_S
    // changes the delay (0 keeps the frame).
    if (current.visible != m_state->lastGeometryVisible) {
        m_state->lastGeometryVisible = current.visible;
        auto generation = ++m_state->hiddenFrameGeneration;
        static const double delay = [] {
            const char* value = getenv("SUMMIT_HIDDEN_FRAME_RELEASE_S");
            return value && *value ? std::max(0.0, atof(value)) : 600.0;
        }();
        if (!current.visible && delay > 0) {
            RunLoop::mainSingleton().dispatchAfter(Seconds(delay), [weakState = std::weak_ptr<WebViewStateHaiku>(m_state), generation] {
                auto state = weakState.lock();
                if (!state || state->hiddenFrameGeneration != generation || state->lastGeometryVisible)
                    return;
                state->presenter.dropFrame();
            });
        }
    }
    if (!current.visible) {
        m_page->endColorPicker();
        if (RefPtr picker = m_dateTimePicker.get())
            picker->endPicker();
    }
}

void WebView::setViewNeedsDisplay(const Region&)
{
    BMessage message(viewFrameHaiku);
    sendToView(message);
}

#if USE(COORDINATED_GRAPHICS)
void WebView::updateAcceleratedSurface(uint64_t surfaceID)
{
    if (!m_acceleratedBackingStore) {
        if (!surfaceID)
            return;
        m_acceleratedBackingStore = AcceleratedBackingStore::create(*m_page);
        std::lock_guard guard(m_state->mutex);
        m_acceleratedBackingStore->setDirectTarget(m_state->directTarget);
    }
    m_acceleratedBackingStore->updateSurfaceID(surfaceID);
}
#endif

void WebView::presentBitmapHaiku(Ref<ShareableBitmap>&& bitmap, const IntSize& size, float scale, CompletionHandler<void()>&& callback)
{
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
    auto current = geometry();
    auto identifier = ++m_presentationIdentifier;
    if (m_state->closed || !current.visible || !m_state->presenter.publish(identifier, bitmap, size, scale)) {
        callback();
        return;
    }
    m_presentationCallback = WTF::move(callback);
    BMessenger view;
    {
        std::lock_guard guard(m_state->mutex);
        view = m_state->view;
    }
    BMessage message(viewFrameHaiku);
    if (std::getenv("SUMMIT_UI_FRAME_STATS"))
        message.AddInt64("summit:queuedMicros", system_time());
    if (view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK)
        std::exchange(m_presentationCallback, { })();
}

void WebView::presentedDirectlyHaiku()
{
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
    m_state->presentedDirectly = true;
    m_state->directFrames++;
    // The view has nothing to draw, but frame counts (Summit's benchmarks)
    // still see the frame.
    BMessenger view;
    {
        std::lock_guard guard(m_state->mutex);
        view = m_state->view;
    }
    BMessage message(viewFrameHaiku);
    message.AddBool("direct", true);
    if (std::getenv("SUMMIT_UI_FRAME_STATS"))
        message.AddInt64("summit:queuedMicros", system_time());
    view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

void WebView::presentSharedFrameHaiku(std::shared_ptr<const BBitmap>&& image, const IntSize& size, float scale, const Vector<IntRect, 1>& damage,
    CompletionHandler<void()>&& drawn)
{
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
    bool wasPresentingDirectly = m_state->presentedDirectly.exchange(false);
    auto current = geometry();
    auto identifier = ++m_presentationIdentifier;
    if (m_state->closed || !current.visible || !m_state->presenter.publishShared(identifier, WTF::move(image), size, scale)) {
        m_presentationNeedsFullRedraw = true;
        if (drawn)
            drawn();
        return;
    }
    if (drawn && wasPresentingDirectly) {
        // A page that puts its frames into the screen itself sends one
        // through app_server now and then, for app_server's own copy. Its view
        // does not draw then (on the laptop not once in thousands of such
        // frames), so holding the web process until it did, or for the 100 ms
        // below, stopped the page that long three or four times a second while
        // it scrolled or animated. The swap chain's other buffer takes the next
        // frame, so this one is not drawn into while the view might draw it.
        RunLoop::mainSingleton().dispatch([drawn = WTF::move(drawn)]() mutable { drawn(); });
    } else if (drawn) {
        m_presentationCallback = WTF::move(drawn);
        RunLoop::mainSingleton().dispatchAfter(100_ms, [protectedThis = Ref { *this }, identifier] {
            if (protectedThis->m_presentationIdentifier == identifier && protectedThis->m_presentationCallback)
                std::exchange(protectedThis->m_presentationCallback, { })();
        });
    }
    BMessenger view;
    {
        std::lock_guard guard(m_state->mutex);
        view = m_state->view;
    }
    BMessage message(viewFrameHaiku);
    // Redraw only what changed, in the view's logical coordinates, rounded
    // outwards so a fractional scale never leaves a sliver behind.
    static const bool traceDamage = [] {
        const char* value = std::getenv("SUMMIT_SWAPCHAIN_TRACE");
        return value && *value && std::strcmp(value, "0");
    }();
    if (traceDamage) {
        std::fprintf(stderr, "Summit present: id=%llu size=%dx%d scale=%.2f full=%d damage=%zu", static_cast<unsigned long long>(identifier),
            size.width(), size.height(), scale, m_presentationNeedsFullRedraw ? 1 : 0, static_cast<size_t>(damage.size()));
        for (auto& rect : damage)
            std::fprintf(stderr, " [%d,%d %dx%d]", rect.x(), rect.y(), rect.width(), rect.height());
        std::fprintf(stderr, "\n");
    }
    // One empty rectangle: the frame changed nothing (AcceleratedSurface::
    // didRenderFrame()). It replaces the previous one, whose buffer goes back
    // to the web process, but its pixels are on the screen already.
    if (damage.size() == 1 && damage[0].isEmpty() && !m_presentationNeedsFullRedraw) {
        if (m_presentationCallback)
            std::exchange(m_presentationCallback, { })();
        return;
    }
    if (!std::exchange(m_presentationNeedsFullRedraw, false) && scale > 0) {
        for (auto& rect : damage) {
            BRect logical(std::floor(rect.x() / scale), std::floor(rect.y() / scale),
                std::ceil(rect.maxX() / scale) - 1, std::ceil(rect.maxY() / scale) - 1);
            if (logical.IsValid())
                message.AddRect("damage", logical);
        }
    }
    if (std::getenv("SUMMIT_UI_FRAME_STATS"))
        message.AddInt64("summit:queuedMicros", system_time());
    view.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

void WebView::didPresent(uint64_t identifier)
{
    if (identifier == m_presentationIdentifier && m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
}

void WebView::processDidExit()
{
#if ENABLE(WEBUSB)
    ++m_state->usbGeneration;
    if (m_page && m_state->context)
        m_state->context->usb()->cancelPage(m_page->identifier().toUInt64());
#endif
#if ENABLE(WEB_BLUETOOTH)
    ++m_state->bluetoothGeneration;
    if (m_page && m_state->context)
        m_state->context->bluetooth()->cancelPage(m_page->identifier().toUInt64());
#endif
#if ENABLE(FULLSCREEN_API)
    closeFullScreenManager();
#endif
    m_state->load.pending = false;
    m_state->load.identified = false;
    m_state->load.outcome = "process-exited";
    clearLoadErrorHaiku(m_state->load);
    m_state->dialogs->cancelAll();
    BMessage dismissDialogs(javaScriptDialogsCancelHaiku);
    sendToView(dismissDialogs);
    ++m_state->findRequestIdentifier;
    ++m_state->nativeDropRequest;
    m_undoController.clearAllEditCommands();
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
    // A dead process has no replacement document whose unload needs checking.
    m_state->closeApprovalInvalidated = false;
    m_state->closeNavigationGeneration = m_state->navigationGeneration;
    m_state->closeDocumentIdentifier = m_state->documentIdentifier;
    notifyState(B_WEBKIT_PROCESS_EXITED);
    if (m_state->closeRequestPending)
        notifyCloseDecisionHaiku(m_state, true);
    resetAccessibilityHaiku();
}

void WebView::didRelaunchProcess()
{
    updateGeometry();
    notifyState();
    resetAccessibilityHaiku();
}

void WebView::pageClosed()
{
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
}

void WebView::toolTipChanged(const String&, const String& text)
{
    BMessage message(viewTooltipHaiku);
    message.AddString("text", makeUTF8CString(text).legacyCStringPointer());
    sendToView(message);
}

void WebView::setCursor(const Cursor& cursor)
{
    // BCursor::Archive and BCursor(BMessage*) are unimplemented, even for
    // system cursors. Send the keyword or actual pixels to the view instead.
    BMessage message(viewCursorHaiku);
    message.AddUInt32("cursor_type", static_cast<uint32>(cursor.type()));
    if (cursor.type() == Cursor::Type::Custom) {
        RefPtr image = cursor.image();
        float scale = 1;
#if ENABLE(MOUSE_CURSOR_SCALE)
        scale = cursor.imageScaleFactor();
#endif
        // The image scale belongs to image-set()/SVG rasterization. The hot
        // spot is already in CSS coordinates (as in CursorMac). BCursor takes
        // logical pixels; air/OS app_server scales both the bitmap and hot spot
        // for the display. Multiplying by deviceScaleFactor here doubles that.
        if (image && std::isfinite(scale) && scale > 0) {
            FloatSize size = image->size() / scale;
            // Match WebCore's 128 CSS pixel cursor limit and bound allocations
            // independently of the untrusted cursor arriving over process IPC.
            if (std::isfinite(size.width()) && std::isfinite(size.height())
                && size.width() > 0 && size.height() > 0 && size.width() <= 128 && size.height() <= 128) {
                IntSize pixelsSize = expandedIntSize(size);
                RefPtr buffer = ImageBuffer::create(FloatSize(pixelsSize), RenderingMode::Unaccelerated,
                    RenderingPurpose::DOM, 1, ColorSpace::SRGB(), PixelFormat::BGRA8);
                if (buffer) {
                    buffer->context().drawNativeImage(*image, FloatRect { FloatPoint { }, size },
                        FloatRect { FloatPoint { }, image->size() });
                    // app_server blends cursor channels as premultiplied data.
                    auto pixels = buffer->getPixelBuffer({ AlphaPremultiplication::Premultiplied,
                        PixelFormat::BGRA8, ColorSpace::SRGB() }, IntRect { IntPoint { }, pixelsSize });
                    if (pixels && pixels->bytes().size() == static_cast<size_t>(pixelsSize.width() * pixelsSize.height() * 4)) {
                        message.AddInt32("width", pixelsSize.width());
                        message.AddInt32("height", pixelsSize.height());
                        message.AddPoint("hotspot", BPoint(std::clamp(cursor.hotSpot().x(), 0, pixelsSize.width() - 1),
                            std::clamp(cursor.hotSpot().y(), 0, pixelsSize.height() - 1)));
                        message.AddData("pixels", B_RAW_TYPE, pixels->bytes().data(), pixels->bytes().size());
                    }
                }
            }
        }
    }
    sendToView(message);
}

void WebView::registerEditCommand(Ref<WebEditCommandProxy>&& command, UndoOrRedo kind) { m_undoController.registerEditCommand(WTF::move(command), kind); }
void WebView::clearAllEditCommands() { m_undoController.clearAllEditCommands(); }
bool WebView::canUndoRedo(UndoOrRedo kind) { return m_undoController.canUndoRedo(kind); }
void WebView::executeUndoRedo(UndoOrRedo kind)
{
    if (m_undoController.canUndoRedo(kind))
        m_undoController.executeUndoRedo(kind);
}
IntPoint WebView::screenToRootView(const IntPoint& point) { return point - toIntSize(geometry().screenOrigin); }
IntPoint WebView::rootViewToScreen(const IntPoint& point) { return point + toIntSize(geometry().screenOrigin); }
IntRect WebView::rootViewToScreen(const IntRect& rect) { auto result = rect; result.move(toIntSize(geometry().screenOrigin)); return result; }

RefPtr<WebPopupMenuProxy> WebView::createPopupMenuProxy(WebPageProxy& page) { return WebPopupMenuProxyHaiku::create(m_state, page.popupMenuClient()); }
RefPtr<WebColorPicker> WebView::createColorPicker(WebPageProxy& page, const Color&, ColorControlSupportsAlpha, Vector<Color>&& suggestions, std::optional<FrameIdentifier> frame)
{
    return WebColorPickerHaiku::create(page, m_state, WTF::move(suggestions), frame);
}
RefPtr<WebDataListSuggestionsDropdown> WebView::createDataListSuggestionsDropdown(WebPageProxy& page)
{
    auto picker = WebDataListSuggestionsDropdownHaiku::create(page, m_state);
    m_dataListSuggestions = picker.get();
    return picker;
}
RefPtr<WebDateTimePicker> WebView::createDateTimePicker(WebPageProxy& page)
{
    auto picker = WebDateTimePickerHaiku::create(page, m_state);
    m_dateTimePicker = picker.get();
    return picker;
}

#if ENABLE(CONTEXT_MENUS)
#if ENABLE(WK_WEB_EXTENSIONS)
// Extension items: the shared part (which items, their tokens, menus.onShown)
// is Extensions/haiku/WebExtensionContextMenusHaiku.cpp, which Android uses
// too; this puts them in the host's menu message.
static void addExtensionMenuEntriesHaiku(BMessage& into, const Vector<ExtensionMenuEntryHaiku>& entries)
{
    for (const auto& entry : entries) {
        BMessage item;
        if (entry.separator) {
            item.AddBool("separator", true);
            into.AddMessage("item", &item);
            continue;
        }
        addTextHaiku(item, "title", entry.title);
        item.AddBool("enabled", entry.enabled);
        item.AddBool("checkable", entry.checkable);
        item.AddBool("checked", entry.checked);
        item.AddBool("radio", entry.radio);
        if (!entry.iconBGRA.isEmpty())
            item.AddData("icon_bgra", B_RAW_TYPE, entry.iconBGRA.span().data(), entry.iconBGRA.size());
        if (!entry.children.isEmpty())
            addExtensionMenuEntriesHaiku(item, entry.children);
        else
            item.AddUInt64("token", entry.token);
        into.AddMessage("item", &item);
    }
}

// The open context menu, for menus.refresh and menus.onHidden: what it was
// made for and the extensions told of it (menus.onShown).
struct ShownExtensionMenuHaiku {
    std::weak_ptr<WebViewStateHaiku> state;
    WeakPtr<WebPageProxy> page;
    ContextMenuContextData context;
    FrameInfoData frame;
    Vector<WeakPtr<WebExtensionContext>> shown;
};

static std::optional<ShownExtensionMenuHaiku>& shownExtensionMenuHaiku()
{
    static NeverDestroyed<std::optional<ShownExtensionMenuHaiku>> menu;
    return menu.get();
}

static void addExtensionMenusHaiku(BMessage& message, WebPageProxy& page, const ContextMenuContextData& contextData, const FrameInfoData& fallbackFrame,
    Vector<WeakPtr<WebExtensionContext>>* shown = nullptr)
{
    for (auto& menu : extensionMenusForContextHaiku(page, contextData, fallbackFrame, shown)) {
        BMessage extension;
        addExtensionMenuEntriesHaiku(extension, menu.entries);
        addTextHaiku(extension, "name", menu.extensionName);
        message.AddMessage("extension", &extension);
    }
    // menus.overrideContext without showDefaults: the browser leaves its own items out.
    if (extensionMenuHidesDefaultsHaiku())
        message.AddBool("extension_items_only", true);
}

void refreshExtensionMenusHaiku(WebExtensionContext& context)
{
    ASSERT(RunLoop::isMain());
    auto& menu = shownExtensionMenuHaiku();
    if (!menu || !menu->shown.containsIf([&](auto& item) { return item.get() == &context; }))
        return;
    RefPtr page = menu->page.get();
    auto state = menu->state.lock();
    if (!page || page->isClosed() || !state || state->closed)
        return;
    BMessage message(B_WEBKIT_CONTEXT_MENU_EXTENSIONS);
    addExtensionMenusHaiku(message, *page, menu->context, menu->frame);
    sendToHostHaiku(state, message);
}

void contextMenuClosedHaiku(WebPageProxy& page)
{
    ASSERT(RunLoop::isMain());
    auto& menu = shownExtensionMenuHaiku();
    if (!menu || menu->page.get() != &page)
        return;
    auto shown = WTF::move(menu->shown);
    menu.reset();
    fireExtensionMenusHiddenHaiku(WTF::move(shown));
}
#else
void performExtensionMenuItemHaiku(uint64_t) { }
#endif

// The frame of each page's last context menu on a misspelt word, for
// performSpellingCommandHaiku(). Main thread only.
static std::map<uint64_t, FrameInfoData>& spellingMenuFramesHaiku()
{
    static NeverDestroyed<std::map<uint64_t, FrameInfoData>> frames;
    return frames.get();
}

// The host builds its own native menu from what was clicked; WebKit's
// proposed items (and their actions) are not used, except the spelling
// guesses.
class PendingContextMenuHaiku final : public WebContextMenuProxy {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(PendingContextMenuHaiku);
public:
    PendingContextMenuHaiku(std::weak_ptr<WebViewStateHaiku> state, WebPageProxy& page, FrameInfoData&& frame, ContextMenuContextData&& context, const UserData& data)
        : WebContextMenuProxy(page, WTF::move(frame), WTF::move(context), data), m_state(std::move(state)) { }
private:
    void showContextMenuWithItems(Vector<Ref<WebContextMenuItem>>&& items) override
    {
        m_proposedItems = WTF::move(items);
        if (auto state = m_state.lock(); state && !state->closed) {
            BMessage message(B_WEBKIT_CONTEXT_MENU);
            const auto location = m_context.menuLocation();
            message.AddPoint("where", BPoint(location.x(), location.y()));
            addTextHaiku(message, "selected_text", m_context.selectedText());
            addTextHaiku(message, "frame_url", m_frameInfo.request.url().string());
            message.AddBool("main_frame", isMainFrameHaiku(m_frameInfo, page()));
            if (const auto& hit = m_context.webHitTestResultData()) {
                addTextHaiku(message, "link_url", hit->absoluteLinkURL);
                addTextHaiku(message, "link_label", hit->linkLabel);
                addTextHaiku(message, "link_title", hit->linkTitle);
                addTextHaiku(message, "link_filename", hit->linkSuggestedFilename);
                addTextHaiku(message, "image_url", hit->absoluteImageURL);
                addTextHaiku(message, "image_filename", hit->imageSuggestedFilename);
                addTextHaiku(message, "media_url", hit->absoluteMediaURL);
                message.AddBool("editable", hit->isContentEditable);
                message.AddBool("selected", hit->isSelected);
                message.AddBool("downloadable_media", hit->isDownloadableMedia);
            }
            // WebCore proposes spelling guesses for a misspelt word under the
            // pointer (Ignore and Learn come with them); the host offers them.
            bool misspelled = false;
            for (auto& item : m_proposedItems) {
                const auto action = item->data().action();
                if (action == ContextMenuItemTagSpellingGuess)
                    addTextHaiku(message, "spelling_guess", item->data().title());
                if (action == ContextMenuItemTagSpellingGuess || action == ContextMenuItemTagNoGuessesFound
                    || action == ContextMenuItemTagLearnSpelling)
                    misspelled = true;
            }
            if (misspelled) {
                message.AddBool("misspelled", true);
                if (RefPtr page = this->page())
                    spellingMenuFramesHaiku().insert_or_assign(page->identifier().toUInt64(), m_frameInfo);
            }
#if ENABLE(WK_WEB_EXTENSIONS)
            if (RefPtr page = this->page()) {
                // A menu replaces the last one, which closed first.
                if (auto& last = shownExtensionMenuHaiku(); last && last->page)
                    contextMenuClosedHaiku(*last->page);
                ShownExtensionMenuHaiku shown { m_state, *page, m_context, m_frameInfo, { } };
                addExtensionMenusHaiku(message, *page, m_context, m_frameInfo, &shown.shown);
                shownExtensionMenuHaiku() = WTF::move(shown);
            }
#endif
            sendToHostHaiku(state, message);
        }
        if (RefPtr page = this->page())
            page->didDismissContextMenu(m_frameInfo);
    }

    const std::weak_ptr<WebViewStateHaiku> m_state;
    Vector<Ref<WebContextMenuItem>> m_proposedItems;
};

void performSpellingCommandHaiku(WebPageProxy& page, uint32_t command, const String& word)
{
    ASSERT(RunLoop::isMain());
    auto frame = spellingMenuFramesHaiku().find(page.identifier().toUInt64());
    if (frame == spellingMenuFramesHaiku().end())
        return;
    auto frameInfo = frame->second;
    switch (command) {
    case B_WEBKIT_SPELLING_REPLACE:
        // WebCore takes the word around the caret (Unix editing) and
        // replaces it, as for its own menu's guesses.
        if (!word.isEmpty())
            page.contextMenuItemSelected(WebContextMenuItemData(ContextMenuItemType::Action, ContextMenuItemTagSpellingGuess, String { word }, true, false), frameInfo);
        break;
    case B_WEBKIT_SPELLING_IGNORE:
    case B_WEBKIT_SPELLING_LEARN:
        // Ignore and Learn act on the selection: select the word first.
        page.executeEditCommand("SelectWord"_s, { });
        page.contextMenuItemSelected(WebContextMenuItemData(ContextMenuItemType::Action,
            command == B_WEBKIT_SPELLING_LEARN ? ContextMenuItemTagLearnSpelling : ContextMenuItemTagIgnoreSpelling,
            String { }, true, false), frameInfo);
        break;
    }
    spellingMenuFramesHaiku().erase(frame);
}

Ref<WebContextMenuProxy> WebView::createContextMenuProxy(WebPageProxy& page, FrameInfoData&& frame, ContextMenuContextData&& context, const UserData& data)
{
    return adoptRef(*new PendingContextMenuHaiku(m_state, page, WTF::move(frame), WTF::move(context), data));
}
#endif

// A page reading the clipboard (navigator.clipboard.read(), readText(), or
// execCommand("paste")) gets what it copied itself, as in other browsers.
// Anything else needs the user's click on a Paste menu at the element, as in
// Safari: Escape or a click elsewhere denies it.
void WebView::requestDOMPasteAccess(DOMPasteAccessCategory, DOMPasteRequiresInteraction requiresInteraction, FrameIdentifier, const IntRect& elementRect, const String& originIdentifier, CompletionHandler<void(DOMPasteAccessResponse)>&& callback)
{
    if (requiresInteraction == DOMPasteRequiresInteraction::No && be_clipboard && be_clipboard->Lock()) {
        String origin;
        const void* bytes = nullptr;
        ssize_t length = 0;
        if (BMessage* data = be_clipboard->Data(); data
            && data->FindData("org.webkit.haiku.custom-pasteboard-data", B_RAW_TYPE, &bytes, &length) == B_OK && length > 0)
            origin = PasteboardCustomData::fromSharedBuffer(SharedBuffer::create(std::span(static_cast<const uint8_t*>(bytes), length))).origin();
        be_clipboard->Unlock();
        if (!origin.isEmpty() && origin == originIdentifier) {
            callback(DOMPasteAccessResponse::GrantedForGesture);
            return;
        }
    }
    if (!m_page || m_state->closed) {
        callback(DOMPasteAccessResponse::DeniedForGesture);
        return;
    }
    // WebCore names the element only on iOS: otherwise the menu opens at the
    // pointer, where the click that asked for the paste was, or in the
    // middle of the page for a key press.
    BPoint where;
    if (!elementRect.isEmpty()) {
        auto rect = rootViewToScreen(elementRect);
        where = BPoint(rect.x(), rect.maxY() + 2);
    } else {
        auto view = IntRect(rootViewToScreen(IntPoint()), geometry().size);
        uint32 buttons = 0;
        if (get_mouse(&where, &buttons) != B_OK || !view.contains(IntPoint(where.x, where.y)))
            where = BPoint(view.center().x(), view.center().y());
    }
    // BPopUpMenu::Go() blocks while it tracks the pointer: on a thread of its
    // own, so the browser's other work goes on meanwhile. The page's web
    // process waits for the answer, as in other WebKit browsers.
    auto completion = std::make_shared<CompletionHandler<void(DOMPasteAccessResponse)>>(WTF::move(callback));
    std::thread([completion, where]() mutable {
        auto* menu = new BPopUpMenu("paste", false, false);
        menu->AddItem(new BMenuItem("Paste", nullptr));
        BMenuItem* chosen = menu->Go(where, false, true);
        const bool granted = chosen;
        delete menu;
        RunLoop::mainSingleton().dispatch([completion = WTF::move(completion), granted] {
            (*completion)(granted ? DOMPasteAccessResponse::GrantedForGesture : DOMPasteAccessResponse::DeniedForGesture);
        });
    }).detach();
}

void WebView::processWillSwap()
{
#if ENABLE(FULLSCREEN_API)
    closeFullScreenManager();
#endif
    // PageClient's default treats a normal navigation swap as a process exit.
    // Preserve the in-flight load and tab state while dropping the old
    // process's outstanding presentation callback.
    if (m_presentationCallback)
        std::exchange(m_presentationCallback, { })();
}

void WebView::notifyWebAuthnUnhandled(bool create)
{
    BMessage message(B_WEBKIT_WEBAUTHN_UNHANDLED);
    message.AddMessenger("view", nativeView());
    message.AddBool("create", create);
    m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

bool WebView::sendPasskeyRequest(BMessage& message)
{
    if (!takesPasskeyRequests())
        return false;
    message.AddMessenger("view", nativeView());
    return m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) == B_OK;
}

#if ENABLE(FULLSCREEN_API)
void WebView::requestFullScreen(bool enter, CompletionHandler<void(bool)>&& completion)
{
    if (m_fullScreenCompletion || (enter && (!geometry().visible || !geometry().active)))
        return completion(false);
    m_fullScreenRequested = enter;
    m_fullScreenCompletion = WTF::move(completion);
    auto request = ++m_fullScreenRequest;
    BMessage message(B_WEBKIT_FULLSCREEN_REQUESTED);
    message.AddMessenger("view", nativeView());
    message.AddBool("fullscreen", enter);
    message.AddUInt64("request", request);
    if (m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK) {
        finishFullScreenRequest(request, false);
        return;
    }
    RunLoop::mainSingleton().dispatchAfter(5_s, [weakThis = WeakPtr { *this }, request] {
        if (weakThis)
            weakThis->finishFullScreenRequest(request, false);
    });
}

void WebView::finishFullScreenRequest(uint64_t request, bool accepted)
{
    if (request != m_fullScreenRequest || !m_fullScreenCompletion)
        return;
    if (accepted)
        m_fullScreen = m_fullScreenRequested;
    auto completion = std::exchange(m_fullScreenCompletion, { });
    if (!accepted)
        closeFullScreenManager();
    completion(accepted);
}

void WebView::enterFullScreen(WebCore::FloatSize, CompletionHandler<void(bool)>&& completion)
{
    requestFullScreen(true, WTF::move(completion));
}

void WebView::exitFullScreen(CompletionHandler<void()>&& completion)
{
    requestFullScreen(false, [completion = WTF::move(completion)](bool) mutable { completion(); });
}

void WebView::closeFullScreenManager()
{
    bool restore = m_fullScreen || m_fullScreenCompletion || m_fullScreenRequested;
    m_fullScreen = false;
    m_fullScreenRequested = false;
    ++m_fullScreenRequest;
    if (restore) {
        BMessage message(B_WEBKIT_FULLSCREEN_REQUESTED);
        message.AddMessenger("view", nativeView());
        message.AddBool("fullscreen", false);
        message.AddUInt64("request", 0);
        m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
    if (auto completion = std::exchange(m_fullScreenCompletion, { }))
        completion(false);
}
#endif

} // namespace WebKit

void BWebKitSetNavigationCheck(BWebKitNavigationCheck check, void* cookie)
{
    auto& holder = WebKit::navigationCheckHaiku();
    std::lock_guard guard(holder.mutex);
    holder.check = check;
    holder.cookie = cookie;
}
