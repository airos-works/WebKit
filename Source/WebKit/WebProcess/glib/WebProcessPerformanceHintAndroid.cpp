/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "WebProcessPerformanceHintAndroid.h"

#if USE(SUMMIT) && OS(ANDROID)

#include <android/performance_hint.h>
#include <glib.h>
#include <time.h>
#include <unistd.h>
#include <wtf/MainThread.h>

namespace WebKit {

// Android puts a thread with work on a fast core at a high clock when its
// process says how long its work takes against a target (ADPF), as Chrome's
// renderer does; a thread that does not is scheduled from its recent load,
// and a burst of work (Speedometer's tests, a page's script or layout after
// a tap) runs on a slow core at a low clock until the governor catches up:
// two to three times slower on a Snapdragon 8+ Gen 1.
//
// The web process's main thread (scripts, style, layout) reports its work as
// GLib's main loop sees it: the time between two waits in poll() is work.
// A report closes each period of about a frame (16.7 ms, the target) that
// had work, with the work done in it; a task longer than a frame is one
// report of its whole length, which asks for the most. An idle thread
// reports nothing, and Android lets the boost go.

static constexpr int64_t targetNanoseconds = 16'666'667;

static APerformanceHintSession* s_session;
static GPollFunc s_originalPoll;
static int64_t s_lastWakeNanoseconds;
static int64_t s_periodStartNanoseconds;
static int64_t s_workNanoseconds;

static int64_t nowNanoseconds()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
}

static gint pollReportingWork(GPollFD* fds, guint count, gint timeout)
{
    auto beforeWait = nowNanoseconds();
    if (s_lastWakeNanoseconds) {
        s_workNanoseconds += beforeWait - s_lastWakeNanoseconds;
        // A wait that does not block (timeout 0) is part of the work.
        if (timeout && beforeWait - s_periodStartNanoseconds >= targetNanoseconds) {
            if (s_workNanoseconds > 0)
                APerformanceHint_reportActualWorkDuration(s_session, s_workNanoseconds);
            s_workNanoseconds = 0;
            s_periodStartNanoseconds = beforeWait;
        }
    }
    auto result = s_originalPoll(fds, count, timeout);
    auto afterWait = nowNanoseconds();
    if (timeout && afterWait - beforeWait >= targetNanoseconds) {
        // Idle for at least a frame: the next work starts a new period.
        s_workNanoseconds = 0;
        s_periodStartNanoseconds = afterWait;
    }
    s_lastWakeNanoseconds = afterWait;
    return result;
}

void startPerformanceHintsForMainThreadAndroid()
{
    ASSERT(isMainThread());
    if (s_session)
        return;
    if (const char* setting = getenv("SUMMIT_PERFORMANCE_HINTS"); setting && !strcmp(setting, "0"))
        return;
    auto* manager = APerformanceHint_getManager();
    if (!manager)
        return;
    int32_t thread = gettid();
    s_session = APerformanceHint_createSession(manager, &thread, 1, targetNanoseconds);
    if (!s_session)
        return;
    GMainContext* context = g_main_context_default();
    s_originalPoll = g_main_context_get_poll_func(context);
    s_periodStartNanoseconds = nowNanoseconds();
    g_main_context_set_poll_func(context, pollReportingWork);
}

} // namespace WebKit

#endif
