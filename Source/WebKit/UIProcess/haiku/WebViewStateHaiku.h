/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "BitmapPresenterHaiku.h"
#include "JavaScriptDialogRequestsHaiku.h"
#include <Messenger.h>
#include <Rect.h>
#include <WebCore/IntPoint.h>
#include <WebCore/NavigationIdentifier.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/ScriptExecutionContextIdentifier.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

class BMessageFilter;
class BMessageRunner;
#include <wtf/RefPtr.h>
#include <wtf/SharedTask.h>
#include <wtf/text/WTFString.h>

class BWindow;
namespace API { class ContentWorld; }

namespace WebKit {

class AccessibilityMirrorHaiku;
class DirectPresentTargetHaiku;
class WebPageProxy;
class WebView;
class WebViewContextHaiku;

enum : uint32_t {
    viewFrameHaiku = 'wvfr', viewGeometryHaiku = 'wvge', viewInputHaiku = 'wvin',
    viewDownloadHaiku = 'wvdn', viewLoadHaiku = 'wvld', viewBackHaiku = 'wvba', viewForwardHaiku = 'wvfo',
    viewReloadHaiku = 'wvrl', viewStopHaiku = 'wvst', viewPresentedHaiku = 'wvpr',
    viewContinueCertificateHaiku = 'wvcc',
    viewCursorHaiku = 'wvcu', viewTooltipHaiku = 'wvtt',
    viewFindHaiku = 'wvfi', viewHideFindHaiku = 'wvhf',
    viewZoomHaiku = 'wvzo', viewEditHaiku = 'wved', viewRequestCloseHaiku = 'wvcl',
    viewDismissDataListHaiku = 'wvdl',
    viewResetCloseHaiku = 'wvcr', viewRetryCloseHaiku = 'wvrc',
    // Files dragged over the view: phase ("entered", "updated", "exited",
    // "drop"), local, screen, repeated path (with entered and drop).
    viewDragHaiku = 'wvdg', viewStartDragHaiku = 'wvds',
    viewDragStartedHaiku = 'wvda', viewDragEndedHaiku = 'wvdz',
    viewNegotiatedDropTimeoutHaiku = 'wdnt',
    viewNativeDragTickHaiku = 'wdtk', viewNativeDragPendingHaiku = 'wdpn', viewNativeDragReplyHaiku = 'wdrp',
    // Presenting straight into the screen (DirectPresentHaiku.h): the view
    // has a target for its page, or the page needs presenting again in full.
    viewDirectTargetHaiku = 'wvdt', viewDirectRedisplayHaiku = 'wvdr',
    // To the view itself: app_server has copied its own copy of the screen
    // over part of the page (BWebKitView::Draw); once it is done, present the
    // page again in full.
    viewDirectExposedHaiku = 'wvde',
    // To the view itself: its page became WebDriver-controlled; look at its
    // geometry again (which also takes it out of direct presenting).
    viewAutomatedHaiku = 'wvau',
    // To the view itself: move and resize its window to "frame" (a BRect in
    // screen coordinates), for WebDriver's Set Window Rect (#187).
    viewSetWindowFrameHaiku = 'wvsw',
    viewPreconnectHaiku = 'wvpc',
    viewFullScreenResultHaiku = 'wvfa', viewExitFullScreenHaiku = 'wvfx',
    // Pointer lock (Element.requestPointerLock): to the view, "locked"; to the
    // page, the view gives the pointer back (Escape, focus lost).
    viewPointerLockHaiku = 'wvpl', viewPointerUnlockHaiku = 'wvpu',
    // The system's colors changed (B_COLORS_UPDATED), perhaps between the
    // light and the dark appearance: pages are told what to use now.
    viewAppearanceHaiku = 'wvap',
    // air/OS's screen reader (AccessibilityMirrorHaiku, summit#226): to the
    // page, send the accessibility tree ("off": stop) or perform "action" on
    // "node"; to the view, the tree ("json") and what changed ("focus",
    // "nodes" alone, the "tree", what a live region says ("announce"), or
    // the whole document: "reset").
    viewAccessibilityRequestHaiku = 'wvax', viewAccessibilityActionHaiku = 'wvaa',
    viewAccessibilityTreeHaiku = 'wvat', viewAccessibilityChangedHaiku = 'wvac'
};

struct WebViewGeometryHaiku {
    WebCore::IntSize size;
    WebCore::IntPoint screenOrigin;
    WebCore::IntRect windowFrame;
    // Frame buffer pixels per logical pixel; see displayScaleFactorHaiku().
    float scale { 1 };
    bool attached { false };
    bool visible { false };
    bool focused { false };
    bool active { false };
    bool operator==(const WebViewGeometryHaiku&) const = default;
};

struct WebViewStateHaiku {
    explicit WebViewStateHaiku(BMessenger);
    ~WebViewStateHaiku();

    std::mutex mutex;
    WebViewGeometryHaiku geometry;
    BMessenger view;
    // The page's tree for air/OS's screen reader, while the view is in a
    // window; used only on its window thread (AccessibilityMirrorHaiku).
    std::shared_ptr<AccessibilityMirrorHaiku> accessibility;
    // Where notifications go. Changed only on the WebKit main thread
    // (BWebKitView::SetNotificationTarget), which is where it is read.
    BMessenger target;
    BitmapPresenterHaiku presenter;
    std::atomic<bool> closed { false };
    // The page is driven by WebDriver: its frames are not put straight into
    // the screen, so the view keeps the last one for screenshots (#186).
    std::atomic<bool> automated { false };
    // Opened by window.open() as a pop-up window (size features): its page
    // may move and resize its window (resizeTo() and friends), once WebCore
    // has applied the features at creation (#183). Main thread.
    bool scriptSizedWindow { false };
    bool windowFeaturesApplied { false };
    // WebKit main thread: whether the view was visible at the last geometry
    // update, and a count that cancels a pending hidden-frame release
    // (WebView::updateGeometry).
    bool lastGeometryVisible { true };
    uint64_t hiddenFrameGeneration { 0 };
    // A file drag from another application is over the view (window thread).
    bool dragActive { false };
    // Window thread: the page has locked the pointer. It is hidden and put
    // back at pointerLockScreen after every move; moves go to the page as
    // movement only. lastPointerScreen gives movementX/Y otherwise.
    bool pointerLocked { false };
    BPoint pointerLockScreen;
    BPoint pointerLockLocal;
    BPoint lastPointerScreen;
    bool hasLastPointer { false };
    // Invalidated by navigation, another drop, a click, or detaching the view.
    std::atomic<uint64_t> nativeDropRequest { 0 };
    // Source session: only the native window thread touches these fields.
    uint64_t sourceDragSession { 0 };
    bool sourceDragActive { false };
    bool sourceDragPending { false };
    bigtime_t sourceDragReleasedAt { 0 };
    std::unique_ptr<BMessage> sourceDragData;
    std::unique_ptr<BMessageRunner> sourceDragTimer;
    // Window thread: the filter that tells the view when its window is
    // minimized, restored or moved between workspaces (WebKitView.cpp), and
    // whether the window is on the workspace shown.
    BMessageFilter* windowFilter { nullptr };
    bool onCurrentWorkspace { true };
    std::atomic<status_t> status { B_NO_INIT };
    std::atomic<uint64_t> findRequestIdentifier { 0 };
    // The host answers HTTP authentication challenges
    // (BWebKitView::SetAuthenticationRequests).
    std::atomic<bool> asksForAuthentication { false };
    // The host asks the user about passkeys, Summit's own WebAuthn
    // authenticator (BWebKitView::SetPasskeyRequests).
    std::atomic<bool> asksForPasskeys { false };
    // The host verifies the user (a fingerprint) before it confirms a
    // passkey: only then are its passkeys user-verifying.
    std::atomic<bool> verifiesPasskeyUsers { false };
    const std::shared_ptr<JavaScriptDialogRequestsHaiku> dialogs { std::make_shared<JavaScriptDialogRequestsHaiku>() };
    std::shared_ptr<WebViewContextHaiku> context;
    // Where on the screen the page goes when the view's window is a direct
    // window with B_DIRECT_DEVICE_PIXELS (WebKitView.cpp keeps it current).
    // Made once, on first use; guarded by `mutex`.
    std::shared_ptr<DirectPresentTargetHaiku> directTarget;
    // The view's frame in its window's coordinates and whether it shows,
    // kept by the view for that; guarded by WebKitView.cpp's registry lock.
    struct DirectView {
        BWindow* window { nullptr };
        BRect frame;
        bool visible { false };
    } directView;
    // The last frame went into the screen directly, so the view's bitmap is
    // older than the screen and must not be drawn over it.
    std::atomic<bool> presentedDirectly { false };
    // Frames presented directly so far: a frame app_server draws while one
    // goes into the screen may land on top of it.
    std::atomic<uint32_t> directFrames { 0 };
    // Requests of the page shown that Summit's own content blocker stopped
    // (ContentBlockerHaiku, #318); back to 0 when another page commits.
    std::atomic<uint32_t> blockedRequests { 0 };
    // A viewDirectExposedHaiku is on its way to the view.
    std::atomic<bool> directExposurePending { false };
    // This reference is read, assigned and released only on the WebKit main
    // thread. Native windows retain the state without touching the client.
    RefPtr<WebView> client;
    // Browser-owned persistent inspection world. Created, used and cleared
    // only on the WebKit main thread, independently for each native view.
    RefPtr<API::ContentWorld> inspectionWorld;
    bool softwareRendering { false }; // WebKit main thread only.
    // Read, invoked and cleared only on the WebKit main thread.
    RefPtr<SharedTask<void(const WebCore::IntSize&)>> contentSizeChanged;
    // Main-thread load bookkeeping, separate from the close-handshake
    // generation: policy/start/commit can all describe the same navigation.
    struct LoadState {
        uint64_t navigationIdentifier { 0 };
        uint64_t generation { 0 };
        bool identified { false };
        bool pending { false };
        bool stopped { false };
        bool committed { false };
        std::optional<WebCore::ScriptExecutionContextIdentifier> sameDocumentIdentifier;
        String sameDocumentURL;
        const char* outcome { "idle" };
        String errorDescription;
        String errorDomain;
        String errorURL;
        int errorCode { 0 };
        bool errorProvisional { false };
        // The server certificate that failed verification, when that is why
        // the load failed: what the user needs to decide whether to trust it.
        struct Certificate {
            String host;
            String sha256; // hex, of the DER leaf certificate
            String subject;
            String issuer;
            String problem;
            String names; // DNS names and addresses it is valid for, comma-separated
            double validFrom { 0 }; // seconds since the epoch
            double validUntil { 0 };
        };
        std::optional<Certificate> errorCertificate;
        std::optional<WebCore::ResourceRequest> errorRequest;
        // Keep the last successful load in every snapshot so a dropped
        // progress notification cannot turn a failed load into a visit.
        uint64_t successSequence { 0 };
        String successURL;
        String successTitle;
    } load;
    // Certificates this view's requests rejected lately (main thread): the
    // challenge carries the certificate, the failed load only an error code.
    std::vector<LoadState::Certificate> rejectedCertificates;
    // These close-handshake flags are also confined to the WebKit main thread.
    bool closeRequestPending { false };
    bool closeRequestApproved { false };
    bool closeDecisionInFlight { false };
    uint64_t closeRequestGeneration { 0 };
    uint64_t navigationGeneration { 0 };
    uint64_t usbGeneration { 0 };
    uint64_t bluetoothGeneration { 0 };
    uint64_t closeNavigationGeneration { 0 };
    // The policy callback for a native request is asynchronous. Its matching
    // identifier describes the request we already observed, not a new one.
    std::optional<WebCore::NavigationIdentifier> nativeNavigationIdentifier;
    std::optional<WebCore::ScriptExecutionContextIdentifier> documentIdentifier;
    std::optional<WebCore::ScriptExecutionContextIdentifier> closeDocumentIdentifier;
    bool closeApprovalInvalidated { false };
};

// The density app_server draws the screen at: 2 on 4K monitors at 200%.
// Pages render at this device scale so that their frames reach the screen
// pixel for pixel instead of being enlarged. Cached; safe on any thread.
float displayScaleFactorHaiku();

void commitViewCloseHaiku(std::vector<std::shared_ptr<WebViewStateHaiku>>, BMessenger, uint64_t);

void dispatchViewMessageHaiku(std::shared_ptr<WebViewStateHaiku>, BMessage&&);

// Main thread only. Starts a spare web process for the next new site, at once
// or a second later (WebView.cpp); nothing when one is ready.
void prewarmWebProcessHaiku(WebPageProxy&, bool now);

// Main thread only. Answer a B_WEBKIT_NEW_PAGE_REQUESTED identifier with this
// view's state, or decline it.
void openNewPageHaiku(std::shared_ptr<WebViewStateHaiku>, uint64_t identifier, const BMessage& initialSettings);
status_t validatePageSettingsHaiku(const BMessage&);
void applyPageSettingsHaiku(WebPageProxy&, const BMessage&);
void declineNewPageHaiku(uint64_t identifier);
// Main thread only. Answers a B_WEBKIT_AUTHENTICATION_REQUESTED identifier:
// sign in with user and password (for the session, or this request only),
// continue without (the page gets the server's own response), or cancel the
// request.
enum class AuthenticationAnswerHaiku : uint8_t { SignIn, Continue, Cancel };
void answerAuthenticationHaiku(uint64_t identifier, AuthenticationAnswerHaiku, const String& user, const String& password, bool forSession);
#if ENABLE(WEB_AUTHN)
// Main thread only. Answers a B_WEBKIT_PASSKEY_REQUESTED identifier: the
// passkey chosen (get), 0 to create one, or negative to decline
// (WebAuthenticatorCoordinatorProxyHaiku.cpp).
void answerPasskeyRequestHaiku(uint64_t identifier, int32_t account, bool userVerified = false);
// Main thread only. Answers a security key's question about a
// B_WEBKIT_PASSKEY_REQUESTED identifier: its PIN or a new PIN (pin), or the
// passkey chosen among the key's (account).
void answerSecurityKeyHaiku(uint64_t identifier, const String& pin, int32_t account);
#endif
// Main thread only. Runs an extension item of the last B_WEBKIT_CONTEXT_MENU.
void performExtensionMenuItemHaiku(uint64_t token);
#if ENABLE(WK_WEB_EXTENSIONS)
class WebExtensionContext;
// menus.refresh: sends the open context menu's extension items again
// (B_WEBKIT_CONTEXT_MENU_EXTENSIONS); menus.onHidden when the host closes it.
void refreshExtensionMenusHaiku(WebExtensionContext&);
void contextMenuClosedHaiku(WebPageProxy&);
#endif
// Main thread only. BWebKitView::PerformSpellingCommand for page's last
// context menu on a misspelt word.
void performSpellingCommandHaiku(WebPageProxy&, uint32_t command, const String& word);

} // namespace WebKit
