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

#if USE(SKIA)

#include "GraphicsContext.h"
#include "SkiaRecordingResult.h"
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkCanvas.h>
#include <skia/core/SkImage.h>
#include <skia/core/SkPath.h>
#include <skia/effects/SkDashPathEffect.h>
#include <skia/gpu/ganesh/GrContextThreadSafeProxy.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <wtf/CompletionHandler.h>
#include <wtf/HashMap.h>

class SkSurface;

namespace WebCore {

class Pattern;
class SkiaImageAtlasLayoutBuilder;
struct SkiaRecordingData;

class WEBCORE_EXPORT GraphicsContextSkia final : public GraphicsContext {
    friend class ImageBufferSkiaAcceleratedBackend;
public:
    GraphicsContextSkia(SkCanvas&, RenderingMode, RenderingPurpose, CompletionHandler<void()>&& = nullptr);
    virtual ~GraphicsContextSkia();

    bool hasPlatformContext() const final;
    SkCanvas* platformContext() const final;

    const ColorSpace& colorSpace() const final;

    enum class RecordingMode : uint8_t { Tile, Canvas, Scrollbar };
    void beginRecording(RecordingMode, const sk_sp<GrContextThreadSafeProxy>& = nullptr);
    SkiaRecordingData endRecording();

    void replayStateOnCanvas(SkCanvas&) const;
#if USE(SUMMIT)
    // Whether the recording since the last call drew GPU images of this
    // thread's context (summit#307).
    bool takeRecordedTextureImages() { return std::exchange(m_recordedTextureImages, false); }
#endif

    void setLineCap(LineCap) final;
    void setLineDash(const DashArray&, float) final;
    void setLineJoin(LineJoin) final;
    void setMiterLimit(float) final;

    using GraphicsContext::fillRect;
    void fillRect(const FloatRect&, RequiresClipToRect = RequiresClipToRect::Yes) final;
    void fillRect(const FloatRect&, const Color&) final;
    void fillRect(const FloatRect&, const Gradient&, const AffineTransform&, RequiresClipToRect = RequiresClipToRect::Yes) final;
    void fillRoundedRectImpl(const FloatRoundedRect&, const Color&) final;
    void fillRectWithRoundedHole(const FloatRect&, const FloatRoundedRect&, const Color&) final;
    void fillPath(const Path&) final;
    void strokeRect(const FloatRect&, float) final;
    void strokePath(const Path&) final;
    void clearRect(const FloatRect&) final;

    void drawNativeImage(const NativeImage&, const FloatRect&, const FloatRect&, RasterDrawingOptions) final;
    void drawPattern(const NativeImage&, const FloatRect& destRect, const FloatRect& srcRect, const AffineTransform&, const FloatPoint& phase, const FloatSize& spacing, RasterDrawingOptions) final;
    void drawRect(const FloatRect&, float) final;
    void drawLine(const FloatPoint&, const FloatPoint&) final;
    void drawLinesForText(const FloatPoint&, float thickness, std::span<const FloatSegment>, bool isPrinting, bool doubleLines, StrokeStyle) final;
    void drawDotsForDocumentMarker(const FloatRect&, DocumentMarkerLineStyle) final;
    void drawEllipse(const FloatRect&) final;

    void drawFocusRing(const Path&, float outlineWidth, const Color&, float zoomFactor) final;
    void drawFocusRing(const Vector<FloatRect>&, float outlineWidth, const Color&, float zoomFactor) final;

    void save(GraphicsContextState::Purpose = GraphicsContextState::Purpose::SaveRestore) final;
    bool restore(GraphicsContextState::Purpose = GraphicsContextState::Purpose::SaveRestore) final;

    void translate(float, float) final;
    void rotate(float) final;
    using GraphicsContext::scale;
    void scale(const FloatSize&) final;
    void concatCTM(const AffineTransform&) final;
    void setCTM(const AffineTransform&) final;
    AffineTransform getCTM(GraphicsContext::IncludeDeviceScale) const final;

    void beginTransparencyLayer(float) final;
    void beginTransparencyLayer(CompositeOperator, BlendMode) final;
    void endTransparencyLayer() final;

    void resetClip() final;
    void clip(const FloatRect&) final;
    void clipOut(const FloatRect&) final;
    void clipOut(const Path&) final;
    void clipPath(const Path&, WindRule) final;
    void clipTransformedPath(const AffineTransform&, const Path&, WindRule) final;
    IntRect clipBounds() const final;
    void clipToNativeImage(const NativeImage&, const FloatRect&) final;

    RenderingMode renderingMode() const final;

    SkPaint createFillPaint() const;
    SkPaint createStrokePaint() const;

    void drawSkiaText(const sk_sp<SkTextBlob>&, SkScalar, SkScalar, bool, bool);

private:
    enum class ContextMode : uint8_t {
        PaintingMode,
        TileRecordingMode,
        CanvasRecordingMode,
        ScrollbarRecordingMode
    };

    bool makeGLContextCurrentIfNeeded() const;
#if USE(TEXTURE_MAPPER)
    void trackAcceleratedRenderingFenceIfNeeded(const sk_sp<SkImage>&, GrDirectContext*);
    void trackAcceleratedRenderingFenceIfNeeded(const Pattern&);
#endif
    sk_sp<SkImage> imageForCurrentThread(const sk_sp<SkImage>&) const;

    void setupFillSource(SkPaint&);
    void setupStrokeSource(SkPaint&);

    void saveLayer(float, CompositeMode);
    void restoreLayer();

    enum class ShadowStyle : uint8_t { Outset, Inset };
    sk_sp<SkImageFilter> createDropShadowFilterIfNeeded(ShadowStyle) const;
    // What a shadow is cast by. A shape filled or stroked with one colour
    // (rectangles, paths, rounded rectangles, text) casts its coverage, which a
    // blur mask filter draws directly: Skia has analytic blurs for rectangles
    // and rounded rectangles and needs no offscreen layer for any shape. Other
    // content (images, gradients, patterns) goes through a drop shadow filter.
    enum class ShadowSource : uint8_t { Content, SolidShape };
    bool drawOutsetShadow(SkPaint&, NOESCAPE const Function<void(const SkPaint&)>&, ShadowSource = ShadowSource::Content);
    std::optional<bool> drawOutsetShadowWithMaskFilter(const SkPaint&, NOESCAPE const Function<void(const SkPaint&)>&);

    void pushSkiaState();
    void popSkiaState();

    // Summit (#285): fill and stroke paints for a solid color, reused while the state they
    // are built from is unchanged. Patterns and gradients are built per draw as before.
    SkPaint fillPaintForCurrentState();
    SkPaint strokePaintForCurrentState();

    void drawSkiaRect(const SkRect&, SkPaint&);
    void drawSkiaPath(const SkPath&, SkPaint&);
    bool drawPathAsSingleElement(const Path&, SkPaint&);

    struct ClipRecord {
        enum class Type : uint8_t {
            Rect,
            Path,
            Shader
        };

        Type type { Type::Rect };
        SkMatrix matrix;
        SkClipOp op { SkClipOp::kIntersect };
        bool antialias { false };
        SkRect rect;
        SkPath path;
        sk_sp<SkShader> shader;
    };

    struct SkiaState {
        // Stroke properties (saved/restored across all frames).
        struct {
            SkScalar miter { SkFloatToScalar(4) };
            SkPaint::Cap cap { SkPaint::kButt_Cap };
            SkPaint::Join join { SkPaint::kMiter_Join };
            sk_sp<SkPathEffect> dash;
        } stroke;

        // Layer-specific (only meaningful when isLayer is true).
        bool isLayer { false };
        std::optional<CompositeMode> compositeMode;
        float alpha { 1.0f };

        // State replay (only populated when m_enableStateReplayTracking).
        SkMatrix matrix;
        std::optional<SkRect> layerBounds;
        std::optional<SkPaint> layerPaint;
        Vector<ClipRecord> clips;
    };

    void recordClipIfNeeded(ClipRecord&&);

#if USE(SUMMIT)
    // A canvas recording drew a GPU image of this thread's context: the canvas
    // raster thread (summit#307) must wait for this context's drawing of it.
    mutable bool m_recordedTextureImages { false };
#endif
    SkCanvas& m_canvas;
    ContextMode m_contextMode { ContextMode::PaintingMode };
    RenderingMode m_renderingMode { RenderingMode::Accelerated };
    RenderingPurpose m_renderingPurpose { RenderingPurpose::Unspecified };
    CompletionHandler<void()> m_destroyNotify;
    SkiaState m_skiaState;
    Vector<SkiaState, 1> m_skiaStateStack;

    struct SolidPaintCache {
        SkPaint paint;
        Color color;
        float alpha { 0 };
        SkBlendMode blendMode { SkBlendMode::kSrcOver };
        bool antialias { false };
        bool valid { false };
        // Stroke only.
        SkScalar width { 0 };
        SkScalar miter { 0 };
        SkPaint::Cap cap { SkPaint::kButt_Cap };
        SkPaint::Join join { SkPaint::kMiter_Join };
        sk_sp<SkPathEffect> dash;
    };
    SolidPaintCache m_solidFillPaint;
    SolidPaintCache m_solidStrokePaint;
    sk_sp<GrContextThreadSafeProxy> m_threadSafeGrContext;
#if USE(TEXTURE_MAPPER)
    SkiaImageToFenceMap m_imageToFenceMap;
#endif
    bool m_enableStateReplayTracking : 1 { false };
    std::unique_ptr<SkiaImageAtlasLayoutBuilder> m_atlasLayoutBuilder;
    const ColorSpace m_colorSpace;
};

} // namespace WebCore

#endif // USE(SKIA)
