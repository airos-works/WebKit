/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
// Firefox's webRequest.filterResponseData() and webRequest.getSecurityInfo()
// (#383). The network process holds the response body and exchanges it with
// this process (NetworkProcess/NetworkStreamFilterHaiku.h); the StreamFilter
// object is plain JavaScript over a native bridge.
#include "config.h"
#include "WebExtensionAPIWebRequest.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "NetworkConnectionToWebProcessMessages.h"
#include "MessageSenderInlines.h"
#include "NetworkProcessConnection.h"
#include "Protected.h"
#include "SharedBufferReference.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <JavaScriptCore/JSRetainPtr.h>
#include <JavaScriptCore/JSTypedArray.h>
#include <WebCore/SharedBuffer.h>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/StdLibExtras.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {

// Must match NetworkStreamFilterHaiku.h.
enum class StreamFilterEvent : uint8_t { Start, Data, Stop, Error };
enum class StreamFilterCommand : uint8_t { Close, Disconnect, Suspend, Resume };

namespace {

struct StreamFilterRecord {
    JSGlobalContextRef context { nullptr };
    JSObjectRef dispatch { nullptr };
};

HashMap<uint64_t, StreamFilterRecord>& streamFilters()
{
    static NeverDestroyed<HashMap<uint64_t, StreamFilterRecord>> filters;
    return filters;
}

void forgetStreamFilter(uint64_t identifier)
{
    auto record = streamFilters().take(identifier);
    if (!record.context)
        return;
    JSValueUnprotect(record.context, record.dispatch);
    JSGlobalContextRelease(record.context);
}

void sendToNetworkProcess(uint64_t identifier, StreamFilterCommand command)
{
    WebProcess::singleton().ensureNetworkProcessConnection().connection().send(Messages::NetworkConnectionToWebProcess::StreamFilterCommandHaiku(identifier, static_cast<uint8_t>(command)), 0);
}

// The bridge the StreamFilter object calls: (operation, data).
JSValueRef streamFilterNative(JSContextRef context, JSObjectRef function, JSObjectRef, size_t argumentCount, const JSValueRef arguments[], JSValueRef* exception)
{
    auto identifier = reinterpret_cast<uintptr_t>(JSObjectGetPrivate(function));
    if (!argumentCount || !identifier)
        return JSValueMakeUndefined(context);
    auto operation = static_cast<int>(JSValueToNumber(context, arguments[0], nullptr));
    switch (operation) {
    case 0: { // write(data)
        if (argumentCount < 2 || !JSValueIsObject(context, arguments[1]))
            return JSValueMakeBoolean(context, false);
        auto object = JSValueToObject(context, arguments[1], exception);
        std::span<const uint8_t> bytes;
        auto type = JSValueGetTypedArrayType(context, arguments[1], exception);
        if (type == kJSTypedArrayTypeArrayBuffer) {
            auto* data = static_cast<const uint8_t*>(JSObjectGetArrayBufferBytesPtr(context, object, exception));
            bytes = unsafeMakeSpan(data, JSObjectGetArrayBufferByteLength(context, object, exception));
        } else if (type != kJSTypedArrayTypeNone) {
            auto* data = static_cast<const uint8_t*>(JSObjectGetTypedArrayBytesPtr(context, object, exception));
            bytes = unsafeMakeSpan(data, JSObjectGetTypedArrayByteLength(context, object, exception));
        } else
            return JSValueMakeBoolean(context, false);
        if (!bytes.empty()) {
            WebProcess::singleton().ensureNetworkProcessConnection().connection().send(Messages::NetworkConnectionToWebProcess::StreamFilterWriteHaiku(identifier,
                IPC::SharedBufferReference { WebCore::SharedBuffer::create(bytes) }), 0);
        }
        return JSValueMakeBoolean(context, true);
    }
    case 1: // close()
        sendToNetworkProcess(identifier, StreamFilterCommand::Close);
        forgetStreamFilter(identifier);
        break;
    case 2: // disconnect()
        sendToNetworkProcess(identifier, StreamFilterCommand::Disconnect);
        forgetStreamFilter(identifier);
        break;
    case 3:
        sendToNetworkProcess(identifier, StreamFilterCommand::Suspend);
        break;
    case 4:
        sendToNetworkProcess(identifier, StreamFilterCommand::Resume);
        break;
    default:
        break;
    }
    return JSValueMakeUndefined(context);
}

// Firefox's StreamFilter: an EventTarget with on* handlers, status and error.
constexpr auto streamFilterFactorySource = "(function(native) {"
    "'use strict';"
    "const Base = typeof EventTarget === 'function' ? EventTarget : Object;"
    "let status = 'uninitialized', error = '';"
    "const handlers = { start: null, data: null, stop: null, error: null };"
    "class StreamFilter extends Base {"
    "  get status() { return status; }"
    "  get error() { return error; }"
    "  write(data) {"
    "    if (!['transferringdata', 'finishedtransferringdata', 'suspended'].includes(status))"
    "      throw new Error('StreamFilter not initialized');"
    "    if (!native(0, data)) throw new TypeError('StreamFilter.write: an ArrayBuffer or a typed array is expected');"
    "  }"
    "  close() {"
    "    if (status === 'closed' || status === 'disconnected' || status === 'failed') return;"
    "    status = 'closed'; native(1);"
    "  }"
    "  disconnect() {"
    "    if (status === 'closed' || status === 'disconnected' || status === 'failed') return;"
    "    status = 'disconnected'; native(2);"
    "  }"
    "  suspend() { if (status === 'transferringdata') { status = 'suspended'; native(3); } }"
    "  resume() { if (status === 'suspended') { status = 'transferringdata'; native(4); } }"
    "}"
    "for (const type of Object.keys(handlers)) {"
    "  Object.defineProperty(StreamFilter.prototype, 'on' + type, {"
    "    get() { return handlers[type]; },"
    "    set(value) { handlers[type] = typeof value === 'function' ? value : null; },"
    "    configurable: true, enumerable: true });"
    "}"
    "Object.defineProperty(StreamFilter, 'name', { value: 'StreamFilter' });"
    "const filter = new StreamFilter();"
    "function fire(type, data) {"
    "  let event;"
    "  if (typeof Event === 'function') event = new Event(type); else event = { type };"
    "  if (data !== undefined) Object.defineProperty(event, 'data', { value: data, enumerable: true });"
    "  try { if (handlers[type]) handlers[type].call(filter, event); } catch (e) { (globalThis.reportError || console.error)(e); }"
    "  if (typeof filter.dispatchEvent === 'function') filter.dispatchEvent(event);"
    "}"
    "function dispatch(kind, data, message) {"
    "  switch (kind) {"
    "  case 0: if (status === 'uninitialized') status = 'transferringdata'; fire('start'); break;"
    "  case 1: fire('data', data); break;"
    "  case 2: if (status === 'transferringdata' || status === 'suspended') status = 'finishedtransferringdata'; fire('stop'); break;"
    "  case 3: if (status !== 'closed' && status !== 'disconnected') { status = 'failed'; error = message || 'Invalid request ID'; fire('error'); } break;"
    "  }"
    "}"
    "return [filter, dispatch];"
    "})"_s;

uint64_t nextStreamFilterIdentifier()
{
    static uint64_t identifier;
    return ++identifier;
}

} // namespace

JSValueRef WebExtensionAPIWebRequest::filterResponseData(WebCore::FrameIdentifier frameIdentifier, JSContextRef context, const String& requestId, String& outExceptionString)
{
    Ref extension = extensionContext();
    // Firefox: Manifest V2 needs webRequestBlocking, V3 also webRequestFilterResponse.
    if (!extension->hasPermission("webRequestBlocking"_s) || (extension->supportsManifestVersion(3) && !extension->hasPermission("webRequestFilterResponse"_s))) {
        outExceptionString = extension->supportsManifestVersion(3)
            ? "filterResponseData() needs the \"webRequestBlocking\" and \"webRequestFilterResponse\" permissions."_s
            : "filterResponseData() needs the \"webRequestBlocking\" permission."_s;
        return JSValueMakeUndefined(context);
    }
    bool validIdentifier = false;
    auto requestIdentifier = parseInteger<uint64_t>(requestId);
    validIdentifier = requestIdentifier && *requestIdentifier;

    JSRetainPtr source = toJSString(streamFilterFactorySource);
    JSValueRef factory = JSEvaluateScript(context, source.get(), nullptr, nullptr, 1, nullptr);
    if (!factory || !JSValueIsObject(context, factory))
        return JSValueMakeUndefined(context);
    auto identifier = nextStreamFilterIdentifier();
    JSClassDefinition definition = kJSClassDefinitionEmpty;
    definition.callAsFunction = streamFilterNative;
    static JSClassRef nativeClass = JSClassCreate(&definition);
    JSValueRef native = JSObjectMake(context, nativeClass, reinterpret_cast<void*>(static_cast<uintptr_t>(identifier)));
    JSValueRef pair = JSObjectCallAsFunction(context, const_cast<JSObjectRef>(factory), nullptr, 1, &native, nullptr);
    if (!pair || !JSValueIsObject(context, pair))
        return JSValueMakeUndefined(context);
    auto pairObject = const_cast<JSObjectRef>(pair);
    JSValueRef filter = JSObjectGetPropertyAtIndex(context, pairObject, 0, nullptr);
    JSValueRef dispatch = JSObjectGetPropertyAtIndex(context, pairObject, 1, nullptr);
    if (!JSValueIsObject(context, dispatch))
        return JSValueMakeUndefined(context);

    auto globalContext = JSGlobalContextRetain(JSContextGetGlobalContext(context));
    auto dispatchObject = const_cast<JSObjectRef>(dispatch);
    JSValueProtect(globalContext, dispatchObject);
    streamFilters().set(identifier, StreamFilterRecord { globalContext, dispatchObject });

    if (!validIdentifier) {
        // Firefox: the filter fails asynchronously.
        RunLoop::mainSingleton().dispatch([identifier] {
            dispatchStreamFilterEventHaiku(identifier, static_cast<uint8_t>(StreamFilterEvent::Error), { }, "Invalid request ID"_s);
        });
        return filter;
    }

    // The UI process checks the extension's access to the request, then
    // attaches the filter in the network process, before it answers the
    // blocking listener this call is made from (messages keep their order).
    Ref arguments = JSON::Object::create();
    arguments->setString("requestId"_s, requestId);
    arguments->setDouble("filterId"_s, static_cast<double>(identifier));
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::WebRequestQueryHaiku(frameIdentifier, "filterResponseData"_s, arguments->toJSONString()),
        [identifier](std::expected<String, WebExtensionError>&& result) {
            if (result && *result == "true"_s)
                return;
            dispatchStreamFilterEventHaiku(identifier, static_cast<uint8_t>(StreamFilterEvent::Error), { }, result ? "Invalid request ID"_s : result.error());
        }, extension->identifier());
    return filter;
}

void WebExtensionAPIWebRequest::dispatchStreamFilterEventHaiku(uint64_t identifier, uint8_t event, std::span<const uint8_t> data, const String& error)
{
    auto iterator = streamFilters().find(identifier);
    if (iterator == streamFilters().end())
        return;
    auto record = iterator->value;
    auto context = record.context;
    JSValueRef arguments[3] = { JSValueMakeNumber(context, event), JSValueMakeUndefined(context), JSValueMakeUndefined(context) };
    if (static_cast<StreamFilterEvent>(event) == StreamFilterEvent::Data) {
        auto* bytes = static_cast<uint8_t*>(fastMalloc(std::max<size_t>(data.size(), 1)));
        memcpySpan(unsafeMakeSpan(bytes, data.size()), data);
        arguments[1] = JSObjectMakeArrayBufferWithBytesNoCopy(context, bytes, data.size(), [](void* bytes, void*) { fastFree(bytes); }, nullptr, nullptr);
    }
    if (!error.isNull()) {
        JSRetainPtr string = toJSString(error);
        arguments[2] = JSValueMakeString(context, string.get());
    }
    // Keep the context alive while its listeners run (one may close it).
    JSGlobalContextRetain(context);
    JSObjectCallAsFunction(context, record.dispatch, nullptr, 3, arguments, nullptr);
    switch (static_cast<StreamFilterEvent>(event)) {
    case StreamFilterEvent::Data:
        // The ondata listeners have run: the network process may send more.
        if (streamFilters().contains(identifier))
            WebProcess::singleton().ensureNetworkProcessConnection().connection().send(Messages::NetworkConnectionToWebProcess::StreamFilterAcknowledgeHaiku(identifier, data.size()), 0);
        break;
    case StreamFilterEvent::Error:
        forgetStreamFilter(identifier);
        break;
    default:
        break;
    }
    JSGlobalContextRelease(context);
}

void WebExtensionAPIWebRequest::getSecurityInfo(const String& requestId, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("requestId"_s, requestId);
    if (options) {
        RefPtr object = options->asObject();
        if (!object && options->type() != JSON::Value::Type::Null) {
            outExceptionString = toErrorString(nullString(), "options"_s, "an object is expected"_s);
            return;
        }
        if (object) {
            if (auto value = object->getBoolean("certificateChain"_s))
                arguments->setBoolean("certificateChain"_s, *value);
            if (auto value = object->getBoolean("rawDER"_s))
                arguments->setBoolean("rawDER"_s, *value);
        }
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::WebRequestQueryHaiku(std::nullopt, "getSecurityInfo"_s, arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
            callback->call(value.get());
        }, extensionContext().identifier());
}

} // namespace WebKit

#endif
