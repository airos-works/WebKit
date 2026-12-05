/*
 * Copyright (C) 2023 Apple Inc. All rights reserved.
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

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionAPIMenus.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>
#include "WebExtensionMenuItemParameters.h"
#include "WebPageProxyIdentifier.h"
#include <wtf/JSONValues.h>
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionMenuClickHandlerStore.h"
#endif

OBJC_CLASS NSDictionary;
OBJC_CLASS NSString;

namespace WebKit {

class WebExtensionMenuClickHandlerStore;

class WebExtensionAPIMenus : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIMenus, menus, menus);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumContextType();
    RefPtr<JSON::Object> enumItemType();
#endif
    JSValueRef createMenu(WebPage&, WebFrame&, JSContextRef, JSValueRef properties, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void update(WebPage&, WebFrame&, JSContextRef, JSValueRef identifier, JSValueRef properties, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void remove(JSContextRef, JSValueRef identifier, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void removeAll(Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIEvent& onClicked() LIFETIME_BOUND;
#if USE(SUMMIT_EXTENSIONS)
    WebExtensionAPIEvent& onShown() LIFETIME_BOUND;
    WebExtensionAPIEvent& onHidden() LIFETIME_BOUND;
    void refresh(Ref<WebExtensionCallbackHandler>&&);
    JSValueRef getTargetElement(WebFrame&, JSContextRef, JSValueRef targetElementId);
    void overrideContext(WebPageProxyIdentifier, RefPtr<JSON::Value> contextOptions, String& exception);
#endif
    double actionMenuTopLevelLimit() const { return webExtensionActionMenuItemTopLevelLimit; }
#if USE(SUMMIT_EXTENSIONS)
    ~WebExtensionAPIMenus();
#endif
#if PLATFORM(COCOA)
    using ClickHandlerMap = HashMap<String, Ref<WebExtensionCallbackHandler>>;

    id createMenu(WebPage&, WebFrame&, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void update(WebPage&, WebFrame&, id identifier, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void remove(id identifier, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    NODELETE NSDictionary *contextType();
    NODELETE NSDictionary *itemType();

    const ClickHandlerMap& clickHandlers() const LIFETIME_BOUND { return m_clickHandlerMap; }

private:
    enum class ForUpdate : bool { No, Yes };
    bool parseCreateAndUpdateProperties(ForUpdate, NSDictionary *, const URL& baseURL, std::optional<WebExtensionMenuItemParameters>&, RefPtr<WebExtensionCallbackHandler>&, NSString **outExceptionString);

    Markable<WebCore::FrameIdentifier> m_frameIdentifier;
    ClickHandlerMap m_clickHandlerMap;
#endif
private:
    RefPtr<WebExtensionAPIEvent> m_onClicked;
#if USE(SUMMIT_EXTENSIONS)
    RefPtr<WebExtensionAPIEvent> m_onShown;
    RefPtr<WebExtensionAPIEvent> m_onHidden;
#endif
#if USE(SUMMIT_EXTENSIONS)
    RefPtr<WebExtensionMenuClickHandlerStore> ensureClickHandlerStore(JSContextRef, WebFrame&, String& exception);
    Vector<Ref<WebExtensionMenuClickHandlerStore>> m_clickHandlerStores;
#endif
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIMenus, menus);

#endif // ENABLE(WK_WEB_EXTENSIONS)
