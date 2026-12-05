/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIOmnibox.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// omnibox: setDefaultSuggestion travels as "summit.omnibox.setDefaultSuggestion"
// in the SidebarActionHaiku message; the browser's address bar reports the
// input (WebExtensionContextUIHaiku.cpp), and onInputChanged's suggest()
// answers it with "summit.omnibox.suggest".
class WebExtensionAPIOmnibox : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIOmnibox, omnibox, omnibox);

public:
    void setDefaultSuggestion(RefPtr<JSON::Value> suggestion, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    WebExtensionAPIEvent& onInputStarted();
    WebExtensionAPIEvent& onInputChanged();
    WebExtensionAPIEvent& onInputEntered();
    WebExtensionAPIEvent& onInputCancelled();
    WebExtensionAPIEvent& onDeleteSuggestion();

    RefPtr<JSON::Object> inputEnteredDispositions();
    RefPtr<JSON::Object> descriptionStyleTypes();

    // onInputChanged(text, suggest): suggest sends the suggestions for request.
    void dispatchInputChanged(const String& text, uint64_t request);
    WebExtensionAPIEvent* eventIfCreated(WebExtensionEventListenerType) const;

private:
    RefPtr<WebExtensionAPIEvent> m_onInputStarted;
    RefPtr<WebExtensionAPIEvent> m_onInputChanged;
    RefPtr<WebExtensionAPIEvent> m_onInputEntered;
    RefPtr<WebExtensionAPIEvent> m_onInputCancelled;
    RefPtr<WebExtensionAPIEvent> m_onDeleteSuggestion;
};

class WebExtensionContextProxy;
// The browser's own events (omnibox, theme, user settings, sidePanel,
// notifications settings) in DispatchHistoryEventHaiku: false for other types.
bool dispatchSummitUIEventHaiku(WebExtensionContextProxy&, WebExtensionEventListenerType, const String& argumentsJSON);

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIOmnibox, omnibox);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
