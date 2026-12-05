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
#include "WebExtensionControllerProxy.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionAPINamespace.h"
#include "JSWebExtensionAPIWebPageNamespace.h"
#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionAPITest.h"
#include "WebExtensionAPIWebPageNamespace.h"
#include "WebExtensionContextProxy.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPackageFamily.h"
#include "WebExtensionUserScriptWorld.h"
#endif
#include "WebExtensionControllerMessages.h"
#include "WebExtensionControllerProxyMessages.h"
#include "WebExtensionFrameIdentifier.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionMatchPattern.h"
#include "WebFrame.h"
#include "WebPage.h"
#include "WebProcess.h"
#include <JavaScriptCore/APICast.h>
#include <WebCore/DocumentLoader.h>
#include <WebCore/FrameLoader.h>
#include <WebCore/JSDOMGlobalObject.h>
#include <WebCore/LocalFrame.h>
#include <wtf/Borrow.h>
#if USE(SUMMIT_EXTENSIONS)
#include <JavaScriptCore/JSCInlines.h>
#include <JavaScriptCore/TopExceptionScope.h>
#include <JavaScriptCore/Error.h>
#include <JavaScriptCore/JSArray.h>
#include <JavaScriptCore/JSNativeStdFunction.h>
#include <JavaScriptCore/JSPromise.h>
#include <JavaScriptCore/ObjectConstructor.h>
#include <JavaScriptCore/PropertyNameArray.h>
#include <WebCore/DocumentInlines.h>
#include <WebCore/FrameDestructionObserverInlines.h>
#include <WebCore/JSDOMExceptionHandling.h>
#include <WebCore/JSDOMWindow.h>
#include <WebCore/JSEvent.h>
#include <WebCore/JSNode.h>
#include <WebCore/JSWindowProxy.h>
#include <WebCore/LocalDOMWindow.h>
#include <WebCore/Document.h>
#include <WebCore/SecurityOrigin.h>
#include <WebCore/NodeDocument.h>
#include <WebCore/ScriptController.h>
#include <WebCore/SerializedScriptValue.h>
#include <WebCore/WindowProxy.h>
#include <wtf/text/MakeString.h>
#if USE(SUMMIT_EXTENSIONS)
#include "APIError.h"
#include <WebCore/NavigationAction.h>
#include <WebCore/ResourceError.h>
#include <wtf/ProcessID.h>
#endif
#endif
#include <wtf/HashMap.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebKit {

using namespace WebCore;

NODELETE static HashMap<WebExtensionControllerIdentifier, WeakPtr<WebExtensionControllerProxy>>& webExtensionControllerProxies()
{
    static MainRunLoopNeverDestroyed<HashMap<WebExtensionControllerIdentifier, WeakPtr<WebExtensionControllerProxy>>> controllers;
    return controllers;
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebExtensionControllerProxy);

RefPtr<WebExtensionControllerProxy> WebExtensionControllerProxy::get(WebExtensionControllerIdentifier identifier)
{
    return webExtensionControllerProxies().get(identifier);
}

Ref<WebExtensionControllerProxy> WebExtensionControllerProxy::getOrCreate(const WebExtensionControllerParameters& parameters, WebPage* newPage)
{
    auto updateProperties = [&](WebExtensionControllerProxy& controller) {
        WebExtensionContextProxySet contexts;
        WebExtensionContextProxyBaseURLMap baseURLMap;

        for (auto& contextParameters : borrow(parameters.contextParameters)) {
            Ref context = WebExtensionContextProxy::getOrCreate(contextParameters, controller, newPage);
            baseURLMap.add(contextParameters.baseURL.protocolHostAndPort(), context);
            contexts.add(context);
        }

        controller.m_testingMode = parameters.testingMode;
        controller.m_extensionContexts = WTF::move(contexts);
        controller.m_extensionContextBaseURLMap = WTF::move(baseURLMap);
    };

    if (RefPtr controller = get(parameters.identifier)) {
        updateProperties(*controller);
        return *controller;
    }

    Ref result = adoptRef(*new WebExtensionControllerProxy(parameters));
    updateProperties(result);
    return result;
}

WebExtensionControllerProxy::WebExtensionControllerProxy(const WebExtensionControllerParameters& parameters)
    : m_identifier(parameters.identifier)
{
    ASSERT(!get(m_identifier));
    webExtensionControllerProxies().add(m_identifier, *this);

    WebProcess::singleton().addMessageReceiver(Messages::WebExtensionControllerProxy::messageReceiverName(), m_identifier, *this);
}

WebExtensionControllerProxy::~WebExtensionControllerProxy()
{
    webExtensionControllerProxies().remove(m_identifier);
    WebProcess::singleton().removeMessageReceiver(*this);
}

void WebExtensionControllerProxy::load(const WebExtensionContextParameters& contextParameters)
{
    auto context = WebExtensionContextProxy::getOrCreate(contextParameters, *this);
    m_extensionContextBaseURLMap.add(contextParameters.baseURL.protocolHostAndPort(), context);
    m_extensionContexts.add(context);

#if PLATFORM(COCOA)
    addTestListenersToContext(context);
#endif
}

void WebExtensionControllerProxy::unload(WebExtensionContextIdentifier contextIdentifier)
{
    m_extensionContextBaseURLMap.removeIf([&](auto& entry) {
        return entry.value->unprivilegedIdentifier() == contextIdentifier;
    });

    m_extensionContexts.removeIf([&](auto& entry) {
        return entry->unprivilegedIdentifier() == contextIdentifier;
    });
}

RefPtr<WebExtensionContextProxy> WebExtensionControllerProxy::extensionContext(const String& uniqueIdentifier) const
{
    for (auto& extensionContext : m_extensionContexts) {
        if (extensionContext->uniqueIdentifier() == uniqueIdentifier)
            return extensionContext.ptr();
    }

    return nullptr;
}

RefPtr<WebExtensionContextProxy> WebExtensionControllerProxy::extensionContext(const URL& url) const
{
    return m_extensionContextBaseURLMap.get(url.protocolHostAndPort());
}

RefPtr<WebExtensionContextProxy> WebExtensionControllerProxy::extensionContext(WebFrame& frame, DOMWrapperWorld& world) const
{
    if (!world.isNormal()) {
        auto prefix = "WebExtension-"_s;
        if (!world.name().startsWith(prefix))
            return nullptr;

        auto prefixLength = prefix.length();
        auto uniqueIdentifier = world.name().substring(prefixLength);
#if USE(SUMMIT_EXTENSIONS)
        // Old documents can keep an unloaded extension's world alive. Its
        // name is reused on reenable, but it must never replace the current
        // world's bindings or receive the new extension's messages.
        RefPtr context = extensionContext(uniqueIdentifier);
        return context && context->matchesContentScriptWorld(world) ? context : nullptr;
#else
        return extensionContext(uniqueIdentifier);
#endif
    }

    return extensionContext(frame.url());
}

#if USE(SUMMIT_EXTENSIONS)
// Firefox's content-script helpers cloneInto(), exportFunction() and
// createObjectIn() (issue #106). Firefox's content scripts see the page
// through Xray wrappers, and these move values and functions into the page's
// compartment. WebKit's content scripts run in an isolated world of the same
// VM instead: a page-world object can be handed to the extension's world, but
// an extension-world object must never reach the page, whose code could then
// walk its constructors into the world that holds browser.*. So:
// - cloneInto(obj, scope, {cloneFunctions, wrapReflectors}) builds the copy in
//   the scope's world: the page's for a window, a document or a node (or
//   wrappedJSObject), else the scope object's own. Plain objects and arrays
//   are copied here; functions become exported functions with
//   cloneFunctions, DOM nodes and windows the target world's wrappers with
//   wrapReflectors; other values go through the structured clone.
// - exportFunction(fn, scope, {defineAs}) makes a function of the page's
//   world that calls fn. The page's arguments reach fn as they are (as
//   through Firefox's waived Xrays), DOM objects as the content script's own
//   wrappers; fn's result is cloned into the page (a promise settles a page
//   promise), and an exception reaches the page as a page Error with the
//   same message.
// - createObjectIn(scope, {defineAs}) makes an empty object in that world.
// - wrappedJSObject on the window, documents, nodes and events (#382) is a
//   membrane over the page's own object: reads give the page's values (its
//   objects behind the same membrane), calls and writes hand the page only
//   its own objects, the page's wrappers of nodes, exported functions for
//   functions, and clones of anything else. An exception the page throws
//   comes back behind the membrane too. Nothing of this world reaches the
//   page through it, as with Firefox's waived Xrays and exportFunction().
// - XPCNativeWrapper(x) gives this world's view of a page node or window,
//   XPCNativeWrapper.unwrap(x) its wrappedJSObject; content is the window.
// Chrome-family packages get none of these (their code tests for them).
// SUMMIT_FIREFOX_CONTENT_HELPERS=0 leaves them out.
static bool isInWorldHaiku(JSC::JSObject* object, WebCore::DOMWrapperWorld& world)
{
    auto* realm = dynamicDowncast<WebCore::JSDOMGlobalObject>(object->realmMayBeNull());
    return realm && &realm->world() == &world;
}

static WebCore::JSDOMGlobalObject* pageGlobalObjectHaiku(WebCore::LocalFrame* frame)
{
    return frame ? frame->script().globalObject(WebCore::mainThreadNormalWorldSingleton()) : nullptr;
}

// Firefox's targetScope stands for a compartment.
static WebCore::JSDOMGlobalObject* targetGlobalObjectHaiku(JSC::VM& vm, JSC::JSValue scope)
{
    if (!scope.isObject())
        return nullptr;
    if (auto* window = dynamicDowncast<WebCore::LocalDOMWindow>(WebCore::JSDOMWindow::toWrapped(vm, scope)))
        return pageGlobalObjectHaiku(window->frame());
    if (RefPtr node = WebCore::JSNode::toWrapped(vm, scope))
        return pageGlobalObjectHaiku(node->document().frame());
    return dynamicDowncast<WebCore::JSDOMGlobalObject>(JSC::asObject(scope)->realmMayBeNull());
}

// A node or window as the given world's wrapper for it.
static std::optional<JSC::JSValue> rewrapReflectorHaiku(JSC::VM& vm, JSC::JSValue value, WebCore::JSDOMGlobalObject& target)
{
    if (!value.isObject())
        return std::nullopt;
    if (RefPtr node = WebCore::JSNode::toWrapped(vm, value))
        return WebCore::toJS(&target, &target, *node);
    if (auto* window = WebCore::JSDOMWindow::toWrapped(vm, value)) {
        RefPtr frame = window->frame();
        return frame ? WebCore::toJS(&target, frame->windowProxy()) : JSC::jsNull();
    }
    return std::nullopt;
}

static JSC::JSObject* exportFunctionHaiku(JSC::VM&, WebCore::JSDOMGlobalObject& target, JSC::JSObject& function, const String& name);

class CloneIntoHaiku {
public:
    CloneIntoHaiku(JSC::JSGlobalObject& source, WebCore::JSDOMGlobalObject& target, bool cloneFunctions, bool wrapReflectors)
        : m_vm(source.vm())
        , m_source(source)
        , m_target(target)
        , m_cloneFunctions(cloneFunctions)
        , m_wrapReflectors(wrapReflectors)
    {
    }

    JSC::JSValue clone(JSC::JSValue);

private:
    JSC::JSValue throwDataCloneError(JSC::ThrowScope& scope, ASCIILiteral message)
    {
        // Thrown in the caller's world; exported functions turn it into a page Error.
        JSC::throwException(&m_source, scope, WebCore::createDOMException(&m_source, WebCore::ExceptionCode::DataCloneError, message));
        return { };
    }

    JSC::VM& m_vm;
    JSC::JSGlobalObject& m_source;
    WebCore::JSDOMGlobalObject& m_target;
    bool m_cloneFunctions;
    bool m_wrapReflectors;
    // Shared and circular references stay shared, as in a structured clone.
    // The copies are reachable from the root copy, which is on the stack.
    HashMap<JSC::JSObject*, JSC::JSValue> m_clones;
};

JSC::JSValue CloneIntoHaiku::clone(JSC::JSValue value)
{
    auto scope = DECLARE_THROW_SCOPE(m_vm);
    if (!value.isObject())
        return value;
    if (!m_vm.isSafeToRecurse()) {
        JSC::throwStackOverflowError(&m_source, scope);
        return { };
    }
    auto* object = JSC::asObject(value);
    if (auto found = m_clones.find(object); found != m_clones.end())
        return found->value;

    if (object->isCallable()) {
        if (!m_cloneFunctions)
            return throwDataCloneError(scope, "Function object could not be cloned."_s);
        JSC::JSValue exported = exportFunctionHaiku(m_vm, m_target, *object, String { });
        m_clones.add(object, exported);
        return exported;
    }

    if (auto reflector = rewrapReflectorHaiku(m_vm, value, m_target)) {
        if (!m_wrapReflectors)
            return throwDataCloneError(scope, "DOM objects could not be cloned without wrapReflectors."_s);
        RETURN_IF_EXCEPTION(scope, { });
        m_clones.add(object, *reflector);
        return *reflector;
    }

    if (JSC::isJSArray(object)) {
        unsigned length = JSC::asArray(object)->length();
        auto* result = JSC::constructEmptyArray(&m_target, nullptr);
        RETURN_IF_EXCEPTION(scope, { });
        m_clones.add(object, result);
        for (unsigned index = 0; index < length; ++index) {
            bool has = object->hasProperty(&m_source, index);
            RETURN_IF_EXCEPTION(scope, { });
            if (!has)
                continue;
            JSC::JSValue element = object->get(&m_source, index);
            RETURN_IF_EXCEPTION(scope, { });
            JSC::JSValue copy = clone(element);
            RETURN_IF_EXCEPTION(scope, { });
            result->putDirectIndex(&m_target, index, copy);
            RETURN_IF_EXCEPTION(scope, { });
        }
        result->setLength(&m_target, length, true);
        RETURN_IF_EXCEPTION(scope, { });
        return result;
    }

    if (object->inherits<JSC::JSFinalObject>()) {
        auto* result = JSC::constructEmptyObject(&m_target);
        m_clones.add(object, result);
        JSC::PropertyNameArrayBuilder names(m_vm, JSC::PropertyNameMode::Strings, JSC::PrivateSymbolMode::Exclude);
        object->methodTable()->getOwnPropertyNames(object, &m_source, names, JSC::DontEnumPropertiesMode::Exclude);
        RETURN_IF_EXCEPTION(scope, { });
        for (auto& name : names) {
            JSC::JSValue property = object->get(&m_source, name);
            RETURN_IF_EXCEPTION(scope, { });
            JSC::JSValue copy = clone(property);
            RETURN_IF_EXCEPTION(scope, { });
            result->putDirectMayBeIndex(&m_target, name, copy);
            RETURN_IF_EXCEPTION(scope, { });
        }
        return result;
    }

    // Dates, regular expressions, maps, sets, buffers, errors, blobs, files...
    RefPtr serialized = WebCore::SerializedScriptValue::create(m_source, value, WebCore::SerializationForStorage::No, WebCore::SerializationErrorMode::Throwing, WebCore::SerializationContext::CloneAcrossWorlds);
    RETURN_IF_EXCEPTION(scope, { });
    if (!serialized)
        return throwDataCloneError(scope, "The object could not be cloned."_s);
    JSC::JSValue result = serialized->deserialize(m_target, &m_target, WebCore::SerializationErrorMode::Throwing);
    RETURN_IF_EXCEPTION(scope, { });
    m_clones.add(object, result);
    return result;
}

// What the page may see of a value from the extension's world.
static JSC::JSValue errorForTargetHaiku(JSC::VM& vm, JSC::JSGlobalObject& source, WebCore::JSDOMGlobalObject& target, JSC::JSValue error)
{
    if (!error.isObject() || isInWorldHaiku(JSC::asObject(error), target.world()))
        return error;
    String message;
    {
        auto scope = DECLARE_TOP_EXCEPTION_SCOPE(vm);
        JSC::JSValue messageValue = JSC::asObject(error)->get(&source, vm.propertyNames->message);
        if (!scope.exception() && messageValue.isString())
            message = JSC::asString(messageValue)->value(&source).data;
        scope.clearException();
    }
    return JSC::createError(&target, message.isNull() ? "An exception was thrown"_s : message);
}

static JSC::JSValue settlePromiseForTargetHaiku(JSC::VM&, JSC::JSGlobalObject& source, WebCore::JSDOMGlobalObject& target, JSC::JSPromise&);

// A value from the extension's world as the page may have it: values already
// in the page's world as they are, else a clone without functions. Returns
// the exception (page-safe) through exceptionValue instead of throwing.
static JSC::JSValue valueForTargetHaiku(JSC::VM& vm, JSC::JSGlobalObject& source, WebCore::JSDOMGlobalObject& target, JSC::JSValue value, JSC::JSValue& exceptionValue)
{
    if (!value.isObject() || isInWorldHaiku(JSC::asObject(value), target.world()))
        return value;
    if (auto* promise = dynamicDowncast<JSC::JSPromise>(value))
        return settlePromiseForTargetHaiku(vm, source, target, *promise);
    auto scope = DECLARE_TOP_EXCEPTION_SCOPE(vm);
    JSC::JSValue result = CloneIntoHaiku(source, target, false, true).clone(value);
    if (auto* exception = scope.exception()) {
        if (vm.isTerminationException(exception))
            return { };
        scope.clearException();
        exceptionValue = errorForTargetHaiku(vm, source, target, exception->value());
        return { };
    }
    return result;
}

static JSC::JSValue settlePromiseForTargetHaiku(JSC::VM& vm, JSC::JSGlobalObject& source, WebCore::JSDOMGlobalObject& target, JSC::JSPromise& promise)
{
    auto* result = JSC::JSPromise::create(vm, target.promiseStructure());
    auto* sourceGlobal = &source;
    auto* targetGlobal = &target;
    auto* onFulfilled = JSC::JSNativeStdFunction::create(vm, &source, 1, String { }, [result, sourceGlobal, targetGlobal](JSC::JSGlobalObject*, JSC::CallFrame* callFrame) {
        auto& vm = targetGlobal->vm();
        JSC::JSValue exceptionValue;
        JSC::JSValue value = valueForTargetHaiku(vm, *sourceGlobal, *targetGlobal, callFrame->argument(0), exceptionValue);
        if (exceptionValue)
            result->reject(vm, exceptionValue);
        else if (value)
            result->resolve(targetGlobal, vm, value);
        return JSC::JSValue::encode(JSC::jsUndefined());
    }, result, sourceGlobal, targetGlobal);
    auto* onRejected = JSC::JSNativeStdFunction::create(vm, &source, 1, String { }, [result, sourceGlobal, targetGlobal](JSC::JSGlobalObject*, JSC::CallFrame* callFrame) {
        auto& vm = targetGlobal->vm();
        result->reject(vm, errorForTargetHaiku(vm, *sourceGlobal, *targetGlobal, callFrame->argument(0)));
        return JSC::JSValue::encode(JSC::jsUndefined());
    }, result, sourceGlobal, targetGlobal);

    auto scope = DECLARE_TOP_EXCEPTION_SCOPE(vm);
    JSC::JSValue then = promise.get(&source, vm.propertyNames->then);
    if (!scope.exception()) {
        auto callData = JSC::getCallData(then);
        if (callData.type != JSC::CallData::Type::None) {
            JSC::MarkedArgumentBuffer arguments;
            arguments.append(onFulfilled);
            arguments.append(onRejected);
            JSC::call(&source, then, callData, &promise, arguments);
        }
    }
    if (auto* exception = scope.exception()) {
        if (vm.isTerminationException(exception))
            return { };
        scope.clearException();
        result->reject(vm, errorForTargetHaiku(vm, source, target, exception->value()));
    }
    return result;
}

static JSC::EncodedJSValue callExportedFunctionHaiku(JSC::JSGlobalObject* lexicalGlobalObject, JSC::CallFrame* callFrame, JSC::JSObject& function, WebCore::JSDOMGlobalObject& target)
{
    auto& vm = lexicalGlobalObject->vm();
    auto throwScope = DECLARE_THROW_SCOPE(vm);
    auto* source = dynamicDowncast<WebCore::JSDOMGlobalObject>(function.realmMayBeNull());
    if (!source)
        return JSC::throwVMTypeError(lexicalGlobalObject, throwScope, "The exported function is no longer available"_s);

    // DOM objects as the extension's own wrappers; other values as they are.
    auto valueForSource = [&](JSC::JSValue value) {
        auto reflector = rewrapReflectorHaiku(vm, value, *source);
        return reflector ? *reflector : value;
    };
    JSC::MarkedArgumentBuffer arguments;
    for (size_t index = 0; index < callFrame->argumentCount(); ++index)
        arguments.append(valueForSource(callFrame->uncheckedArgument(index)));
    if (arguments.hasOverflowed()) [[unlikely]] {
        JSC::throwOutOfMemoryError(lexicalGlobalObject, throwScope);
        return { };
    }
    JSC::JSValue thisValue = valueForSource(callFrame->thisValue());

    JSC::JSValue exceptionValue;
    JSC::JSValue result;
    {
        auto scope = DECLARE_TOP_EXCEPTION_SCOPE(vm);
        auto callData = JSC::getCallData(&function);
        result = JSC::call(source, &function, callData, thisValue, arguments);
        if (auto* exception = scope.exception()) {
            if (vm.isTerminationException(exception))
                return { };
            scope.clearException();
            exceptionValue = errorForTargetHaiku(vm, *source, target, exception->value());
        }
    }
    if (!exceptionValue) {
        result = valueForTargetHaiku(vm, *source, target, result, exceptionValue);
        if (!result && !exceptionValue)
            return { };
    }
    if (exceptionValue) {
        JSC::throwException(lexicalGlobalObject, throwScope, exceptionValue);
        return { };
    }
    return JSC::JSValue::encode(result);
}

static JSC::JSObject* exportFunctionHaiku(JSC::VM& vm, WebCore::JSDOMGlobalObject& target, JSC::JSObject& function, const String& name)
{
    // The captures keep the function and the page's global alive with the
    // exported function.
    auto* functionPointer = &function;
    auto* targetPointer = &target;
    return JSC::JSNativeStdFunction::create(vm, &target, 0, name, [functionPointer, targetPointer](JSC::JSGlobalObject* lexicalGlobalObject, JSC::CallFrame* callFrame) {
        return callExportedFunctionHaiku(lexicalGlobalObject, callFrame, *functionPointer, *targetPointer);
    }, functionPointer, targetPointer);
}

// Where options.defineAs puts the result: on the page's window or the page's
// wrapper for a node, else on the scope object itself.
static void defineAsHaiku(JSC::JSGlobalObject& source, JSC::JSValue scopeValue, WebCore::JSDOMGlobalObject& target, const String& name, JSC::JSValue value)
{
    auto& vm = source.vm();
    auto scope = DECLARE_THROW_SCOPE(vm);
    JSC::JSObject* holder = nullptr;
    if (WebCore::JSDOMWindow::toWrapped(vm, scopeValue))
        holder = &target;
    else if (auto reflector = rewrapReflectorHaiku(vm, scopeValue, target))
        holder = reflector->getObject();
    else if (scopeValue.isObject())
        holder = JSC::asObject(scopeValue);
    if (!holder) {
        JSC::throwTypeError(&source, scope, "defineAs needs an object to define the property on"_s);
        return;
    }
    JSC::PropertyDescriptor descriptor(value, static_cast<unsigned>(JSC::PropertyAttribute::None));
    holder->methodTable()->defineOwnProperty(holder, &target, JSC::Identifier::fromString(vm, name), descriptor, true);
}

static JSValueRef firefoxContentHelperHaiku(JSContextRef context, JSObjectRef, JSObjectRef, size_t argumentCount, const JSValueRef arguments[], JSValueRef* exception)
{
    auto* globalObject = toJS(context);
    auto& vm = globalObject->vm();
    JSC::JSLockHolder lock(vm);
    auto scope = DECLARE_TOP_EXCEPTION_SCOPE(vm);
    auto argument = [&](size_t index) {
        return index < argumentCount ? toJS(globalObject, arguments[index]) : JSC::jsUndefined();
    };
    auto fail = [&](JSC::JSValue error) -> JSValueRef {
        if (exception)
            *exception = toRef(globalObject, error);
        return JSValueMakeUndefined(context);
    };

    int operation = argument(0).isInt32() ? argument(0).asInt32() : -1;
    // The page-world membrane's primitives (#382): 3, whether a value is the
    // page's; 4, the page's wrapper of a window, node or event; 5, this
    // world's wrapper of the page's window or node.
    if (operation >= 3 && operation <= 5) {
        JSC::JSValue value = argument(1);
        if (!value.isObject())
            return operation == 3 ? JSValueMakeBoolean(context, false) : JSValueMakeUndefined(context);
        if (operation == 3)
            return JSValueMakeBoolean(context, isInWorldHaiku(JSC::asObject(value), WebCore::mainThreadNormalWorldSingleton()));
        auto* ownGlobal = dynamicDowncast<WebCore::JSDOMWindow>(globalObject);
        WebCore::JSDOMGlobalObject* target = ownGlobal;
        if (operation == 4) {
            target = ownGlobal ? pageGlobalObjectHaiku(dynamicDowncast<WebCore::LocalFrame>(ownGlobal->wrapped().frame())) : nullptr;
            if (target) {
                if (RefPtr event = WebCore::JSEvent::toWrapped(vm, value))
                    return toRef(globalObject, WebCore::toJS(target, target, *event));
            }
        }
        if (!target)
            return JSValueMakeUndefined(context);
        auto reflector = rewrapReflectorHaiku(vm, value, *target);
        scope.clearException();
        return reflector ? toRef(globalObject, *reflector) : JSValueMakeUndefined(context);
    }
    static constexpr ASCIILiteral names[] { "cloneInto"_s, "exportFunction"_s, "createObjectIn"_s };
    if (operation < 0 || operation > 2)
        return JSValueMakeUndefined(context);
    JSC::JSValue scopeValue = argument(2);
    auto* target = targetGlobalObjectHaiku(vm, scopeValue);
    if (!target)
        return fail(JSC::createTypeError(globalObject, makeString(names[operation], ": the target scope must be an object"_s)));

    JSC::JSValue options = argument(3);
    if (!options.isUndefinedOrNull() && !options.isObject())
        return fail(JSC::createTypeError(globalObject, makeString(names[operation], ": the options must be an object"_s)));
    auto option = [&](ASCIILiteral name) {
        return options.isObject() ? JSC::asObject(options)->get(globalObject, JSC::Identifier::fromString(vm, name)) : JSC::jsUndefined();
    };

    JSC::JSValue result;
    switch (operation) {
    case 0: {
        bool cloneFunctions = option("cloneFunctions"_s).toBoolean(globalObject);
        bool wrapReflectors = !scope.exception() && option("wrapReflectors"_s).toBoolean(globalObject);
        if (!scope.exception())
            result = CloneIntoHaiku(*globalObject, *target, cloneFunctions, wrapReflectors).clone(argument(1));
        break;
    }
    case 1:
    case 2: {
        JSC::JSValue defineAs = option("defineAs"_s);
        if (scope.exception())
            break;
        if (!defineAs.isUndefined() && !defineAs.isString())
            return fail(JSC::createTypeError(globalObject, makeString(names[operation], ": defineAs must be a string"_s)));
        String name = defineAs.isString() ? JSC::asString(defineAs)->value(globalObject).data : String { };
        if (operation == 1) {
            JSC::JSValue function = argument(1);
            if (!function.isCallable())
                return fail(JSC::createTypeError(globalObject, "exportFunction: the first argument must be a function"_s));
            result = exportFunctionHaiku(vm, *target, *JSC::asObject(function), name.isNull() ? emptyString() : name);
        } else
            result = JSC::constructEmptyObject(target);
        if (!name.isNull() && !scope.exception())
            defineAsHaiku(*globalObject, scopeValue, *target, name, result);
        break;
    }
    }
    if (auto* thrown = scope.exception()) {
        scope.clearException();
        return fail(thrown->value());
    }
    return toRef(globalObject, result);
}

static void installFirefoxContentHelpersHaiku(JSContextRef context, JSObjectRef globalObject)
{
    static bool enabled = [] {
        auto* value = getenv("SUMMIT_FIREFOX_CONTENT_HELPERS");
        return !value || strcmp(value, "0");
    }();
    if (!enabled)
        return;
    JSRetainPtr factorySource = toJSString(
        "(function(helper) {"
        "  'use strict';"
        "  const isObject = v => (typeof v === 'object' && v !== null) || typeof v === 'function';"
        "  const real = new WeakMap(), proxies = new WeakMap(), exported = new WeakMap();"
        "  let pageWindow;"
        "  const wrap = v => {"
        "    if (!isObject(v) || !helper(3, v)) return v;"
        "    let proxy = proxies.get(v);"
        "    if (proxy) return proxy;"
        "    const dummy = typeof v === 'function' ? function () {}.bind() : Array.isArray(v) ? [] : {};"
        "    proxy = new Proxy(dummy, handler(v, dummy));"
        "    proxies.set(v, proxy); real.set(proxy, v);"
        "    return proxy;"
        "  };"
        "  const unwrap = v => {"
        "    if (!isObject(v)) return v;"
        "    const page = real.get(v);"
        "    if (page) return page;"
        "    if (helper(3, v)) return v;"
        "    const reflector = helper(4, v);"
        "    if (reflector !== undefined) return reflector;"
        "    if (typeof v === 'function') {"
        "      let fn = exported.get(v);"
        "      if (!fn) { fn = helper(1, function (...args) { return v.apply(wrap(this), args.map(wrap)); }, pageWindow, undefined); exported.set(v, fn); }"
        "      return fn;"
        "    }"
        "    return helper(0, v, pageWindow, {wrapReflectors: true});"
        "  };"
        "  const guard = run => { try { return run(); } catch (error) { throw wrap(error); } };"
        "  const describe = d => {"
        "    if (!d) return d;"
        "    const out = {configurable: true, enumerable: d.enumerable};"
        "    if ('value' in d) { out.value = wrap(d.value); out.writable = d.writable; } else { out.get = wrap(d.get); out.set = wrap(d.set); }"
        "    return out;"
        "  };"
        "  const handler = (target, dummy) => ({"
        "    get: (_, key) => guard(() => wrap(Reflect.get(target, key))),"
        "    set: (_, key, value) => guard(() => Reflect.set(target, key, unwrap(value))),"
        "    has: (_, key) => guard(() => Reflect.has(target, key)),"
        "    deleteProperty: (_, key) => guard(() => Reflect.deleteProperty(target, key)),"
        "    ownKeys: () => guard(() => { const keys = Reflect.ownKeys(target); if (Array.isArray(dummy) && !keys.includes('length')) keys.push('length'); return keys; }),"
        "    getOwnPropertyDescriptor: (_, key) => guard(() => {"
        "      if (Array.isArray(dummy) && key === 'length') { dummy.length = target.length; return Reflect.getOwnPropertyDescriptor(dummy, 'length'); }"
        "      return describe(Reflect.getOwnPropertyDescriptor(target, key));"
        "    }),"
        "    defineProperty: (_, key, d) => guard(() => {"
        "      const out = {...d};"
        "      for (const name of ['value', 'get', 'set']) if (name in out) out[name] = unwrap(out[name]);"
        "      return Reflect.defineProperty(target, key, out);"
        "    }),"
        "    getPrototypeOf: () => guard(() => wrap(Reflect.getPrototypeOf(target))),"
        "    setPrototypeOf: () => false,"
        "    preventExtensions: () => false,"
        "    apply: (_, self, args) => guard(() => wrap(Reflect.apply(target, unwrap(self), args.map(unwrap)))),"
        "    construct: (_, args) => guard(() => wrap(Reflect.construct(target, args.map(unwrap)))),"
        "  });"
        "  pageWindow = helper(4, globalThis);"
        "  const scope = target => { const page = real.get(target); return page === pageWindow ? globalThis : page || target; };"
        "  const wrappedGetter = { get() { return wrap(helper(4, this)); }, configurable: true, enumerable: false };"
        "  if (typeof Node === 'function') Object.defineProperty(Node.prototype, 'wrappedJSObject', wrappedGetter);"
        "  if (typeof Event === 'function') Object.defineProperty(Event.prototype, 'wrappedJSObject', wrappedGetter);"
        "  function XPCNativeWrapper(value) { const page = real.get(value); if (!page) return value; const own = helper(5, page); return own === undefined ? value : own; }"
        "  XPCNativeWrapper.unwrap = value => { if (real.has(value)) return value; const page = helper(4, value); return page === undefined ? value : wrap(page); };"
        "  return ["
        "    function cloneInto(obj, targetScope, options) { return helper(0, obj, scope(targetScope), options); },"
        "    function exportFunction(func, targetScope, options) { return helper(1, func, scope(targetScope), options); },"
        "    function createObjectIn(targetScope, options) { return helper(2, undefined, scope(targetScope), options); },"
        "    XPCNativeWrapper,"
        "    pageWindow === undefined ? undefined : wrap(pageWindow),"
        "  ];"
        "})"_s);
    if (!factorySource)
        return;
    JSValueRef factory = JSEvaluateScript(context, factorySource.get(), nullptr, nullptr, 1, nullptr);
    if (!factory || !JSValueIsObject(context, factory))
        return;
    JSValueRef helperFunction = JSObjectMakeFunctionWithCallback(context, nullptr, firefoxContentHelperHaiku);
    JSValueRef helpers = JSObjectCallAsFunction(context, const_cast<JSObjectRef>(factory), nullptr, 1, &helperFunction, nullptr);
    if (!helpers || !JSValueIsObject(context, helpers))
        return;
    static constexpr ASCIILiteral names[] { "cloneInto"_s, "exportFunction"_s, "createObjectIn"_s, "XPCNativeWrapper"_s, "wrappedJSObject"_s };
    for (unsigned index = 0; index < std::size(names); ++index) {
        JSValueRef helper = JSObjectGetPropertyAtIndex(context, const_cast<JSObjectRef>(helpers), index, nullptr);
        if (JSRetainPtr name = toJSString(names[index]))
            JSObjectSetProperty(context, globalObject, name.get(), helper, kJSPropertyAttributeDontEnum, nullptr);
    }
    // Firefox's content: the content script's window, whose fetch(),
    // XMLHttpRequest and WebSocket act as the page's.
    if (JSRetainPtr name = toJSString("content"_s))
        JSObjectSetProperty(context, globalObject, name.get(), globalObject, kJSPropertyAttributeDontEnum, nullptr);
}

#endif

#if USE(SUMMIT_EXTENSIONS)
// A userScripts USER_SCRIPT world (#381): no extension APIs. With messaging,
// chrome.runtime and browser.runtime offer id, sendMessage() and connect(),
// bound to a content-script namespace the scripts cannot reach; their
// messages go to runtime.onUserScriptMessage and onUserScriptConnect. A csp
// without 'unsafe-eval' turns eval off.
static void installUserScriptWorldHaiku(RefPtr<WebExtensionContextProxy> extension, const WebExtensionUserScriptWorldName& name, WebFrame& frame, DOMWrapperWorld& world)
{
    auto context = frame.jsContextForWorld(world);
    if (!context)
        return;
    auto* domGlobalObject = dynamicDowncast<JSDOMGlobalObject>(toJS(context));
    if (!name.evalAllowed && domGlobalObject)
        domGlobalObject->setEvalEnabled(false, "Refused to evaluate a string as JavaScript because 'unsafe-eval' is not an allowed source of script in the user script world's Content Security Policy."_s);
    if (!name.messaging || !extension)
        return;

    auto globalObject = JSContextGetGlobalObject(context);
    JSRetainPtr browserString = toJSString("browser"_s);
    SUPPRESS_UNCOUNTED_ARG auto existing = JSObjectGetProperty(context, globalObject, browserString.get(), nullptr);
    if (existing && JSValueIsObject(context, existing))
        return;

    JSValueRef hidden = toJS(context, WebExtensionAPINamespace::create(WebExtensionContentWorldType::ContentScript, *extension).ptr());
    JSRetainPtr source = toJSString("(function (ns) { 'use strict'; const r = ns.runtime;"
        " const runtime = Object.freeze({ id: r.id, sendMessage: r.sendMessage.bind(r), connect: r.connect.bind(r) });"
        " return Object.freeze({ runtime }); })"_s);
    JSValueRef exception = nullptr;
    JSValueRef factory = JSEvaluateScript(context, source.get(), nullptr, nullptr, 0, &exception);
    JSObjectRef factoryObject = factory && !exception ? JSValueToObject(context, factory, nullptr) : nullptr;
    if (!factoryObject || !JSObjectIsFunction(context, factoryObject))
        return;
    JSValueRef namespaceObject = JSObjectCallAsFunction(context, factoryObject, nullptr, 1, &hidden, &exception);
    if (!namespaceObject || exception)
        return;
    SUPPRESS_UNCOUNTED_ARG JSObjectSetProperty(context, globalObject, browserString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);
    if (JSRetainPtr chromeString = toJSString("chrome"_s)) {
        SUPPRESS_UNCOUNTED_ARG JSObjectSetProperty(context, globalObject, chromeString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);
    }
}
#endif

void WebExtensionControllerProxy::globalObjectIsAvailableForFrame(WebPage& page, WebFrame& frame, DOMWrapperWorld& world)
{
    RefPtr extension = extensionContext(frame, world);
    bool isMainWorld = world.isNormal();

#if USE(SUMMIT_EXTENSIONS)
    // A sandboxed extension page (sandbox.pages, #379) has a unique origin
    // and no extension APIs.
    if (extension && isMainWorld) {
        RefPtr coreFrame = frame.coreLocalFrame();
        RefPtr document = coreFrame ? coreFrame->document() : nullptr;
        if (!document || document->securityOrigin().isOpaque())
            return;
    }
#endif

    if (!extension && isMainWorld) {
        addBindingsToWebPageFrameIfNecessary(frame, world);
        return;
    }

#if USE(SUMMIT_EXTENSIONS)
    if (!extension) {
        if (auto name = parseWebExtensionUserScriptWorldName(world.name()))
            installUserScriptWorldHaiku(extensionContext(name->uniqueIdentifier), *name, frame, world);
        return;
    }
#endif

    if (!extension)
        return;

    auto context = frame.jsContextForWorld(world);
    auto globalObject = JSContextGetGlobalObject(context);

    auto browserString = toJSString("browser"_s);
    if (!browserString)
        return;

    auto namespaceObject = JSObjectGetProperty(context, globalObject, browserString.get(), nullptr);
    if (namespaceObject && JSValueIsObject(context, namespaceObject))
        return;

    extension->addFrameWithExtensionContent(frame);

    if (!isMainWorld)
        extension->setContentScriptWorld(world);
    else if (RefPtr coreFrame = frame.coreLocalFrame()) {
        if (RefPtr documentLoader = coreFrame->loader().loaderForWebsitePolicies())
            documentLoader->setAllowsJSHandleCreationInPageWorld(true);
    }

    auto contentWorldType = isMainWorld ? WebExtensionContentWorldType::Main : WebExtensionContentWorldType::ContentScript;

#if ENABLE(INSPECTOR_EXTENSIONS)
    if (page.isInspectorPage() || extension->isInspectorBackgroundPage(page)) {
        // Inspector pages have a limited set of APIs (like content scripts).
        contentWorldType = WebExtensionContentWorldType::Inspector;
    }
#endif

    namespaceObject = toJS(context, WebExtensionAPINamespace::create(contentWorldType, *extension).ptr());

    JSObjectSetProperty(context, globalObject, browserString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);

    if (auto chromeString = toJSString("chrome"_s))
        JSObjectSetProperty(context, globalObject, chromeString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);

#if USE(SUMMIT_EXTENSIONS)
    // Firefox's content-script globals, for packages that are not Chrome's
    // (#382): Chrome builds test for them to tell the browsers apart.
    if (contentWorldType == WebExtensionContentWorldType::ContentScript && webExtensionPackageFamily(extension->uniqueIdentifier(), extension->manifest().get()) != WebExtensionPackageFamily::Chrome) {
        installFirefoxContentHelpersHaiku(context, globalObject);
    }
#endif

    if (auto* domGlobalObject = dynamicDowncast<JSDOMGlobalObject>(toJS(context))) {
        domGlobalObject->addScriptErrorCallback([extension = Ref { *extension }, contentWorldType](const String& message, const String& sourceURL, unsigned lineNumber, unsigned columnNumber) {
            extension->didEncounterScriptError(message, sourceURL, lineNumber, columnNumber, contentWorldType);
        });
    }
}

void WebExtensionControllerProxy::serviceWorkerGlobalObjectIsAvailableForFrame(WebPage& page, WebFrame& frame, DOMWrapperWorld& world)
{
    RELEASE_ASSERT(world.isNormal());

    RefPtr extension = extensionContext(frame, world);
    if (!extension)
        return;

    auto context = frame.jsContextForServiceWorkerWorld(world);
    auto globalObject = JSContextGetGlobalObject(context);

    auto browserString = toJSString("browser"_s);
    if (!browserString)
        return;

    auto namespaceObject = JSObjectGetProperty(context, globalObject, browserString.get(), nullptr);
    if (namespaceObject && JSValueIsObject(context, namespaceObject))
        return;

    extension->addFrameWithExtensionContent(frame);

    namespaceObject = toJS(context, WebExtensionAPINamespace::create(WebExtensionContentWorldType::Main, *extension).ptr());

    JSObjectSetProperty(context, globalObject, browserString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);
    if (auto chromeString = toJSString("chrome"_s))
        JSObjectSetProperty(context, globalObject, chromeString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);

    if (auto* domGlobalObject = dynamicDowncast<JSDOMGlobalObject>(toJS(context))) {
        domGlobalObject->addScriptErrorCallback([extension = Ref { *extension }](const String& message, const String& sourceURL, unsigned lineNumber, unsigned columnNumber) {
            extension->didEncounterScriptError(message, sourceURL, lineNumber, columnNumber, WebExtensionContentWorldType::Main);
        });
    }
}

#if USE(SUMMIT_EXTENSIONS)
// Whether a loaded extension's externally_connectable.matches covers the page.
static bool isExternallyConnectableHaiku(const WebExtensionControllerProxy::WebExtensionContextProxySet& contexts, const URL& url)
{
    if (!url.protocolIsInHTTPFamily())
        return false;
    for (Ref context : contexts) {
        RefPtr manifest = context->manifest();
        RefPtr connectable = manifest ? manifest->getObject("externally_connectable"_s) : nullptr;
        RefPtr matches = connectable ? connectable->getArray("matches"_s) : nullptr;
        if (!matches)
            continue;
        for (Ref match : *matches) {
            RefPtr pattern = WebExtensionMatchPattern::getOrCreate(match->asString());
            if (pattern && pattern->matchesURL(url))
                return true;
        }
    }
    return false;
}
#endif

void WebExtensionControllerProxy::addBindingsToWebPageFrameIfNecessary(WebFrame& frame, DOMWrapperWorld& world)
{
    auto context = frame.jsContextForWorld(world);
    auto globalObject = JSContextGetGlobalObject(context);

    auto browserString = toJSString("browser"_s);
    if (!browserString)
        return;

    auto namespaceObject = JSObjectGetProperty(context, globalObject, browserString.get(), nullptr);
    bool browserAlreadySet = namespaceObject && JSValueIsObject(context, namespaceObject);

    auto* domGlobalObject = dynamicDowncast<JSDOMGlobalObject>(toJS(context));
    bool callbacksAlreadyRegistered = !domGlobalObject || domGlobalObject->hasScriptErrorCallbacks();

    // If both browser and callbacks are already set up, nothing to do.
    if (browserAlreadySet && callbacksAlreadyRegistered)
        return;

    if (!browserAlreadySet) {
        namespaceObject = toJS(context, WebExtensionAPIWebPageNamespace::create(WebExtensionContentWorldType::WebPage).ptr());

        JSObjectSetProperty(context, globalObject, browserString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);

#if USE(SUMMIT_EXTENSIONS)
        // A Chrome extension's own site messages it with chrome.runtime.sendMessage(id, ...)
        // (claude.ai hands Claude in Chrome its sign-in this way). A page a loaded
        // extension lists in externally_connectable gets chrome as well, as in
        // Chrome; elsewhere Summit keeps Safari's browser only, since sites take
        // window.chrome for Chrome itself.
        JSRetainPtr chromeString = toJSString("chrome"_s);
        SUPPRESS_UNCOUNTED_ARG auto existingChrome = chromeString ? JSObjectGetProperty(context, globalObject, chromeString.get(), nullptr) : nullptr;
        if (chromeString && (!existingChrome || JSValueIsUndefined(context, existingChrome)) && isExternallyConnectableHaiku(m_extensionContexts, frame.url())) {
            // This is a safer cpp false positive (rdar://163760990).
            SUPPRESS_UNCOUNTED_ARG JSObjectSetProperty(context, globalObject, chromeString.get(), namespaceObject, kJSPropertyAttributeNone, nullptr);
        }
#endif
    }

    // For each loaded extension, install a callback that fires only when an error's sourceURL
    // originates from that extension (main-world content script case). Guard against registering
    // duplicate callbacks: if no callbacks are registered yet (e.g. extension contexts were not
    // yet loaded when the global object was first created), register them now.
    if (domGlobalObject && !domGlobalObject->hasScriptErrorCallbacks()) {
        for (Ref extensionContext : m_extensionContexts) {
            domGlobalObject->addScriptErrorCallback([extensionContext = extensionContext.copyRef()](const String& message, const String& sourceURL, unsigned lineNumber, unsigned columnNumber) {
                if (!extensionContext->isURLForThisExtension(URL(URL(), sourceURL)))
                    return;

                extensionContext->didEncounterScriptError(message, sourceURL, lineNumber, columnNumber, WebExtensionContentWorldType::Main);
            });
        }
    }
}

void WebExtensionControllerProxy::addFrameWithTestListeners(WebFrame& frame)
{
    m_framesWithTestListeners.add(frame);
}

void WebExtensionControllerProxy::addTestListenersToContext(WebExtensionContextProxy& context)
{
    if (!m_testingMode)
        return;

    m_framesWithTestListeners.forEach([&](auto& frame) {
        auto jsContext = frame.jsContextForWorld(WebExtensionContextProxy::mainWorldSingleton());
        auto globalObject = JSContextGetGlobalObject(jsContext);

        auto browserObject = JSObjectGetProperty(jsContext, globalObject, toJSString("browser"_s).get(), nullptr);
        if (!browserObject || !JSValueIsObject(jsContext, browserObject))
            return;

        RefPtr namespaceObject = toWebExtensionAPIWebPageNamespace(jsContext, browserObject);
        if (!namespaceObject)
            return;

        context.addFrameWithExtensionContent(frame);

        Ref testObject = namespaceObject->test();
        protect(testObject->onMessage())->addListenersToContext(context);
        protect(testObject->onTestStarted())->addListenersToContext(context);
        protect(testObject->onTestFinished())->addListenersToContext(context);
    });
}

static WebExtensionFrameParameters toFrameParameters(WebFrame& frame, const URL& url, bool includeDocumentIdentifier = true)
{
    auto parentFrameIdentifier = WebExtensionFrameConstants::NoneIdentifier;
    RefPtr parentFrame = frame.parentFrame();
    if (parentFrame)
        parentFrameIdentifier = toWebExtensionFrameIdentifier(*parentFrame);

    WebExtensionFrameParameters parameters {
        .url = url,
        .parentFrameIdentifier = parentFrameIdentifier,
        .frameIdentifier = toWebExtensionFrameIdentifier(frame),
        .documentIdentifier = includeDocumentIdentifier ? toDocumentIdentifier(frame) : std::nullopt
    };
#if USE(SUMMIT_EXTENSIONS)
    // #375: Chrome's parentDocumentId and processId.
    if (parentFrame)
        parameters.parentDocumentIdentifier = toDocumentIdentifier(*parentFrame);
    parameters.processIdentifier = static_cast<int64_t>(getCurrentProcessID());
#endif
    return parameters;
}

#if USE(SUMMIT_EXTENSIONS)
// webNavigation's transitionType and transitionQualifiers for a committed
// load (#375), from what the frame loader knows about it: Chrome's names.
static void addTransitionHaiku(WebExtensionFrameParameters& parameters, WebFrame& frame)
{
    RefPtr localFrame = frame.coreLocalFrame();
    RefPtr loader = localFrame ? localFrame->loader().documentLoader() : nullptr;
    if (!loader) {
        parameters.transitionType = frame.isMainFrame() ? "link"_s : "auto_subframe"_s;
        return;
    }
    auto loadType = localFrame->loader().loadType();
    auto& action = loader->triggeringAction();
    bool backForward = isBackForwardLoadType(loadType);
    bool reload = loadType == FrameLoadType::Reload || loadType == FrameLoadType::ReloadFromOrigin || loadType == FrameLoadType::ReloadExpiredOnly;

    // A subframe's first load also has a locked back/forward list: that alone
    // is no client redirect there.
    if (loader->isClientRedirect() || !loader->clientRedirectSourceForHistory().isNull() || (frame.isMainFrame() && loadType == FrameLoadType::RedirectWithLockedBackForwardList))
        parameters.transitionQualifiers.append("client_redirect"_s);
    if (!loader->serverRedirectSourceForHistory().isNull())
        parameters.transitionQualifiers.append("server_redirect"_s);
    if (backForward)
        parameters.transitionQualifiers.append("forward_back"_s);

    if (!frame.isMainFrame()) {
        // A subframe's own load is auto_subframe; a navigation the user
        // started in it (a history entry of its own) is manual_subframe.
        bool userStarted = action.processingUserGesture() && (action.type() == NavigationType::LinkClicked || action.type() == NavigationType::FormSubmitted);
        parameters.transitionType = userStarted && loadType == FrameLoadType::Standard ? "manual_subframe"_s : "auto_subframe"_s;
        return;
    }
    if (reload)
        parameters.transitionType = "reload"_s;
    else if (action.type() == NavigationType::FormSubmitted || action.type() == NavigationType::FormResubmitted)
        parameters.transitionType = "form_submit"_s;
    else if (!backForward && action.type() == NavigationType::Other && loader->isRequestFromClientOrUserInput())
        // The browser's own loads (address bar, bookmarks, new tabs): Chrome's
        // typed. Which of them it was is not known here, so no from_address_bar.
        parameters.transitionType = "typed"_s;
    else
        parameters.transitionType = "link"_s;
}

// Chrome's net::ERR_* name for a failed load (#375); the extension's process
// turns it into Firefox's form for Firefox packages.
static String webNavigationErrorNameHaiku(const ResourceError& error)
{
    if (error.isNull())
        return "net::ERR_FAILED"_s;
    auto& domain = error.domain();
    int code = error.errorCode();
    if (domain == API::Error::webKitPolicyErrorDomain()) {
        switch (code) {
        case API::Error::Policy::FrameLoadBlockedByContentBlocker:
        case API::Error::Policy::FrameLoadBlockedByContentFilter:
        case API::Error::Policy::FrameLoadBlockedByRestrictions:
            return "net::ERR_BLOCKED_BY_CLIENT"_s;
        case API::Error::Policy::CannotUseRestrictedPort:
            return "net::ERR_UNSAFE_PORT"_s;
        case API::Error::Policy::CannotShowURL:
            return "net::ERR_UNKNOWN_URL_SCHEME"_s;
        default:
            return "net::ERR_ABORTED"_s;
        }
    }
    if (error.isCancellation())
        return "net::ERR_ABORTED"_s;
    if (error.isTimeout())
        return "net::ERR_TIMED_OUT"_s;
    if (domain == API::Error::webKitNetworkErrorDomain()) {
        switch (code) {
        case API::Error::Network::Cancelled:
            return "net::ERR_ABORTED"_s;
        case API::Error::Network::FileDoesNotExist:
            return "net::ERR_FILE_NOT_FOUND"_s;
        case API::Error::Network::HTTPSUpgradeRedirectLoop:
            return "net::ERR_TOO_MANY_REDIRECTS"_s;
        default:
            break;
        }
    }
    // libcurl (air/OS): CURLcode values.
    if (domain == "CurlErrorDomain"_s) {
        switch (code) {
        case 1: return "net::ERR_UNKNOWN_URL_SCHEME"_s; // CURLE_UNSUPPORTED_PROTOCOL
        case 3: return "net::ERR_INVALID_URL"_s; // CURLE_URL_MALFORMAT
        case 5: return "net::ERR_PROXY_CONNECTION_FAILED"_s; // CURLE_COULDNT_RESOLVE_PROXY
        case 6: return "net::ERR_NAME_NOT_RESOLVED"_s; // CURLE_COULDNT_RESOLVE_HOST
        case 7: return "net::ERR_CONNECTION_REFUSED"_s; // CURLE_COULDNT_CONNECT
        case 16: return "net::ERR_HTTP2_PROTOCOL_ERROR"_s; // CURLE_HTTP2
        case 18: return "net::ERR_CONTENT_LENGTH_MISMATCH"_s; // CURLE_PARTIAL_FILE
        case 28: return "net::ERR_TIMED_OUT"_s; // CURLE_OPERATION_TIMEDOUT
        case 35: return "net::ERR_SSL_PROTOCOL_ERROR"_s; // CURLE_SSL_CONNECT_ERROR
        case 37: return "net::ERR_FILE_NOT_FOUND"_s; // CURLE_FILE_COULDNT_READ_FILE
        case 47: return "net::ERR_TOO_MANY_REDIRECTS"_s; // CURLE_TOO_MANY_REDIRECTS
        case 52: return "net::ERR_EMPTY_RESPONSE"_s; // CURLE_GOT_NOTHING
        case 55: return "net::ERR_CONNECTION_RESET"_s; // CURLE_SEND_ERROR
        case 56: return "net::ERR_CONNECTION_RESET"_s; // CURLE_RECV_ERROR
        case 58: return "net::ERR_BAD_SSL_CLIENT_AUTH_CERT"_s; // CURLE_SSL_CERTPROBLEM
        case 60: return "net::ERR_CERT_AUTHORITY_INVALID"_s; // CURLE_PEER_FAILED_VERIFICATION
        case 61: return "net::ERR_CONTENT_DECODING_FAILED"_s; // CURLE_BAD_CONTENT_ENCODING
        case 92: return "net::ERR_HTTP2_PROTOCOL_ERROR"_s; // CURLE_HTTP2_STREAM
        case 95: return "net::ERR_QUIC_PROTOCOL_ERROR"_s; // CURLE_HTTP3
        default: break;
        }
    }
    // libsoup (WPE): GLib error domains.
    if (domain == "g-resolver-error-quark"_s)
        return "net::ERR_NAME_NOT_RESOLVED"_s;
    if (domain == "g-tls-error-quark"_s)
        return "net::ERR_SSL_PROTOCOL_ERROR"_s;
    if (domain == "g-io-error-quark"_s) {
        switch (code) {
        case 24: return "net::ERR_TIMED_OUT"_s; // G_IO_ERROR_TIMED_OUT
        case 28: return "net::ERR_NAME_NOT_RESOLVED"_s; // G_IO_ERROR_HOST_NOT_FOUND
        case 37: return "net::ERR_ADDRESS_UNREACHABLE"_s; // G_IO_ERROR_HOST_UNREACHABLE
        case 38: return "net::ERR_INTERNET_DISCONNECTED"_s; // G_IO_ERROR_NETWORK_UNREACHABLE
        case 39: return "net::ERR_CONNECTION_REFUSED"_s; // G_IO_ERROR_CONNECTION_REFUSED
        case 40: return "net::ERR_PROXY_CONNECTION_FAILED"_s; // G_IO_ERROR_PROXY_FAILED
        case 44: return "net::ERR_CONNECTION_CLOSED"_s; // G_IO_ERROR_CONNECTION_CLOSED
        default: break;
        }
    }
    return "net::ERR_FAILED"_s;
}
#endif

void WebExtensionControllerProxy::didStartProvisionalLoadForFrame(WebPage& page, WebFrame& frame, const URL& url)
{
    if (!hasLoadedContexts())
        return;

    WebProcess::singleton().send(Messages::WebExtensionController::DidStartProvisionalLoadForFrame(page.webPageProxyIdentifier(), toFrameParameters(frame, url, false), WallTime::now()), identifier());
}

void WebExtensionControllerProxy::didCommitLoadForFrame(WebPage& page, WebFrame& frame, const URL& url)
{
    if (!hasLoadedContexts())
        return;

    auto parameters = toFrameParameters(frame, url);
#if USE(SUMMIT_EXTENSIONS)
    addTransitionHaiku(parameters, frame);
#endif
    WebProcess::singleton().send(Messages::WebExtensionController::DidCommitLoadForFrame(page.webPageProxyIdentifier(), parameters, WallTime::now()), identifier());
}

void WebExtensionControllerProxy::didFinishLoadForFrame(WebPage& page, WebFrame& frame, const URL& url)
{
    if (!hasLoadedContexts())
        return;

    WebProcess::singleton().send(Messages::WebExtensionController::DidFinishLoadForFrame(page.webPageProxyIdentifier(), toFrameParameters(frame, url), WallTime::now()), identifier());
}

#if USE(SUMMIT_EXTENSIONS)
void WebExtensionControllerProxy::didFailLoadForFrame(WebPage& page, WebFrame& frame, const URL& url, const ResourceError& error)
{
    if (!hasLoadedContexts())
        return;

    auto parameters = toFrameParameters(frame, url);
    parameters.error = webNavigationErrorNameHaiku(error);
    WebProcess::singleton().send(Messages::WebExtensionController::DidFailLoadForFrame(page.webPageProxyIdentifier(), parameters, WallTime::now()), identifier());
}

void WebExtensionControllerProxy::didFinishDocumentLoadForFrameHaiku(WebPage& page, WebFrame& frame, const URL& url)
{
    if (!hasLoadedContexts())
        return;

    // Sent on the connection that carried this document's commit, so the
    // UI process sees onCommitted first.
    WebProcess::singleton().send(Messages::WebExtensionController::DidFinishDocumentLoadForFrameHaiku(page.webPageProxyIdentifier(), toFrameParameters(frame, url), WallTime::now()), identifier());
}
#else
void WebExtensionControllerProxy::didFailLoadForFrame(WebPage& page, WebFrame& frame, const URL& url)
{
    if (!hasLoadedContexts())
        return;

    WebProcess::singleton().send(Messages::WebExtensionController::DidFailLoadForFrame(page.webPageProxyIdentifier(), toFrameParameters(frame, url), WallTime::now()), identifier());
}
#endif

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
