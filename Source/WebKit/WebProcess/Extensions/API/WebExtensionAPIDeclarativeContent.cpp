/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDeclarativeContent.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <JavaScriptCore/JSObjectRef.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

WebExtensionAPIDeclarativeContentEvent& WebExtensionAPIDeclarativeContent::onPageChanged()
{
    if (!m_onPageChanged)
        m_onPageChanged = WebExtensionAPIDeclarativeContentEvent::create(*this);
    return *m_onPageChanged;
}

// Chrome's constructors make plain objects with the argument's properties and
// an instanceType naming the type, which addRules reads. Native constructors:
// extension pages' CSP forbids compiling one from source (no unsafe-eval).
static constexpr std::array declarativeContentTypes { "PageStateMatcher"_s, "ShowAction"_s, "ShowPageAction"_s, "SetIcon"_s, "RequestContentScript"_s };

template<size_t index>
static JSObjectRef constructDeclarativeContentObject(JSContextRef context, JSObjectRef, size_t argumentCount, const JSValueRef arguments[], JSValueRef* exception)
{
    auto name = declarativeContentTypes[index];
    JSObjectRef object = JSObjectMake(context, nullptr, nullptr);
    JSValueRef argument = argumentCount ? arguments[0] : nullptr;
    if (argument && !JSValueIsUndefined(context, argument) && !JSValueIsNull(context, argument)) {
        if (!JSValueIsObject(context, argument)) {
            if (exception)
                *exception = toJSError(context, makeString(name, ": the argument must be an object"_s));
            return nullptr;
        }
        JSObjectRef source = JSValueToObject(context, argument, nullptr);
        JSPropertyNameArrayRef names = JSObjectCopyPropertyNames(context, source);
        for (size_t i = 0, count = JSPropertyNameArrayGetCount(names); i < count; ++i) {
            JSStringRef property = JSPropertyNameArrayGetNameAtIndex(names, i);
            JSObjectSetProperty(context, object, property, JSObjectGetProperty(context, source, property, nullptr), kJSPropertyAttributeNone, nullptr);
        }
        JSPropertyNameArrayRelease(names);
    }
    JSObjectSetProperty(context, object, toJSString("instanceType"_s).get(), toJSValueRef(context, makeString("declarativeContent."_s, name)), kJSPropertyAttributeNone, nullptr);
    return object;
}

template<size_t index>
static JSValueRef makeConstructor(JSContextRef context)
{
    return JSObjectMakeConstructor(context, nullptr, constructDeclarativeContentObject<index>);
}

JSValueRef WebExtensionAPIDeclarativeContent::pageStateMatcher(JSContextRef context) { return makeConstructor<0>(context); }
JSValueRef WebExtensionAPIDeclarativeContent::showAction(JSContextRef context) { return makeConstructor<1>(context); }
JSValueRef WebExtensionAPIDeclarativeContent::showPageAction(JSContextRef context) { return makeConstructor<2>(context); }
JSValueRef WebExtensionAPIDeclarativeContent::setIcon(JSContextRef context) { return makeConstructor<3>(context); }
JSValueRef WebExtensionAPIDeclarativeContent::requestContentScript(JSContextRef context) { return makeConstructor<4>(context); }

static RefPtr<JSON::Object> instanceTypeEnum(ASCIILiteral key, ASCIILiteral value)
{
    Ref object = JSON::Object::create();
    object->setString(key, value);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPIDeclarativeContent::pageStateMatcherInstanceType() { return instanceTypeEnum("DECLARATIVE_CONTENT_PAGE_STATE_MATCHER"_s, "declarativeContent.PageStateMatcher"_s); }
RefPtr<JSON::Object> WebExtensionAPIDeclarativeContent::showActionInstanceType() { return instanceTypeEnum("DECLARATIVE_CONTENT_SHOW_ACTION"_s, "declarativeContent.ShowAction"_s); }
RefPtr<JSON::Object> WebExtensionAPIDeclarativeContent::showPageActionInstanceType() { return instanceTypeEnum("DECLARATIVE_CONTENT_SHOW_PAGE_ACTION"_s, "declarativeContent.ShowPageAction"_s); }
RefPtr<JSON::Object> WebExtensionAPIDeclarativeContent::setIconInstanceType() { return instanceTypeEnum("DECLARATIVE_CONTENT_SET_ICON"_s, "declarativeContent.SetIcon"_s); }
RefPtr<JSON::Object> WebExtensionAPIDeclarativeContent::requestContentScriptInstanceType() { return instanceTypeEnum("DECLARATIVE_CONTENT_REQUEST_CONTENT_SCRIPT"_s, "declarativeContent.RequestContentScript"_s); }

static JSValueRef propertyOf(JSContextRef context, JSValueRef object, const String& name)
{
    if (!JSValueIsObject(context, object))
        return nullptr;
    JSValueRef value = JSObjectGetProperty(context, JSValueToObject(context, object, nullptr), toJSString(name).get(), nullptr);
    return value && !JSValueIsUndefined(context, value) ? value : nullptr;
}

// A condition or action as JSON, SetIcon's ImageData as data URLs.
static RefPtr<JSON::Object> ruleItem(JSContextRef context, JSValueRef value, bool condition, size_t ruleIndex, String& exception)
{
    auto key = makeString("rules["_s, ruleIndex, "]."_s, condition ? "conditions"_s : "actions"_s);
    // Instances of the constructors above have their own prototype, so isDictionary() would refuse them.
    if (!value || !JSValueIsObject(context, value) || JSValueIsArray(context, value)) {
        exception = toErrorString(nullString(), key, "each entry must be an object made with a declarativeContent constructor"_s);
        return nullptr;
    }
    JSValueRef instanceType = propertyOf(context, value, "instanceType"_s);
    auto type = instanceType ? toString(context, instanceType) : String();
    bool known = condition ? type == "declarativeContent.PageStateMatcher"_s
        : (type == "declarativeContent.ShowAction"_s || type == "declarativeContent.ShowPageAction"_s
            || type == "declarativeContent.SetIcon"_s || type == "declarativeContent.RequestContentScript"_s);
    if (!known) {
        exception = toErrorString(nullString(), key, makeString("the instanceType '"_s, type, "' is not one of "_s, condition ? "a condition"_s : "an action"_s));
        return nullptr;
    }
    if (type == "declarativeContent.SetIcon"_s) {
        Ref result = JSON::Object::create();
        result->setString("instanceType"_s, type);
        JSValueRef imageData = propertyOf(context, value, "imageData"_s);
        if (!imageData) {
            exception = toErrorString(nullString(), key, "SetIcon needs imageData"_s);
            return nullptr;
        }
        auto icons = webExtensionActionImageDataIconsHaiku(context, imageData);
        if (!icons) {
            exception = toErrorString(nullString(), makeString(key, ".imageData"_s), icons.error());
            return nullptr;
        }
        result->setObject("imageData"_s, WTF::move(*icons));
        return result;
    }
    // Through JSON text, which takes the instance's own fields whatever its prototype.
    RefPtr<JSON::Object> object;
    if (auto text = serializeJSObject(context, value, nullptr); !text.isNull()) {
        if (RefPtr json = JSON::Value::parseJSON(text))
            object = json->asObject();
    }
    if (!object)
        exception = toErrorString(nullString(), key, "it could not be read"_s);
    return object;
}

void WebExtensionAPIDeclarativeContentEvent::addRules(JSContextRef context, JSValueRef rules, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!rules || !JSValueIsArray(context, rules)) {
        exception = toErrorString(nullString(), "rules"_s, "an array is expected"_s);
        return;
    }
    Ref list = JSON::Array::create();
    auto entries = toVector<Protected<JSValueRef>>(context, rules);
    for (size_t index = 0; index < entries.size(); ++index) {
        JSValueRef rule = entries[index].get();
        auto key = makeString("rules["_s, index, ']');
        if (!isDictionary(context, rule)) {
            exception = toErrorString(nullString(), key, "an object is expected"_s);
            return;
        }
        Ref entry = JSON::Object::create();
        if (JSValueRef identifier = propertyOf(context, rule, "id"_s)) {
            if (!JSValueIsString(context, identifier)) {
                exception = toErrorString(nullString(), makeString(key, ".id"_s), "a string is expected"_s);
                return;
            }
            entry->setString("id"_s, toString(context, identifier));
        }
        if (JSValueRef priority = propertyOf(context, rule, "priority"_s)) {
            if (!JSValueIsNumber(context, priority)) {
                exception = toErrorString(nullString(), makeString(key, ".priority"_s), "a number is expected"_s);
                return;
            }
            entry->setDouble("priority"_s, JSValueToNumber(context, priority, nullptr));
        }
        if (JSValueRef tags = propertyOf(context, rule, "tags"_s)) {
            RefPtr json = fromJSValue(context, tags);
            if (!json || !json->asArray()) {
                exception = toErrorString(nullString(), makeString(key, ".tags"_s), "an array of strings is expected"_s);
                return;
            }
            entry->setArray("tags"_s, json->asArray().releaseNonNull());
        }
        for (bool condition : { true, false }) {
            auto name = condition ? "conditions"_s : "actions"_s;
            JSValueRef items = propertyOf(context, rule, name);
            if (!items || !JSValueIsArray(context, items)) {
                exception = toErrorString(nullString(), makeString(key, '.', name), "an array is expected"_s);
                return;
            }
            Ref array = JSON::Array::create();
            for (auto& item : toVector<Protected<JSValueRef>>(context, items)) {
                RefPtr object = ruleItem(context, item.get(), condition, index, exception);
                if (!object)
                    return;
                array->pushObject(object.releaseNonNull());
            }
            entry->setArray(name, WTF::move(array));
        }
        list->pushObject(WTF::move(entry));
    }
    Ref arguments = JSON::Object::create();
    arguments->setArray("rules"_s, WTF::move(list));
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "declarativeContent.addRules"_s, WTF::move(arguments), WTF::move(callback));
}

RefPtr<JSON::Array> WebExtensionAPIDeclarativeContentEvent::identifiers(JSContextRef context, JSValueRef value, String& exception)
{
    if (!value || JSValueIsUndefined(context, value) || JSValueIsNull(context, value))
        return nullptr;
    RefPtr json = JSValueIsArray(context, value) ? fromJSValue(context, value) : nullptr;
    RefPtr array = json ? json->asArray() : nullptr;
    if (array) {
        for (auto& entry : *array) {
            if (entry->type() != JSON::Value::Type::String)
                array = nullptr;
            if (!array)
                break;
        }
    }
    if (!array)
        exception = toErrorString(nullString(), "ruleIdentifiers"_s, "an array of strings is expected"_s);
    return array;
}

void WebExtensionAPIDeclarativeContentEvent::removeRules(JSContextRef context, JSValueRef ruleIdentifiers, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    Ref arguments = JSON::Object::create();
    if (RefPtr list = identifiers(context, ruleIdentifiers, exception))
        arguments->setArray("ids"_s, list.releaseNonNull());
    if (!exception.isNull())
        return;
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "declarativeContent.removeRules"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIDeclarativeContentEvent::getRules(JSContextRef context, JSValueRef ruleIdentifiers, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    Ref arguments = JSON::Object::create();
    if (RefPtr list = identifiers(context, ruleIdentifiers, exception))
        arguments->setArray("ids"_s, list.releaseNonNull());
    if (!exception.isNull())
        return;
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "declarativeContent.getRules"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIDeclarativeContentEvent::addListener(JSContextRef, JSValueRef, String& exception)
{
    // Chrome's message for declarative events (EventImpl::addListener).
    exception = "This event does not support listeners."_s;
}

void WebExtensionAPIDeclarativeContentEvent::removeListener(JSContextRef, JSValueRef)
{
}

bool WebExtensionAPIDeclarativeContentEvent::hasListener(JSContextRef, JSValueRef)
{
    return false;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
