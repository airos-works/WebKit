/*
 * Copyright (C) 2017 Igalia S.L.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * along with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#include "config.h"
#include "WebKitNavigationClient.h"

#include "APINavigationAction.h"
#include "APINavigationClient.h"
#include "FrameInfoData.h"
#include "WebFrameProxy.h"
#include "WebKitBackForwardListPrivate.h"
#include "WebKitDownloadPrivate.h"
#include "WebKitNavigationPolicyDecisionPrivate.h"
#include "WebKitPrivate.h"
#include "WebKitResponsePolicyDecisionPrivate.h"
#include "WebKitURIResponsePrivate.h"
#include "WebKitWebContextPrivate.h"
#include "WebKitWebViewPrivate.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "SummitExtensionsWPE.h"
#endif
#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)
#include "SummitContentBlockerWPE.h"
#include <WebCore/ContentRuleListResults.h>
#endif
#if USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)
#include "APINavigationAction.h"
#include "APIWebsitePolicies.h"
#include "SummitFingerprintingWPE.h"
#include "WebKitPolicyDecisionPrivate.h"
#endif
#include <wtf/glib/GLibExtras.h>
#include <wtf/glib/GUniquePtr.h>
#include <wtf/text/CString.h>

#if ENABLE(2022_GLIB_API)
#include "WebKitNetworkSessionPrivate.h"
#endif

using namespace WebKit;
using namespace WebCore;

class NavigationClient : public API::NavigationClient {
public:
    explicit NavigationClient(WebKitWebView* webView)
        : m_webView(webView)
    {
    }

private:
    void didStartProvisionalNavigation(WebPageProxy&, const ResourceRequest&, API::Navigation* navigation, API::Object* /* userData */) override
    {
        webkitWebViewLoadChanged(m_webView, WEBKIT_LOAD_STARTED, navigation);
    }

    void didReceiveServerRedirectForProvisionalNavigation(WebPageProxy&, API::Navigation*, API::Object* /* userData */) override
    {
        webkitWebViewLoadChanged(m_webView, WEBKIT_LOAD_REDIRECTED);
    }

    void didFailProvisionalNavigationWithError(WebPageProxy&, FrameInfoData&& frameInfo, API::Navigation*, const URL&, const ResourceError& resourceError, API::Object* /* userData */) override
    {
        RefPtr frame = WebFrameProxy::webFrame(frameInfo.frameID);
        if (!frame || !frame->isMainFrame())
            return;
        GUniquePtr<GError> error(g_error_new_literal(gQuarkFromString(makeUTF8CString(resourceError.domain())),
            toWebKitError(resourceError.errorCode()), makeUTF8CString(resourceError.localizedDescription()).legacyCStringPointer()));
        if (resourceError.tlsErrors()) {
            webkitWebViewLoadFailedWithTLSErrors(m_webView, resourceError.failingURL().string(), error.get(),
                static_cast<GTlsCertificateFlags>(resourceError.tlsErrors()), resourceError.certificate());
        } else
            webkitWebViewLoadFailed(m_webView, WEBKIT_LOAD_STARTED, resourceError.failingURL().string(), error.get());
    }

    void didCommitNavigation(WebPageProxy& page, API::Navigation* navigation, API::Object* /* userData */) override
    {
#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)
        SummitContentBlockerWPE::singleton().navigationCommitted(page, navigation);
#else
        UNUSED_PARAM(page);
        UNUSED_PARAM(navigation);
#endif
        webkitWebViewLoadChanged(m_webView, WEBKIT_LOAD_COMMITTED);
    }

#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)
    // What Summit's content blocker did on the page (#346), for its shield.
    void contentRuleListNotification(WebPageProxy& page, URL&& url, ContentRuleListResults&& results) override
    {
        SummitContentBlockerWPE::singleton().contentRuleListNotification(page, url, results);
    }
#endif

    void didFinishNavigation(WebPageProxy&, API::Navigation*, API::Object* /* userData */) override
    {
        webkitWebViewLoadChanged(m_webView, WEBKIT_LOAD_FINISHED);
    }

    void didFailNavigationWithError(WebPageProxy&, const FrameInfoData& frameInfo, API::Navigation*, const URL&, const ResourceError& resourceError, API::Object* /* userData */) override
    {
        RefPtr frame = WebFrameProxy::webFrame(frameInfo.frameID);
        if (!frame || !frame->isMainFrame())
            return;
        GUniquePtr<GError> error(g_error_new_literal(gQuarkFromString(makeUTF8CString(resourceError.domain())),
            toWebKitError(resourceError.errorCode()), makeUTF8CString(resourceError.localizedDescription()).legacyCStringPointer()));
        webkitWebViewLoadFailed(m_webView, WEBKIT_LOAD_COMMITTED, resourceError.failingURL().string(), error.get());
    }

    bool didChangeBackForwardList(WebPageProxy&, WebBackForwardListItem* addedItem, const Vector<Ref<WebBackForwardListItem>>& removedItems) override
    {
        webkitBackForwardListChanged(webkit_web_view_get_back_forward_list(m_webView), addedItem, removedItems);
        return true;
    }

    void didReceiveAuthenticationChallenge(WebPageProxy&, AuthenticationChallengeProxy& authenticationChallenge) override
    {
        webkitWebViewHandleAuthenticationChallenge(m_webView, &authenticationChallenge);
    }

    bool processDidTerminate(WebPageProxy&, ProcessTerminationReason reason) override
    {
        switch (reason) {
        case ProcessTerminationReason::Crash:
        case ProcessTerminationReason::NonMainFrameWebContentProcessCrash:
            webkitWebViewWebProcessTerminated(m_webView, WEBKIT_WEB_PROCESS_CRASHED);
            return true;
        case ProcessTerminationReason::ExceededMemoryLimit:
            webkitWebViewWebProcessTerminated(m_webView, WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT);
            return true;
        case ProcessTerminationReason::RequestedByClient:
            webkitWebViewWebProcessTerminated(m_webView, WEBKIT_WEB_PROCESS_TERMINATED_BY_API);
            return true;
        case ProcessTerminationReason::ExceededCPULimit:
        case ProcessTerminationReason::RequestedByNetworkProcess:
        case ProcessTerminationReason::NavigationSwap:
        case ProcessTerminationReason::RequestedByGPUProcess:
        case ProcessTerminationReason::RequestedByModelProcess:
        case ProcessTerminationReason::ExceededProcessCountLimit:
        case ProcessTerminationReason::IdleExit:
        case ProcessTerminationReason::Unresponsive:
        case ProcessTerminationReason::GPUProcessCrashedTooManyTimes:
        case ProcessTerminationReason::ModelProcessCrashedTooManyTimes:
            break;
        }
        return false;
    }

    void processDidBecomeResponsive(WebKit::WebPageProxy&) override
    {
        webkitWebViewSetIsWebProcessResponsive(m_webView, true);
    }

    void processDidBecomeUnresponsive(WebKit::WebPageProxy&) override
    {
        webkitWebViewSetIsWebProcessResponsive(m_webView, false);
    }

    void decidePolicyForNavigationAction(WebPageProxy& page, Ref<API::NavigationAction>&& navigationAction, Ref<WebFramePolicyListenerProxy>&& listener) override
    {
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
        if (summitExtensionsRefuseNavigation(page, navigationAction.get())) {
            listener->ignore();
            return;
        }
#else
        UNUSED_PARAM(page);
#endif
        WebKitPolicyDecisionType decisionType = navigationAction->targetFrame() ? WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION : WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION;
#if USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)
        Ref action = navigationAction.copyRef();
#endif
        GRefPtr<WebKitPolicyDecision> decision = adoptGRef(webkitNavigationPolicyDecisionCreate(WTF::move(navigationAction), WTF::move(listener)));
#if USE(SUMMIT) && PLATFORM(WPE) && ENABLE(2022_GLIB_API)
        // Summit's protections for the site, as the navigation is allowed (the
        // site's choices can change while the application decides): the
        // content blocker's lists (#346), then fingerprinting (#350) on what
        // it gives. A new window's page decides on its own navigation.
        if (decisionType == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
            GRefPtr<WebKitNetworkSession> session = webkit_web_view_get_network_session(m_webView);
            webkitPolicyDecisionSetSummitPolicies(decision.get(), [page = Ref { page }, action = WTF::move(action), session = WTF::move(session)](API::WebsitePolicies* given) {
                RefPtr<API::WebsitePolicies> policies = given;
#if ENABLE(CONTENT_EXTENSIONS)
                policies = SummitContentBlockerWPE::singleton().navigationPolicies(page, action, policies.get());
#endif
                return summitFingerprintingNavigationPolicies(session.get(), page, action, policies.get());
            });
        }
#endif
        webkitWebViewMakePolicyDecision(m_webView, decisionType, decision.get());
    }

    void decidePolicyForNavigationResponse(WebPageProxy&, Ref<API::NavigationResponse>&& navigationResponse, Ref<WebFramePolicyListenerProxy>&& listener) override
    {
        GRefPtr<WebKitPolicyDecision> decision = adoptGRef(webkitResponsePolicyDecisionCreate(WTF::move(navigationResponse), WTF::move(listener)));
        webkitWebViewMakePolicyDecision(m_webView, WEBKIT_POLICY_DECISION_TYPE_RESPONSE, decision.get());
    }

    void navigationActionDidBecomeDownload(WebPageProxy&, API::NavigationAction&, DownloadProxy& downloadProxy) override
    {
        auto download = webkitDownloadCreate(downloadProxy, m_webView);
#if ENABLE(2022_GLIB_API)
        webkitNetworkSessionDownloadStarted(webkit_web_view_get_network_session(m_webView), download.get());
#else
        webkitWebContextDownloadStarted(webkit_web_view_get_context(m_webView), download.get());
#endif
    }

    void navigationResponseDidBecomeDownload(WebPageProxy&, API::NavigationResponse&, DownloadProxy& downloadProxy) override
    {
        auto download = webkitDownloadCreate(downloadProxy, m_webView);
#if ENABLE(2022_GLIB_API)
        webkitNetworkSessionDownloadStarted(webkit_web_view_get_network_session(m_webView), download.get());
#else
        webkitWebContextDownloadStarted(webkit_web_view_get_context(m_webView), download.get());
#endif
    }

    void contextMenuDidCreateDownload(WebPageProxy&, DownloadProxy& downloadProxy) override
    {
        auto download = webkitDownloadCreate(downloadProxy, m_webView);
#if ENABLE(2022_GLIB_API)
        webkitNetworkSessionDownloadStarted(webkit_web_view_get_network_session(m_webView), download.get());
#else
        webkitWebContextDownloadStarted(webkit_web_view_get_context(m_webView), download.get());
#endif
    }

    WebKitWebView* m_webView;
};

void attachNavigationClientToView(WebKitWebView* webView)
{
    webkitWebViewGetPage(webView).setNavigationClient(makeUniqueRef<NavigationClient>(webView));
}

