/*
 * Copyright (C) 2014-2021 Haiku, inc.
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
#include "WebKitVersion.h"
#include "WebPageProxy.h"
#include "PageClient.h"
#include "WebFrameProxy.h"
#include "WebProcessProxy.h"
#include "WebPreferences.h"
#include <WebCore/ProtocolHandlerUtilities.h>
#include <WebCore/SecurityOrigin.h>
#include <WebCore/PasteboardCustomData.h>
#include <WebCore/ShareableBitmap.h>

#include <WebCore/NotImplemented.h>
#include <WebCore/SearchPopupMenu.h>
#include <WebCore/UserAgent.h>

#include <sys/utsname.h>
#include <wtf/JSONValues.h>

namespace WebKit {

#if ENABLE(DRAG_SUPPORT)
void WebPageProxy::startDragHaiku(WebCore::PasteboardCustomData&& data, OptionSet<WebCore::DragOperation> operations,
    std::optional<WebCore::ShareableBitmapHandle>&& imageHandle, const WebCore::IntPoint& hotspot, const String& title)
{
    if (RefPtr client = pageClient()) {
        RefPtr image = imageHandle ? WebCore::ShareableBitmap::create(WTF::move(*imageHandle)) : nullptr;
        client->startDragHaiku(WTF::move(data), operations, WTF::move(image), hotspot, title);
    } else
        dragCancelled();
}
#endif

void WebPageProxy::didFallBackToSoftwareRenderingHaiku()
{
    if (RefPtr client = pageClient())
        client->didFallBackToSoftwareRenderingHaiku();
}

// The page's accessibility tree changed while air/OS's screen reader
// listens (summit#226): the node that took the focus (or 0), what the page's
// live regions say, the nodes that changed by themselves (JSON) and whether
// the tree changed otherwise.
void WebPageProxy::accessibilityChangedHaiku(uint64_t focusedNode, String&& announcement, bool assertive, String&& nodes, bool treeChanged)
{
    if (RefPtr client = pageClient())
        client->accessibilityChangedHaiku(focusedNode, announcement, assertive, nodes, treeChanged);
}

#if ENABLE(CUSTOM_PROTOCOL_HANDLERS)
void WebPageProxy::protocolHandlerRequested(IPC::Connection& connection, WebCore::FrameIdentifier frameID, const String& scheme, IPC::Untrusted<URL>&& untrustedURL, bool remove)
{
    // Validation below binds the template URL to this process-owned frame's
    // committed origin and permits only trustworthy HTTP(S) handler templates.
    auto url = WTF::move(untrustedURL).unsafeExtractWithoutValidation(IPC::UnvalidatedReason::ValidatedElsewhere);
    Ref process = WebProcessProxy::fromConnection(connection);
    RefPtr frame = WebFrameProxy::webFrame(frameID);
    if (!frame || frame->page() != this || &frame->process() != process.ptr()
        || !WebCore::isAllowedProtocolHandlerScheme(scheme) || !url.isValid()
        || !url.protocolIsInHTTPFamily() || !url.string().contains("%s"_s))
        return;
    // Use the committed security origin, including inherited and opaque
    // sandbox origins, rather than inferring identity from the frame URL.
    Ref origin = WebCore::SecurityOrigin::create(frame->documentSecurityOriginData());
    if (!origin->isPotentiallyTrustworthy() || !origin->isSameOriginAs(WebCore::SecurityOrigin::create(url)))
        return;
    if (RefPtr client = pageClient())
        client->protocolHandlerRequested(scheme, url, remove);
}
#endif

#if ENABLE(WEBUSB)
void WebPageProxy::usbRequest(IPC::Connection& connection, WebCore::FrameIdentifier frameID, const String& arguments,
    Vector<uint8_t>&& bytes, CompletionHandler<void(String&&, Vector<uint8_t>&&)>&& completion)
{
    Ref process = WebProcessProxy::fromConnection(connection);
    RefPtr frame = WebFrameProxy::webFrame(frameID);
    RefPtr topFrame = mainFrame();
    if (!frame || !topFrame || frame->page() != this || &frame->process() != process.ptr()
        || arguments.length() > 65536 || bytes.size() > 16 * 1024 * 1024) {
        completion("{\"error\":\"SecurityError\"}"_s, { });
        return;
    }
    Ref origin = WebCore::SecurityOrigin::create(frame->documentSecurityOriginData());
    Ref topOrigin = WebCore::SecurityOrigin::create(topFrame->documentSecurityOriginData());
    // Haiku currently allows top-level and same-origin child documents. Cross-
    // origin delegation requires a UI-process policy representation first.
    if (origin->isOpaque() || !origin->isPotentiallyTrustworthy() || !origin->isSameOriginAs(topOrigin)) {
        completion("{\"error\":\"SecurityError\"}"_s, { });
        return;
    }
    auto value = JSON::Value::parseJSON(arguments);
    auto object = value ? value->asObject() : nullptr;
    if (!object || (object->getString("operation"_s) == "requestDevice"_s && !frame->hasTransientActivation())) {
        completion("{\"error\":\"SecurityError\"}"_s, { });
        return;
    }
    if (RefPtr client = pageClient())
        client->usbRequest(frameID.toUInt64(), origin->toString(), arguments, WTF::move(bytes), WTF::move(completion));
    else
        completion("{\"error\":\"AbortError\"}"_s, { });
}
#endif
#if ENABLE(WEB_BLUETOOTH)
void WebPageProxy::bluetoothRequest(IPC::Connection& connection, WebCore::FrameIdentifier frameID, const String& arguments,
    Vector<uint8_t>&& bytes, CompletionHandler<void(String&&, Vector<uint8_t>&&)>&& completion)
{
    Ref process = WebProcessProxy::fromConnection(connection);
    RefPtr frame = WebFrameProxy::webFrame(frameID);
    RefPtr topFrame = mainFrame();
    if (!frame || !topFrame || frame->page() != this || &frame->process() != process.ptr()
        || arguments.length() > 65536 || bytes.size() > 512) {
        completion("{\"error\":\"SecurityError\"}"_s, { });
        return;
    }
    Ref origin = WebCore::SecurityOrigin::create(frame->documentSecurityOriginData());
    Ref topOrigin = WebCore::SecurityOrigin::create(topFrame->documentSecurityOriginData());
    // Haiku currently allows top-level and same-origin child documents. Cross-
    // origin delegation requires a UI-process policy representation first.
    if (origin->isOpaque() || !origin->isPotentiallyTrustworthy() || !origin->isSameOriginAs(topOrigin)) {
        completion("{\"error\":\"SecurityError\"}"_s, { });
        return;
    }
    auto value = JSON::Value::parseJSON(arguments);
    auto object = value ? value->asObject() : nullptr;
    if (!object || (object->getString("operation"_s) == "requestDevice"_s && !frame->hasTransientActivation())) {
        completion("{\"error\":\"SecurityError\"}"_s, { });
        return;
    }
    if (RefPtr client = pageClient())
        client->bluetoothRequest(frameID.toUInt64(), origin->toString(), arguments, WTF::move(bytes), WTF::move(completion));
    else
        completion("{\"error\":\"AbortError\"}"_s, { });
}
#endif

void WebPageProxy::platformInitialize()
{
}

String WebPageProxy::userAgentForURL(const URL& url)
{
    if (m_customUserAgent.isEmpty() && !url.isNull() && preferences().needsSiteSpecificQuirks()) {
        auto agent = WebCore::standardUserAgentForURL(url);
        if (!agent.isNull())
            return agent;
    }
    return userAgent();
}

String WebPageProxy::standardUserAgent(const String& applicationNameForUserAgent)
{
    return WebCore::standardUserAgent(applicationNameForUserAgent);
}

void WebPageProxy::saveRecentSearches(IPC::Connection&, const String& name, const Vector<WebCore::RecentSearch>& searchItems)
{
    notImplemented();
}

void WebPageProxy::loadRecentSearches(IPC::Connection&, const String& name, CompletionHandler<void(Vector<WebCore::RecentSearch>&&)>&& completionHandler)
{
    notImplemented();
    completionHandler({ });
}

void WebPageProxy::didUpdateEditorState(const EditorState&, const EditorState&)
{
}

}
