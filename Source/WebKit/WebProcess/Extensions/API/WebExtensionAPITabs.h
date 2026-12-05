/*
  *Copyright (C) 2023 Apple Inc. All rights reserved.
 *
  *Redistribution and use in source and binary forms, with or without
  *modification, are permitted provided that the following conditions
  *are met:
  *1. Redistributions of source code must retain the above copyright
  *   notice, this list of conditions and the following disclaimer.
  *2. Redistributions in binary form must reproduce the above copyright
  *   notice, this list of conditions and the following disclaimer in the
  *   documentation and/or other materials provided with the distribution.
 *
  *THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
  *AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
  *THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
  *PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
  *BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
  *CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
  *SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
  *INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
  *CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
  *ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
  *THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionAPITabs.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>
#include "WebExtensionFrameIdentifier.h"
#include "WebExtensionTab.h"
#include "WebPageProxyIdentifier.h"

OBJC_CLASS JSValue;
OBJC_CLASS NSDictionary;
OBJC_CLASS NSObject;
OBJC_CLASS NSString;

namespace WebKit {

class WebExtensionAPIPort;
struct WebExtensionMessage;
struct WebExtensionMessageTargetParameters;
struct WebExtensionScriptInjectionParameters;
struct WebExtensionTabParameters;
struct WebExtensionTabQueryParameters;

#if USE(SUMMIT_EXTENSIONS)
// tabs and find methods beyond the upstream messages ("tabs.METHOD",
// "find.METHOD"), answered with JSON (WebExtensionTabsExtraHaiku.cpp).
void sendTabsExtraMessageHaiku(WebExtensionContextIdentifier, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);
#endif

class WebExtensionAPITabs : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPITabs, tabs, tabs);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumTabStatus();
    RefPtr<JSON::Object> enumMutedInfoReason();
    RefPtr<JSON::Object> enumZoomSettingsMode();
    RefPtr<JSON::Object> enumZoomSettingsScope();
    RefPtr<JSON::Object> enumWindowType();
    double constantTabIndexNone() const;
    double constantSplitViewIdNone() const;
    double constantMaxCaptureVisibleTabCallsPerSecond() const;
#endif
    void getCurrent(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&&);
    double tabIdentifierNone() const { return -1; }

    WebExtensionAPIEvent& onActivated() LIFETIME_BOUND;
    WebExtensionAPIEvent& onAttached() LIFETIME_BOUND;
    WebExtensionAPIEvent& onCreated() LIFETIME_BOUND;
    WebExtensionAPIEvent& onDetached() LIFETIME_BOUND;
    WebExtensionAPIEvent& onHighlighted() LIFETIME_BOUND;
    WebExtensionAPIEvent& onMoved() LIFETIME_BOUND;
    WebExtensionAPIEvent& onRemoved() LIFETIME_BOUND;
    WebExtensionAPIEvent& onReplaced() LIFETIME_BOUND;
    WebExtensionAPIEvent& onUpdated() LIFETIME_BOUND;
#if USE(SUMMIT_EXTENSIONS)
    WebExtensionAPIEvent& onZoomChange() LIFETIME_BOUND;
#endif

    void query(WebPageProxyIdentifier page, RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void get(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void sendMessage(WebFrame&, JSContextRef, double tabID, JSValueRef message, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void executeScript(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    bool isPropertyAllowed(const ASCIILiteral& propertyName, WebPage*);
    void createTab(WebPageProxyIdentifier page, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void update(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    // A tab identifier or an array of them: not a dictionary, so the binding passes the value through.
    void remove(JSContextRef, JSValueRef tabIDs, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void reload(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void goBack(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void goForward(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    RefPtr<WebExtensionAPIPort> connect(WebFrame& frame, JSContextRef context, double tabID, RefPtr<JSON::Value> options, String& exception);
    void insertCSS(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void removeCSS(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void captureVisibleTab(WebPageProxyIdentifier page, double windowID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void move(JSContextRef, JSValueRef tabIDs, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
#if USE(SUMMIT_EXTENSIONS)
    void getSelected(WebPageProxyIdentifier page, double windowID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void duplicate(double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void getZoom(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void setZoom(WebPageProxyIdentifier page, double tabID, double zoomFactor, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void detectLanguage(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void getZoomSettings(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void setZoomSettings(double tabID, RefPtr<JSON::Value> zoomSettings, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void discard(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void toggleReaderMode(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void group(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void ungroup(JSContextRef, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void hide(JSContextRef, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void show(JSContextRef, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void moveInSuccession(JSContextRef, JSValueRef tabIds, JSValueRef tabId, JSValueRef options, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void warmup(double tabID, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void captureTab(double tabID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void print(Ref<WebExtensionCallbackHandler>&&, String& exception);
    void printPreview(Ref<WebExtensionCallbackHandler>&&, String& exception);
    void saveAsPDF(RefPtr<JSON::Value> pageSettings, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void highlight(WebPageProxyIdentifier, RefPtr<JSON::Value> highlightInfo, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void createSplit(JSContextRef, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void unsplit(double splitViewId, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void getAllInWindow(WebPageProxyIdentifier, double windowID, Ref<WebExtensionCallbackHandler>&&, String& exception);
    void sendRequest(WebFrame&, double tabID, const String& request, Ref<WebExtensionCallbackHandler>&&, String& exception);
    WebExtensionAPIEvent& onActiveChanged() LIFETIME_BOUND;
    WebExtensionAPIEvent& onSelectionChanged() LIFETIME_BOUND;
    WebExtensionAPIEvent& onHighlightChanged() LIFETIME_BOUND;
#endif
#if PLATFORM(COCOA)
    void getSelected(WebPageProxyIdentifier page, double windowID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void duplicate(double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void getZoom(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void setZoom(WebPageProxyIdentifier page, double tabID, double zoomFactor, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void detectLanguage(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);
    void toggleReaderMode(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception);


    void createTab(WebPageProxyIdentifier, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void query(WebPageProxyIdentifier, NSDictionary *info, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void get(double tabID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void getSelected(WebPageProxyIdentifier, double windowID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void duplicate(double tabID, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void update(WebPageProxyIdentifier, double tabID, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void move(NSObject *tabIDs, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void remove(NSObject *tabIDs, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void reload(WebPageProxyIdentifier, double tabID, NSDictionary *properties, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void goBack(WebPageProxyIdentifier, double tabID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void goForward(WebPageProxyIdentifier, double tabID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void getZoom(WebPageProxyIdentifier, double tabID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void setZoom(WebPageProxyIdentifier, double tabID, double zoomFactor, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void detectLanguage(WebPageProxyIdentifier, double tabID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void toggleReaderMode(WebPageProxyIdentifier, double tabID, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void captureVisibleTab(WebPageProxyIdentifier, double windowID, NSDictionary *options, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    void sendMessage(WebFrame&, JSContextRef, double tabID, JSValue *message, NSDictionary *options, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    RefPtr<WebExtensionAPIPort> connect(WebFrame&, JSContextRef, double tabID, NSDictionary *options, NSString **outExceptionString);

    void executeScript(WebPageProxyIdentifier, double tabID, NSDictionary *options, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void insertCSS(WebPageProxyIdentifier, double tabID, NSDictionary *options, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);
    void removeCSS(WebPageProxyIdentifier, double tabID, NSDictionary *options, Ref<WebExtensionCallbackHandler>&&, NSString **outExceptionString);

    NODELETE NSDictionary *tabStatus();
    NODELETE NSDictionary *windowType();

private:
    bool parseTabCreateOptions(NSDictionary *, WebExtensionTabParameters&, NSString *sourceKey, NSString **outExceptionString);
    bool parseTabUpdateOptions(NSDictionary *, WebExtensionTabParameters&, NSString *sourceKey, NSString **outExceptionString);
    static bool parseTabDuplicateOptions(NSDictionary *, WebExtensionTabParameters&, NSString *sourceKey, NSString **outExceptionString);
    static bool parseTabQueryOptions(NSDictionary *, WebExtensionTabQueryParameters&, NSString *sourceKey, NSString **outExceptionString);
    static bool parseCaptureVisibleTabOptions(NSDictionary *, WebExtensionTab::ImageFormat&, uint8_t& imageQuality, NSString *sourceKey, NSString **outExceptionString);
    static bool parseSendMessageOptions(NSDictionary *, WebExtensionMessageTargetParameters&, bool& usesStructuredClone, NSString *sourceKey, NSString **outExceptionString);
    static bool parseConnectOptions(NSDictionary *, std::optional<String>& name, WebExtensionMessageTargetParameters&, bool& usesStructuredClone, NSString *sourceKey, NSString **outExceptionString);
    static bool parseScriptOptions(NSDictionary *, WebExtensionScriptInjectionParameters&, NSString **outExceptionString);


#endif
private:
#if USE(SUMMIT_EXTENSIONS)
    void sendMessageHaiku(WebFrame&, WebExtensionTabIdentifier, WebExtensionMessage&&, const WebExtensionMessageTargetParameters&, bool usesStructuredClone, Ref<WebExtensionCallbackHandler>&&, String& exception);
#endif

    RefPtr<WebExtensionAPIEvent> m_onActivated;
    RefPtr<WebExtensionAPIEvent> m_onAttached;
    RefPtr<WebExtensionAPIEvent> m_onCreated;
    RefPtr<WebExtensionAPIEvent> m_onDetached;
    RefPtr<WebExtensionAPIEvent> m_onHighlighted;
    RefPtr<WebExtensionAPIEvent> m_onMoved;
    RefPtr<WebExtensionAPIEvent> m_onRemoved;
    RefPtr<WebExtensionAPIEvent> m_onReplaced;
    RefPtr<WebExtensionAPIEvent> m_onUpdated;
#if USE(SUMMIT_EXTENSIONS)
    RefPtr<WebExtensionAPIEvent> m_onZoomChange;
    RefPtr<WebExtensionAPIEvent> m_onActiveChanged;
    RefPtr<WebExtensionAPIEvent> m_onSelectionChanged;
    RefPtr<WebExtensionAPIEvent> m_onHighlightChanged;
#endif
};

bool isValid(std::optional<WebExtensionTabIdentifier>, NSString **outExceptionString);
NSDictionary *toWebAPI(const WebExtensionTabParameters&);

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPITabs, tabs);

#endif // ENABLE(WK_WEB_EXTENSIONS)
