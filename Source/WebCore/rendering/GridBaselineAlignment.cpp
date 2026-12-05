/*
 * Copyright (C) 2018 Igalia S.L.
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
#include "GridBaselineAlignment.h"

#include "BaselineAlignmentInlines.h"
#include "RenderBoxInlines.h"
#include "RenderGrid.h"
#include "RenderStyleConstants.h"

namespace WebCore {

LayoutUnit GridBaselineAlignment::logicalAscentForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType, ItemPosition position, std::optional<LayoutUnit> inlineSize) const
{
    auto parentMode = gridItem.parent()->writingMode();
    auto parentAxis = parentMode.isOrthogonal(m_writingMode) ? orthogonalDirection(alignmentContextType) : alignmentContextType;
    auto extraMarginsFromAncestorSubgrids = GridLayoutFunctions::extraMarginForSubgridAncestors(parentAxis, gridItem);
    auto trackDirection = alignmentContextType == Style::GridTrackSizingDirection::Rows ? m_writingMode.blockDirection() : m_writingMode.inlineDirection();
    auto parentTrackDirection = parentAxis == Style::GridTrackSizingDirection::Rows ? parentMode.blockDirection() : parentMode.inlineDirection();
    if (parentTrackDirection != trackDirection)
        extraMarginsFromAncestorSubgrids.reverse();

    if (isParallelToAlignmentAxisForGridItem(gridItem, alignmentContextType)) {
        // A line baseline is measured from the item's block-start. Measure each
        // participant from the margin edge facing the shared baseline track.
        auto itemMode = gridItem.writingMode();
        auto baseline = BaselineAlignment::lineBaselineForAlignment(gridItem, position);
        if (!baseline)
            baseline = BaselineAlignment::synthesizedBaseline(gridItem, BaselineAlignment::dominantBaseline(m_writingMode), itemMode,
                itemMode.isHorizontal() ? BoxAxis::Horizontal : BoxAxis::Vertical, BaselineSynthesisEdge::BorderBox);
        bool firstBaseline = position == ItemPosition::Baseline;
        bool onTrackStart = firstBaseline == (itemMode.blockDirection() == trackDirection);
        auto extraMargin = onTrackStart ? extraMarginsFromAncestorSubgrids.extraTrackStartMargin() : extraMarginsFromAncestorSubgrids.extraTrackEndMargin();
        if (firstBaseline)
            return extraMargin + gridItem.marginBefore(itemMode) + *baseline;
        return extraMargin + gridItem.marginAfter(itemMode) + gridItem.logicalHeight() - *baseline;
    }

    LayoutUnit ascent = synthesizedAscentForGridItem(gridItem, alignmentContextType, inlineSize) + extraMarginsFromAncestorSubgrids.extraTrackStartMargin();
    if (isDescentBaselineForGridItem(gridItem, alignmentContextType) || position == ItemPosition::LastBaseline)
        return gridItem.marginLogicalWidth() + inlineSize.value_or(gridItem.logicalWidth()) - ascent;
    return ascent;
}

LayoutUnit GridBaselineAlignment::synthesizedAscentForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType, std::optional<LayoutUnit> inlineSize) const
{
    auto gridItemMargin = alignmentContextType == Style::GridTrackSizingDirection::Rows ? gridItem.marginBefore(m_writingMode) : gridItem.marginStart(m_writingMode);
    if (alignmentContextType == Style::GridTrackSizingDirection::Columns && isVerticalAlignmentContext(alignmentContextType))
        return m_writingMode.isBlockFlipped() ? gridItemMargin + inlineSize.value_or(gridItem.borderBoxWidth()) : gridItemMargin;

    auto gridWritingMode = gridItem.parent()->writingMode();
    auto lineDirection = alignmentContextType == Style::GridTrackSizingDirection::Rows && !gridWritingMode.isHorizontal() ? BoxAxis::Vertical : BoxAxis::Horizontal;
    auto boxSize = inlineSize.value_or(lineDirection == BoxAxis::Horizontal ? gridItem.borderBoxHeight() : gridItem.borderBoxWidth());
    return gridItemMargin + BaselineAlignment::synthesizedBaseline(boxSize, BaselineAlignment::dominantBaseline(gridWritingMode), gridWritingMode, lineDirection);
}

bool GridBaselineAlignment::isDescentBaselineForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType) const
{
    return isVerticalAlignmentContext(alignmentContextType)
        && ((gridItem.writingMode().isBlockFlipped() && !m_writingMode.isBlockFlipped())
            || (gridItem.writingMode().isLineInverted() && m_writingMode.isBlockFlipped()));
}

bool GridBaselineAlignment::isVerticalAlignmentContext(Style::GridTrackSizingDirection alignmentContextType) const
{
    return (alignmentContextType == Style::GridTrackSizingDirection::Columns) == m_writingMode.isHorizontal();
}

bool GridBaselineAlignment::isOrthogonalGridItemForBaseline(const RenderBox& gridItem) const
{
    return m_writingMode.isOrthogonal(gridItem.writingMode());
}

bool GridBaselineAlignment::isParallelToAlignmentAxisForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType) const
{
    return alignmentContextType == Style::GridTrackSizingDirection::Rows ? !isOrthogonalGridItemForBaseline(gridItem) : isOrthogonalGridItemForBaseline(gridItem);
}

void GridBaselineAlignment::updateBaselineAlignmentContext(ItemPosition preference, unsigned sharedContext, const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType)
{
    ASSERT(isBaselinePosition(preference));
    ASSERT(!gridItem.needsLayout());

    // Determine this grid item's ascent with respect to its grid container.
    LayoutUnit ascent = logicalAscentForGridItem(gridItem, alignmentContextType, preference);
    // Find (or create) the baseline alignment-context perpendicular to the alignment axis, then fold this
    // item's ascent into the max ascent of the baseline-sharing group it belongs to.
    auto& contextMap = alignmentContextType == Style::GridTrackSizingDirection::Rows ? m_rowAlignmentContextStates : m_columnAlignmentContextStates;
    auto& context = contextMap.ensure(sharedContext, [&] {
        auto alignmentAxis = alignmentContextType == Style::GridTrackSizingDirection::Columns ? LogicalBoxAxis::Block : LogicalBoxAxis::Inline;
        return AlignmentContext { makeUnique<BaselineAlignmentState>(alignmentAxis, m_writingMode), { } };
    }).iterator->value;
    auto groupIndex = context.sharedGroups->sharedGroupIndex(gridItem.writingMode(), preference);
    if (groupIndex >= context.alignments.size())
        context.alignments.grow(groupIndex + 1);
    auto& alignment = context.alignments[groupIndex];
    ++alignment.alignmentSubjectCount;
    alignment.maxAscent = std::max(alignment.maxAscent, ascent);
}

std::optional<LayoutUnit> GridBaselineAlignment::baselineOffsetForGridItem(ItemPosition preference, unsigned sharedContext, const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType, std::optional<LayoutUnit> inlineSize) const
{
    ASSERT(isBaselinePosition(preference));
    auto& contextMap = alignmentContextType == Style::GridTrackSizingDirection::Rows ? m_rowAlignmentContextStates : m_columnAlignmentContextStates;
    auto it = contextMap.find(sharedContext);
    ASSERT_WITH_SECURITY_IMPLICATION(it != contextMap.end());
    auto& context = it->value;
    auto groupIndex = context.sharedGroups->sharedGroupIndex(gridItem.writingMode(), preference);
    if (groupIndex >= context.alignments.size())
        return { };
    auto& alignment = context.alignments[groupIndex];
    // A lone subject uses fallback alignment during placement. Its own baseline
    // still contributes to track sizing when measuring a different inline size.
    if (alignment.alignmentSubjectCount < 2 && !inlineSize)
        return { };
    return alignment.maxAscent - logicalAscentForGridItem(gridItem, alignmentContextType, preference, inlineSize);
}

void GridBaselineAlignment::clear(Style::GridTrackSizingDirection alignmentContextType)
{
    if (alignmentContextType == Style::GridTrackSizingDirection::Rows)
        m_rowAlignmentContextStates.clear();
    else
        m_columnAlignmentContextStates.clear();
}

} // namespace WebCore
