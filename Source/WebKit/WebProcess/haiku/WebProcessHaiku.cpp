/*
 * Copyright (C) 2014,2019 Haiku, Inc.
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
 * THIS SOFTWARE IS PROVIDED BY MOTOROLA INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL MOTOROLA INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebProcess.h"

#if USE(SUMMIT)
#include <WebCore/CurlNetworkSettingsHaiku.h>
#include <wtf/DateMath.h>
#include <wtf/Language.h>
#endif

#include "WebProcessCreationParameters.h"
#include "WebProcessDiagnosticsHaiku.h"
#include "WebProcessDataStoreParameters.h"
#include "WebSleepDisablerClient.h"
#include <Application.h>
#if USE(COORDINATED_GRAPHICS)
#include <WebCore/SkiaPaintingEngine.h>
#include <WebCore/PlatformDisplayHaiku.h>
#include "StartupTraceHaiku.h"
#endif
#include <WebCore/FontCache.h>
#include <WebCore/ProcessWarming.h>
#if USE(COORDINATED_GRAPHICS)
#include "ThreadedCompositor.h"
#include <WebCore/GLContext.h>
#if USE(LIBEPOXY)
#include <epoxy/gl.h>
#else
#include <GLES2/gl2.h>
#endif
#endif
#include <WebCore/FontCascadeDescription.h>
#include <WebCore/Font.h>
#include <wtf/Assertions.h>
#include <wtf/MonotonicTime.h>
#include <wtf/RunLoop.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <utility>

#if ENABLE(VIDEO)
namespace WebCore {
// Defined in MediaPlayerPrivateHaiku.cpp; WebCore is linked into this library.
void prepareMediaEngineTypesHaiku();
}
#endif

namespace WebKit {

// The native app_server connection supplies fonts and drawing services.
// Mach sandbox extensions and CoreText's static registry do not exist here.
#if ENABLE(SANDBOX_EXTENSIONS) || HAVE(STATIC_FONT_REGISTRY)
#error Haiku needs native registry and sandbox hook implementations before enabling these features.
#endif

void initializePlatformDisplayIfNeededHaiku();

// SUMMIT_GPU_DISPLAY_TRACE=1: when a web process makes its GPU display.
static bool gpuDisplayTraceHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_GPU_DISPLAY_TRACE");
        return value && !strcmp(value, "1");
    }();
    return enabled;
}

// The UI process made this process as the spare (prewarmed) one: the
// launcher passes --prewarmed (ProcessLauncherHaiku.cpp).
static bool s_isPrewarmedHaiku;

void WebProcess::platformInitializeProcess(const AuxiliaryProcessInitializationParameters& parameters)
{
    s_isPrewarmedHaiku = parameters.extraInitializationData.get<HashTranslatorASCIILiteral>("is-prewarmed"_s) == "1"_s;
    // WebProcessMainHaiku establishes this connection before WebKit starts.
    // Native fonts, bitmaps and the main RunLoop require a valid BApplication
    // owned by this thread; continuing without it cannot render a page.
    RELEASE_ASSERT(be_app && be_app->InitCheck() == B_OK);
    // BApplication::Thread() is not assigned until Run(), which follows this
    // initialization. The creator must still own its initial looper lock.
    RELEASE_ASSERT(be_app->LockingThread() == find_thread(nullptr));
}

// What a new page would otherwise do first in this process, done while the
// spare waits for it: what Cocoa's prewarmed processes do (the user agent
// style sheet, media query schemas, the JavaScript VM, the default language;
// 14 ms of a new tab's page creation on the X399) and the default fonts.
// SUMMIT_PREWARM_SPARE=0 leaves all of it to the first page.
static void warmSpareProcessHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_PREWARM_SPARE");
        return !value || strcmp(value, "0");
    }();
    if (!enabled)
        return;
    auto start = MonotonicTime::now();
#if USE(COORDINATED_GRAPHICS)
    // The GL context every page's compositor shares its resources with: made
    // on the first page's creation otherwise, which waits for it.
    // Its GL limit lets the next page's compositor make its own context
    // without the page waiting (ThreadedCompositor::noteMaxTextureSizeHaiku).
    if (auto* display = WebCore::PlatformDisplay::sharedDisplayIfExists()) {
        if (auto sharing = display->sharingGLContext()) {
            WebCore::GLContext::ScopedGLContextCurrent current(*sharing);
            GLint maxTextureSize = 0;
            glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
            ThreadedCompositor::noteMaxTextureSizeHaiku(maxTextureSize);
        }
    }
#endif
    WebCore::ProcessWarming::prewarmGlobally();
    auto fontsStart = MonotonicTime::now();
    WebCore::FontCascadeDescription description;
    description.setUsedSize(16);
    // The families and weights of the start page (resources/start.html) and
    // of most pages' body text. A page asks for what the preferences make of
    // a generic family (Summit's sans-serif is "Noto Sans"), not for the
    // generic name, and each family and style is a fontconfig match of 5-6 ms
    // on the ROCK 5: the start page's four "Noto Sans" weights were 23 ms of
    // a new tab's first layout. So the generic families are resolved here,
    // and the families they resolve to are warmed at the common weights
    // (650: <b> in 500-weight text).
    auto warm = [&](const String& family, WebCore::FontSelectionValue weight, bool italic = false) -> RefPtr<WebCore::Font> {
        description.setWeight(weight);
        description.setIsItalic(italic);
        RefPtr font = WebCore::FontCache::forCurrentThread().fontForFamily(description, family);
        if (font)
            font->glyphDataForCharacter('a');
        return font;
    };
    struct GenericFamily {
        ASCIILiteral name;
        std::array<int, 5> weights; // 0 ends the list
    };
    static constexpr std::array<GenericFamily, 3> genericFamilies { {
        { "sans-serif"_s, { 400, 500, 600, 650, 700 } },
        { "serif"_s, { 400, 700, 0, 0, 0 } },
        { "monospace"_s, { 400, 0, 0, 0, 0 } },
    } };
    // Pages also name the generic families themselves (Wikipedia: serif,
    // sans-serif, monospace), in italic too: 9 more matches of its first
    // layout on the ROCK 5.
    RefPtr<WebCore::Font> bodyFont;
    for (auto& generic : genericFamilies) {
        RefPtr font = warm(generic.name, WebCore::normalWeightValue());
        if (!bodyFont)
            bodyFont = font;
        String resolved = font ? font->platformData().familyName() : String { };
        for (int weight : generic.weights) {
            if (!weight)
                continue;
            if (weight == 400 || weight == 700) {
                if (weight != 400)
                    warm(generic.name, WebCore::FontSelectionValue(weight));
                warm(generic.name, WebCore::FontSelectionValue(weight), true);
            }
            if (resolved.isEmpty())
                continue;
            warm(resolved, WebCore::FontSelectionValue(weight));
            if (weight == 400 || weight == 700)
                warm(resolved, WebCore::FontSelectionValue(weight), true);
        }
    }
    description.setIsItalic(false);

    // The first page's tiles: the painting threads would fault in fresh
    // memory for all of them at once, and page faults within one team convoy
    // on air/OS (four threads took twice as long as one for a new tab's 17
    // tiles on the X399). Faulted in here on one thread, the allocator hands
    // the same pages to the tile buffers: a new tab's first tiles in the VM
    // 43 -> 26 ms. 24 MiB covers a full-HD window at 200 %, and the first
    // page's tiles take it. SUMMIT_PREWARM_TILE_MEMORY=MiB (0: off).
    static const size_t tileMemory = [] {
        const char* value = getenv("SUMMIT_PREWARM_TILE_MEMORY");
        return value ? static_cast<size_t>(atoi(value)) : 24;
    }();
    if (tileMemory) {
        static constexpr size_t tileBytes = 512 * 512 * 4;
        Vector<void*> blocks;
        for (size_t i = 0; i < tileMemory * 1024 * 1024 / tileBytes; ++i) {
            auto* block = static_cast<volatile uint8_t*>(fastMalloc(tileBytes));
            for (size_t offset = 0; offset < tileBytes; offset += 4096)
                block[offset] = 0;
            blocks.append(const_cast<uint8_t*>(block));
        }
        for (auto* block : blocks)
            fastFree(block);
    }
    // The GPU painting threads: their GL contexts and Skia's first programs
    // (SkiaPaintingEngine::prewarmGPUPaintingThreadsHaiku).
    // SUMMIT_PREWARM_GPU_TILES=0: off.
    auto gpuStart = MonotonicTime::now();
    static const bool prewarmGPU = [] {
        const char* value = getenv("SUMMIT_PREWARM_GPU_TILES");
        return !value || strcmp(value, "0");
    }();
    if (prewarmGPU)
        WebCore::SkiaPaintingEngine::prewarmGPUPaintingThreadsHaiku(bodyFont ? &bodyFont->platformData().skFont() : nullptr);
    if (getenv("SUMMIT_NAV_TRACE"))
        fprintf(stderr, "Summit nav: spare web process %d warmed up in %.1f ms (fonts %.1f ms, GPU painting %.1f ms)\n", getpid(), (MonotonicTime::now() - start).milliseconds(), (gpuStart - fontsStart).milliseconds(), (MonotonicTime::now() - gpuStart).milliseconds());
}

void WebProcess::platformInitializeWebProcess(WebProcessCreationParameters& parameters)
{
    SUMMIT_STARTUP_TRACE("initializing the web process");
    applyProcessCreationParameters(WTF::move(parameters.auxiliaryProcessParameters));
#if ENABLE(VIDEO)
    // The Media Kit's list of file formats, read on a thread of its own
    // before a page asks for it (MediaPlayerPrivateHaiku.cpp).
    WebCore::prepareMediaEngineTypesHaiku();
#endif
#if USE(COORDINATED_GRAPHICS)
    // The GPU display (EGL, zink, the Vulkan device and its queue threads)
    // costs a process 35-40 MiB of RAM (#170). Processes that never draw
    // (service workers' own processes) do not need it: the drawing area
    // makes it for the first page, as on GTK and WPE. The spare process
    // makes it now, so that the first load in a new tab does not wait for
    // it (#81). SUMMIT_EAGER_GPU_DISPLAY=1: every process makes it now.
    static const bool eager = [] {
        const char* value = getenv("SUMMIT_EAGER_GPU_DISPLAY");
        return value && !strcmp(value, "1");
    }();
    if (gpuDisplayTraceHaiku())
        fprintf(stderr, "Summit GPU display: web process %d starts%s\n", getpid(), s_isPrewarmedHaiku ? " as the spare" : "");
    if (s_isPrewarmedHaiku || eager)
        initializePlatformDisplayIfNeededHaiku();
#endif
    // The spare process takes the next new tab, whose first layout would
    // otherwise start fontconfig in this process (read its configuration,
    // list every family) and match the default families: 25-30 ms of a new
    // tab's 155 ms on the ROCK 5. Done here, while the spare waits.
    if (s_isPrewarmedHaiku)
        RunLoop::mainSingleton().dispatch(warmSpareProcessHaiku);
    // The browser's debugging tools (BWebKitProcessDiagnostics) ask a thread
    // of this process about its pages, memory, media and compositors.
    startWebProcessDiagnosticsHaiku();
    // Playing videos and screen wake locks ask to keep the screen on. This
    // process has no window: the requests go to the page's proxy, as on
    // Cocoa, and the browser keeps the screen on while it shows the page
    // (ScreenAwakeRequestsHaiku in UIProcess/haiku/WebView.cpp).
    WebCore::sleepDisablerClient() = makeUnique<WebSleepDisablerClient>();
}

// The GPU display, made on first need (#170). Declared where it is used:
// the coordinated drawing area and WebChromeClient (WebGL).
void initializePlatformDisplayIfNeededHaiku()
{
#if USE(COORDINATED_GRAPHICS)
    // The coordinated drawing area and WebGL ask for the shared display, and
    // sharedDisplay() asserts rather than making one; the GLib and
    // PlayStation ports make theirs on the way too.
    RELEASE_ASSERT(isMainThread());
    static bool tried;
    if (WebCore::PlatformDisplay::sharedDisplayIfExists() || std::exchange(tried, true))
        return;
    auto display = WebCore::PlatformDisplayHaiku::create();
    if (!display) {
        // The drawing area disables GPU features and selects the CPU
        // renderer before constructing a surface. Do not install a dummy
        // display: WebGL and accelerated image buffers must fail cleanly.
        WTFLogAlways("Summit: EGL is unavailable; rendering pages in software.");
    } else
        WebCore::PlatformDisplay::setSharedDisplay(WTF::move(display));
    SUMMIT_STARTUP_TRACE("graphics display initialization finished");
    if (gpuDisplayTraceHaiku())
        fprintf(stderr, "Summit GPU display: web process %d made its display\n", getpid());
#endif
}

void WebProcess::platformSetWebsiteDataStoreParameters(WebProcessDataStoreParameters&& parameters)
{
    // The common caller installs the session and media storage settings before
    // this hook, then connects to that session's NetworkProcess. Curl cookies,
    // HSTS, caches and general website storage live in that process. Haiku has
    // no additional native storage manager or sandbox grants to configure here.
    RELEASE_ASSERT(m_sessionID && *m_sessionID == parameters.sessionID);
}

void WebProcess::platformTerminate()
{
    // WebProcessMainHaiku owns the BApplication through the native event loop.
}

void WebProcess::platformSetCacheModel(CacheModel)
{
    // Common WebProcess::setCacheModel configures MemoryCache and the back /
    // forward cache; the NetworkProcess separately owns Curl's disk cache.
}

void WebProcess::grantAccessToAssetServices(Vector<SandboxExtensionHandle>&& handles)
{
    // This shared IPC hook grants access to Cocoa asset services. The Haiku UI
    // process never sends such handles, and app_server requires no such grant.
    RELEASE_ASSERT(handles.isEmpty());
}

void WebProcess::revokeAccessToAssetServices()
{
    RELEASE_ASSERT(m_assetServicesExtensions.isEmpty());
}

#if !ENABLE(REMOVE_XPC_AND_MACH_SANDBOX_EXTENSIONS_IN_WEBCONTENT)
void WebProcess::switchFromStaticFontRegistryToUserFontRegistry(Vector<SandboxExtensionHandle>&& handles)
{
    // BApplication already exposes app_server's installed fonts to FontCache;
    // there is no separate static registry or fontd Mach connection to switch.
    RELEASE_ASSERT(handles.isEmpty());
}
#endif

#if USE(SUMMIT)
} // namespace WebKit
namespace WebCore {
// page/Performance.cpp (Performance.h is not one of WebCore's exported headers).
WEBCORE_EXPORT void setPerformanceTimePrecisionHaiku(Seconds);
}
namespace WebKit {

// The media player fetches media itself (StreamingMediaIOHaiku): with the
// session's proxy, secure DNS and Sec-GPC, as the network process's requests.
void WebProcess::setNetworkSettingsHaiku(String&& json)
{
    RefPtr settings = json.isEmpty() ? nullptr : WebCore::CurlNetworkSettingsHaiku::create(0, true, json);
    // A Tor session's process (#462): UTC, en-US and 100 ms timers, as in
    // Tor Browser. A process serves one session, and is told before its
    // first page loads; a Tor process stays one.
    if (settings && settings->isTorHaiku()) {
        setTimeZoneOverride("UTC"_s);
        overrideUserPreferredLanguages({ "en-US"_s });
        WebCore::setPerformanceTimePrecisionHaiku(100_ms);
    }
    WebCore::CurlNetworkSettingsHaiku::setProcessDefaultHaiku(WTF::move(settings));
}
#endif

} // namespace WebKit
