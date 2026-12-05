/*
 * Copyright 2014,2019 Haiku, Inc.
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
#include "WebProcessMain.h"

#include "AuxiliaryProcessMain.h"
#include "PerformanceCoresHaiku.h"
#include "StartupTraceHaiku.h"
#include "WebProcess.h"
#include <wtf/WTFProcess.h>

#include <Application.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netdb.h>

#if USE(SKIA)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkGraphics.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#endif
namespace WebKit {
using namespace WebCore;

class WebProcessMainHaiku final : public AuxiliaryProcessMainBase<WebProcess> {
public:
    bool platformInitialize() override
    {
        SUMMIT_STARTUP_TRACE("web process main");
        // Scripts, style and layout run on this thread.
        PerformanceCoresHaiku::prefer();
        // The media loaders of this process fetch with libcurl, whose
        // resolver threads call getaddrinfo() several at a time. libnetwork
        // parses nsswitch.conf on the first lookup and its scanner calls
        // exit() when another thread rewrites the path under it (see
        // NetworkProcessHaiku.cpp): pages with media took the web process
        // down. The first lookup is made here, before those threads exist.
        struct addrinfo* result = nullptr;
        if (!getaddrinfo("localhost", nullptr, nullptr, &result) && result)
            freeaddrinfo(result);

#if USE(SKIA)
        // Skia picks its SIMD code (the AVX2 and AVX-512 raster pipelines,
        // blitters, swizzlers) from the CPU features SkGraphics::Init()
        // reads, as the GTK and WPE web processes do. Without it every tile
        // was painted with the SSE2 baseline. SUMMIT_SKIA_CPU_FEATURES=0
        // leaves Skia on that baseline.
        const char* skiaCPUFeatures = std::getenv("SUMMIT_SKIA_CPU_FEATURES");
        if (!skiaCPUFeatures || std::strcmp(skiaCPUFeatures, "0"))
            SkGraphics::Init();
#endif

        // WebGL calls go through Mesa's GL front end on this thread. With
        // glthread that work runs on a thread of its own (air/OS Mesa:
        // mesa_glthread=main starts it for the contexts made on a team's main
        // thread, which are WebGL's; summit#139). Mesa without it ignores the
        // variable; one set in the environment wins (=false turns it off).
        setenv("mesa_glthread", "main", 0);

        // The one-argument constructor exits with status zero on failure,
        // preventing the auxiliary process entry point from reporting it.
        status_t status;
        m_application = std::make_unique<BApplication>("application/x-vnd.haiku-webkit.webprocess", &status);
        if (status != B_OK) {
            std::fprintf(stderr, "WebProcess: cannot initialize native application: %s (%ld)\n", std::strerror(status), static_cast<long>(status));
            return false;
        }
        return true;
    }

    void platformRunEventLoop() override
    {
        // WTF attaches its main-thread handler to this BApplication. The
        // application must drive that looper and maintain app_server access
        // for native fonts, images and offscreen drawing.
        m_application->Run();
    }

private:
    std::unique_ptr<BApplication> m_application;
};

int WebProcessMain(int argc, char** argv)
{
    // Haiku's exit() also destroys main-thread pthread data. WebCore keeps
    // process-wide timers and caches alive until process termination; their
    // TLS teardown can recreate ThreadGlobalData during font destruction.
    // Use the same native process exit path as an IPC connection shutdown,
    // after the normal auxiliary-process event loop has finished.
    exitProcess(AuxiliaryProcessMain<WebProcessMainHaiku>(argc, argv));
}

} // namespace WebKit
