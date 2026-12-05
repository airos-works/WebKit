/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDevToolsPerformanceHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"

namespace WebKit {

// devtools.performance: the Performance panel's recording starts and stops.
class WebExtensionAPIDevToolsPerformanceHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDevToolsPerformanceHaiku, devToolsPerformanceHaiku, performance);

public:
    WebExtensionAPIEvent& onProfilingStarted();
    WebExtensionAPIEvent& onProfilingStopped();

private:
    RefPtr<WebExtensionAPIEvent> m_onProfilingStarted;
    RefPtr<WebExtensionAPIEvent> m_onProfilingStopped;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDevToolsPerformanceHaiku, devToolsPerformanceHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
