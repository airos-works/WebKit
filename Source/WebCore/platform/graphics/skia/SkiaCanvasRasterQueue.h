/*
 * Copyright (C) 2026 air/OS contributors.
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

#if USE(SKIA) && USE(SUMMIT)

#include <memory>
#include <wtf/Condition.h>
#include <wtf/Function.h>
#include <wtf/Lock.h>
#include <wtf/ThreadSafeRefCounted.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkImage.h>
#include <skia/gpu/ganesh/GrBackendSurface.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

class GrContextThreadSafeProxy;
class GrDirectContext;
class SkCanvas;
class SkPicture;
class SkSurface;
struct SkImageInfo;

namespace WebCore {

class GLFence;
class IntSize;
#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
class CoordinatedPlatformLayerBuffer;
#endif

// The canvas raster thread (summit#307): accelerated 2D canvases are drawn
// there, in a Skia GL context of its own, as Chrome draws them in its GPU
// process. The web process's main thread only records what a script draws;
// replaying the recording into the canvas's GPU surface and submitting it,
// which took 15 to 40 % of the main thread in Speedometer's chart suites,
// happen here while the main thread goes on.
namespace SkiaCanvasRasterQueue {

// On by default; SUMMIT_CANVAS_RASTER_THREAD=0 turns it off.
bool isEnabled();

// The function runs on the raster thread with its Skia GL context current;
// it gets that context's GrDirectContext, or null when there is none.
void dispatch(Function<void(GrDirectContext*)>&&);
void dispatchSync(Function<void(GrDirectContext*)>&&);

// Goes up each time the raster thread's context is replaced (its GL context
// was lost: a GPU reset, a driver restart). Surfaces of the context before
// are dead: their canvases make new ones (summit#307).
unsigned contextGeneration();

// The context a function was given, when the surface is of it; else null
// (the surface is of a lost context: nothing can be drawn into it).
GrDirectContext* contextForSurface(SkSurface&, GrDirectContext*);

// Lets go of GPU objects of the raster thread's context on that thread (a
// Ganesh object may only die on the thread of its context).
template<typename T> void release(T&& object)
{
    dispatch([object = std::forward<T>(object)](GrDirectContext*) mutable {
        object = { };
    });
}

} // namespace SkiaCanvasRasterQueue

// One frame of a canvas for the compositor: the raster thread completes it
// with an image of the canvas (in the raster thread's context) and a fence
// for its drawing; the compositor waits for it when it draws the frame.
class SkiaCanvasRasterFrame final : public ThreadSafeRefCounted<SkiaCanvasRasterFrame> {
public:
    static Ref<SkiaCanvasRasterFrame> create() { return adoptRef(*new SkiaCanvasRasterFrame); }
    ~SkiaCanvasRasterFrame();

    // Raster thread. A null image: the frame could not be drawn.
    void complete(sk_sp<SkImage>&&, std::unique_ptr<GLFence>&&);

    // Any thread: waits for complete(), then gives the texture (invalid when
    // the frame failed) and, the first time, the fence to wait for.
    GrBackendTexture waitForTexture(std::unique_ptr<GLFence>&);

private:
    SkiaCanvasRasterFrame() = default;

    Lock m_lock;
    Condition m_condition;
    bool m_completed WTF_GUARDED_BY_LOCK(m_lock) { false };
    sk_sp<SkImage> m_image WTF_GUARDED_BY_LOCK(m_lock);
    GrBackendTexture m_texture WTF_GUARDED_BY_LOCK(m_lock);
    std::unique_ptr<GLFence> m_fence WTF_GUARDED_BY_LOCK(m_lock);
};

// Plays a canvas's recording into its surface on the raster thread. GPU
// images that the main thread recorded (another canvas, a video frame) are
// textures of its context: they are borrowed in the raster thread's.
void replaySkiaCanvasPicture(const SkPicture&, SkCanvas& surfaceCanvas, GrDirectContext*);

// The compositor's image of a frame that the raster thread may still be
// drawing: Skia asks for its texture only when the compositor draws it.
sk_sp<SkImage> createSkiaCanvasRasterPromiseImage(Ref<SkiaCanvasRasterFrame>&&, const SkImageInfo&, const sk_sp<GrContextThreadSafeProxy>&);

#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
// The same for TextureMapper (air/OS): a layer buffer that waits for the
// frame when the compositor first paints it, then paints its texture.
std::unique_ptr<CoordinatedPlatformLayerBuffer> createSkiaCanvasRasterLayerBuffer(Ref<SkiaCanvasRasterFrame>&&, const IntSize&, bool hasAlpha);
#endif

// The main thread's image of the raster thread's image (already finished on
// the GPU): the same texture, borrowed in the main thread's context; the
// raster thread's image is let go of on its thread when this one goes.
sk_sp<SkImage> borrowSkiaCanvasRasterImage(sk_sp<SkImage>&& rasterImage, const GrBackendTexture&, GrDirectContext* mainThreadContext);

} // namespace WebCore

#endif // USE(SKIA) && USE(SUMMIT)
