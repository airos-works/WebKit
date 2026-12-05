/*
 * Copyright (C) 2025 Apple Inc. All rights reserved.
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
#include "LargestContentfulPaintData.h"

#include "CachedImage.h"
#include "ContainerNodeInlines.h"
#include "DocumentView.h"
#include "ElementInlines.h"
#include "FloatQuad.h"
#include "LargestContentfulPaint.h"
#include "LegacyRenderSVGImage.h"
#include "LocalDOMWindow.h"
#include "LocalFrameView.h"
#include "Logging.h"
#include "Page.h"
#include "Performance.h"
#include "RenderBlockFlow.h"
#include "RenderBox.h"
#include "RenderElementInlines.h"
#include "RenderLayer.h"
#include "RenderLayerInlines.h"
#include "RenderLineBreak.h"
#include "RenderObjectInlines.h"
#include "RenderReplaced.h"
#include "RenderSVGImage.h"
#include "RenderText.h"
#include "RenderView.h"
#include <wtf/Borrow.h>
#include <wtf/CheckedRef.h>
#include <wtf/Ref.h>
#include <wtf/text/TextStream.h>

#if USE(SUMMIT)
#include <cstdlib>
#include <wtf/HashMap.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/SetForScope.h>
#endif

namespace WebCore {

WTF_MAKE_STRUCT_TZONE_ALLOCATED_IMPL(ElementLargestContentfulPaintData);
WTF_MAKE_TZONE_ALLOCATED_IMPL(LargestContentfulPaintData);

#if USE(SUMMIT)
// WebKit makes an LCP entry in the rendering update after the one whose paint drew the element (painting
// only records it and asks for another update), and stamped it with that later update's time. That update
// waits for the compositor to finish the painted frame and then for the main thread: on a page whose
// scripts keep it busy, hundreds of milliseconds after the paint, so the entry said the element appeared
// that much later than it did. The paint timing spec stamps it with the time of the update that painted
// it; Firefox uses that paint's time, Chrome the time the frame was presented. The time of the first paint
// that recorded a candidate since the last entries were made is kept here (the header is included widely,
// so not as a member) and becomes the entries' render time, as first contentful paint's is the update's.
// SUMMIT_LCP_PAINT_TIME=present uses the time the compositor finished that frame instead (as Chrome; the
// frame goes to the screen as it finishes), =0 the later update's time as before; SUMMIT_LCP_TRACE=1
// prints each candidate with all three.
enum class SummitLCPTime : uint8_t { NextUpdate, Paint, Presentation };
static SummitLCPTime summitLCPTime()
{
    static SummitLCPTime mode = [] {
        const char* value = std::getenv("SUMMIT_LCP_PAINT_TIME");
        if (value && !strcmp(value, "0"))
            return SummitLCPTime::NextUpdate;
        if (value && !strcmp(value, "present"))
            return SummitLCPTime::Presentation;
        return SummitLCPTime::Paint;
    }();
    return mode;
}

static bool summitLCPTrace()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_LCP_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}

struct SummitFirstPaint {
    MonotonicTime time;
    const Page* page { nullptr };
};

static HashMap<const LargestContentfulPaintData*, SummitFirstPaint>& summitFirstPaints()
{
    static NeverDestroyed<HashMap<const LargestContentfulPaintData*, SummitFirstPaint>> paints;
    return paints;
}

// When the compositor last finished a frame of each page (WebKit's LayerTreeHost reports it).
static HashMap<const Page*, MonotonicTime>& summitCompositeTimes()
{
    static NeverDestroyed<HashMap<const Page*, MonotonicTime>> times;
    return times;
}

void summitFrameCompositedHaiku(const Page&, MonotonicTime);
void summitFrameCompositedHaiku(const Page& page, MonotonicTime time)
{
    summitCompositeTimes().set(&page, time);
}

static void summitNotePaint(const LargestContentfulPaintData& data, const Element& element)
{
    summitFirstPaints().add(&data, SummitFirstPaint { MonotonicTime::now(), element.document().page() });
}

// Set while generateLargestContentfulPaintEntry() makes entries for the paints of one update: the time
// they get, and for SUMMIT_LCP_TRACE when they were painted and when that frame was composited.
static std::optional<MonotonicTime> s_summitBatchPaintTime;
static std::optional<MonotonicTime> s_summitBatchPaintedAt;
static std::optional<MonotonicTime> s_summitBatchPresentedAt;

LargestContentfulPaintData::LargestContentfulPaintData() = default;
LargestContentfulPaintData::~LargestContentfulPaintData()
{
    summitFirstPaints().remove(this);
}
#else
LargestContentfulPaintData::LargestContentfulPaintData() = default;
LargestContentfulPaintData::~LargestContentfulPaintData() = default;
#endif

// https://w3c.github.io/paint-timing/#exposed-for-paint-timing
bool LargestContentfulPaintData::isExposedForPaintTiming(const Element& element)
{
    if (!protect(element.document())->isFullyActive())
        return false;

    if (!element.isInDocumentTree()) // Also checks isConnected().
        return false;

    return true;
}

// https://w3c.github.io/largest-contentful-paint/#largest-contentful-paint-candidate
bool LargestContentfulPaintData::isEligibleForLargestContentfulPaint(const Element& element, float effectiveVisualArea)
{
    auto* renderer = element.renderer();
    if (!renderer)
        return false;

    if (renderer->style().isEffectivelyTransparent())
        return false;

    // FIXME: Need to implement the response length vs. image size logic: webkit.org/b/299558.
    UNUSED_PARAM(effectiveVisualArea);
    return true;
}

bool LargestContentfulPaintData::canCompareWithLargestPaintArea(const Element& element)
{
    auto* renderer = element.renderer();
    if (!renderer)
        return false;

    auto* layer = renderer->enclosingLayer();
    if (!layer)
        return false;

    // An ancestor transform may scale the rect.
    if (layer->isTransformed() || layer->hasTransformedAncestor())
        return false;

    // Other properties like clipping on ancestors can only ever shrink the area, so it's safe to compare.
    return true;
}

// https://w3c.github.io/largest-contentful-paint/#sec-effective-visual-size
std::optional<float> LargestContentfulPaintData::effectiveVisualArea(const Element& element, CachedImage* image, FloatRect imageLocalRect, FloatRect intersectionRect, FloatSize viewportSize)
{
    RefPtr frameView = element.document().view();
    if (!frameView)
        return { };

    auto area = intersectionRect.area();
    if (area >= viewportSize.area())
        return { };

    if (image) {
        CheckedPtr renderer = element.renderer();
        if (!renderer)
            return { };

        auto absoluteContentRect = renderer->localToAbsoluteQuad(FloatRect(imageLocalRect)).boundingBox();

        auto intersectingContentRect = intersection(absoluteContentRect, intersectionRect);
        area = intersectingContentRect.area();

        auto naturalDimensions = image->naturalDimensions();
        auto naturalArea = naturalDimensions.width.value_or(0) * naturalDimensions.height.value_or(0);
        if (!naturalArea)
            return { };

        auto scaleFactor = absoluteContentRect.area() / naturalArea;
        if (scaleFactor > 1)
            area /= scaleFactor;

        return area;
    }

    return area;
}

// https://w3c.github.io/largest-contentful-paint/#sec-add-lcp-entry
void LargestContentfulPaintData::potentiallyAddLargestContentfulPaintEntry(Element& element, CachedImage* image, FloatRect imageLocalRect, FloatRect intersectionRect, MonotonicTime loadTime, DOMHighResTimeStamp paintTimestamp, std::optional<FloatSize>& viewportSize)
{
    if (!image) {
        // For text we have to accumulate rectangles for a single element from possibly multiple text boxes, so we can only mark an element as being in the content set after all the painting is done.
        ASSERT(!element.isInLargestContentfulPaintTextContentSet());
        element.setInLargestContentfulPaintTextContentSet();
    }

    LOG_WITH_STREAM(LargestContentfulPaint, stream << "LargestContentfulPaintData " << this << " potentiallyAddLargestContentfulPaintEntry() " << element << " image " << (image ? image->url().string() : emptyString()) << " rect " << intersectionRect);

    if (intersectionRect.isEmpty())
        return;

    if (canCompareWithLargestPaintArea(element) && intersectionRect.area() <= m_largestPaintArea)
        return;

    Ref document = element.document();
    RefPtr window = document->window();
    if (!window)
        return;

    RefPtr view = document->view();
    if (!view)
        return;

    // The spec talks about trusted scroll events, but the intent is to detect user scrolls: https://github.com/w3c/largest-contentful-paint/issues/105
    if ((view->wasEverScrolledExplicitlyByUser() || window->hasDispatchedInputEvent()))
        return;

    if (!viewportSize)
        viewportSize = FloatSize { view->visualViewportRect().size() };

    auto elementArea = effectiveVisualArea(element, image, imageLocalRect, intersectionRect, *viewportSize);
    if (!elementArea)
        return;

    if (*elementArea <= m_largestPaintArea) {
        LOG_WITH_STREAM(LargestContentfulPaint, stream << " element area " << elementArea << " less than LCP " << m_largestPaintArea);
        return;
    }

    if (!isEligibleForLargestContentfulPaint(element, *elementArea))
        return;

    m_largestPaintArea = *elementArea;

#if USE(SUMMIT)
    DOMHighResTimeStamp updateTimestamp = paintTimestamp;
    if (s_summitBatchPaintTime) {
        // An image is not painted before it loaded.
        auto paintTime = image ? std::max(*s_summitBatchPaintTime, loadTime) : *s_summitBatchPaintTime;
        paintTimestamp = std::min(paintTimestamp, protect(window->performance())->relativeTimeFromTimeOriginInReducedResolution(paintTime));
    }
    if (summitLCPTrace() && element.document().frame() && element.document().frame()->isMainFrame()) {
        Ref performance = window->performance();
        auto at = [&](std::optional<MonotonicTime> time) {
            return time ? performance->relativeTimeFromTimeOriginInReducedResolution(*time) : -1.0;
        };
        WTFLogAlways("Summit LCP: candidate %s size %.0f painted at %.0f ms, presented at %.0f ms, update at %.0f ms, reported %.0f ms%s%s\n",
            makeUTF8CString(element.tagName()).legacyCStringPointer(), m_largestPaintArea, at(s_summitBatchPaintedAt), at(s_summitBatchPresentedAt),
            updateTimestamp, paintTimestamp, image ? " image " : "",
            image ? makeUTF8CString(image->url().string().substring(std::max(image->url().string().length(), 60u) - 60)).legacyCStringPointer() : "");
    }
#endif

    Ref pendingEntry = LargestContentfulPaint::create(0);
    pendingEntry->setElement(&element);
    pendingEntry->setSize(std::round<unsigned>(m_largestPaintArea));

    if (image) {
        pendingEntry->setURLString(image->url().string());
        auto loadTimestamp = protect(window->performance())->relativeTimeFromTimeOriginInReducedResolution(loadTime);
        pendingEntry->setLoadTime(loadTimestamp);

        // FIXME: Adopt ReducedResolutionSeconds: webkit.org/b/316824.
        auto reduceResolution = [](Seconds value, Seconds resolution) {
            return Seconds(std::floor(value.value() / resolution.value()) * resolution.value());
        };

        // https://w3c.github.io/largest-contentful-paint/#sec-report-largest-contentful-paint coarsens renderTime to 4ms for images.
        static constexpr auto renderTimeSecondsResolution = 4_ms;
        auto coarseRenderTimestamp = reduceResolution(Seconds::fromMilliseconds(paintTimestamp), renderTimeSecondsResolution).milliseconds();
        // Rounding down can place the paint before the already exposed image load time.
        pendingEntry->setRenderTime(std::max(loadTimestamp, coarseRenderTimestamp));
    } else
        pendingEntry->setRenderTime(paintTimestamp);

    if (element.hasID())
        pendingEntry->setID(element.getIdAttribute().string());

    LOG_WITH_STREAM(LargestContentfulPaint, stream << " making new entry for " << element << " image " << (image ? image->url().string() : emptyString()) << " id " << pendingEntry->id() <<
        ": entry size " << pendingEntry->size() << ", loadTime " << pendingEntry->loadTime() << ", renderTime " << pendingEntry->renderTime());

    m_pendingEntry = RefPtr { WTF::move(pendingEntry) };
}

// https://w3c.github.io/largest-contentful-paint/#sec-report-largest-contentful-paint
RefPtr<LargestContentfulPaint> LargestContentfulPaintData::generateLargestContentfulPaintEntry(DOMHighResTimeStamp paintTimestamp)
{
    std::optional<FloatSize> viewportSize;
#if USE(SUMMIT)
    std::optional<MonotonicTime> paintedAt;
    std::optional<MonotonicTime> presentedAt;
    if (auto firstPaint = summitFirstPaints().take(this); firstPaint.page) {
        paintedAt = firstPaint.time;
        // The update that makes these entries starts only once the compositor has finished the frame
        // with that paint, so the page's last finished frame is that one if it came after the paint.
        auto composited = summitCompositeTimes().getOptional(firstPaint.page);
        if (composited && *composited >= firstPaint.time)
            presentedAt = *composited;
    }
    std::optional<MonotonicTime> stamp;
    if (summitLCPTime() == SummitLCPTime::Paint)
        stamp = paintedAt;
    else if (summitLCPTime() == SummitLCPTime::Presentation)
        stamp = presentedAt ? presentedAt : paintedAt;
    SetForScope batchPaintTime(s_summitBatchPaintTime, stamp);
    SetForScope batchPaintedAt(s_summitBatchPaintedAt, paintedAt);
    SetForScope batchPresentedAt(s_summitBatchPresentedAt, presentedAt);
#endif

    auto imageRecords = std::exchange(m_pendingImageRecords, { });
    for (auto [weakElement, imageList] : imageRecords) {
        RefPtr element = weakElement;
        if (!element)
            continue;

        auto& lcpData = element->ensureLargestContentfulPaintData();

        // FIXME: This is doing multiple localToAbsolute on the same element, but multiple images per element is rare.
        for (auto weakImage : imageList) {
            RefPtr image = weakImage;
            if (!image)
                continue;
            auto findIndex = lcpData.imageData.findIf([&](auto& value) {
                return image == value.image;
            });
            if (findIndex == notFound)
                continue;

            Borrow borrowedImageData = lcpData.imageData;
            auto& imageData = borrowedImageData[findIndex];
            if (imageData.rect.isEmpty())
                continue;

            auto intersectionRect = computeViewportIntersectionRect(*element, imageData.rect);
            auto loadTimeSeconds = imageData.loadTime ? *imageData.loadTime : MonotonicTime::now();
            potentiallyAddLargestContentfulPaintEntry(*element, image.get(), imageData.rect, intersectionRect, loadTimeSeconds, paintTimestamp, viewportSize);
        }
    }

    auto textRecords = std::exchange(m_paintedTextRecords, { });
    for (RefPtr element : textRecords) {
        if (!element)
            continue;

        auto rect = element->ensureLargestContentfulPaintData().accumulatedTextRect;
        if (canCompareWithLargestPaintArea(*element) && rect.area() <= m_largestPaintArea)
            continue;

        auto intersectionRect = computeViewportIntersectionRect(*element, rect);
        potentiallyAddLargestContentfulPaintEntry(*element, nullptr, { }, intersectionRect, { }, paintTimestamp, viewportSize);
    }

    m_haveNewCandidate = false;
    return std::exchange(m_pendingEntry, nullptr);
}

FloatRect LargestContentfulPaintData::computeViewportIntersectionRect(Element& element, FloatRect localRect)
{
    RefPtr frameView = element.document().view();
    if (!frameView)
        return { };

    CheckedPtr targetRenderer = element.renderer();
    if (!targetRenderer)
        return { };

    auto clippedBounds = targetRenderer->computeClippedRectInContentCoordinates(LayoutRect { localRect });
    if (!clippedBounds)
        return { };

    auto intersectionRect = frameView->layoutViewportRect();
    intersectionRect.edgeInclusiveIntersect(*clippedBounds);
    return intersectionRect;
}

FloatRect LargestContentfulPaintData::computeViewportIntersectionRectForTextContainer(Element& element, const WeakHashSet<Text, WeakPtrImplWithEventTargetData>& textNodes)
{
    RefPtr frameView = element.document().view();
    if (!frameView)
        return { };

    CheckedPtr rootRenderer = frameView->renderView();
    auto layoutViewport = frameView->layoutViewportRect();

    IntRect absoluteTextBounds;
    for (RefPtr node : textNodes) {
        if (!node)
            continue;

        CheckedPtr renderer = node->renderer();
        if (!renderer)
            continue;

        if (renderer->isSkippedContent())
            continue;

        static constexpr bool useTransforms = true;
        auto absoluteBounds = renderer->absoluteBoundingBoxRect(useTransforms);
        absoluteTextBounds.unite(absoluteBounds);
    }

    auto intersectionRect = layoutViewport;
    intersectionRect.edgeInclusiveIntersect(absoluteTextBounds);

    return intersectionRect;
}

void LargestContentfulPaintData::didLoadImage(Element& element, CachedImage* image)
{
    if (!image)
        return;

    // `loadTime` isn't interesting for a data URI, so let's avoid the overhead of tracking it.
    if (image->url().protocolIsData())
        return;

    LOG_WITH_STREAM(LargestContentfulPaint, stream << "LargestContentfulPaintData " << this << " didLoadImage() " << element << " image " << (image ? image->url().string() : emptyString()));

    auto& lcpData = element.ensureLargestContentfulPaintData();
    auto findIndex = lcpData.imageData.findIf([&](auto& value) {
        return image == value.image;
    });

    if (findIndex != notFound && lcpData.imageData[findIndex].inContentSet)
        return;

    if (!isExposedForPaintTiming(element))
        return;

    auto now = MonotonicTime::now();
    if (findIndex == notFound) {
        auto imageData = PerElementImageData { *image, { }, now };
        lcpData.imageData.append(WTF::move(imageData));
    } else
        lcpData.imageData[findIndex].loadTime = now;
}

void LargestContentfulPaintData::didPaintImage(Element& element, CachedImage* image, FloatRect localRect)
{
    LOG_WITH_STREAM(LargestContentfulPaint, stream << "LargestContentfulPaintData " << this << " didPaintImage() " << element << " image " << (image ? image->url().string() : emptyString()) << " localRect " << localRect);

    if (!image)
        return;

    auto& lcpData = element.ensureLargestContentfulPaintData();
    auto findIndex = lcpData.imageData.findIf([&](auto& value) {
        return image == value.image;
    });

    if (findIndex == notFound) {
        findIndex = lcpData.imageData.size();
        auto imageData = PerElementImageData { *image, { }, MonotonicTime::now() };
        lcpData.imageData.append(WTF::move(imageData));
    }

    Borrow borrowedImageData = lcpData.imageData;
    auto& imageData = borrowedImageData[findIndex];
    if (imageData.inContentSet)
        return;

    imageData.inContentSet = true;

    if (localRect.isEmpty())
        return;

    if (canCompareWithLargestPaintArea(element) && localRect.area() <= m_largestPaintArea)
        return;

    if (!isExposedForPaintTiming(element))
        return;

    if (!imageData.loadTime)
        imageData.loadTime = MonotonicTime::now();

    if (localRect.area() > imageData.rect.area())
        imageData.rect = localRect;

    m_pendingImageRecords.ensure(element, [] {
        return Vector<WeakPtr<CachedImage>> { };
    }).iterator->value.append(*image);
#if USE(SUMMIT)
    summitNotePaint(*this, element);
#endif

    scheduleRenderingUpdateIfNecessary(element);
}

void LargestContentfulPaintData::didPaintText(const RenderBlockFlow& formattingContextRoot, FloatRect localRect, bool isOnlyTextBoxForElement)
{
    if (localRect.isEmpty())
        return;

    auto& renderBlockFlow = const_cast<RenderBlockFlow&>(formattingContextRoot);
    // https://w3c.github.io/paint-timing/#sec-modifications-dom says to get the containing block.
    CheckedPtr<RenderBoxModelObject> containingBlock = &renderBlockFlow;
    if (containingBlock->isAnonymous()) {
        CheckedPtr ancestor = containingBlock->firstNonAnonymousAncestor();
        if (CheckedPtr ancestorBlock = dynamicDowncast<RenderBlock>(ancestor.get()))
            containingBlock = ancestorBlock;
        else
            containingBlock = containingBlock->containingBlock();
    }

    if (!containingBlock)
        return;

    RefPtr element = containingBlock->element();
    if (!element)
        return;

    if (element->isInLargestContentfulPaintTextContentSet())
        return;

    if (isOnlyTextBoxForElement && canCompareWithLargestPaintArea(*element) && localRect.area() <= m_largestPaintArea)
        return;

    if (!isExposedForPaintTiming(*element))
        return;

    if (containingBlock != &formattingContextRoot)
        localRect = formattingContextRoot.localToContainerQuad({ localRect }, containingBlock.get()).boundingBox();

    element->ensureLargestContentfulPaintData().accumulatedTextRect.unite(localRect);

    m_paintedTextRecords.add(*element);
#if USE(SUMMIT)
    summitNotePaint(*this, *element);
#endif

    scheduleRenderingUpdateIfNecessary(*element);
}

void LargestContentfulPaintData::scheduleRenderingUpdateIfNecessary(Element& element)
{
    if (m_haveNewCandidate)
        return;

    m_haveNewCandidate = true;
    if (RefPtr page = element.document().page())
        page->scheduleRenderingUpdate(RenderingUpdateStep::PaintTiming);
}

} // namespace WebCore
