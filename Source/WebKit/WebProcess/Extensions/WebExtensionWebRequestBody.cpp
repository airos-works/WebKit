/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionWebRequestBody.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionString.h"
#include <JavaScriptCore/APICast.h>
#include <JavaScriptCore/JSLock.h>
#include <JavaScriptCore/StrongInlines.h>
#include <wtf/ASCIICType.h>
#include <wtf/JSONValues.h>
#include <wtf/URLParser.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

#if USE(SUMMIT_EXTENSIONS)
// requestBody.formData of a multipart/form-data upload (#371), as Chrome and
// Firefox give it: each field's values, a file field's file name.
static RefPtr<JSON::Object> multipartFormDataHaiku(std::span<const WebCore::FormDataElement> elements, const String& contentType)
{
    auto boundaryStart = contentType.findIgnoringASCIICase("boundary="_s);
    if (boundaryStart == notFound)
        return nullptr;
    auto boundary = contentType.substring(boundaryStart + 9);
    if (auto end = boundary.find(';'); end != notFound)
        boundary = boundary.left(end);
    boundary = boundary.trim(isASCIIWhitespace);
    if (boundary.length() >= 2 && boundary.startsWith('"') && boundary.endsWith('"'))
        boundary = boundary.substring(1, boundary.length() - 2);
    if (boundary.isEmpty())
        return nullptr;
    // A file's content is not read: its part keeps its headers (and file name).
    Vector<uint8_t> bytes;
    for (auto& element : elements) {
        if (auto* data = std::get_if<Vector<uint8_t>>(&element.data))
            bytes.appendVector(*data);
    }
    auto text = String::fromUTF8ReplacingInvalidSequences(bytes.span());
    auto delimiter = makeString("--"_s, boundary);
    auto fields = JSON::Object::create();
    size_t position = text.find(delimiter);
    if (position == notFound)
        return nullptr;
    while (true) {
        position += delimiter.length();
        if (text.substring(position, 2) == "--"_s)
            break;
        auto headersEnd = text.find("\r\n\r\n"_s, position);
        if (headersEnd == notFound)
            break;
        auto next = text.find(delimiter, headersEnd + 4);
        if (next == notFound)
            break;
        auto headers = text.substring(position, headersEnd - position);
        auto content = text.substring(headersEnd + 4, next - headersEnd - 4);
        if (content.endsWith("\r\n"_s))
            content = content.left(content.length() - 2);
        auto parameter = [&](ASCIILiteral name) -> String {
            auto key = makeString(name, "=\""_s);
            auto start = headers.findIgnoringASCIICase(key);
            if (start == notFound)
                return { };
            start += key.length();
            auto end = headers.find('"', start);
            return end == notFound ? String { } : headers.substring(start, end - start);
        };
        // name= but not filename=: look for "; name=".
        String name;
        if (auto start = headers.findIgnoringASCIICase("; name=\""_s); start != notFound) {
            start += 8;
            if (auto end = headers.find('"', start); end != notFound)
                name = headers.substring(start, end - start);
        }
        if (!name.isNull()) {
            auto fileName = parameter("filename"_s);
            RefPtr values = fields->getArray(name);
            if (!values) {
                values = JSON::Array::create();
                fields->setArray(name, Ref { *values });
            }
            values->pushString(fileName.isNull() ? content : fileName);
        }
        position = next;
    }
    return fields;
}
#endif

JSObjectRef webExtensionWebRequestBody(JSContextRef context, std::span<const WebCore::FormDataElement> elements, const String& contentType, JSValueRef& exception)
{
    if (!context || elements.empty())
        return nullptr;
    auto* globalObject = toJS(context);
    auto& vm = globalObject->vm();
    JSC::JSLockHolder lock(vm);
    auto body = JSON::Object::create();
    bool allBytes = true;
    for (auto& element : elements) {
        if (std::holds_alternative<WebCore::FormDataElement::EncodedBlobData>(element.data)
            || std::holds_alternative<WebCore::FormDataElement::PendingStreamData>(element.data)) {
            body->setString("error"_s, "Request body contains an unresolved blob or stream."_s);
            return JSValueToObject(context, JSValueMakeFromJSONString(context, toJSString(body->toJSONString()).get()), &exception);
        }
        allBytes &= std::holds_alternative<Vector<uint8_t>>(element.data);
    }
    auto mimeType = contentType.left(contentType.find(';')).trim(isASCIIWhitespace);
    if (allBytes && equalLettersIgnoringASCIICase(mimeType, "application/x-www-form-urlencoded"_s)) {
        // The transport can split a key or UTF-8 sequence between elements.
        Vector<uint8_t> bytes;
        for (auto& element : elements)
            bytes.appendVector(std::get<Vector<uint8_t>>(element.data));
        auto fields = JSON::Object::create();
        for (auto& pair : WTF::URLParser::parseURLEncodedForm(String::fromUTF8ReplacingInvalidSequences(bytes.span()))) {
            RefPtr values = fields->getArray(pair.key);
            if (!values) {
                values = JSON::Array::create();
                fields->setArray(pair.key, Ref { *values });
            }
            values->pushString(pair.value);
        }
        body->setObject("formData"_s, WTF::move(fields));
        return JSValueToObject(context, JSValueMakeFromJSONString(context, toJSString(body->toJSONString()).get()), &exception);
    }
#if USE(SUMMIT_EXTENSIONS)
    if (equalLettersIgnoringASCIICase(mimeType, "multipart/form-data"_s)) {
        if (auto fields = multipartFormDataHaiku(elements, contentType)) {
            body->setObject("formData"_s, fields.releaseNonNull());
            return JSValueToObject(context, JSValueMakeFromJSONString(context, toJSString(body->toJSONString()).get()), &exception);
        }
    }
#endif
    auto raw = JSON::Array::create();
    for (auto& element : elements) {
        auto entry = JSON::Object::create();
        if (auto* file = std::get_if<WebCore::FormDataElement::EncodedFileData>(&element.data))
            entry->setString("file"_s, file->filename);
        else
            entry->setValue("bytes"_s, JSON::Value::null());
        raw->pushObject(WTF::move(entry));
    }
    body->setArray("raw"_s, WTF::move(raw));
    auto object = JSValueToObject(context, JSValueMakeFromJSONString(context, toJSString(body->toJSONString()).get()), &exception);
    if (exception || !object)
        return nullptr;
    JSC::Strong<JSC::Unknown> protectedBody(vm, toJS(globalObject, object));
    auto array = JSValueToObject(context, JSObjectGetProperty(context, object, toJSString("raw"_s).get(), &exception), &exception);
    if (exception)
        return nullptr;
    for (size_t i = 0; i < elements.size(); ++i) {
        auto* bytes = std::get_if<Vector<uint8_t>>(&elements[i].data);
        if (!bytes)
            continue;
        // A private copy for each callback prevents listeners from modifying the
        // upload or a later listener's ArrayBuffer. JSC owns the allocation.
        void* copy = fastMalloc(std::max<size_t>(bytes->size(), 1));
        if (!bytes->isEmpty())
            memcpy(copy, bytes->span().data(), bytes->size());
        auto buffer = JSObjectMakeArrayBufferWithBytesNoCopy(context, copy, bytes->size(), [](void* data, void*) { fastFree(data); }, nullptr, &exception);
        if (exception || !buffer)
            return nullptr;
        JSC::Strong<JSC::Unknown> protectedBuffer(vm, toJS(globalObject, buffer));
        auto entry = JSValueToObject(context, JSObjectGetPropertyAtIndex(context, array, i, &exception), &exception);
        if (exception)
            return nullptr;
        // JSON created an own writable bytes property, so prototype setters
        // cannot intercept this assignment.
        JSObjectSetProperty(context, entry, toJSString("bytes"_s).get(), buffer, kJSPropertyAttributeNone, &exception);
        if (exception)
            return nullptr;
    }
    return object;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
