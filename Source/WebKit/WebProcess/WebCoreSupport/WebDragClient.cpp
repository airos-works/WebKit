/*
 * Copyright (C) 2010-2020 Apple Inc. All rights reserved.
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
#include "WebDragClient.h"

#if ENABLE(DRAG_SUPPORT)

#include "WebPage.h"
#if PLATFORM(HAIKU)
#include "MessageSenderInlines.h"
#include "WebPageProxyMessages.h"
#include <WebCore/DataTransfer.h>
#include <WebCore/DragItem.h>
#include <WebCore/GraphicsContext.h>
#include <WebCore/Page.h>
#include <WebCore/Pasteboard.h>
#include <WebCore/ShareableBitmap.h>
#include <cstdio>
#include <cstdlib>
#if USE(SKIA)
#include <skia/core/SkCanvas.h>
#endif
#endif
#include <wtf/TZoneMallocInlines.h>

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebDragClient);

void WebDragClient::willPerformDragDestinationAction(DragDestinationAction action, const DragData&)
{
    if (action == DragDestinationAction::Load)
        protect(m_page.get())->willPerformLoadDragDestinationAction();
    else
        protect(m_page.get())->mayPerformUploadDragDestinationAction(); // Upload can happen from a drop event handler, so we should prepare early.
}

void WebDragClient::willPerformDragSourceAction(DragSourceAction, const IntPoint&, DataTransfer&)
{
}

OptionSet<DragSourceAction> WebDragClient::dragSourceActionMaskForPoint(const IntPoint&)
{
    return m_page.get()->allowedDragSourceActions();
}

#if !PLATFORM(COCOA) && !PLATFORM(GTK) && !PLATFORM(WPE)
void WebDragClient::startDrag(DragItem item, DataTransfer& transfer, Frame&, const std::optional<NodeIdentifier>&)
{
#if PLATFORM(HAIKU)
    if (auto* trace = std::getenv("SUMMIT_DRAG_TRACE"); trace && *trace == '1')
        fprintf(stderr, "Summit drag: web source start, image %d, operations %u\n", !!item.image, transfer.sourceOperationMask().toRaw());
    std::optional<ShareableBitmap::Handle> handle;
#if USE(SKIA)
    if (auto& image = item.image.platformImage()) {
        // Native drag bitmaps use view coordinates, not device pixels.
        float scale = m_page->corePage()->deviceScaleFactor();
        IntSize size(std::ceil(image->width() / scale), std::ceil(image->height() / scale));
        if (!size.isEmpty() && size.width() <= 2048 && size.height() <= 2048) {
            if (auto bitmap = ShareableBitmap::create({ size, ColorSpace::SRGB(), PixelFormat::BGRA8 })) {
                if (auto context = bitmap->createGraphicsContext()) {
                    context->scale({ 1 / scale, 1 / scale });
                    context->platformContext()->drawImage(image.get(), 0, 0);
                    handle = bitmap->createHandle();
                }
            }
        }
    }
#endif
    auto hotspot = item.eventPositionInMainFrameViewCoordinates - item.dragLocationInWindowCoordinates;
    m_page->willStartDrag();
    m_page->send(Messages::WebPageProxy::StartDragHaiku(transfer.pasteboard().dragDataHaiku(), transfer.sourceOperationMask(),
        WTF::move(handle), IntPoint(hotspot.width(), hotspot.height()), item.title));
#endif
}

void WebDragClient::didConcludeEditDrag()
{
}
#endif

} // namespace WebKit

#endif // ENABLE(DRAG_SUPPORT)
