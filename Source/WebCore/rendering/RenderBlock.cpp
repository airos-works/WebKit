/*
 * Copyright (C) 1999 Lars Knoll (knoll@kde.org)
 *           (C) 1999 Antti Koivisto (koivisto@kde.org)
 *           (C) 2007 David Smith (catfish.man@gmail.com)
 * Copyright (C) 2003-2025 Apple Inc. All rights reserved.
 * Copyright (C) Research In Motion Limited 2010. All rights reserved.
 * Copyright (C) 2026 Samuel Weinig <sam@webkit.org>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * along with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#include "config.h"
#include "RenderBlock.h"

#include "AXObjectCache.h"
#include "BlockHitTester.h"
#include "BlockPainter.h"
#include "BorderShapePainter.h"
#include "BoxDecorationPainter.h"
#include "ContainerNodeInlines.h"
#include "Editor.h"
#include "Element.h"
#include "ElementInlines.h"
#include "EventRegion.h"
#include "FlexFormattingUtils.h"
#include "FloatQuad.h"
#include "FontCascadeInlines.h"
#include "FrameSelection.h"
#include "GraphicsContext.h"
#include "HTMLNames.h"
#include "HTMLTextFormControlElement.h"
#include "HitTestLocation.h"
#include "HitTestResult.h"
#include "ImageBuffer.h"
#include "InlineIteratorInlineBox.h"
#include "LayoutIntegrationLineLayout.h"
#include "LayoutRepainter.h"
#include "LayoutScope.h"
#include "LocalFrame.h"
#include "LocalFrameView.h"
#include "Logging.h"
#include "LogicalSelectionOffsetCachesInlines.h"
#include "MaskPainter.h"
#include "MotionPath.h"
#include "OutlinePainter.h"
#include "Page.h"
#include "PaintInfo.h"
#include "PaintInfoInlines.h"
#include "PositionedLayoutConstraints.h"
#include "RelayoutScopeForScrollbarChange.h"
#include "RenderBlockFlow.h"
#include "RenderBlockFlowInlines.h"
#include "RenderBlockInlines.h"
#include "RenderBoxFragmentInfo.h"
#include "RenderBoxInlines.h"
#include "RenderButton.h"
#include "RenderChildIterator.h"
#include "RenderDeprecatedFlexibleBox.h"
#include "RenderElementInlines.h"
#include "RenderElementStyleInlines.h"
#include "RenderFlexibleBox.h"
#include "RenderFragmentedFlow.h"
#include "RenderGrid.h"
#include "RenderIterator.h"
#include "RenderLayer.h"
#include "RenderLayerScrollableArea.h"
#include "RenderLayoutState.h"
#include "RenderMenuList.h"
#include "RenderObjectInlines.h"
#include "RenderReplaced.h"
#include "RenderTableCell.h"
#include "RenderTextControl.h"
#include "RenderTextFragment.h"
#include "RenderTheme.h"
#include "RenderTreeBuilder.h"
#include "RenderTreePosition.h"
#include "RenderView.h"
#include "ScrollbarUpdateScope.h"
#include "Settings.h"
#include "ShadowRoot.h"
#include "ShapeOutsideInfo.h"
#include "StyleContainmentCheckerInlines.h"
#include "StyleDocumentScope.h"
#include "StylePrimitiveNumericTypes+Evaluation.h"
#include "StylePrimitiveNumericTypes+EvaluationMinimum.h"
#include "TextUtil.h"
#include "TransformState.h"
#include <wtf/HexNumber.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/HashSet.h>
#include <wtf/MonotonicTime.h>
#include <wtf/WallTime.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/SetForScope.h>
#include <wtf/StackStats.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/TextStream.h>

namespace WebCore {

using namespace HTMLNames;
using namespace WTF::Unicode;

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderBlock);

struct SameSizeAsRenderBlock : public RenderBox {
};

static_assert(sizeof(RenderBlock) == sizeof(SameSizeAsRenderBlock), "RenderBlock should stay small");

using TrackedDescendantsMap = SingleThreadWeakHashMap<const RenderBlock, std::unique_ptr<TrackedRendererListHashSet>>;
using TrackedContainerMap = SingleThreadWeakHashMap<const RenderBox, SingleThreadWeakHashSet<const RenderBlock>>;

static TrackedDescendantsMap* percentHeightDescendantsMap;
static TrackedContainerMap* percentHeightContainerMap;

static void insertIntoTrackedRendererMaps(const RenderBlock& container, RenderBox& descendant)
{
    if (!percentHeightDescendantsMap) {
        percentHeightDescendantsMap = new TrackedDescendantsMap;
        percentHeightContainerMap = new TrackedContainerMap;
    }
    
    auto& descendantSet = percentHeightDescendantsMap->ensure(container, [] {
        return makeUnique<TrackedRendererListHashSet>();
    }).iterator->value;

    bool added = descendantSet->add(descendant).isNewEntry;
    if (!added) {
#if ASSERT_ENABLED
        auto it = percentHeightContainerMap->find(descendant);
        ASSERT(it != percentHeightContainerMap->end());
        ASSERT(it->value.contains(container));
#endif
        return;
    }
    
    auto& containerSet = percentHeightContainerMap->add(descendant, SingleThreadWeakHashSet<const RenderBlock>()).iterator->value;
    ASSERT(!containerSet.contains(container));
    containerSet.add(container);
}

static void removeFromTrackedRendererMaps(RenderBox& descendant)
{
    if (!percentHeightDescendantsMap)
        return;
    
    auto containerSet = percentHeightContainerMap->take(descendant);
    for (auto& container : containerSet) {
        // FIXME: Disabling this assert temporarily until we fix the layout
        // bugs associated with positioned objects not properly cleared from
        // their ancestor chain before being moved. See webkit bug 93766.
        // ASSERT(descendant->isDescendantOf(container));
        auto descendantsMapIterator = percentHeightDescendantsMap->find(container);
        ASSERT(descendantsMapIterator != percentHeightDescendantsMap->end());
        if (descendantsMapIterator == percentHeightDescendantsMap->end())
            continue;
        auto& descendantSet = descendantsMapIterator->value;
        ASSERT(descendantSet->contains(descendant));
        descendantSet->remove(descendant);
        if (descendantSet->computeIsEmpty())
            percentHeightDescendantsMap->remove(descendantsMapIterator);
    }
}

// Allocated only when some of these fields have non-default values

struct RenderBlockRareData {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(RenderBlockRareData);
    WTF_MAKE_NONCOPYABLE(RenderBlockRareData);
public:
    RenderBlockRareData()
    {
    }

    LayoutUnit m_paginationStrut;
    LayoutUnit m_pageLogicalOffset;
    LayoutUnit m_intrinsicBorderForFieldset;
    LayoutUnit m_intrinsicMarginBeforeForFieldset;
    
    std::optional<SingleThreadWeakPtr<RenderFragmentedFlow>> m_enclosingFragmentedFlow;
};

using RenderBlockRareDataMap = SingleThreadWeakHashMap<const RenderBlock, std::unique_ptr<RenderBlockRareData>>;
static RenderBlockRareDataMap* gRareDataMap;

RenderBlock::RenderBlock(Type type, Element& element, UniqueRef<Style::ComputedStyle>&& style, OptionSet<TypeFlag> baseTypeFlags, TypeSpecificFlags typeSpecificFlags)
    : RenderBox(type, element, WTF::move(style), baseTypeFlags | TypeFlag::IsRenderBlock, typeSpecificFlags)
{
    ASSERT(isRenderBlock());
}

RenderBlock::RenderBlock(Type type, Document& document, UniqueRef<Style::ComputedStyle>&& style, OptionSet<TypeFlag> baseTypeFlags, TypeSpecificFlags typeSpecificFlags)
    : RenderBox(type, document, WTF::move(style), baseTypeFlags | TypeFlag::IsRenderBlock, typeSpecificFlags)
{
    ASSERT(isRenderBlock());
}

RenderBlock::~RenderBlock()
{
    // Blocks can be added to gRareDataMap during willBeDestroyed(), so this code can't move there.
    if (renderBlockHasRareData())
        gRareDataMap->remove(*this);

    // Do not add any more code here. Add it to willBeDestroyed() instead.
}

void RenderBlock::styleWillChange(Style::Difference diff, const Style::ComputedStyle& newStyle)
{
    CheckedPtr oldStyle = hasInitializedStyle() ? &style() : nullptr;
    setBlockLevelReplacedOrAtomicInline(newStyle.display().isInlineType());
    if (oldStyle) {
        if (isLegend() && oldStyle->floating() == Float::None && newStyle.floating() != Float::None)
            setIsExcludedFromNormalLayout(false);
    }
    RenderBox::styleWillChange(diff, newStyle);
}

bool RenderBlock::scrollbarWidthDidChange(const Style::ComputedStyle& oldStyle, const Style::ComputedStyle& newStyle, ScrollbarOrientation orientation)
{
    return (orientation == ScrollbarOrientation::Vertical ? includeVerticalScrollbarSize() : includeHorizontalScrollbarSize()) && oldStyle.scrollbarWidth() != newStyle.scrollbarWidth();
}

bool RenderBlock::contentBoxLogicalWidthChanged(const Style::ComputedStyle& oldStyle, const Style::ComputedStyle& newStyle)
{
    if (newStyle.writingMode().isHorizontal()) {
        return Style::effectiveBorderWidths(oldStyle).left() != Style::effectiveBorderWidths(newStyle).left()
            || Style::effectiveBorderWidths(oldStyle).right() != Style::effectiveBorderWidths(newStyle).right()
            || oldStyle.paddingLeft() != newStyle.paddingLeft()
            || oldStyle.paddingRight() != newStyle.paddingRight()
            || scrollbarWidthDidChange(oldStyle, newStyle, ScrollbarOrientation::Vertical);
    }

    return Style::effectiveBorderWidths(oldStyle).top() != Style::effectiveBorderWidths(newStyle).top()
        || Style::effectiveBorderWidths(oldStyle).bottom() != Style::effectiveBorderWidths(newStyle).bottom()
        || oldStyle.paddingTop() != newStyle.paddingTop()
        || oldStyle.paddingBottom() != newStyle.paddingBottom()
        || scrollbarWidthDidChange(oldStyle, newStyle, ScrollbarOrientation::Horizontal);
}

bool RenderBlock::paddingBoxLogicalHeightChanged(const Style::ComputedStyle& oldStyle, const Style::ComputedStyle& newStyle)
{
    auto scrollbarHeightDidChange = [&] (auto orientation) {
        return (orientation == ScrollbarOrientation::Vertical ? includeVerticalScrollbarSize() : includeHorizontalScrollbarSize()) && oldStyle.scrollbarWidth() != newStyle.scrollbarWidth();
    };
    if (newStyle.writingMode().isHorizontal())
        return Style::effectiveBorderWidths(oldStyle).top() != Style::effectiveBorderWidths(newStyle).top() || Style::effectiveBorderWidths(oldStyle).bottom() != Style::effectiveBorderWidths(newStyle).bottom() || scrollbarHeightDidChange(ScrollbarOrientation::Horizontal);
    return Style::effectiveBorderWidths(oldStyle).left() != Style::effectiveBorderWidths(newStyle).left() || Style::effectiveBorderWidths(oldStyle).right() != Style::effectiveBorderWidths(newStyle).right() || scrollbarHeightDidChange(ScrollbarOrientation::Vertical);
}

void RenderBlock::styleDidChange(Style::Difference diff, const Style::ComputedStyle* oldStyle)
{
    RenderBox::styleDidChange(diff, oldStyle);

    if (oldStyle)
        adjustFragmentedFlowStateOnContainingBlockChangeIfNeeded(*oldStyle, protect(style()));

    propagateStyleToAnonymousChildren(StylePropagationType::BlockAndRubyChildren);

    // It's possible for our border/padding to change, but for the overall logical width of the block to
    // end up being the same. We keep track of this change so in layoutBlock, we can know to set relayoutChildren=true.
    if (oldStyle && diff == Style::DifferenceResult::Layout && needsLayout()) {
        // Out-of-flow boxes anchored to the padding box.
        CheckedRef newStyle = style();
        if (contentBoxLogicalWidthChanged(*oldStyle, newStyle) || (outOfFlowBoxes() && paddingBoxLogicalHeightChanged(*oldStyle, newStyle)))
            setShouldForceRelayoutChildren(true);
    }
}

bool RenderBlock::childrenPreventSelfCollapsing() const
{
    // Whether or not we collapse is dependent on whether all our normal flow children
    // are also self-collapsing.
    for (RenderBox* child = firstChildBox(); child; child = child->nextSiblingBox()) {
        if (child->isFloatingOrOutOfFlowPositioned())
            continue;
        if (!child->isSelfCollapsingBlock())
            return true;
    }
    return false;
}

bool RenderBlock::isSelfCollapsingBlock() const
{
    // We are not self-collapsing if we
    // (a) have a non-zero height according to layout (an optimization to avoid wasting time)
    // (b) are a table,
    // (c) have border/padding,
    // (d) have a min-height
    // (e) have specified that one of our margins can't collapse using a CSS extension

    if (isOutOfFlowPositioned())
        return false;

    auto minHeightIsPositive = [&] {
        return WTF::switchOn(style().logicalMinHeight(),
            [](const Style::MinimumSize::Fixed& fixedValue) {
                return fixedValue.isPositive();
            },
            [&](const Style::MinimumSize::Percentage& percentageValue) {
                return percentageValue.isPositive();
            },
            [&](const Style::PreferredSize::Calc&) {
                return true;
            },
            [&](const Style::PreferredSize::CalcSize&) {
                return true;
            },
            [](const CSS::Keyword::Stretch&) {
                return true;
            },
            [](const CSS::Keyword::WebkitFillAvailable&) {
                return true;
            },
            [](const auto&) {
                return false;
            }
        );
    };

    auto heightIsZeroOrAuto = [&] {
        auto handleNonZeroPercentageOrCalc = [&] {
            // While in quirks mode there's always a fixed height ancestor to resolve percent value against (ICB),
            // in standards mode we can only use the containing block.
            if (document().inQuirksMode())
                return false;
            CheckedPtr containingBlock = this->containingBlock();
            if (!containingBlock) {
                ASSERT_NOT_REACHED();
                return false;
            }
            return is<RenderView>(*containingBlock) || !containingBlock->style().logicalHeight().isFixed();
        };

        return WTF::switchOn(style().logicalHeight(),
            [&](const Style::PreferredSize::Fixed& fixedValue) {
                return fixedValue.isZero();
            },
            [&](const Style::PreferredSize::Percentage& percentageValue) {
                if (percentageValue.isZero())
                    return true;
                return handleNonZeroPercentageOrCalc();
            },
            [&](const Style::PreferredSize::Calc&) {
                return handleNonZeroPercentageOrCalc();
            },
            [&](const Style::PreferredSize::CalcSize&) {
                return handleNonZeroPercentageOrCalc();
            },
            [](const CSS::Keyword::Auto&) {
                return true;
            },
// FIXME(GCC): Can be removed on Aug 9th, 2026 or later.
#if COMPILER(GCC) && (__GNUC__ < 13)
            [](auto const&) {
                return false;
            }
#else
            [](CSS::SpecificKeyword auto const&) {
                return false;
            }
#endif
        );
    };

    if (logicalHeight() > 0 || isRenderTable() || borderAndPaddingLogicalHeight() || minHeightIsPositive())
        return false;

    if (heightIsZeroOrAuto()) {
        // If the height is 0 or auto, then whether or not we are a self-collapsing block depends
        // on whether we have content that is all self-collapsing or not.
        return !createsNewFormattingContext() && !childrenPreventSelfCollapsing();
    }

    return false;
}

void RenderBlock::beginUpdateScrollInfoAfterLayoutTransaction()
{
    ++protect(view().frameView().layoutContext())->updateScrollInfoAfterLayoutTransaction().nestedCount;
}

void RenderBlock::endAndCommitUpdateScrollInfoAfterLayoutTransaction()
{
    auto* transaction = view().frameView().layoutContext().updateScrollInfoAfterLayoutTransactionIfExists();
    ASSERT(transaction);
    if (--transaction->nestedCount)
        return;

    // Calling RenderLayer::updateScrollInfoAfterLayout() may cause its associated block to layout again and
    // updates its scroll info (i.e. call RenderBlock::updateScrollInfoAfterLayout()). We decrement the nestedCount first
    // so that all subsequent calls to RenderBlock::updateScrollInfoAfterLayout() are dispatched immediately.
    // That is, to ensure that such subsequent calls aren't added to |transaction| while we are processing it.
    auto blocksToUpdate = copyToVector(transaction->blocks);
    transaction->blocks.clear();

    for (CheckedPtr block : blocksToUpdate) {
        if (block->hasControlClip() && block->hasRenderOverflow())
            block->clearLayoutOverflow();
        if (block->hasNonVisibleOverflow())
            RelayoutScopeForScrollbarChange relayoutScope { *block, InOverflowRelayout::No };

        // The scrollbar relayout above may have re-dirtied out-of-flow descendants of ancestor containing blocks
        // (e.g. via prepareOutOfFlowBoxForPositionedLayout). Process them now since those containing blocks have
        // already completed their own layoutOutOfFlowBoxes pass.
        for (CheckedPtr ancestor = block->parent(); ancestor && ancestor != this; ancestor = ancestor->parent()) {
            CheckedPtr renderBlock = dynamicDowncast<RenderBlock>(*ancestor);
            if (!renderBlock || !renderBlock->outOfFlowChildNeedsLayout())
                continue;
            renderBlock->layoutOutOfFlowBoxes(RelayoutChildren::No);
        }
    }
}

NODELETE static inline bool isDelayingUpdateScrollInfoAfterLayout(const RenderBlock& renderer)
{
    auto* transaction = renderer.view().frameView().layoutContext().updateScrollInfoAfterLayoutTransactionIfExists();
    // FIXME: https://bugs.webkit.org/show_bug.cgi?id=97937
    // Workaround for now. We cannot delay the scroll info for overflow
    // for items with opposite writing directions, as the contents needs
    // to overflow in that direction
    return transaction && transaction->nestedCount && !renderer.writingMode().isBlockFlipped() && !renderer.scrollbarChangesMayAffectFlexBaseline();
};

std::optional<ScrollbarUpdateScope> RenderBlock::updateScrollInfoAfterLayout()
{
    auto hasNonVisibleOverflow = this->hasNonVisibleOverflow();

    if (isDelayingUpdateScrollInfoAfterLayout(*this)) {
        auto shouldUpdate = hasNonVisibleOverflow || hasControlClip();
        if (shouldUpdate) {
            view().frameView().layoutContext().updateScrollInfoAfterLayoutTransactionIfExists()->blocks.add(*this);
            return { };
        }
    }

    if (hasNonVisibleOverflow) {
        if (CheckedPtr layer = this->layer())
            return layer->updateScrollInfoAfterLayout();
    }

    return { };
}

void RenderBlock::relayoutRenderBlockForScrollbarChange(RenderBlock& block)
{
    auto relayout = [&] {
        if (block.sizesLogicalWidthToFitContent())
            block.invalidateContentLogicalWidths();
        block.setNeedsLayout(MarkingBehavior::OnlyThis);
        auto scope = LayoutScope { block, InOverflowRelayout::Yes };
        block.layoutBlock(RelayoutChildren::Yes);
    };

    auto scrollbarSpace = [&] { return LayoutSize { block.verticalScrollbarWidth(), block.horizontalScrollbarHeight() }; };
    auto spaceBeforeLayout = scrollbarSpace();
    relayout();
    // The first scrollbar can reduce the scrollport enough to introduce a scrollbar
    // on the other axis. Lay out with the final scrollport before returning.
    if (scrollbarSpace() != spaceBeforeLayout)
        relayout();
}

static EnumSet<LogicalBoxAxis> sizesAffectedByScrollbarsForSubtreeRoot(const RenderBlock& renderBlock, const LocalFrameViewLayoutContext& layoutContext)
{
    if (renderBlock.isRenderView())
        return { };

    // FIXME: This list contains content that should be supported
    // but need additional invesigation to get working correctly.
    auto isSupportedForDescendantTracking = [&] {
        if (renderBlock.writingMode().computedTextDirection() == TextDirection::RTL)
            return false;
        return true;
    };
    if (!isSupportedForDescendantTracking())
        return { };

    if (layoutContext.subtreeScrollbarChangesState())
        return { };

    EnumSet<LogicalBoxAxis> sizesAffected;

    CheckedRef style = renderBlock.style();
    auto& computedLogicalWidth = style->logicalWidth();
    if (!computedLogicalWidth.isFixed() && (computedLogicalWidth.isIntrinsic() || computedLogicalWidth.isMinIntrinsic() || renderBlock.sizesLogicalWidthToFitContent()))
        sizesAffected.add(LogicalBoxAxis::Inline);

    auto& computedLogicalHeight = style->logicalHeight();

    if (style->display().isFlexibleBox() && renderBlock.isBlockLevelBox() && (computedLogicalHeight.isAuto() || computedLogicalHeight.isIntrinsic()))
        sizesAffected.add(LogicalBoxAxis::Block);

    if (renderBlock.isRenderGrid() && (computedLogicalHeight.isAuto() || computedLogicalHeight.isIntrinsic()))
        sizesAffected.add(LogicalBoxAxis::Block);

    return sizesAffected;
}

NODELETE static bool canContainDescendantScrollbarChanges(const RenderBlock& renderBlock, const LocalFrameViewLayoutContext& layoutContext)
{
    return layoutContext.subtreeScrollbarChangesState().has_value() && renderBlock.style().logicalWidth().isFixed();
}

#if USE(SUMMIT)
// SUMMIT_LAYOUT_WHY_TRACE=<ms>: for each layout of the render tree that takes
// at least that long, report the blocks that were laid out although nothing in
// them needed it when the layout began (an ancestor's algorithm asked), or that
// were laid out more than once: how many, and the time in the outermost ones.
extern unsigned summitPercentHeightChainsDirtied;
extern unsigned summitPercentHeightChainsLeft;

struct SummitLayoutWhyTrace {
    struct Entry {
        unsigned layouts { 0 };
        unsigned outermost { 0 };
        double outermostMilliseconds { 0 };
    };
    bool active { false };
    HashSet<const RenderObject*> dirtyAtStart;
    HashSet<const RenderObject*> laidOut;
    HashMap<String, Entry> forced;
    unsigned forcedDepth { 0 };
    unsigned renderers { 0 };
    unsigned blockLayouts { 0 };
    unsigned forcedBlockLayouts { 0 };
    unsigned reusedItemLayouts { 0 };
    unsigned percentChainsDirtiedAtStart { 0 };
    unsigned percentChainsLeftAtStart { 0 };
    unsigned stretchedItemsKeptAtStart { 0 };
    // Renderers that needed layout at the start and had never been laid out (new ones).
    unsigned freshAtStart { 0 };
    Vector<String> freshRoots;
};

// Stretched flex items left as they were instead of measured again (summitFlexItemKeepsStretchedLayout()).
static unsigned summitStretchedItemsKept;

static SummitLayoutWhyTrace& summitLayoutWhyTrace()
{
    static NeverDestroyed<SummitLayoutWhyTrace> trace;
    return trace;
}

static double summitLayoutWhyTraceThreshold()
{
    static double threshold = [] {
        const char* value = std::getenv("SUMMIT_LAYOUT_WHY_TRACE");
        return value && *value ? std::atof(value) : -1.0;
    }();
    return threshold;
}

static String summitLayoutWhyDescription(const RenderObject& renderer)
{
    StringBuilder builder;
    builder.append(renderer.renderName());
    if (RefPtr element = dynamicDowncast<Element>(renderer.node())) {
        builder.append('<', element->localName());
        auto& classNames = element->getAttribute(HTMLNames::classAttr);
        if (!classNames.isEmpty())
            builder.append('.', StringView(classNames.string()).left(28));
        builder.append('>');
    }
    return builder.toString();
}

// SUMMIT_LAYOUT_WHY_ITEMS=<text>: with the trace on, each layout request for a
// flex or grid item whose description contains the text is logged with the
// inputs of its last layout and the present ones.
static bool summitLayoutWhyTraceFollows(const RenderObject& renderer)
{
    static const char* text = std::getenv("SUMMIT_LAYOUT_WHY_ITEMS");
    return text && *text && summitLayoutWhyDescription(renderer).contains(StringView::fromLatin1(text));
}

bool summitLayoutWhyTraceBegin(RenderElement& root)
{
    if (summitLayoutWhyTraceThreshold() < 0)
        return false;
    auto& trace = summitLayoutWhyTrace();
    if (trace.active)
        return false;
    trace = { };
    trace.active = true;
    trace.percentChainsDirtiedAtStart = summitPercentHeightChainsDirtied;
    trace.percentChainsLeftAtStart = summitPercentHeightChainsLeft;
    trace.stretchedItemsKeptAtStart = summitStretchedItemsKept;
    // Where new renderers hang: the roots of new subtrees under renderers laid out before (a subtree
    // built again, as when Reddit's feed lost and got back all its renderers, shows up here).
    HashMap<const RenderObject*, unsigned> freshRoots;
    for (const RenderObject* renderer = &root; renderer; renderer = renderer->nextInPreOrder(&root)) {
        ++trace.renderers;
        if (renderer->needsLayout()) {
            trace.dirtyAtStart.add(renderer);
            if (!renderer->everHadLayout()) {
                ++trace.freshAtStart;
                const RenderObject* subtreeRoot = renderer;
                while (subtreeRoot->parent() && !subtreeRoot->parent()->everHadLayout())
                    subtreeRoot = subtreeRoot->parent();
                freshRoots.add(subtreeRoot, 0).iterator->value++;
            }
        }
    }
    trace.freshRoots = { };
    for (auto& entry : freshRoots) {
        if (entry.value < 40)
            continue;
        auto* parent = entry.key->parent();
        trace.freshRoots.append(makeString(entry.value, ' ', summitLayoutWhyDescription(*entry.key), " in "_s, parent ? summitLayoutWhyDescription(*parent) : String("none"_s),
            parent && parent->parent() ? makeString(" in "_s, summitLayoutWhyDescription(*parent->parent())) : String()));
    }
    return true;
}

void summitLayoutWhyTraceEnd(RenderElement& root, double milliseconds)
{
    auto& trace = summitLayoutWhyTrace();
    trace.active = false;
    if (milliseconds < summitLayoutWhyTraceThreshold())
        return;
    WTFLogAlways("Summit layout why: %.1f ms root=%s renderers=%u dirty=%u blockLayouts=%u forced=%u reused=%u stretchKept=%u percentChainsMarked=%u percentChainsLeft=%u fresh=%u at=%.0f url=%s\n", milliseconds,
        makeUTF8CString(summitLayoutWhyDescription(root)).legacyCStringPointer(), trace.renderers, trace.dirtyAtStart.size() + trace.laidOut.size(), trace.blockLayouts, trace.forcedBlockLayouts, trace.reusedItemLayouts, summitStretchedItemsKept - trace.stretchedItemsKeptAtStart,
        summitPercentHeightChainsDirtied - trace.percentChainsDirtiedAtStart, summitPercentHeightChainsLeft - trace.percentChainsLeftAtStart,
        trace.freshAtStart, WallTime::now().secondsSinceEpoch().milliseconds(),
        makeUTF8CString(root.document().url().string().left(60)).legacyCStringPointer());
    unsigned listedRoots = 0;
    for (auto& freshRoot : trace.freshRoots) {
        WTFLogAlways("Summit layout why:   new subtree %s\n", makeUTF8CString(freshRoot).legacyCStringPointer());
        if (++listedRoots == 8)
            break;
    }
    Vector<std::pair<String, SummitLayoutWhyTrace::Entry>> entries;
    for (auto& entry : trace.forced)
        entries.append({ entry.key, entry.value });
    std::ranges::sort(entries, [](auto& a, auto& b) {
        return a.second.outermostMilliseconds > b.second.outermostMilliseconds;
    });
    unsigned reported = 0;
    for (auto& entry : entries) {
        WTFLogAlways("Summit layout why:   %6.1f ms outermost=%u layouts=%u %s\n", entry.second.outermostMilliseconds,
            entry.second.outermost, entry.second.layouts, makeUTF8CString(entry.first).legacyCStringPointer());
        if (++reported == 24)
            break;
    }
}

class SummitLayoutWhyTraceScope {
public:
    explicit SummitLayoutWhyTraceScope(const RenderBlock& block, ASCIILiteral reuseRefusal)
        : m_reuseRefusal(reuseRefusal)
    {
        auto& trace = summitLayoutWhyTrace();
        if (!trace.active)
            return;
        ++trace.blockLayouts;
        // Only the first layout of a block that needed one is expected.
        bool wasDirty = trace.dirtyAtStart.remove(&block);
        bool again = !trace.laidOut.add(&block).isNewEntry;
        if (wasDirty)
            return;
        m_block = &block;
        m_again = again;
        ++trace.forcedBlockLayouts;
        m_outermost = !trace.forcedDepth++;
        if (m_outermost)
            m_start = MonotonicTime::now();
    }

    ~SummitLayoutWhyTraceScope()
    {
        if (!m_block)
            return;
        auto& trace = summitLayoutWhyTrace();
        if (!trace.active)
            return;
        --trace.forcedDepth;
        auto key = makeString(m_again ? "again "_s : "clean "_s, summitLayoutWhyDescription(*m_block), " in "_s,
            m_block->parent() ? summitLayoutWhyDescription(*m_block->parent()) : String("none"_s),
            m_reuseRefusal.isNull() ? ""_s : " kept-not: "_s, m_reuseRefusal.isNull() ? ""_s : m_reuseRefusal);
        auto& entry = trace.forced.ensure(key, [] { return SummitLayoutWhyTrace::Entry { }; }).iterator->value;
        ++entry.layouts;
        if (m_outermost) {
            ++entry.outermost;
            entry.outermostMilliseconds += (MonotonicTime::now() - m_start).milliseconds();
        }
    }

private:
    const RenderBlock* m_block { nullptr };
    ASCIILiteral m_reuseRefusal;
    MonotonicTime m_start;
    bool m_again { false };
    bool m_outermost { false };
};

// Flex and grid containers lay their items out several times in one layout:
// to measure them, again with the final size, again to stretch them, and each
// time they mark the item as needing layout whether or not anything it is
// laid out from has changed. Nested, the repeats multiply: on Reddit's feed
// (a grid in a flex box in a grid, posts with galleries in them) one layout
// with about a hundred changed boxes laid blocks out 10,000 times, a gallery's
// items 14 times for each layout of the gallery, 3,600 times in all.
//
// An item's layout is therefore kept when it is asked for again with nothing
// changed: the same sizes imposed by the container as in its last layout (or
// ones that come to the same, see summitItemLayoutInputsAreEquivalent()), the
// same size left by that layout, and nothing inside the item that needs layout
// itself. The marks on the item have to be known to come from the container
// (summitSetNeedsLayoutByContainer(), summitSetChildNeedsLayoutByContainer()).
// SUMMIT_LAYOUT_REUSE=0 turns this off.
struct SummitItemLayoutInputs {
    std::optional<LayoutUnit> overridingBorderBoxLogicalWidth;
    std::optional<LayoutUnit> overridingBorderBoxLogicalHeight;
    std::optional<RenderBox::GridAreaSize> gridAreaContentLogicalWidth;
    std::optional<RenderBox::GridAreaSize> gridAreaContentLogicalHeight;
    LayoutUnit containingBlockLogicalWidth;
    LayoutUnit logicalWidth;
    LayoutUnit logicalHeight;
    bool percentHeightResolveDisabled { false };
    bool containerResolvesPercentHeights { false };
    bool containerPhaseChangesSizing { false };
    // The flex basis stood in for the item's size (while a flex container computes flex base sizes).
    bool flexBasisIsImposed { false };
    // For an item with a percentage height (or minimum or maximum height) of its own: what a
    // percentage resolves against (RenderBox::computePercentageLogicalHeight()), none when it cannot.
    std::optional<LayoutUnit> percentageHeightBase;

    bool operator==(const SummitItemLayoutInputs&) const = default;
};

struct SummitItemLayout {
    SummitItemLayoutInputs inputs;
    // The size the item took when nothing imposed one, while that is still what it would take.
    std::optional<LayoutSize> naturalLogicalSize;
};

// The inputs of the last two layouts of an item actually run (SummitItemLayout::inputs also follows kept layouts).
struct SummitItemLayoutRuns {
    WTF_DEPRECATED_MAKE_STRUCT_FAST_ALLOCATED(SummitItemLayoutRuns);
    SummitItemLayoutInputs last;
    std::optional<SummitItemLayoutInputs> before;
};

// Whether a layout from one set of inputs leaves what a layout from the other
// would. Besides equal inputs:
// - Which of its layout phases a flex container is in only decides how
//   percentage heights in the item resolve, so it does not matter to an item
//   without any.
// - Containers measure an item without imposing a size and then impose the
//   size they measured. For a block (not a flex box or a grid, whose content
//   is placed by their size) without percentage heights inside, that is the
//   layout it already has.
static bool summitItemLayoutInputsAreEquivalent(const RenderBlock& item, const SummitItemLayout& last, const SummitItemLayoutInputs& now)
{
    auto& before = last.inputs;
    if (before == now)
        return true;
    if (before.logicalWidth != now.logicalWidth || before.logicalHeight != now.logicalHeight
        || before.containingBlockLogicalWidth != now.containingBlockLogicalWidth
        || before.gridAreaContentLogicalWidth != now.gridAreaContentLogicalWidth
        || before.gridAreaContentLogicalHeight != now.gridAreaContentLogicalHeight
        || before.containerPhaseChangesSizing != now.containerPhaseChangesSizing
        || before.flexBasisIsImposed != now.flexBasisIsImposed
        || before.percentageHeightBase != now.percentageHeightBase)
        return false;

    if (item.hasPercentHeightDescendants() || item.hasRelativeLogicalHeight())
        return false;

    if (before.overridingBorderBoxLogicalWidth == now.overridingBorderBoxLogicalWidth
        && before.overridingBorderBoxLogicalHeight == now.overridingBorderBoxLogicalHeight)
        return true;

    if (!last.naturalLogicalSize || !item.isRenderBlockFlow())
        return false;
    auto naturalWidth = last.naturalLogicalSize->width();
    auto naturalHeight = last.naturalLogicalSize->height();
    return before.overridingBorderBoxLogicalWidth.value_or(naturalWidth) == now.overridingBorderBoxLogicalWidth.value_or(naturalWidth)
        && before.overridingBorderBoxLogicalHeight.value_or(naturalHeight) == now.overridingBorderBoxLogicalHeight.value_or(naturalHeight)
        && now.overridingBorderBoxLogicalWidth.value_or(naturalWidth) == now.logicalWidth
        && now.overridingBorderBoxLogicalHeight.value_or(naturalHeight) == now.logicalHeight;
}

static bool summitLayoutReuseEnabled()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_LAYOUT_REUSE");
        return !value || value[0] != '0' || value[1];
    }();
    return enabled;
}

// SUMMIT_LAYOUT_REUSE=verify lays the item out anyway and reports any box in
// it that the layout moved or resized: the kept layout would have been wrong.
static bool summitLayoutReuseVerifies()
{
    static bool verifies = [] {
        const char* value = std::getenv("SUMMIT_LAYOUT_REUSE");
        return value && !strcmp(value, "verify");
    }();
    return verifies;
}

static LayoutRect summitFrameRectInItem(const RenderBlock& item, const RenderBox& box)
{
    if (&box == &item)
        return { 0_lu, 0_lu, box.borderBoxWidth(), box.borderBoxHeight() };
    return { box.x(), box.y(), box.borderBoxWidth(), box.borderBoxHeight() };
}

static Vector<LayoutRect> summitFrameRectsInItem(const RenderBlock& item)
{
    Vector<LayoutRect> rects;
    for (const RenderObject* renderer = &item; renderer; renderer = renderer->nextInPreOrder(&item)) {
        if (auto* box = dynamicDowncast<RenderBox>(*renderer))
            rects.append(summitFrameRectInItem(item, *box));
    }
    return rects;
}

// How the last item asked about came to keep its layout, for the verification's report.
static String summitLayoutReuseContext;

static void summitReportLayoutReuseMismatch(const RenderBlock& item, const Vector<LayoutRect>& before)
{
    static unsigned verified;
    static unsigned mismatches;
    if (!(++verified % 5000))
        WTFLogAlways("Summit layout reuse: %u kept layouts verified, %u wrong\n", verified, mismatches);
    size_t index = 0;
    for (const RenderObject* renderer = &item; renderer; renderer = renderer->nextInPreOrder(&item)) {
        auto* box = dynamicDowncast<RenderBox>(*renderer);
        if (!box)
            continue;
        auto rect = summitFrameRectInItem(item, *box);
        if (index >= before.size() || before[index] != rect) {
            ++mismatches;
            auto was = index < before.size() ? before[index] : LayoutRect { };
            WTFLogAlways("Summit layout reuse MISMATCH: item %s in %s (%s; %u boxes): box %u %s was %.2f,%.2f %.2fx%.2f is %.2f,%.2f %.2fx%.2f\n",
                makeUTF8CString(summitLayoutWhyDescription(item)).legacyCStringPointer(), makeUTF8CString(summitLayoutWhyDescription(*item.parent())).legacyCStringPointer(),
                makeUTF8CString(summitLayoutReuseContext).legacyCStringPointer(), static_cast<unsigned>(before.size()),
                static_cast<unsigned>(index), makeUTF8CString(summitLayoutWhyDescription(*box)).legacyCStringPointer(),
                was.x().toFloat(), was.y().toFloat(), was.width().toFloat(), was.height().toFloat(),
                rect.x().toFloat(), rect.y().toFloat(), rect.width().toFloat(), rect.height().toFloat());
            return;
        }
        ++index;
    }
}

static SingleThreadWeakHashMap<RenderBox, SummitItemLayout>& summitItemLayouts()
{
    static NeverDestroyed<SingleThreadWeakHashMap<RenderBox, SummitItemLayout>> layouts;
    return layouts;
}

static SingleThreadWeakHashMap<RenderBox, std::unique_ptr<SummitItemLayoutRuns>>& summitItemLayoutRuns()
{
    static NeverDestroyed<SingleThreadWeakHashMap<RenderBox, std::unique_ptr<SummitItemLayoutRuns>>> runs;
    return runs;
}

static SingleThreadWeakHashSet<RenderBox>& summitItemsMarkedByContainer()
{
    static NeverDestroyed<SingleThreadWeakHashSet<RenderBox>> items;
    return items;
}

// A container marks an item for layout through these, in place of
// RenderObject::setNeedsLayout(MarkingBehavior::OnlyThis) and setChildNeedsLayout(MarkingBehavior::OnlyThis).
// Those marks are also made for changes to the item or inside it (a style
// change, a percentage height whose base changed), so an item only counts as
// marked by its container while every mark on it was made here.
static void summitNoteMarkByContainer(RenderBox& item)
{
    if (!summitLayoutReuseEnabled())
        return;
    if (!item.needsLayout() || summitItemsMarkedByContainer().contains(item))
        summitItemsMarkedByContainer().add(item);
}

static bool summitItemBoundsRepaintEnabled()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_ITEM_BOUNDS_REPAINT");
        return !value || value[0] != '0' || value[1];
    }();
    return enabled;
}

// A box that needs layout itself repaints all it holds after each of its
// layouts (LayoutRepainter, or its layer after the layout), and the blocks it
// moves rely on that. A grid or flex container marks its items so to measure
// them and again to stretch them, whether or not anything about them changed:
// on Shopify pages, whose <body> is a grid, a change anywhere in the page
// repainted the whole <main> (the whole page layer, 50,000 pixels high) twice
// in every frame of an animation, and GemPages' flex columns inside grids
// likewise (virtualhifi.com: 38 fps in a large window, with tiles repainted
// at 1.6 gigapixels a second).
//
// For a block flow that holds only blocks, or a flex box, that paints nothing
// of its own whose look depends on its geometry, and whose only such mark in
// a layout is its container's, that repaint is decided once the whole layout
// is done: if the box ends where it was before the layout and none of its
// children moved or appeared, nothing is repainted for it (what changed
// inside repaints itself, as below any box that is not laid out itself);
// otherwise all of it is, where it was and where it is. Positions during the
// layout are not final (a grid places an item after laying it out), so
// nothing is decided before. SUMMIT_ITEM_BOUNDS_REPAINT=0 turns this off.
static bool summitItemPaintsNothingOfItsOwnHaiku(const RenderElement& renderer)
{
    auto* block = dynamicDowncast<RenderBlock>(renderer);
    auto* blockFlow = dynamicDowncast<RenderBlockFlow>(renderer);
    if (!block || (!blockFlow && !is<RenderFlexibleBox>(*block)))
        return false;
    if (blockFlow && (blockFlow->childrenInline() || blockFlow->containsFloats()))
        return false;
    if (block->isAnonymous() || block->isOutOfFlowPositioned() || !block->everHadLayout())
        return false;
    auto& style = block->style();
    if (Style::hasImageInAnyLayer(style.maskLayers()) || style.border().hasVisibleBorderDecoration() || style.hasOutline() || !style.boxShadow().isNone())
        return false;
    if (!style.textDecorationLine().isNone() || style.userModify() != UserModify::ReadOnly || style.specifiesColumns())
        return false;
    if (block->hasMask() || block->hasFilter() || block->isDocumentElementRenderer() || block->isBody())
        return false;
    return true;
}

// Items without a layer: where they were before this layout.
struct SummitDeferredItemRepaintHaiku {
    SingleThreadWeakPtr<const RenderLayerModelObject> container;
    RenderObject::RepaintRects oldRects;
    bool repaintsAll { false };
};

static SingleThreadWeakHashMap<RenderBox, SummitDeferredItemRepaintHaiku>& summitDeferredItemRepaints()
{
    static NeverDestroyed<SingleThreadWeakHashMap<RenderBox, SummitDeferredItemRepaintHaiku>> items;
    return items;
}

// Items with a layer: the layer compares its bounds after the layout
// (RenderLayer's repaint after layout, summitLayerRepaintComparesBoundsOnlyHaiku()).
struct SummitLayeredItemMarkHaiku {
    SingleThreadWeakPtr<const RenderElement> renderer;
    unsigned layoutCount;
};

static Vector<SummitLayeredItemMarkHaiku>& summitLayeredItemsMarkedByContainer()
{
    static NeverDestroyed<Vector<SummitLayeredItemMarkHaiku>> items;
    return items;
}

// Items that needed layout themselves for another reason in this layout.
static SingleThreadWeakHashSet<RenderBox>& summitItemsRepaintedWholeThisLayout()
{
    static NeverDestroyed<SingleThreadWeakHashSet<RenderBox>> items;
    return items;
}

static void summitForgetLayeredItemMark(const RenderElement& renderer)
{
    summitLayeredItemsMarkedByContainer().removeAllMatching([&](auto& mark) {
        return !mark.renderer || mark.renderer.get() == &renderer;
    });
}

void summitSetNeedsLayoutByContainer(RenderBox& item)
{
    summitNoteMarkByContainer(item);
    if (summitLayoutReuseEnabled() && summitItemBoundsRepaintEnabled()) {
        auto& deferred = summitDeferredItemRepaints();
        if (item.selfNeedsLayout()) {
            // Marked for another reason (or by this container, not laid out since).
            if (!deferred.contains(item))
                summitItemsRepaintedWholeThisLayout().add(item);
        } else if (!summitItemsRepaintedWholeThisLayout().contains(item) && summitItemPaintsNothingOfItsOwnHaiku(item)) {
            if (item.hasLayer()) {
                // The mark below has the layer repaint all of it after the layout (RenderObject::setNeedsLayout()).
                if (item.layer()->repaintStatus() == RepaintStatus::NeedsNormalRepaint) {
                    summitForgetLayeredItemMark(item);
                    summitLayeredItemsMarkedByContainer().append({ item, item.view().frameView().layoutContext().layoutUpdateCount() });
                }
            } else if (!deferred.contains(item)) {
                SingleThreadWeakPtr<const RenderLayerModelObject> container = item.containerForRepaint().renderer.get();
                auto rects = item.rectsForRepaintingAfterLayout(container.get(), RepaintOutlineBounds::No);
                deferred.add(item, SummitDeferredItemRepaintHaiku { WTF::move(container), WTF::move(rects), false });
            }
        }
    }
    item.setNeedsLayout(MarkingBehavior::OnlyThis);
}

// For LayoutRepainter: the repaint after this layout of the box is left to the end of the whole layout.
bool summitItemLayoutComparesBoundsOnlyHaiku(const RenderElement& renderer)
{
    auto* box = dynamicDowncast<RenderBox>(renderer);
    return box && box->selfNeedsLayout() && summitDeferredItemRepaints().contains(*box);
}

// A child of the box moved or appeared in its layout: the box is repainted whole after all.
void summitNoteItemChildMovedHaiku(const RenderElement& renderer)
{
    auto* box = dynamicDowncast<RenderBox>(renderer);
    if (!box)
        return;
    auto& deferred = summitDeferredItemRepaints();
    if (!deferred.isEmptyIgnoringNullReferences()) {
        auto it = deferred.find(*box);
        if (it != deferred.end())
            it->value.repaintsAll = true;
    }
    if (!summitLayeredItemsMarkedByContainer().isEmpty())
        summitForgetLayeredItemMark(renderer);
}

// For the layer of a box: whether the full repaint it asks for after this
// layout came only from the mark of its container (summitSetNeedsLayoutByContainer()).
bool summitLayerRepaintComparesBoundsOnlyHaiku(const RenderElement& renderer)
{
    auto& marks = summitLayeredItemsMarkedByContainer();
    if (marks.isEmpty())
        return false;
    // Marked in the layout before the count was raised (LocalFrameViewLayoutContext::didLayout()).
    auto count = renderer.view().frameView().layoutContext().layoutUpdateCount();
    bool marked = false;
    marks.removeAllMatching([&](auto& mark) {
        if (!mark.renderer)
            return true;
        if (mark.renderer.get() != &renderer)
            return false;
        marked = count == mark.layoutCount + 1;
        return true;
    });
    return marked && summitItemPaintsNothingOfItsOwnHaiku(renderer);
}

// When the layout of the document is done.
static void summitRepaintDeferredItems()
{
    auto& deferred = summitDeferredItemRepaints();
    if (deferred.isEmptyIgnoringNullReferences()) {
        summitItemsRepaintedWholeThisLayout().clear();
        return;
    }
    auto items = WTF::move(deferred);
    for (auto [item, entry] : items) {
        SingleThreadWeakPtr<const RenderLayerModelObject> container = item.containerForRepaint().renderer.get();
        auto rects = item.rectsForRepaintingAfterLayout(container.get(), RepaintOutlineBounds::No);
        if (!entry.repaintsAll && container == entry.container && rects == entry.oldRects)
            continue;
        item.repaintUsingContainer(SingleThreadWeakPtr<const RenderLayerModelObject> { entry.container.get() }, entry.oldRects.clippedOverflowRect);
        item.repaintUsingContainer(WTF::move(container), rects.clippedOverflowRect);
    }
    summitItemsRepaintedWholeThisLayout().clear();
}

void summitSetChildNeedsLayoutByContainer(RenderBox& item)
{
    summitNoteMarkByContainer(item);
    item.setChildNeedsLayout(MarkingBehavior::OnlyThis);
}

// In RenderBlockFlow.cpp.
void summitVerifyPercentHeightChains();

static void summitVerifyStretchedItems(const RenderElement*);

// Called when a layout of the document is finished.
void summitForgetItemsMarkedByContainer()
{
    summitItemsMarkedByContainer().clear();
    summitRepaintDeferredItems();
    summitVerifyPercentHeightChains();
    summitVerifyStretchedItems(nullptr);
}

// SUMMIT_LAYOUT_REUSE_PERCENT_ITEMS=0: never keep the layout of an item with a percentage height of its own, as before.
static bool summitLayoutReuseKeepsPercentItems()
{
    static bool keeps = [] {
        const char* value = std::getenv("SUMMIT_LAYOUT_REUSE_PERCENT_ITEMS");
        return !value || value[0] != '0' || value[1];
    }();
    return keeps;
}

// An item whose height, minimum or maximum height is a percentage (or a calculation with one) and none of them
// 'stretch'. Its height then comes from its container's only through the base the percentages resolve against,
// which the inputs record (an item that fills the available height in other ways is not kept).
static bool summitItemHeightResolvesPercentage(const RenderBox& item)
{
    if (!summitLayoutReuseKeepsPercentItems())
        return false;
    auto& style = item.style();
    if (style.logicalHeight().isStretch() || style.logicalMinHeight().isStretch() || style.logicalMaxHeight().isStretch())
        return false;
    return style.logicalHeight().isPercentOrCalculated() || style.logicalMinHeight().isPercentOrCalculated() || style.logicalMaxHeight().isPercentOrCalculated();
}

static SummitItemLayoutInputs summitCurrentItemLayoutInputs(RenderBlock& item)
{
    SummitItemLayoutInputs inputs;
    inputs.overridingBorderBoxLogicalWidth = item.overridingBorderBoxLogicalWidth();
    inputs.overridingBorderBoxLogicalHeight = item.overridingBorderBoxLogicalHeight();
    inputs.gridAreaContentLogicalWidth = item.gridAreaContentLogicalWidth();
    inputs.gridAreaContentLogicalHeight = item.gridAreaContentLogicalHeight();
    inputs.containingBlockLogicalWidth = item.containingBlockLogicalWidthForContent();
    inputs.logicalWidth = item.logicalWidth();
    inputs.logicalHeight = item.logicalHeight();
    inputs.flexBasisIsImposed = item.overridingLogicalWidthForFlexBasisComputation() || item.overridingLogicalHeightForFlexBasisComputation();
    auto& style = item.style();
    if (summitItemHeightResolvesPercentage(item))
        inputs.percentageHeightBase = item.computePercentageLogicalHeight(Style::Percentage<CSS::NonnegativeLayoutUnitClamped, float> { 100.f }, RenderBox::UpdatePercentageHeightDescendants::No);
    if (CheckedPtr flexBox = dynamicDowncast<RenderFlexibleBox>(item.parent())) {
        inputs.percentHeightResolveDisabled = item.view().frameView().layoutContext().isPercentHeightResolveDisabledFor(item);
        inputs.containerResolvesPercentHeights = flexBox->canUseFlexItemForPercentageResolution(item);
        // While it computes flex base sizes the container has its items ignore their minimum and maximum sizes.
        bool hasMinimumOrMaximumSize = !style.logicalMinWidth().isAuto() || !style.logicalMinHeight().isAuto()
            || !style.logicalMaxWidth().isNone() || !style.logicalMaxHeight().isNone();
        inputs.containerPhaseChangesSizing = hasMinimumOrMaximumSize && flexBox->isComputingFlexBaseSizes();
    } else if (CheckedPtr grid = dynamicDowncast<RenderGrid>(item.parent())) {
        // While it sizes its tracks a grid has its items treat automatic inline margins as zero.
        bool hasAutomaticInlineMargin = style.marginStart(grid->writingMode()).isAuto() || style.marginEnd(grid->writingMode()).isAuto();
        inputs.containerPhaseChangesSizing = hasAutomaticInlineMargin && grid->isComputingTrackSizes();
    }
    return inputs;
}

// Why the last item asked about could not keep its layout, for the trace.
static ASCIILiteral summitLayoutReuseRefusal;

static bool summitItemLayoutIsReusable(RenderBlock& item)
{
    auto refuse = [](ASCIILiteral reason) {
        summitLayoutReuseRefusal = reason;
        return false;
    };
    if (!item.everHadLayout() || item.isOutOfFlowPositioned() || item.document().inQuirksMode())
        return refuse("first/out-of-flow/quirks"_s);
    // The block inside a button takes its height from the button without an imposed size.
    if (item.isAnonymous() || item.parent()->isAnonymous())
        return refuse("anonymous"_s);

    // What the layout below would redo has to be only what the container asked for.
    if (!summitItemsMarkedByContainer().remove(item))
        return refuse("not-container"_s);
    bool markedByContainer = true;
    if (item.outOfFlowChildNeedsLayout() || item.needsSimplifiedNormalFlowLayout() || item.needsOutOfFlowMovementLayout()
        || item.outOfFlowChildNeedsStaticPositionLayout())
        return refuse("out-of-flow/simplified"_s);
    for (auto* child = item.firstChild(); child; child = child->nextSibling()) {
        if (child->needsLayout())
            return refuse("child"_s);
    }

    // Sizes that are found outside the item in ways the inputs do not record.
    if (item.hasRelativeLogicalHeight() && !summitItemHeightResolvesPercentage(item))
        return refuse("relative-height"_s);
    if (item.overridingLogicalWidthForFlexBasisComputation() || item.overridingLogicalHeightForFlexBasisComputation())
        return refuse("flex-basis"_s);
    if (auto* grid = dynamicDowncast<RenderGrid>(item); grid && grid->isSubgrid())
        return refuse("subgrid"_s);
    auto* layoutState = item.view().frameView().layoutContext().layoutState();
    if (!layoutState || layoutState->isPaginated() || layoutState->lineClamp() || layoutState->legacyLineClamp())
        return refuse("paginated/line-clamp"_s);
    if (item.enclosingFragmentedFlow())
        return refuse("fragmented"_s);

    auto previous = summitItemLayouts().find(item);
    if (previous == summitItemLayouts().end())
        return refuse("no-inputs"_s);
    auto& last = previous->value;
    auto now = summitCurrentItemLayoutInputs(item);
    bool equivalent = summitItemLayoutInputsAreEquivalent(item, last, now);
    if (equivalent && summitLayoutReuseVerifies()) {
        auto size = [](std::optional<LayoutUnit> value) { return value ? value->toFloat() : -1.f; };
        summitLayoutReuseContext = makeString(item.selfNeedsLayout() ? "self "_s : ""_s, item.normalChildNeedsLayout() ? "child "_s : ""_s,
            markedByContainer ? "marked "_s : ""_s, last.inputs == now ? "same"_s : "equivalent"_s,
            " override "_s, size(last.inputs.overridingBorderBoxLogicalWidth), 'x', size(last.inputs.overridingBorderBoxLogicalHeight),
            " -> "_s, size(now.overridingBorderBoxLogicalWidth), 'x', size(now.overridingBorderBoxLogicalHeight),
            " flags "_s, last.inputs.percentHeightResolveDisabled ? '1' : '0', last.inputs.containerResolvesPercentHeights ? '1' : '0',
            " -> "_s, now.percentHeightResolveDisabled ? '1' : '0', now.containerResolvesPercentHeights ? '1' : '0');
    }
    if (summitLayoutWhyTrace().active && summitLayoutWhyTraceFollows(item)) {
        auto describe = [](const SummitItemLayoutInputs& inputs) {
            auto size = [](std::optional<LayoutUnit> value) { return value ? value->toFloat() : -1.f; };
            auto area = [](std::optional<RenderBox::GridAreaSize> value) { return value ? (*value ? (*value)->toFloat() : -2.f) : -1.f; };
            return makeString("override="_s, size(inputs.overridingBorderBoxLogicalWidth), 'x', size(inputs.overridingBorderBoxLogicalHeight),
                " area="_s, area(inputs.gridAreaContentLogicalWidth), 'x', area(inputs.gridAreaContentLogicalHeight),
                " container="_s, inputs.containingBlockLogicalWidth.toFloat(), " size="_s, inputs.logicalWidth.toFloat(), 'x', inputs.logicalHeight.toFloat(),
                " flags="_s, inputs.percentHeightResolveDisabled ? '1' : '0', inputs.containerResolvesPercentHeights ? '1' : '0', inputs.containerPhaseChangesSizing ? '1' : '0');
        };
        WTFLogAlways("Summit layout item: %p %s %s | last: %s | now: %s\n", &item, makeUTF8CString(summitLayoutWhyDescription(item)).legacyCStringPointer(),
            equivalent ? "kept" : "laid out", makeUTF8CString(describe(last.inputs)).legacyCStringPointer(), makeUTF8CString(describe(now)).legacyCStringPointer());
        if (auto* descendants = item.percentHeightDescendants()) {
            unsigned listed = 0;
            for (auto& descendant : *descendants) {
                auto& height = descendant.style().logicalHeight();
                auto percent = [](const auto& length) { auto value = length.tryPercentage(); return value ? static_cast<double>(value->value) : -1.0; };
                WTFLogAlways("Summit layout item:    percent-height descendant %s in %s height=%.1f%% min=%.1f%% max=%.1f%% size=%.2fx%.2f parentIsItem=%d\n",
                    makeUTF8CString(summitLayoutWhyDescription(descendant)).legacyCStringPointer(),
                    descendant.parent() ? makeUTF8CString(summitLayoutWhyDescription(*descendant.parent())).legacyCStringPointer() : "none",
                    percent(height), percent(descendant.style().logicalMinHeight()), percent(descendant.style().logicalMaxHeight()),
                    descendant.logicalWidth().toFloat(), descendant.logicalHeight().toFloat(), descendant.parent() == &item);
                if (++listed == 6)
                    break;
            }
            WTFLogAlways("Summit layout item:    %u percent-height descendants\n", descendants->computeSize());
        }
    }
    if (equivalent) {
        // The next comparison is with what was asked for now.
        last.inputs = now;
        return true;
    }
    auto& before = last.inputs;
    if (before.overridingBorderBoxLogicalHeight != now.overridingBorderBoxLogicalHeight)
        return refuse("override-height"_s);
    if (before.overridingBorderBoxLogicalWidth != now.overridingBorderBoxLogicalWidth)
        return refuse("override-width"_s);
    if (before.gridAreaContentLogicalWidth != now.gridAreaContentLogicalWidth)
        return refuse("area-width"_s);
    if (before.gridAreaContentLogicalHeight != now.gridAreaContentLogicalHeight)
        return refuse("area-height"_s);
    if (before.containingBlockLogicalWidth != now.containingBlockLogicalWidth)
        return refuse("container-width"_s);
    if (before.logicalWidth != now.logicalWidth)
        return refuse("width"_s);
    if (before.logicalHeight != now.logicalHeight)
        return refuse("height"_s);
    return refuse("container-phase"_s);
}

// A grid stretches an item in the block axis by laying it out again at the
// stretched height, from a height of zero, after it measured the item
// without one (RenderGrid::stretchBlockSizeForGridItem()); every stretched
// item is laid out that way in each layout of the grid. When the stretched
// height is the height the item already took, a block (not a flex box or a
// grid, whose content is placed by their size) whose own height and minimum
// and maximum heights are not percentages and that has no percentage heights
// inside comes out of that layout as it is (the same rule as
// summitItemLayoutInputsAreEquivalent()). The layout from zero repainted the
// whole item: on Shopify pages, whose <body> is a grid, the whole <main> of
// the page in every frame that changed anything in it (virtualhifi.com,
// 38 fps in a large window). Off with SUMMIT_LAYOUT_REUSE=0.
bool summitStretchedHeightKeepsGridItemLayout(const RenderBox& item)
{
    if (!summitLayoutReuseEnabled() || summitLayoutReuseVerifies())
        return false;
    auto* block = dynamicDowncast<RenderBlockFlow>(item);
    if (!block || !block->everHadLayout() || block->needsLayout() || block->isOutOfFlowPositioned() || block->isAnonymous())
        return false;
    if (block->hasPercentHeightDescendants() || block->hasRelativeLogicalHeight())
        return false;
    auto& style = block->style();
    if (style.logicalMinHeight().isPercentOrCalculated() || style.logicalMaxHeight().isPercentOrCalculated())
        return false;
    if (block->enclosingFragmentedFlow() || block->document().inQuirksMode())
        return false;
    return true;
}
#endif

#if USE(SUMMIT)
// A stretched flex item with percentage heights inside is laid out twice in
// each layout of its row flex container: once without a height, which gives
// the content height its line is sized from (kept in the container's content
// height cache), then again at the stretched height, against which those
// percentages resolve. Reddit's gallery carousel is such an item: 933 then 540
// pixels high in every layout, each time with the whole gallery inside.
//
// When the item's last two layouts were exactly that pair, nothing in it has
// changed since and the container measures it as before, the measuring layout
// would give the content height the cache already holds and leave the item to
// be stretched again: the container skips it (FlexIntegrationUtils::
// layoutFlexItemWithMainSize()), its line is sized from the cache, and the
// item is laid out again only if the stretched height comes out different
// (FlexFormattingContext::applyStretchAlignmentToFlexItem()).
// SUMMIT_FLEX_STRETCH_KEEP=0 turns this off; SUMMIT_LAYOUT_REUSE=verify lays
// the item out anyway and reports any box the two layouts left differently.
static bool summitFlexStretchKeepEnabled()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_FLEX_STRETCH_KEEP");
        return !value || value[0] != '0' || value[1];
    }();
    return enabled && summitLayoutReuseEnabled();
}

struct SummitStretchedItemToVerify {
    SingleThreadWeakPtr<RenderBlock> item;
    SingleThreadWeakPtr<RenderElement> container;
    Vector<LayoutRect> rects;
};

// The boxes in the item that its layout places: not those positioned against a box outside it.
static Vector<LayoutRect> summitStretchedItemRects(const RenderBlock& item)
{
    Vector<LayoutRect> rects;
    for (const RenderObject* renderer = &item; renderer; renderer = renderer->nextInPreOrder(&item)) {
        auto* box = dynamicDowncast<RenderBox>(*renderer);
        if (!box)
            continue;
        bool placedOutside = false;
        if (box != &item && box->isOutOfFlowPositioned()) {
            auto* containingBlock = box->containingBlock();
            placedOutside = !containingBlock || (containingBlock != &item && !item.isContainingBlockAncestorFor(*containingBlock));
        }
        rects.append(placedOutside ? LayoutRect { } : summitFrameRectInItem(item, *box));
    }
    return rects;
}

static Vector<SummitStretchedItemToVerify>& summitStretchedItemsToVerify()
{
    static NeverDestroyed<Vector<SummitStretchedItemToVerify>> items;
    return items;
}

// SUMMIT_FLEX_STRETCH_TRACE=1 says why stretched items were measured again (the first 300).
static bool summitFlexStretchRefused(const RenderBox& box, ASCIILiteral reason)
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_FLEX_STRETCH_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    static unsigned reported;
    if (enabled && reported++ < 300)
        WTFLogAlways("Summit flex stretch keep: %s measured again: %s\n", makeUTF8CString(summitLayoutWhyDescription(box)).legacyCStringPointer(), reason.characters());
    return false;
}

bool summitFlexItemKeepsStretchedLayout(RenderBox& box)
{
    if (!summitFlexStretchKeepEnabled())
        return false;
    auto* item = dynamicDowncast<RenderBlock>(box);
    if (!item)
        return summitFlexStretchRefused(box, "not a block"_s);
    if (box.needsLayout()) {
        if (box.selfNeedsLayout())
            return summitFlexStretchRefused(box, "needs layout itself"_s);
        static bool describeInside = std::getenv("SUMMIT_FLEX_STRETCH_TRACE") && std::getenv("SUMMIT_FLEX_STRETCH_TRACE")[0] == '1';
        if (describeInside) {
            for (const RenderObject* renderer = box.firstChild(); renderer; renderer = renderer->nextInPreOrder(&box)) {
                if (!renderer->selfNeedsLayout())
                    continue;
                WTFLogAlways("Summit flex stretch keep:   inside needs layout: %s%s in %s\n", makeUTF8CString(summitLayoutWhyDescription(*renderer)).legacyCStringPointer(),
                    renderer->everHadLayout() ? "" : " (new)", renderer->parent() ? makeUTF8CString(summitLayoutWhyDescription(*renderer->parent())).legacyCStringPointer() : "none");
                break;
            }
        }
        return summitFlexStretchRefused(box, "something inside needs layout"_s);
    }
    if (!item->everHadLayout() || item->isAnonymous() || item->document().inQuirksMode())
        return summitFlexStretchRefused(box, "first/anonymous/quirks"_s);
    if (item->hasRelativeLogicalHeight() || item->shouldComputeLogicalHeightFromAspectRatio())
        return summitFlexStretchRefused(box, "relative height/aspect ratio"_s);
    auto* layoutState = item->view().frameView().layoutContext().layoutState();
    if (!layoutState || layoutState->isPaginated() || layoutState->lineClamp() || layoutState->legacyLineClamp() || item->enclosingFragmentedFlow())
        return summitFlexStretchRefused(box, "paginated/line clamp"_s);
    auto found = summitItemLayoutRuns().find(*item);
    if (found == summitItemLayoutRuns().end() || !found->value->before)
        return summitFlexStretchRefused(box, "no layouts"_s);
    auto& stretched = found->value->last;
    auto& measured = *found->value->before;
    // The last layout run stretched the item to the height it has.
    if (!stretched.overridingBorderBoxLogicalHeight || *stretched.overridingBorderBoxLogicalHeight != item->logicalHeight() || stretched.logicalWidth != item->logicalWidth())
        return summitFlexStretchRefused(box, "last layout not stretched to this size"_s);
    // The one before measured it without a height, at the same width.
    if (measured.overridingBorderBoxLogicalHeight || measured.flexBasisIsImposed || stretched.flexBasisIsImposed)
        return summitFlexStretchRefused(box, "layout before not a measurement"_s);
    if (measured.overridingBorderBoxLogicalWidth != stretched.overridingBorderBoxLogicalWidth
        || measured.containingBlockLogicalWidth != stretched.containingBlockLogicalWidth || measured.logicalWidth != stretched.logicalWidth)
        return summitFlexStretchRefused(box, "measured at another width"_s);
    // And the container asks for that measurement again.
    auto now = summitCurrentItemLayoutInputs(*item);
    now.logicalHeight = measured.logicalHeight;
    if (now != measured)
        return summitFlexStretchRefused(box, "measurement inputs differ"_s);
    if (summitLayoutReuseVerifies()) {
        summitStretchedItemsToVerify().append({ *item, item->parent(), summitStretchedItemRects(*item) });
        return false;
    }
    ++summitStretchedItemsKept;
    return true;
}

// Compares the items kept in the layout of a container that has just finished (all of them, at the end of a layout).
static void summitVerifyStretchedItems(const RenderElement* container)
{
    Vector<SummitStretchedItemToVerify> items;
    if (!container)
        items = std::exchange(summitStretchedItemsToVerify(), { });
    else {
        summitStretchedItemsToVerify().removeAllMatching([&](auto& entry) {
            if (entry.container.get() != container)
                return false;
            items.append(WTF::move(entry));
            return true;
        });
    }
    static unsigned verified;
    static unsigned mismatches;
    for (auto& entry : items) {
        if (!entry.item)
            continue;
        ++verified;
        auto rects = summitStretchedItemRects(*entry.item);
        if (rects == entry.rects)
            continue;
        // A different stretched height is laid out again whether kept or not.
        if (!rects.isEmpty() && !entry.rects.isEmpty() && rects[0].size() != entry.rects[0].size())
            continue;
        ++mismatches;
        size_t index = 0;
        while (index < rects.size() && index < entry.rects.size() && rects[index] == entry.rects[index])
            ++index;
        auto was = index < entry.rects.size() ? entry.rects[index] : LayoutRect { };
        auto is = index < rects.size() ? rects[index] : LayoutRect { };
        WTFLogAlways("Summit flex stretch keep MISMATCH: item %s (%u boxes): box %u was %.2f,%.2f %.2fx%.2f is %.2f,%.2f %.2fx%.2f\n",
            makeUTF8CString(summitLayoutWhyDescription(*entry.item)).legacyCStringPointer(), static_cast<unsigned>(rects.size()), static_cast<unsigned>(index),
            was.x().toFloat(), was.y().toFloat(), was.width().toFloat(), was.height().toFloat(), is.x().toFloat(), is.y().toFloat(), is.width().toFloat(), is.height().toFloat());
    }
    if (!items.isEmpty() && !(verified % 200))
        WTFLogAlways("Summit flex stretch keep: %u checked, %u wrong\n", verified, mismatches);
}
#endif

// Query containers that a style-interleaved layout sized without laying out their content.
struct QueryContainerSkippedByInterleavedLayout {
    LayoutSize borderBoxSizeBeforeInterleavedLayout;
    std::optional<RenderObject::NeedsLayoutState> needsLayoutStateToRestore;
};

static SingleThreadWeakHashMap<RenderBlock, QueryContainerSkippedByInterleavedLayout>& queryContainersSkippedByInterleavedLayout()
{
    static NeverDestroyed<SingleThreadWeakHashMap<RenderBlock, QueryContainerSkippedByInterleavedLayout>> containers;
    return containers;
}

void RenderBlock::restoreLayoutBitsAfterInterleavedLayout()
{
    for (auto [renderBlock, state] : queryContainersSkippedByInterleavedLayout()) {
        auto needsLayoutState = std::exchange(state.needsLayoutStateToRestore, std::nullopt);
        if (!needsLayoutState)
            continue;
        CheckedRef container = renderBlock;
        container->restoreNeedsLayoutState(*needsLayoutState);
        // The ancestors were laid out during the interleaved layout.
        container->scheduleLayout(protect(container->markContainingBlocksForLayout()));
    }
}

void RenderBlock::layout()
{
    StackStats::LayoutCheckPoint layoutCheckPoint;
#if USE(SUMMIT)
    bool summitTracksLayoutInputs = summitLayoutReuseEnabled() && (isFlexItem() || isGridItem());
    summitLayoutReuseRefusal = { };
    Vector<LayoutRect> summitFrameRectsToVerify;
    String summitContextToVerify;
    if (summitTracksLayoutInputs && summitItemLayoutIsReusable(*this)) {
        if (summitLayoutWhyTrace().active)
            ++summitLayoutWhyTrace().reusedItemLayouts;
        if (!summitLayoutReuseVerifies()) {
            clearNeedsLayout();
            return;
        }
        summitFrameRectsToVerify = summitFrameRectsInItem(*this);
        summitContextToVerify = summitLayoutReuseContext;
    }
    SummitLayoutWhyTraceScope summitLayoutWhyTraceScope(*this, summitLayoutReuseRefusal);
#endif

    auto& layoutContext = this->layoutContext();

    // A style-interleaved layout runs before the descendants of query containers have their style resolved.
    // It only needs the size of these containers, so don't lay out content that is about to be restyled.
    // The block size of a grid with size containment depends on its tracks, so it is laid out normally.
    if (document().styleScope().isQueryContainerWithUnresolvedDescendants(element()) && !(isRenderGrid() && shouldApplySizeContainment())) {
        auto& state = queryContainersSkippedByInterleavedLayout().ensure(*this, [&] {
            return QueryContainerSkippedByInterleavedLayout { borderBoxSize(), { } };
        }).iterator->value;
        state.needsLayoutStateToRestore = needsLayoutState();

        // Keep the block size from the last layout, unless size containment determines it.
        // The descendants keep their layout bits, so the layout after style resolution lays out the content.
        updateLogicalWidth();
        updateLogicalHeight();
        clearNeedsLayout();
        return;
    }

    // The size computed by the interleaved layout was only for evaluating container queries.
    // Start from the earlier size, so the layout handles a size change as usual.
    if (auto& containers = queryContainersSkippedByInterleavedLayout(); !containers.computeIsEmpty() && containers.contains(*this))
        setBorderBoxSize(containers.take(*this).borderBoxSizeBeforeInterleavedLayout);

    // Table cells call layoutBlock directly, so don't add any logic here. Put code into layoutBlock().
    {
        auto scope = LayoutScope { *this };
        if (auto sizesAffectedForSubtreeRoot = sizesAffectedByScrollbarsForSubtreeRoot(*this, layoutContext)) {
            SubtreeScrollbarChangesStateScope subtreeScrollbarChangesStateScope(layoutContext, *this, sizesAffectedForSubtreeRoot);
            SubtreeScrollbarChangesHandler descendantScrollbarChangesHandler(*this);
            layoutBlock(RelayoutChildren::No);
        } else if (canContainDescendantScrollbarChanges(*this, layoutContext)) {
            SubtreeScrollbarChangesHandler descendantScrollbarChangesHandler(*this);
            layoutBlock(RelayoutChildren::No);
        } else
            layoutBlock(RelayoutChildren::No);
    }

    // It's safe to check for control clip here, since controls can never be table cells.
    // If we have a lightweight clip, there can never be any overflow from children.
    if (hasControlClip() && m_overflow && !isDelayingUpdateScrollInfoAfterLayout(*this))
        clearLayoutOverflow();

    invalidateBackgroundObscurationStatus();

#if USE(SUMMIT)
    if (!summitFrameRectsToVerify.isEmpty()) {
        summitLayoutReuseContext = summitContextToVerify;
        summitReportLayoutReuseMismatch(*this, summitFrameRectsToVerify);
    }
    if (!summitStretchedItemsToVerify().isEmpty())
        summitVerifyStretchedItems(this);
    if (summitTracksLayoutInputs) {
        SummitItemLayout layout { summitCurrentItemLayoutInputs(*this), { } };
        if (!layout.inputs.overridingBorderBoxLogicalWidth && !layout.inputs.overridingBorderBoxLogicalHeight)
            layout.naturalLogicalSize = LayoutSize { logicalWidth(), logicalHeight() };
        if (summitFlexStretchKeepEnabled() && isFlexItem()) {
            auto result = summitItemLayoutRuns().ensure(*this, [&] { return makeUnique<SummitItemLayoutRuns>(layout.inputs, std::nullopt); });
            if (!result.isNewEntry) {
                auto& runs = *result.iterator->value;
                runs.before = runs.last;
                runs.last = layout.inputs;
            }
        }
        summitItemLayouts().set(*this, layout);
    }
#endif
}

RenderBlockRareData* RenderBlock::blockRareData() const
{
    if (!renderBlockHasRareData())
        return nullptr;
    ASSERT(gRareDataMap);
    return gRareDataMap->get(*this);
}

RenderBlockRareData& RenderBlock::ensureBlockRareData()
{
    if (!gRareDataMap)
        gRareDataMap = new RenderBlockRareDataMap;

    return *gRareDataMap->ensure(*this, [this] {
        setRenderBlockHasRareData(true);
        return makeUnique<RenderBlockRareData>();
    }).iterator->value;
}

void RenderBlock::preparePaginationBeforeBlockLayout(RelayoutChildren& relayoutChildren)
{
    // Fragments changing widths can force us to relayout our children.
    if (CheckedPtr fragmentedFlow = enclosingFragmentedFlow())
        fragmentedFlow->logicalWidthChangedInFragmentsForBlock(*this, relayoutChildren);
}

bool RenderBlock::recomputeLogicalWidth()
{
    LayoutUnit oldWidth = logicalWidth();

    updateLogicalWidth();
    
    bool hasBorderOrPaddingLogicalWidthChanged = this->hasBorderOrPaddingLogicalWidthChanged();
    setShouldForceRelayoutChildren(false);

    return oldWidth != logicalWidth() || hasBorderOrPaddingLogicalWidthChanged;
}

void RenderBlock::layoutBlock(RelayoutChildren, LayoutUnit)
{
    ASSERT_NOT_REACHED();
}

// Overflow is always relative to the border-box of the element in question.
// Therefore, if the element has a vertical scrollbar placed on the left, an overflow rect at x=2px would conceptually intersect the scrollbar.
void RenderBlock::computeInFlowOverflow(LayoutRect contentArea, OptionSet<ComputeOverflowOptions> options)
{
    clearOverflow();
    addOverflowFromInFlowChildren(options);

    if (hasPotentiallyScrollableOverflow() || isRenderView()) {
        if (!blockStartRelativeContentBoxRect().contains(contentArea))
            ensureOverflow();
        if (hasRenderOverflow()) {
            m_overflow->addContentOverflow(contentArea);
            addLayoutOverflow(scrollablePaddingAreaOverflowRect());
        }
    }

    // Add visual overflow from box-shadow, border-image-outset and outline.
    addVisualEffectOverflow();

    // Add visual overflow from theme.
    addVisualOverflowFromTheme();
}

void RenderBlock::clearLayoutOverflow()
{
    if (!m_overflow)
        return;

    if (visualOverflowRect() == borderBoxRect()) {
        // FIXME: Implement complete solution for fragments overflow.
        clearOverflow();
        return;
    }

    m_overflow->setLayoutOverflow(borderBoxRect());
    m_overflow->setContentArea(blockStartRelativeContentBoxRect());
}

// The offset of one of the out-of-flow boxes of the block from the block. An out-of-flow box in an inline box is positioned relative
// to the inline box, which is in the coordinate space of its own containing block.
static LayoutSize offsetFromBlock(const RenderBlock& block, const RenderBox& outOfFlowBox)
{
    CheckedPtr inlineBox = dynamicDowncast<RenderBoxModelObject>(outOfFlowBox.container());
    if (!inlineBox || !inlineBox->isInlineBox() || !outOfFlowBox.isOutOfFlowPositioned())
        return outOfFlowBox.locationOffset();
    auto offset = outOfFlowBox.locationOffset() + toLayoutSize(inlineBox->blockStartRelativeFirstFragmentBorderBoxRect().location());
    for (CheckedPtr containingBlock = inlineBox->containingBlock(); containingBlock && containingBlock != &block; containingBlock = containingBlock->containingBlock())
        offset += containingBlock->locationOffset();
    return offset;
}

void RenderBlock::addOverflowFromOutOfFlowBoxes()
{
    TrackedRendererListHashSet* outOfFlowDescendants = outOfFlowBoxes();
    if (!outOfFlowDescendants)
        return;

    for (auto& outOfFlowBox : *outOfFlowDescendants) {
        // Fixed positioned elements don't contribute to layout overflow, since they don't scroll with the content.
        if (outOfFlowBox.isAbsolutelyPositioned())
            addOverflowWithRendererOffset(outOfFlowBox, offsetFromBlock(*this, outOfFlowBox));
    }
}

void RenderBlock::addVisualOverflowFromTheme()
{
    if (!style().hasUsedAppearance())
        return;

    FloatRect inflatedRect = borderBoxRect();
    theme().adjustRepaintRect(*this, inflatedRect);
    addVisualOverflow(snappedIntRect(LayoutRect(inflatedRect)));

    if (CheckedPtr fragmentedFlow = enclosingFragmentedFlow())
        fragmentedFlow->addFragmentsVisualOverflowFromTheme(*this);
}

void RenderBlock::setLogicalLeftForChild(RenderBox& child, LayoutUnit logicalLeft, ApplyLayoutDeltaMode applyDelta)
{
    if (isHorizontalWritingMode()) {
        if (applyDelta == ApplyLayoutDelta)
            view().frameView().layoutContext().addLayoutDelta(LayoutSize(child.x() - logicalLeft, 0_lu));
        child.setX(logicalLeft);
    } else {
        if (applyDelta == ApplyLayoutDelta)
            view().frameView().layoutContext().addLayoutDelta(LayoutSize(0_lu, child.y() - logicalLeft));
        child.setY(logicalLeft);
    }
}

void RenderBlock::setLogicalTopForChild(RenderBox& child, LayoutUnit logicalTop, ApplyLayoutDeltaMode applyDelta)
{
    if (isHorizontalWritingMode()) {
        if (applyDelta == ApplyLayoutDelta)
            view().frameView().layoutContext().addLayoutDelta(LayoutSize(0_lu, child.y() - logicalTop));
        child.setY(logicalTop);
    } else {
        if (applyDelta == ApplyLayoutDelta)
            view().frameView().layoutContext().addLayoutDelta(LayoutSize(child.x() - logicalTop, 0_lu));
        child.setX(logicalTop);
    }
}

void RenderBlock::updateBlockChildDirtyBitsBeforeLayout(RelayoutChildren relayoutChildren, RenderBox& child)
{
    if (child.isOutOfFlowPositioned())
        return;

    // FIXME: Technically percentage height objects only need a relayout if their percentage isn't going to be turned into
    // an auto value. Add a method to determine this, so that we can avoid the relayout.
    auto childHasRelativeHeight = [&] {
        auto& style = child.style();
        return style.height().isPercentOrCalculated() || style.minHeight().isPercentOrCalculated() || style.maxHeight().isPercentOrCalculated();
    };
    if (relayoutChildren == RelayoutChildren::Yes || (childHasRelativeHeight() && !isRenderView()))
        child.setChildNeedsLayout(MarkingBehavior::OnlyThis);

    // If relayoutChildren is set and the child has percentage padding or an embedded content box, we also need to invalidate the childs pref widths.
    if (relayoutChildren == RelayoutChildren::Yes && child.shouldInvalidateContentWidths())
        child.invalidateContentLogicalWidths(MarkingBehavior::OnlyThis);
}

void RenderBlock::simplifiedNormalFlowLayout()
{
    ASSERT(!childrenInline());

    for (auto& box : childrenOfType<RenderBox>(*this)) {
        if (!box.isOutOfFlowPositioned())
            box.layoutIfNeeded();
    }
}

bool RenderBlock::canPerformSimplifiedLayout() const
{
    if (selfNeedsLayout() || normalChildNeedsLayout() || outOfFlowChildNeedsStaticPositionLayout())
        return false;
    if (auto wasSkippedDuringLastLayout = wasSkippedDuringLastLayoutDueToContentVisibility(); wasSkippedDuringLastLayout && *wasSkippedDuringLastLayout)
        return false;
    if (layoutContext().isSkippedContentRootForLayout(*this) && (outOfFlowChildNeedsLayout() || canContainFixedPositionObjects()))
        return false;
    if (isSkippedContentRoot(*this) && firstChild() && firstChild()->wasSkippedDuringLastLayoutDueToContentVisibility())
        return false;
    return outOfFlowChildNeedsLayout() || needsSimplifiedNormalFlowLayout();
}

bool RenderBlock::simplifiedLayout()
{
    if (!canPerformSimplifiedLayout())
        return false;

    // Out-of-flow movements issue their own repaints.
    auto checkForRepaint = !needsSimplifiedNormalFlowLayout() ? std::optional { LayoutRepainter::CheckForRepaint::No } : std::nullopt;
    auto repainter = LayoutRepainter { *this, checkForRepaint };

    LayoutStateMaintainer statePusher(*this, locationOffset(), isTransformed() || hasReflection() || writingMode().isBlockFlipped());
    bool didOutOfFlowMovement = false;
    if (needsOutOfFlowMovementLayout()) {
        if (!tryLayoutDoingOutOfFlowMovementOnly())
            return false;
        didOutOfFlowMovement = true;
    }

    // Lay out positioned descendants or objects that just need to recompute overflow.
    if (needsSimplifiedNormalFlowLayout())
        simplifiedNormalFlowLayout();

    // Recompute our overflow information.
    // FIXME: Skip recalculation if we didn't actually relayout our in-flow boxes and don't have cached overflow.
    auto contentArea = hasRenderOverflow() ? m_overflow->contentArea() : blockStartRelativeContentBoxRect();
    computeInFlowOverflow(contentArea, ComputeOverflowOptions::RecomputeFloats);

    // Lay out our positioned objects if our positioned child bit is set.
    // Also, if an absolute position element inside a relative positioned container moves, and the absolute element has a fixed position
    // child, neither the fixed element nor its container learn of the movement since outOfFlowChildNeedsLayout() is only marked as far as the
    // relative positioned container. So if we can have fixed pos objects in our positioned objects list check if any of them
    // are statically positioned and thus need to move with their absolute ancestors.
    bool canContainFixedPosObjects = canContainFixedPositionObjects();
    if (outOfFlowChildNeedsLayout() || canContainFixedPosObjects)
        layoutOutOfFlowBoxes(RelayoutChildren::No, !outOfFlowChildNeedsLayout() && canContainFixedPosObjects ? FixedPositionObjectsOnly::Yes : FixedPositionObjectsOnly::No);
    addOverflowFromOutOfFlowBoxes();

    // Transform-origin depends on box size. When simplified layout doesn't change our
    // dimensions, the transform computed in styleChanged() is still valid.
    // However, tryLayoutDoingOutOfFlowMovementOnly() may change our height, requiring a
    // transform update.
    if (didOutOfFlowMovement)
        updateLayerTransform();

    {
        RelayoutScopeForScrollbarChange relayoutScope { *this, InOverflowRelayout::No };
    }
    clearNeedsLayout();
    repainter.repaintAfterLayout();
    return true;
}

static void markFixedPositionBoxForLayoutIfNeeded(RenderBox& positionedChild, const RenderBoxModelObject& containingBlock)
{
    if (positionedChild.style().position() != PositionType::Fixed)
        return;

    bool hasStaticBlockPosition = positionedChild.style().hasStaticBlockPosition(containingBlock.isHorizontalWritingMode());
    bool hasStaticInlinePosition = positionedChild.style().hasStaticInlinePosition(containingBlock.isHorizontalWritingMode());
    if (!hasStaticBlockPosition && !hasStaticInlinePosition)
        return;

    CheckedPtr parent = positionedChild.parent();
    while (parent && !is<RenderView>(*parent) && parent->style().position() != PositionType::Absolute)
        parent = parent->parent();
    if (!parent || parent->style().position() != PositionType::Absolute)
        return;

    if (hasStaticInlinePosition) {
        RenderBox::LogicalExtentComputedValues computedValues;
        positionedChild.computeLogicalWidth(computedValues);
        LayoutUnit newLeft = computedValues.position;
        if (newLeft != positionedChild.logicalLeft())
            positionedChild.setChildNeedsLayout(MarkingBehavior::OnlyThis);
    } else if (hasStaticBlockPosition) {
        auto logicalTop = positionedChild.logicalTop();
        if (logicalTop != positionedChild.computeLogicalHeight(positionedChild.logicalHeight(), logicalTop).position)
            positionedChild.setChildNeedsLayout(MarkingBehavior::OnlyThis);
    }
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::intrinsicLogicalMarginStartAndEnd(const RenderBox& child) const
{
    // Resolving against a zero reference makes auto and percentage margins 0 (only the fixed
    // part of a calc() contributes), as required when computing min/max width.
    auto usedStyle = child.usedStyle();
    auto startValue = usedStyle.marginStart(writingMode(), 0_lu).valueOrZero();
    auto endValue = usedStyle.marginEnd(writingMode(), 0_lu).valueOrZero();
    return { startValue, endValue };
}

static void layoutOutOfFlowBox(RenderBox& outOfFlowBox, RenderBoxModelObject& containingBlock, RelayoutChildren relayoutChildren, FixedPositionObjectsOnly fixedPositionObjectsOnly)
{
    ASSERT(outOfFlowBox.isOutOfFlowPositioned());

    // A box that skips its contents also contains its out-of-flow descendants (layout containment). An inline box can't skip its contents.
    if (CheckedPtr box = dynamicDowncast<RenderBox>(containingBlock); box && protect(box->layoutContext())->isSkippedContentRootForLayout(*box)) {
        outOfFlowBox.clearNeedsLayoutForSkippedContent();
        return;
    }

    if (CheckedPtr grid = dynamicDowncast<RenderGrid>(containingBlock))
        grid->setGridAreaContentSizeForOutOfFlow(outOfFlowBox);

    // An inline box has no fragment range or layout state of its own, so fragmentation and pagination use its block container.
    CheckedRef enclosingBlock = [&] -> RenderBlock& {
        if (containingBlock.isInlineBox())
            return *LayoutIntegration::LineLayout::blockContainer(containingBlock);
        return downcast<RenderBlock>(containingBlock);
    }();

    enclosingBlock->estimateFragmentRangeForBoxChild(outOfFlowBox);

    // A fixed position element with an absolute positioned ancestor has no way of knowing if the latter has changed position. So
    // if this is a fixed position element, mark it for layout if it has an abspos ancestor and needs to move with that ancestor, i.e. 
    // it has static position.
    markFixedPositionBoxForLayoutIfNeeded(outOfFlowBox, containingBlock);
    if (fixedPositionObjectsOnly == FixedPositionObjectsOnly::Yes) {
        outOfFlowBox.layoutIfNeeded();
        return;
    }

    CheckedRef outOfFlowBoxStyle = outOfFlowBox.style();
    // When a non-positioned block element moves, it may have positioned children that are implicitly positioned relative to the
    // non-positioned block.  Rather than trying to detect all of these movement cases, we just always lay out positioned
    // objects that are positioned implicitly like this.  Such objects are rare, and so in typical DHTML menu usage (where everything is
    // positioned explicitly) this should not incur a performance penalty.
    auto needsLayout = [&] {
        if (relayoutChildren == RelayoutChildren::Yes)
            return true;
        if (outOfFlowBox.parent() == &containingBlock)
            return false;
        if (outOfFlowBoxStyle->hasStaticBlockPosition(containingBlock.isHorizontalWritingMode()))
            return true;
        if (outOfFlowBoxStyle->hasStaticInlinePosition(containingBlock.isHorizontalWritingMode())) {
            // FIXME: We could just set the logical left on this out-of-flow box since the box itself does not really need layout (we are just moving an out-of-flow renderer here).
            return outOfFlowBox.logicalLeft() != PositionedLayoutConstraints { outOfFlowBox, LogicalBoxAxis::Inline }.computedInlineStaticDistance();
        }
        return false;
    };
    if (needsLayout())
        outOfFlowBox.setChildNeedsLayout(MarkingBehavior::OnlyThis);

    // If relayoutChildren is set and the child has percentage padding or an embedded content box, we also need to invalidate the childs pref widths.
    if (relayoutChildren == RelayoutChildren::Yes && outOfFlowBox.shouldInvalidateContentWidths())
        outOfFlowBox.invalidateContentLogicalWidths(MarkingBehavior::OnlyThis);
    
    outOfFlowBox.markForPaginationRelayoutIfNeeded();
    
    // We don't have to do a full layout.  We just have to update our position. Try that first. If we have shrink-to-fit width
    // and we hit the available width constraint, the layoutIfNeeded() will catch it and do a full layout.
    if (outOfFlowBox.needsOutOfFlowMovementLayoutOnly() && outOfFlowBox.tryLayoutDoingOutOfFlowMovementOnly()) {
        if (Style::AnchorPositionEvaluator::isAnchorPositioned(outOfFlowBoxStyle))
            Style::AnchorPositionEvaluator::captureScrollSnapshots(outOfFlowBox);
        // The motion path transform depends on the box's position within its containing block.
        if (MotionPath::needsUpdateAfterContainingBlockLayout(outOfFlowBoxStyle->offsetPath()))
            outOfFlowBox.updateLayerTransform();
        outOfFlowBox.clearNeedsLayout();
    }

    // If we are paginated or in a line grid, compute a vertical position for our object now.
    // If it's wrong we'll lay out again.
    auto logicalTopInContainingBlock = [&] {
        return containingBlock.isHorizontalWritingMode() ? outOfFlowBox.y() : outOfFlowBox.x();
    };
    LayoutUnit oldLogicalTop;
    auto* layoutState = outOfFlowBox.layoutContext().layoutState();
    bool needsBlockDirectionLocationSetBeforeLayout = outOfFlowBox.needsLayout() && layoutState && layoutState->needsBlockDirectionLocationSetBeforeLayout();
    if (needsBlockDirectionLocationSetBeforeLayout) {
        if (containingBlock.isHorizontalWritingMode() == outOfFlowBox.isHorizontalWritingMode())
            outOfFlowBox.updateLogicalHeight();
        else
            outOfFlowBox.updateLogicalWidth();
        oldLogicalTop = logicalTopInContainingBlock();
    }

    outOfFlowBox.layoutIfNeeded();
    
    CheckedPtr parent = outOfFlowBox.parent();
    bool layoutChanged = false;
    if (CheckedPtr flexibleBox = dynamicDowncast<RenderFlexibleBox>(*parent); flexibleBox && flexibleBox->setStaticPositionForPositionedLayout(outOfFlowBox)) {
        // The static position of an abspos child of a flexbox depends on its size
        // (for example, they can be centered). So we may have to reposition the
        // item after layout.
        // FIXME: We could probably avoid a layout here and just reposition?
        layoutChanged = true;
    }

    // Lay out again if our estimate was wrong.
    if (layoutChanged || (needsBlockDirectionLocationSetBeforeLayout && logicalTopInContainingBlock() != oldLogicalTop)) {
        outOfFlowBox.setChildNeedsLayout(MarkingBehavior::OnlyThis);
        outOfFlowBox.layoutIfNeeded();
    }

    if (enclosingBlock->updateFragmentRangeForBoxChild(outOfFlowBox)) {
        outOfFlowBox.setNeedsLayout(MarkingBehavior::OnlyThis);
        outOfFlowBox.layoutIfNeeded();
    }
    
    if (layoutState && layoutState->isPaginated()) {
        if (CheckedPtr blockFlow = dynamicDowncast<RenderBlockFlow>(enclosingBlock)) {
            auto offset = offsetFromBlock(*blockFlow, outOfFlowBox);
            blockFlow->adjustSizeContainmentChildForPagination(outOfFlowBox, outOfFlowBox.isHorizontalWritingMode() ? offset.height() : offset.width());
        }
    }
}

void RenderBlock::layoutOutOfFlowBoxes(RelayoutChildren relayoutChildren, FixedPositionObjectsOnly fixedPositionObjectsOnly)
{
    auto* outOfFlowDescendants = outOfFlowBoxes();
    if (!outOfFlowDescendants)
        return;

    // Do not cache outOfFlowDescendants->end() in a local variable, since |outOfFlowDescendants| can be mutated
    // as it is walked. We always need to fetch the new end() value dynamically.
    for (CheckedRef descendant : *outOfFlowDescendants)
        layoutOutOfFlowBox(descendant, *this, relayoutChildren, fixedPositionObjectsOnly);
    setOutOfFlowChildNeedsLayoutBit(false);
}

void RenderBlock::markForPaginationRelayoutIfNeeded()
{
    auto* layoutState = view().frameView().layoutContext().layoutState();
    if (needsLayout() || !layoutState || !layoutState->isPaginated())
        return;

    if (layoutState->pageLogicalHeightChanged() || (layoutState->pageLogicalHeight() && layoutState->pageLogicalOffset(this, logicalTop()) != pageLogicalOffset()))
        setChildNeedsLayout(MarkingBehavior::OnlyThis);
}

bool RenderBlock::establishesIndependentFormattingContextIgnoringDisplayType(const Style::ComputedStyle& style) const
{
    RefPtr element = this->element();
    if (!element) {
        ASSERT(isAnonymous());
        return false;
    }

    auto isBlockBoxWithPotentiallyScrollableOverflow = [&] {
        return style.display().isBlockType()
            && style.display().doesGenerateBlockContainer()
            && hasNonVisibleOverflow()
            && (isScrollableOverflow(style.overflowX()) || isScrollableOverflow(style.overflowY()));
    };

    return style.floating() != Float::None
        || style.hasOutOfFlowPosition()
        || isBlockBoxWithPotentiallyScrollableOverflow()
        || style.usedContain().contains(Style::ContainValue::Layout)
        || style.containerType().hasSizeContainment()
        || Style::ContainmentChecker { style, *element }.shouldApplyPaintContainment()
        || (style.display().isBlockType() && !style.blockStepSize().isNone())
        || (style.display().doesGenerateBlockContainer() && (style.overflowContinue() == OverflowContinue::Discard || style.overflowContinue() == OverflowContinue::Collapse));
}

bool RenderBlock::establishesIndependentFormattingContext() const
{
    auto& style = this->style();
    if (establishesIndependentFormattingContextIgnoringDisplayType(style))
        return true;

    // flow-root "always establishes a new block formatting context for its contents", and "unless otherwise specified,
    // however, establishing a new formatting context creates an independent formatting context."
    // https://drafts.csswg.org/css-display-3/#valdef-display-flow-root
    if (style.display() == Style::DisplayType::BlockFlowRoot)
        return true;

    if (isGridItem()) {
        // Grid items establish a new independent formatting context, unless they're a subgrid
        // https://drafts.csswg.org/css-grid-2/#grid-item-display
        if (!style.gridTemplateColumns().subgrid && !style.gridTemplateRows().subgrid)
            return true;
        // Grid lanes layout makes grid items not subgrids.
        if (auto* parentGridBox = dynamicDowncast<RenderGrid>(parent()))
            return parentGridBox->isGridLanes();
    }

    return false;
}

bool RenderBlock::createsNewFormattingContext() const
{
    // Writing-mode changes establish an independent block formatting context
    // if the box is a block-container.
    // https://drafts.csswg.org/css-writing-modes/#block-flow
    if (isWritingModeRoot() && isBlockContainer())
        return true;
    auto& style = this->style();
    if (isBlockContainer() && !style.alignContent().isNormal())
        return true;
    return isNonReplacedAtomicInlineLevelBox()
        || style.display().isFlexibleBoxIncludingDeprecatedOrGridFormattingContextBox()
        || isFlexItemIncludingDeprecated()
        || isRenderTable()
        || isRenderTableCell()
        || isRenderTableCaption()
        || isFieldset()
        || isDocumentElementRenderer()
        || isRenderFragmentedFlow()
        || isRenderOrLegacyRenderSVGForeignObject()
        || style.specifiesColumns()
        || style.columnSpan() == ColumnSpan::All
        || establishesIndependentFormattingContext();
}

bool RenderBlock::shouldPaintSelectionGaps() const
{
    return selectionState() != HighlightState::None && usedStyle().visibility() == UsedVisibility::Visible && isSelectionRoot();
}

bool RenderBlock::isSelectionRoot() const
{
    if (isPseudoElement())
        return false;
    ASSERT(element() || isAnonymous());
        
    // FIXME: Eventually tables should have to learn how to fill gaps between cells, at least in simple non-spanning cases.
    if (isRenderTable())
        return false;

    if (isBody() || isDocumentElementRenderer() || hasNonVisibleOverflow()
        || isPositioned() || isFloating()
        || isRenderTableCell() || isNonReplacedAtomicInlineLevelBox()
        || isTransformed() || hasReflection() || hasMask() || isWritingModeRoot()
        || isRenderFragmentedFlow() || style().columnSpan() == ColumnSpan::All
        || isFlexItemIncludingDeprecated() || isGridItem())
        return true;
    
    if (view().selection().start()) {
        RefPtr startElement = view().selection().start()->node();
        if (startElement && startElement->rootEditableElement() == element())
            return true;
    }
    
    return false;
}

GapRects RenderBlock::selectionGapRectsForRepaint(const RenderLayerModelObject* repaintContainer)
{
    ASSERT(!needsLayout());

    if (!shouldPaintSelectionGaps())
        return { };

    FloatPoint containerPoint = localToContainerPoint(FloatPoint(), repaintContainer, MapCoordinatesMode::UseTransforms);
    LayoutPoint offsetFromRepaintContainer(containerPoint - toFloatSize(scrollPosition()));

#if ENABLE(TEXT_SELECTION)
    ASSERT(isSelectionRoot());
#endif
    LogicalSelectionOffsetCaches cache;
    LayoutUnit lastTop;
    LayoutUnit lastLeft = logicalLeftSelectionOffset(*this, lastTop, cache);
    LayoutUnit lastRight = logicalRightSelectionOffset(*this, lastTop, cache);
    
    return selectionGaps(*this, offsetFromRepaintContainer, IntSize(), lastTop, lastLeft, lastRight, cache);
}

void RenderBlock::paintSelection(PaintInfo& paintInfo, const LayoutPoint& paintOffset)
{
#if ENABLE(TEXT_SELECTION)
    if (shouldPaintSelectionGaps() && paintInfo.phase == PaintPhase::Foreground) {
        ASSERT(isSelectionRoot());
        LogicalSelectionOffsetCaches cache;
        LayoutUnit lastTop;
        LayoutUnit lastLeft = logicalLeftSelectionOffset(*this, lastTop, cache);
        LayoutUnit lastRight = logicalRightSelectionOffset(*this, lastTop, cache);
        GraphicsContextStateSaver stateSaver(paintInfo.context());

        LayoutRect gapRectsBounds = selectionGaps(*this, paintOffset, LayoutSize(), lastTop, lastLeft, lastRight, cache, &paintInfo);
        if (!gapRectsBounds.isEmpty()) {
            if (CheckedPtr layer = enclosingLayer()) {
                gapRectsBounds.moveBy(-paintOffset);
                if (!hasLayer()) {
                    gapRectsBounds = localToContainerQuad(FloatRect(gapRectsBounds), &layer->renderer()).enclosingBoundingBox();
                    if (layer->renderer().isRenderBox())
                        gapRectsBounds.moveBy(protect(layer->renderBox())->scrollPosition());
                }
                layer->addBlockSelectionGapsBounds(gapRectsBounds);
            }
        }
    }
#else
    UNUSED_PARAM(paintInfo);
    UNUSED_PARAM(paintOffset);
#endif
}

static void clipOutOutOfFlowBoxes(const PaintInfo& paintInfo, const RenderBlock& containingBlock, const LayoutPoint& containingBlockPhysicalPosition)
{
    auto* outOfFlowBoxes = containingBlock.outOfFlowBoxes();
    if (!outOfFlowBoxes)
        return;

    for (CheckedRef outOfFlowBox : *outOfFlowBoxes) {
        LayoutRect borderBox { outOfFlowBox->location(), outOfFlowBox->borderBoxSize() };
        containingBlock.blockStartRelativeToPhysical(borderBox);
        borderBox.moveBy(containingBlockPhysicalPosition);
        paintInfo.context().clipOut(snapRectToDevicePixels(borderBox, containingBlock.document().deviceScaleFactor()));
    }
}

LayoutUnit blockDirectionOffset(RenderBlock& rootBlock, const LayoutSize& offsetFromRootBlock)
{
    return rootBlock.isHorizontalWritingMode() ? offsetFromRootBlock.height() : offsetFromRootBlock.width();
}

LayoutUnit inlineDirectionOffset(RenderBlock& rootBlock, const LayoutSize& offsetFromRootBlock)
{
    return rootBlock.isHorizontalWritingMode() ? offsetFromRootBlock.width() : offsetFromRootBlock.height();
}

LayoutRect RenderBlock::logicalRectToPhysicalRect(const LayoutPoint& rootBlockPhysicalPosition, const LayoutRect& logicalRect) const
{
    LayoutRect result;
    if (isHorizontalWritingMode())
        result = logicalRect;
    else
        result = LayoutRect(logicalRect.y(), logicalRect.x(), logicalRect.height(), logicalRect.width());
    blockStartRelativeToPhysical(result);
    result.moveBy(rootBlockPhysicalPosition);
    return result;
}

GapRects RenderBlock::selectionGaps(RenderBlock& rootBlock, const LayoutPoint& rootBlockPhysicalPosition, const LayoutSize& offsetFromRootBlock,
    LayoutUnit& lastLogicalTop, LayoutUnit& lastLogicalLeft, LayoutUnit& lastLogicalRight, const LogicalSelectionOffsetCaches& cache, const PaintInfo* paintInfo)
{
    // IMPORTANT: Callers of this method that intend for painting to happen need to do a save/restore.
    // Clip out floating and positioned objects when painting selection gaps.
    if (paintInfo) {
        // Note that we don't clip out overflow for positioned objects.  We just stick to the border box.
        LayoutRect physicalBlockRect(offsetFromRootBlock.width(), offsetFromRootBlock.height(), borderBoxWidth(), borderBoxHeight());
        rootBlock.blockStartRelativeToPhysical(physicalBlockRect);
        physicalBlockRect.moveBy(rootBlockPhysicalPosition);
        clipOutOutOfFlowBoxes(*paintInfo, *this, physicalBlockRect.location());
        if (isBody() || isDocumentElementRenderer()) { // The <body> must make sure to examine its containingBlock's positioned objects.
            // Their boxes are mapped to the border box of this block, which paints at physicalBlockRect unless this block is scrolled.
            auto borderBoxPosition = physicalBlockRect.location() + toLayoutSize(scrollPosition());
            for (CheckedPtr ancestor = containingBlock(); ancestor && !is<RenderView>(*ancestor); ancestor = ancestor->containingBlock()) {
                auto* outOfFlowBoxes = ancestor->outOfFlowBoxes();
                if (!outOfFlowBoxes)
                    continue;
                for (CheckedRef outOfFlowBox : *outOfFlowBoxes) {
                    auto borderBox = LayoutRect { absoluteToLocalQuad(outOfFlowBox->localToAbsoluteQuad(FloatRect { outOfFlowBox->borderBoxRect() })).boundingBox() };
                    borderBox.moveBy(borderBoxPosition);
                    paintInfo->context().clipOut(snapRectToDevicePixels(borderBox, document().deviceScaleFactor()));
                }
            }
        }
        clipOutFloatingBoxes(rootBlock, paintInfo, rootBlockPhysicalPosition, offsetFromRootBlock);
    }

    // FIXME: overflow: auto/scroll fragments need more math here, since painting in the border box is different from painting in the padding box (one is scrolled, the other is fixed).
    if (!is<RenderBlockFlow>(*this)) {
        // FIXME: Make multi-column selection gap filling work someday.
        return { };
    }

    if (isFlexItem() || isGridItem() || isDeprecatedFlexItem()) {
        // FIXME: Adding a selection gap to these blocks would produce correct (visual) result only if we could also paint selection gaps between them,
        // as we do for blocks in a BFC. Returning an empty gap rect here means we only paint the selection over the content,
        // as opposed to expand it all the way to the end of the container.
        return { };
    }

    if (isTransformed() || style().columnSpan() == ColumnSpan::All || isRenderFragmentedFlow()) {
        // FIXME: We should learn how to gap fill multiple columns and transforms eventually.
        lastLogicalTop = blockDirectionOffset(rootBlock, offsetFromRootBlock) + logicalHeight();
        lastLogicalLeft = logicalLeftSelectionOffset(rootBlock, logicalHeight(), cache);
        lastLogicalRight = logicalRightSelectionOffset(rootBlock, logicalHeight(), cache);
        return { };
    }

    // Intrinsic padding counts as padding, so a short cell in a tall row stops at its content.
    bool isTableCell = isRenderTableCell();
    if (isTableCell) {
        auto contentLogicalTop = borderAndPaddingBefore();
        lastLogicalTop = blockDirectionOffset(rootBlock, offsetFromRootBlock) + contentLogicalTop;
        lastLogicalLeft = logicalLeftSelectionOffset(rootBlock, contentLogicalTop, cache);
        lastLogicalRight = logicalRightSelectionOffset(rootBlock, contentLogicalTop, cache);
    }

    GapRects result;
    if (childrenInline())
        result = inlineSelectionGaps(rootBlock, rootBlockPhysicalPosition, offsetFromRootBlock, lastLogicalTop, lastLogicalLeft, lastLogicalRight, cache, paintInfo);
    else
        result = blockSelectionGaps(rootBlock, rootBlockPhysicalPosition, offsetFromRootBlock, lastLogicalTop, lastLogicalLeft, lastLogicalRight, cache, paintInfo);

    // Fill the vertical gap all the way to the bottom of our block if the selection extends past our block.
    if (&rootBlock == this && (selectionState() != HighlightState::Both && selectionState() != HighlightState::End)) {
        auto logicalBottom = isTableCell ? logicalHeight() - borderAndPaddingAfter() : logicalHeight();
        result.uniteCenter(blockSelectionGap(rootBlock, rootBlockPhysicalPosition, offsetFromRootBlock,
            lastLogicalTop, lastLogicalLeft, lastLogicalRight, logicalBottom, cache, paintInfo));
    }

    return result;
}

NODELETE GapRects RenderBlock::inlineSelectionGaps(RenderBlock&, const LayoutPoint&, const LayoutSize&, LayoutUnit&, LayoutUnit&, LayoutUnit&, const LogicalSelectionOffsetCaches&, const PaintInfo*)
{
    ASSERT_NOT_REACHED();
    return GapRects();
}

GapRects RenderBlock::blockSelectionGaps(RenderBlock& rootBlock, const LayoutPoint& rootBlockPhysicalPosition, const LayoutSize& offsetFromRootBlock,
    LayoutUnit& lastLogicalTop, LayoutUnit& lastLogicalLeft, LayoutUnit& lastLogicalRight, const LogicalSelectionOffsetCaches& cache, const PaintInfo* paintInfo)
{
    ASSERT(!isSkippedContent());

    if (isSkippedContentRoot(*this))
        return { };

    // Jump right to the first block child that contains some selected objects.
    CheckedPtr<RenderBox> curr;
    for (curr = firstChildBox(); curr && curr->selectionState() == HighlightState::None; curr = curr->nextSiblingBox()) { }
    
    if (!curr)
        return { };

    LogicalSelectionOffsetCaches childCache(*this, cache);

    GapRects result;
    for (bool sawSelectionEnd = false; curr && !sawSelectionEnd; curr = curr->nextSiblingBox()) {
        HighlightState childState = curr->selectionState();
        if (childState == HighlightState::Both || childState == HighlightState::End)
            sawSelectionEnd = true;

        if (curr->isFloatingOrOutOfFlowPositioned())
            continue; // We must be a normal flow object in order to even be considered.

        if (curr->isInFlowPositioned() && curr->hasLayer()) {
            // If the relposition offset is anything other than 0, then treat this just like an absolute positioned element.
            // Just disregard it completely.
            LayoutSize relOffset = curr->layer()->offsetForInFlowPosition();
            if (relOffset.width() || relOffset.height())
                continue;
        }

        // FIXME: Eventually we won't special-case table and other layout roots like this.
        auto propagatesSelectionToChildren = isAnyOf<RenderTable, RenderFlexibleBox, RenderDeprecatedFlexibleBox, RenderGrid>(*curr);
        auto paintsOwnSelection = curr->shouldPaintSelectionGaps() || propagatesSelectionToChildren;
        bool fillBlockGaps = paintsOwnSelection || (curr->canBeSelectionLeaf() && childState != HighlightState::None);
        if (fillBlockGaps) {
            // We need to fill the vertical gap above this object.
            if (childState == HighlightState::End || childState == HighlightState::Inside) {
                // Fill the gap above the object.
                result.uniteCenter(blockSelectionGap(rootBlock, rootBlockPhysicalPosition, offsetFromRootBlock,
                    lastLogicalTop, lastLogicalLeft, lastLogicalRight, curr->logicalTop(), cache, paintInfo));
            }

            // Only fill side gaps for objects that paint their own selection if we know for sure the selection is going to extend all the way *past*
            // our object.  We know this if the selection did not end inside our object.
            if (paintsOwnSelection && (childState == HighlightState::Start || sawSelectionEnd))
                childState = HighlightState::None;

            // Fill side gaps on this object based off its state.
            bool leftGap, rightGap;
            getSelectionGapInfo(childState, leftGap, rightGap);

            if (leftGap)
                result.uniteLeft(logicalLeftSelectionGap(rootBlock, rootBlockPhysicalPosition, offsetFromRootBlock, this, curr->logicalLeft(), curr->logicalTop(), curr->logicalHeight(), cache, paintInfo));
            if (rightGap)
                result.uniteRight(logicalRightSelectionGap(rootBlock, rootBlockPhysicalPosition, offsetFromRootBlock, this, curr->logicalRight(), curr->logicalTop(), curr->logicalHeight(), cache, paintInfo));

            // Update lastLogicalTop to be just underneath the object.  lastLogicalLeft and lastLogicalRight extend as far as
            // they can without bumping into floating or positioned objects.  Ideally they will go right up
            // to the border of the root selection block.
            lastLogicalTop = blockDirectionOffset(rootBlock, offsetFromRootBlock) + curr->logicalBottom();
            lastLogicalLeft = logicalLeftSelectionOffset(rootBlock, curr->logicalBottom(), cache);
            lastLogicalRight = logicalRightSelectionOffset(rootBlock, curr->logicalBottom(), cache);
        } else if (childState != HighlightState::None) {
            if (CheckedPtr renderBlock = dynamicDowncast<RenderBlock>(*curr)) {
                // We must be a block that has some selected object inside it, so recur.
                result.unite(renderBlock->selectionGaps(rootBlock, rootBlockPhysicalPosition, LayoutSize(offsetFromRootBlock.width() + curr->x(), offsetFromRootBlock.height() + curr->y()),
                    lastLogicalTop, lastLogicalLeft, lastLogicalRight, childCache, paintInfo));
            }
        }
    }
    return result;
}

LayoutRect RenderBlock::blockSelectionGap(RenderBlock& rootBlock, const LayoutPoint& rootBlockPhysicalPosition, const LayoutSize& offsetFromRootBlock,
    LayoutUnit lastLogicalTop, LayoutUnit lastLogicalLeft, LayoutUnit lastLogicalRight, LayoutUnit logicalBottom, const LogicalSelectionOffsetCaches& cache, const PaintInfo* paintInfo)
{
    LayoutUnit logicalTop = lastLogicalTop;
    LayoutUnit logicalHeight = blockDirectionOffset(rootBlock, offsetFromRootBlock) + logicalBottom - logicalTop;
    if (logicalHeight <= 0)
        return LayoutRect();

    // Get the selection offsets for the bottom of the gap
    LayoutUnit logicalLeft = std::max(lastLogicalLeft, logicalLeftSelectionOffset(rootBlock, logicalBottom, cache));
    LayoutUnit logicalRight = std::min(lastLogicalRight, logicalRightSelectionOffset(rootBlock, logicalBottom, cache));
    LayoutUnit logicalWidth = logicalRight - logicalLeft;
    if (logicalWidth <= 0)
        return LayoutRect();

    LayoutRect gapRect = rootBlock.logicalRectToPhysicalRect(rootBlockPhysicalPosition, LayoutRect(logicalLeft, logicalTop, logicalWidth, logicalHeight));
    if (paintInfo)
        paintInfo->context().fillRect(snapRectToDevicePixels(gapRect, document().deviceScaleFactor()), selectionBackgroundColor());
    return gapRect;
}

LayoutRect RenderBlock::logicalLeftSelectionGap(RenderBlock& rootBlock, const LayoutPoint& rootBlockPhysicalPosition, const LayoutSize& offsetFromRootBlock, RenderElement* selObj, LayoutUnit logicalLeft, LayoutUnit logicalTop, LayoutUnit logicalHeight, const LogicalSelectionOffsetCaches& cache, const PaintInfo* paintInfo)
{
    LayoutUnit rootBlockLogicalTop = blockDirectionOffset(rootBlock, offsetFromRootBlock) + logicalTop;
    LayoutUnit rootBlockLogicalLeft = std::max(logicalLeftSelectionOffset(rootBlock, logicalTop, cache), logicalLeftSelectionOffset(rootBlock, logicalTop + logicalHeight, cache));
    LayoutUnit rootBlockLogicalRight = std::min(inlineDirectionOffset(rootBlock, offsetFromRootBlock) + logicalLeft,
        std::min(logicalRightSelectionOffset(rootBlock, logicalTop, cache), logicalRightSelectionOffset(rootBlock, logicalTop + logicalHeight, cache)));
    LayoutUnit rootBlockLogicalWidth = rootBlockLogicalRight - rootBlockLogicalLeft;
    if (rootBlockLogicalWidth <= 0)
        return LayoutRect();

    LayoutRect gapRect = rootBlock.logicalRectToPhysicalRect(rootBlockPhysicalPosition, LayoutRect(rootBlockLogicalLeft, rootBlockLogicalTop, rootBlockLogicalWidth, logicalHeight));
    if (paintInfo)
        paintInfo->context().fillRect(snapRectToDevicePixels(gapRect, document().deviceScaleFactor()), selObj->selectionBackgroundColor());
    return gapRect;
}

LayoutRect RenderBlock::logicalRightSelectionGap(RenderBlock& rootBlock, const LayoutPoint& rootBlockPhysicalPosition, const LayoutSize& offsetFromRootBlock, RenderElement* selObj, LayoutUnit logicalRight, LayoutUnit logicalTop, LayoutUnit logicalHeight, const LogicalSelectionOffsetCaches& cache, const PaintInfo* paintInfo)
{
    LayoutUnit rootBlockLogicalTop = blockDirectionOffset(rootBlock, offsetFromRootBlock) + logicalTop;
    LayoutUnit rootBlockLogicalLeft = std::max(inlineDirectionOffset(rootBlock, offsetFromRootBlock) + logicalRight,
        std::max(logicalLeftSelectionOffset(rootBlock, logicalTop, cache), logicalLeftSelectionOffset(rootBlock, logicalTop + logicalHeight, cache)));
    LayoutUnit rootBlockLogicalRight = std::min(logicalRightSelectionOffset(rootBlock, logicalTop, cache), logicalRightSelectionOffset(rootBlock, logicalTop + logicalHeight, cache));
    LayoutUnit rootBlockLogicalWidth = rootBlockLogicalRight - rootBlockLogicalLeft;
    if (rootBlockLogicalWidth <= 0)
        return LayoutRect();

    LayoutRect gapRect = rootBlock.logicalRectToPhysicalRect(rootBlockPhysicalPosition, LayoutRect(rootBlockLogicalLeft, rootBlockLogicalTop, rootBlockLogicalWidth, logicalHeight));
    if (paintInfo)
        paintInfo->context().fillRect(snapRectToDevicePixels(gapRect, document().deviceScaleFactor()), selObj->selectionBackgroundColor());
    return gapRect;
}

void RenderBlock::getSelectionGapInfo(HighlightState state, bool& leftGap, bool& rightGap)
{
    bool ltr = writingMode().isLogicalLeftInlineStart();
    leftGap = (state == RenderObject::HighlightState::Inside) || (state == RenderObject::HighlightState::End && ltr) || (state == RenderObject::HighlightState::Start && !ltr);
    rightGap = (state == RenderObject::HighlightState::Inside) || (state == RenderObject::HighlightState::Start && ltr) || (state == RenderObject::HighlightState::End && !ltr);
}

LayoutUnit RenderBlock::logicalLeftSelectionOffset(RenderBlock& rootBlock, LayoutUnit position, const LogicalSelectionOffsetCaches& cache)
{
    LayoutUnit logicalLeft = logicalLeftOffsetForLine(position);
    if (logicalLeft == logicalLeftOffsetForContent()) {
        if (&rootBlock != this) // The border can potentially be further extended by our containingBlock().
            return cache.containingBlockInfo(*this).logicalLeftSelectionOffset(rootBlock, position + logicalTop());
        return logicalLeft;
    }

    auto* containingBlock = this;
    const LogicalSelectionOffsetCaches* currentCache = &cache;
    while (containingBlock != &rootBlock) {
        logicalLeft += containingBlock->logicalLeft();

        ASSERT(currentCache);
        auto info = currentCache->containingBlockInfo(*containingBlock);
        containingBlock = info.block();
        if (!containingBlock)
            break;
        currentCache = info.cache();
    }
    return logicalLeft;
}

LayoutUnit RenderBlock::logicalRightSelectionOffset(RenderBlock& rootBlock, LayoutUnit position, const LogicalSelectionOffsetCaches& cache)
{
    LayoutUnit logicalRight = logicalRightOffsetForLine(position);
    if (logicalRight == logicalRightOffsetForContent()) {
        if (&rootBlock != this) // The border can potentially be further extended by our containingBlock().
            return cache.containingBlockInfo(*this).logicalRightSelectionOffset(rootBlock, position + logicalTop());
        return logicalRight;
    }

    auto* containingBlock = this;
    const LogicalSelectionOffsetCaches* currentCache = &cache;
    while (containingBlock != &rootBlock) {
        logicalRight += containingBlock->logicalLeft();

        ASSERT(currentCache);
        auto info = currentCache->containingBlockInfo(*containingBlock);
        containingBlock = info.block();
        if (!containingBlock)
            break;
        currentCache = info.cache();
    }
    return logicalRight;
}

void RenderBlock::addPercentHeightDescendant(RenderBox& descendant)
{
    insertIntoTrackedRendererMaps(*this, descendant);
}

void RenderBlock::removePercentHeightDescendant(RenderBox& descendant)
{
    // We query the map directly, rather than looking at style's
    // logicalHeight()/logicalMinHeight()/logicalMaxHeight() since those
    // can change with writing mode/directional changes.
    removeFromTrackedRendererMaps(descendant);
}

TrackedRendererListHashSet* RenderBlock::percentHeightDescendants() const
{
    return percentHeightDescendantsMap ? percentHeightDescendantsMap->get(*this) : nullptr;
}

bool RenderBlock::hasPercentHeightContainerMap()
{
    return percentHeightContainerMap;
}

void RenderBlock::clearPercentHeightDescendantsFrom(RenderBox& parent)
{
    if (!percentHeightContainerMap)
        return;

    for (RenderObject* child = parent.firstChild(); child; child = child->nextInPreOrder(&parent)) {
        if (CheckedPtr box = dynamicDowncast<RenderBox>(*child))
            removeFromTrackedRendererMaps(*box);
    }
}

bool RenderBlock::isContainingBlockAncestorFor(RenderObject& renderer) const
{
    for (const auto* ancestor = renderer.containingBlock(); ancestor; ancestor = ancestor->containingBlock()) {
        if (ancestor == this)
            return true;
    }
    return false;
}

LayoutUnit RenderBlock::textIndentOffset() const
{
    LayoutUnit cw;
    if (style().textIndent().amount.isPercentOrCalculated())
        cw = contentBoxLogicalWidth();
    return Style::evaluate<LayoutUnit>(style().textIndent().amount, cw, style().usedZoomForLength());
}

LayoutUnit RenderBlock::logicalLeftOffsetForContent() const
{
    LayoutUnit logicalLeftOffset = writingMode().isHorizontal() ? borderLeft() + paddingLeft() : borderTop() + paddingTop();
    if (isHorizontalWritingMode() && shouldPlaceVerticalScrollbarOnLeft())
        logicalLeftOffset += verticalScrollbarWidth();
    return logicalLeftOffset;
}

LayoutUnit RenderBlock::logicalRightOffsetForContent() const
{
    LayoutUnit logicalRightOffset = writingMode().isHorizontal() ? borderLeft() + paddingLeft() : borderTop() + paddingTop();
    if (isHorizontalWritingMode() && shouldPlaceVerticalScrollbarOnLeft())
        logicalRightOffset += verticalScrollbarWidth();
    logicalRightOffset += contentBoxLogicalWidth();
    return logicalRightOffset;
}

LayoutUnit RenderBlock::adjustLogicalLeftOffsetForLine(LayoutUnit offsetFromFloats) const
{
    LayoutUnit left = offsetFromFloats;

    if (style().lineAlign() == LineAlign::None)
        return left;
    
    // Push in our left offset so that it is aligned with the character grid.
    auto* layoutState = view().frameView().layoutContext().layoutState();
    if (!layoutState)
        return left;

    CheckedPtr lineGrid = layoutState->lineGrid();
    if (!lineGrid || lineGrid->writingMode().computedWritingMode() != writingMode().computedWritingMode())
        return left;

    // FIXME: Should letter-spacing apply? This is complicated since it doesn't apply at the edge?
    float maxCharWidth = protect(lineGrid->style().fontCascade().primaryFont())->maxCharWidth();
    if (!maxCharWidth)
        return left;

    LayoutUnit lineGridOffset = lineGrid->isHorizontalWritingMode() ? layoutState->lineGridOffset().width(): layoutState->lineGridOffset().height();
    LayoutUnit layoutOffset = lineGrid->isHorizontalWritingMode() ? layoutState->layoutOffset().width() : layoutState->layoutOffset().height();
    
    // Push in to the nearest character width (truncated so that we pixel snap left).
    // FIXME: Should be patched when subpixel layout lands, since this calculation doesn't have to pixel snap
    // any more (https://bugs.webkit.org/show_bug.cgi?id=79946).
    // FIXME: This is wrong for RTL (https://bugs.webkit.org/show_bug.cgi?id=79945).
    // FIXME: This doesn't work with columns or fragments (https://bugs.webkit.org/show_bug.cgi?id=79942).
    // FIXME: This doesn't work when the inline position of the object isn't set ahead of time.
    // FIXME: Dynamic changes to the font or to the inline position need to result in a deep relayout.
    // (https://bugs.webkit.org/show_bug.cgi?id=79944)
    float remainder = fmodf(maxCharWidth - fmodf(left + layoutOffset - lineGridOffset, maxCharWidth), maxCharWidth);
    left += remainder;
    return left;
}

LayoutUnit RenderBlock::adjustLogicalRightOffsetForLine(LayoutUnit offsetFromFloats) const
{
    LayoutUnit right = offsetFromFloats;

    if (style().lineAlign() == LineAlign::None)
        return right;
    
    // Push in our right offset so that it is aligned with the character grid.
    auto* layoutState = view().frameView().layoutContext().layoutState();
    if (!layoutState)
        return right;

    CheckedPtr lineGrid = layoutState->lineGrid();
    if (!lineGrid || lineGrid->writingMode().computedWritingMode() != writingMode().computedWritingMode())
        return right;

    // FIXME: Should letter-spacing apply? This is complicated since it doesn't apply at the edge?
    float maxCharWidth = protect(lineGrid->style().fontCascade().primaryFont())->maxCharWidth();
    if (!maxCharWidth)
        return right;

    LayoutUnit lineGridOffset = lineGrid->isHorizontalWritingMode() ? layoutState->lineGridOffset().width(): layoutState->lineGridOffset().height();
    LayoutUnit layoutOffset = lineGrid->isHorizontalWritingMode() ? layoutState->layoutOffset().width() : layoutState->layoutOffset().height();
    
    // Push in to the nearest character width (truncated so that we pixel snap right).
    // FIXME: Should be patched when subpixel layout lands, since this calculation doesn't have to pixel snap
    // any more (https://bugs.webkit.org/show_bug.cgi?id=79946).
    // FIXME: This is wrong for RTL (https://bugs.webkit.org/show_bug.cgi?id=79945).
    // FIXME: This doesn't work with columns or fragments (https://bugs.webkit.org/show_bug.cgi?id=79942).
    // FIXME: This doesn't work when the inline position of the object isn't set ahead of time.
    // FIXME: Dynamic changes to the font or to the inline position need to result in a deep relayout.
    // (https://bugs.webkit.org/show_bug.cgi?id=79944)
    float remainder = fmodf(fmodf(right + layoutOffset - lineGridOffset, maxCharWidth), maxCharWidth);
    right -= ceilf(remainder);
    return right;
}

Node* RenderBlock::nodeForHitTest() const
{
    if (auto type = style().pseudoElementType()) {
        switch (*type) {
        case PseudoElementType::Backdrop:
            // If we're a ::backdrop pseudo-element, we should hit-test to the element that generated it.
            // This matches the behavior that other browsers have.
            for (auto& element : document().topLayerElements()) {
                if (!element->renderer())
                    continue;
                ASSERT(element->renderer()->pseudoElementRenderer(PseudoElementType::Backdrop));
                if (protect(element->renderer())->pseudoElementRenderer(PseudoElementType::Backdrop) == this)
                    return element.ptr();
            }
            ASSERT_NOT_REACHED();
            break;

        case PseudoElementType::ViewTransition:
        case PseudoElementType::ViewTransitionGroup:
        case PseudoElementType::ViewTransitionImagePair:
            // The view transition pseudo-elements should hit-test to their originating element (the document element).
            return document().documentElement();

        case PseudoElementType::Marker:
            // Only an outside marker is a block (an inside one is an inline box). It has no element of its own: hitting it is hitting its list item.
            return RenderBox::nodeForHitTest();

        default:
            break;
        }
    }

    return element();
}

static inline bool isEditingBoundary(RenderElement* ancestor, RenderBox& child)
{
    ASSERT(!ancestor || ancestor->nonPseudoElement());
    ASSERT(child.nonPseudoElement());
    return !ancestor || !ancestor->parent() || (ancestor->hasLayer() && ancestor->parent()->isRenderView())
        || protect(ancestor->nonPseudoElement())->hasEditableStyle() == protect(child.nonPseudoElement())->hasEditableStyle();
}

// FIXME: This function should go on RenderObject as an instance method. Then
// all cases in which positionForPoint recurs could call this instead to
// prevent crossing editable boundaries. This would require many tests.
PositionWithAffinity positionForPointRespectingEditingBoundaries(RenderBlock& parent, RenderBox& child, const LayoutPoint& pointInParentCoordinates, HitTestSource source)
{
    LayoutPoint childLocation = child.location();
    if (child.isInFlowPositioned())
        childLocation += child.offsetForInFlowPosition();

    // FIXME: This is wrong if the child's writing-mode is different from the parent's.
    LayoutPoint pointInChildCoordinates(toLayoutPoint(pointInParentCoordinates - childLocation));

    // If this is an anonymous renderer, we just recur normally
    RefPtr childElement= child.nonPseudoElement();
    if (!childElement)
        return child.positionForPoint(pointInChildCoordinates, source, nullptr);

    // Otherwise, first make sure that the editability of the parent and child agree.
    // If they don't agree, then we return a visible position just before or after the child
    RenderElement* ancestor = &parent;
    while (ancestor && !ancestor->nonPseudoElement())
        ancestor = ancestor->parent();

    // If we can't find an ancestor to check editability on, or editability is unchanged, we recur like normal
    if (isEditingBoundary(ancestor, child))
        return child.positionForPoint(pointInChildCoordinates, source, nullptr);

    // Otherwise return before or after the child, depending on if the click was to the logical left or logical right of the child
    LayoutUnit childMiddle = parent.logicalWidthForChild(child) / 2;
    LayoutUnit logicalLeft = parent.isHorizontalWritingMode() ? pointInChildCoordinates.x() : pointInChildCoordinates.y();
    if (logicalLeft < childMiddle)
        return ancestor->createPositionWithAffinity(childElement->computeNodeIndex(), Affinity::Downstream);
    return ancestor->createPositionWithAffinity(childElement->computeNodeIndex() + 1, Affinity::Upstream);
}

PositionWithAffinity RenderBlock::positionForPointWithInlineChildren(const LayoutPoint&, HitTestSource)
{
    ASSERT_NOT_REACHED();
    return PositionWithAffinity();
}

NODELETE static inline bool isChildHitTestCandidate(const RenderBox& box, HitTestSource source)
{
    auto isVisible = (source == HitTestSource::Script ? box.usedStyle().scriptObservableVisibility() : box.usedStyle().visibility()) == UsedVisibility::Visible;
    return box.borderBoxHeight() && isVisible && !box.isOutOfFlowPositioned() && !box.isRenderFragmentedFlow();
}

PositionWithAffinity RenderBlock::positionForPoint(const LayoutPoint& point, HitTestSource source, const RenderFragmentContainer* fragment)
{
    if (isRenderTable())
        return RenderBox::positionForPoint(point, source, fragment);

    if (isBlockLevelReplacedOrAtomicInline()) {
        // FIXME: This seems wrong when the object's writing-mode doesn't match the line's writing-mode.
        LayoutUnit pointLogicalLeft = isHorizontalWritingMode() ? point.x() : point.y();
        LayoutUnit pointLogicalTop = isHorizontalWritingMode() ? point.y() : point.x();

        if (pointLogicalLeft < 0)
            return createPositionWithAffinity(caretMinOffset(), Affinity::Downstream);
        if (pointLogicalLeft >= logicalWidth())
            return createPositionWithAffinity(caretMaxOffset(), Affinity::Downstream);
        if (pointLogicalTop < 0)
            return createPositionWithAffinity(caretMinOffset(), Affinity::Downstream);
        if (pointLogicalTop >= logicalHeight())
            return createPositionWithAffinity(caretMaxOffset(), Affinity::Downstream);
    }
    if (isFlexibleBoxIncludingDeprecated() || isRenderGrid())
        return RenderBox::positionForPoint(point, source, fragment);

    LayoutPoint pointInContents = point;
    offsetForContents(pointInContents);
    LayoutPoint pointInLogicalContents(pointInContents);
    if (!isHorizontalWritingMode())
        pointInLogicalContents = pointInLogicalContents.transposedPoint();

    if (childrenInline()) {
        // The line boxes this walk visits do not include the floats, so a container with a block level box on a line
        // answers a point above its content with that box. Take the leading floats here instead, the way the block
        // level children walk below does.
        auto positionForPointOnLeadingFloat = [&]() -> std::optional<PositionWithAffinity> {
            if (!containsFloats())
                return { };
            CheckedPtr blockFlow = dynamicDowncast<RenderBlockFlow>(*this);
            if (!blockFlow || !blockFlow->hasBlocksInInlineLayout())
                return { };
            for (CheckedRef childBox : childrenOfType<RenderBox>(*this)) {
                if (!childBox->isFloating())
                    return { };
                if (!isChildHitTestCandidate(childBox, source))
                    continue;
                if (pointInLogicalContents.y() < logicalTopForChild(childBox) + logicalHeightForChild(childBox))
                    return positionForPointRespectingEditingBoundaries(*this, childBox, pointInContents, source);
            }
            return { };
        };
        if (auto position = positionForPointOnLeadingFloat())
            return *position;
        return positionForPointWithInlineChildren(pointInLogicalContents, source);
    }

    CheckedPtr lastCandidateBox = lastChildBox();

    CheckedPtr fragmentAtPoint = fragmentAtBlockOffset(pointInLogicalContents.y());
    if (!fragment)
        fragment = fragmentAtPoint.get();

    // Valid candidates in a FragmentedFlow must be rendered by the fragment.
    auto isChildHitTestCandidateInFragment = [&](const RenderBox& box) {
        if (!isChildHitTestCandidate(box, source))
            return false;
        if (!fragment)
            return true;
        if (auto* block = dynamicDowncast<RenderBlock>(box))
            return block->fragmentAtBlockOffset(pointInLogicalContents.y()) == fragment;
        return fragmentAtPoint == fragment;
    };

    while (lastCandidateBox && !isChildHitTestCandidateInFragment(*lastCandidateBox))
        lastCandidateBox = lastCandidateBox->previousSiblingBox();

    // Hit testing includes a box's physical top and left edges, which are its block-end edges in vertical-rl and horizontal-bt.
    bool boxesIncludeBlockEndEdge = writingMode().isBlockFlipped();
    if (lastCandidateBox) {
        if (pointInLogicalContents.y() > logicalTopForChild(*lastCandidateBox)
            || (!boxesIncludeBlockEndEdge && pointInLogicalContents.y() == logicalTopForChild(*lastCandidateBox)))
            return positionForPointRespectingEditingBoundaries(*this, *lastCandidateBox, pointInContents, source);

        for (CheckedRef childBox : childrenOfType<RenderBox>(*this)) {
            if (!isChildHitTestCandidateInFragment(childBox))
                continue;
            auto childLogicalBottom = logicalTopForChild(childBox) + logicalHeightForChild(childBox);
            if (auto* blockFlow = dynamicDowncast<RenderBlockFlow>(childBox))
                childLogicalBottom = std::max(childLogicalBottom, blockFlow->lowestFloatLogicalBottom());
            // We hit child if our click is above the bottom of its padding box (like IE6/7 and FF3).
            if (pointInLogicalContents.y() < childLogicalBottom || (boxesIncludeBlockEndEdge && pointInLogicalContents.y() == childLogicalBottom))
                return positionForPointRespectingEditingBoundaries(*this, childBox, pointInContents, source);
        }
    }

    // We only get here if there are no hit test candidate children below the click.
    return RenderBox::positionForPoint(point, source, fragment);
}

void RenderBlock::offsetForContents(LayoutPoint& offset) const
{
    offset = blockStartRelativeToPhysical(offset);
    offset += toLayoutSize(scrollPosition());
    offset = physicalToBlockStartRelative(offset);
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::computeIntrinsicLogicalWidths() const
{
    ASSERT(!childrenInline());

    auto minLogicalWidth = LayoutUnit { };
    auto maxLogicalWidth = LayoutUnit { };

    if (shouldApplySizeOrInlineSizeContainment()) {
        if (auto width = explicitIntrinsicInnerLogicalWidth()) {
            minLogicalWidth = width.value();
            maxLogicalWidth = width.value();
        }
    } else if (!shouldApplyInlineSizeContainment())
        std::tie(minLogicalWidth, maxLogicalWidth) = computeBlockIntrinsicLogicalWidths();

    maxLogicalWidth = std::max(minLogicalWidth, maxLogicalWidth);

    auto scrollbarWidth = intrinsicScrollbarLogicalWidthIncludingGutter();
    return { minLogicalWidth + scrollbarWidth, maxLogicalWidth + scrollbarWidth };
}

std::optional<LayoutUnit> RenderBlock::fixedLogicalWidthContribution(const Style::PreferredSize& logicalWidth) const
{
    auto fixedLogicalWidth = logicalWidth.tryFixed();
    if (!fixedLogicalWidth || !fixedLogicalWidth->isPositiveOrZero())
        return { };

    // A table cell's fixed width is a minimum rather than the size it contributes, and a zero-width
    // deprecated flex item still flexes, so its 0 is not a usable fixed width either.
    if (isRenderTableCell() || (isDeprecatedFlexItem() && !static_cast<int>(fixedLogicalWidth->resolveZoom(style().usedZoomForLength()))))
        return { };
    // A stretch() takes its margins off, resolved against zero as intrinsicLogicalMarginStartAndEnd() resolves them when adding them back.
    return adjustContentBoxLogicalWidthForBoxSizing(logicalWidth, LayoutUnit { fixedLogicalWidth->resolveZoom(style().usedZoomForLength()) }, 0_lu);
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::logicalWidthContributionsForSize(const Style::PreferredSize& logicalWidth, LayoutUnit minContentLogicalWidth, LayoutUnit maxContentLogicalWidth) const
{
    // Either intrinsic keyword makes both contributions that one size, so the box neither shrinks below
    // it nor grows past it. Both sit behind the aspect-ratio branch in the caller: a ratio transfers the
    // block size across, and that transferred size is what the keyword then stands for, not the content
    // based one, which for an empty box with `height: 100px; aspect-ratio: 1/1` would be zero.
    if (auto contribution = fixedLogicalWidthContribution(logicalWidth))
        return { *contribution, *contribution };

    if (logicalWidth.isMinContent())
        maxContentLogicalWidth = minContentLogicalWidth;
    else if (logicalWidth.isMaxContent())
        minContentLogicalWidth = maxContentLogicalWidth;
    else if (logicalWidth.isFitContentFunction()) {
        // For a percentage argument, "For a preferred size property, treat it as fit-content", which contributes the content sizes.
        if (auto contribution = fitContentFunctionContentLogicalWidthContribution(logicalWidth.fitContentArgument(), minContentLogicalWidth, maxContentLogicalWidth))
            return { *contribution, *contribution };
    }

    if (!logicalWidth.isCalcSize())
        return { minContentLogicalWidth, maxContentLogicalWidth };

    auto calcSize = logicalWidth.calcSize();
    return { resolveCalcSizeLogicalWidth(calcSize, minContentLogicalWidth, 0_lu), resolveCalcSizeLogicalWidth(calcSize, maxContentLogicalWidth, 0_lu) };
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::computeIntrinsicLogicalWidthContributions()
{
    ASSERT(hasInvalidContentLogicalWidths());

    auto& styleToUse = style();
    auto logicalWidth = overridingLogicalWidthForFlexBasisComputation().value_or(styleToUse.logicalWidth());
    if (auto contribution = fixedLogicalWidthContribution(logicalWidth))
        return { *contribution, *contribution };

    if (shouldComputeLogicalWidthFromAspectRatio()) {
        auto maxContentLogicalWidth = std::max(0_lu, computeLogicalWidthFromAspectRatio() - borderAndPaddingLogicalWidth());
        auto minContentLogicalWidth = maxContentLogicalWidth;
        applyAutomaticContentBasedMinimumSize(minContentLogicalWidth, maxContentLogicalWidth);
        return { minContentLogicalWidth, maxContentLogicalWidth };
    }

    auto [minContentLogicalWidth, maxContentLogicalWidth] = computeIntrinsicLogicalWidths();
    if (logicalWidth.isAuto() && !shouldApplySizeOrInlineSizeContainment()
        && (styleToUse.usedAppearance() == StyleAppearance::Checkbox || styleToUse.usedAppearance() == StyleAppearance::Radio)) {
        auto naturalWidth = adjustContentBoxLogicalWidthForBoxSizing(intrinsicLogicalWidth());
        minContentLogicalWidth = std::max(minContentLogicalWidth, naturalWidth);
        maxContentLogicalWidth = std::max(maxContentLogicalWidth, naturalWidth);
    }
    if (overridingLogicalWidthForFlexBasisComputation() && logicalWidth.isCalcSize() && logicalWidth.isAuto()) {
        // A flex-basis used as the main size, where `auto` means the width property rather than the width this box would otherwise take.
        std::tie(minContentLogicalWidth, maxContentLogicalWidth) = logicalWidthContributionsForSize(styleToUse.logicalWidth(), minContentLogicalWidth, maxContentLogicalWidth);
    }
    return logicalWidthContributionsForSize(logicalWidth, minContentLogicalWidth, maxContentLogicalWidth);
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::computeBlockIntrinsicLogicalWidths() const
{
    ASSERT(!shouldApplyInlineSizeContainment());
    auto* containingBlock = this->containingBlock();
    if (!containingBlock) {
        ASSERT_NOT_REACHED();
        return { };
    }

    auto [minLogicalWidth, maxLogicalWidth] = computeIntrinsicLogicalWidthsForFieldsetLegend();

    LayoutUnit floatLeftWidth;
    LayoutUnit floatRightWidth;
    auto nowrap = style().textWrapMode() == TextWrapMode::NoWrap && style().whiteSpaceCollapse() == WhiteSpaceCollapse::Collapse;
    for (auto& childBox : childrenOfType<RenderBox>(*this)) {
        // Positioned children don't affect the min/max width. Legends in fieldsets are skipped here
        // since they compute outside of any one layout system, and an outside list marker hangs outside
        // the content box. Other children excluded from normal layout are only used with block flows,
        // so it's ok to calculate them here.
        if (childBox.isOutOfFlowPositioned() || childBox.isExcludedAndPlacedInBorder() || childBox.isOutsideListMarker())
            continue;

        // Either the box itself of its content avoids floats.
        auto childAvoidsFloats = childBox.avoidsFloats() || (childBox.isAnonymousBlock() && childBox.childrenInline());
        if (childBox.isFloating() || childAvoidsFloats) {
            LayoutUnit floatTotalWidth = floatLeftWidth + floatRightWidth;
            auto childUsedClear = childBox.usedStyle().clear();
            if (childUsedClear == UsedClear::Left || childUsedClear == UsedClear::Both) {
                maxLogicalWidth = std::max(floatTotalWidth, maxLogicalWidth);
                floatLeftWidth = 0.f;
            }
            if (childUsedClear == UsedClear::Right || childUsedClear == UsedClear::Both) {
                maxLogicalWidth = std::max(floatTotalWidth, maxLogicalWidth);
                floatRightWidth = 0.f;
            }
        }

        auto [marginStart, marginEnd] = intrinsicLogicalMarginStartAndEnd(childBox);
        auto margin = marginStart + marginEnd;

        // An orthogonal child contributes its block-axis size (its logical height) to our inline axis
        auto [childMinContentInParentInlineAxis, childMaxContentInParentInlineAxis] = [&] -> std::pair<LayoutUnit, LayoutUnit> {
            auto& box = const_cast<RenderBox&>(childBox);
            if (writingMode().isOrthogonal(box.writingMode())) {
                auto intrinsicBlockSize = box.computeIntrinsicLogicalHeight();
                return { intrinsicBlockSize, intrinsicBlockSize };
            }
            return computeChildIntrinsicLogicalWidths(box);
        }();

        auto logicalWidth = childMinContentInParentInlineAxis + margin;
        minLogicalWidth = std::max(logicalWidth, minLogicalWidth);

        // IE ignores tables for calculation of nowrap. Makes some sense.
        if (nowrap && !childBox.isRenderTable())
            maxLogicalWidth = std::max(logicalWidth, maxLogicalWidth);

        logicalWidth = childMaxContentInParentInlineAxis + margin;

        if (!childBox.isFloating()) {
            if (childAvoidsFloats) {
                // Determine a left and right max value based off whether or not the floats can fit in the
                // margins of the object.  For negative margins, we will attempt to overlap the float if the negative margin
                // is smaller than the float width.
                bool ltr = containingBlock->writingMode().isLogicalLeftInlineStart();
                LayoutUnit marginLogicalLeft = ltr ? marginStart : marginEnd;
                LayoutUnit marginLogicalRight = ltr ? marginEnd : marginStart;
                LayoutUnit maxLeft = marginLogicalLeft > 0 ? std::max(floatLeftWidth, marginLogicalLeft) : floatLeftWidth + marginLogicalLeft;
                LayoutUnit maxRight = marginLogicalRight > 0 ? std::max(floatRightWidth, marginLogicalRight) : floatRightWidth + marginLogicalRight;
                logicalWidth = childMaxContentInParentInlineAxis + maxLeft + maxRight;
                logicalWidth = std::max(logicalWidth, floatLeftWidth + floatRightWidth);
            } else
                maxLogicalWidth = std::max(floatLeftWidth + floatRightWidth, maxLogicalWidth);
            floatLeftWidth = 0.f;
            floatRightWidth = 0.f;
        }

        if (childBox.isFloating()) {
            if (childBox.usedStyle().floating() == UsedFloat::Left)
                floatLeftWidth += logicalWidth;
            else
                floatRightWidth += logicalWidth;
        } else
            maxLogicalWidth = std::max(logicalWidth, maxLogicalWidth);
    }

    // Always make sure these values are non-negative.
    minLogicalWidth = std::max(0_lu, minLogicalWidth);
    maxLogicalWidth = std::max(0_lu, maxLogicalWidth);

    maxLogicalWidth = std::max(floatLeftWidth + floatRightWidth, maxLogicalWidth);

    return { minLogicalWidth, maxLogicalWidth };
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::computeChildIntrinsicLogicalWidths(RenderBox& childBox) const
{
    ASSERT(childBox.isHorizontalWritingMode() == isHorizontalWritingMode());

    auto minLogicalWidth = LayoutUnit { };
    auto maxLogicalWidth = LayoutUnit { };

    auto childIntrinsicLogicalWidths = [&] {
        return std::pair<LayoutUnit, LayoutUnit> { childBox.minContentLogicalWidthContribution(), childBox.maxContentLogicalWidthContribution() };
    };
    // When this is a flex container, set up the cross-axis size override on the
    // child so that its preferred-widths computation sees the flex line's cross
    // size in scope. Previously this was a virtual hook the flex container
    // overrode; folded inline since flex is the only container that needs it.
    if (isRenderFlexibleBox()) {
        auto definiteCrossSizeScope = LayoutIntegration::FlexItemDefiniteCrossSizeScope { childBox, LayoutIntegration::FlexItemDefiniteCrossSizeScope::InvalidateContentWidths::Yes };
        auto intrinsicWidthComputationScope = LayoutIntegration::FlexItemIntrinsicWidthComputationScope { childBox };
        std::tie(minLogicalWidth, maxLogicalWidth) = childIntrinsicLogicalWidths();
    } else
        std::tie(minLogicalWidth, maxLogicalWidth) = childIntrinsicLogicalWidths();

    auto applyBlockIntrinsicKeyword = [&] {
        // For non-replaced blocks if the inline size is min|max-content or a definite
        // size the min|max-content contribution is that size plus border, padding and
        // margin https://drafts.csswg.org/css-sizing/#block-intrinsic
        if (!is<RenderBlock>(childBox))
            return;
        auto& computedInlineSize = childBox.style().logicalWidth();
        if (computedInlineSize.isMaxContent()) {
            minLogicalWidth = maxLogicalWidth;
            return;
        }
        if (computedInlineSize.isMinContent())
            maxLogicalWidth = minLogicalWidth;
    };
    applyBlockIntrinsicKeyword();

    return { minLogicalWidth, maxLogicalWidth };
}

bool RenderBlock::hasLineIfEmpty() const
{
    RefPtr element = this->element();
    return element && element->isRootEditableElement();
}

std::optional<LayoutUnit> RenderBlock::firstLineBaseline() const
{
    if (shouldApplyLayoutContainment())
        return { };

    if (isWritingModeRoot() && !isFlexItem())
        return { };

    auto firstInFlowBaseline = [&] -> std::optional<LayoutUnit> {
        for (CheckedPtr child = firstInFlowChildBox(); child; child = child->nextInFlowSiblingBox()) {
            if ((child->isLegend() && child->isExcludedFromNormalLayout()) || child->isOutsideListMarker())
                continue;
            if (auto baseline = child->firstLineBaseline())
                return child->logicalTop() + *baseline;
        }
        return { };
    };
    return firstInFlowBaseline();
}

std::optional<LayoutUnit> RenderBlock::lastLineBaseline() const
{
    if (shouldApplyLayoutContainment())
        return { };

    if (isWritingModeRoot() && !isFlexItem())
        return { };

    auto lastInFlowBaseline = [&] -> std::optional<LayoutUnit> {
        for (CheckedPtr child = lastInFlowChildBox(); child; child = child->previousInFlowSiblingBox()) {
            if ((child->isLegend() && child->isExcludedFromNormalLayout()) || child->isOutsideListMarker())
                continue;
            // CSS Align §9.1: for legacy reasons a block container that is a block-axis scroll container has its last baseline at its block-end margin edge.
            auto isBlockAxisScrollContainer = is<RenderBlockFlow>(*child) && !child->isWritingModeRoot() && (child->isHorizontalWritingMode() ? child->isScrollContainerY() : child->isScrollContainerX());
            if (isBlockAxisScrollContainer)
                return child->logicalTop() + child->logicalHeight() + child->marginAfter(writingMode());
            if (auto baseline = child->lastLineBaseline())
                return child->logicalTop() + *baseline;
        }
        return { };
    };
    return lastInFlowBaseline();
}

NODELETE static inline bool isRenderBlockFlowOrRenderButton(RenderElement& renderElement)
{
    // We include isRenderButton in this check because buttons are implemented
    // using flex box but should still support first-line|first-letter.
    // The flex box and specs require that flex box and grid do not support
    // first-line|first-letter, though.
    // FIXME: Remove when buttons are implemented with align-items instead of
    // flex box.
    return renderElement.isRenderBlockFlow() || renderElement.isRenderButton();
}

static inline CheckedPtr<RenderBlock> findFirstLetterBlock(RenderBlock* start)
{
    CheckedPtr firstLetterBlock = start;
    while (true) {
        bool canHaveFirstLetterRenderer = firstLetterBlock->style().hasPseudoStyle(PseudoElementType::FirstLetter)
            && firstLetterBlock->canHaveGeneratedChildren()
            && isRenderBlockFlowOrRenderButton(*firstLetterBlock);
        if (canHaveFirstLetterRenderer)
            return firstLetterBlock;

        CheckedPtr parentBlock = firstLetterBlock->parent();
        if (firstLetterBlock->isBlockLevelReplacedOrAtomicInline() || !parentBlock || parentBlock->firstChild() != firstLetterBlock
            || !isRenderBlockFlowOrRenderButton(*parentBlock))
            return nullptr;
        firstLetterBlock = downcast<RenderBlock>(parentBlock);
    } 

    return nullptr;
}

std::pair<RenderObject*, RenderElement*> RenderBlock::firstLetterAndContainer(RenderObject* skipThisAsFirstLetter)
{
    // Don't recur
    if (style().pseudoElementType() == PseudoElementType::FirstLetter)
        return { };
    
    // FIXME: We need to destroy the first-letter object if it is no longer the first child. Need to find
    // an efficient way to check for that situation though before implementing anything.
    CheckedPtr<RenderElement> firstLetterContainer = findFirstLetterBlock(this);
    if (!firstLetterContainer)
        return { };
    
    // Drill into inlines looking for our first text descendant.
    CheckedPtr firstLetter = firstLetterContainer->firstChild();
    while (firstLetter) {
        if (is<RenderText>(*firstLetter)) {
            if (firstLetter == skipThisAsFirstLetter) {
                firstLetter = firstLetter->nextSibling();
                continue;
            }
            break;
        }

        CheckedRef current = downcast<RenderElement>(*firstLetter);
        if (current->style().isListMarkerStyle())
            firstLetter = current->nextSibling();
        else if (current->isFloatingOrOutOfFlowPositioned()) {
            if (current->style().pseudoElementType() == PseudoElementType::FirstLetter) {
                firstLetter = current->firstChild();
                break;
            }
            firstLetter = current->nextSibling();
        } else if (current->isBlockLevelReplacedOrAtomicInline() || isAnyOf<RenderButton, RenderMenuList>(current))
            break;
        else if (current->isFlexibleBoxIncludingDeprecated() || current->isRenderGrid())
            return { };
        else if (current->style().hasPseudoStyle(PseudoElementType::FirstLetter) && current->canHaveGeneratedChildren())  {
            // We found a lower-level node with first-letter, which supersedes the higher-level style
            firstLetterContainer = current.ptr();
            firstLetter = current->firstChild();
        } else
            firstLetter = current->firstChild();
    }
    
    if (!firstLetter)
        return { };

    return { firstLetter, firstLetterContainer };
}

RenderFragmentedFlow* RenderBlock::cachedEnclosingFragmentedFlow() const
{
    RenderBlockRareData* rareData = blockRareData();

    if (!rareData || !rareData->m_enclosingFragmentedFlow)
        return nullptr;

    return rareData->m_enclosingFragmentedFlow.value().get();
}

bool RenderBlock::cachedEnclosingFragmentedFlowNeedsUpdate() const
{
    RenderBlockRareData* rareData = blockRareData();

    if (!rareData || !rareData->m_enclosingFragmentedFlow)
        return true;

    return false;
}

void RenderBlock::setCachedEnclosingFragmentedFlowNeedsUpdate()
{
    RenderBlockRareData& rareData = ensureBlockRareData();
    rareData.m_enclosingFragmentedFlow = std::nullopt;
}

RenderFragmentedFlow* RenderBlock::updateCachedEnclosingFragmentedFlow(RenderFragmentedFlow* fragmentedFlow) const
{
    if (!fragmentedFlow) {
        if (auto* rareData = const_cast<RenderBlock&>(*this).blockRareData())
            rareData->m_enclosingFragmentedFlow = { };
        return { };
    }

    const_cast<RenderBlock&>(*this).ensureBlockRareData().m_enclosingFragmentedFlow = fragmentedFlow;
    return fragmentedFlow;
}

RenderFragmentedFlow* RenderBlock::locateEnclosingFragmentedFlow() const
{
    RenderBlockRareData* rareData = blockRareData();
    if (!rareData || !rareData->m_enclosingFragmentedFlow)
        return updateCachedEnclosingFragmentedFlow(protect(RenderBox::locateEnclosingFragmentedFlow()));

    ASSERT(rareData->m_enclosingFragmentedFlow.value() == RenderBox::locateEnclosingFragmentedFlow());
    return rareData->m_enclosingFragmentedFlow.value().get();
}

void RenderBlock::resetEnclosingFragmentedFlowAndChildInfoIncludingDescendants(RenderFragmentedFlow* fragmentedFlow)
{
    if (fragmentedFlowState() == FragmentedFlowState::NotInsideFlow)
        return;

    if (auto* cachedFragmentedFlow = cachedEnclosingFragmentedFlow())
        fragmentedFlow = cachedFragmentedFlow;
    setCachedEnclosingFragmentedFlowNeedsUpdate();
    RenderElement::resetEnclosingFragmentedFlowAndChildInfoIncludingDescendants(fragmentedFlow);
}

LayoutUnit RenderBlock::paginationStrut() const
{
    RenderBlockRareData* rareData = blockRareData();
    return rareData ? rareData->m_paginationStrut : 0_lu;
}

LayoutUnit RenderBlock::pageLogicalOffset() const
{
    RenderBlockRareData* rareData = blockRareData();
    return rareData ? rareData->m_pageLogicalOffset : 0_lu;
}

void RenderBlock::setPaginationStrut(LayoutUnit strut)
{
    RenderBlockRareData* rareData = blockRareData();
    if (!rareData) {
        if (!strut)
            return;
        rareData = &ensureBlockRareData();
    }
    rareData->m_paginationStrut = strut;
}

void RenderBlock::setPageLogicalOffset(LayoutUnit logicalOffset)
{
    RenderBlockRareData* rareData = blockRareData();
    if (!rareData) {
        if (!logicalOffset)
            return;
        rareData = &ensureBlockRareData();
    }
    rareData->m_pageLogicalOffset = logicalOffset;
}

LayoutUnit RenderBlock::offsetFromLogicalTopOfFirstPage() const
{
    auto* layoutState = view().frameView().layoutContext().layoutState();
    if (layoutState && !layoutState->isPaginated())
        return 0;

    if (CheckedPtr fragmentedFlow = enclosingFragmentedFlow())
        return fragmentedFlow->offsetFromLogicalTopOfFirstFragment(this);

    if (layoutState) {
        ASSERT(layoutState->renderer() == this);

        LayoutSize offsetDelta = layoutState->layoutOffset() - layoutState->pageOffset();
        return isHorizontalWritingMode() ? offsetDelta.height() : offsetDelta.width();
    }
    
    ASSERT_NOT_REACHED();
    return 0;
}

RenderFragmentContainer* RenderBlock::fragmentAtBlockOffset(LayoutUnit blockOffset) const
{
    if (CheckedPtr fragmentedFlow = enclosingFragmentedFlow(); fragmentedFlow && fragmentedFlow->hasValidFragmentInfo())
        return fragmentedFlow->fragmentAtBlockOffset(this, offsetFromLogicalTopOfFirstPage() + blockOffset, true);

    return nullptr;
}

static bool canComputeFragmentRangeForBox(const RenderBlock& parentBlock, const RenderBox& childBox, const RenderFragmentedFlow& enclosingFragmentedFlow)
{
    if (!enclosingFragmentedFlow.hasFragments())
        return false;

    if (!childBox.canHaveOutsideFragmentRange())
        return false;

    return enclosingFragmentedFlow.hasCachedFragmentRangeForBox(parentBlock);
}

bool RenderBlock::childBoxIsUnsplittableForFragmentation(const RenderBox& child) const
{
    CheckedPtr fragmentedFlow = enclosingFragmentedFlow();
    bool checkColumnBreaks = fragmentedFlow && fragmentedFlow->shouldCheckColumnBreaks();
    bool checkPageBreaks = !checkColumnBreaks && view().frameView().layoutContext().layoutState()->pageLogicalHeight();
    return child.isUnsplittableForPagination() || child.style().breakInside() == BreakInside::Avoid
        || (checkColumnBreaks && child.style().breakInside() == BreakInside::AvoidColumn)
        || (checkPageBreaks && child.style().breakInside() == BreakInside::AvoidPage);
}

void RenderBlock::computeFragmentRangeForBoxChild(const RenderBox& box) const
{
    CheckedPtr fragmentedFlow = enclosingFragmentedFlow();
    ASSERT(fragmentedFlow && canComputeFragmentRangeForBox(*this, box, *fragmentedFlow));
    ASSERT(box.fragmentedFlowState() == FragmentedFlowState::InsideFlow);

    CheckedPtr<RenderFragmentContainer> startFragment;
    CheckedPtr<RenderFragmentContainer> endFragment;
    LayoutUnit offsetFromLogicalTopOfFirstFragment = box.offsetFromLogicalTopOfFirstPage();
    if (childBoxIsUnsplittableForFragmentation(box))
        startFragment = endFragment = fragmentedFlow->fragmentAtBlockOffset(this, offsetFromLogicalTopOfFirstFragment, true);
    else {
        startFragment = fragmentedFlow->fragmentAtBlockOffset(this, offsetFromLogicalTopOfFirstFragment, true);
        endFragment = fragmentedFlow->fragmentAtBlockOffset(this, offsetFromLogicalTopOfFirstFragment + logicalHeightForChild(box), true);
    }

    fragmentedFlow->setFragmentRangeForBox(box, startFragment, endFragment);
}

void RenderBlock::estimateFragmentRangeForBoxChild(const RenderBox& box) const
{
    CheckedPtr fragmentedFlow = enclosingFragmentedFlow();
    if (!fragmentedFlow || box.fragmentedFlowState() == FragmentedFlowState::NotInsideFlow || !canComputeFragmentRangeForBox(*this, box, *fragmentedFlow))
        return;

    if (childBoxIsUnsplittableForFragmentation(box)) {
        computeFragmentRangeForBoxChild(box);
        return;
    }

    auto estimatedValues = box.computeLogicalHeight(RenderFragmentedFlow::maxLogicalHeight(), logicalTopForChild(box));
    LayoutUnit offsetFromLogicalTopOfFirstFragment = box.offsetFromLogicalTopOfFirstPage();
    CheckedPtr startFragment = fragmentedFlow->fragmentAtBlockOffset(this, offsetFromLogicalTopOfFirstFragment, true);
    CheckedPtr endFragment = fragmentedFlow->fragmentAtBlockOffset(this, offsetFromLogicalTopOfFirstFragment + estimatedValues.extent, true);

    fragmentedFlow->setFragmentRangeForBox(box, startFragment, endFragment);
}

bool RenderBlock::updateFragmentRangeForBoxChild(const RenderBox& box) const
{
    CheckedPtr fragmentedFlow = enclosingFragmentedFlow();
    if (!fragmentedFlow || box.fragmentedFlowState() == FragmentedFlowState::NotInsideFlow || !canComputeFragmentRangeForBox(*this, box, *fragmentedFlow))
        return false;

    RenderFragmentContainer* startFragment = nullptr;
    RenderFragmentContainer* endFragment = nullptr;
    fragmentedFlow->getFragmentRangeForBox(box, startFragment, endFragment);

    computeFragmentRangeForBoxChild(box);

    RenderFragmentContainer* newStartFragment = nullptr;
    RenderFragmentContainer* newEndFragment = nullptr;
    fragmentedFlow->getFragmentRangeForBox(box, newStartFragment, newEndFragment);


    // Changing the start fragment means we shift everything and a relayout is needed.
    if (newStartFragment != startFragment)
        return true;

    // The fragment range of the box has changed. Some boxes (e.g floats) may have been positioned assuming
    // a different range.
    if (box.needsLayoutAfterFragmentRangeChange() && newEndFragment != endFragment)
        return true;

    return false;
}

LayoutUnit RenderBlock::collapsedMarginBeforeForChild(const RenderBox& child) const
{
    // If the child has the same directionality as we do, then we can just return its
    // collapsed margin.
    if (!child.isWritingModeRoot())
        return child.collapsedMarginBefore();
    
    // The child has a different directionality.  If the child is parallel, then it's just
    // flipped relative to us.  We can use the collapsed margin for the opposite edge.
    if (child.isHorizontalWritingMode() == isHorizontalWritingMode())
        return child.collapsedMarginAfter();
    
    // The child is perpendicular to us, which means its margins don't collapse but are on the
    // "logical left/right" sides of the child box.  We can just return the raw margin in this case.  
    return marginBeforeForChild(child);
}

LayoutUnit RenderBlock::collapsedMarginAfterForChild(const RenderBox& child) const
{
    // If the child has the same directionality as we do, then we can just return its
    // collapsed margin.
    if (!child.isWritingModeRoot())
        return child.collapsedMarginAfter();
    
    // The child has a different directionality.  If the child is parallel, then it's just
    // flipped relative to us.  We can use the collapsed margin for the opposite edge.
    if (child.isHorizontalWritingMode() == isHorizontalWritingMode())
        return child.collapsedMarginBefore();
    
    // The child is perpendicular to us, which means its margins don't collapse but are on the
    // "logical left/right" side of the child box.  We can just return the raw margin in this case.  
    return marginAfterForChild(child);
}

bool RenderBlock::hasMarginBeforeQuirk(const RenderBox& child) const
{
    // If the child has the same directionality as we do, then we can just return its
    // margin quirk.
    if (!child.isWritingModeRoot()) {
        auto* childBlock = dynamicDowncast<RenderBlock>(child);
        return childBlock ? childBlock->hasMarginBeforeQuirk() : child.style().marginBefore().hasQuirk();
    }

    // The child has a different directionality. If the child is parallel, then it's just
    // flipped relative to us. We can use the opposite edge.
    if (child.isHorizontalWritingMode() == isHorizontalWritingMode()) {
        auto* childBlock = dynamicDowncast<RenderBlock>(child);
        return childBlock ? childBlock->hasMarginAfterQuirk() : child.style().marginAfter().hasQuirk();
    }

    // The child is perpendicular to us and box sides are never quirky in html.css, and we don't really care about
    // whether or not authors specified quirky ems, since they're an implementation detail.
    return false;
}

bool RenderBlock::hasMarginAfterQuirk(const RenderBox& child) const
{
    // If the child has the same directionality as we do, then we can just return its
    // margin quirk.
    if (!child.isWritingModeRoot()) {
        auto* childBlock = dynamicDowncast<RenderBlock>(child);
        return childBlock ? childBlock->hasMarginAfterQuirk() : child.style().marginAfter().hasQuirk();
    }

    // The child has a different directionality. If the child is parallel, then it's just
    // flipped relative to us. We can use the opposite edge.
    if (child.isHorizontalWritingMode() == isHorizontalWritingMode()) {
        auto* childBlock = dynamicDowncast<RenderBlock>(child);
        return childBlock ? childBlock->hasMarginBeforeQuirk() : child.style().marginBefore().hasQuirk();
    }

    // The child is perpendicular to us and box sides are never quirky in html.css, and we don't really care about
    // whether or not authors specified quirky ems, since they're an implementation detail.
    return false;
}

ASCIILiteral RenderBlock::renderName() const
{
    if (isBody())
        return "RenderBody"_s; // FIXME: Temporary hack until we know that the regression tests pass.
    if (isFieldset())
        return "RenderFieldSet"_s; // FIXME: Remove eventually, but done to keep tests from breaking.
    if (isFloating())
        return "RenderBlock (floating)"_s;
    if (isOutOfFlowPositioned())
        return "RenderBlock (positioned)"_s;
    if (isAnonymousBlock())
        return "RenderBlock (anonymous)"_s;
    // FIXME: Temporary hack while the new generated content system is being implemented.
    if (isPseudoElement())
        return "RenderBlock (generated)"_s;
    if (isAnonymous())
        return "RenderBlock (generated)"_s;
    if (isRelativelyPositioned())
        return "RenderBlock (relative positioned)"_s;
    if (isStickilyPositioned())
        return "RenderBlock (sticky positioned)"_s;
    return "RenderBlock"_s;
}

String RenderBlock::debugDescription() const
{
    if (isViewTransitionPseudo()) {
        StringBuilder builder;

        builder.append(renderName(), " 0x"_s, hex(reinterpret_cast<uintptr_t>(this), Lowercase));

        builder.append(" ::view-transition"_s);
        if (style().pseudoElementType() != PseudoElementType::ViewTransition) {
            builder.append("-"_s, style().pseudoElementType() == PseudoElementType::ViewTransitionGroup ? "group("_s : "image-pair("_s);
            builder.append(style().pseudoElementNameArgument(), ')');
        }
        return builder.toString();
    }

    return RenderObject::debugDescription();
}

static TextRun constructTextRunFromString(String&& string, const Style::ComputedStyle& style, ExpansionBehavior expansion, TextRunFlags flags)
{
    auto textDirection = TextDirection::LTR;
    bool directionalOverride = style.rtlOrdering() == Order::Visual;
    if (flags != DefaultTextRunFlags) {
        if (flags & RespectDirection)
            textDirection = style.writingMode().bidiDirection();
        if (flags & RespectDirectionOverride)
            directionalOverride |= isOverride(style.unicodeBidi());
    }

    // This replacement doesn't affect string indices. We're replacing a single Unicode code unit with another Unicode code unit.
    auto updatedString = RenderBlock::updateSecurityDiscCharacters(style, WTF::move(string));
    return TextRun(WTF::move(updatedString), 0, 0, expansion, textDirection, directionalOverride);
}

TextRun RenderBlock::constructTextRun(StringView stringView, const Style::ComputedStyle& style, ExpansionBehavior expansion, TextRunFlags flags)
{
    // The TextRun does not own the characters, the caller must keep them alive while the TextRun is used.
    return constructTextRunFromString(stringView.toStringWithoutCopying(), style, expansion, flags);
}

TextRun RenderBlock::constructTextRun(const String& string, const Style::ComputedStyle& style, ExpansionBehavior expansion, TextRunFlags flags)
{
    return constructTextRunFromString(String { string.isNull() ? emptyString() : string }, style, expansion, flags);
}

TextRun RenderBlock::constructTextRun(const AtomString& atomString, const Style::ComputedStyle& style, ExpansionBehavior expansion, TextRunFlags flags)
{
    return constructTextRun(atomString.string(), style, expansion, flags);
}

TextRun RenderBlock::constructTextRun(const RenderText& text, const Style::ComputedStyle& style, ExpansionBehavior expansion)
{
    return constructTextRun(text.stringView(), style, expansion);
}

TextRun RenderBlock::constructTextRun(const RenderText& text, unsigned offset, unsigned length, const Style::ComputedStyle& style, ExpansionBehavior expansion)
{
    unsigned stop = offset + length;
    ASSERT(stop <= text.text().length());
    auto run = constructTextRun(text.stringView(offset, stop), style, expansion);
    // Measure with the same direction and override as inline layout, see Layout::TextUtil::width().
    if (auto direction = Layout::TextUtil::overridingDirection(text)) {
        run.setDirection(*direction);
        run.setDirectionalOverride(true);
    }
    return run;
}

TextRun RenderBlock::constructTextRun(std::span<const Latin1Character> characters, const Style::ComputedStyle& style, ExpansionBehavior expansion)
{
    return constructTextRun(StringView { characters }, style, expansion);
}

TextRun RenderBlock::constructTextRun(std::span<const char16_t> characters, const Style::ComputedStyle& style, ExpansionBehavior expansion)
{
    return constructTextRun(StringView { characters }, style, expansion);
}

bool RenderBlock::hasDefiniteLogicalHeightForPercentageResolutionFromStyle() const
{
    // Whether a percentage or stretch block-size on a descendant resolves to a definite value against this
    // block, from style alone - no transient flex/grid overriding sizes, and no percent-height descendant
    // registration (unlike percentageLogicalHeightIsResolvable). This answers whether THIS block is a definite
    // resolution basis for its descendants; it is NOT "is my own height definite" - a viewport-stretched quirks
    // <body> or an aspect-ratio box answers true while its own height still behaves as auto.
    if (is<RenderView>(*this) || stretchesToViewport())
        return true;

    if (isOutOfFlowPositioned() && !style().logicalTop().isAuto() && !style().logicalBottom().isAuto())
        return true;

    // An out-of-flow box always gets computed used dimensions, even when an ancestor's style height is
    // auto. Percentage and stretch heights resolve against those used dimensions, so they are definite -
    // matching the out-of-flow early-bail in containingBlockForAutoHeightDetectionGeneric.
    if (isOutOfFlowPositioned()) {
        auto& logicalHeight = style().logicalHeight();
        if (logicalHeight.isPercentOrCalculated() || logicalHeight.isStretch())
            return true;
    }

    if (isGridItem() && gridAreaContentLogicalHeight())
        return true;

    if (isFlexItem()) {
        auto hasDefiniteHeight = [&] {
            // §9.8 rule 3: stretched cross-axis items have definite cross size.
            if (FlexFormattingUtils::mainAxisIsFlexItemInlineAxis(*this))
                return FlexFormattingUtils::alignmentForFlexItem(*this) == ItemPosition::Stretch;
            // §9.8 rule 2: definite flex-basis makes post-flexing main size definite.
            auto flexBasis = FlexFormattingUtils::flexBasisForFlexItem(*this);
            if (!flexBasis.isAuto() && !flexBasis.isContent() && !flexBasis.isPercentOrCalculated() && !flexBasis.isIntrinsic())
                return true;
            // §9.8 rule 1: definite container main size makes all items definite.
            return downcast<RenderFlexibleBox>(*parent()).hasDefiniteLogicalHeightForPercentageResolutionFromStyle();
        };
        if (hasDefiniteHeight())
            return true;
    }

    // Percentage and stretch heights are only definite if the ancestor they resolve against is definite.
    auto ancestorHasDefiniteHeight = [&] {
        for (CheckedPtr ancestor = containingBlock(); ancestor; ancestor = ancestor->containingBlock()) {
            if (!ancestor->shouldSkipForPercentageResolution())
                return ancestor->hasDefiniteLogicalHeightForPercentageResolutionFromStyle();
        }
        ASSERT_NOT_REACHED();
        return false;
    };

    auto& logicalHeight = style().logicalHeight();
    if (logicalHeight.isPercentOrCalculated()) {
        if (document().inQuirksMode()) {
            // In quirks mode, percentage heights resolve freely unless inside a flex container (does not apply to stretch).
            CheckedPtr ancestor = containingBlock();
            return !ancestor || !ancestor->isFlexibleBoxIncludingDeprecated();
        }
        return ancestorHasDefiniteHeight();
    }

    if (logicalHeight.isStretch())
        return ancestorHasDefiniteHeight();

    if (shouldComputeLogicalHeightFromAspectRatio())
        return true;

    return !logicalHeight.isAuto() && !logicalHeight.isIntrinsic();
}

std::optional<LayoutUnit> RenderBlock::availableLogicalHeightForPercentageComputation() const
{
    // For anonymous blocks that are skipped during percentage height calculation,
    // we consider them to have an indefinite height.
    if (skipContainingBlockForPercentHeightCalculation(*this, false))
        return { };

    auto availableHeight = [&]() -> std::optional<LayoutUnit> {
        if (auto overridingLogicalHeightForFlex = (isFlexItem() ? downcast<RenderFlexibleBox>(parent())->usedFlexItemOverridingLogicalHeightForPercentageResolution(*this) : std::nullopt))
            return contentBoxLogicalHeight(*overridingLogicalHeightForFlex);

        if (auto overridingLogicalHeightForGrid = (isGridItem() ? overridingBorderBoxLogicalHeight() : std::nullopt))
            return contentBoxLogicalHeight(*overridingLogicalHeightForGrid);

        // Shadow content of a replaced element, sized by RenderReplaced::layoutShadowContent().
        if (auto overridingLogicalHeight = (is<RenderReplaced>(parent()) ? overridingBorderBoxLogicalHeight() : std::nullopt))
            return contentBoxLogicalHeight(*overridingLogicalHeight);

        auto& style = this->style();
        if (auto fixedLogicalHeight = style.logicalHeight().tryFixed()) {
            auto flexBasisOverridesHeight = [&] {
                if (!isFlexItem())
                    return false;
                // When flex-basis is anything other than 'auto', it overrides the
                // specified main axis size. The logical height should not be
                // definite for percentage children when it IS the main axis,
                // because the flex algorithm will use flex-basis, not the CSS
                // height. logicalHeight is the item's block axis (vertical for
                // horizontal WM, horizontal for vertical WM). It aligns with the
                // main axis when they point in different physical directions.
                auto& flexContainer = downcast<RenderFlexibleBox>(*parent());
                return !style.flexBasis().isAuto() && FlexFormattingUtils::isHorizontalFlow(flexContainer) != isHorizontalWritingMode();
            };
            if (!flexBasisOverridesHeight()) {
                auto contentBoxHeight = adjustContentBoxLogicalHeightForBoxSizing(style.logicalHeight(), LayoutUnit { fixedLogicalHeight->resolveZoom(style.usedZoomForLength()) }, containingBlockLogicalWidthForBoxSizing(style.logicalHeight()));
                return std::max(0_lu, constrainContentBoxLogicalHeightByMinMax(contentBoxHeight - scrollbarLogicalHeight(), { }));
            }
        }

        if (shouldComputeLogicalHeightFromAspectRatio()) {
            // blockSizeFromAspectRatio() derives the block size from logicalWidth(). While this box measures its own intrinsic widths it has no inline size yet,
            if (!style.logicalWidth().isSpecified() && layoutContext().isComputingIntrinsicLogicalWidthFor(*this))
                return { };

            return blockSizeFromAspectRatio(
                horizontalBorderAndPaddingExtent(),
                verticalBorderAndPaddingExtent(),
                style.logicalAspectRatio(),
                style.boxSizingForAspectRatio(),
                logicalWidth(),
                style.aspectRatio(),
                isRenderReplaced()
            );
        }

        if (isOutOfFlowPositioned() && (style.logicalHeight().isSpecified() || hasFullyConstrainedLogicalHeight())) {
            // Don't allow this to affect the block' size() member variable, since this
            // can get called while the block is still laying out its kids.
            return std::max(0_lu, computeLogicalHeight(logicalHeight(), 0_lu).extent - borderAndPaddingLogicalHeight() - scrollbarLogicalHeight());
        }

        // `stretch` resolves to the containing block's available size (a definite
        // length) when the containing block itself has a definite height. Treat it
        // as definite for percentage/stretch resolution of children.
        if (isResolveableStretchSize(style.logicalHeight()))
            return std::max(0_lu, computeLogicalHeight(logicalHeight(), 0_lu).extent - borderAndPaddingLogicalHeight() - scrollbarLogicalHeight());

        if (style.logicalHeight().isPercentOrCalculated()) {
            if (auto heightWithScrollbar = computePercentageLogicalHeight(style.logicalHeight())) {
                auto contentBoxHeightWithScrollbar = adjustContentBoxLogicalHeightForBoxSizing(style.logicalHeight(), *heightWithScrollbar, containingBlockLogicalWidthForContent());
                // We need to adjust for min/max height because this method does not handle the min/max of the current block, its caller does.
                // So the return value from the recursive call will not have been adjusted yet.
                return std::max(0_lu, constrainContentBoxLogicalHeightByMinMax(contentBoxHeightWithScrollbar - scrollbarLogicalHeight(), { }));
            }
            return { };
        }

        if (isRenderView())
            return view().pageOrViewLogicalHeight();

        return { };
    };
    return availableHeight();
}
    
void RenderBlock::layoutExcludedChildren(RelayoutChildren relayoutChildren)
{
    if (!isFieldset())
        return;

    setIntrinsicBorderForFieldset(0);
    setIntrinsicMarginBeforeForFieldset(0);

    CheckedPtr box = findFieldsetLegend();
    if (!box)
        return;

    box->setIsExcludedFromNormalLayout(true);
    for (auto& child : childrenOfType<RenderBox>(*this)) {
        if (&child == box || !child.isLegend())
            continue;
        child.setIsExcludedFromNormalLayout(false);
    }

    CheckedRef legend = *box;
    if (relayoutChildren == RelayoutChildren::Yes)
        legend->setChildNeedsLayout(MarkingBehavior::OnlyThis);
    legend->layoutIfNeeded();
    
    LayoutUnit logicalLeft;
    if (writingMode().isBidiLTR()) {
        switch (legend->style().textAlign()) {
        case Style::TextAlign::Center:
            logicalLeft = (logicalWidth() - logicalWidthForChild(legend)) / 2;
            break;
        case Style::TextAlign::Right:
            logicalLeft = logicalWidth() - borderAndPaddingEnd() - logicalWidthForChild(legend);
            break;
        default:
            logicalLeft = borderAndPaddingStart() + marginStartForChild(legend);
            break;
        }
    } else {
        switch (legend->style().textAlign()) {
        case Style::TextAlign::Left:
            logicalLeft = borderAndPaddingStart();
            break;
        case Style::TextAlign::Center: {
            // Make sure that the extra pixel goes to the end side in RTL (since it went to the end side
            // in LTR).
            LayoutUnit centeredWidth = logicalWidth() - logicalWidthForChild(legend);
            logicalLeft = centeredWidth - centeredWidth / 2;
            break;
        }
        default:
            logicalLeft = logicalWidth() - borderAndPaddingStart() - marginStartForChild(legend) - logicalWidthForChild(legend);
            break;
        }
    }
    
    setLogicalLeftForChild(legend, logicalLeft);
    
    LayoutUnit fieldsetBorderBefore = borderBefore();
    LayoutUnit legendLogicalHeight = logicalHeightForChild(legend);
    CheckedPtr blockFlow = dynamicDowncast<RenderBlockFlow>(*this);
    LayoutUnit legendBeforeMargin = blockFlow && blockFlow->shouldTrimChildMargin(Style::MarginTrimSide::BlockStart, legend) ? 0_lu : marginBeforeForChild(legend);
    LayoutUnit legendAfterMargin = blockFlow && blockFlow->shouldTrimChildMargin(Style::MarginTrimSide::BlockEnd, legend) ? 0_lu : marginAfterForChild(legend);
    LayoutUnit topPositionForLegend = std::max(0_lu, (fieldsetBorderBefore - legendLogicalHeight) / 2);
    LayoutUnit bottomPositionForLegend = topPositionForLegend + legendLogicalHeight + legendAfterMargin;

    // Place the legend now.
    setLogicalTopForChild(legend, topPositionForLegend);

    // If the bottom of the legend (including its after margin) is below the fieldset border,
    // then we need to add in sufficient intrinsic border to account for this gap.
    // FIXME: Consider dropping support for the after margin of the legend. Not sure other
    // browsers support that anyway.
    if (bottomPositionForLegend > fieldsetBorderBefore)
        setIntrinsicBorderForFieldset(bottomPositionForLegend - fieldsetBorderBefore);

    if (legendBeforeMargin > 0)
        setIntrinsicMarginBeforeForFieldset(legendBeforeMargin);
    
    // Now that the legend is included in the border extent, we can set our logical height
    // to the borderBefore (which includes the legend and its after margin if they were bigger
    // than the actual fieldset border) and then add in our padding before.
    setLogicalHeight(borderAndPaddingBefore());
}

RenderBox* RenderBlock::findFieldsetLegend(FieldsetFindLegendOption option) const
{
    if (isSkippedContentRoot(*this))
        return { };

    for (auto& legend : childrenOfType<RenderBox>(*this)) {
        if (option == FieldsetIgnoreFloatingOrOutOfFlow && legend.isFloatingOrOutOfFlowPositioned())
            continue;
        if (legend.isLegend()) {
            return const_cast<RenderBox*>(&legend);
        }
    }
    return { };
}

void RenderBlock::adjustBorderBoxRectForPainting(LayoutRect& paintRect)
{
    if (!isFieldset() || !intrinsicBorderForFieldset())
        return;
    
    CheckedPtr legend = findFieldsetLegend();
    if (!legend)
        return;

    if (writingMode().isHorizontal()) {
        LayoutUnit yOff = std::max(0_lu, (legend->borderBoxHeight() - RenderBox::borderBefore()) / 2);
        paintRect.setHeight(paintRect.height() - yOff);
        if (writingMode().isBlockTopToBottom())
            paintRect.setY(paintRect.y() + yOff);
    } else {
        LayoutUnit xOff = std::max(0_lu, (legend->borderBoxWidth() - RenderBox::borderBefore()) / 2);
        paintRect.setWidth(paintRect.width() - xOff);
        if (writingMode().isBlockLeftToRight())
            paintRect.setX(paintRect.x() + xOff);
    }
}

LayoutUnit RenderBlock::intrinsicBorderForFieldset() const
{
    auto* rareData = blockRareData();
    return rareData ? rareData->m_intrinsicBorderForFieldset : 0_lu;
}

void RenderBlock::setIntrinsicBorderForFieldset(LayoutUnit padding)
{
    auto* rareData = blockRareData();
    if (!rareData) {
        if (!padding)
            return;
        rareData = &ensureBlockRareData();
    }
    rareData->m_intrinsicBorderForFieldset = padding;
}

LayoutUnit RenderBlock::intrinsicMarginBeforeForFieldset() const
{
    auto* rareData = blockRareData();
    return rareData ? rareData->m_intrinsicMarginBeforeForFieldset : 0_lu;
}

void RenderBlock::setIntrinsicMarginBeforeForFieldset(LayoutUnit margin)
{
    auto* rareData = blockRareData();
    if (!rareData) {
        if (!margin)
            return;
        rareData = &ensureBlockRareData();
    }
    rareData->m_intrinsicMarginBeforeForFieldset = margin;
}

RectEdges<LayoutUnit> RenderBlock::borderWidths() const
{
    if (!intrinsicBorderForFieldset())
        return RenderBox::borderWidths();

    return {
        borderTop(),
        borderRight(),
        borderBottom(),
        borderLeft()
    };
}

LayoutUnit RenderBlock::borderTop() const
{
    if (!writingMode().isBlockTopToBottom() || !intrinsicBorderForFieldset())
        return RenderBox::borderTop();
    return RenderBox::borderTop() + intrinsicBorderForFieldset();
}

LayoutUnit RenderBlock::borderLeft() const
{
    if (!writingMode().isBlockLeftToRight() || !intrinsicBorderForFieldset())
        return RenderBox::borderLeft();
    return RenderBox::borderLeft() + intrinsicBorderForFieldset();
}

LayoutUnit RenderBlock::borderBottom() const
{
    if (writingMode().blockDirection() != FlowDirection::BottomToTop || !intrinsicBorderForFieldset())
        return RenderBox::borderBottom();
    return RenderBox::borderBottom() + intrinsicBorderForFieldset();
}

LayoutUnit RenderBlock::borderRight() const
{
    if (writingMode().blockDirection() != FlowDirection::RightToLeft || !intrinsicBorderForFieldset())
        return RenderBox::borderRight();
    return RenderBox::borderRight() + intrinsicBorderForFieldset();
}

LayoutUnit RenderBlock::borderBefore() const
{
    return RenderBox::borderBefore() + intrinsicBorderForFieldset();
}

LayoutUnit RenderBlock::marginBefore(const WritingMode writingMode) const
{
    return RenderBox::marginBefore(writingMode) + intrinsicMarginBeforeForFieldset();
}

std::pair<LayoutUnit, LayoutUnit> RenderBlock::computeIntrinsicLogicalWidthsForFieldsetLegend() const
{
    if (!isFieldset())
        return { };

    CheckedPtr legend = findFieldsetLegend();
    if (!legend)
        return { };

    legend->setIsExcludedFromNormalLayout(true);

    auto [legendMinContentInParentInlineAxis, legendMaxContentInParentInlineAxis] = [&] -> std::pair<LayoutUnit, LayoutUnit> {
        if (writingMode().isOrthogonal(legend->writingMode())) {
            auto intrinsicBlockSize = legend->computeIntrinsicLogicalHeight();
            return { intrinsicBlockSize, intrinsicBlockSize };
        }
        return computeChildIntrinsicLogicalWidths(*legend);
    }();
    // These are going to be added in later, so we subtract them out to reflect the
    // fact that the legend is outside the scrollable area.
    auto scrollbarWidth = intrinsicScrollbarLogicalWidthIncludingGutter();
    auto margin = marginIntrinsicLogicalWidthForChild(*legend);
    return { legendMinContentInParentInlineAxis - scrollbarWidth + margin, legendMaxContentInParentInlineAxis - scrollbarWidth + margin };
}

LayoutUnit RenderBlock::adjustBorderBoxLogicalHeightForBoxSizing(LayoutUnit height) const
{
    // FIXME: We're doing this to match other browsers even though it's questionable.
    // Shouldn't height:100px mean the fieldset content gets 100px of height even if the
    // resulting fieldset becomes much taller because of the legend?
    LayoutUnit bordersPlusPadding = borderAndPaddingLogicalHeight();
    if (style().boxSizing() == BoxSizing::ContentBox)
        return height + bordersPlusPadding - intrinsicBorderForFieldset();
    return std::max(height, bordersPlusPadding);
}

LayoutUnit RenderBlock::adjustContentBoxLogicalHeightForBoxSizing(std::optional<LayoutUnit> height) const
{
    // FIXME: We're doing this to match other browsers even though it's questionable.
    // Shouldn't height:100px mean the fieldset content gets 100px of height even if the
    // resulting fieldset becomes much taller because of the legend?
    if (!height)
        return 0;
    LayoutUnit result = height.value();
    if (style().boxSizing() == BoxSizing::BorderBox)
        result -= borderAndPaddingLogicalHeight();
    else
        result -= intrinsicBorderForFieldset();
    return std::max(0_lu, result);
}

LayoutUnit RenderBlock::adjustIntrinsicLogicalHeightForBoxSizing(LayoutUnit height) const
{
    if (style().boxSizing() == BoxSizing::BorderBox)
        return height + borderAndPaddingLogicalHeight();
    return height + intrinsicBorderForFieldset();
}

LayoutSize RenderBlock::intrinsicSize() const
{
    if (!style().hasUsedAppearance())
        return { };

    // CSS UI 4: widgets are replaced elements, but WebKit has them as RenderBlock with appearance (not RenderReplaced).
    // Provide intrinsic size from the theme so they participate in replaced-element sizing paths.
    auto controlSize = theme().controlSize(style().usedAppearance(), style().fontCascade(), { Style::PreferredSize { CSS::Keyword::Auto { } }, Style::PreferredSize { CSS::Keyword::Auto { } } }, 1.0f);

    auto width = LayoutUnit { };
    if (auto fixedWidth = controlSize.width().tryFixed())
        width = LayoutUnit { fixedWidth->resolveZoom(style().usedZoomForLength()) };

    auto height = LayoutUnit { };
    if (auto fixedHeight = controlSize.height().tryFixed())
        height = LayoutUnit { fixedHeight->resolveZoom(style().usedZoomForLength()) };

    return { width, height };
}

String RenderBlock::updateSecurityDiscCharacters(const Style::ComputedStyle& style, String&& string)
{
#if !PLATFORM(COCOA)
    UNUSED_PARAM(style);
    return WTF::move(string);
#else
    if (style.textSecurity() == TextSecurity::None)
        return WTF::move(string);
    // This PUA character in the system font is used to render password field dots on Cocoa platforms.
    constexpr char16_t textSecurityDiscPUACodePoint = 0xF79A;
    Ref font = style.fontCascade().primaryFont();
    if (!(font->platformData().isSystemFont() && font->glyphForCharacter(textSecurityDiscPUACodePoint)))
        return WTF::move(string);

    // See RenderText::setRenderedText()
#if PLATFORM(IOS_FAMILY)
    constexpr char16_t discCharacterToReplace = blackCircle;
#else
    constexpr char16_t discCharacterToReplace = bullet;
#endif

    return makeStringByReplacingAll(string, discCharacterToReplace, textSecurityDiscPUACodePoint);
#endif
}

LayoutUnit RenderBlock::layoutOverflowLogicalBottom(const RenderBlock& renderer)
{
    ASSERT(is<RenderGrid>(renderer) || is<RenderFlexibleBox>(renderer));
    auto maxChildLogicalBottom = LayoutUnit { };
    for (auto& child : childrenOfType<RenderBox>(renderer)) {
        if (child.isOutOfFlowPositioned())
            continue;
        auto childLogicalBottom = renderer.logicalTopForChild(child) + renderer.logicalHeightForChild(child) + renderer.marginAfterForChild(child);
        maxChildLogicalBottom = std::max(maxChildLogicalBottom, childLogicalBottom);
    }
    return std::max(renderer.paddingBoxLogicalBottom(), maxChildLogicalBottom + renderer.paddingAfter());
}

void RenderBlock::updateInFlowDescendantTransformsAfterLayout()
{
    auto boxes = protect(view().frameView().layoutContext())->takeBoxesNeedingTransformUpdateAfterContainerLayout(*this);
    for (auto& box : boxes) {
        if (box && box->hasLayer() && !box->isOutOfFlowPositioned())
            protect(box->layer())->updateTransform();
    }
}

} // namespace WebCore
