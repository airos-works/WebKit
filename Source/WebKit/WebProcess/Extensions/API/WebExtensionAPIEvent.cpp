/*
 * Copyright (C) 2022 Apple Inc. All rights reserved.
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
#include "WebExtensionAPIEvent.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionControllerProxy.h"
#include "WebFrame.h"
#include "WebPage.h"
#include "WebProcess.h"
#include <array>

namespace WebKit {

void WebExtensionAPIEvent::invokeListeners()
{
    if (m_listeners.isEmpty())
        return;

    // Copy the listeners since call() can trigger a mutation of the listeners.
    auto listenersCopy = m_listeners;

    for (RefPtr listener : listenersCopy)
        listener->call();
}

void WebExtensionAPIEvent::invokeListenersWithJSONArguments(const Vector<String>& arguments)
{
    RELEASE_ASSERT(arguments.size() <= 3);
    auto listeners = m_listeners;
    for (RefPtr listener : listeners) {
        auto context = listener->globalContext();
        std::array<Protected<JSValueRef>, 3> values;
        for (size_t i = 0; i < arguments.size(); ++i) {
            auto value = arguments[i].isEmpty() ? JSValueMakeUndefined(context)
                : JSValueMakeFromJSONString(context, toJSString(arguments[i]).get());
            RELEASE_ASSERT(value);
            // Protect each value before parsing the next argument can collect
            // garbage. A fresh parse also isolates mutations between listeners.
            values[i] = Protected<JSValueRef>(context, value);
        }
        switch (arguments.size()) {
        case 0:
            listener->call();
            break;
        case 1:
            listener->call(values[0].get());
            break;
        case 2:
            listener->call(values[0].get(), values[1].get());
            break;
        case 3:
            listener->call(values[0].get(), values[1].get(), values[2].get());
            break;
        }
    }
}

void WebExtensionAPIEvent::invokeListenersWithJSONArgument(const String& argument)
{
    if (m_listeners.isEmpty())
        return;

    // Copy the listeners since call() can trigger a mutation of the listeners.
    auto listenersCopy = m_listeners;

    for (RefPtr listener : listenersCopy)
        listener->call(!argument.isEmpty() ? JSValueMakeFromJSONString(listener->globalContext(), toJSString(argument).get()) : JSValueMakeUndefined(listener->globalContext()));
}

void WebExtensionAPIEvent::invokeListenersWithJSArgument(JSListenerArgument argument1, JSListenerArgument argument2)
{
    if (m_listeners.isEmpty())
        return;

    // Copy the listeners since call() can trigger a mutation of the listeners.
    auto listenersCopy = m_listeners;

    auto argument = [](JSContextRef context, JSListenerArgument argumentValue) {
        if (argumentValue.convertToJSON)
            return !argumentValue.argument.isEmpty() ? JSValueMakeFromJSONString(context, toJSString(argumentValue.argument).get()) : JSValueMakeUndefined(context);
        return toJSValueRef(context, argumentValue.argument);
    };

    for (RefPtr listener : listenersCopy)
        listener->call(argument(listener->globalContext(), argument1), argument(listener->globalContext(), argument2));
}

void WebExtensionAPIEvent::invokeListenersWithJSONArgument(const String& argument1, const String& argument2)
{
    if (m_listeners.isEmpty())
        return;

    // Copy the listeners since call() can trigger a mutation of the listeners.
    auto listenersCopy = m_listeners;

    for (RefPtr listener : listenersCopy) {
        listener->call(
            toJSValueRef(listener->globalContext(), argument1),
            !argument2.isEmpty() ? JSValueMakeFromJSONString(listener->globalContext(), toJSString(argument2).get()) : JSValueMakeUndefined(listener->globalContext())
        );
    }
}

void WebExtensionAPIEvent::addListener(WebCore::FrameIdentifier frameIdentifier, RefPtr<WebExtensionCallbackHandler> listener)
{
    // A function already listening is not added again, as in other browsers
    // and upstream's Cocoa event: a second registration called it twice per
    // event and sent the UI process another AddListener (#301).
    if (hasListener(listener))
        return;

    m_frameIdentifier = frameIdentifier;
    m_listeners.append(listener);

#if USE(SUMMIT_EXTENSIONS)
    // An event Summit never fires (createUnfired) has nothing to tell the UI process.
    if (m_type == WebExtensionEventListenerType::Unknown)
        return;
#endif

    if (!hasExtensionContext()) {
        RefPtr webFrame = WebProcess::singleton().webFrame(m_frameIdentifier);
        RefPtr webPage = webFrame ? webFrame->page() : nullptr;
        RefPtr webExtensionControllerProxy = webPage ? webPage->webExtensionControllerProxy() : nullptr;

        if (webExtensionControllerProxy && webExtensionControllerProxy->inTestingMode()) {
            webExtensionControllerProxy->addFrameWithTestListeners(*webFrame);

            for (Ref extensionContext : webExtensionControllerProxy->extensionContexts()) {
                extensionContext->addFrameWithExtensionContent(*webFrame);
                WebProcess::singleton().send(Messages::WebExtensionContext::AddListener(*m_frameIdentifier, m_type, contentWorldType()), extensionContext->identifier());
            }
        }

        return;
    }

    WebProcess::singleton().send(Messages::WebExtensionContext::AddListener(*m_frameIdentifier, m_type, contentWorldType()), extensionContext().identifier());
}

void WebExtensionAPIEvent::addListenersToContext(WebExtensionContextProxy& context)
{
    if (!m_frameIdentifier)
        return;

#if USE(SUMMIT_EXTENSIONS)
    if (m_type == WebExtensionEventListenerType::Unknown)
        return;
#endif

    for (size_t i = 0; i < m_listeners.size(); ++i)
        WebProcess::singleton().send(Messages::WebExtensionContext::AddListener(*m_frameIdentifier, m_type, contentWorldType()), context.identifier());
}

void WebExtensionAPIEvent::removeListener(WebCore::FrameIdentifier frameIdentifier, RefPtr<WebExtensionCallbackHandler> listener)
{
    auto removedCount = m_listeners.removeAllMatching([&](auto& entry) {
        return entry->callbackFunction() == listener->callbackFunction();
    });
#if USE(SUMMIT_EXTENSIONS)
    m_listenerFilters.removeAllMatching([&](auto& entry) {
        return entry.first->callbackFunction() == listener->callbackFunction();
    });
#endif

    if (!removedCount)
        return;

#if USE(SUMMIT_EXTENSIONS)
    if (m_type == WebExtensionEventListenerType::Unknown)
        return;
#endif

    ASSERT(frameIdentifier == m_frameIdentifier);

    if (!hasExtensionContext()) {
        RefPtr webFrame = WebProcess::singleton().webFrame(m_frameIdentifier);
        RefPtr webPage = webFrame ? webFrame->page() : nullptr;
        RefPtr webExtensionControllerProxy = webPage ? webPage->webExtensionControllerProxy() : nullptr;

        if (webExtensionControllerProxy && webExtensionControllerProxy->inTestingMode()) {
            for (Ref extensionContext : webExtensionControllerProxy->extensionContexts())
                WebProcess::singleton().send(Messages::WebExtensionContext::RemoveListener(*m_frameIdentifier, m_type, contentWorldType(), removedCount), extensionContext->identifier());
        }

        return;
    }

    WebProcess::singleton().send(Messages::WebExtensionContext::RemoveListener(*m_frameIdentifier, m_type, contentWorldType(), removedCount), extensionContext().identifier());
}

bool WebExtensionAPIEvent::hasListener(RefPtr<WebExtensionCallbackHandler> listener)
{
    return m_listeners.containsIf([&](auto& entry) {
        return entry->callbackFunction() == listener->callbackFunction();
    });
}

void WebExtensionAPIEvent::addListenerFromScript(WebCore::FrameIdentifier frameIdentifier, JSContextRef context, JSValueRef listener, JSValueRef filter)
{
    // Vue.js devtools' port client adds a null onMessage listener before its
    // handler exists; an exception there left its port unused for good.
    if (!listener || !isFunction(context, listener))
        return;
    RefPtr handler = toJSCallbackHandler(context, listener, protect(runtime()));
#if USE(SUMMIT_EXTENSIONS)
    // Firefox's extra listener parameters for tabs.onUpdated: a filter the
    // event checks before calling the listener (dispatchTabsUpdatedEvent).
    if (m_type == WebExtensionEventListenerType::TabsOnUpdated && filter && JSValueIsObject(context, filter) && !hasListener(handler)) {
        if (RefPtr value = toJSONValue(context, filter, NullValuePolicy::Allowed); value && value->asObject())
            m_listenerFilters.append({ handler, value->asObject().releaseNonNull() });
    }
#else
    UNUSED_PARAM(filter);
#endif
    addListener(frameIdentifier, WTF::move(handler));
}

#if USE(SUMMIT_EXTENSIONS)
RefPtr<JSON::Object> WebExtensionAPIEvent::filterForListener(const WebExtensionCallbackHandler& listener) const
{
    for (auto& [handler, filter] : m_listenerFilters) {
        if (handler->callbackFunction() == listener.callbackFunction())
            return filter.copyRef();
    }
    return nullptr;
}
#endif

void WebExtensionAPIEvent::removeListenerFromScript(WebCore::FrameIdentifier frameIdentifier, JSContextRef context, JSValueRef listener)
{
    if (!listener || !isFunction(context, listener))
        return;
    removeListener(frameIdentifier, toJSCallbackHandler(context, listener, protect(runtime())));
}

bool WebExtensionAPIEvent::hasListenerFromScript(JSContextRef context, JSValueRef listener)
{
    if (!listener || !isFunction(context, listener))
        return false;
    return hasListener(toJSCallbackHandler(context, listener, protect(runtime())));
}

#if USE(SUMMIT_EXTENSIONS)
Ref<WebExtensionAPIEvent> WebExtensionAPIEvent::createUnfired(WebExtensionAPIObject& parentObject, ASCIILiteral propertyName)
{
    Ref event = create(parentObject, WebExtensionEventListenerType::Unknown);
    event->setPropertyPath(String { propertyName }, &parentObject);
    return event;
}
#endif

void WebExtensionAPIEvent::removeAllListeners()
{
    if (m_listeners.isEmpty())
        return;

    auto removedCount = m_listeners.size();
    m_listeners.clear();
#if USE(SUMMIT_EXTENSIONS)
    m_listenerFilters.clear();
#endif

#if USE(SUMMIT_EXTENSIONS)
    if (m_type == WebExtensionEventListenerType::Unknown)
        return;
#endif

    if (!hasExtensionContext()) {
        RefPtr webFrame = WebProcess::singleton().webFrame(m_frameIdentifier);
        RefPtr webPage = webFrame ? webFrame->page() : nullptr;
        RefPtr webExtensionControllerProxy = webPage ? webPage->webExtensionControllerProxy() : nullptr;

        if (webExtensionControllerProxy && webExtensionControllerProxy->inTestingMode()) {
            for (Ref extensionContext : webExtensionControllerProxy->extensionContexts())
                WebProcess::singleton().send(Messages::WebExtensionContext::RemoveListener(*m_frameIdentifier, m_type, contentWorldType(), removedCount), extensionContext->identifier());
        }

        return;
    }

    WebProcess::singleton().send(Messages::WebExtensionContext::RemoveListener(*m_frameIdentifier, m_type, contentWorldType(), removedCount), extensionContext().identifier());
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
