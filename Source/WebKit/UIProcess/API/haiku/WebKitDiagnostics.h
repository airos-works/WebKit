/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "WKBase.h"
#include <OS.h>
#include <string>

// Engine internals for a host's debugging tools (Summit's MCP server), as
// JSON text in UTF-8. Views add their own presentation state with
// BWebKitView::Diagnostics() and their last frame with CopyPresentedFrame().

// This process's side of the engine: its web and network processes (team,
// pages with their address and identifiers, whether the process answers),
// the display scale and the memory pressure monitor. WebKit's main thread
// collects it; when that thread does not within timeout the report says so
// ("mainThread": {"responsive": false}) with what other threads can read.
// Any thread.
WK_EXPORT std::string BWebKitDiagnostics(bigtime_t timeout = 2000000);

// A report from one of the engine's processes (a web or network process, by
// team). request is a JSON object:
//   {"topics": "pages,memory,media,graphics,compositor,network" or "all"}
//       pages: addresses, identifiers, visibility, rendering updates;
//       memory: JavaScript heap, JIT, memory cache, fonts, pressure;
//       media: every media element with its player (decoder, frames);
//       graphics/compositor: GL renderer, frames rendered and their times;
//       network: the transfers of the network process's workers.
//   {"action": "gc"} or {"action": "release-memory"}
// plus "timeoutMs", how long its main thread is given. A thread of that
// process answers, so the report comes back while its main thread is stuck,
// saying so. Any thread; waits at most timeout. An empty string: no answer
// (not an engine process, or one without diagnostics).
WK_EXPORT std::string BWebKitProcessDiagnostics(team_id, const char* request, bigtime_t timeout = 5000000);

// Crash reports. A host that wants to hear about a web process that crashes
// creates a port and puts its id in the environment, as
// B_WEBKIT_CRASH_REPORT_PORT_ENV, before the engine starts web processes
// (they inherit it). A web process that then crashes (a bad memory access,
// an illegal instruction, abort(), a failed release assertion, debugger())
// writes a BWebKitCrashReport to that port with code B_WEBKIT_CRASH_REPORT
// instead of entering Haiku's debugger, and its crashing thread waits, so the
// host can attach a debugger and read every thread's stack. The host then
// ends the team (kill_team) or writes anything to resumePort; the process
// ends either way, and its pages see an ordinary crash. Without the variable,
// or when the port is gone, a crash goes to debug_server as before.
#define B_WEBKIT_HAS_CRASH_REPORTS 1
#define B_WEBKIT_CRASH_REPORT_PORT_ENV "WEBKIT_CRASH_REPORT_PORT"
enum : int32 { B_WEBKIT_CRASH_REPORT = 'wcrs' };

struct BWebKitCrashReport {
    int32 version; // 1
    team_id team;
    // The thread that crashed and what stopped it: a signal (SIGSEGV,
    // SIGBUS, SIGILL, SIGFPE, SIGABRT) with its si_code and the address it
    // names, or 0 for a debugger() call, whose text is in message.
    thread_id thread;
    int32 signal;
    int32 signalCode;
    uint64 faultAddress;
    // Where it was: the instruction, frame and stack pointers of the
    // crashing code (of the caller for debugger()). The thread itself now
    // waits in the crash handler, so walk its stack from these.
    uint64 instructionPointer;
    uint64 framePointer;
    uint64 stackPointer;
    port_id resumePort;
    char process[32]; // "WebProcess"
    char message[512]; // debugger() and CRASH() text, or empty
};
