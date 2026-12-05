/*
 * Copyright (C) 2024, 2025 Igalia S.L.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if USE(COORDINATED_GRAPHICS) && USE(SKIA)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/gpu/ganesh/GrContextThreadSafeProxy.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <wtf/RefPtr.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/WorkQueue.h>
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
#include <wtf/WorkerPool.h>
#endif

class SkFont;

namespace WebCore {

class AtlasUploadCondition;
class CoordinatedTileBuffer;
class GraphicsContext;
class GraphicsLayer;
class GraphicsLayerCoordinated;
class IntRect;
class SkiaGPUAtlas;
class SkiaImageAtlasLayout;
class SkiaRecordingResult;
enum class RenderingMode : uint8_t;

class SkiaPaintingEngine {
    WTF_MAKE_TZONE_ALLOCATED(SkiaPaintingEngine);
    WTF_MAKE_NONCOPYABLE(SkiaPaintingEngine);
public:
    explicit SkiaPaintingEngine(sk_sp<GrContextThreadSafeProxy>&&);
    ~SkiaPaintingEngine();

    static std::unique_ptr<SkiaPaintingEngine> create(sk_sp<GrContextThreadSafeProxy>&&);

    static bool shouldUseDMABufAtlasTextures();
    static bool shouldUseLinearTileTextures();
    static bool shouldUseVivanteSuperTiledTileTextures();
#if PLATFORM(HAIKU)
    // Whether the page's tiles are painted on the GPU (SUMMIT_GPU_TILES).
    static bool paintsTilesOnGPUHaiku();
#if USE(TEXTURE_MAPPER)
    // Tiles painted on the GPU are painted with each painting thread's own
    // Skia GL context, on these threads (CoordinatedTileManager's pool when
    // paintsTilesOnGPUHaiku()).
    static unsigned numberOfGPUPaintingThreads();
    static RefPtr<WorkerPool> gpuPaintingWorkerPoolHaiku();
#endif
    // The GPU painting threads are one pool per process; a spare process
    // calls this so that its first page's tiles do not wait for each
    // thread's GL context and Skia's first programs (about 50 ms of a new
    // tab on the X399). font, when given, warms text drawing too.
    static void prewarmGPUPaintingThreadsHaiku(const SkFont* font);
#endif

    const sk_sp<GrContextThreadSafeProxy>& threadSafeGrContext() const { return m_threadSafeGrContext; }
#if USE(SUMMIT)
    // The compositor's Skia context after its GL context was lost (main thread; tiles painting meanwhile keep the
    // old one). The atlases kept for the old one go.
    void setThreadSafeGrContextSummit(sk_sp<GrContextThreadSafeProxy>&&);
#endif

    Ref<SkiaRecordingResult> record(const GraphicsLayerCoordinated&, const IntRect& recordRect, RenderingMode, bool contentsOpaque, float contentsScale, unsigned dirtyTilesCount);
#if PLATFORM(HAIKU)
    // mayHaveNoTexture: a CPU tile whose replay drew nothing keeps no
    // texture (not a mask layer's: a mask hides where it is transparent).
    void replay(const Ref<CoordinatedTileBuffer>&, const Ref<SkiaRecordingResult>&, const IntRect& tileRect, const IntRect& dirtyRect, bool mayHaveNoTexture) const;
#else
    void replay(const Ref<CoordinatedTileBuffer>&, const Ref<SkiaRecordingResult>&, const IntRect& tileRect, const IntRect& dirtyRect) const;
#endif

private:
    void paintIntoGraphicsContext(const GraphicsLayer&, GraphicsContext&, const IntRect&, bool contentsOpaque, float contentsScale) const;
    RefPtr<SkiaGPUAtlas> createAtlas(const SkiaImageAtlasLayout&, AtlasUploadCondition&);
    bool tryReuseCachedAtlases(SkiaRecordingResult&, unsigned fingerprint);

    sk_sp<GrContextThreadSafeProxy> m_threadSafeGrContext;
    const RefPtr<WorkQueue> m_uploadWorkQueue;
    unsigned m_cachedImageFingerprint { 0 };
    Vector<Ref<SkiaGPUAtlas>> m_cachedGPUAtlases;
};

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS) && USE(SKIA)
