/*
 * Copyright (C) 2026 air/OS contributors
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHORS BE LIABLE
 * FOR ANY DAMAGES ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE.
 */

#include "config.h"
#include "NativeBrowserCommandWPE.h"

#include <wtf/MainThread.h>
#include <wtf/RunLoop.h>
#include <wtf/text/Base64.h>

#if USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

namespace WebKit {

NativeBrowserCommand::NativeBrowserCommand(uint32_t command)
    : what(command)
    , m_fields(JSON::Object::create())
{
}

status_t NativeBrowserCommand::add(const char* name, Ref<JSON::Value>&& value)
{
    if (!name || !*name)
        return B_BAD_VALUE;
    String key = String::fromUTF8(name);
    RefPtr list = m_fields->getArray(key);
    if (!list) {
        Ref created = JSON::Array::create();
        list = created.ptr();
        m_fields->setArray(key, WTF::move(created));
    }
    list->pushValue(WTF::move(value));
    return B_OK;
}

status_t NativeBrowserCommand::AddString(const char* name, const char* value)
{
    return add(name, JSON::Value::create(String::fromUTF8(value ? value : "")));
}

status_t NativeBrowserCommand::AddString(const char* name, const String& value)
{
    return add(name, JSON::Value::create(value));
}

status_t NativeBrowserCommand::AddBool(const char* name, bool value) { return add(name, JSON::Value::create(value)); }
status_t NativeBrowserCommand::AddInt32(const char* name, int32_t value) { return add(name, JSON::Value::create(value)); }
status_t NativeBrowserCommand::AddUInt32(const char* name, uint32_t value) { return add(name, JSON::Value::create(static_cast<double>(value))); }
// 64-bit integers do not survive JSON numbers: identifiers go as decimal strings.
status_t NativeBrowserCommand::AddInt64(const char* name, int64_t value) { return add(name, JSON::Value::create(String::number(value))); }
status_t NativeBrowserCommand::AddUInt64(const char* name, uint64_t value) { return add(name, JSON::Value::create(String::number(value))); }
status_t NativeBrowserCommand::AddFloat(const char* name, float value) { return add(name, JSON::Value::create(static_cast<double>(value))); }
status_t NativeBrowserCommand::AddDouble(const char* name, double value) { return add(name, JSON::Value::create(value)); }

status_t NativeBrowserCommand::AddMessenger(const char* name, const NativeBrowserTarget& target)
{
    Ref object = JSON::Object::create();
    object->setString("target"_s, String::number(target.identifier));
    return add(name, WTF::move(object));
}

status_t NativeBrowserCommand::AddMessage(const char* name, const NativeBrowserCommand* message)
{
    if (!message)
        return B_BAD_VALUE;
    return add(name, message->toJSON());
}

status_t NativeBrowserCommand::AddData(const char* name, uint32_t, const void* data, ssize_t size, bool, int32_t)
{
    if (!data || size < 0)
        return B_BAD_VALUE;
    return add(name, JSON::Value::create(base64EncodeToString(std::span { static_cast<const uint8_t*>(data), static_cast<size_t>(size) })));
}

bool NativeBrowserCommand::HasField(const char* name) const
{
    return name && m_fields->getValue(String::fromUTF8(name));
}

Ref<JSON::Object> NativeBrowserCommand::toJSON() const
{
    Ref object = JSON::Object::create();
    object->setDouble("what"_s, what);
    Ref fields = JSON::Object::create();
    for (auto& key : m_fields->keys()) {
        if (RefPtr value = m_fields->getValue(key))
            fields->setValue(key, value.releaseNonNull());
    }
    object->setObject("fields"_s, WTF::move(fields));
    return object;
}

static NativeBrowserTarget::Sink s_sink;
static void* s_sinkUserData;

void NativeBrowserTarget::setEmbedderSink(Sink sink, void* userData)
{
    ASSERT(isMainThread());
    s_sink = sink;
    s_sinkUserData = userData;
}

bool NativeBrowserTarget::hasEmbedderSink()
{
    return s_sink;
}

status_t NativeBrowserTarget::SendMessage(const NativeBrowserCommand* message, BHandler*, int64_t) const
{
    if (!message || !identifier)
        return B_BAD_VALUE;
    if (!s_sink)
        return B_BAD_PORT_ID;
    Ref json = message->toJSON();
    json->setString("target"_s, String::number(identifier));
    // The sink runs on the main thread, later, as BMessenger delivery to a
    // window does: the sender finishes first (the command broker registers a
    // command after sending it, so an answer given inside the send was lost).
    auto text = makeUTF8CString(json->toJSONString());
    RunLoop::mainSingleton().dispatch([text = WTF::move(text)] {
        if (s_sink)
            s_sink(text.legacyCStringPointer(), s_sinkUserData);
    });
    return B_OK;
}

} // namespace WebKit

#endif
