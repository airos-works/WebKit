/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDownloads.h"
#include "JSWebExtensionMessageReply.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <cmath>
#include <limits>

// Argument types are checked here and the UI process validates every value
// again. Downloads are started by the UI process on behalf of the calling
// extension page, so a blob: URL created by that page stays resolvable.

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/downloads

static bool isValidDownloadIdentifier(double identifier)
{
    return std::isfinite(identifier) && std::trunc(identifier) == identifier && identifier >= 0 && identifier <= static_cast<double>(1ull << 53);
}

static void replyWithVoid(WebExtensionCallbackHandler& callback, std::expected<void, WebExtensionError>&& result)
{
    if (!result) {
        callback.reportError(result.error());
        return;
    }
    callback.call();
}

static void replyWithJSON(WebExtensionCallbackHandler& callback, std::expected<String, WebExtensionError>&& result)
{
    if (!result) {
        callback.reportError(result.error());
        return;
    }
    callback.call(fromJSON(callback.globalContext(), JSON::Value::parseJSON(result.value())));
}

void WebExtensionAPIDownloads::download(WebPageProxyIdentifier webPageProxyIdentifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object"_s);
        return;
    }
    RefPtr url = object->getValue("url"_s);
    if (!url || url->asString().isEmpty()) {
        outExceptionString = toErrorString(nullString(), "url"_s, "it must be a non-empty string"_s);
        return;
    }

    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsDownload(webPageProxyIdentifier, object->toJSONString()), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<double, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call(JSValueMakeNumber(callback->globalContext(), result.value()));
    }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::search(RefPtr<JSON::Value> query, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (!query || !query->asObject()) {
        outExceptionString = toErrorString(nullString(), "query"_s, "it must be an object"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsSearch(query->toJSONString()), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        replyWithJSON(callback, WTF::move(result));
    }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::cancel(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (!isValidDownloadIdentifier(downloadIdentifier)) {
        outExceptionString = toErrorString(nullString(), "downloadId"_s, "it must be a non-negative integer"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsCancel(downloadIdentifier), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
        replyWithVoid(callback, WTF::move(result));
    }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::erase(RefPtr<JSON::Value> query, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (!query || !query->asObject()) {
        outExceptionString = toErrorString(nullString(), "query"_s, "it must be an object"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsErase(query->toJSONString()), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        replyWithJSON(callback, WTF::move(result));
    }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::itemAction(ASCIILiteral action, double downloadIdentifier, const String& optionsJSON, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (!isValidDownloadIdentifier(downloadIdentifier)) {
        outExceptionString = toErrorString(nullString(), "downloadId"_s, "it must be a non-negative integer"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsItemAction(action, downloadIdentifier, optionsJSON), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        // Only getFileIcon() answers with a value.
        if (result && result->isEmpty()) {
            callback->call();
            return;
        }
        replyWithJSON(callback, WTF::move(result));
    }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::open(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    // The UI process checks for the downloads.open permission.
    itemAction("open"_s, downloadIdentifier, { }, WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDownloads::pause(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    itemAction("pause"_s, downloadIdentifier, { }, WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDownloads::resume(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    itemAction("resume"_s, downloadIdentifier, { }, WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDownloads::removeFile(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    itemAction("removeFile"_s, downloadIdentifier, { }, WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDownloads::acceptDanger(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    itemAction("acceptDanger"_s, downloadIdentifier, { }, WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDownloads::setUiOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object || !object->getValue("enabled"_s) || !object->getValue("enabled"_s)->asBoolean()) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object with a boolean 'enabled'"_s);
        return;
    }
    // No download: the UI process takes the options from the JSON.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsItemAction("setUiOptions"_s, 0, object->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            replyWithVoid(callback, result ? std::expected<void, WebExtensionError> { } : makeUnexpected(result.error()));
        }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::setShelfEnabled(bool enabled, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Chrome's older name of setUiOptions({enabled}).
    Ref object = JSON::Object::create();
    object->setBoolean("enabled"_s, enabled);
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsItemAction("setUiOptions"_s, 0, object->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            replyWithVoid(callback, result ? std::expected<void, WebExtensionError> { } : makeUnexpected(result.error()));
        }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::drag(double, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Chrome's drag of a finished download from an extension page starts a
    // native drag from the mouse button held down at the call, which an API
    // call cannot do in Summit's views. A clean refusal, so callers can
    // fall back (show() opens the file's folder).
    callback->reportError("downloads.drag() is not supported; use downloads.show() instead."_s);
}

void WebExtensionAPIDownloads::getFileIcon(double downloadIdentifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (options && !options->asObject()) {
        outExceptionString = toErrorString(nullString(), "options"_s, "it must be an object"_s);
        return;
    }
    itemAction("getFileIcon"_s, downloadIdentifier, options ? options->toJSONString() : String(), WTF::move(callback), outExceptionString);
}

void WebExtensionAPIDownloads::show(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (!isValidDownloadIdentifier(downloadIdentifier)) {
        outExceptionString = toErrorString(nullString(), "downloadId"_s, "it must be a non-negative integer"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsShow(downloadIdentifier), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        // Firefox resolves with true; Chrome's callback takes no argument.
        callback->call(JSValueMakeBoolean(callback->globalContext(), true));
    }, extensionContext().identifier());
}

void WebExtensionAPIDownloads::showDefaultFolder(Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DownloadsShowDefaultFolder(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
        replyWithVoid(callback, WTF::move(result));
    }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPIDownloads::onCreated()
{
    if (!m_onCreated)
        m_onCreated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DownloadsOnCreated);
    return *m_onCreated;
}

WebExtensionAPIEvent& WebExtensionAPIDownloads::onChanged()
{
    if (!m_onChanged)
        m_onChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DownloadsOnChanged);
    return *m_onChanged;
}

WebExtensionAPIEvent& WebExtensionAPIDownloads::onDeterminingFilename()
{
    if (!m_onDeterminingFilename)
        m_onDeterminingFilename = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DownloadsOnDeterminingFilename);
    return *m_onDeterminingFilename;
}

WebExtensionAPIEvent& WebExtensionAPIDownloads::onErased()
{
    if (!m_onErased)
        m_onErased = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DownloadsOnErased);
    return *m_onErased;
}

void WebExtensionAPIDownloads::dispatchEvent(WebExtensionEventListenerType type, const String& argumentJSON)
{
    // Each listener receives its own object parsed from the JSON argument.
    switch (type) {
    case WebExtensionEventListenerType::DownloadsOnCreated:
        if (m_onCreated)
            m_onCreated->invokeListenersWithJSONArgument(argumentJSON);
        break;
    case WebExtensionEventListenerType::DownloadsOnChanged:
        if (m_onChanged)
            m_onChanged->invokeListenersWithJSONArgument(argumentJSON);
        break;
    case WebExtensionEventListenerType::DownloadsOnErased:
        if (m_onErased)
            m_onErased->invokeListenersWithJSONArgument(argumentJSON);
        break;
    default:
        ASSERT_NOT_REACHED();
        break;
    }
}

// Chrome's onDeterminingFilename: each listener gets (item, suggest). It
// calls suggest({filename, conflictAction}) or suggest() before it returns,
// or returns true and calls suggest later. The first suggestion of this
// process answers; one that never comes is no suggestion (once every listener
// has returned without keeping suggest, or when the UI process stops waiting).
void WebExtensionContextProxy::dispatchDownloadsDeterminingFilenameHaiku(const String& itemJSON, CompletionHandler<void(String&&)>&& completionHandler)
{
    if (!hasPermission(WebExtensionPermission::downloads())) {
        completionHandler({ });
        return;
    }
    Ref reply = createWebExtensionMessageReply(WTF::move(completionHandler));
    bool kept = false;
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        auto& event = namespaceObject.downloads().onDeterminingFilename();
        auto listeners = event.listeners();
        for (RefPtr listener : listeners) {
            auto context = listener->globalContext();
            Protected<JSValueRef> item(context, JSValueMakeFromJSONString(context, toJSString(itemJSON).get()));
            Protected<JSValueRef> suggest(context, createWebExtensionMessageReplyFunction(context, reply.copyRef()));
            auto result = listener->call(item.get(), suggest.get());
            if (result && JSValueIsBoolean(context, result) && JSValueToBoolean(context, result))
                kept = true;
        }
    });
    if (!kept)
        reply.get()(nullptr, nullptr);
}

void WebExtensionContextProxy::dispatchDownloadsEvent(WebExtensionEventListenerType type, const String& argumentJSON)
{
    if (type != WebExtensionEventListenerType::DownloadsOnCreated && type != WebExtensionEventListenerType::DownloadsOnChanged && type != WebExtensionEventListenerType::DownloadsOnErased)
        return;
    if (!hasPermission(WebExtensionPermission::downloads()))
        return;
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        namespaceObject.downloads().dispatchEvent(type, argumentJSON);
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
