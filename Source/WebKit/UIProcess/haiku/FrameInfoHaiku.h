/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#include "FrameTreeNodeData.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"

namespace WebKit {

// FrameInfoData no longer carries origins from the web process (upstream f78ffea236, cca8fa6465): the UI
// process's own frame says what the frame's document is, and its main frame what the top origin is.
inline WebCore::SecurityOriginData securityOriginHaiku(const FrameInfoData& info)
{
    RefPtr frame = WebFrameProxy::webFrame(info.frameID);
    return frame ? frame->documentSecurityOriginData() : WebCore::SecurityOriginData { };
}

inline WebCore::SecurityOriginData topOriginHaiku(const FrameInfoData& info)
{
    RefPtr frame = WebFrameProxy::webFrame(info.frameID);
    RefPtr mainFrame = frame ? frame->mainFrame() : nullptr;
    return mainFrame ? mainFrame->documentSecurityOriginData() : WebCore::SecurityOriginData { };
}

inline bool isMainFrameHaiku(const FrameInfoData& info, const WebPageProxy* page)
{
    RefPtr frame = WebFrameProxy::webFrame(info.frameID);
    return page && frame && frame->page() == page && frame->isMainFrame();
}

// FrameInfoData no longer carries parent or main-frame flags. Validate the
// returned tree against the UI process's frame registry before authorizing
// extension script targets or reporting their parent relationships.
inline bool frameTreeMatchesPageHaiku(const FrameTreeNodeData& root, const WebPageProxy& page)
{
    struct PendingFrame {
        const FrameTreeNodeData* node;
        WebFrameProxy* parent;
    };
    Vector<PendingFrame> pending { { &root, nullptr } };
    while (!pending.isEmpty()) {
        auto current = pending.takeLast();
        const auto& info = current.node->info;
        RefPtr frame = WebFrameProxy::webFrame(info.frameID);
        if (!frame || frame->page() != &page
            || frame->isMainFrame() != !current.parent || frame->parentFrame() != current.parent)
            return false;
        for (const auto& child : current.node->children)
            pending.append({ &child, frame.get() });
    }
    return true;
}

} // namespace WebKit
