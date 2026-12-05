/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionTabScriptTarget.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "FrameTreeNodeData.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

static bool validFrame(const FrameInfoData& frame, WebPageProxyIdentifier)
{
    // Parent relationships are carried by the tree itself. The UI process
    // validates that tree (frames and their page) against its registry before
    // capture; the web process rebuilds it from live frames before refreshing
    // each document identity. FrameInfoData no longer names the page (upstream
    // 89f5bae4d0): the registry check is what ties a frame to it.
    return frame.documentID && *frame.documentID;
}

std::expected<Vector<WebExtensionTabScriptTarget>, String> captureWebExtensionTabScriptTargets(const FrameTreeNodeData& root, WebPageProxyIdentifier pageIdentifier, const WebExtensionTabScriptParameters& parameters)
{
    if ((parameters.allFrames && (parameters.frameIdentifier || parameters.documentIdentifier))
        || (parameters.frameIdentifier && parameters.documentIdentifier))
        return makeUnexpected("conflicting script targets"_s);

    struct PendingFrame {
        const FrameTreeNodeData* node;
        Vector<const FrameInfoData*> ancestors;
    };
    Vector<PendingFrame> pending;
    pending.append({ &root, { } });
    Vector<WebExtensionTabScriptTarget> targets;
    while (!pending.isEmpty()) {
        auto current = pending.takeLast();
        const auto& info = current.node->info;
        bool matches = parameters.allFrames;
        if (parameters.documentIdentifier)
            matches = info.documentID && info.documentID->object() == *parameters.documentIdentifier;
        else if (!parameters.allFrames) {
            auto identifier = parameters.frameIdentifier.value_or(WebExtensionFrameConstants::MainFrameIdentifier);
            matches = isMainFrame(identifier) ? current.node == &root : current.node != &root && info.frameID.toUInt64() == identifier.toUInt64();
        }

        current.ancestors.append(&info);
        if (matches) {
            WebExtensionTabScriptTarget target { pageIdentifier, { } };
            for (const auto* frame : current.ancestors) {
                if (!validFrame(*frame, pageIdentifier))
                    return makeUnexpected("the target document is unavailable"_s);
                target.documents.append({ frame->frameID, *frame->documentID, frame->request.url() });
            }
            targets.append(WTF::move(target));
        }

        // Reverse insertion preserves tree order with an iterative traversal.
        // A deeply nested frame tree must not consume the native call stack.
        const auto& children = current.node->children;
        for (size_t i = children.size(); i; --i)
            pending.append({ &children[i - 1], current.ancestors });
    }
    if (targets.isEmpty())
        return makeUnexpected("the requested frame or document was not found"_s);
    if (!parameters.allFrames && targets.size() != 1)
        return makeUnexpected("the requested frame or document is ambiguous"_s);
    return targets;
}

std::expected<URL, String> webExtensionTabScriptPermissionURL(const WebExtensionTabScriptTarget& target, bool matchAboutBlank)
{
    for (size_t i = target.documents.size(); i; --i) {
        const auto& url = target.documents[i - 1].url;
        if (url.isValid() && (url.protocolIsInHTTPFamily() || url.protocolIs("file"_s)))
            return url;
        // A blob: document belongs to the origin in its address, as in
        // Chrome and Firefox (matchAboutBlank there covers it).
        if (matchAboutBlank && url.protocolIsBlob()) {
            URL inner { url.path().toString() };
            if (inner.isValid() && inner.protocolIsInHTTPFamily())
                return URL { makeString(inner.protocolHostAndPort(), '/') };
        }
        if (!matchAboutBlank || (!url.isAboutBlank() && !url.isAboutSrcDoc()))
            return makeUnexpected("scripts cannot be injected into this document"_s);
        if (i == 1)
            return makeUnexpected("scripts cannot be injected into a top-level blank document"_s);
    }
    return makeUnexpected("the target document is unavailable"_s);
}

std::expected<WebExtensionTabScriptTarget, String> refreshWebExtensionTabScriptTarget(const WebExtensionTabScriptTarget& target, const FrameTreeNodeData& root)
{
    if (target.documents.isEmpty())
        return makeUnexpected("the target document is unavailable"_s);

    WebExtensionTabScriptTarget refreshed { target.pageIdentifier, { } };
    const FrameTreeNodeData* node = &root;
    for (size_t i = 0; i < target.documents.size(); ++i) {
        const auto& expected = target.documents[i];
        if (!node || !validFrame(node->info, target.pageIdentifier)
            || node->info.frameID != expected.frameIdentifier
            || *node->info.documentID != expected.documentIdentifier)
            return makeUnexpected("the target document changed before script execution"_s);

        refreshed.documents.append({ node->info.frameID, *node->info.documentID, node->info.request.url() });
        if (i + 1 < target.documents.size()) {
            const auto nextFrameIdentifier = target.documents[i + 1].frameIdentifier;
            const FrameTreeNodeData* next = nullptr;
            for (const auto& child : node->children) {
                if (child.info.frameID != nextFrameIdentifier)
                    continue;
                if (next)
                    return makeUnexpected("the target document is ambiguous"_s);
                next = &child;
            }
            node = next;
        }
    }
    return refreshed;
}

}
#endif
