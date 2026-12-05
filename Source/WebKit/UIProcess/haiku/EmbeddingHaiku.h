/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "WebBackForwardListItem.h"
#include <wtf/Function.h>
#include <wtf/RefPtr.h>

namespace WebKit {

class WebPageProxy;

// Answers a beforeunload panel by the view's SetBeforeUnloadBehavior(), and
// returns true, unless the view asks the user (returns false). Main thread.
bool answerBeforeUnloadHaiku(WebPageProxy&, Function<void(bool)>& completion);

// The page's back or forward entry that BWebKitView::GetBackForwardList
// called item, or null when it is no longer there. Main thread.
RefPtr<WebBackForwardListItem> backForwardItemHaiku(WebPageProxy&, uint64_t item);

} // namespace WebKit
