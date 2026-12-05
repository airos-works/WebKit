/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "SummitWebPagePreferences.h"

#include "WebPreferences.h"
#include <cstdlib>
#include <cstring>
#include <string>

namespace WebKit {

bool summitPreferenceOff(const char* name)
{
    const char* list = std::getenv("SUMMIT_PREF_OFF");
    if (!list)
        return false;
    std::string names = std::string(",") + list + ",";
    return names.find(std::string(",") + name + ",") != std::string::npos;
}

void applySummitWebPagePreferences(WebPreferences& preferences)
{
    // Allow repeatable CPU/GPU Canvas 2D comparisons without changing the
    // browser's normal preference. The generated preference defaults to true
    // for Skia ports, so an unset variable preserves the shipping behavior.
    if (const char* canvasAcceleration = std::getenv("SUMMIT_CANVAS_ACCELERATION"))
        preferences.setCanvasUsesAcceleratedDrawing(std::strcmp(canvasAcceleration, "0"));
    // navigator.wakeLock: a screen lock keeps the screen on through the browser
    // (ScreenAwakeRequestsHaiku) until it is released or the page is hidden.
    // SUMMIT_SCREEN_WAKE_LOCK=0 reports the API as absent.
    const char* wakeLock = std::getenv("SUMMIT_SCREEN_WAKE_LOCK");
    preferences.setScreenWakeLockAPIEnabled(!wakeLock || std::strcmp(wakeLock, "0"));
#if ENABLE(FULLSCREEN_API)
    preferences.setFullScreenEnabled(true);
#endif
    // The Navigation API, on in Chrome, Safari and WebKitGTK; WebKit leaves it
    // off for other ports. Without it Reddit falls back to its polyfill, which
    // misses a Back whose history entry the page rewrote with replaceState
    // past it: the address went back to the feed and the post stayed (#132).
    // SUMMIT_NAVIGATION_API=0 turns it off.
    const char* navigationAPI = std::getenv("SUMMIT_NAVIGATION_API");
    const bool navigationAPIEnabled = !navigationAPI || std::strcmp(navigationAPI, "0");
    preferences.setNavigationAPIEnabled(navigationAPIEnabled);
    preferences.setNavigationAPIPrecommitHandlerEnabled(navigationAPIEnabled);
    // navigator.clipboard, which every other browser has: copy buttons
    // (AWS's Cloudscape, GitHub, docs sites) call writeText() and fail
    // without it (#136). A write needs a click or key press; a read of what
    // another site or program copied asks with a Paste menu at the element
    // (requestDOMPasteAccess). SUMMIT_ASYNC_CLIPBOARD=0 turns it off.
    const char* asyncClipboard = std::getenv("SUMMIT_ASYNC_CLIPBOARD");
    const bool asyncClipboardEnabled = !asyncClipboard || std::strcmp(asyncClipboard, "0");
    preferences.setAsyncClipboardAPIEnabled(asyncClipboardEnabled);
    preferences.setAsyncClipboardRichContentEnabled(asyncClipboardEnabled);
    preferences.setDOMPasteAccessRequestsEnabled(asyncClipboardEnabled);
    // navigator.share() and canShare(), with files, as in Safari (Summit
    // #153): sites show their own Share buttons only when it is there. The
    // host shows the share menu (BWebKitView::SetShareRequests).
    // SUMMIT_WEB_SHARE=0 hides it.
    const char* webShare = std::getenv("SUMMIT_WEB_SHARE");
    const bool webShareEnabled = !webShare || std::strcmp(webShare, "0");
    preferences.setWebShareEnabled(webShareEnabled);
    preferences.setWebShareFileAPIEnabled(webShareEnabled);
    // Chrome and Firefox ship requestIdleCallback, and sites and extensions built for
    // them call it unconditionally. WebKit's implementation is complete but off by default.
    // SUMMIT_REQUEST_IDLE_CALLBACK=0 turns it off, to tell its cost apart.
    const char* idleCallbacks = std::getenv("SUMMIT_REQUEST_IDLE_CALLBACK");
    preferences.setRequestIdleCallbackEnabled(!idleCallbacks || std::strcmp(idleCallbacks, "0"));
    // requestVideoFrameCallback, which Chrome and Firefox ship: three.js
    // uploads a video texture only when the callback says a new frame came,
    // and without it every playing video in every animation frame (getartcraft.com:
    // four 640x360 pictures, 60 times a second, for videos of 24 to 30).
    // SUMMIT_VIDEO_FRAME_CALLBACK=0 turns it off.
    const char* videoFrameCallback = std::getenv("SUMMIT_VIDEO_FRAME_CALLBACK");
    preferences.setRequestVideoFrameCallbackEnabled(!videoFrameCallback || std::strcmp(videoFrameCallback, "0"));
    // Muted videos that started themselves pause while nothing of them is on
    // screen and resume when they come back, as on iOS: CNN's front page
    // plays four at once, most of them below the fold, and took two cores.
    // SUMMIT_PAUSE_INVISIBLE_AUTOPLAY=0 lets them play.
    const char* pauseInvisible = std::getenv("SUMMIT_PAUSE_INVISIBLE_AUTOPLAY");
    preferences.setInvisibleAutoplayNotPermitted(!pauseInvisible || std::strcmp(pauseInvisible, "0"));
    // Block pop-ups: window.open() needs a click or key press, as in other browsers.
    preferences.setJavaScriptCanOpenWindowsAutomatically(false);
    // Developer extras keep a page's console messages (and failed loads) for
    // developer tools opened later, as other browsers' tools show them;
    // SUMMIT_DEVELOPER_EXTRAS=0 keeps them off until the tools attach.
    const char* developerExtras = std::getenv("SUMMIT_DEVELOPER_EXTRAS");
    preferences.setDeveloperExtrasEnabled(!developerExtras || std::strcmp(developerExtras, "0"));
    // Connections opened before they are needed: for <link rel=preconnect>
    // and Link: headers naming the hosts a page will load from (the network
    // process also opens one to the page being navigated to while its web
    // process starts). The curl backend has them on Haiku; off by default
    // only because the build-wide switch is. SUMMIT_PRECONNECT=0 turns all
    // of them off.
    const char* preconnect = std::getenv("SUMMIT_PRECONNECT");
    const bool preconnectEnabled = !preconnect || std::strcmp(preconnect, "0");
    preferences.setLinkPreconnect(preconnectEnabled);
    preferences.setLinkPreconnectEarlyHintsEnabled(preconnectEnabled);
    // LinkLoader and the network cache already implement rel=prefetch. Enable
    // it for native pages as well; extension privacy.network overrides still
    // take precedence through WebPageProxy's per-page preferences store.
    const char* prefetch = std::getenv("SUMMIT_PREFETCH");
    preferences.setLinkPrefetchEnabled(!prefetch || std::strcmp(prefetch, "0"));
    // navigator.storage (estimate, persist), on by default for GTK and WPE;
    // web apps and extensions (OneTab) call it unguarded.
    preferences.setStorageAPIEnabled(true);
    preferences.setStorageAPIEstimateEnabled(true);
    // The Push API (Summit #148): PushManager on service worker registrations
    // and push events in service workers, as in Safari and Firefox. The
    // network process keeps the subscriptions and the connection to the push
    // service (WebPushServiceHaiku); private windows have neither, so
    // subscribe() fails there, as in Firefox. SUMMIT_WEB_PUSH=0 hides it.
    if (const char* push = std::getenv("SUMMIT_WEB_PUSH"); !push || std::strcmp(push, "0"))
        preferences.setPushAPIEnabled(true);
    // Origin private file system (navigator.storage.getDirectory, sync access
    // handles in workers, createWritable), on by default for Cocoa, GTK and
    // WPE (Summit #146): SQLite-in-WebAssembly apps and web editors keep
    // their data there. Stored with the site's data in the network process.
    // SUMMIT_OPFS=0 hides it.
    if (const char* opfs = std::getenv("SUMMIT_OPFS"); !opfs || std::strcmp(opfs, "0")) {
        preferences.setFileSystemEnabled(true);
        preferences.setAccessHandleEnabled(true);
        preferences.setFileSystemWritableStreamEnabled(true);
        preferences.setFileSystemHandleSerializationEnabled(true);
    }
    // Features Safari ships whose defaults name only Cocoa or GTK/WPE
    // (Summit #147): element.currentCSSZoom, font-variant-emoji and
    // ManagedMediaSource. (Scoped custom element registries are always on upstream.)
    preferences.setEnableElementCurrentCSSZoom(!summitPreferenceOff("zoom"));
    // overflow: clip in the other axis of a scroll container, which Summit
    // shipped before upstream implemented it behind this testable flag.
    preferences.setCSSSingleAxisScrollContainersEnabled(!summitPreferenceOff("single-axis"));
    preferences.setCSSFontVariantEmojiEnabled(!summitPreferenceOff("emoji"));
#if ENABLE(PREDEFINED_COLOR_SPACE_DISPLAY_P3)
    // Canvas and ImageData colorSpace "display-p3" (Safari 15.2), drawn by
    // Skia; the screen is still treated as sRGB.
    preferences.setCanvasColorSpaceEnabled(!summitPreferenceOff("p3"));
#endif
#if ENABLE(WEBGPU)
    // navigator.gpu (#158) on Dawn over Vulkan, in the web process
    // (WebCore/Modules/WebGPU/Dawn). Without a Vulkan driver requestAdapter()
    // resolves to null.
    preferences.setWebGPUEnabled(!summitPreferenceOff("webgpu"));
#endif
    // <input type=checkbox switch> (Safari 17.4), drawn by the Adwaita
    // toggle button control (ToggleButtonAdwaita::drawSwitch).
    preferences.setSwitchControlEnabled(!summitPreferenceOff("switch"));
    // Keyboard scrolling (arrows, Page Up/Down, Space) through WebCore's
    // KeyboardScrollingAnimator, as on the Mac: it animates the scroll and
    // pages to snap positions past the view in scroll-snap containers
    // (#181; the old path stopped short of Safari's position).
    preferences.setEventHandlerDrivenSmoothKeyboardScrollingEnabled(!summitPreferenceOff("keyscroll"));
    // HTTPS-First (#160), as Chrome, Firefox and Safari do: http:// pages are
    // tried over https first and loaded over http when the host has no
    // usable HTTPS (ResourceErrorCurl.cpp). IP addresses and localhost are
    // never upgraded. Off with SUMMIT_HTTPS_FIRST=0 or the host's page
    // setting httpsFirst (BWebKitView::SetPageSettings).
    if (const char* httpsFirst = std::getenv("SUMMIT_HTTPS_FIRST"); !httpsFirst || std::strcmp(httpsFirst, "0"))
        preferences.setHTTPSByDefaultEnabled(true);
    // cookieStore (get, set, delete and change events; Safari 18.4), on the
    // curl cookie jar (NetworkStorageSessionCurl.cpp reports its changes).
    // SUMMIT_COOKIE_STORE=0 hides it.
    if (const char* cookieStore = std::getenv("SUMMIT_COOKIE_STORE"); !cookieStore || std::strcmp(cookieStore, "0"))
        preferences.setCookieStoreAPIEnabled(true);
#if ENABLE(MEDIA_SOURCE)
    preferences.setManagedMediaSourceEnabled(!summitPreferenceOff("mms"));
#endif
    // DataTransfer.items, on by default for the other ports: editors (GitHub's
    // among them) take pasted and dropped images from it.
    preferences.setDataTransferItemsEnabled(true);
    preferences.setAltitudeAngleEnabled(true);
    preferences.setAzimuthAngleEnabled(true);
    preferences.setInputTypeColorEnabled(true);
#if ENABLE(PDFJS)
    preferences.setPDFJSViewerEnabled(true);
#endif
    preferences.setDataListElementEnabled(true);
    preferences.setSelectShowPickerEnabled(true);
    preferences.setInputTypeDateEnabled(true);
    preferences.setInputTypeMonthEnabled(true);
    preferences.setInputTypeWeekEnabled(true);
    preferences.setInputTypeTimeEnabled(true);
    preferences.setInputTypeDateTimeLocalEnabled(true);
    // Background tabs: slow their timers down (more the longer they stay
    // hidden) and pause their CSS animations, as Safari does; GTK enables the
    // same. Hidden tabs ran every 10 ms timer at full rate, which with dozens
    // of tabs of ad and analytics scripts is a steady cost. Pages playing
    // audio are exempt in WebCore. Extension background pages have their own
    // preferences and are not throttled. SUMMIT_HIDDEN_PAGE_THROTTLING=0 turns
    // it off.
    if (const char* throttling = std::getenv("SUMMIT_HIDDEN_PAGE_THROTTLING"); !throttling || std::strcmp(throttling, "0")) {
        preferences.setHiddenPageDOMTimerThrottlingEnabled(true);
        preferences.setHiddenPageDOMTimerThrottlingAutoIncreases(true);
        preferences.setHiddenPageCSSAnimationSuspensionEnabled(true);
    }
#if ENABLE(OFFSCREEN_CANVAS)
    // SUMMIT_OFFSCREEN_CANVAS=0 hides OffscreenCanvas again.
    if (const char* offscreen = std::getenv("SUMMIT_OFFSCREEN_CANVAS"); !offscreen || std::strcmp(offscreen, "0")) {
        preferences.setOffscreenCanvasEnabled(true);
        preferences.setOffscreenCanvasInWorkersEnabled(true);
#if ENABLE(WEBGL)
        preferences.setAllowWebGLInWorkers(true);
#endif
    }
#endif
#if ENABLE(WEB_AUTHN)
    // Passkeys reach this port through a password manager, which can only extend
    // Web Authentication when the page exposes it. Summit has no authenticator of
    // its own; see UIProcess/WebAuthentication/haiku.
    preferences.setWebAuthenticationEnabled(true);
#endif
    // Opt-in diagnostics: page and content-script console messages go to stderr.
    if (const char* trace = std::getenv("SUMMIT_TRACE_PAGE_CONSOLE"); trace && !std::strcmp(trace, "1"))
        preferences.setLogsPageMessagesToSystemConsoleEnabled(true);
    // navigator.permissions: answered from the host's decisions (queryPermission).
    preferences.setPermissionsAPIEnabled(true);
#if ENABLE(MEDIA_STREAM)
    // Camera, microphone and screen capture (platform/mediastream/haiku), asked
    // of the host (decidePolicyForUserMediaPermissionRequest).
    preferences.setMediaDevicesEnabled(true);
    preferences.setScreenCaptureEnabled(true);
#if USE(LIBWEBRTC)
    preferences.setPeerConnectionEnabled(true);
    // RTCRtpScriptTransform (end-to-end encrypted calls), Cocoa-only by
    // default (Summit #147).
    preferences.setWebRTCEncodedTransformEnabled(!summitPreferenceOff("rtc"));
#endif
#if ENABLE(MEDIA_RECORDER)
    preferences.setMediaRecorderEnabled(true);
#endif
    // Media capture on plain http://localhost pages and file: URLs is for
    // testing: SUMMIT_INSECURE_MEDIA_CAPTURE=1.
    if (const char* insecure = std::getenv("SUMMIT_INSECURE_MEDIA_CAPTURE"); insecure && !std::strcmp(insecure, "1"))
        preferences.setMediaCaptureRequiresSecureConnection(false);
#endif
    // SUMMIT_COMPOSITING_BORDERS=1: WebKit's compositing debug borders and
    // repaint counters, as WEBKIT_SHOW_COMPOSITING_DEBUG_VISUALS does on GTK.
    if (const char* borders = std::getenv("SUMMIT_COMPOSITING_BORDERS"); borders && !std::strcmp(borders, "1")) {
        preferences.setCompositingBordersVisible(true);
        preferences.setCompositingRepaintCountersVisible(true);
    }
}

} // namespace WebKit
