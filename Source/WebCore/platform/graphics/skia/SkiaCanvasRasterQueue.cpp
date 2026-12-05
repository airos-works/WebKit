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

#include "config.h"
#include "SkiaCanvasRasterQueue.h"

#if USE(SKIA) && USE(SUMMIT)

#include "GLContext.h"
#include "GLFence.h"
#include "PlatformDisplay.h"
#include "SkiaShaderSamplingSummit.h"
#include "SkiaUtilities.h"
#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
#include "CoordinatedPlatformLayerBuffer.h"
#include "CoordinatedPlatformLayerBufferRGB.h"
#include "IntSize.h"
#endif
#include <cstdlib>
#include <array>
#include <atomic>
#include <cstring>
#include <wtf/NeverDestroyed.h>
#include <wtf/Vector.h>
#include <wtf/WorkQueue.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkColorSpace.h>
#include <skia/core/SkImageInfo.h>
#include <skia/core/SkPicture.h>
#include <skia/core/SkShader.h>
#include <skia/core/SkSurface.h>
#include <skia/utils/SkNWayCanvas.h>
#include <skia/gpu/ganesh/GrContextThreadSafeProxy.h>
#include <skia/gpu/ganesh/GrDirectContext.h>
#include <skia/gpu/ganesh/SkImageGanesh.h>
#include <skia/gpu/ganesh/gl/GrGLBackendSurface.h>
#include <skia/private/chromium/GrPromiseImageTexture.h>
#include <skia/private/chromium/SkImageChromium.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {
namespace SkiaCanvasRasterQueue {

bool isEnabled()
{
    static const bool enabled = [] {
        // On by default. Speedometer's chart suites: Find N2 12-17 % faster
        // (Chart.js 25-35 %, the whole benchmark ~4 %); X399 (NVK through
        // zink, TextureMapper) 8.47 -> 10.85 (Chart.js -24 %, Perf-Dashboard
        // -38 %). A thread without a GPU context falls back to the main
        // thread's. SUMMIT_CANVAS_RASTER_THREAD=0 turns it off.
        if (const char* value = std::getenv("SUMMIT_CANVAS_RASTER_THREAD"))
            return !std::strcmp(value, "1");
        return true;
    }();
    return enabled;
}

static WorkQueue& queue()
{
    static NeverDestroyed<Ref<WorkQueue>> queue = WorkQueue::create("CanvasRaster"_s, WorkQueue::QOS::UserInteractive);
    return queue.get();
}

static std::atomic<unsigned> s_contextGeneration;

static GrDirectContext* currentContext()
{
    auto& display = PlatformDisplay::sharedDisplay();
    // SUMMIT_CANVAS_RASTER_LOSE_AFTER=N (a test): the raster thread's context
    // is marked lost at its Nth task, as a GPU reset loses it (and the
    // contexts it shares objects with).
    static const unsigned loseAfter = [] {
        const char* value = std::getenv("SUMMIT_CANVAS_RASTER_LOSE_AFTER");
        return value ? static_cast<unsigned>(std::strtoul(value, nullptr, 10)) : 0u;
    }();
    static unsigned tasks;
    if (loseAfter && ++tasks == loseAfter) {
        if (auto* context = display.skiaGLContext()) {
            WTFLogAlways("Summit canvas: marking the raster thread's GL context lost (SUMMIT_CANVAS_RASTER_LOSE_AFTER)");
            context->resourceState().markLost();
        }
    }
    // skiaGLContext() replaces a lost context with a new one.
    auto* glContext = display.skiaGLContext();
    if (!glContext || !glContext->makeContextCurrent())
        return nullptr;
    auto* grContext = display.skiaGrContext();
    // The raster thread's only: held so that a new context is never at the
    // address of the one before.
    static NeverDestroyed<sk_sp<GrDirectContext>> s_lastContext;
    if (grContext && grContext != s_lastContext.get().get()) {
        if (s_lastContext.get())
            s_contextGeneration.fetch_add(1);
        s_lastContext.get() = sk_ref_sp(grContext);
    }
    return grContext;
}

unsigned contextGeneration()
{
    return s_contextGeneration.load();
}

GrDirectContext* contextForSurface(SkSurface& surface, GrDirectContext* grContext)
{
    if (!grContext || grContext->abandoned() || surface.recordingContext() != grContext)
        return nullptr;
    return grContext;
}

void dispatch(Function<void(GrDirectContext*)>&& function)
{
    queue().dispatch([function = WTF::move(function)]() mutable {
        function(currentContext());
    });
}

void dispatchSync(Function<void(GrDirectContext*)>&& function)
{
    queue().dispatchSync([&function] {
        function(currentContext());
    });
}

} // namespace SkiaCanvasRasterQueue

SkiaCanvasRasterFrame::~SkiaCanvasRasterFrame()
{
    Locker locker { m_lock };
    if (m_image)
        SkiaCanvasRasterQueue::release(WTF::move(m_image));
}

void SkiaCanvasRasterFrame::complete(sk_sp<SkImage>&& image, std::unique_ptr<GLFence>&& fence)
{
    GrBackendTexture texture;
    if (image && !SkImages::GetBackendTextureFromImage(image.get(), &texture, false))
        image = nullptr;

    Locker locker { m_lock };
    m_image = WTF::move(image);
    m_texture = m_image ? texture : GrBackendTexture();
    m_fence = WTF::move(fence);
    m_completed = true;
    m_condition.notifyAll();
}

GrBackendTexture SkiaCanvasRasterFrame::waitForTexture(std::unique_ptr<GLFence>& fence)
{
    Locker locker { m_lock };
    // A frame is drawn within milliseconds of being posted; a raster thread
    // that does not answer in two seconds gets the frame left out rather
    // than the compositor stopped.
    m_condition.waitFor(m_lock, 2_s, [this]() WTF_REQUIRES_LOCK(m_lock) {
        return m_completed;
    });
    if (!m_completed)
        return { };
    fence = WTF::move(m_fence);
    return m_texture;
}

namespace {

class RasterReplayCanvas final : public SkNWayCanvas {
public:
    RasterReplayCanvas(SkCanvas& target, GrDirectContext* grContext)
        : SkNWayCanvas(target.imageInfo().width(), target.imageInfo().height())
        , m_grContext(grContext)
    {
        addCanvas(&target);
    }

private:
    // Null when the image can be drawn as it is.
    sk_sp<SkImage> borrowed(const SkImage* image)
    {
        if (!image || !image->isTextureBacked() || !m_grContext || image->isValid(m_grContext->asRecorder()))
            return nullptr;
        return SkiaUtilities::rewrapImageForContext(m_grContext, *image);
    }

    void onDrawImage2(const SkImage* image, SkScalar x, SkScalar y, const SkSamplingOptions& sampling, const SkPaint* paint) override
    {
        auto image2 = borrowed(image);
        SkNWayCanvas::onDrawImage2(image2 ? image2.get() : image, x, y, sampling, paint);
    }

    void onDrawImageRect2(const SkImage* image, const SkRect& src, const SkRect& dst, const SkSamplingOptions& sampling, const SkPaint* paint, SrcRectConstraint constraint) override
    {
        auto image2 = borrowed(image);
        SkNWayCanvas::onDrawImageRect2(image2 ? image2.get() : image, src, dst, sampling, paint, constraint);
    }

    void onDrawImageLattice2(const SkImage* image, const Lattice& lattice, const SkRect& dst, SkFilterMode filter, const SkPaint* paint) override
    {
        auto image2 = borrowed(image);
        SkNWayCanvas::onDrawImageLattice2(image2 ? image2.get() : image, lattice, dst, filter, paint);
    }

    void onDrawAtlas2(const SkImage* image, const SkRSXform xform[], const SkRect src[], const SkColor colors[], int count, SkBlendMode mode, const SkSamplingOptions& sampling, const SkRect* cull, const SkPaint* paint) override
    {
        auto image2 = borrowed(image);
        SkNWayCanvas::onDrawAtlas2(image2 ? image2.get() : image, xform, src, colors, count, mode, sampling, cull, paint);
    }

    void onDrawEdgeAAImageSet2(const ImageSetEntry set[], int count, const SkPoint dstClips[], const SkMatrix preViewMatrices[], const SkSamplingOptions& sampling, const SkPaint* paint, SrcRectConstraint constraint) override
    {
        Vector<ImageSetEntry> entries(std::span { set, static_cast<size_t>(count) });
        for (auto& entry : entries) {
            if (auto image2 = borrowed(entry.fImage.get()))
                entry.fImage = WTF::move(image2);
        }
        SkNWayCanvas::onDrawEdgeAAImageSet2(entries.span().data(), count, dstClips, preViewMatrices, sampling, paint, constraint);
    }

    // A pattern of a GPU image (createPattern() of another canvas), with the
    // sampling it was made with.
    sk_sp<SkShader> borrowedShader(const SkShader* shader)
    {
        SkMatrix localMatrix;
        std::array<SkTileMode, 2> modes;
        auto* image = shader ? shader->isAImage(&localMatrix, modes.data()) : nullptr;
        auto image2 = borrowed(image);
        return image2 ? image2->makeShader(modes[0], modes[1], imageShaderSamplingSummit(shader), &localMatrix) : nullptr;
    }

    const SkPaint& paintFor(const SkPaint& paint, SkPaint& storage)
    {
        auto shader = borrowedShader(paint.getShader());
        if (!shader)
            return paint;
        storage = paint;
        storage.setShader(WTF::move(shader));
        return storage;
    }

    void onDrawPaint(const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawPaint(paintFor(paint, storage)); }
    void onDrawBehind(const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawBehind(paintFor(paint, storage)); }
    void onDrawRect(const SkRect& rect, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawRect(rect, paintFor(paint, storage)); }
    void onDrawRRect(const SkRRect& rrect, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawRRect(rrect, paintFor(paint, storage)); }
    void onDrawDRRect(const SkRRect& outer, const SkRRect& inner, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawDRRect(outer, inner, paintFor(paint, storage)); }
    void onDrawOval(const SkRect& rect, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawOval(rect, paintFor(paint, storage)); }
    void onDrawArc(const SkRect& rect, SkScalar start, SkScalar sweep, bool useCenter, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawArc(rect, start, sweep, useCenter, paintFor(paint, storage)); }
    void onDrawPath(const SkPath& path, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawPath(path, paintFor(paint, storage)); }
    void onDrawRegion(const SkRegion& region, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawRegion(region, paintFor(paint, storage)); }
    void onDrawPoints(PointMode mode, size_t count, const SkPoint points[], const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawPoints(mode, count, points, paintFor(paint, storage)); }
    void onDrawTextBlob(const SkTextBlob* blob, SkScalar x, SkScalar y, const SkPaint& paint) override { SkPaint storage; SkNWayCanvas::onDrawTextBlob(blob, x, y, paintFor(paint, storage)); }
    void onClipShader(sk_sp<SkShader> shader, SkClipOp op) override
    {
        auto shader2 = borrowedShader(shader.get());
        SkNWayCanvas::onClipShader(shader2 ? WTF::move(shader2) : WTF::move(shader), op);
    }

    GrDirectContext* m_grContext;
};

} // namespace

void replaySkiaCanvasPicture(const SkPicture& picture, SkCanvas& surfaceCanvas, GrDirectContext* grContext)
{
    RasterReplayCanvas canvas(surfaceCanvas, grContext);
    picture.playback(&canvas);
}

struct SkiaCanvasRasterPromise {
    Ref<SkiaCanvasRasterFrame> frame;
};

sk_sp<SkImage> createSkiaCanvasRasterPromiseImage(Ref<SkiaCanvasRasterFrame>&& frame, const SkImageInfo& imageInfo, const sk_sp<GrContextThreadSafeProxy>& threadSafeGrContext)
{
    if (!threadSafeGrContext)
        return nullptr;

    auto backendFormat = threadSafeGrContext->defaultBackendFormat(imageInfo.colorType(), GrRenderable::kYes);
    if (!backendFormat.isValid())
        return nullptr;

    auto* promise = new SkiaCanvasRasterPromise { WTF::move(frame) };
    return SkImages::PromiseTextureFrom(threadSafeGrContext, backendFormat, imageInfo.dimensions(), skgpu::Mipmapped::kNo,
        kTopLeft_GrSurfaceOrigin, imageInfo.colorType(), imageInfo.alphaType(), imageInfo.refColorSpace(),
        +[](void* userData) -> sk_sp<GrPromiseImageTexture> {
            auto& promise = *static_cast<SkiaCanvasRasterPromise*>(userData);
            std::unique_ptr<GLFence> fence;
            auto texture = promise.frame->waitForTexture(fence);
            if (!texture.isValid())
                return nullptr;
            // The compositor's context is current: it waits on the GPU for
            // the raster thread's drawing, not on the CPU.
            if (fence)
                fence->serverWait();
            return GrPromiseImageTexture::Make(texture);
        },
        +[](void* userData) {
            delete static_cast<SkiaCanvasRasterPromise*>(userData);
        }, promise);
}

#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
namespace {

class CanvasRasterLayerBuffer final : public CoordinatedPlatformLayerBuffer {
public:
    CanvasRasterLayerBuffer(Ref<SkiaCanvasRasterFrame>&& frame, const IntSize& size, OptionSet<TextureMapperFlags> flags)
        : CoordinatedPlatformLayerBuffer(Type::RGB, size, flags, nullptr)
        , m_frame(WTF::move(frame))
    {
    }

private:
    // Compositor thread: the raster thread's texture, once it drew the frame.
    bool ensureBuffer()
    {
        if (m_buffer)
            return true;
        if (m_failed)
            return false;
        std::unique_ptr<GLFence> fence;
        auto texture = m_frame->waitForTexture(fence);
        GrGLTextureInfo textureInfo;
        if (!texture.isValid() || !GrBackendTextures::GetGLTextureInfo(texture, &textureInfo)) {
            m_failed = true;
            return false;
        }
        m_buffer = CoordinatedPlatformLayerBufferRGB::create(textureInfo.fID, m_size, m_flags, WTF::move(fence));
        return !!m_buffer;
    }

    void paintToTextureMapper(TextureMapper& textureMapper, const FloatRect& targetRect, const TransformationMatrix& modelViewMatrix, float opacity) override
    {
        if (ensureBuffer())
            m_buffer->paintToTextureMapper(textureMapper, targetRect, modelViewMatrix, opacity);
    }

#if USE(SUMMIT)
    bool coversTargetOpaquelyHaiku() override
    {
        return !m_flags.contains(TextureMapperFlags::ShouldBlend) && ensureBuffer() && m_buffer->coversTargetOpaquelyHaiku();
    }
    void prepareForPaintingHaiku() override { ensureBuffer(); }
    bool isImmutableHaiku() const override { return true; }
#endif

    Ref<SkiaCanvasRasterFrame> m_frame;
    std::unique_ptr<CoordinatedPlatformLayerBuffer> m_buffer;
    bool m_failed { false };
};

} // namespace

std::unique_ptr<CoordinatedPlatformLayerBuffer> createSkiaCanvasRasterLayerBuffer(Ref<SkiaCanvasRasterFrame>&& frame, const IntSize& size, bool hasAlpha)
{
    OptionSet<TextureMapperFlags> flags;
    if (hasAlpha)
        flags.add(TextureMapperFlags::ShouldBlend);
    return makeUnique<CanvasRasterLayerBuffer>(WTF::move(frame), size, flags);
}
#endif

sk_sp<SkImage> borrowSkiaCanvasRasterImage(sk_sp<SkImage>&& rasterImage, const GrBackendTexture& texture, GrDirectContext* mainThreadContext)
{
    if (!rasterImage)
        return nullptr;
    if (!texture.isValid() || !mainThreadContext) {
        SkiaCanvasRasterQueue::release(WTF::move(rasterImage));
        return nullptr;
    }

    auto colorType = rasterImage->colorType();
    auto alphaType = rasterImage->alphaType();
    auto colorSpace = rasterImage->refColorSpace();
    auto* keep = new sk_sp<SkImage>(WTF::move(rasterImage));
    return SkImages::BorrowTextureFrom(mainThreadContext, texture, kTopLeft_GrSurfaceOrigin, colorType, alphaType, WTF::move(colorSpace),
        +[](void* userData) {
            std::unique_ptr<sk_sp<SkImage>> kept(static_cast<sk_sp<SkImage>*>(userData));
            SkiaCanvasRasterQueue::release(WTF::move(*kept));
        }, keep);
}

} // namespace WebCore

#endif // USE(SKIA) && USE(SUMMIT)
