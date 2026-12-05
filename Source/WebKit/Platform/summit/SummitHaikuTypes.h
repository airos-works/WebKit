/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// The few Haiku types Summit's shared engine code (the WebExtensions
// implementation and the browser registries it uses) is written with. On
// Haiku these are the system's own. Elsewhere (WPE on Android) this header
// gives the code same-named stand-ins in namespace WebKit, so the shared code
// compiles unchanged:
//   BMessage    NativeBrowserCommand, which reaches the embedder as JSON
//   BMessenger  NativeBrowserTarget, an embedder-assigned identifier
//   BRect, BPoint, status_t and its codes, bigtime_t, system_time()

#if PLATFORM(HAIKU)

#include <Message.h>
#include <Messenger.h>
#include <OS.h>
#include <InterfaceDefs.h>
#include <Rect.h>
#include <StorageDefs.h>
#include <String.h>
#include <SupportDefs.h>

#else

#include "NativeBrowserCommandWPE.h"
#include <algorithm>
#include <cerrno>
#include <signal.h>
#include <string>
#include <wtf/MonotonicTime.h>

namespace WebKit {

using int8 = int8_t;
using uint8 = uint8_t;
using int16 = int16_t;
using uint16 = uint16_t;
using int32 = int32_t;
using uint32 = uint32_t;
using int64 = int64_t;
using uint64 = uint64_t;
using bigtime_t = int64_t;

// Microseconds of the monotonic clock, as Haiku's system_time().
inline bigtime_t system_time()
{
    return static_cast<bigtime_t>(MonotonicTime::now().secondsSinceEpoch().microseconds());
}

struct BPoint {
    float x { 0 };
    float y { 0 };
    BPoint() = default;
    BPoint(float x, float y) : x(x), y(y) { }
    bool operator==(const BPoint&) const = default;
};

// Haiku's BRect: inclusive edges, invalid when right < left or bottom < top.
struct BRect {
    float left { 0 };
    float top { 0 };
    float right { -1 };
    float bottom { -1 };
    BRect() = default;
    BRect(float l, float t, float r, float b) : left(l), top(t), right(r), bottom(b) { }
    bool IsValid() const { return left <= right && top <= bottom; }
    float Width() const { return right - left; }
    float Height() const { return bottom - top; }
    BPoint LeftTop() const { return { left, top }; }
    bool operator==(const BRect&) const = default;
};

constexpr int32_t B_FILE_NAME_LENGTH = 256;
constexpr int32_t B_PATH_NAME_LENGTH = 1024;

struct rgb_color {
    uint8_t red, green, blue, alpha;
};
enum color_which { B_PANEL_BACKGROUND_COLOR = 1 };
// The colors of the browser's interface, for drawing over it.
inline rgb_color ui_color(color_which)
{
    return { 241, 241, 241, 255 };
}

// Haiku's byte string, for the few shared helpers that use it (download
// file names): the members they use, on std::string.
class BString {
public:
    BString() = default;
    BString(const char* text) : m_text(text ? text : "") { }
    const char* String() const { return m_text.c_str(); }
    int32_t Length() const { return static_cast<int32_t>(m_text.size()); }
    bool IsEmpty() const { return m_text.empty(); }
    char ByteAt(int32_t index) const { return index >= 0 && index < Length() ? m_text[index] : 0; }
    void SetByteAt(int32_t index, char byte) { if (index >= 0 && index < Length()) m_text[index] = byte; }
    int32_t FindLast(char c) const { auto i = m_text.rfind(c); return i == std::string::npos ? -1 : static_cast<int32_t>(i); }
    int32_t FindLast(const char* text) const { auto i = m_text.rfind(text); return i == std::string::npos ? -1 : static_cast<int32_t>(i); }
    BString& Remove(int32_t from, int32_t length) { if (from >= 0 && from < Length()) m_text.erase(from, length); return *this; }
    BString& Truncate(int32_t length) { if (length >= 0 && length < Length()) m_text.resize(length); return *this; }
    BString& Trim()
    {
        auto first = m_text.find_first_not_of(" \t\r\n");
        auto last = m_text.find_last_not_of(" \t\r\n");
        m_text = first == std::string::npos ? std::string() : m_text.substr(first, last - first + 1);
        return *this;
    }
    BString& Append(const BString& other) { m_text += other.m_text; return *this; }
    // Moves `length` bytes from `from` into `into` (replacing what it held).
    BString& MoveInto(BString& into, int32_t from, int32_t length)
    {
        if (from < 0 || from > Length() || length < 0) {
            into.m_text.clear();
            return *this;
        }
        into.m_text = m_text.substr(from, length);
        m_text.erase(from, length);
        return *this;
    }
    BString& Append(const char* text, int32_t length) { m_text.append(text, std::max<int32_t>(0, length)); return *this; }
    BString& operator<<(const char* text) { m_text += text ? text : ""; return *this; }
    BString& operator<<(const BString& other) { m_text += other.m_text; return *this; }
    BString& operator<<(uint32_t number) { m_text += std::to_string(number); return *this; }
    BString& operator<<(int32_t number) { m_text += std::to_string(number); return *this; }
    BString& operator<<(char c) { m_text += c; return *this; }
    bool operator==(const BString&) const = default;

private:
    std::string m_text;
};

// Processes, which Haiku calls teams: only whether one still runs.
using team_id = int32_t;
struct team_info { };
inline status_t get_team_info(team_id team, team_info*)
{
    return team > 0 && (!kill(team, 0) || errno == EPERM) ? B_OK : B_BAD_VALUE;
}

class BHandler;
using BMessage = NativeBrowserCommand;
using BMessenger = NativeBrowserTarget;

} // namespace WebKit

#endif
