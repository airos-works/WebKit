/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIIdle.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/JSONValues.h>

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/idle
static constexpr double minimumDetectionInterval = 15;

// The state as the UI process sees it: Haiku's input server and screen saver
// ("locked" while it asks for the password), or what the embedder reports.
void WebExtensionAPIIdle::queryStateForInterval(Seconds interval, CompletionHandler<void(String&&)>&& completion)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::IdleQueryStateHaiku(interval.seconds()), WTF::move(completion), extensionContext().identifier());
}
void WebExtensionAPIIdle::queryState(double detectionIntervalInSeconds, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (!std::isfinite(detectionIntervalInSeconds) || detectionIntervalInSeconds < minimumDetectionInterval) {
        outExceptionString = toErrorString(nullString(), "detectionIntervalInSeconds"_s, "it must be at least 15 seconds"_s);
        return;
    }
    queryStateForInterval(Seconds { detectionIntervalInSeconds }, [callback = WTF::move(callback)](String&& state) {
        callback->call(toJSValueRef(callback->globalContext(), state));
    });
}
void WebExtensionAPIIdle::setDetectionInterval(double intervalInSeconds, String& outExceptionString)
{
    if (!std::isfinite(intervalInSeconds) || intervalInSeconds < minimumDetectionInterval) {
        outExceptionString = toErrorString(nullString(), "intervalInSeconds"_s, "it must be at least 15 seconds"_s);
        return;
    }
    // Kept by the UI process for the extension, which watches the state.
    WebProcess::singleton().send(Messages::WebExtensionContext::IdleMonitorHaiku(intervalInSeconds), extensionContext().identifier());
}
WebExtensionAPIEvent& WebExtensionAPIIdle::onStateChanged()
{
    if (!m_onStateChanged) {
        m_onStateChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::IdleOnStateChanged);
        // The UI process watches the state and sends the changes
        // (dispatchIdleStateChangedHaiku), waking a stopped background.
        WebProcess::singleton().send(Messages::WebExtensionContext::IdleMonitorHaiku(0), extensionContext().identifier());
    }
    return *m_onStateChanged;
}

void WebExtensionContextProxy::dispatchIdleStateChangedHaiku(const String& state)
{
    auto argument = JSON::Value::create(state)->toJSONString();
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        namespaceObject.idle().onStateChanged().invokeListenersWithJSONArgument(argument);
    });
}
}
#endif
