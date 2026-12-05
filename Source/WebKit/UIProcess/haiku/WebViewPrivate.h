/*
   Copyright (C) 2014 Haiku, inc.

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Library General Public
    License as published by the Free Software Foundation; either
    version 2 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Library General Public License for more details.

    You should have received a copy of the GNU Library General Public License
    along with this library; see the file COPYING.LIB.  If not, write to
    the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
    Boston, MA 02110-1301, USA.
*/

#pragma once

#include "APIObject.h"
#include "DefaultUndoController.h"
#include "PageClient.h"
#include "WebFullScreenManagerProxy.h"
#include "WebKitView.h"
#include "WebViewStateHaiku.h"
#include <wtf/CompletionHandler.h>
#include <WebCore/PasteboardCustomData.h>

namespace API { class PageConfiguration; }

namespace WebKit {

class WebPreferences;
#if USE(COORDINATED_GRAPHICS)
class AcceleratedBackingStore;
#endif

class WebView final : public API::ObjectImpl<API::Object::Type::View>, public PageClient
#if ENABLE(FULLSCREEN_API)
    , public WebFullScreenManagerProxyClient
#endif
{
    WTF_MAKE_TZONE_ALLOCATED(WebView);
public:
    static Ref<WebView> create(std::shared_ptr<WebViewStateHaiku>, const BMessage* initialSettings = nullptr);
    // A page the engine asked for (window.open, a link with a target), made
    // with the opener's configuration.
    static Ref<WebView> createWithConfiguration(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&&, const BMessage* initialSettings = nullptr);
#if ENABLE(WK_WEB_EXTENSIONS)
    static Ref<WebView> createForExtensionBackground(Ref<API::PageConfiguration>&&);
    // openInTab: where a link with a target (or window.open()) that the user
    // clicked in the popup goes, as a new browser tab.
    static Ref<WebView> createForExtensionPopup(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&&,
        Function<void(const URL&)>&& openInTab = { });
    static Ref<WebView> createForExtensionPage(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&&);
#endif
    ~WebView() override;
    void ref() const { API::Object::ref(); }
    void deref() const { API::Object::deref(); }
    void close();
    void handleMessage(const BMessage&);
    WebPageProxy* page() const { return m_page.get(); }
    // Tells the native window that a passkey request reached the browser's
    // own coordinator (B_WEBKIT_WEBAUTHN_UNHANDLED).
    void notifyWebAuthnUnhandled(bool create);
    // The host asks the user about passkeys (BWebKitView::SetPasskeyRequests).
    bool takesPasskeyRequests() const { return !m_state->closed && m_state->asksForPasskeys; }
    bool verifiesPasskeyUsers() const { return takesPasskeyRequests() && m_state->verifiesPasskeyUsers; }
    // Sends a B_WEBKIT_PASSKEY_REQUESTED with "view" added. False when the
    // host takes no passkey requests or cannot be reached.
    bool sendPasskeyRequest(BMessage&);
    // The attached BWebKitView, or an invalid messenger while it is detached.
    BMessenger nativeView() const
    {
        std::lock_guard guard(m_state->mutex);
        return m_state->view;
    }
#if ENABLE(CUSTOM_PROTOCOL_HANDLERS)
    void protocolHandlerRequested(const String&, const URL&, bool) override;
#endif
#if ENABLE(WEBUSB)
    void usbRequest(uint64_t, const String&, const String&, Vector<uint8_t>&&, CompletionHandler<void(String&&, Vector<uint8_t>&&)>&&) override;
#endif
#if ENABLE(WEB_BLUETOOTH)
    void bluetoothFrameDisconnected() override;
    void bluetoothRequest(uint64_t, const String&, const String&, Vector<uint8_t>&&, CompletionHandler<void(String&&, Vector<uint8_t>&&)>&&) override;
#endif
    void notifyState(uint32_t = B_WEBKIT_STATE_CHANGED) const;
    // One state message for the changes of a run loop turn (#217): a page
    // load state commit calls each changed observer in turn.
    void scheduleNotifyStateHaiku() const;
    mutable bool m_stateNotificationPendingHaiku { false };
    // The connection certificate as last described, by its encoded leaf
    // and host: notifyState() parsed it twice for every state message.
    mutable Vector<uint8_t> m_describedCertificateLeafHaiku;
    mutable String m_describedCertificateHostHaiku;
    mutable MonotonicTime m_describedCertificateTimeHaiku;
    mutable std::optional<WebViewStateHaiku::LoadState::Certificate> m_describedCertificateHaiku;
    void didFallBackToSoftwareRenderingHaiku() override;
    void accessibilityChangedHaiku(uint64_t focusedNode, const String& announcement, bool assertive, const String& nodes, bool treeChanged) override;
    void resetAccessibilityHaiku();
#if ENABLE(DRAG_SUPPORT)
    void startDragHaiku(WebCore::PasteboardCustomData&&, OptionSet<WebCore::DragOperation>, RefPtr<WebCore::ShareableBitmap>&&, const WebCore::IntPoint&, const String&) override;
    void didPerformDragOperation(bool) override;
#endif
    // The frame the view shows now (device pixels), or null.
    std::shared_ptr<const BitmapPresenterHaiku::Frame> presentedFrameHaiku() const { return m_state->presenter.snapshot(); }
    const std::shared_ptr<WebViewStateHaiku>& stateHaiku() const { return m_state; }
    // A frame the view draws straight from the web process's shared memory.
    // drawn, if given, runs once the view has drawn the frame (or could not,
    // or after a tenth of a second).
    void presentSharedFrameHaiku(std::shared_ptr<const BBitmap>&&, const WebCore::IntSize&, float, const Vector<WebCore::IntRect, 1>& damage,
        CompletionHandler<void()>&& drawn = { });
    // The web process put a frame into the screen itself (DirectPresentHaiku.h).
    void presentedDirectlyHaiku();

private:
    explicit WebView(std::shared_ptr<WebViewStateHaiku>);
    void initialize(RefPtr<API::PageConfiguration> = nullptr, const BMessage* initialSettings = nullptr);
    WebViewGeometryHaiku geometry() const;
    void sendToView(BMessage&) const;
    void updateGeometry();
    void didPresent(uint64_t);

    Ref<DrawingAreaProxy> createDrawingAreaProxy(WebProcessProxy&) override;
    void setViewNeedsDisplay(const WebCore::Region&) override;
    void presentBitmapHaiku(Ref<WebCore::ShareableBitmap>&&, const WebCore::IntSize&, float, CompletionHandler<void()>&&) override;
    void requestScroll(const WebCore::FloatPoint&, const WebCore::IntPoint&, WebCore::ScrollIsAnimated, WebCore::InterruptScrollAnimation) override { }
    WebCore::FloatPoint viewScrollPosition() override { return { }; }
    WebCore::IntSize viewSize() override { return geometry().size; }
    bool isViewWindowActive() override { return geometry().active; }
    bool isViewFocused() override { return geometry().focused; }
    bool isActiveViewVisible() override { return geometry().visible; }
    bool isViewInWindow() override { return geometry().attached; }
    void processDidExit() override;
    void didRelaunchProcess() override;
    void pageClosed() override;
    void preferencesDidChange() override { }
    void toolTipChanged(const String&, const String&) override;
    void setCursor(const WebCore::Cursor&) override;
    void setCursorHiddenUntilMouseMoves(bool) override { }
    void registerEditCommand(Ref<WebEditCommandProxy>&&, UndoOrRedo) override;
    void clearAllEditCommands() override;
    bool canUndoRedo(UndoOrRedo) override;
    void executeUndoRedo(UndoOrRedo) override;
    void wheelEventWasNotHandledByWebCore(const NativeWebWheelEvent&) override { }
    WebCore::FloatRect convertToDeviceSpace(const WebCore::FloatRect& rect) override { return rect; }
    WebCore::FloatRect convertToUserSpace(const WebCore::FloatRect& rect) override { return rect; }
    WebCore::IntPoint screenToRootView(const WebCore::IntPoint&) override;
    WebCore::IntPoint rootViewToScreen(const WebCore::IntPoint&) override;
    WebCore::IntRect rootViewToScreen(const WebCore::IntRect&) override;
    WebCore::IntPoint accessibilityScreenToRootView(const WebCore::IntPoint& point) override { return screenToRootView(point); }
    WebCore::IntRect rootViewToAccessibilityScreen(const WebCore::IntRect& rect) override { return rootViewToScreen(rect); }
    void doneWithKeyEvent(const NativeWebKeyboardEvent&, bool) override { }
    RefPtr<WebPopupMenuProxy> createPopupMenuProxy(WebPageProxy&) override;
#if ENABLE(CONTEXT_MENUS)
    Ref<WebContextMenuProxy> createContextMenuProxy(WebPageProxy&, FrameInfoData&&, ContextMenuContextData&&, const UserData&) override;
#endif
    RefPtr<WebColorPicker> createColorPicker(WebPageProxy&, const WebCore::Color&, ColorControlSupportsAlpha, Vector<WebCore::Color>&&, std::optional<WebCore::FrameIdentifier>) override;
    RefPtr<WebDataListSuggestionsDropdown> createDataListSuggestionsDropdown(WebPageProxy&) override;
    RefPtr<WebDateTimePicker> createDateTimePicker(WebPageProxy&) override;
#if USE(COORDINATED_GRAPHICS)
    // The layer tree context carries the identifier of the surface the web
    // process paints into; the backing store receives its frames.
    void enterAcceleratedCompositingMode(const LayerTreeContext& context) override { updateAcceleratedSurface(context.contextID); }
    void exitAcceleratedCompositingMode() override { updateAcceleratedSurface(0); }
    void updateAcceleratedCompositingMode(const LayerTreeContext& context) override { updateAcceleratedSurface(context.contextID); }
    void updateAcceleratedSurface(uint64_t);
#else
    void enterAcceleratedCompositingMode(const LayerTreeContext&) override { }
    void exitAcceleratedCompositingMode() override { }
    void updateAcceleratedCompositingMode(const LayerTreeContext&) override { }
#endif
    void didChangeContentSize(const WebCore::IntSize&) override;
    void didCommitLoadForMainFrame(const String&, bool) override
    {
        notifyState();
        resetAccessibilityHaiku();
    }
    void didFinishLoadingDataForCustomContentProvider(const String&, std::span<const uint8_t>) override { }
    void navigationGestureDidBegin() override { }
    void navigationGestureWillEnd(bool, WebBackForwardListItem&) override { }
    void navigationGestureDidEnd(bool, WebBackForwardListItem&) override { }
    void navigationGestureDidEnd() override { }
    void willRecordNavigationSnapshot(WebBackForwardListItem&) override { }
    void didRemoveNavigationGestureSnapshot() override { }
    void didFirstVisuallyNonEmptyLayoutForMainFrame() override { notifyState(); }
    void didFinishNavigation(API::Navigation*) override { notifyState(); }
    void didFailNavigation(API::Navigation*) override { notifyState(); }
    void didSameDocumentNavigationForMainFrame(SameDocumentNavigationType) override { notifyState(); }
    void didChangeBackgroundColor() override { }
    void isPlayingAudioWillChange() override { }
    void isPlayingAudioDidChange() override { notifyState(); }
    // Camera, microphone or screen capture started or stopped: the host shows it.
    void microphoneCaptureChanged() override { notifyState(); }
    void cameraCaptureChanged() override { notifyState(); }
    void displayCaptureChanged() override { notifyState(); }
    void refView() override { ref(); }
    void derefView() override { deref(); }
    void didRestoreScrollPosition() override { }
    WebCore::UserInterfaceLayoutDirection userInterfaceLayoutDirection() override { return WebCore::UserInterfaceLayoutDirection::LTR; }
    // Pages get prefers-color-scheme: dark and dark form controls when the
    // system has the dark appearance; see systemAppearanceIsDarkHaiku().
    bool effectiveAppearanceIsDark() const override;
    // navigator.share(): B_WEBKIT_SHARE_REQUESTED (WebKitViewEmbedding.cpp).
    bool showShareSheet(WebCore::ShareDataWithParsedURL&&, CompletionHandler<void(bool)>&&) override;
    void requestDOMPasteAccess(WebCore::DOMPasteAccessCategory, WebCore::DOMPasteRequiresInteraction, WebCore::FrameIdentifier, const WebCore::IntRect&, const String&, CompletionHandler<void(WebCore::DOMPasteAccessResponse)>&&) override;
    void processWillSwap() override;

#if ENABLE(FULLSCREEN_API)
    WebFullScreenManagerProxyClient& fullScreenManagerProxyClient() override { return m_fullScreenTestClient ? *m_fullScreenTestClient : *this; }
    void setFullScreenClientForTesting(std::unique_ptr<WebFullScreenManagerProxyClient>&& client) override { m_fullScreenTestClient = WTF::move(client); }
    void closeFullScreenManager() override;
    bool isFullScreen() override { return m_fullScreen; }
    void enterFullScreen(WebCore::FloatSize, CompletionHandler<void(bool)>&&) override;
    void exitFullScreen(CompletionHandler<void()>&&) override;
    void beganEnterFullScreen(const WebCore::IntRect&, const WebCore::IntRect&, CompletionHandler<void(bool)>&& completion) override { completion(m_fullScreen); }
    void beganExitFullScreen(const WebCore::IntRect&, const WebCore::IntRect&, CompletionHandler<void()>&& completion) override { completion(); }
    void requestFullScreen(bool, CompletionHandler<void(bool)>&&);
    void finishFullScreenRequest(uint64_t, bool);
    bool m_fullScreen { false };
    bool m_fullScreenRequested { false };
    uint64_t m_fullScreenRequest { 0 };
    CompletionHandler<void(bool)> m_fullScreenCompletion;
    std::unique_ptr<WebFullScreenManagerProxyClient> m_fullScreenTestClient;
#endif
    const std::shared_ptr<WebViewStateHaiku> m_state;
    RefPtr<WebPageProxy> m_page;
    WeakPtr<WebDateTimePicker> m_dateTimePicker;
    WeakPtr<WebDataListSuggestionsDropdown> m_dataListSuggestions;
    DefaultUndoController m_undoController;
    CompletionHandler<void()> m_presentationCallback;
    uint64_t m_presentationIdentifier { 0 };
    // A frame the view never showed breaks the chain of damage from one
    // frame to the next, so the next one it shows is redrawn whole.
    bool m_presentationNeedsFullRedraw { true };
    uint32_t m_buttons { 0 };
    // Destination contents and reply address, owned by WebKit's main thread.
    Vector<String> m_dragFiles;
    WebCore::PasteboardCustomData m_dragData;
    OptionSet<WebCore::DragOperation> m_dragOperations;
    BMessenger m_dropSource;
    uint64_t m_dropSession { 0 };
    BPoint m_dropScreenPoint;

#if USE(COORDINATED_GRAPHICS)
    RefPtr<AcceleratedBackingStore> m_acceleratedBackingStore;
#endif
};

// The page of the focused view in the active window, if any (gamepad
// input goes there). Main thread.
WebPageProxy* focusedWebPageForInputHaiku();
// Every live WebView's page (main thread only).
void forEachLiveWebPageHaiku(const Function<void(WebPageProxy&)>&);

// The last frame presented to the page's view (device pixels, composited
// layers included), or null. Main thread.
std::shared_ptr<const BitmapPresenterHaiku::Frame> presentedFrameForPageHaiku(const WebPageProxy&);
// The page became (or stopped being) WebDriver-controlled
// (AutomationClientHaiku): while it is, its view keeps its frames for
// screenshots and it captures from mock devices. Main thread.
void markPageAutomatedHaiku(WebPageProxy&, bool automated);
// The WebDriver session asked for acceptInsecureCerts: its pages load from
// servers whose certificates fail verification (#187). Main thread.
bool automationAcceptsInsecureCertsHaiku();
// The preferences every web page gets on Haiku: Summit's
// (applySummitWebPagePreferences), then the ones that depend on this system.
void applyHaikuWebPagePreferences(WebPreferences&);

} // namespace WebKit
