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

#pragma once

#if USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

// Summit's WebExtensions code asks the browser to change its tabs and windows
// with "browser commands" (UIProcess/API/haiku/WebKitContext.h documents the
// commands and their fields). On Haiku a command is a BMessage; elsewhere it
// is this class, with the part of BMessage's interface the shared code uses,
// and it reaches the embedder as JSON (toJSON()).

#include "WebKitBrowserCommandCodes.h"
#include <wtf/JSONValues.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

// Haiku's status codes by name, which the shared code checks. The embedder
// answers with the names ("B_OK", "B_NOT_SUPPORTED", ...), not these values.
using status_t = int32_t;
enum : status_t {
    B_OK = 0,
    B_ERROR = -1,
    B_NO_MEMORY = -2,
    B_BAD_VALUE = -3,
    B_TIMED_OUT = -4,
    B_NOT_ALLOWED = -5,
    B_BUSY = -6,
    B_PERMISSION_DENIED = -7,
    B_NO_INIT = -8,
    B_CANCELED = -9,
    B_NOT_SUPPORTED = -10,
    B_NAME_NOT_FOUND = -11,
    B_ENTRY_NOT_FOUND = -12,
    B_IO_ERROR = -13,
    B_WOULD_BLOCK = -14,
    B_BAD_PORT_ID = -15,
    B_NOT_A_DIRECTORY = -16,
    B_INTERRUPTED = -17,
    B_BAD_DATA = -18,
    B_NAME_IN_USE = -19,
};

// Haiku's type code for raw bytes (BMessage::AddData).
constexpr uint32_t B_RAW_TYPE = 'RAWT';

// What Haiku names with a BMessenger: a window or a tab's view of the
// embedder, here the embedder's own identifier for it (0: none).
class NativeBrowserCommand;
class BHandler;

// What Haiku names with a BMessenger (a window, a tab's view, the listener of
// a kind of event), here an identifier the embedder assigned (0: none).
// Messages sent to it reach the embedder's sink (setEmbedderSink) as JSON:
// {"target": "<identifier>", "what": n, "fields": {...}}.
struct NativeBrowserTarget {
    uint64_t identifier { 0 };

    bool IsValid() const { return identifier && hasEmbedderSink(); }
    // Every target is the embedder in this process.
    bool IsTargetLocal() const { return true; }
    status_t SendMessage(const NativeBrowserCommand*, BHandler* = nullptr, int64_t timeout = -1) const;
    bool operator==(const NativeBrowserTarget&) const = default;

    // The embedder's receiver of every message, on the main thread.
    using Sink = void (*)(const char* json, void* userData);
    static void setEmbedderSink(Sink, void* userData);
    static bool hasEmbedderSink();
};

class NativeBrowserCommand {
public:
    explicit NativeBrowserCommand(uint32_t command = 0);

    uint32_t what;

    status_t AddString(const char* name, const char* value);
    status_t AddString(const char* name, const String& value);
    status_t AddBool(const char* name, bool);
    status_t AddInt32(const char* name, int32_t);
    status_t AddUInt32(const char* name, uint32_t);
    status_t AddInt64(const char* name, int64_t);
    status_t AddUInt64(const char* name, uint64_t);
    status_t AddFloat(const char* name, float);
    status_t AddDouble(const char* name, double);
    status_t AddMessenger(const char* name, const NativeBrowserTarget&);
    status_t AddMessage(const char* name, const NativeBrowserCommand*);
    // Bytes, as a base64 string in the JSON.
    status_t AddData(const char* name, uint32_t type, const void* data, ssize_t size, bool fixedSize = true, int32_t count = 1);

    bool HasField(const char* name) const;
    // BMessage's HasType(name): whether the field exists (its type is not kept).
    bool HasUInt64(const char* name) const { return HasField(name); }
    bool HasInt64(const char* name) const { return HasField(name); }
    bool HasString(const char* name) const { return HasField(name); }
    // {"what": n, "fields": {name: [values...]}}: every field is a list, as a
    // BMessage field can hold several values; targets are {"target": id}.
    Ref<JSON::Object> toJSON() const;

private:
    status_t add(const char* name, Ref<JSON::Value>&&);
    Ref<JSON::Object> m_fields;
};

} // namespace WebKit

#endif
