/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// A non-persistent background (an event page or service worker) stays
// loaded while its extension is busy, as in Chrome: each extension API call
// restarts the UI process's idle timer, including calls this process answers
// itself (runtime.getPlatformInfo, the common keep-alive), and so does an
// open WebSocket of the extension (Chrome 116). The UI process hears of it
// at most once every few seconds per extension (BackgroundActivityHaiku).

#include "config.h"
#include "JSWebExtensionWrapper.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebProcess.h"
#include "WebSocketChannel.h"
#include <wtf/HashMap.h>
#include <wtf/Lock.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>

namespace WebKit {

// Well inside the UI process's 30 seconds.
static constexpr Seconds activityInterval { 5_s };
static constexpr Seconds webSocketCheckInterval { 15_s };

static Lock activityLock;

static HashMap<WebExtensionContextIdentifier, MonotonicTime>& lastActivity() WTF_REQUIRES_LOCK(activityLock)
{
    static NeverDestroyed<HashMap<WebExtensionContextIdentifier, MonotonicTime>> times;
    return times;
}

static void sendActivity(WebExtensionContextIdentifier identifier)
{
    WebProcess::singleton().send(Messages::WebExtensionContext::BackgroundActivityHaiku(), identifier);
}

static bool hasOpenWebSocket(const WebExtensionContextProxy& context)
{
    // A WebSocket of one of the extension's pages (the background page,
    // offscreen documents and other extension pages; a service worker's
    // sockets are not counted).
    return hasOpenWebSocketChannelForOriginHaiku(context.baseURL());
}

static void checkWebSockets()
{
    Vector<WebExtensionContextIdentifier> identifiers;
    {
        Locker locker { activityLock };
        identifiers = copyToVector(lastActivity().keys());
    }
    for (auto identifier : identifiers) {
        RefPtr context = WebExtensionContextProxy::get(identifier);
        if (!context) {
            Locker locker { activityLock };
            lastActivity().remove(identifier);
            continue;
        }
        if (hasOpenWebSocket(*context))
            sendActivity(identifier);
    }
}

static void startWebSocketChecks()
{
    static NeverDestroyed<RunLoop::Timer> timer(RunLoop::mainSingleton(), "WebExtensionBackgroundActivityHaiku"_s, checkWebSockets);
    if (!timer->isActive())
        timer->startRepeating(webSocketCheckInterval);
}

void noteWebExtensionAPICallHaiku(WebExtensionAPIObject& object)
{
    // Content scripts' calls are the page's, not the extension's work.
    if (!object.isForMainWorld() || !object.hasExtensionContext())
        return;
    auto identifier = object.extensionContext().identifier();
    auto now = MonotonicTime::now();
    {
        Locker locker { activityLock };
        auto result = lastActivity().add(identifier, now);
        if (!result.isNewEntry) {
            if (now - result.iterator->value < activityInterval)
                return;
            result.iterator->value = now;
        }
    }
    if (isMainRunLoop()) {
        sendActivity(identifier);
        startWebSocketChecks();
        return;
    }
    RunLoop::mainSingleton().dispatch([identifier] {
        sendActivity(identifier);
        startWebSocketChecks();
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
