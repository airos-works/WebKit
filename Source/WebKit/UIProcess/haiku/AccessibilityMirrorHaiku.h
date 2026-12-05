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

#include <memory>

class BMessage;
class BView;

namespace WebKit {

struct WebViewStateHaiku;

// What air/OS's screen reader sees of the page in a BWebKitView (summit#226):
// the page's accessibility tree, published through the system's BAccessible
// interface (docs/airos/ACCESSIBILITY.md) as the view's own tree. The tree
// lives in the web process (WebPageAccessibilityHaiku.cpp); this keeps a copy
// of it, asked for when a screen reader first looks at the view and again
// whenever the page says it changed, so that the screen reader's questions,
// which come with the view's window locked, never wait for the web process.
// All of it is used on the view's window thread, with the window locked.
class AccessibilityMirrorHaiku {
public:
    // Null where the system has no accessibility interface (stock Haiku).
    static std::shared_ptr<AccessibilityMirrorHaiku> create(BView&, std::shared_ptr<WebViewStateHaiku>);
    virtual ~AccessibilityMirrorHaiku() = default;

    // The page's tree arrived ("json"), or the page says what changed: the
    // node that took the "focus", "nodes" that changed alone (JSON), that
    // the "tree" changed, what a live region says ("announce"), or that
    // another document or web process came ("reset").
    virtual void treeArrived(const BMessage&) = 0;
    virtual void changed(const BMessage&) = 0;
};

} // namespace WebKit
