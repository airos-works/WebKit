/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionAPIDesktopCapture.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionAPITabCapture.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"

namespace WebKit {

// chrome.tabCapture and chrome.desktopCapture (Summit #393). Both hand an
// extension a MediaStream (or a stream id for getUserMedia's mandatory
// chromeMediaSource constraints) that the engine cannot make yet: its
// getUserMedia has no chromeMediaSource path, and there is no capture source
// for a tab's own rendering and sound. The calls fail with that said, so
// extensions can fall back (getDisplayMedia() works in their pages).

static constexpr auto tabCaptureUnsupported = "Capturing a tab is not supported in Summit yet."_s;
static constexpr auto desktopCaptureUnsupported = "chooseDesktopMedia is not supported in Summit yet; navigator.mediaDevices.getDisplayMedia() shows the browser's screen picker."_s;

void WebExtensionAPITabCapture::capture(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!extensionNamespaceDetailsHaiku(WTF::move(options), "options"_s, true, exception))
        return;
    callback->reportError(tabCaptureUnsupported);
}

void WebExtensionAPITabCapture::getCapturedTabs(Ref<WebExtensionCallbackHandler>&& callback)
{
    auto context = callback->globalContext();
    callback->call(fromJSON(context, JSON::Array::create()));
}

void WebExtensionAPITabCapture::getMediaStreamId(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!extensionNamespaceDetailsHaiku(WTF::move(options), "options"_s, false, exception))
        return;
    callback->reportError(tabCaptureUnsupported);
}

RefPtr<JSON::Object> WebExtensionAPITabCapture::tabCaptureStates()
{
    Ref object = JSON::Object::create();
    for (auto state : { "pending"_s, "active"_s, "stopped"_s, "error"_s })
        object->setString(String(state).convertToASCIIUppercase(), state);
    return object;
}

WebExtensionAPIEvent& WebExtensionAPITabCapture::onStatusChanged()
{
    if (!m_onStatusChanged)
        m_onStatusChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabCaptureOnStatusChangedHaiku);
    return *m_onStatusChanged;
}

double WebExtensionAPIDesktopCapture::chooseDesktopMedia(JSValueRef sources, JSValueRef, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto context = callback->globalContext();
    if (!sources || !JSValueIsArray(context, sources)) {
        exception = toErrorString(nullString(), "sources"_s, "an array is expected"_s);
        return 0;
    }
    static double nextRequest = 0;
    // Chrome answers a refused request with an empty stream id; here the
    // reason goes with it as runtime.lastError.
    callback->reportError(desktopCaptureUnsupported);
    return ++nextRequest;
}

void WebExtensionAPIDesktopCapture::cancelChooseDesktopMedia(double)
{
}

static RefPtr<JSON::Object> enumObject(std::initializer_list<std::pair<ASCIILiteral, ASCIILiteral>> entries)
{
    Ref object = JSON::Object::create();
    for (auto& entry : entries)
        object->setString(entry.first, entry.second);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPIDesktopCapture::desktopCaptureSourceTypes()
{
    return enumObject({ { "SCREEN"_s, "screen"_s }, { "WINDOW"_s, "window"_s }, { "TAB"_s, "tab"_s }, { "AUDIO"_s, "audio"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDesktopCapture::systemAudioPreferences()
{
    return enumObject({ { "INCLUDE"_s, "include"_s }, { "EXCLUDE"_s, "exclude"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDesktopCapture::selfCapturePreferences()
{
    return enumObject({ { "INCLUDE"_s, "include"_s }, { "EXCLUDE"_s, "exclude"_s } });
}

RefPtr<JSON::Object> WebExtensionAPIDesktopCapture::windowAudioPreferences()
{
    return enumObject({ { "SYSTEM"_s, "system"_s }, { "WINDOW"_s, "window"_s }, { "EXCLUDE"_s, "exclude"_s } });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
