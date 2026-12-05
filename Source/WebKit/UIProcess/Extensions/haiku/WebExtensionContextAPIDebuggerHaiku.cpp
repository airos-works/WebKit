/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

// chrome.debugger and runtime.getContexts.
//
// chrome.debugger speaks the Chrome DevTools Protocol (CDP) to a tab. WebKit
// has its own protocol (the Web Inspector's), close to CDP in its Page,
// Runtime and Network domains and without CDP's Input domain. A session here
// is a Web Inspector frontend connected to the tab's page, as the host's
// developer tools are: commands an extension sends are translated into the
// Web Inspector's, or carried out natively (input events, screenshots), and
// the page's events come back translated as debugger.onEvent. Commands this
// file does not know go to the page unchanged, which works for the many
// that both protocols share (DOM.getDocument, Runtime.getProperties...).
//
// Every frontend of a page hears every answer and event (the inspector's
// frontend router broadcasts them), so a session's command identifiers have
// a range of their own (above the developer tools' and Summit's MCP's), and
// domains are never disabled on the page, which other frontends may be using:
// a session only stops forwarding their events.

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "APIData.h"
#include "APIHTTPCookieStore.h"
#include "APINavigation.h"
#include "BrowserTabRegistryHaiku.h"
#include "FrameTreeNodeData.h"
#include "NativeWebKeyboardEvent.h"
#include "NativeWebMouseEvent.h"
#include "NativeWebWheelEvent.h"
#include "PageLoadState.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionDevToolsInspectorHaiku.h"
#include "WebExtensionDebuggerHaiku.h"
#include "WebExtensionController.h"
#include "WebExtensionTab.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebPageInspectorController.h"
#include "WebPageProxy.h"
#include "WebPreferences.h"
#include "WebViewPrivate.h"
#include "WebFrameProxy.h"
#include "WebKitContext.h"
#include "WebProcessProxy.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataType.h"
#if PLATFORM(HAIKU)
#include "PrintInfo.h"
#include "WebPageMessages.h"
#include <WebCore/SharedMemory.h>
#endif
#if PLATFORM(HAIKU)
#include <Bitmap.h>
#endif
#if PLATFORM(HAIKU)
#include <InterfaceDefs.h>
#endif
#include "SummitHaikuTypes.h"
#include <JavaScriptCore/InspectorFrontendChannel.h>
#include <WebCore/Cookie.h>
#include <WebCore/FloatRect.h>
#include <WebCore/MIMETypeRegistry.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/Scrollbar.h>
#include <WebCore/SecurityOriginData.h>
#include <cstdlib>
#include <cstring>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/WallTime.h>
#include <wtf/WorkQueue.h>
#include <wtf/CallbackAggregator.h>
#include <wtf/Deque.h>
#include <wtf/FileSystem.h>
#include <wtf/ListHashSet.h>
#include <wtf/RefCountedAndCanMakeWeakPtr.h>
#include <wtf/text/Base64.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/text/StringToIntegerConversion.h>
#if ENABLE(WPE_PLATFORM)
#include <wpe/GRefPtrWPE.h>
#include <wpe/wpe-platform.h>
#include <wtf/glib/GUniquePtr.h>
#endif
#include <skia/codec/SkCodec.h>
#include <skia/codec/SkPngDecoder.h>
#include <skia/core/SkData.h>
#include <skia/core/SkPixmap.h>
#include <skia/core/SkRect.h>
#include <skia/core/SkSamplingOptions.h>
#include <skia/core/SkStream.h>
#include <skia/encode/SkJpegEncoder.h>
#include <skia/encode/SkPngEncoder.h>

namespace WebKit {

using DebuggerCompletionHaiku = CompletionHandler<void(std::expected<String, WebExtensionError>&&)>;

// The error a CDP command fails with: Chrome gives runtime.lastError the
// protocol's error object as JSON text.
static String protocolErrorHaiku(const String& message, int code = -32000)
{
    Ref error = JSON::Object::create();
    error->setInteger("code"_s, code);
    error->setString("message"_s, message);
    return error->toJSONString();
}

static constexpr auto navigatedOrClosedHaiku = "Inspected target navigated or closed"_s;

class WebExtensionDebuggerSessionHaiku;

class DebuggerFrontendChannelHaiku final : public Inspector::FrontendChannel {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(DebuggerFrontendChannelHaiku);
public:
    explicit DebuggerFrontendChannelHaiku(WebExtensionDebuggerSessionHaiku& session)
        : m_session(session)
    {
    }

private:
    ConnectionType connectionType() const final { return ConnectionType::Remote; }
    void sendMessageToFrontend(const String&) final;

    WebExtensionDebuggerSessionHaiku& m_session;
};

// One extension's CDP session with one tab (or, by its targetId, with a page
// of the extension's own that is not a tab: its background page).
class WebExtensionDebuggerSessionHaiku final : public RefCountedAndCanMakeWeakPtr<WebExtensionDebuggerSessionHaiku> {
public:
    // A Web Inspector answer: the result, or the error object.
    using Answer = std::expected<Ref<JSON::Object>, Ref<JSON::Object>>;

    static Ref<WebExtensionDebuggerSessionHaiku> create(WebExtensionContext& context, WebExtensionTabIdentifier tab, WebPageProxy& page, const String& targetId = { })
    {
        return adoptRef(*new WebExtensionDebuggerSessionHaiku(context, tab, page, targetId));
    }

    ~WebExtensionDebuggerSessionHaiku() { disconnect(); }

    RefPtr<WebExtensionContext> context() const { return m_context.get(); }
    WebExtensionTabIdentifier tab() const { return m_tab; }
    // A page that is not a tab: its target identifier ("background-ID"); empty for a tab.
    const String& targetId() const { return m_targetId; }
    RefPtr<WebPageProxy> page() const
    {
        RefPtr page = m_page.get();
        return page && !page->isClosed() && m_channel ? page : nullptr;
    }
    // The CDP target identifier of the page: "tab-N" or the non-tab target's.
    String pageTargetId() const { return m_targetId.isEmpty() ? makeString("tab-"_s, m_tab.toUInt64()) : m_targetId; }

    // The debuggee as events name it: {tabId} or {targetId}, and the
    // session of a worker (flat sessions).
    Ref<JSON::Object> debuggee(const String& sessionId = { }) const
    {
        Ref debuggee = JSON::Object::create();
        if (m_targetId.isEmpty())
            debuggee->setDouble("tabId"_s, toWebAPI(m_tab));
        else
            debuggee->setString("targetId"_s, m_targetId);
        if (!sessionId.isEmpty())
            debuggee->setString("sessionId"_s, sessionId);
        return debuggee;
    }

    void connect()
    {
        RefPtr page = m_page.get();
        if (!page || page->isClosed() || m_channel)
            return;
        // Console messages reach a frontend only with the developer extras on.
        m_preferences = &page->preferences();
        retainDeveloperExtras(*m_preferences);
        // The engine announces the page's target to its first frontend only;
        // a later one (the developer tools are open) names it itself.
        m_pageTarget = makeString("page-"_s, page->webPageIDInMainFrameProcess().toUInt64());
        m_channel = makeUnique<DebuggerFrontendChannelHaiku>(*this);
        page->inspectorController().connectFrontend(*m_channel);
    }

    void disconnect()
    {
        if (!m_channel)
            return;
        if (RefPtr page = m_page.get(); page && !page->isClosed()) {
            // What the session changed in the page goes back, before the
            // frontend goes (other frontends keep the page's agents).
            resetPage(*page);
            page->inspectorController().disconnectFrontend(*m_channel);
        }
        m_channel = nullptr;
        if (RefPtr preferences = std::exchange(m_preferences, nullptr))
            releaseDeveloperExtras(*preferences);
        failAll(navigatedOrClosedHaiku);
    }

    // Sends a Web Inspector command to the page's target, or to one of its
    // workers.
    void command(const String& method, Ref<JSON::Object>&& parameters, CompletionHandler<void(Answer&&)>&& completion, const String& worker = { })
    {
        RefPtr page = this->page();
        if (!page) {
            completion(makeUnexpected(errorObject(navigatedOrClosedHaiku)));
            return;
        }
        int inner = nextIdentifier();
        m_pending.add(inner, Pending { m_pageTarget, WTF::move(completion) });
        if (!worker.isEmpty()) {
            Ref message = JSON::Object::create();
            message->setInteger("id"_s, inner);
            message->setString("method"_s, method);
            message->setObject("params"_s, WTF::move(parameters));
            Ref outer = JSON::Object::create();
            outer->setString("workerId"_s, worker);
            outer->setString("message"_s, message->toJSONString());
            // The answer comes as Worker.dispatchMessageFromWorker.
            sendToTarget(*page, m_pageTarget, nextIdentifier(), "Worker.sendMessageToWorker"_s, WTF::move(outer));
            return;
        }
        sendToTarget(*page, m_pageTarget, inner, method, WTF::move(parameters));
    }

    // A command whose answer does not matter.
    void send(const String& method, Ref<JSON::Object>&& parameters = JSON::Object::create())
    {
        if (RefPtr page = this->page())
            sendToTarget(*page, m_pageTarget, nextIdentifier(), method, WTF::move(parameters));
    }

    // A setting the session made in the page: sent now, again to each new
    // target of the page (a navigation into another process), and undone
    // with its reset when the session ends or the extension changes it.
    void setSticky(const String& key, const String& method, Ref<JSON::Object>&& parameters, const String& resetMethod, Ref<JSON::Object>&& resetParameters)
    {
        send(method, parameters.copyRef());
        m_sticky.removeFirstMatching([&](auto& entry) { return entry.key == key; });
        m_sticky.append({ key, method, WTF::move(parameters), resetMethod, WTF::move(resetParameters) });
    }
    void clearSticky(const String& key)
    {
        size_t index = m_sticky.findIf([&](auto& entry) { return entry.key == key; });
        if (index == notFound)
            return;
        auto entry = WTF::move(m_sticky[index]);
        m_sticky.removeAt(index);
        if (!entry.resetMethod.isEmpty())
            send(entry.resetMethod, entry.resetParameters.copyRef());
    }
    bool hasSticky(const String& key) const
    {
        return m_sticky.containsIf([&](auto& entry) { return entry.key == key; });
    }

    void receive(const String& message);
    void fireEvent(const String& method, Ref<JSON::Object>&& parameters, const String& sessionId = { });

    // A session of the developer tools' own (devtools.inspectedWindow): its
    // events go to the observer as the Web Inspector sends them, none to the
    // extension's debugger.
    bool quiet { false };
    Function<void(const String& method, JSON::Object& parameters)> observer;

    // What the extension turned on: the page's events of those domains are
    // forwarded (Console's as Runtime's).
    bool pageEnabled { false };
    bool runtimeEnabled { false };
    bool networkEnabled { false };
    bool domEnabled { false };
    bool debuggerEnabled { false };
    bool cssEnabled { false };
    bool logEnabled { false };
    // The mouse buttons the extension's events hold down (CDP's mask, which
    // is Haiku's: left 1, right 2, middle 4, back 8, forward 16).
    uint32_t buttons { 0 };
    // The page's JavaScript dialogs waiting for an answer, oldest first:
    // the dialog's identifier and how to answer it (Page.handleJavaScriptDialog).
    Vector<std::pair<uint64_t, Function<void(bool, const String&)>>> dialogs;

    // Emulation.setDeviceMetricsOverride: the layout's size in CSS pixels
    // (the view keeps its own), and the device scale screenshots are made at.
    struct DeviceMetrics {
        int width { 0 };
        int height { 0 };
        double scale { 0 };
    };
    std::optional<DeviceMetrics> deviceMetrics;

    // Page.addScriptToEvaluateOnNewDocument, Runtime.addBinding and the
    // emulations made in script: the page's bootstrap script, run before the
    // page's own in every frame of every document it loads.
    Vector<std::pair<String, String>> newDocumentScripts;
    unsigned nextNewDocumentScript { 0 };
    ListHashSet<String> bindings;
    std::optional<std::array<double, 3>> geolocation; // latitude, longitude, accuracy
    std::optional<int> touchPoints;
    void updateBootstrapScript();
    // The bindings and emulations part of it, also run in the page already loaded.
    String emulationScript() const;

    // Request interception: Fetch.enable's patterns, Network.setBlockedURLs,
    // Network.setRequestInterception's (the old API), and offline emulation.
    struct InterceptPattern {
        String urlPattern; // CDP's wildcards: * and ?
        String resourceType; // empty: any
        bool response { false };
    };
    bool fetchEnabled { false };
    Vector<InterceptPattern> fetchPatterns;
    bool legacyInterception { false };
    Vector<InterceptPattern> legacyPatterns;
    Vector<String> blockedURLs;
    bool offline { false };
    void updateInterceptions();
    // A request or response waiting for the extension: the Web Inspector's
    // request identifier, and the stage.
    struct Paused {
        String requestId;
        bool response { false };
        bool legacy { false };
    };
    HashMap<String, Paused> paused;
    unsigned nextPaused { 0 };
    // What requestWillBeSent said of recent requests (the Web Inspector's
    // interception events do not tell the type or frame, nor keep the body).
    struct RequestInfo {
        Ref<JSON::Object> request;
        String type;
        String frameId;
        String loaderId;
    };
    HashMap<String, RequestInfo> requests;
    Deque<String> requestOrder;
    void rememberRequest(const String& requestId, RequestInfo&& info)
    {
        if (requests.set(requestId, WTF::move(info)).isNewEntry)
            requestOrder.append(requestId);
        while (requestOrder.size() > 500)
            requests.remove(requestOrder.takeFirst());
    }

    // Workers of the page, as flat sessions (Target.setAutoAttach or
    // attachToTarget): the Web Inspector's worker identifier, its address,
    // and its session's identifier once attached.
    struct Worker {
        String workerId;
        String url;
        String sessionId;
    };
    Vector<Worker> workers;
    bool autoAttach { false };
    bool discoverTargets { false };
    const Worker* workerForSession(const String& sessionId) const
    {
        for (auto& worker : workers) {
            if (worker.sessionId == sessionId)
                return &worker;
        }
        return nullptr;
    }
    String attachWorker(Worker& worker)
    {
        if (worker.sessionId.isEmpty())
            worker.sessionId = makeString("worker-session-"_s, ++m_nextSession);
        return worker.sessionId;
    }
    void announceWorker(Worker&);
    // A session the extension attached to the page itself (Target.attachToTarget of the page).
    HashSet<String> pageSessions;
    String newPageSession() { return makeString("page-session-"_s, ++m_nextSession); }

    // Debugger.*: scripts' addresses (CDP's call frames carry them), and the
    // breakpoints the extension set (removed when it detaches).
    HashMap<String, String> scriptURLs;
    HashSet<String> breakpoints;
    bool paused_ { false };

    // Profiler.stop waits for ScriptProfiler.trackingComplete.
    CompletionHandler<void(RefPtr<JSON::Object>&&)> profileCompletion;
    double profileStart { 0 };
    bool highlighted { false };
    // Input.dispatchTouchEvent: where the touch is (it is the mouse's left button).
    std::optional<std::pair<double, double>> touchPoint;

private:
    WebExtensionDebuggerSessionHaiku(WebExtensionContext& context, WebExtensionTabIdentifier tab, WebPageProxy& page, const String& targetId)
        : m_context(context)
        , m_tab(tab)
        , m_targetId(targetId)
        , m_page(page)
    {
    }

    struct Pending {
        String target;
        CompletionHandler<void(Answer&&)> completion;
    };

    struct Sticky {
        String key;
        String method;
        Ref<JSON::Object> parameters;
        String resetMethod;
        Ref<JSON::Object> resetParameters;
    };

    // Above the developer tools' identifiers and Summit's MCP's (one
    // billion); the inspector reads identifiers as 32-bit integers.
    int nextIdentifier()
    {
        if (m_nextIdentifier >= std::numeric_limits<int>::max() - 1)
            m_nextIdentifier = 2000000000;
        return ++m_nextIdentifier;
    }

    static Ref<JSON::Object> errorObject(const String& message)
    {
        Ref error = JSON::Object::create();
        error->setInteger("code"_s, -32000);
        error->setString("message"_s, message);
        return error;
    }

    void sendToTarget(WebPageProxy& page, const String& target, int inner, const String& method, Ref<JSON::Object>&& parameters)
    {
        Ref innerMessage = JSON::Object::create();
        innerMessage->setInteger("id"_s, inner);
        innerMessage->setString("method"_s, method);
        innerMessage->setObject("params"_s, WTF::move(parameters));
        int outer = nextIdentifier();
        m_outerToInner.add(outer, inner);
        Ref outerParameters = JSON::Object::create();
        outerParameters->setString("targetId"_s, target);
        outerParameters->setString("message"_s, innerMessage->toJSONString());
        Ref outerMessage = JSON::Object::create();
        outerMessage->setInteger("id"_s, outer);
        outerMessage->setString("method"_s, "Target.sendMessageToTarget"_s);
        outerMessage->setObject("params"_s, WTF::move(outerParameters));
        page.inspectorController().dispatchMessageFromFrontend(outerMessage->toJSONString());
    }

    void complete(int identifier, Answer&& answer)
    {
        auto pending = m_pending.take(identifier);
        if (pending.completion)
            pending.completion(WTF::move(answer));
    }

    // Commands sent to a target that went away are not answered.
    void failTarget(const String& target)
    {
        Vector<int> identifiers;
        for (auto& entry : m_pending) {
            if (entry.value.target == target)
                identifiers.append(entry.key);
        }
        for (auto identifier : identifiers)
            complete(identifier, makeUnexpected(errorObject(navigatedOrClosedHaiku)));
    }

    void failAll(const String& message)
    {
        auto pending = std::exchange(m_pending, { });
        m_outerToInner.clear();
        for (auto& entry : pending) {
            if (entry.value.completion)
                entry.value.completion(makeUnexpected(errorObject(message)));
        }
        if (profileCompletion)
            profileCompletion(nullptr);
    }

    // A new page target (a navigation into another process): the domains
    // the extension turned on, and its settings, go there too, before it commits.
    void enableDomains(const String& target)
    {
        RefPtr page = this->page();
        if (!page)
            return;
        auto send = [&](const String& method, Ref<JSON::Object>&& parameters) {
            int inner = nextIdentifier();
            m_pending.add(inner, Pending { target, [](Answer&&) { } });
            sendToTarget(*page, target, inner, method, WTF::move(parameters));
        };
        if (pageEnabled || !m_sticky.isEmpty())
            send("Page.enable"_s, JSON::Object::create());
        if (runtimeEnabled || !bindings.isEmpty()) {
            send("Runtime.enable"_s, JSON::Object::create());
            send("Console.enable"_s, JSON::Object::create());
        }
        if (networkEnabled || fetchEnabled || legacyInterception || !blockedURLs.isEmpty() || offline)
            send("Network.enable"_s, JSON::Object::create());
        if (debuggerEnabled)
            send("Debugger.enable"_s, JSON::Object::create());
        if (autoAttach)
            send("Worker.enable"_s, JSON::Object::create());
        for (auto& entry : m_sticky)
            send(entry.method, entry.parameters.copyRef());
    }

    // Undoes what the session changed in the page (it may stay inspected).
    void resetPage(WebPageProxy& page)
    {
        for (auto& entry : std::exchange(m_sticky, { })) {
            if (!entry.resetMethod.isEmpty())
                send(entry.resetMethod, entry.resetParameters.copyRef());
        }
        // Requests waiting for this session go on.
        for (auto& entry : std::exchange(paused, { })) {
            Ref parameters = JSON::Object::create();
            parameters->setString("requestId"_s, entry.value.requestId);
            parameters->setString("stage"_s, entry.value.response ? "response"_s : "request"_s);
            send("Network.interceptContinue"_s, WTF::move(parameters));
        }
        for (auto& breakpoint : std::exchange(breakpoints, { })) {
            Ref parameters = JSON::Object::create();
            parameters->setString("breakpointId"_s, breakpoint);
            send("Debugger.removeBreakpoint"_s, WTF::move(parameters));
        }
        if (paused_)
            send("Debugger.resume"_s);
        if (highlighted)
            send("DOM.hideHighlight"_s);
        if (deviceMetrics) {
            page.setUseFixedLayout(false);
            deviceMetrics = std::nullopt;
        }
    }

    void receiveFromTarget(const String& target, const String& message);
    void receiveFromWorker(const String& worker, const String& message);
    void forwardEvent(const String& method, RefPtr<JSON::Object>&& parameters, const String& sessionId = { });
    void interceptedEvent(const String& method, JSON::Object& parameters);

    WeakPtr<WebExtensionContext> m_context;
    WebExtensionTabIdentifier m_tab;
    String m_targetId;
    WeakPtr<WebPageProxy> m_page;
    // Sessions on pages of the same preferences (every tab shares them): the
    // developer extras one turned on stay on until the last of them ends.
    static HashMap<WebPreferences*, unsigned>& developerExtrasUsers()
    {
        static NeverDestroyed<HashMap<WebPreferences*, unsigned>> users;
        return users;
    }
    static HashSet<WebPreferences*>& developerExtrasTurnedOn()
    {
        static NeverDestroyed<HashSet<WebPreferences*>> turnedOn;
        return turnedOn;
    }
    static void retainDeveloperExtras(WebPreferences& preferences)
    {
        if (!developerExtrasUsers().add(&preferences, 0).iterator->value++ && !preferences.developerExtrasEnabled()) {
            developerExtrasTurnedOn().add(&preferences);
            preferences.setDeveloperExtrasEnabled(true);
        }
    }
    static void releaseDeveloperExtras(WebPreferences& preferences)
    {
        auto found = developerExtrasUsers().find(&preferences);
        if (found == developerExtrasUsers().end() || --found->value)
            return;
        developerExtrasUsers().remove(found);
        if (developerExtrasTurnedOn().remove(&preferences))
            preferences.setDeveloperExtrasEnabled(false);
    }

    RefPtr<WebPreferences> m_preferences;
    std::unique_ptr<DebuggerFrontendChannelHaiku> m_channel;
    String m_pageTarget;
    HashSet<String> m_provisionalTargets;
    HashMap<int, Pending> m_pending;
    HashMap<int, int> m_outerToInner;
    Vector<Sticky> m_sticky;
    Vector<std::pair<String, bool>> m_interceptions; // installed in the page: regular expression, response stage
    unsigned m_nextSession { 0 };
    int m_nextIdentifier { 2000000000 };
};

void DebuggerFrontendChannelHaiku::sendMessageToFrontend(const String& message)
{
    // The router calls in while the page dispatches; the session may detach
    // in a completion handler, so it is kept alive for the call.
    Ref protectedSession { m_session };
    protectedSession->receive(message);
}

// Every session of every extension; one per tab, as in Chrome.
static Vector<Ref<WebExtensionDebuggerSessionHaiku>>& debuggerSessionsHaiku()
{
    static NeverDestroyed<Vector<Ref<WebExtensionDebuggerSessionHaiku>>> sessions;
    return sessions;
}

static RefPtr<WebExtensionDebuggerSessionHaiku> debuggerSessionHaiku(WebExtensionTabIdentifier tab)
{
    for (auto& session : debuggerSessionsHaiku()) {
        if (session->targetId().isEmpty() && session->tab() == tab)
            return session.ptr();
    }
    return nullptr;
}

static RefPtr<WebExtensionDebuggerSessionHaiku> debuggerSessionHaiku(const String& targetId)
{
    for (auto& session : debuggerSessionsHaiku()) {
        if (!session->targetId().isEmpty() && session->targetId() == targetId)
            return session.ptr();
    }
    return nullptr;
}

static void removeDebuggerSessionHaiku(WebExtensionDebuggerSessionHaiku& session)
{
    Ref protectedSession { session };
    debuggerSessionsHaiku().removeFirstMatching([&](auto& entry) { return entry.ptr() == &session; });
    session.disconnect();
}

static void fireDebuggerEventHaiku(WebExtensionContext& context, WebExtensionEventListenerType type, Ref<JSON::Array>&& arguments)
{
    if (!context.isLoaded())
        return;
    context.wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [context = Ref { context }, type, json = arguments->toJSONString()] {
        // As tabGroups' events: DispatchHistoryEventHaiku carries any JSON (an array of arguments here).
        context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, json));
    });
}

void WebExtensionDebuggerSessionHaiku::fireEvent(const String& method, Ref<JSON::Object>&& parameters, const String& sessionId)
{
    RefPtr context = m_context.get();
    if (!context || quiet)
        return;
    Ref arguments = JSON::Array::create();
    arguments->pushObject(debuggee(sessionId));
    arguments->pushString(method);
    arguments->pushObject(WTF::move(parameters));
    fireDebuggerEventHaiku(*context, WebExtensionEventListenerType::DebuggerOnEventHaiku, WTF::move(arguments));
}

void WebExtensionDebuggerSessionHaiku::receive(const String& message)
{
    RefPtr value = JSON::Value::parseJSON(message);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return;
    if (auto identifier = object->getInteger("id"_s)) {
        // The answer to a Target.sendMessageToTarget: only its failure matters
        // (the target is gone), the command's own answer comes from the target.
        auto found = m_outerToInner.find(*identifier);
        if (found == m_outerToInner.end())
            return;
        int inner = found->value;
        m_outerToInner.remove(found);
        if (RefPtr error = object->getObject("error"_s))
            complete(inner, makeUnexpected(errorObject(navigatedOrClosedHaiku)));
        return;
    }
    auto method = object->getString("method"_s);
    RefPtr parameters = object->getObject("params"_s);
    if (!parameters)
        return;
    if (method == "Target.dispatchMessageFromTarget"_s) {
        receiveFromTarget(parameters->getString("targetId"_s), parameters->getString("message"_s));
        return;
    }
    if (method == "Target.targetCreated"_s) {
        RefPtr info = parameters->getObject("targetInfo"_s);
        if (info && info->getString("type"_s) == "page"_s && info->getBoolean("isProvisional"_s).value_or(false)) {
            auto target = info->getString("targetId"_s);
            m_provisionalTargets.add(target);
            enableDomains(target);
        }
        return;
    }
    if (method == "Target.didCommitProvisionalTarget"_s) {
        if (observer)
            observer(method, *parameters);
        auto oldTarget = parameters->getString("oldTargetId"_s);
        auto newTarget = parameters->getString("newTargetId"_s);
        m_provisionalTargets.remove(newTarget);
        if (oldTarget == m_pageTarget && !newTarget.isEmpty()) {
            m_pageTarget = newTarget;
            failTarget(oldTarget);
            // The old process's workers and requests went with it.
            for (auto& worker : std::exchange(workers, { })) {
                if (worker.sessionId.isEmpty())
                    continue;
                Ref detached = JSON::Object::create();
                detached->setString("sessionId"_s, worker.sessionId);
                detached->setString("targetId"_s, worker.workerId);
                fireEvent("Target.detachedFromTarget"_s, WTF::move(detached));
            }
            paused.clear();
        }
        return;
    }
    if (method == "Target.targetDestroyed"_s) {
        auto target = parameters->getString("targetId"_s);
        m_provisionalTargets.remove(target);
        failTarget(target);
    }
}

void WebExtensionDebuggerSessionHaiku::announceWorker(Worker& worker)
{
    auto sessionId = attachWorker(worker);
    Ref info = JSON::Object::create();
    info->setString("targetId"_s, worker.workerId);
    info->setString("type"_s, "worker"_s);
    info->setString("title"_s, worker.url);
    info->setString("url"_s, worker.url);
    info->setBoolean("attached"_s, true);
    info->setBoolean("canAccessOpener"_s, false);
    info->setString("openerId"_s, pageTargetId());
    Ref event = JSON::Object::create();
    event->setString("sessionId"_s, sessionId);
    event->setObject("targetInfo"_s, WTF::move(info));
    event->setBoolean("waitingForDebugger"_s, false);
    fireEvent("Target.attachedToTarget"_s, WTF::move(event));
}

void WebExtensionDebuggerSessionHaiku::receiveFromTarget(const String& target, const String& message)
{
    RefPtr value = JSON::Value::parseJSON(message);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return;
    if (auto identifier = object->getInteger("id"_s)) {
        if (!m_pending.contains(*identifier))
            return;
        if (RefPtr error = object->getObject("error"_s)) {
            complete(*identifier, makeUnexpected(error.releaseNonNull()));
            return;
        }
        RefPtr result = object->getObject("result"_s);
        complete(*identifier, result ? result.releaseNonNull() : JSON::Object::create());
        return;
    }
    // Events of a provisional target belong to the load that will commit it.
    if (target != m_pageTarget && !m_provisionalTargets.contains(target))
        return;
    auto method = object->getString("method"_s);
    RefPtr parameters = object->getObject("params"_s);
    if (!parameters)
        return;
    if (quiet) {
        if (observer)
            observer(method, *parameters);
        return;
    }
    if (method == "Worker.workerCreated"_s) {
        auto workerId = parameters->getString("workerId"_s);
        if (workerId.isEmpty())
            return;
        workers.append({ workerId, parameters->getString("url"_s), { } });
        // A worker waiting for its frontends goes on.
        Ref initialized = JSON::Object::create();
        initialized->setString("workerId"_s, workerId);
        send("Worker.initialized"_s, WTF::move(initialized));
        if (discoverTargets) {
            Ref info = JSON::Object::create();
            info->setString("targetId"_s, workerId);
            info->setString("type"_s, "worker"_s);
            info->setString("title"_s, workers.last().url);
            info->setString("url"_s, workers.last().url);
            info->setBoolean("attached"_s, autoAttach);
            Ref event = JSON::Object::create();
            event->setObject("targetInfo"_s, WTF::move(info));
            fireEvent("Target.targetCreated"_s, WTF::move(event));
        }
        if (autoAttach)
            announceWorker(workers.last());
        return;
    }
    if (method == "Worker.workerTerminated"_s) {
        auto workerId = parameters->getString("workerId"_s);
        size_t index = workers.findIf([&](auto& worker) { return worker.workerId == workerId; });
        if (index == notFound)
            return;
        auto worker = workers[index];
        workers.removeAt(index);
        if (!worker.sessionId.isEmpty()) {
            Ref event = JSON::Object::create();
            event->setString("sessionId"_s, worker.sessionId);
            event->setString("targetId"_s, workerId);
            fireEvent("Target.detachedFromTarget"_s, WTF::move(event));
        }
        if (discoverTargets) {
            Ref event = JSON::Object::create();
            event->setString("targetId"_s, workerId);
            fireEvent("Target.targetDestroyed"_s, WTF::move(event));
        }
        return;
    }
    if (method == "Worker.dispatchMessageFromWorker"_s) {
        receiveFromWorker(parameters->getString("workerId"_s), parameters->getString("message"_s));
        return;
    }
    if (method == "Network.requestIntercepted"_s || method == "Network.responseIntercepted"_s) {
        interceptedEvent(method, *parameters);
        return;
    }
    if (method == "ScriptProfiler.trackingComplete"_s) {
        if (profileCompletion)
            profileCompletion(WTF::move(parameters));
        return;
    }
    forwardEvent(method, WTF::move(parameters));
}

void WebExtensionDebuggerSessionHaiku::receiveFromWorker(const String& workerId, const String& message)
{
    RefPtr value = JSON::Value::parseJSON(message);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return;
    if (auto identifier = object->getInteger("id"_s)) {
        if (!m_pending.contains(*identifier))
            return;
        if (RefPtr error = object->getObject("error"_s)) {
            complete(*identifier, makeUnexpected(error.releaseNonNull()));
            return;
        }
        RefPtr result = object->getObject("result"_s);
        complete(*identifier, result ? result.releaseNonNull() : JSON::Object::create());
        return;
    }
    String sessionId;
    for (auto& worker : workers) {
        if (worker.workerId == workerId)
            sessionId = worker.sessionId;
    }
    if (sessionId.isEmpty())
        return;
    forwardEvent(object->getString("method"_s), object->getObject("params"_s), sessionId);
}

// A WebKit console message as CDP's Runtime.consoleAPICalled or Runtime.exceptionThrown.
static std::pair<String, RefPtr<JSON::Object>> consoleEventHaiku(JSON::Object& message)
{
    auto source = message.getString("source"_s);
    auto level = message.getString("level"_s);
    auto type = message.getString("type"_s);
    auto text = message.getString("text"_s);
    double timestamp = WallTime::now().secondsSinceEpoch().milliseconds();
    RefPtr stackTrace = message.getObject("stackTrace"_s);
    if (source == "javascript"_s && level == "error"_s) {
        Ref details = JSON::Object::create();
        details->setInteger("exceptionId"_s, 1);
        details->setString("text"_s, text);
        details->setInteger("lineNumber"_s, std::max(0, message.getInteger("line"_s).value_or(1) - 1));
        details->setInteger("columnNumber"_s, std::max(0, message.getInteger("column"_s).value_or(1) - 1));
        auto url = message.getString("url"_s);
        if (!url.isEmpty())
            details->setString("url"_s, url);
        if (stackTrace)
            details->setObject("stackTrace"_s, stackTrace.releaseNonNull());
        Ref exception = JSON::Object::create();
        exception->setString("type"_s, "object"_s);
        exception->setString("subtype"_s, "error"_s);
        exception->setString("description"_s, text);
        details->setObject("exception"_s, WTF::move(exception));
        Ref event = JSON::Object::create();
        event->setDouble("timestamp"_s, timestamp);
        event->setObject("exceptionDetails"_s, WTF::move(details));
        return { "Runtime.exceptionThrown"_s, WTF::move(event) };
    }
    if (source != "console-api"_s)
        return { };
    // CDP's types are the console method's name.
    String cdpType = type;
    if (type.isEmpty() || type == "log"_s)
        cdpType = level == "warning"_s ? "warning"_s : level == "error"_s ? "error"_s : level == "debug"_s ? "debug"_s : level == "info"_s ? "info"_s : "log"_s;
    else if (type == "timing"_s)
        cdpType = "timeEnd"_s;
    RefPtr parameters = message.getArray("parameters"_s);
    if (!parameters) {
        Ref argument = JSON::Object::create();
        argument->setString("type"_s, "string"_s);
        argument->setString("value"_s, text);
        Ref array = JSON::Array::create();
        array->pushObject(WTF::move(argument));
        parameters = WTF::move(array);
    }
    Ref event = JSON::Object::create();
    event->setString("type"_s, cdpType);
    event->setArray("args"_s, parameters.releaseNonNull());
    event->setInteger("executionContextId"_s, 1);
    event->setDouble("timestamp"_s, timestamp);
    if (stackTrace)
        event->setObject("stackTrace"_s, stackTrace.releaseNonNull());
    return { "Runtime.consoleAPICalled"_s, WTF::move(event) };
}

// Runtime.addBinding's calls reach the session as console messages with this prefix.
static constexpr auto bindingPrefixHaiku = "__summitDebuggerBinding:"_s;

// WebKit's resource types as CDP names them.
static String cdpResourceTypeHaiku(const String& type)
{
    if (type.isEmpty())
        return "Other"_s;
    if (type == "StyleSheet"_s)
        return "Stylesheet"_s;
    if (type == "Beacon"_s)
        return "Ping"_s;
    return type;
}

// CDP's headers are an object; Fetch's and the frontend's lists are of {name, value}.
static Ref<JSON::Array> headerEntriesHaiku(RefPtr<JSON::Object> headers)
{
    Ref entries = JSON::Array::create();
    if (!headers)
        return entries;
    for (auto& [name, value] : *headers) {
        Ref entry = JSON::Object::create();
        entry->setString("name"_s, name);
        entry->setString("value"_s, value->asString());
        entries->pushObject(WTF::move(entry));
    }
    return entries;
}

static Ref<JSON::Object> headerObjectHaiku(RefPtr<JSON::Array> entries)
{
    Ref headers = JSON::Object::create();
    if (!entries)
        return headers;
    for (Ref value : *entries) {
        RefPtr entry = value->asObject();
        if (!entry)
            continue;
        auto name = entry->getString("name"_s);
        if (name.isEmpty())
            continue;
        auto existing = headers->getString(name);
        headers->setString(name, existing.isNull() ? entry->getString("value"_s) : makeString(existing, '\n', entry->getString("value"_s)));
    }
    return headers;
}

// A node of the Web Inspector's DOM as CDP's: backendNodeId is its nodeId
// (WebKit has one kind of identifier), recursively.
static void addBackendNodeIdsHaiku(JSON::Value& value)
{
    if (RefPtr array = value.asArray()) {
        for (Ref item : *array)
            addBackendNodeIdsHaiku(item);
        return;
    }
    RefPtr object = value.asObject();
    if (!object)
        return;
    if (auto nodeId = object->getInteger("nodeId"_s); nodeId && object->getInteger("nodeType"_s))
        object->setInteger("backendNodeId"_s, *nodeId);
    for (auto key : { "children"_s, "contentDocument"_s, "shadowRoots"_s, "templateContent"_s, "pseudoElements"_s, "root"_s, "node"_s, "nodes"_s }) {
        if (RefPtr child = object->getValue(key))
            addBackendNodeIdsHaiku(*child);
    }
}

// WebKit's pause reasons as CDP's.
static String cdpPauseReasonHaiku(const String& reason)
{
    if (reason == "exception"_s || reason == "assert"_s || reason == "CSPViolation"_s || reason == "DOM"_s || reason == "XHR"_s)
        return reason;
    if (reason == "Fetch"_s)
        return "XHR"_s;
    if (reason == "Listener"_s || reason == "AnimationFrame"_s || reason == "Interval"_s || reason == "Timeout"_s)
        return "EventListener"_s;
    return "other"_s;
}

void WebExtensionDebuggerSessionHaiku::forwardEvent(const String& method, RefPtr<JSON::Object>&& parameters, const String& sessionId)
{
    RefPtr context = m_context.get();
    if (!context || !parameters)
        return;
    // A worker's session hears every event of the domains it turned on there.
    bool worker = !sessionId.isEmpty();
    String cdpMethod;
    RefPtr<JSON::Object> cdpParameters;
    if (method == "Console.messageAdded"_s) {
        RefPtr message = parameters->getObject("message"_s);
        if (!message)
            return;
        auto text = message->getString("text"_s);
        if (text.startsWith(bindingPrefixHaiku)) {
            // A call of a binding (Runtime.addBinding): [name, payload].
            RefPtr call = JSON::Value::parseJSON(StringView { text }.substring(bindingPrefixHaiku.length()).toString());
            RefPtr array = call ? call->asArray() : nullptr;
            if (!array || array->length() != 2 || !bindings.contains(array->get(0)->asString()))
                return;
            Ref event = JSON::Object::create();
            event->setString("name"_s, array->get(0)->asString());
            event->setString("payload"_s, array->get(1)->asString());
            event->setInteger("executionContextId"_s, 1);
            fireEvent("Runtime.bindingCalled"_s, WTF::move(event), sessionId);
            return;
        }
        if (!runtimeEnabled && !worker)
            return;
        std::tie(cdpMethod, cdpParameters) = consoleEventHaiku(*message);
        if (logEnabled && message->getString("source"_s) != "console-api"_s && !worker) {
            // Log.entryAdded: the browser's own messages (network, security...).
            Ref entry = JSON::Object::create();
            auto source = message->getString("source"_s);
            entry->setString("source"_s, source == "javascript"_s ? "javascript"_s : source == "network"_s ? "network"_s : source == "security"_s ? "security"_s : "other"_s);
            auto level = message->getString("level"_s);
            entry->setString("level"_s, level == "warning"_s ? "warning"_s : level == "error"_s ? "error"_s : level == "debug"_s ? "verbose"_s : "info"_s);
            entry->setString("text"_s, text);
            entry->setDouble("timestamp"_s, WallTime::now().secondsSinceEpoch().milliseconds());
            if (!message->getString("url"_s).isEmpty())
                entry->setString("url"_s, message->getString("url"_s));
            Ref event = JSON::Object::create();
            event->setObject("entry"_s, WTF::move(entry));
            fireEvent("Log.entryAdded"_s, WTF::move(event));
        }
    } else if (method == "Runtime.executionContextCreated"_s && (runtimeEnabled || worker)) {
        // CDP's description: isDefault and frameId under auxData.
        RefPtr description = parameters->getObject("context"_s);
        if (!description)
            return;
        Ref cdpContext = JSON::Object::create();
        auto identifier = description->getInteger("id"_s).value_or(0);
        cdpContext->setInteger("id"_s, identifier);
        cdpContext->setString("name"_s, description->getString("name"_s));
        cdpContext->setString("origin"_s, emptyString());
        cdpContext->setString("uniqueId"_s, String::number(identifier));
        Ref auxData = JSON::Object::create();
        bool isDefault = description->getString("type"_s) == "normal"_s;
        auxData->setBoolean("isDefault"_s, isDefault);
        auxData->setString("type"_s, isDefault ? "default"_s : "isolated"_s);
        if (!description->getString("frameId"_s).isNull())
            auxData->setString("frameId"_s, description->getString("frameId"_s));
        cdpContext->setObject("auxData"_s, WTF::move(auxData));
        Ref event = JSON::Object::create();
        event->setObject("context"_s, WTF::move(cdpContext));
        cdpMethod = method;
        cdpParameters = WTF::move(event);
    } else if (method.startsWith("Page."_s) && pageEnabled && !worker) {
        static constexpr std::array forwarded { "Page.frameNavigated"_s, "Page.loadEventFired"_s, "Page.domContentEventFired"_s,
            "Page.frameStartedLoading"_s, "Page.frameStoppedLoading"_s, "Page.frameDetached"_s };
        if (std::ranges::find(forwarded, method) == forwarded.end())
            return;
        if (method == "Page.frameNavigated"_s) {
            parameters->setString("type"_s, "Navigation"_s);
            if (RefPtr frame = parameters->getObject("frame"_s); frame && frame->getString("domainAndRegistry"_s).isNull())
                frame->setString("domainAndRegistry"_s, emptyString());
        }
        // CDP's lifecycle events (Page.setLifecycleEventsEnabled) from WebKit's own.
        if (method == "Page.domContentEventFired"_s || method == "Page.loadEventFired"_s) {
            Ref lifecycle = JSON::Object::create();
            lifecycle->setString("frameId"_s, emptyString());
            lifecycle->setString("loaderId"_s, emptyString());
            lifecycle->setString("name"_s, method == "Page.loadEventFired"_s ? "load"_s : "DOMContentLoaded"_s);
            lifecycle->setDouble("timestamp"_s, parameters->getDouble("timestamp"_s).value_or(0));
            cdpMethod = method;
            cdpParameters = WTF::move(parameters);
            fireEvent(cdpMethod, cdpParameters.releaseNonNull());
            fireEvent("Page.lifecycleEvent"_s, WTF::move(lifecycle));
            return;
        }
        cdpMethod = method;
        cdpParameters = WTF::move(parameters);
    } else if (method.startsWith("Network."_s)) {
        auto requestId = parameters->getString("requestId"_s);
        if (method == "Network.requestWillBeSent"_s && !worker) {
            // Kept for interception (its type and frame) and getRequestPostData.
            if (RefPtr request = parameters->getObject("request"_s)) {
                rememberRequest(requestId, RequestInfo { *request, cdpResourceTypeHaiku(parameters->getString("type"_s)),
                    parameters->getString("frameId"_s), parameters->getString("loaderId"_s) });
            }
        }
        if (!networkEnabled && !worker)
            return;
        static constexpr std::array forwarded { "Network.requestWillBeSent"_s, "Network.responseReceived"_s, "Network.loadingFinished"_s,
            "Network.loadingFailed"_s, "Network.dataReceived"_s, "Network.webSocketCreated"_s, "Network.webSocketClosed"_s,
            "Network.webSocketWillSendHandshakeRequest"_s, "Network.webSocketHandshakeResponseReceived"_s, "Network.webSocketFrameReceived"_s,
            "Network.webSocketFrameSent"_s, "Network.webSocketFrameError"_s, "Network.requestServedFromMemoryCache"_s };
        if (std::ranges::find(forwarded, method) == forwarded.end())
            return;
        // WebKit's walltime is CDP's wallTime.
        if (auto wallTime = parameters->getDouble("walltime"_s)) {
            parameters->remove("walltime"_s);
            parameters->setDouble("wallTime"_s, *wallTime);
        }
        if (method == "Network.requestServedFromMemoryCache"_s) {
            Ref event = JSON::Object::create();
            event->setString("requestId"_s, requestId);
            fireEvent("Network.requestServedFromCache"_s, WTF::move(event), sessionId);
            return;
        }
        if (method == "Network.requestWillBeSent"_s || method == "Network.responseReceived"_s)
            parameters->setString("type"_s, cdpResourceTypeHaiku(parameters->getString("type"_s)));
        RefPtr<JSON::Object> extraInfo;
        if (method == "Network.requestWillBeSent"_s) {
            if (RefPtr request = parameters->getObject("request"_s)) {
                request->setBoolean("hasPostData"_s, !request->getString("postData"_s).isNull());
                if (request->getString("initialPriority"_s).isNull())
                    request->setString("initialPriority"_s, parameters->getString("type"_s) == "Document"_s ? "VeryHigh"_s : "High"_s);
                if (request->getString("referrerPolicy"_s).isNull())
                    request->setString("referrerPolicy"_s, "strict-origin-when-cross-origin"_s);
                // Network.requestWillBeSentExtraInfo: the headers as sent (WebKit's are those).
                extraInfo = JSON::Object::create();
                extraInfo->setString("requestId"_s, requestId);
                RefPtr headers = request->getObject("headers"_s);
                extraInfo->setObject("headers"_s, headers ? headers.releaseNonNull() : JSON::Object::create());
                extraInfo->setArray("associatedCookies"_s, JSON::Array::create());
                Ref timing = JSON::Object::create();
                timing->setDouble("requestTime"_s, parameters->getDouble("timestamp"_s).value_or(0));
                extraInfo->setObject("connectTiming"_s, WTF::move(timing));
            }
            if (!parameters->getObject("initiator"_s)) {
                Ref initiator = JSON::Object::create();
                initiator->setString("type"_s, "other"_s);
                parameters->setObject("initiator"_s, WTF::move(initiator));
            }
        } else if (method == "Network.responseReceived"_s) {
            if (RefPtr response = parameters->getObject("response"_s)) {
                auto url = response->getString("url"_s);
                auto source = response->getString("source"_s);
                response->setBoolean("fromDiskCache"_s, source == "disk-cache"_s);
                response->setBoolean("fromServiceWorker"_s, source == "service-worker"_s);
                response->setBoolean("connectionReused"_s, false);
                response->setDouble("connectionId"_s, 0);
                response->setDouble("encodedDataLength"_s, 0);
                response->setString("securityState"_s, url.startsWith("https:"_s) || url.startsWith("wss:"_s) ? "secure"_s : "insecure"_s);
                extraInfo = JSON::Object::create();
                extraInfo->setString("requestId"_s, requestId);
                RefPtr headers = response->getObject("headers"_s);
                extraInfo->setObject("headers"_s, headers ? headers.releaseNonNull() : JSON::Object::create());
                extraInfo->setInteger("statusCode"_s, response->getInteger("status"_s).value_or(0));
                extraInfo->setArray("blockedCookies"_s, JSON::Array::create());
                extraInfo->setString("resourceIPAddressSpace"_s, "Public"_s);
            }
        }
        // ExtraInfo comes before its event's, as Chrome sends it for a request that was not cached.
        if (extraInfo && method == "Network.requestWillBeSent"_s) {
            fireEvent(method, parameters.releaseNonNull(), sessionId);
            fireEvent("Network.requestWillBeSentExtraInfo"_s, extraInfo.releaseNonNull(), sessionId);
            return;
        }
        if (extraInfo)
            fireEvent("Network.responseReceivedExtraInfo"_s, extraInfo.releaseNonNull(), sessionId);
        cdpMethod = method;
        cdpParameters = WTF::move(parameters);
    } else if (method.startsWith("Debugger."_s) && (debuggerEnabled || worker)) {
        if (method == "Debugger.scriptParsed"_s || method == "Debugger.scriptFailedToParse"_s) {
            auto scriptId = parameters->getString("scriptId"_s);
            auto url = parameters->getString("url"_s);
            if (url.isEmpty())
                url = parameters->getString("sourceURL"_s);
            if (!worker)
                scriptURLs.set(scriptId, url);
            parameters->setString("url"_s, url.isNull() ? emptyString() : url);
            parameters->setInteger("executionContextId"_s, 1);
            parameters->setString("hash"_s, emptyString());
            parameters->setString("scriptLanguage"_s, "JavaScript"_s);
            parameters->setBoolean("isModule"_s, parameters->getBoolean("module"_s).value_or(false));
            if (parameters->getString("sourceMapURL"_s).isNull())
                parameters->setString("sourceMapURL"_s, emptyString());
        } else if (method == "Debugger.paused"_s) {
            if (!worker)
                paused_ = true;
            parameters->setString("reason"_s, cdpPauseReasonHaiku(parameters->getString("reason"_s)));
            if (RefPtr frames = parameters->getArray("callFrames"_s)) {
                for (Ref frameValue : *frames) {
                    RefPtr frame = frameValue->asObject();
                    if (!frame)
                        continue;
                    RefPtr location = frame->getObject("location"_s);
                    frame->setString("url"_s, location ? scriptURLs.get(location->getString("scriptId"_s)) : emptyString());
                    if (RefPtr scopes = frame->getArray("scopeChain"_s)) {
                        for (Ref scopeValue : *scopes) {
                            RefPtr scope = scopeValue->asObject();
                            if (!scope)
                                continue;
                            // WebKit: functionName, closure, globalLexicalEnvironment, nestedLexical...
                            auto type = scope->getString("type"_s);
                            scope->setString("type"_s, type == "functionName"_s || type == "closure"_s ? "closure"_s : type == "global"_s ? "global"_s
                                : type == "with"_s ? "with"_s : type == "catch"_s ? "catch"_s : type == "globalLexicalEnvironment"_s ? "script"_s : "block"_s);
                        }
                    }
                }
            }
            if (!parameters->getArray("hitBreakpoints"_s))
                parameters->setArray("hitBreakpoints"_s, JSON::Array::create());
        } else if (method == "Debugger.resumed"_s) {
            if (!worker)
                paused_ = false;
        } else if (method != "Debugger.breakpointResolved"_s)
            return;
        cdpMethod = method;
        cdpParameters = WTF::move(parameters);
    } else if (method.startsWith("DOM."_s) && domEnabled && !worker) {
        // The events CDP has; WebKit's own (event listeners, playback) are not sent.
        static constexpr std::array forwarded { "DOM.documentUpdated"_s, "DOM.setChildNodes"_s, "DOM.attributeModified"_s, "DOM.attributeRemoved"_s,
            "DOM.inlineStyleInvalidated"_s, "DOM.characterDataModified"_s, "DOM.childNodeCountUpdated"_s, "DOM.childNodeInserted"_s,
            "DOM.childNodeRemoved"_s, "DOM.shadowRootPushed"_s, "DOM.shadowRootPopped"_s, "DOM.pseudoElementAdded"_s, "DOM.pseudoElementRemoved"_s };
        if (std::ranges::find(forwarded, method) == forwarded.end())
            return;
        addBackendNodeIdsHaiku(*parameters);
        if (RefPtr nodes = parameters->getArray("nodes"_s))
            addBackendNodeIdsHaiku(*nodes);
        if (RefPtr node = parameters->getObject("node"_s))
            addBackendNodeIdsHaiku(*node);
        if (RefPtr root = parameters->getObject("root"_s))
            addBackendNodeIdsHaiku(*root);
        cdpMethod = method;
        cdpParameters = WTF::move(parameters);
    } else if (method.startsWith("CSS."_s) && cssEnabled && !worker) {
        static constexpr std::array forwarded { "CSS.styleSheetAdded"_s, "CSS.styleSheetRemoved"_s, "CSS.styleSheetChanged"_s, "CSS.mediaQueryResultChanged"_s };
        if (std::ranges::find(forwarded, method) == forwarded.end())
            return;
        cdpMethod = method;
        cdpParameters = WTF::move(parameters);
    } else if (worker) {
        cdpMethod = method;
        cdpParameters = WTF::move(parameters);
    }
    if (cdpMethod.isEmpty() || !cdpParameters)
        return;
    fireEvent(cdpMethod, cdpParameters.releaseNonNull(), sessionId);
}

// ---- Request interception ----
//
// Fetch.*, Network.setBlockedURLs, Network.setRequestInterception and
// offline emulation, on the Web Inspector's interception
// (Network.setInterceptionEnabled, addInterception and the intercept*
// commands): requests and responses whose address matches a pattern wait
// for the frontend. Other frontends of the page (Summit's developer tools
// block addresses with it) share it, so each answers only for its own patterns.

// CDP's URL patterns: * any characters, ? one, a backslash escapes.
static bool wildcardMatchesHaiku(StringView pattern, StringView text)
{
    if (pattern.isEmpty())
        return true;
    size_t p = 0, t = 0, star = notFound, starText = 0;
    while (t < text.length()) {
        if (p < pattern.length() && pattern[p] == '\\' && p + 1 < pattern.length() && pattern[p + 1] == text[t]) {
            p += 2;
            ++t;
        } else if (p < pattern.length() && pattern[p] != '*' && pattern[p] != '\\' && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.length() && pattern[p] == '*') {
            star = p++;
            starText = t;
        } else if (star != notFound) {
            p = star + 1;
            t = ++starText;
        } else
            return false;
    }
    while (p < pattern.length() && pattern[p] == '*')
        ++p;
    return p == pattern.length();
}

// The same pattern as a regular expression for addInterception.
static String wildcardRegexHaiku(const String& pattern)
{
    if (pattern.isEmpty())
        return ".*"_s;
    StringBuilder expression;
    expression.append('^');
    for (unsigned i = 0; i < pattern.length(); ++i) {
        char16_t c = pattern[i];
        if (c == '\\' && i + 1 < pattern.length()) {
            c = pattern[++i];
            if (isASCIIAlphanumeric(c))
                expression.append(c);
            else
                expression.append('\\', c);
        } else if (c == '*')
            expression.append(".*"_s);
        else if (c == '?')
            expression.append('.');
        else if (isASCIIAlphanumeric(c) || c > 0x7f)
            expression.append(c);
        else
            expression.append('\\', c);
    }
    expression.append('$');
    return expression.toString();
}

void WebExtensionDebuggerSessionHaiku::updateInterceptions()
{
    // What the page should intercept for this session: regular expressions and stages.
    Vector<std::pair<String, bool>> wanted;
    auto want = [&](const String& pattern, bool response) {
        std::pair<String, bool> entry { wildcardRegexHaiku(pattern), response };
        if (!wanted.contains(entry))
            wanted.append(WTF::move(entry));
    };
    if (offline)
        want("*"_s, false);
    for (auto& pattern : blockedURLs)
        want(pattern, false);
    if (fetchEnabled) {
        for (auto& pattern : fetchPatterns)
            want(pattern.urlPattern, pattern.response);
    }
    if (legacyInterception) {
        for (auto& pattern : legacyPatterns)
            want(pattern.urlPattern, pattern.response);
    }
    auto interception = [](const std::pair<String, bool>& entry) {
        Ref parameters = JSON::Object::create();
        parameters->setString("url"_s, entry.first);
        parameters->setString("stage"_s, entry.second ? "response"_s : "request"_s);
        parameters->setBoolean("caseSensitive"_s, true);
        parameters->setBoolean("isRegex"_s, true);
        return parameters;
    };
    for (auto& entry : m_interceptions) {
        if (!wanted.contains(entry))
            send("Network.removeInterception"_s, interception(entry));
    }
    bool hadAny = !m_interceptions.isEmpty();
    if (!wanted.isEmpty() && !hadAny) {
        // Interception needs the page's network agent on; "already enabled"
        // (another frontend's interception) is fine.
        send("Network.enable"_s);
        Ref enabled = JSON::Object::create();
        enabled->setBoolean("enabled"_s, true);
        // Turned on for every new target of the page too; never turned off
        // here, as other frontends may intercept (no patterns: nothing waits).
        setSticky("interception"_s, "Network.setInterceptionEnabled"_s, WTF::move(enabled), { }, JSON::Object::create());
    }
    for (auto& entry : wanted) {
        if (!m_interceptions.contains(entry)) {
            send("Network.addInterception"_s, interception(entry));
            setSticky(makeString("intercept:"_s, entry.second ? "response:"_s : "request:"_s, entry.first), "Network.addInterception"_s, interception(entry),
                "Network.removeInterception"_s, interception(entry));
        }
    }
    for (auto& entry : m_interceptions) {
        if (!wanted.contains(entry))
            m_sticky.removeFirstMatching([&](auto& sticky) { return sticky.key == makeString("intercept:"_s, entry.second ? "response:"_s : "request:"_s, entry.first); });
    }
    m_interceptions = WTF::move(wanted);
}

static String cdpRequestStringHaiku(JSON::Object& request, ASCIILiteral key)
{
    auto value = request.getString(key);
    return value.isNull() ? emptyString() : value;
}

void WebExtensionDebuggerSessionHaiku::interceptedEvent(const String& method, JSON::Object& parameters)
{
    bool response = method == "Network.responseIntercepted"_s;
    auto requestId = parameters.getString("requestId"_s);
    auto found = requests.find(requestId);
    RefPtr<JSON::Object> request = parameters.getObject("request"_s);
    if (!request && found != requests.end())
        request = found->value.request.ptr();
    auto url = request ? request->getString("url"_s) : String();
    RefPtr responseObject = parameters.getObject("response"_s);
    if (url.isEmpty() && responseObject)
        url = responseObject->getString("url"_s);
    String type = found != requests.end() ? found->value.type : String("Other"_s);
    auto matches = [&](const Vector<InterceptPattern>& patterns) {
        for (auto& pattern : patterns) {
            if (pattern.response == response && wildcardMatchesHaiku(pattern.urlPattern, url)
                && (pattern.resourceType.isEmpty() || pattern.resourceType == type))
                return true;
        }
        return false;
    };
    auto continueIt = [&] {
        Ref answer = JSON::Object::create();
        answer->setString("requestId"_s, requestId);
        answer->setString("stage"_s, response ? "response"_s : "request"_s);
        send("Network.interceptContinue"_s, WTF::move(answer));
    };
    if (!response && (offline || blockedURLs.containsIf([&](auto& pattern) { return wildcardMatchesHaiku(pattern, url); }))) {
        // Blocked (setBlockedURLs) or offline (emulateNetworkConditions): it fails.
        Ref answer = JSON::Object::create();
        answer->setString("requestId"_s, requestId);
        answer->setString("errorType"_s, offline ? "General"_s : "AccessControl"_s);
        send("Network.interceptRequestWithError"_s, WTF::move(answer));
        return;
    }
    bool forFetch = fetchEnabled && matches(fetchPatterns);
    bool forLegacy = !forFetch && legacyInterception && matches(legacyPatterns);
    if (!forFetch && !forLegacy) {
        // Another frontend's pattern, or a type this session does not want:
        // only continued when the address is one of this session's.
        if (m_interceptions.containsIf([&](auto& entry) { return entry.second == response; })
            && (fetchPatterns.containsIf([&](auto& pattern) { return pattern.response == response && wildcardMatchesHaiku(pattern.urlPattern, url); })
                || legacyPatterns.containsIf([&](auto& pattern) { return pattern.response == response && wildcardMatchesHaiku(pattern.urlPattern, url); })))
            continueIt();
        return;
    }
    auto pausedId = makeString("interception-job-"_s, ++nextPaused, ".0"_s);
    paused.set(pausedId, Paused { requestId, response, forLegacy });
    Ref cdpRequest = JSON::Object::create();
    cdpRequest->setString("url"_s, url);
    cdpRequest->setString("method"_s, request ? cdpRequestStringHaiku(*request, "method"_s) : "GET"_s);
    RefPtr headers = request ? request->getObject("headers"_s) : nullptr;
    cdpRequest->setObject("headers"_s, headers ? headers.releaseNonNull() : JSON::Object::create());
    if (request && !request->getString("postData"_s).isNull()) {
        cdpRequest->setString("postData"_s, request->getString("postData"_s));
        cdpRequest->setBoolean("hasPostData"_s, true);
    }
    cdpRequest->setString("initialPriority"_s, "High"_s);
    cdpRequest->setString("referrerPolicy"_s, request && !request->getString("referrerPolicy"_s).isNull() ? request->getString("referrerPolicy"_s) : "strict-origin-when-cross-origin"_s);
    Ref event = JSON::Object::create();
    auto frameId = found != requests.end() ? found->value.frameId : emptyString();
    if (forLegacy) {
        event->setString("interceptionId"_s, pausedId);
        event->setObject("request"_s, WTF::move(cdpRequest));
        event->setString("frameId"_s, frameId);
        event->setString("resourceType"_s, type);
        event->setBoolean("isNavigationRequest"_s, type == "Document"_s);
        event->setString("requestId"_s, requestId);
        if (responseObject) {
            event->setInteger("responseStatusCode"_s, responseObject->getInteger("status"_s).value_or(0));
            RefPtr responseHeaders = responseObject->getObject("headers"_s);
            event->setObject("responseHeaders"_s, responseHeaders ? responseHeaders.releaseNonNull() : JSON::Object::create());
        }
        fireEvent("Network.requestIntercepted"_s, WTF::move(event));
        return;
    }
    event->setString("requestId"_s, pausedId);
    event->setObject("request"_s, WTF::move(cdpRequest));
    event->setString("frameId"_s, frameId);
    event->setString("resourceType"_s, type);
    event->setString("networkId"_s, requestId);
    if (responseObject) {
        event->setInteger("responseStatusCode"_s, responseObject->getInteger("status"_s).value_or(0));
        event->setString("responseStatusText"_s, responseObject->getString("statusText"_s));
        event->setArray("responseHeaders"_s, headerEntriesHaiku(responseObject->getObject("headers"_s)));
    }
    fireEvent("Fetch.requestPaused"_s, WTF::move(event));
}

// The tab a debuggee names: {tabId}, or {targetId} as getTargets() gives ("tab-N").
static std::optional<WebExtensionTabIdentifier> debuggeeTabHaiku(const JSON::Object& target, String& error)
{
    if (auto tabId = target.getDouble("tabId"_s)) {
        auto identifier = toWebExtensionTabIdentifier(*tabId);
        if (!isValid(identifier)) {
            error = makeString("No tab with given id "_s, static_cast<int64_t>(*tabId), "."_s);
            return std::nullopt;
        }
        return identifier;
    }
    auto targetId = target.getString("targetId"_s);
    if (targetId.startsWith("tab-"_s)) {
        if (auto number = parseInteger<uint64_t>(StringView { targetId }.substring(4))) {
            if (auto identifier = toWebExtensionTabIdentifier(static_cast<double>(*number)); isValid(identifier))
                return identifier;
        }
        error = "No target with given id found."_s;
        return std::nullopt;
    }
    if (!targetId.isEmpty()) {
        error = "No target with given id found."_s;
        return std::nullopt;
    }
    // Chrome attaches to an extension's background page by {extensionId}
    // only with --silent-debugger-extension-api.
    error = target.getString("extensionId"_s).isNull() ? "Either tab id or target id must be specified."_s
        : "Cannot attach to this target unless '--silent-debugger-extension-api' flag is enabled."_s;
    return std::nullopt;
}

// The pages an extension may debug: with the debugger permission, as in
// Chrome, any web page, about:blank and its own pages; file: pages with
// access to them; not other extensions' pages nor the browser's own.
static bool canDebugTabHaiku(WebExtensionContext& context, WebExtensionTab& tab, String& error)
{
    auto url = tab.url();
    if (url.isEmpty() || url.isAboutBlank())
        return true;
    if (context.isURLForThisExtension(url))
        return true;
    if (url.protocolIsInHTTPFamily())
        return true;
    if (url.protocolIsFile()) {
        if (tab.extensionHasPermission())
            return true;
        error = "Cannot attach to this target."_s;
        return false;
    }
    if (url.protocolIs("webkit-extension"_s) || url.protocolIs("chrome-extension"_s) || url.protocolIs("moz-extension"_s))
        error = makeString("Cannot access a "_s, url.protocol(), "://"_s, " URL of different extension"_s);
    else
        error = makeString("Cannot access contents of url \""_s, url.string(), "\". Extension manifest must request permission to access this host."_s);
    return false;
}

// ---- Runtime.evaluate's REPL mode ----
//
// CDP's replMode allows top-level await and returns the value of the last
// expression statement. JavaScriptCore evaluates a script, where await is a
// syntax error, so such code runs again as the body of an async function
// whose last expression statement is returned. Finding that statement takes
// a small JavaScript tokenizer: statements end at ';', at line breaks where
// a statement can end, and after a block statement's '}'; the search goes
// from the last statement into blocks and labelled blocks, past break and
// continue, and gives up at declarations and other statements.

namespace {

struct ReplTokenHaiku {
    enum class Kind : uint8_t { Word, Value, Punctuator };
    Kind kind;
    unsigned start;
    unsigned end;
    bool newlineBefore;
    char16_t character; // a punctuator's first character
};

class ReplTokenizerHaiku {
public:
    explicit ReplTokenizerHaiku(StringView code)
        : m_code(code)
    {
    }

    // All tokens, or nothing when the code cannot be tokenized (unterminated
    // string, comment, template or regular expression).
    std::optional<Vector<ReplTokenHaiku>> tokenize()
    {
        Vector<ReplTokenHaiku> tokens;
        unsigned position = 0;
        if (!tokenizeUntil(position, tokens, false))
            return std::nullopt;
        return tokens;
    }

private:
    static bool isWordCharacter(char16_t c) { return isASCIIAlphanumeric(c) || c == '_' || c == '$' || c > 0x7f; }
    static bool isLineTerminator(char16_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }

    bool regexAllowed(const Vector<ReplTokenHaiku>& tokens) const
    {
        if (tokens.isEmpty())
            return true;
        auto& last = tokens.last();
        if (last.kind == ReplTokenHaiku::Kind::Value)
            return false;
        if (last.kind == ReplTokenHaiku::Kind::Punctuator)
            return last.character != ')' && last.character != ']' && last.character != '}';
        auto word = m_code.substring(last.start, last.end - last.start);
        for (auto keyword : { "return"_s, "typeof"_s, "case"_s, "do"_s, "else"_s, "in"_s, "of"_s, "new"_s, "delete"_s, "void"_s, "throw"_s, "instanceof"_s, "yield"_s, "await"_s })
            if (word == keyword)
                return true;
        return false;
    }

    // Tokens up to the end, or (inside a template's ${}) up to its '}'.
    bool tokenizeUntil(unsigned& position, Vector<ReplTokenHaiku>& tokens, bool inSubstitution)
    {
        bool newline = false;
        int depth = 0;
        while (position < m_code.length()) {
            char16_t c = m_code[position];
            if (isLineTerminator(c)) {
                newline = true;
                ++position;
                continue;
            }
            if (isASCIIWhitespace(c) || c == 0xa0 || c == 0xfeff) {
                ++position;
                continue;
            }
            char16_t next = position + 1 < m_code.length() ? m_code[position + 1] : 0;
            if (c == '/' && next == '/') {
                while (position < m_code.length() && !isLineTerminator(m_code[position]))
                    ++position;
                continue;
            }
            if (c == '/' && next == '*') {
                auto end = m_code.find("*/"_s, position + 2);
                if (end == notFound)
                    return false;
                for (unsigned i = position; i < end; ++i)
                    newline = newline || isLineTerminator(m_code[i]);
                position = end + 2;
                continue;
            }
            unsigned start = position;
            if (c == '"' || c == '\'') {
                ++position;
                while (position < m_code.length() && m_code[position] != c) {
                    if (m_code[position] == '\\')
                        ++position;
                    else if (isLineTerminator(m_code[position]))
                        return false;
                    ++position;
                }
                if (position >= m_code.length())
                    return false;
                ++position;
                tokens.append({ ReplTokenHaiku::Kind::Value, start, position, newline, c });
            } else if (c == '`') {
                ++position;
                while (true) {
                    if (position >= m_code.length())
                        return false;
                    char16_t t = m_code[position];
                    if (t == '\\') {
                        position += 2;
                        continue;
                    }
                    if (t == '`') {
                        ++position;
                        break;
                    }
                    if (t == '$' && position + 1 < m_code.length() && m_code[position + 1] == '{') {
                        position += 2;
                        Vector<ReplTokenHaiku> inner;
                        if (!tokenizeUntil(position, inner, true))
                            return false;
                        continue;
                    }
                    ++position;
                }
                tokens.append({ ReplTokenHaiku::Kind::Value, start, position, newline, c });
            } else if (c == '/' && regexAllowed(tokens)) {
                ++position;
                bool inClass = false;
                while (true) {
                    if (position >= m_code.length() || isLineTerminator(m_code[position]))
                        return false;
                    char16_t r = m_code[position];
                    if (r == '\\') {
                        position += 2;
                        continue;
                    }
                    if (r == '[')
                        inClass = true;
                    else if (r == ']')
                        inClass = false;
                    else if (r == '/' && !inClass)
                        break;
                    ++position;
                }
                ++position;
                while (position < m_code.length() && isWordCharacter(m_code[position]))
                    ++position;
                tokens.append({ ReplTokenHaiku::Kind::Value, start, position, newline, c });
            } else if (isASCIIDigit(c) || (c == '.' && isASCIIDigit(next))) {
                while (position < m_code.length() && (isWordCharacter(m_code[position]) || m_code[position] == '.'))
                    ++position;
                tokens.append({ ReplTokenHaiku::Kind::Value, start, position, newline, c });
            } else if (isWordCharacter(c) || c == '#' || c == '\\') {
                ++position;
                while (position < m_code.length() && (isWordCharacter(m_code[position]) || m_code[position] == '\\'))
                    ++position;
                tokens.append({ ReplTokenHaiku::Kind::Word, start, position, newline, c });
            } else {
                if (c == '{' || c == '(' || c == '[')
                    ++depth;
                else if (c == '}' || c == ')' || c == ']') {
                    if (c == '}' && inSubstitution && !depth) {
                        ++position;
                        return true;
                    }
                    --depth;
                }
                ++position;
                // ++, --, ?. and => matter to statement ends; others need not be whole.
                if ((c == '+' || c == '-') && next == c)
                    ++position;
                tokens.append({ ReplTokenHaiku::Kind::Punctuator, start, position, newline, c });
            }
            newline = false;
        }
        return !inSubstitution;
    }

    StringView m_code;
};

} // namespace

static bool replWordIsHaiku(StringView code, const ReplTokenHaiku& token, ASCIILiteral word)
{
    return token.kind == ReplTokenHaiku::Kind::Word && code.substring(token.start, token.end - token.start) == word;
}

// The token index after the bracket closing the one at `open`.
static std::optional<size_t> replMatchingHaiku(const Vector<ReplTokenHaiku>& tokens, size_t open, size_t end)
{
    int depth = 0;
    for (size_t i = open; i < end; ++i) {
        if (tokens[i].kind != ReplTokenHaiku::Kind::Punctuator)
            continue;
        char16_t c = tokens[i].character;
        if (c == '{' || c == '(' || c == '[')
            ++depth;
        else if ((c == '}' || c == ')' || c == ']') && !--depth)
            return i + 1;
    }
    return std::nullopt;
}

// The statements of tokens [begin, end) as token ranges.
static Vector<std::pair<size_t, size_t>> replStatementsHaiku(StringView code, const Vector<ReplTokenHaiku>& tokens, size_t begin, size_t end)
{
    static constexpr auto blockKeywords = std::to_array<ASCIILiteral>({ "if"_s, "for"_s, "while"_s, "switch"_s, "try"_s, "function"_s, "class"_s, "with"_s, "async"_s });
    Vector<std::pair<size_t, size_t>> statements;
    size_t start = begin;
    int depth = 0;
    auto startsBlockStatement = [&](size_t first) {
        if (first >= end)
            return false;
        if (tokens[first].kind == ReplTokenHaiku::Kind::Punctuator && tokens[first].character == '{')
            return true;
        for (auto keyword : blockKeywords) {
            if (replWordIsHaiku(code, tokens[first], keyword))
                return true;
        }
        // A labelled statement.
        return first + 1 < end && tokens[first].kind == ReplTokenHaiku::Kind::Word && tokens[first + 1].kind == ReplTokenHaiku::Kind::Punctuator
            && tokens[first + 1].character == ':';
    };
    auto endsValue = [&](const ReplTokenHaiku& token) {
        if (token.kind != ReplTokenHaiku::Kind::Punctuator)
            return true;
        return token.character == ')' || token.character == ']' || token.character == '}'
            || ((token.character == '+' || token.character == '-') && token.end - token.start == 2);
    };
    auto continuesExpression = [&](const ReplTokenHaiku& token) {
        if (token.kind != ReplTokenHaiku::Kind::Punctuator)
            return replWordIsHaiku(code, token, "in"_s) || replWordIsHaiku(code, token, "of"_s) || replWordIsHaiku(code, token, "instanceof"_s);
        if ((token.character == '+' || token.character == '-') && token.end - token.start == 2)
            return false;
        static constexpr std::array<char16_t, 18> continuing { '.', '(', '[', '`', '+', '-', '*', '/', '%', '=', '<', '>', '&', '|', '^', '?', ':', ',' };
        return std::ranges::find(continuing, token.character) != continuing.end();
    };
    for (size_t i = begin; i < end; ++i) {
        auto& token = tokens[i];
        if (!depth && i > start && token.newlineBefore && endsValue(tokens[i - 1]) && !continuesExpression(token)) {
            statements.append({ start, i });
            start = i;
        }
        if (token.kind != ReplTokenHaiku::Kind::Punctuator)
            continue;
        char16_t c = token.character;
        if (c == '{' || c == '(' || c == '[')
            ++depth;
        else if (c == '}' || c == ')' || c == ']') {
            --depth;
            // A block statement ends at its '}' unless else, catch, finally
            // or a do's while follows.
            if (!depth && c == '}' && startsBlockStatement(start) && i + 1 < end) {
                auto& following = tokens[i + 1];
                bool continues = replWordIsHaiku(code, following, "else"_s) || replWordIsHaiku(code, following, "catch"_s)
                    || replWordIsHaiku(code, following, "finally"_s) || replWordIsHaiku(code, following, "while"_s)
                    || (following.kind == ReplTokenHaiku::Kind::Punctuator && following.character != '{' && following.character != ';');
                if (!continues) {
                    statements.append({ start, i + 1 });
                    start = i + 1;
                }
            }
        } else if (c == ';' && !depth) {
            if (i > start)
                statements.append({ start, i });
            start = i + 1;
        }
    }
    if (start < end)
        statements.append({ start, end });
    return statements;
}

// The expression statements whose value can be the code's completion value:
// at any depth of blocks, labels, if/else, loops and try (not inside
// functions), as token indices. Each assigns to a variable the async body
// returns, so the last one run gives the value, as in a REPL.
static void replCompletionStartsHaiku(StringView, const Vector<ReplTokenHaiku>&, size_t begin, size_t end, Vector<size_t>& starts, unsigned nesting);

static void replStatementCompletionHaiku(StringView code, const Vector<ReplTokenHaiku>& tokens, size_t first, size_t last, Vector<size_t>& starts, unsigned nesting)
{
    if (nesting > 32)
        return;
    auto punctuator = [&](size_t index, char16_t character) {
        return index < last && tokens[index].kind == ReplTokenHaiku::Kind::Punctuator && tokens[index].character == character;
    };
    auto word = [&](size_t index, ASCIILiteral name) {
        return index < last && replWordIsHaiku(code, tokens[index], name);
    };
    // A label's statement.
    while (first + 1 < last && tokens[first].kind == ReplTokenHaiku::Kind::Word && punctuator(first + 1, ':'))
        first += 2;
    if (first >= last)
        return;
    // A loop's or if's body: a block or one statement; the index after it.
    auto body = [&](size_t at) -> size_t {
        if (at >= last)
            return last;
        if (punctuator(at, '{')) {
            auto close = replMatchingHaiku(tokens, at, last);
            if (!close)
                return last;
            replCompletionStartsHaiku(code, tokens, at + 1, *close - 1, starts, nesting + 1);
            return *close;
        }
        size_t stop = at;
        int depth = 0;
        for (; stop < last; ++stop) {
            if (tokens[stop].kind == ReplTokenHaiku::Kind::Punctuator) {
                char16_t c = tokens[stop].character;
                if (c == '{' || c == '(' || c == '[')
                    ++depth;
                else if (c == '}' || c == ')' || c == ']')
                    --depth;
                else if (c == ';' && !depth)
                    break;
            } else if (!depth && stop > at && word(stop, "else"_s))
                break;
        }
        replStatementCompletionHaiku(code, tokens, at, stop, starts, nesting + 1);
        return punctuator(stop, ';') ? stop + 1 : stop;
    };
    // The parenthesized head of if, for, while and with; the index after it.
    auto head = [&](size_t at) -> std::optional<size_t> {
        while (at < last && !punctuator(at, '('))
            ++at; // for await (
        if (at >= last)
            return std::nullopt;
        return replMatchingHaiku(tokens, at, last);
    };
    if (punctuator(first, '{')) {
        if (auto close = replMatchingHaiku(tokens, first, last))
            replCompletionStartsHaiku(code, tokens, first + 1, *close - 1, starts, nesting + 1);
        return;
    }
    if (word(first, "else"_s)) {
        // The else of the previous statement, split from it at a ';'.
        replStatementCompletionHaiku(code, tokens, first + 1, last, starts, nesting + 1);
        return;
    }
    if (word(first, "if"_s)) {
        auto close = head(first + 1);
        if (!close)
            return;
        size_t after = body(*close);
        if (word(after, "else"_s))
            replStatementCompletionHaiku(code, tokens, after + 1, last, starts, nesting + 1);
        return;
    }
    if (word(first, "for"_s) || word(first, "while"_s) || word(first, "with"_s)) {
        if (auto close = head(first + 1))
            body(*close);
        return;
    }
    if (word(first, "do"_s)) {
        body(first + 1);
        return;
    }
    if (word(first, "try"_s)) {
        size_t at = body(first + 1);
        if (word(at, "catch"_s)) {
            ++at;
            if (punctuator(at, '(')) {
                auto close = replMatchingHaiku(tokens, at, last);
                at = close ? *close : last;
            }
            body(at);
        }
        // A finally block's values are not the statement's.
        return;
    }
    static constexpr auto declarations = std::to_array<ASCIILiteral>({ "var"_s, "let"_s, "const"_s, "function"_s, "class"_s, "switch"_s,
        "throw"_s, "return"_s, "break"_s, "continue"_s, "import"_s, "export"_s, "debugger"_s });
    for (auto keyword : declarations) {
        if (word(first, keyword))
            return;
    }
    if (word(first, "async"_s) && word(first + 1, "function"_s))
        return;
    starts.append(first);
}

static void replCompletionStartsHaiku(StringView code, const Vector<ReplTokenHaiku>& tokens, size_t begin, size_t end, Vector<size_t>& starts, unsigned nesting)
{
    for (auto [first, last] : replStatementsHaiku(code, tokens, begin, end))
        replStatementCompletionHaiku(code, tokens, first, last, starts, nesting);
}

// The code as an async function's body that returns its completion value
// when the statements could be found; the second is the code as it is.
static std::pair<String, String> replAsyncBodiesHaiku(const String& code)
{
    auto wrap = [](StringView body) {
        return makeString("(async () => {\n"_s, body, "\n})()"_s);
    };
    String plain = wrap(code);
    auto tokens = ReplTokenizerHaiku(code).tokenize();
    if (!tokens)
        return { plain, plain };
    Vector<size_t> starts;
    replCompletionStartsHaiku(code, *tokens, 0, tokens->size(), starts, 0);
    if (starts.isEmpty())
        return { plain, plain };
    static constexpr auto completion = "__summitReplCompletion"_s;
    StringBuilder body;
    body.append("let "_s, completion, ";\n"_s);
    StringView view { code };
    unsigned copied = 0;
    for (auto index : starts) {
        unsigned offset = (*tokens)[index].start;
        if (offset < copied)
            continue;
        body.append(view.substring(copied, offset - copied), completion, " = "_s);
        copied = offset;
    }
    body.append(view.substring(copied), "\n;return "_s, completion, ";"_s);
    return { wrap(body.toString()), plain };
}

// ---- Commands ----

static void answerHaiku(DebuggerCompletionHaiku& completion, WebExtensionDebuggerSessionHaiku::Answer&& answer)
{
    if (!answer) {
        completion(makeUnexpected(answer.error()->toJSONString()));
        return;
    }
    completion(answer.value()->toJSONString());
}

static void emptyAnswerHaiku(DebuggerCompletionHaiku&& completion)
{
    completion(JSON::Object::create()->toJSONString());
}

// WebKit's {result, wasThrown} as CDP's {result, exceptionDetails}.
static Ref<JSON::Object> evaluationResultHaiku(Ref<JSON::Object>&& answer)
{
    RefPtr result = answer->getObject("result"_s);
    Ref cdp = JSON::Object::create();
    if (!result)
        result = JSON::Object::create();
    if (answer->getBoolean("wasThrown"_s).value_or(false)) {
        Ref details = JSON::Object::create();
        details->setInteger("exceptionId"_s, 1);
        details->setString("text"_s, "Uncaught"_s);
        details->setInteger("lineNumber"_s, 0);
        details->setInteger("columnNumber"_s, 0);
        // A syntax error is the script's, before it ran: CDP names the
        // script and has no stack for it.
        if (result->getString("className"_s) == "SyntaxError"_s)
            details->setString("scriptId"_s, "0"_s);
        details->setObject("exception"_s, *result);
        cdp->setObject("exceptionDetails"_s, WTF::move(details));
    }
    cdp->setObject("result"_s, result.releaseNonNull());
    return cdp;
}

static bool isSyntaxErrorHaiku(const JSON::Object& answer)
{
    RefPtr result = answer.getObject("result"_s);
    return answer.getBoolean("wasThrown"_s).value_or(false) && result && result->getString("className"_s) == "SyntaxError"_s;
}

// Evaluates, then (awaitPromise or returnByValue of an object) takes the
// value through Runtime.callFunctionOn, which awaits promises.
static void evaluateHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, const String& expression, Ref<JSON::Object> parameters,
    CompletionHandler<void(WebExtensionDebuggerSessionHaiku::Answer&&)>&& completion, const String& worker = { })
{
    bool awaitPromise = parameters->getBoolean("awaitPromise"_s).value_or(false);
    bool returnByValue = parameters->getBoolean("returnByValue"_s).value_or(false);
    Ref evaluate = JSON::Object::create();
    evaluate->setString("expression"_s, expression);
    evaluate->setString("objectGroup"_s, parameters->getString("objectGroup"_s).isEmpty() ? "summit-debugger"_s : parameters->getString("objectGroup"_s));
    evaluate->setBoolean("includeCommandLineAPI"_s, parameters->getBoolean("includeCommandLineAPI"_s).value_or(false));
    evaluate->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, parameters->getBoolean("silent"_s).value_or(false));
    evaluate->setBoolean("returnByValue"_s, returnByValue && !awaitPromise);
    evaluate->setBoolean("generatePreview"_s, parameters->getBoolean("generatePreview"_s).value_or(false));
    evaluate->setBoolean("emulateUserGesture"_s, parameters->getBoolean("userGesture"_s).value_or(false));
    if (auto contextId = parameters->getInteger("contextId"_s))
        evaluate->setInteger("contextId"_s, *contextId);
    session->command("Runtime.evaluate"_s, WTF::move(evaluate), [session, parameters, awaitPromise, returnByValue, worker, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
        if (!answer || !awaitPromise || answer.value()->getBoolean("wasThrown"_s).value_or(false)) {
            completion(WTF::move(answer));
            return;
        }
        RefPtr result = answer.value()->getObject("result"_s);
        auto objectId = result ? result->getString("objectId"_s) : String();
        if (objectId.isEmpty()) {
            completion(WTF::move(answer));
            return;
        }
        Ref call = JSON::Object::create();
        call->setString("objectId"_s, objectId);
        call->setString("functionDeclaration"_s, "function() { return this; }"_s);
        call->setBoolean("returnByValue"_s, returnByValue);
        call->setBoolean("awaitPromise"_s, true);
        call->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, parameters->getBoolean("silent"_s).value_or(false));
        session->command("Runtime.callFunctionOn"_s, WTF::move(call), WTF::move(completion), worker);
    }, worker);
}

static void runtimeEvaluateHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, Ref<JSON::Object> parameters, DebuggerCompletionHaiku&& completion)
{
    auto expression = parameters->getString("expression"_s);
    if (expression.isNull()) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    bool replMode = parameters->getBoolean("replMode"_s).value_or(false);
    bool returnByValue = parameters->getBoolean("returnByValue"_s).value_or(false);
    auto finish = [session, returnByValue](DebuggerCompletionHaiku&& completion, WebExtensionDebuggerSessionHaiku::Answer&& answer) {
        if (returnByValue) {
            Ref release = JSON::Object::create();
            release->setString("objectGroup"_s, "summit-debugger"_s);
            session->command("Runtime.releaseObjectGroup"_s, WTF::move(release), [](WebExtensionDebuggerSessionHaiku::Answer&&) { });
        }
        if (!answer) {
            completion(makeUnexpected(answer.error()->toJSONString()));
            return;
        }
        completion(evaluationResultHaiku(WTF::move(answer.value()))->toJSONString());
    };
    evaluateHaiku(session, expression, parameters, [session, parameters, expression, replMode, finish, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
        // REPL mode: top-level await, or a return, is a syntax error in a
        // script; run the code as an async function instead.
        if (!replMode || !answer || !isSyntaxErrorHaiku(answer.value()) || (!expression.contains("await"_s) && !expression.contains("return"_s))) {
            finish(WTF::move(completion), WTF::move(answer));
            return;
        }
        auto [returning, plain] = replAsyncBodiesHaiku(expression);
        Ref asyncParameters = JSON::Value::parseJSON(parameters->toJSONString())->asObject().releaseNonNull();
        asyncParameters->setBoolean("awaitPromise"_s, true);
        evaluateHaiku(session, returning, asyncParameters, [session, asyncParameters, plain, returning, finish, original = WTF::move(answer), completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& asyncAnswer) mutable {
            if (asyncAnswer && isSyntaxErrorHaiku(asyncAnswer.value()) && plain != returning) {
                // The return went somewhere it cannot be: run it as written.
                evaluateHaiku(session, plain, asyncParameters, [finish, original = WTF::move(original), completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& plainAnswer) mutable {
                    finish(WTF::move(completion), plainAnswer && isSyntaxErrorHaiku(plainAnswer.value()) ? WTF::move(original) : WTF::move(plainAnswer));
                });
                return;
            }
            finish(WTF::move(completion), asyncAnswer && isSyntaxErrorHaiku(asyncAnswer.value()) ? WTF::move(original) : WTF::move(asyncAnswer));
        });
    });
}

// WebKit's Page.getResourceTree without the resources: CDP's frame tree.
static Ref<JSON::Object> frameTreeHaiku(JSON::Object& tree)
{
    Ref result = JSON::Object::create();
    if (RefPtr frame = tree.getObject("frame"_s)) {
        if (frame->getString("domainAndRegistry"_s).isNull())
            frame->setString("domainAndRegistry"_s, emptyString());
        result->setObject("frame"_s, frame.releaseNonNull());
    }
    if (RefPtr children = tree.getArray("childFrames"_s)) {
        Ref childFrames = JSON::Array::create();
        for (Ref child : *children) {
            if (RefPtr childObject = child->asObject())
                childFrames->pushObject(frameTreeHaiku(*childObject));
        }
        if (childFrames->length())
            result->setArray("childFrames"_s, WTF::move(childFrames));
    }
    return result;
}

// Haiku's modifier keys for CDP's (Alt 1, Ctrl 2, Meta 4, Shift 8), as
// WebKit's Haiku events map them (Command is the web's Control).
#if PLATFORM(HAIKU)
static int32 nativeModifiersHaiku(int modifiers)
{
    int32 native = 0;
    if (modifiers & 1)
        native |= B_CONTROL_KEY | B_LEFT_CONTROL_KEY;
    if (modifiers & 2)
        native |= B_COMMAND_KEY | B_LEFT_COMMAND_KEY;
    if (modifiers & 4)
        native |= B_OPTION_KEY | B_LEFT_OPTION_KEY;
    if (modifiers & 8)
        native |= B_SHIFT_KEY | B_LEFT_SHIFT_KEY;
    return native;
}
#endif

static OptionSet<WebEventModifier> webModifiersHaiku(int modifiers)
{
    OptionSet<WebEventModifier> result;
    if (modifiers & 1)
        result.add(WebEventModifier::AltKey);
    if (modifiers & 2)
        result.add(WebEventModifier::ControlKey);
    if (modifiers & 4)
        result.add(WebEventModifier::MetaKey);
    if (modifiers & 8)
        result.add(WebEventModifier::ShiftKey);
    return result;
}

#if PLATFORM(HAIKU)
static uint32_t buttonMaskHaiku(const String& button)
{
    if (button == "left"_s)
        return B_PRIMARY_MOUSE_BUTTON;
    if (button == "right"_s)
        return B_SECONDARY_MOUSE_BUTTON;
    if (button == "middle"_s)
        return B_TERTIARY_MOUSE_BUTTON;
    if (button == "back"_s)
        return 8;
    if (button == "forward"_s)
        return 16;
    return 0;
}
#endif

#if ENABLE(WPE_PLATFORM) && !PLATFORM(HAIKU)
// CDP's buttons: left 1, right 2, middle 4, back 8, forward 16.
static uint32_t cdpButtonMaskHaiku(const String& button)
{
    if (button == "left"_s)
        return 1;
    if (button == "right"_s)
        return 2;
    if (button == "middle"_s)
        return 4;
    if (button == "back"_s)
        return 8;
    if (button == "forward"_s)
        return 16;
    return 0;
}

// CDP's modifiers (Alt 1, Control 2, Meta 4, Shift 8) and held buttons, as WPE's.
static WPEModifiers wpeModifiersHaiku(int modifiers, uint32_t buttons)
{
    unsigned result = 0;
    if (modifiers & 1)
        result |= WPE_MODIFIER_KEYBOARD_ALT;
    if (modifiers & 2)
        result |= WPE_MODIFIER_KEYBOARD_CONTROL;
    if (modifiers & 4)
        result |= WPE_MODIFIER_KEYBOARD_META;
    if (modifiers & 8)
        result |= WPE_MODIFIER_KEYBOARD_SHIFT;
    if (buttons & 1)
        result |= WPE_MODIFIER_POINTER_BUTTON1;
    if (buttons & 2)
        result |= WPE_MODIFIER_POINTER_BUTTON3;
    if (buttons & 4)
        result |= WPE_MODIFIER_POINTER_BUTTON2;
    if (buttons & 8)
        result |= WPE_MODIFIER_POINTER_BUTTON4;
    if (buttons & 16)
        result |= WPE_MODIFIER_POINTER_BUTTON5;
    return static_cast<WPEModifiers>(result);
}

// WPE numbers buttons as X11 does: back and forward are 8 and 9.
static unsigned wpeButtonHaiku(const String& button)
{
    if (button == "left"_s)
        return WPE_BUTTON_PRIMARY;
    if (button == "middle"_s)
        return WPE_BUTTON_MIDDLE;
    if (button == "right"_s)
        return WPE_BUTTON_SECONDARY;
    if (button == "back"_s)
        return 8;
    if (button == "forward"_s)
        return 9;
    return 0;
}

// The keyval of a key CDP names (KeyboardEvent.key): a named key, or the
// character it types.
static uint32_t wpeKeyValHaiku(const String& key)
{
    static constexpr std::pair<ASCIILiteral, uint32_t> named[] = {
        { "Backspace"_s, WPE_KEY_BackSpace }, { "Tab"_s, WPE_KEY_Tab }, { "Enter"_s, WPE_KEY_Return }, { "Shift"_s, WPE_KEY_Shift_L },
        { "Control"_s, WPE_KEY_Control_L }, { "Alt"_s, WPE_KEY_Alt_L }, { "Pause"_s, WPE_KEY_Pause }, { "CapsLock"_s, WPE_KEY_Caps_Lock },
        { "Escape"_s, WPE_KEY_Escape }, { "PageUp"_s, WPE_KEY_Page_Up }, { "PageDown"_s, WPE_KEY_Page_Down }, { "End"_s, WPE_KEY_End },
        { "Home"_s, WPE_KEY_Home }, { "ArrowLeft"_s, WPE_KEY_Left }, { "ArrowUp"_s, WPE_KEY_Up }, { "ArrowRight"_s, WPE_KEY_Right },
        { "ArrowDown"_s, WPE_KEY_Down }, { "Insert"_s, WPE_KEY_Insert }, { "Delete"_s, WPE_KEY_Delete }, { "Meta"_s, WPE_KEY_Meta_L },
        { "ContextMenu"_s, WPE_KEY_Menu },
    };
    for (auto& [name, value] : named) {
        if (key == name)
            return value;
    }
    if (key.length() >= 2 && key[0] == 'F' && isASCIIDigit(key[1])) {
        if (auto number = parseInteger<int>(StringView { key }.substring(1)); number && *number >= 1 && *number <= 24)
            return WPE_KEY_F1 + *number - 1;
    }
    // One character (a code point, perhaps two UTF-16 units).
    if (key.isEmpty())
        return 0;
    auto codePoints = StringView { key }.codePoints();
    auto iterator = codePoints.begin();
    char32_t character = *iterator;
    if (++iterator != codePoints.end())
        return 0;
    return wpe_unicode_to_keyval(character);
}
#endif

// A wheel notch's pixels, as NativeWebWheelEvent scales them.
static float wheelPixelsPerNotchHaiku()
{
    if (const char* value = std::getenv("SUMMIT_WHEEL_PIXELS_PER_NOTCH")) {
        float requested = std::strtof(value, nullptr);
        if (requested >= 10 && requested <= 400)
            return requested;
    }
    return 2.5f * WebCore::Scrollbar::pixelsPerLineStep();
}

// CDP answers input commands once the page has handled the events.
static void whenInputHandledHaiku(Ref<WebPageProxy> page, DebuggerCompletionHaiku&& completion, unsigned attempt = 0)
{
    if ((!page->isProcessingMouseEvents() && !page->isProcessingKeyboardEvents() && !page->isProcessingWheelEvents()) || page->isClosed() || attempt > 500) {
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    RunLoop::mainSingleton().dispatchAfter(4_ms, [page = WTF::move(page), completion = WTF::move(completion), attempt]() mutable {
        whenInputHandledHaiku(WTF::move(page), WTF::move(completion), attempt + 1);
    });
}

static void dispatchMouseEventHaiku(WebExtensionDebuggerSessionHaiku& session, WebPageProxy& page, JSON::Object& parameters, DebuggerCompletionHaiku&& completion)
{
#if ENABLE(WPE_PLATFORM) && !PLATFORM(HAIKU)
    // WPE (Android): the events a mouse gives the page's view, as WebDriver
    // makes them (WebAutomationSessionWPE.cpp).
    auto* view = page.wpeView();
    auto type = parameters.getString("type"_s);
    auto x = parameters.getDouble("x"_s);
    auto y = parameters.getDouble("y"_s);
    if (!view) {
        completion(makeUnexpected(protocolErrorHaiku("The page has no view"_s, -32000)));
        return;
    }
    if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    double zoom = page.pageZoomFactor() > 0 ? page.pageZoomFactor() : 1;
    double viewX = *x * zoom;
    double viewY = *y * zoom;
    int modifiers = parameters.getInteger("modifiers"_s).value_or(0);
    GRefPtr<WPEEvent> event;
    if (type == "mouseWheel"_s) {
        // Notches, as WPE's wheel events come: it scrolls a line step for each.
        auto notches = [](double pixels, int viewSize) {
            return pixels ? -pixels / WebCore::Scrollbar::pixelsPerLineStep(viewSize) : 0.;
        };
        event = adoptGRef(wpe_event_scroll_new(view, WPE_INPUT_SOURCE_MOUSE, 0, wpeModifiersHaiku(modifiers, session.buttons),
            notches(parameters.getDouble("deltaX"_s).value_or(0), wpe_view_get_width(view)), notches(parameters.getDouble("deltaY"_s).value_or(0), wpe_view_get_height(view)),
            false, false, viewX, viewY));
        wpe_view_event(view, event.get());
        whenInputHandledHaiku(Ref { page }, WTF::move(completion));
        return;
    }
    uint32_t previous = session.buttons;
    auto buttonName = parameters.getString("button"_s);
    uint32_t button = cdpButtonMaskHaiku(buttonName);
    std::optional<int> given = parameters.getInteger("buttons"_s);
    uint32_t buttons;
    unsigned clicks = std::max(1, parameters.getInteger("clickCount"_s).value_or(1));
    if (type == "mousePressed"_s || type == "mouseReleased"_s) {
        bool pressed = type == "mousePressed"_s;
        buttons = pressed ? (given ? static_cast<uint32_t>(*given) : previous) | button : (given ? static_cast<uint32_t>(*given) : previous) & ~button;
        buttons &= 31;
        unsigned wpeButton = wpeButtonHaiku(buttonName);
        if (!wpeButton) {
            completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
            return;
        }
        event = adoptGRef(wpe_event_pointer_button_new(pressed ? WPE_EVENT_POINTER_DOWN : WPE_EVENT_POINTER_UP, view, WPE_INPUT_SOURCE_MOUSE, 0,
            wpeModifiersHaiku(modifiers, buttons), wpeButton, viewX, viewY, pressed ? clicks : 0));
    } else if (type == "mouseMoved"_s) {
        buttons = (given ? static_cast<uint32_t>(*given) : previous) & 31;
        event = adoptGRef(wpe_event_pointer_move_new(WPE_EVENT_POINTER_MOVE, view, WPE_INPUT_SOURCE_MOUSE, 0, wpeModifiersHaiku(modifiers, buttons), viewX, viewY, 0, 0));
    } else {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    session.buttons = buttons;
    wpe_view_event(view, event.get());
    whenInputHandledHaiku(Ref { page }, WTF::move(completion));
#elif !PLATFORM(HAIKU)
    UNUSED_PARAM(session);
    UNUSED_PARAM(page);
    UNUSED_PARAM(parameters);
    completion(makeUnexpected(protocolErrorHaiku("Input.dispatchMouseEvent is not supported here"_s, -32000)));
#else
    auto type = parameters.getString("type"_s);
    auto x = parameters.getDouble("x"_s);
    auto y = parameters.getDouble("y"_s);
    if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    // CSS pixels of the viewport; the view's coordinates are zoomed.
    double zoom = page.pageZoomFactor() > 0 ? page.pageZoomFactor() : 1;
    BPoint where(static_cast<float>(*x * zoom), static_cast<float>(*y * zoom));
    int modifiers = parameters.getInteger("modifiers"_s).value_or(0);
    BMessage native;
    native.AddInt64("when", system_time());
    native.AddInt32("modifiers", nativeModifiersHaiku(modifiers));
    if (type == "mouseWheel"_s) {
        float pixels = wheelPixelsPerNotchHaiku();
        native.what = B_MOUSE_WHEEL_CHANGED;
        native.AddFloat("be:wheel_delta_x", static_cast<float>(parameters.getDouble("deltaX"_s).value_or(0) / pixels));
        native.AddFloat("be:wheel_delta_y", static_cast<float>(parameters.getDouble("deltaY"_s).value_or(0) / pixels));
        if (auto wheel = NativeWebWheelEvent::create(native, where, where))
            page.handleNativeWheelEvent(wheel.releaseNonNull());
        whenInputHandledHaiku(Ref { page }, WTF::move(completion));
        return;
    }
    uint32_t previous = session.buttons;
    uint32_t button = buttonMaskHaiku(parameters.getString("button"_s));
    std::optional<int> given = parameters.getInteger("buttons"_s);
    uint32_t buttons;
    if (type == "mousePressed"_s) {
        native.what = B_MOUSE_DOWN;
        buttons = (given ? static_cast<uint32_t>(*given) : previous) | button;
        native.AddInt32("clicks", std::max(1, parameters.getInteger("clickCount"_s).value_or(1)));
    } else if (type == "mouseReleased"_s) {
        native.what = B_MOUSE_UP;
        buttons = (given ? static_cast<uint32_t>(*given) : previous) & ~button;
        native.AddInt32("clicks", std::max(1, parameters.getInteger("clickCount"_s).value_or(1)));
    } else if (type == "mouseMoved"_s) {
        native.what = B_MOUSE_MOVED;
        buttons = given ? static_cast<uint32_t>(*given) : previous;
    } else {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    buttons &= 31;
    native.AddInt32("buttons", static_cast<int32>(buttons));
    if (auto mouse = NativeWebMouseEvent::create(native, where, where, previous, BPoint(0, 0))) {
        session.buttons = buttons;
        page.handleMouseEvent(mouse.releaseNonNull());
    }
    whenInputHandledHaiku(Ref { page }, WTF::move(completion));
#endif
}

// The Windows key code CDP leaves out for a key it names.
static int windowsKeyCodeHaiku(const String& key, const String& code)
{
    static constexpr std::pair<ASCIILiteral, int> named[] = {
        { "Backspace"_s, 8 }, { "Tab"_s, 9 }, { "Enter"_s, 13 }, { "Shift"_s, 16 }, { "Control"_s, 17 }, { "Alt"_s, 18 },
        { "Pause"_s, 19 }, { "CapsLock"_s, 20 }, { "Escape"_s, 27 }, { " "_s, 32 }, { "PageUp"_s, 33 }, { "PageDown"_s, 34 },
        { "End"_s, 35 }, { "Home"_s, 36 }, { "ArrowLeft"_s, 37 }, { "ArrowUp"_s, 38 }, { "ArrowRight"_s, 39 }, { "ArrowDown"_s, 40 },
        { "Insert"_s, 45 }, { "Delete"_s, 46 }, { "Meta"_s, 91 }, { "ContextMenu"_s, 93 },
    };
    for (auto& [name, value] : named) {
        if (key == name)
            return value;
    }
    if (key.length() == 1 && isASCIIAlphanumeric(key[0]))
        return toASCIIUpper(key[0]);
    if (key.length() >= 2 && key[0] == 'F' && isASCIIDigit(key[1])) {
        if (auto number = parseInteger<int>(StringView { key }.substring(1)); number && *number >= 1 && *number <= 24)
            return 111 + *number;
    }
    if (code.startsWith("Key"_s) && code.length() == 4)
        return code[3];
    if (code.startsWith("Digit"_s) && code.length() == 6)
        return code[5];
    return 0;
}

static void dispatchKeyEventHaiku(WebPageProxy& page, JSON::Object& parameters, DebuggerCompletionHaiku&& completion)
{
    auto type = parameters.getString("type"_s);
    auto text = parameters.getString("text"_s);
    if (type == "char"_s) {
        // A character without its key: it is typed into the focused element.
        if (!text.isEmpty())
            page.executeEditCommand("InsertText"_s, text);
        whenInputHandledHaiku(Ref { page }, WTF::move(completion));
        return;
    }
    if (type != "keyDown"_s && type != "rawKeyDown"_s && type != "keyUp"_s) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    bool down = type != "keyUp"_s;
#if ENABLE(WPE_PLATFORM) && !PLATFORM(HAIKU)
    // WPE (Android): the key's events as a keyboard gives them to the view
    // (WebAutomationSessionWPE.cpp): its keyval, and the key code the
    // display's keymap has for it.
    auto* view = page.wpeView();
    if (!view) {
        completion(makeUnexpected(protocolErrorHaiku("The page has no view"_s, -32000)));
        return;
    }
    auto key = parameters.getString("key"_s);
    if (key.isEmpty())
        key = text;
    uint32_t keyVal = wpeKeyValHaiku(key);
    if (!keyVal) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    auto modifiers = static_cast<WPEModifiers>(wpeModifiersHaiku(parameters.getInteger("modifiers"_s).value_or(0), 0));
    unsigned keyCode = 0;
    GUniqueOutPtr<WPEKeymapEntry> entries;
    guint entriesCount = 0;
    if (auto* keymap = wpe_display_get_keymap(wpe_view_get_display(view)); keymap && wpe_keymap_get_entries_for_keyval(keymap, keyVal, &entries.outPtr(), &entriesCount) && entriesCount)
        keyCode = entries.get()[0].keycode;
    GRefPtr<WPEEvent> event = adoptGRef(wpe_event_keyboard_new(down ? WPE_EVENT_KEYBOARD_KEY_DOWN : WPE_EVENT_KEYBOARD_KEY_UP, view, WPE_INPUT_SOURCE_KEYBOARD, 0, modifiers, keyCode, keyVal));
    wpe_view_event(view, event.get());
#elif !PLATFORM(HAIKU)
    UNUSED_PARAM(down);
    completion(makeUnexpected(protocolErrorHaiku("Input.dispatchKeyEvent is not supported here"_s, -32000)));
    return;
#else
    WebKeyboardEventData keyboard;
    keyboard.key = parameters.getString("key"_s);
    keyboard.code = parameters.getString("code"_s);
    if (down && type == "keyDown"_s) {
        keyboard.text = text.isNull() ? emptyString() : text;
        keyboard.unmodifiedText = parameters.getString("unmodifiedText"_s).isNull() ? keyboard.text : parameters.getString("unmodifiedText"_s);
    } else {
        keyboard.text = emptyString();
        keyboard.unmodifiedText = emptyString();
    }
    if (keyboard.key.isEmpty())
        keyboard.key = keyboard.text.isEmpty() ? "Unidentified"_s : keyboard.text;
    keyboard.keyIdentifier = keyboard.key;
    keyboard.windowsVirtualKeyCode = parameters.getInteger("windowsVirtualKeyCode"_s).value_or(0);
    if (!keyboard.windowsVirtualKeyCode)
        keyboard.windowsVirtualKeyCode = windowsKeyCodeHaiku(keyboard.key, keyboard.code);
    keyboard.nativeVirtualKeyCode = parameters.getInteger("nativeVirtualKeyCode"_s).value_or(0);
    keyboard.isAutoRepeat = parameters.getBoolean("autoRepeat"_s).value_or(false);
    keyboard.isKeypad = parameters.getBoolean("isKeypad"_s).value_or(false) || parameters.getInteger("location"_s).value_or(0) == 3;
    WebEventData event { down ? WebEventType::KeyDown : WebEventType::KeyUp, webModifiersHaiku(parameters.getInteger("modifiers"_s).value_or(0)), MonotonicTime::now() };
    page.handleKeyboardEvent(NativeWebKeyboardEvent::createSynthesizedHaiku({ WTF::move(event), WTF::move(keyboard) }));
#endif
    // Editing commands the key stands for (selectAll, deleteWordBackward...).
    if (down) {
        if (RefPtr commands = parameters.getArray("commands"_s)) {
            for (Ref command : *commands) {
                auto name = command->asString();
                if (!name.isEmpty())
                    page.executeEditCommand(makeString(toASCIIUpper(name[0]), StringView { name }.substring(1)));
            }
        }
    }
    whenInputHandledHaiku(Ref { page }, WTF::move(completion));
}

// ---- Page.captureScreenshot ----

struct ScreenshotRequestHaiku {
    bool jpeg { false };
    int quality { 80 };
    std::optional<WebCore::FloatRect> clip; // device pixels of the picture
    float clipScale { 1 };
};

// Crops, scales and encodes BGRA pixels; base64 of the picture, or null. Any thread.
static String encodeScreenshotHaiku(const SkPixmap& source, const ScreenshotRequestHaiku& request)
{
    SkPixmap pixmap = source;
    if (request.clip) {
        SkIRect rect = SkIRect::MakeXYWH(static_cast<int>(std::floor(request.clip->x())), static_cast<int>(std::floor(request.clip->y())),
            static_cast<int>(std::ceil(request.clip->width())), static_cast<int>(std::ceil(request.clip->height())));
        if (!rect.intersect(SkIRect::MakeWH(source.width(), source.height())) || !source.extractSubset(&pixmap, rect))
            return { };
    }
    Vector<uint8_t> scaled;
    SkPixmap output = pixmap;
    if (request.clipScale > 0 && std::abs(request.clipScale - 1) > 0.001f) {
        int width = std::max(1, static_cast<int>(std::lround(pixmap.width() * request.clipScale)));
        int height = std::max(1, static_cast<int>(std::lround(pixmap.height() * request.clipScale)));
        if (width > 16384 || height > 16384)
            return { };
        scaled.grow(static_cast<size_t>(width) * height * 4);
        output = SkPixmap(pixmap.info().makeWH(width, height), scaled.mutableSpan().data(), static_cast<size_t>(width) * 4);
        if (!pixmap.scalePixels(output, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone)))
            return { };
    }
    SkDynamicMemoryWStream stream;
    bool encoded = false;
    if (request.jpeg) {
        SkJpegEncoder::Options options;
        options.fQuality = std::clamp(request.quality, 0, 100);
        encoded = SkJpegEncoder::Encode(&stream, output, options);
    } else
        encoded = SkPngEncoder::Encode(&stream, output, { });
    if (!encoded)
        return { };
    auto data = stream.detachAsData();
    return base64EncodeToString(std::span { static_cast<const uint8_t*>(data->data()), data->size() });
}

static void finishScreenshotHaiku(Vector<uint8_t>&& pixels, int width, int height, size_t rowBytes, ScreenshotRequestHaiku request, DebuggerCompletionHaiku&& completion)
{
    // Encoding megapixels would stall the browser's main thread.
    static NeverDestroyed<Ref<WorkQueue>> queue { WorkQueue::create("org.webkit.haiku.debuggerScreenshot"_s) };
    queue.get()->dispatch([pixels = WTF::move(pixels), width, height, rowBytes, request, completion = WTF::move(completion)]() mutable {
        SkPixmap pixmap(SkImageInfo::Make(width, height, kBGRA_8888_SkColorType, kPremul_SkAlphaType), pixels.span().data(), rowBytes);
        auto data = encodeScreenshotHaiku(pixmap, request);
        RunLoop::mainSingleton().dispatch([data = WTF::move(data).isolatedCopy(), completion = WTF::move(completion)]() mutable {
            if (data.isEmpty()) {
                completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
                return;
            }
            Ref result = JSON::Object::create();
            result->setString("data"_s, data);
            completion(result->toJSONString());
        });
    });
}

// ---- Commands WebKit has no equivalent of, made from script or from the browser ----

using DebuggerAnswerHaiku = WebExtensionDebuggerSessionHaiku::Answer;

static std::expected<Ref<JSON::Object>, String> answerObjectHaiku(DebuggerAnswerHaiku&& answer)
{
    if (!answer)
        return makeUnexpected(answer.error()->getString("message"_s));
    return WTF::move(answer.value());
}

// Evaluates an expression in the page's main world for its value (JSON).
static void evaluateValueHaiku(WebExtensionDebuggerSessionHaiku& session, const String& expression, CompletionHandler<void(std::expected<Ref<JSON::Value>, String>&&)>&& completion, const String& worker = { })
{
    Ref evaluate = JSON::Object::create();
    evaluate->setString("expression"_s, expression);
    evaluate->setString("objectGroup"_s, "summit-debugger"_s);
    evaluate->setBoolean("returnByValue"_s, true);
    evaluate->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, true);
    session.command("Runtime.evaluate"_s, WTF::move(evaluate), [completion = WTF::move(completion)](DebuggerAnswerHaiku&& answer) mutable {
        auto object = answerObjectHaiku(WTF::move(answer));
        if (!object) {
            completion(makeUnexpected(object.error()));
            return;
        }
        RefPtr result = object.value()->getObject("result"_s);
        if (object.value()->getBoolean("wasThrown"_s).value_or(false) || !result) {
            completion(makeUnexpected(result ? result->getString("description"_s) : "Evaluation failed"_s));
            return;
        }
        RefPtr value = result->getValue("value"_s);
        completion(value ? value.releaseNonNull() : JSON::Value::null());
    }, worker);
}

// The node a CDP command names ({nodeId}, {backendNodeId}, which is the same
// here, or {objectId}) as a remote object.
static void resolveNodeHaiku(WebExtensionDebuggerSessionHaiku& session, JSON::Object& parameters, CompletionHandler<void(std::expected<String, String>&&)>&& completion)
{
    auto objectId = parameters.getString("objectId"_s);
    if (!objectId.isEmpty()) {
        completion(objectId);
        return;
    }
    auto nodeId = parameters.getInteger("nodeId"_s);
    if (!nodeId)
        nodeId = parameters.getInteger("backendNodeId"_s);
    if (!nodeId) {
        completion(makeUnexpected("Either nodeId, backendNodeId or objectId must be specified"_s));
        return;
    }
    Ref resolve = JSON::Object::create();
    resolve->setInteger("nodeId"_s, *nodeId);
    resolve->setString("objectGroup"_s, "summit-debugger"_s);
    session.command("DOM.resolveNode"_s, WTF::move(resolve), [completion = WTF::move(completion)](DebuggerAnswerHaiku&& answer) mutable {
        auto object = answerObjectHaiku(WTF::move(answer));
        RefPtr remote = object ? object.value()->getObject("object"_s) : nullptr;
        auto objectId = remote ? remote->getString("objectId"_s) : String();
        if (objectId.isEmpty()) {
            completion(makeUnexpected(object ? "No node with given id found"_s : object.error()));
            return;
        }
        completion(objectId);
    });
}

// Calls a function with the node as this; its value by JSON.
static void callOnNodeHaiku(WebExtensionDebuggerSessionHaiku& session, JSON::Object& parameters, const String& function, Ref<JSON::Array>&& arguments,
    CompletionHandler<void(std::expected<Ref<JSON::Value>, String>&&)>&& completion)
{
    resolveNodeHaiku(session, parameters, [session = Ref { session }, function, arguments = WTF::move(arguments), completion = WTF::move(completion)](std::expected<String, String>&& objectId) mutable {
        if (!objectId) {
            completion(makeUnexpected(objectId.error()));
            return;
        }
        Ref call = JSON::Object::create();
        call->setString("objectId"_s, *objectId);
        call->setString("functionDeclaration"_s, function);
        call->setArray("arguments"_s, WTF::move(arguments));
        call->setBoolean("returnByValue"_s, true);
        call->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, true);
        session->command("Runtime.callFunctionOn"_s, WTF::move(call), [completion = WTF::move(completion)](DebuggerAnswerHaiku&& answer) mutable {
            auto object = answerObjectHaiku(WTF::move(answer));
            if (!object) {
                completion(makeUnexpected(object.error()));
                return;
            }
            RefPtr result = object.value()->getObject("result"_s);
            if (object.value()->getBoolean("wasThrown"_s).value_or(false) || !result) {
                completion(makeUnexpected(result ? result->getString("description"_s) : "Evaluation failed"_s));
                return;
            }
            RefPtr value = result->getValue("value"_s);
            completion(value ? value.releaseNonNull() : JSON::Value::null());
        });
    });
}

static void valueAnswerHaiku(DebuggerCompletionHaiku&& completion, std::expected<Ref<JSON::Value>, String>&& value)
{
    if (!value) {
        completion(makeUnexpected(protocolErrorHaiku(value.error())));
        return;
    }
    RefPtr object = value.value()->asObject();
    if (!object) {
        completion(makeUnexpected(protocolErrorHaiku("Could not compute the answer"_s)));
        return;
    }
    completion(object->toJSONString());
}

// The frame offsets of a node in a frame, for viewport coordinates of the top page.
static constexpr auto frameOffsetScriptHaiku = "const __frameOffset = (node) => { let x = 0, y = 0; let view = (node.ownerDocument || node).defaultView;"
    " try { while (view && view.frameElement) { const element = view.frameElement, rect = element.getBoundingClientRect(), style = view.parent.getComputedStyle(element);"
    " x += rect.left + (parseFloat(style.borderLeftWidth) || 0) + (parseFloat(style.paddingLeft) || 0);"
    " y += rect.top + (parseFloat(style.borderTopWidth) || 0) + (parseFloat(style.paddingTop) || 0); view = view.parent; } } catch (e) { } return [x, y]; };"_s;

static String boxModelFunctionHaiku()
{
    return makeString("function() { "_s, frameOffsetScriptHaiku,
        " const element = this.nodeType === 1 ? this : null; let rect; let style = null;"
        " if (element) { rect = element.getBoundingClientRect(); style = element.ownerDocument.defaultView.getComputedStyle(element); }"
        " else { const range = (this.ownerDocument || document).createRange(); range.selectNodeContents(this); rect = range.getBoundingClientRect(); }"
        " if (!rect || (element && element.getClientRects().length === 0)) return { error: 'Could not compute box model.' };"
        " const [ox, oy] = __frameOffset(this); const n = (v) => style ? (parseFloat(style[v]) || 0) : 0;"
        " const quad = (l, t, r, b) => [l + ox, t + oy, r + ox, t + oy, r + ox, b + oy, l + ox, b + oy];"
        " const l = rect.left, t = rect.top, r = rect.right, b = rect.bottom;"
        " const border = quad(l, t, r, b);"
        " const padding = quad(l + n('borderLeftWidth'), t + n('borderTopWidth'), r - n('borderRightWidth'), b - n('borderBottomWidth'));"
        " const content = quad(l + n('borderLeftWidth') + n('paddingLeft'), t + n('borderTopWidth') + n('paddingTop'), r - n('borderRightWidth') - n('paddingRight'), b - n('borderBottomWidth') - n('paddingBottom'));"
        " const margin = quad(l - n('marginLeft'), t - n('marginTop'), r + n('marginRight'), b + n('marginBottom'));"
        " return { model: { content, padding, border, margin, width: Math.round(rect.width), height: Math.round(rect.height) } }; }"_s);
}

static String contentQuadsFunctionHaiku()
{
    return makeString("function() { "_s, frameOffsetScriptHaiku,
        " let rects; if (this.nodeType === 1) rects = this.getClientRects(); else { const range = (this.ownerDocument || document).createRange(); range.selectNodeContents(this); rects = range.getClientRects(); }"
        " const [ox, oy] = __frameOffset(this); const quads = [];"
        " for (const r of rects) { if (r.width <= 0 && r.height <= 0) continue; quads.push([r.left + ox, r.top + oy, r.right + ox, r.top + oy, r.right + ox, r.bottom + oy, r.left + ox, r.bottom + oy]); }"
        " return { quads }; }"_s);
}

static constexpr auto describeNodeFunctionHaiku = "function(depth) { const describe = (node, level) => { const result = { nodeType: node.nodeType, nodeName: node.nodeName,"
    " localName: node.localName || '', nodeValue: node.nodeType === 1 || node.nodeType === 9 ? '' : (node.nodeValue || ''), childNodeCount: node.childNodes.length };"
    " if (node.attributes) { result.attributes = []; for (const attribute of node.attributes) result.attributes.push(attribute.name, attribute.value); }"
    " if (node.nodeType === 9) { result.documentURL = node.URL; result.baseURL = node.baseURI; result.xmlVersion = ''; }"
    " if (node.nodeType === 1 && (node.localName === 'iframe' || node.localName === 'frame')) { try { if (node.contentDocument) result.contentDocument = describe(node.contentDocument, 0); } catch (e) { } }"
    " if (node.shadowRoot) { result.shadowRoots = [Object.assign(describe(node.shadowRoot, 0), { shadowRootType: node.shadowRoot.mode })]; }"
    " if (level !== 0) { result.children = []; for (const child of node.childNodes) result.children.push(describe(child, level < 0 ? level : level - 1)); }"
    " if (node.nodeType === 1 && (node.localName === 'input' || node.localName === 'textarea' || node.localName === 'select')) result.value = String(node.value);"
    " return result; }; return { node: describe(this, depth) }; }"_s;

static constexpr auto layoutMetricsScriptHaiku = "(() => { const root = document.documentElement, scroller = document.scrollingElement || root; const viewport = window.visualViewport;"
    " const width = Math.max(scroller ? scroller.scrollWidth : 0, root ? root.clientWidth : 0), height = Math.max(scroller ? scroller.scrollHeight : 0, root ? root.clientHeight : 0);"
    " const clientWidth = root ? root.clientWidth : innerWidth, clientHeight = root ? root.clientHeight : innerHeight;"
    " const layout = { pageX: Math.round(scrollX), pageY: Math.round(scrollY), clientWidth, clientHeight };"
    " const visual = { offsetX: viewport ? viewport.offsetLeft : 0, offsetY: viewport ? viewport.offsetTop : 0, pageX: viewport ? viewport.pageLeft : scrollX, pageY: viewport ? viewport.pageTop : scrollY,"
    " clientWidth: viewport ? viewport.width : clientWidth, clientHeight: viewport ? viewport.height : clientHeight, scale: viewport ? viewport.scale : 1, zoom: 1 };"
    " const content = { x: 0, y: 0, width, height }; const ratio = window.devicePixelRatio || 1;"
    " const scaled = (o) => Object.fromEntries(Object.entries(o).map(([k, v]) => [k, k === 'scale' || k === 'zoom' ? v : v * ratio]));"
    " return { layoutViewport: scaled(layout), visualViewport: scaled(visual), contentSize: scaled(content), cssLayoutViewport: layout, cssVisualViewport: visual, cssContentSize: content }; })()"_s;

static constexpr auto performanceMetricsScriptHaiku = "(() => { const timing = performance.timing || {}; const start = (timing.navigationStart || 0) / 1000;"
    " const at = (value) => value ? value / 1000 : 0; let frames = 1; const count = (w) => { try { for (let i = 0; i < w.frames.length; ++i) { frames++; count(w.frames[i]); } } catch (e) { } }; count(window);"
    " const metrics = { Timestamp: performance.now() / 1000, Documents: frames, Frames: frames, Nodes: document.getElementsByTagName('*').length,"
    " NavigationStart: start, DomContentLoaded: at(timing.domContentLoadedEventEnd), FirstMeaningfulPaint: 0,"
    " JSHeapUsedSize: performance.memory ? performance.memory.usedJSHeapSize : 0, JSHeapTotalSize: performance.memory ? performance.memory.totalJSHeapSize : 0 };"
    " return { metrics: Object.entries(metrics).map(([name, value]) => ({ name, value })) }; })()"_s;

// Accessibility.getFullAXTree: the tree as the page's markup gives it (roles
// from ARIA or the element, names from ARIA, labels, alt text or content).
// WebKit's accessibility tree is the platform's; its inspector reads one
// node's properties at a time.
static constexpr auto accessibilityTreeScriptHaiku = "(function(depthLimit) { const nodes = []; let next = 0; const limit = 20000;"
    " const implicit = (e) => { const tag = e.localName; switch (tag) {"
    " case 'a': case 'area': return e.hasAttribute('href') ? 'link' : 'generic'; case 'button': return 'button'; case 'textarea': return 'textbox';"
    " case 'select': return e.multiple || e.size > 1 ? 'listbox' : 'combobox'; case 'option': return 'option'; case 'img': return e.getAttribute('alt') === '' ? 'presentation' : 'image';"
    " case 'h1': case 'h2': case 'h3': case 'h4': case 'h5': case 'h6': return 'heading'; case 'nav': return 'navigation'; case 'main': return 'main';"
    " case 'header': return 'banner'; case 'footer': return 'contentinfo'; case 'aside': return 'complementary'; case 'ul': case 'ol': case 'menu': return 'list';"
    " case 'li': return 'listitem'; case 'table': return 'table'; case 'tr': return 'row'; case 'td': return 'cell'; case 'th': return 'columnheader';"
    " case 'form': return 'form'; case 'p': return 'paragraph'; case 'dialog': return 'dialog'; case 'article': return 'article'; case 'section': return 'region';"
    " case 'label': return 'LabelText'; case 'progress': return 'progressbar'; case 'meter': return 'meter'; case 'hr': return 'separator'; case 'fieldset': return 'group';"
    " case 'summary': return 'button'; case 'details': return 'group'; case 'iframe': return 'Iframe'; case 'video': return 'video'; case 'audio': return 'audio';"
    " case 'input': return ({ button: 'button', submit: 'button', reset: 'button', image: 'button', checkbox: 'checkbox', radio: 'radio', range: 'slider', search: 'searchbox',"
    " number: 'spinbutton', hidden: 'none' })[e.type] || 'textbox'; default: return 'generic'; } };"
    " const fromContent = new Set(['button', 'link', 'heading', 'listitem', 'option', 'cell', 'columnheader', 'tab', 'menuitem', 'checkbox', 'radio', 'LabelText', 'treeitem', 'switch']);"
    " const text = (e) => (e.innerText !== undefined ? e.innerText : e.textContent || '').replace(/\\s+/g, ' ').trim();"
    " const name = (e, role) => { const label = e.getAttribute('aria-label'); if (label) return label.trim();"
    " const by = e.getAttribute('aria-labelledby'); if (by) return by.split(/\\s+/).map((id) => { const t = e.ownerDocument.getElementById(id); return t ? text(t) : ''; }).join(' ').trim();"
    " if (e.localName === 'img' || (e.localName === 'input' && e.type === 'image')) return e.getAttribute('alt') || e.getAttribute('title') || '';"
    " if (e.labels && e.labels.length) return Array.from(e.labels).map(text).join(' ');"
    " if (e.localName === 'input' && ['button', 'submit', 'reset'].includes(e.type)) return e.value || '';"
    " if (fromContent.has(role)) return text(e).slice(0, 500); return e.getAttribute('title') || e.getAttribute('placeholder') || ''; };"
    " const hidden = (e) => { if (e.hidden || e.getAttribute('aria-hidden') === 'true') return true; const s = e.ownerDocument.defaultView.getComputedStyle(e); return s.display === 'none' || s.visibility === 'hidden'; };"
    " const add = (role, nameValue, parentId, ignored, properties) => { const node = { nodeId: String(++next), ignored, role: { type: 'role', value: role },"
    " name: { type: 'computedString', value: nameValue }, properties, childIds: [] }; if (parentId) { node.parentId = parentId; const parent = nodes[Number(parentId) - 1]; if (parent) parent.childIds.push(node.nodeId); } nodes.push(node); return node.nodeId; };"
    " const walk = (node, parentId, depth) => { if (nodes.length >= limit || (depthLimit >= 0 && depth > depthLimit)) return;"
    " if (node.nodeType === 3) { const value = node.nodeValue.replace(/\\s+/g, ' ').trim(); if (value) add('StaticText', value, parentId, false, []); return; }"
    " if (node.nodeType !== 1 || hidden(node)) return; const tag = node.localName; if (['script', 'style', 'noscript', 'template', 'head'].includes(tag)) return;"
    " const role = node.getAttribute('role') || implicit(node); const properties = [];"
    " if (node.tabIndex >= 0 || node.isContentEditable) properties.push({ name: 'focusable', value: { type: 'booleanOrUndefined', value: true } });"
    " if (node === node.ownerDocument.activeElement) properties.push({ name: 'focused', value: { type: 'booleanOrUndefined', value: true } });"
    " if (node.disabled) properties.push({ name: 'disabled', value: { type: 'boolean', value: true } });"
    " if ('checked' in node && (node.type === 'checkbox' || node.type === 'radio')) properties.push({ name: 'checked', value: { type: 'tristate', value: node.checked ? 'true' : 'false' } });"
    " if (role === 'heading') properties.push({ name: 'level', value: { type: 'integer', value: Number((tag.match(/^h(\\d)$/) || [0, node.getAttribute('aria-level') || 2])[1]) } });"
    " if (tag === 'a' && node.href) properties.push({ name: 'url', value: { type: 'string', value: node.href } });"
    " const ignored = role === 'generic' || role === 'presentation' || role === 'none';"
    " const id = add(role, ignored ? '' : name(node, role), parentId, ignored, properties); if (role === 'textbox' || role === 'searchbox' || role === 'combobox') nodes[Number(id) - 1].value = { type: 'string', value: String(node.value || '') };"
    " const children = node.shadowRoot ? node.shadowRoot.childNodes : node.childNodes; for (const child of children) walk(child, id, depth + 1);"
    " if (tag === 'iframe') { try { if (node.contentDocument && node.contentDocument.body) walk(node.contentDocument.body, id, depth + 1); } catch (e) { } } };"
    " const root = add('RootWebArea', document.title, null, false, [{ name: 'focusable', value: { type: 'booleanOrUndefined', value: true } }]);"
    " if (document.body) walk(document.body, root, 1); return { nodes }; })"_s;

// Page.addScriptToEvaluateOnNewDocument, Runtime.addBinding and the
// emulations done in script, as one bootstrap script (Page.setBootstrapScript):
// the Web Inspector runs it in every frame before the page's scripts.
String WebExtensionDebuggerSessionHaiku::emulationScript() const
{
    StringBuilder script;
    if (!bindings.isEmpty() || geolocation || touchPoints) {
        script.append("(() => { const debug = console.debug.bind(console), stringify = JSON.stringify;\n"_s);
        for (auto& name : bindings) {
            Ref nameValue = JSON::Value::create(name);
            script.append("try { const name = "_s, nameValue->toJSONString(), "; Object.defineProperty(window, name, { configurable: true, writable: true, value: (payload) => {"
                " if (typeof payload !== 'string') throw new TypeError('The binding takes a string'); debug("_s, JSON::Value::create(String { bindingPrefixHaiku })->toJSONString(),
                " + stringify([name, payload])); } }); } catch (e) { }\n"_s);
        }
        if (geolocation) {
            auto& position = *geolocation;
            bool available = std::isfinite(position[0]) && std::isfinite(position[1]);
            script.append("try { const available = "_s, available ? "true"_s : "false"_s, ", coords = { latitude: "_s, available ? String::number(position[0]) : "0"_s,
                ", longitude: "_s, available ? String::number(position[1]) : "0"_s, ", accuracy: "_s, String::number(std::isfinite(position[2]) ? position[2] : 0),
                ", altitude: null, altitudeAccuracy: null, heading: null, speed: null };"
                " const position = () => ({ coords: Object.assign({ toJSON() { return coords; } }, coords), timestamp: Date.now(), toJSON() { return { coords, timestamp: this.timestamp }; } });"
                " const failure = (error) => error && setTimeout(() => error({ code: 2, message: 'Position unavailable', PERMISSION_DENIED: 1, POSITION_UNAVAILABLE: 2, TIMEOUT: 3 }), 0);"
                " let watches = 0; const geolocation = navigator.geolocation;"
                " if (geolocation) { geolocation.getCurrentPosition = function(success, error) { if (available) setTimeout(() => success(position()), 0); else failure(error); };"
                " geolocation.watchPosition = function(success, error) { if (available) setTimeout(() => success(position()), 0); else failure(error); return ++watches; };"
                " geolocation.clearWatch = function() { }; } } catch (e) { }\n"_s);
        }
        if (touchPoints) {
            script.append("try { Object.defineProperty(Navigator.prototype, 'maxTouchPoints', { configurable: true, get: () => "_s, *touchPoints, " });"
                " if (!('ontouchstart' in window)) window.ontouchstart = null; } catch (e) { }\n"_s);
        }
        script.append("})();\n"_s);
    }
    return script.toString();
}

void WebExtensionDebuggerSessionHaiku::updateBootstrapScript()
{
    StringBuilder script;
    script.append(emulationScript());
    for (auto& [identifier, source] : newDocumentScripts)
        script.append("try {\n"_s, source, "\n} catch (e) { console.error(e); }\n"_s);
    if (script.isEmpty()) {
        clearSticky("bootstrap"_s);
        return;
    }
    Ref parameters = JSON::Object::create();
    parameters->setString("source"_s, script.toString());
    Ref reset = JSON::Object::create();
    reset->setString("source"_s, emptyString());
    setSticky("bootstrap"_s, "Page.setBootstrapScript"_s, WTF::move(parameters), "Page.setBootstrapScript"_s, WTF::move(reset));
}

// Settings of the page's agent need its Page domain on (other frontends may
// have it on already: then the answer is an error, which does not matter).
static void ensurePageAgentHaiku(WebExtensionDebuggerSessionHaiku& session)
{
    if (!session.hasSticky("page-agent"_s))
        session.setSticky("page-agent"_s, "Page.enable"_s, JSON::Object::create(), { }, JSON::Object::create());
}

// Cookies as CDP's Network.Cookie.
static Ref<JSON::Object> cdpCookieHaiku(const WebCore::Cookie& cookie)
{
    Ref object = JSON::Object::create();
    object->setString("name"_s, cookie.name);
    object->setString("value"_s, cookie.value);
    object->setString("domain"_s, cookie.domain);
    object->setString("path"_s, cookie.path);
    object->setDouble("expires"_s, cookie.session || !cookie.expires ? -1 : *cookie.expires / 1000);
    object->setInteger("size"_s, cookie.name.length() + cookie.value.length());
    object->setBoolean("httpOnly"_s, cookie.httpOnly);
    object->setBoolean("secure"_s, cookie.secure);
    object->setBoolean("session"_s, cookie.session);
    switch (cookie.sameSite) {
    case WebCore::Cookie::SameSitePolicy::Strict:
        object->setString("sameSite"_s, "Strict"_s);
        break;
    case WebCore::Cookie::SameSitePolicy::Lax:
        object->setString("sameSite"_s, "Lax"_s);
        break;
    default:
        object->setString("sameSite"_s, "None"_s);
        break;
    }
    object->setString("priority"_s, "Medium"_s);
    object->setBoolean("sameParty"_s, false);
    object->setString("sourceScheme"_s, cookie.secure ? "Secure"_s : "NonSecure"_s);
    object->setInteger("sourcePort"_s, cookie.secure ? 443 : 80);
    if (!cookie.partitionKey.isEmpty()) {
        Ref partition = JSON::Object::create();
        partition->setString("topLevelSite"_s, cookie.partitionKey);
        partition->setBoolean("hasCrossSiteAncestor"_s, false);
        object->setObject("partitionKey"_s, WTF::move(partition));
    }
    return object;
}

// CDP's CookieParam as a cookie; empty when it names no domain.
static std::optional<WebCore::Cookie> cookieFromCDPHaiku(JSON::Object& parameters, const URL& pageURL, String& error)
{
    WebCore::Cookie cookie;
    cookie.name = parameters.getString("name"_s);
    cookie.value = parameters.getString("value"_s);
    if (cookie.name.isNull() || cookie.value.isNull()) {
        error = "Invalid parameters: name and value are required"_s;
        return std::nullopt;
    }
    URL url { parameters.getString("url"_s) };
    if (!url.isValid())
        url = pageURL;
    cookie.domain = parameters.getString("domain"_s);
    if (cookie.domain.isEmpty())
        cookie.domain = url.host().toString();
    if (cookie.domain.isEmpty()) {
        error = "Invalid cookie fields"_s;
        return std::nullopt;
    }
    cookie.path = parameters.getString("path"_s);
    if (cookie.path.isEmpty())
        cookie.path = parameters.getString("url"_s).isEmpty() ? "/"_s : url.path().toString();
    if (cookie.path.isEmpty())
        cookie.path = "/"_s;
    cookie.secure = parameters.getBoolean("secure"_s).value_or(url.protocolIs("https"_s));
    cookie.httpOnly = parameters.getBoolean("httpOnly"_s).value_or(false);
    auto sameSite = parameters.getString("sameSite"_s);
    cookie.sameSite = sameSite == "Strict"_s ? WebCore::Cookie::SameSitePolicy::Strict : sameSite == "Lax"_s ? WebCore::Cookie::SameSitePolicy::Lax : WebCore::Cookie::SameSitePolicy::None;
    if (auto expires = parameters.getDouble("expires"_s); expires && *expires > 0) {
        cookie.expires = *expires * 1000;
        cookie.session = false;
    } else
        cookie.session = true;
    cookie.created = WallTime::now().secondsSinceEpoch().milliseconds();
    return cookie;
}

static bool cookieMatchesURLHaiku(const WebCore::Cookie& cookie, const URL& url)
{
    auto host = url.host().toString();
    auto domain = cookie.domain.startsWith('.') ? cookie.domain.substring(1) : cookie.domain;
    if (host != domain && !host.endsWith(makeString('.', domain)))
        return false;
    auto path = url.path();
    if (!path.startsWith(cookie.path))
        return false;
    return !cookie.secure || url.protocolIs("https"_s) || url.protocolIs("wss"_s);
}

// Network.getCookies (the cookies the page's addresses get), getAllCookies
// (all of the profile's) and the others, on the page's cookie store.
static void cookieCommandHaiku(WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku&& completion)
{
    Ref cookieStore = page.websiteDataStore().cookieStore();
    URL pageURL { page.currentURL() };
    if (method == "Network.getCookies"_s || method == "Network.getAllCookies"_s || method == "Storage.getCookies"_s) {
        Vector<URL> urls;
        if (method == "Network.getCookies"_s) {
            if (RefPtr list = parameters.getArray("urls"_s)) {
                for (Ref value : *list) {
                    URL url { value->asString() };
                    if (url.isValid())
                        urls.append(WTF::move(url));
                }
            }
            if (urls.isEmpty() && pageURL.isValid())
                urls.append(pageURL);
        }
        cookieStore->cookies([urls = WTF::move(urls), all = method != "Network.getCookies"_s, completion = WTF::move(completion)](Vector<WebCore::Cookie>&& cookies) mutable {
            Ref list = JSON::Array::create();
            for (auto& cookie : cookies) {
                if (!all && !urls.containsIf([&](auto& url) { return cookieMatchesURLHaiku(cookie, url); }))
                    continue;
                list->pushObject(cdpCookieHaiku(cookie));
            }
            Ref result = JSON::Object::create();
            result->setArray("cookies"_s, WTF::move(list));
            completion(result->toJSONString());
        });
        return;
    }
    if (method == "Network.setCookie"_s) {
        String error;
        auto cookie = cookieFromCDPHaiku(parameters, pageURL, error);
        if (!cookie) {
            completion(makeUnexpected(protocolErrorHaiku(error, -32602)));
            return;
        }
        cookieStore->setCookieWithResult(*cookie, [completion = WTF::move(completion)](bool success, std::optional<WebCore::Cookie>&&) mutable {
            Ref result = JSON::Object::create();
            result->setBoolean("success"_s, success);
            completion(result->toJSONString());
        });
        return;
    }
    if (method == "Network.setCookies"_s || method == "Storage.setCookies"_s) {
        Vector<WebCore::Cookie> cookies;
        if (RefPtr list = parameters.getArray("cookies"_s)) {
            for (Ref value : *list) {
                RefPtr object = value->asObject();
                String error;
                auto cookie = object ? cookieFromCDPHaiku(*object, pageURL, error) : std::nullopt;
                if (!cookie) {
                    completion(makeUnexpected(protocolErrorHaiku(error.isEmpty() ? "Invalid cookie fields"_s : error, -32602)));
                    return;
                }
                cookies.append(WTF::move(*cookie));
            }
        }
        cookieStore->setCookies(WTF::move(cookies), [completion = WTF::move(completion)]() mutable {
            emptyAnswerHaiku(WTF::move(completion));
        });
        return;
    }
    if (method == "Network.deleteCookies"_s) {
        auto name = parameters.getString("name"_s);
        if (name.isNull()) {
            completion(makeUnexpected(protocolErrorHaiku("Invalid parameters: name is required"_s, -32602)));
            return;
        }
        URL url { parameters.getString("url"_s) };
        auto domain = parameters.getString("domain"_s);
        auto path = parameters.getString("path"_s);
        if (!url.isValid() && domain.isEmpty()) {
            completion(makeUnexpected(protocolErrorHaiku("At least one of the url and domain needs to be specified"_s, -32602)));
            return;
        }
        cookieStore->cookies([cookieStore, name, url, domain, path, completion = WTF::move(completion)](Vector<WebCore::Cookie>&& cookies) mutable {
            Vector<WebCore::Cookie> matching;
            for (auto& cookie : cookies) {
                if (cookie.name != name)
                    continue;
                if (url.isValid() && !cookieMatchesURLHaiku(cookie, url))
                    continue;
                if (!domain.isEmpty() && cookie.domain != domain && cookie.domain != makeString('.', domain))
                    continue;
                if (!path.isEmpty() && cookie.path != path)
                    continue;
                matching.append(cookie);
            }
            auto callbackAggregator = MainRunLoopCallbackAggregator::create([completion = WTF::move(completion)]() mutable {
                emptyAnswerHaiku(WTF::move(completion));
            });
            for (auto& cookie : matching)
                cookieStore->deleteCookie(cookie, [callbackAggregator] { });
        });
        return;
    }
    if (method == "Network.clearBrowserCookies"_s || method == "Storage.clearCookies"_s) {
        cookieStore->deleteAllCookies([completion = WTF::move(completion)]() mutable {
            emptyAnswerHaiku(WTF::move(completion));
        });
        return;
    }
    completion(makeUnexpected(protocolErrorHaiku(makeString("'"_s, method, "' wasn't found"_s), -32601)));
}

// ---- Profiler.* on WebKit's sampling profiler ----

// ScriptProfiler.trackingComplete's samples as CDP's Profile.
static Ref<JSON::Object> cdpProfileHaiku(JSON::Object& tracking, double startTime)
{
    struct Node {
        int id;
        int parent;
        String functionName;
        String url;
        String scriptId;
        int line;
        int column;
        int hits { 0 };
        Vector<int> children;
    };
    Vector<Node> nodes;
    nodes.append({ 1, 0, "(root)"_s, emptyString(), "0"_s, -1, -1 });
    HashMap<String, int> index;
    Ref samples = JSON::Array::create();
    Ref deltas = JSON::Array::create();
    RefPtr samplesObject = tracking.getObject("samples"_s);
    RefPtr traces = samplesObject ? samplesObject->getArray("stackTraces"_s) : nullptr;
    if (startTime <= 0 && traces && traces->length()) {
        if (RefPtr first = traces->get(0)->asObject())
            startTime = first->getDouble("timestamp"_s).value_or(0);
    }
    double last = startTime;
    double endTime = startTime;
    if (traces) {
        for (Ref traceValue : *traces) {
            RefPtr trace = traceValue->asObject();
            if (!trace)
                continue;
            double timestamp = trace->getDouble("timestamp"_s).value_or(last);
            RefPtr frames = trace->getArray("stackFrames"_s);
            int current = 1;
            if (frames) {
                // Innermost first: the path from the root starts at the end.
                for (size_t i = frames->length(); i-- > 0;) {
                    RefPtr frame = frames->get(i)->asObject();
                    if (!frame)
                        continue;
                    auto name = frame->getString("name"_s);
                    auto url = frame->getString("url"_s);
                    int line = std::max(0, frame->getInteger("line"_s).value_or(1) - 1);
                    int column = std::max(0, frame->getInteger("column"_s).value_or(1) - 1);
                    auto key = makeString(current, '|', name, '|', url, '|', line, '|', column);
                    auto found = index.find(key);
                    if (found != index.end()) {
                        current = found->value;
                        continue;
                    }
                    int id = nodes.size() + 1;
                    nodes.append({ id, current, name.isEmpty() ? "(anonymous)"_s : name, url.isNull() ? emptyString() : url,
                        String::number(frame->getInteger("sourceID"_s).value_or(0)), line, column });
                    nodes[current - 1].children.append(id);
                    index.add(key, id);
                    current = id;
                }
            }
            nodes[current - 1].hits++;
            samples->pushInteger(current);
            deltas->pushInteger(static_cast<int>(std::max(0.0, (timestamp - last) * 1000000)));
            last = timestamp;
            endTime = std::max(endTime, timestamp);
        }
    }
    Ref cdpNodes = JSON::Array::create();
    for (auto& node : nodes) {
        Ref callFrame = JSON::Object::create();
        callFrame->setString("functionName"_s, node.functionName);
        callFrame->setString("scriptId"_s, node.scriptId);
        callFrame->setString("url"_s, node.url);
        callFrame->setInteger("lineNumber"_s, node.line);
        callFrame->setInteger("columnNumber"_s, node.column);
        Ref object = JSON::Object::create();
        object->setInteger("id"_s, node.id);
        object->setObject("callFrame"_s, WTF::move(callFrame));
        object->setInteger("hitCount"_s, node.hits);
        Ref children = JSON::Array::create();
        for (auto child : node.children)
            children->pushInteger(child);
        object->setArray("children"_s, WTF::move(children));
        cdpNodes->pushObject(WTF::move(object));
    }
    Ref profile = JSON::Object::create();
    profile->setArray("nodes"_s, WTF::move(cdpNodes));
    profile->setDouble("startTime"_s, startTime * 1000000);
    profile->setDouble("endTime"_s, std::max(endTime, tracking.getDouble("timestamp"_s).value_or(endTime)) * 1000000);
    profile->setArray("samples"_s, WTF::move(samples));
    profile->setArray("timeDeltas"_s, WTF::move(deltas));
    Ref result = JSON::Object::create();
    result->setObject("profile"_s, WTF::move(profile));
    return result;
}

// ---- Page.printToPDF, Page.captureSnapshot ----

static void printToPDFHaiku(WebPageProxy& page, JSON::Object& parameters, DebuggerCompletionHaiku&& completion)
{
#if PLATFORM(HAIKU)
    RefPtr frame = page.mainFrame();
    if (!frame || !page.hasRunningProcess()) {
        completion(makeUnexpected(protocolErrorHaiku("Printing failed"_s)));
        return;
    }
    // CDP's sizes are inches; the web process lays pages out in CSS pixels.
    bool landscape = parameters.getBoolean("landscape"_s).value_or(false);
    double paperWidth = parameters.getDouble("paperWidth"_s).value_or(8.5);
    double paperHeight = parameters.getDouble("paperHeight"_s).value_or(11);
    if (landscape)
        std::swap(paperWidth, paperHeight);
    double scale = std::clamp(parameters.getDouble("scale"_s).value_or(1), 0.1, 2.0);
    auto margin = [&](ASCIILiteral key) { return std::max(0.0, parameters.getDouble(key).value_or(0.4)) * 96; };
    if (!(paperWidth > 0) || !(paperHeight > 0)) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid paper size"_s, -32602)));
        return;
    }
    PrintInfo info;
    info.pageSetupScaleFactor = scale;
    info.margin = WebCore::FloatBoxExtent(margin("marginTop"_s) / scale, margin("marginRight"_s) / scale, margin("marginBottom"_s) / scale, margin("marginLeft"_s) / scale);
    info.availablePaperWidth = std::max(36.0, paperWidth * 96 - margin("marginLeft"_s) - margin("marginRight"_s)) / scale;
    info.availablePaperHeight = std::max(36.0, paperHeight * 96 - margin("marginTop"_s) - margin("marginBottom"_s)) / scale;
    // pageRanges: the first range ("2-4", "3"); the rest are not printed.
    uint32_t first = 0;
    uint32_t count = 100000;
    auto ranges = parameters.getString("pageRanges"_s).trim(isASCIIWhitespace<char16_t>);
    if (!ranges.isEmpty()) {
        auto range = ranges.left(ranges.find(','));
        auto dash = range.find('-');
        auto from = parseInteger<uint32_t>(StringView { range }.left(dash == notFound ? range.length() : dash).trim(isASCIIWhitespace<char16_t>));
        auto to = dash == notFound ? from : parseInteger<uint32_t>(StringView { range }.substring(dash + 1).trim(isASCIIWhitespace<char16_t>));
        if (!from || !*from || (to && *to < *from)) {
            completion(makeUnexpected(protocolErrorHaiku("Page range syntax error"_s, -32000)));
            return;
        }
        first = *from - 1;
        count = to ? *to - *from + 1 : 100000;
    }
    bool backgrounds = parameters.getBoolean("printBackground"_s).value_or(false);
    Ref process = frame->process();
    process->sendWithAsyncReply(Messages::WebPage::DrawPagesForPrintingHaiku(frame->frameID(), info, first, count, 0, backgrounds),
        [completion = WTF::move(completion)](std::optional<WebCore::SharedMemory::Handle>&& handle, uint32_t pageCount, WebCore::IntSize) mutable {
            RefPtr memory = handle ? WebCore::SharedMemory::map(WTF::move(*handle), WebCore::SharedMemory::Protection::ReadOnly) : nullptr;
            if (!memory || !pageCount) {
                completion(makeUnexpected(protocolErrorHaiku(pageCount ? "Page range exceeds page count"_s : "Printing failed"_s)));
                return;
            }
            Ref result = JSON::Object::create();
            result->setString("data"_s, base64EncodeToString(memory->span()));
            completion(result->toJSONString());
        }, page.webPageIDInProcess(process));
#else
    UNUSED_PARAM(page);
    UNUSED_PARAM(parameters);
    completion(makeUnexpected(protocolErrorHaiku("Printing to PDF is not available here"_s)));
#endif
}

// ---- Input.dispatchTouchEvent ----
//
// The engine has no touch events on air/OS; a touch is the mouse's left button
// (pointer events of type mouse), as a page without touch support sees a tap.
static void dispatchMouseEventHaiku(WebExtensionDebuggerSessionHaiku&, WebPageProxy&, JSON::Object&, DebuggerCompletionHaiku&&);

static void dispatchTouchEventHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, JSON::Object& parameters, DebuggerCompletionHaiku&& completion)
{
    auto type = parameters.getString("type"_s);
    RefPtr points = parameters.getArray("touchPoints"_s);
    RefPtr point = points && points->length() ? points->get(0)->asObject() : nullptr;
    Ref mouse = JSON::Object::create();
    mouse->setInteger("modifiers"_s, parameters.getInteger("modifiers"_s).value_or(0));
    if (type == "touchStart"_s || type == "touchMove"_s) {
        if (!point) {
            completion(makeUnexpected(protocolErrorHaiku("Must send a TouchStart with at least one touch point."_s, -32602)));
            return;
        }
        mouse->setDouble("x"_s, point->getDouble("x"_s).value_or(0));
        mouse->setDouble("y"_s, point->getDouble("y"_s).value_or(0));
        mouse->setString("button"_s, "left"_s);
        if (type == "touchStart"_s) {
            session->touchPoint = std::pair { point->getDouble("x"_s).value_or(0), point->getDouble("y"_s).value_or(0) };
            mouse->setString("type"_s, "mouseMoved"_s);
            dispatchMouseEventHaiku(session, page, mouse, [session, page = Ref { page }, mouse, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&&) mutable {
                Ref pressed = JSON::Value::parseJSON(mouse->toJSONString())->asObject().releaseNonNull();
                pressed->setString("type"_s, "mousePressed"_s);
                pressed->setInteger("buttons"_s, 1);
                pressed->setInteger("clickCount"_s, 1);
                dispatchMouseEventHaiku(session, page, pressed, WTF::move(completion));
            });
            return;
        }
        session->touchPoint = std::pair { point->getDouble("x"_s).value_or(0), point->getDouble("y"_s).value_or(0) };
        mouse->setString("type"_s, "mouseMoved"_s);
        mouse->setInteger("buttons"_s, 1);
        dispatchMouseEventHaiku(session, page, mouse, WTF::move(completion));
        return;
    }
    if (type == "touchEnd"_s || type == "touchCancel"_s) {
        auto where = session->touchPoint.value_or(std::pair { 0.0, 0.0 });
        session->touchPoint = std::nullopt;
        mouse->setDouble("x"_s, where.first);
        mouse->setDouble("y"_s, where.second);
        mouse->setString("type"_s, "mouseReleased"_s);
        mouse->setString("button"_s, "left"_s);
        mouse->setInteger("buttons"_s, 0);
        mouse->setInteger("clickCount"_s, 1);
        dispatchMouseEventHaiku(session, page, mouse, WTF::move(completion));
        return;
    }
    completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
}

// The page painted by itself (Page.snapshotRect), in CSS pixels of the page
// or of the viewport, at `scale` picture pixels per CSS pixel (0: the page's own).
static void snapshotScreenshotHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebCore::FloatRect rect, bool pageCoordinates, double scale,
    ScreenshotRequestHaiku request, DebuggerCompletionHaiku&& completion)
{
    if (rect.width() < 1 || rect.height() < 1 || rect.width() > 16384 || rect.height() > 32768) {
        completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
        return;
    }
    Ref snapshot = JSON::Object::create();
    snapshot->setInteger("x"_s, static_cast<int>(std::floor(rect.x())));
    snapshot->setInteger("y"_s, static_cast<int>(std::floor(rect.y())));
    snapshot->setInteger("width"_s, static_cast<int>(std::ceil(rect.width())));
    snapshot->setInteger("height"_s, static_cast<int>(std::ceil(rect.height())));
    snapshot->setString("coordinateSystem"_s, pageCoordinates ? "Page"_s : "Viewport"_s);
    session->command("Page.snapshotRect"_s, WTF::move(snapshot), [cssWidth = std::ceil(rect.width()), scale, request, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
        auto dataURL = answer ? answer.value()->getString("dataURL"_s) : String();
        auto comma = dataURL.find(',');
        if (comma == notFound) {
            completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
            return;
        }
        auto png = base64Decode(StringView { dataURL }.substring(comma + 1));
        if (!png) {
            completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
            return;
        }
        auto codec = SkPngDecoder::Decode(SkData::MakeWithCopy(png->span().data(), png->size()), nullptr);
        if (!codec) {
            completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
            return;
        }
        // The page's picture is at the page's device scale.
        double pictureScale = codec->dimensions().width() / std::max(1.0, static_cast<double>(cssWidth));
        request.clip = std::nullopt;
        request.clipScale = scale > 0 ? static_cast<float>(scale / pictureScale) : 1;
        if (!request.jpeg && std::abs(request.clipScale - 1) <= 0.001f) {
            Ref result = JSON::Object::create();
            result->setString("data"_s, StringView { dataURL }.substring(comma + 1).toString());
            completion(result->toJSONString());
            return;
        }
        auto info = SkImageInfo::Make(codec->dimensions(), kBGRA_8888_SkColorType, kPremul_SkAlphaType);
        Vector<uint8_t> pixels(info.computeMinByteSize());
        if (codec->getPixels(info, pixels.mutableSpan().data(), info.minRowBytes()) != SkCodec::kSuccess) {
            completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
            return;
        }
        finishScreenshotHaiku(WTF::move(pixels), info.width(), info.height(), info.minRowBytes(), request, WTF::move(completion));
    });
}

// The frame the tab's view shows; clip in CSS pixels of the viewport.
static void visibleScreenshotHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, std::optional<WebCore::FloatRect> clip, double clipScale,
    ScreenshotRequestHaiku request, DebuggerCompletionHaiku&& completion)
{
    double zoom = page.pageZoomFactor() > 0 ? page.pageZoomFactor() : 1;
    // A tab on screen: the frame its view shows, as composited, in device
    // pixels (as Chrome's are). A hidden tab's frame is old: the page paints one.
#if PLATFORM(HAIKU)
    RefPtr client = page.pageClient();
    auto frame = client && page.isViewVisible() ? static_cast<WebView&>(*client).presentedFrameHaiku() : nullptr;
    if (frame && frame->image) {
        float scale = frame->scale > 0 ? frame->scale : 1;
        if (clip) {
            request.clip = WebCore::FloatRect(clip->x() * zoom * scale, clip->y() * zoom * scale, clip->width() * zoom * scale, clip->height() * zoom * scale);
            request.clipScale = clipScale / (zoom * scale);
        }
        auto bounds = frame->image->Bounds();
        int width = bounds.IntegerWidth() + 1;
        int height = bounds.IntegerHeight() + 1;
        size_t rowBytes = frame->image->BytesPerRow();
        // The frame's buffer goes back to the web process once a newer frame replaces it.
        Vector<uint8_t> pixels(rowBytes * height);
        std::memcpy(pixels.mutableSpan().data(), frame->image->Bits(), pixels.size());
        finishScreenshotHaiku(WTF::move(pixels), width, height, rowBytes, request, WTF::move(completion));
        return;
    }
#endif
    auto viewSize = page.viewSize();
    WebCore::FloatRect rect { 0, 0, static_cast<float>(std::max(1.0, viewSize.width() / zoom)), static_cast<float>(std::max(1.0, viewSize.height() / zoom)) };
    if (clip) {
        // The page's own picture of its viewport, at the page's device scale times clip.scale.
        snapshotScreenshotHaiku(session, *clip, false, page.deviceScaleFactor() * clipScale, request, WTF::move(completion));
        return;
    }
    snapshotScreenshotHaiku(session, rect, false, 0, request, WTF::move(completion));
}

static void captureScreenshotHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, JSON::Object& parameters, DebuggerCompletionHaiku&& completion)
{
    ScreenshotRequestHaiku request;
    auto format = parameters.getString("format"_s);
    request.jpeg = format == "jpeg"_s;
    if (!format.isNull() && format != "png"_s && format != "jpeg"_s && format != "webp"_s) {
        completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
        return;
    }
    request.quality = parameters.getInteger("quality"_s).value_or(80);
    RefPtr clipObject = parameters.getObject("clip"_s);
    bool beyondViewport = parameters.getBoolean("captureBeyondViewport"_s).value_or(false);
    auto metrics = session->deviceMetrics;
    if (!clipObject && !metrics) {
        visibleScreenshotHaiku(session, page, std::nullopt, 1, request, WTF::move(completion));
        return;
    }
    std::optional<WebCore::FloatRect> clip;
    double clipScale = 1;
    if (clipObject) {
        auto x = clipObject->getDouble("x"_s), y = clipObject->getDouble("y"_s), width = clipObject->getDouble("width"_s), height = clipObject->getDouble("height"_s);
        if (!x || !y || !width || !height || !(*width > 0) || !(*height > 0)) {
            completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
            return;
        }
        clip = WebCore::FloatRect(*x, *y, *width, *height);
        clipScale = clipObject->getDouble("scale"_s).value_or(1);
        if (!(clipScale > 0))
            clipScale = 1;
    }
    // CDP's clip is in CSS pixels of the document: where the viewport is decides how.
    evaluateValueHaiku(session, "[scrollX, scrollY, innerWidth, innerHeight, devicePixelRatio || 1]"_s,
        [session, page = Ref { page }, clip, clipScale, beyondViewport, metrics, request, completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            RefPtr array = value ? value.value()->asArray() : nullptr;
            if (!array || array->length() != 5) {
                completion(makeUnexpected(protocolErrorHaiku("Unable to capture screenshot"_s)));
                return;
            }
            auto number = [&](size_t i) { return array->get(i)->asDouble().value_or(0); };
            WebCore::FloatRect viewport(number(0), number(1), number(2), number(3));
            double ratio = metrics && metrics->scale > 0 ? metrics->scale : number(4);
            if (metrics) {
                // The emulated viewport: as wide and high as the override (0: the view's).
                float width = metrics->width > 0 ? metrics->width : viewport.width();
                float height = metrics->height > 0 ? metrics->height : viewport.height();
                if (!clip) {
                    // Taller than the view (a full-page capture): the page from its top, as
                    // Chrome's viewport that tall has nothing to scroll.
                    bool fromTop = height > viewport.height() + 1;
                    WebCore::FloatRect rect = fromTop ? WebCore::FloatRect(0, 0, width, height) : WebCore::FloatRect(viewport.x(), viewport.y(), width, height);
                    snapshotScreenshotHaiku(session, rect, true, ratio, request, WTF::move(completion));
                    return;
                }
                snapshotScreenshotHaiku(session, *clip, true, ratio * clipScale, request, WTF::move(completion));
                return;
            }
            if (!beyondViewport && viewport.contains(*clip)) {
                auto inViewport = *clip;
                inViewport.move(-viewport.x(), -viewport.y());
                visibleScreenshotHaiku(session, page, inViewport, clipScale, request, WTF::move(completion));
                return;
            }
            // Outside the viewport (or captureBeyondViewport): painted by the page.
            snapshotScreenshotHaiku(session, *clip, true, ratio * clipScale, request, WTF::move(completion));
        });
}

static void errorAnswerHaiku(DebuggerCompletionHaiku&& completion, const String& message, int code = -32000)
{
    completion(makeUnexpected(protocolErrorHaiku(message, code)));
}

// A command the Web Inspector does not have, for which WebKit has nothing to
// do it with: the extension hears so, rather than a success that did nothing.
static void notSupportedHaiku(DebuggerCompletionHaiku&& completion, const String& method, ASCIILiteral why)
{
    completion(makeUnexpected(protocolErrorHaiku(makeString(method, " is not supported in Summit: "_s, why), -32000)));
}

// A Web Inspector command answered as CDP's, with node identifiers that are
// also backend node identifiers.
static void forwardAnswerHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, const String& method, Ref<JSON::Object>&& parameters, DebuggerCompletionHaiku&& completion,
    Function<void(JSON::Object&)>&& adjust = nullptr, const String& worker = { })
{
    session->command(method, WTF::move(parameters), [completion = WTF::move(completion), adjust = WTF::move(adjust)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
        if (!answer) {
            completion(makeUnexpected(answer.error()->toJSONString()));
            return;
        }
        if (adjust)
            adjust(answer.value());
        completion(answer.value()->toJSONString());
    }, worker);
}

// CDP's node parameters with backendNodeId as nodeId.
static void nodeIdFromBackendHaiku(JSON::Object& parameters)
{
    if (!parameters.getInteger("nodeId"_s)) {
        if (auto backend = parameters.getInteger("backendNodeId"_s))
            parameters.setInteger("nodeId"_s, *backend);
    }
    parameters.remove("backendNodeId"_s);
}

// The commands of a worker's session (flat sessions): the worker's own agents
// (Runtime, Console, Debugger, Network, Heap), translated as the page's are.
static void workerCommandHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, const String& worker, const String& method, Ref<JSON::Object> parameters, DebuggerCompletionHaiku&& completion)
{
    if (method == "Runtime.enable"_s) {
        session->command("Console.enable"_s, JSON::Object::create(), [](WebExtensionDebuggerSessionHaiku::Answer&&) { }, worker);
        forwardAnswerHaiku(session, method, WTF::move(parameters), WTF::move(completion), nullptr, worker);
        return;
    }
    if (method == "Runtime.evaluate"_s) {
        evaluateHaiku(session, parameters->getString("expression"_s), parameters, [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            completion(evaluationResultHaiku(WTF::move(answer.value()))->toJSONString());
        }, worker);
        return;
    }
    if (method == "Runtime.runIfWaitingForDebugger"_s || method.endsWith(".disable"_s)) {
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    if (method == "Debugger.enable"_s) {
        forwardAnswerHaiku(session, method, WTF::move(parameters), WTF::move(completion), [](JSON::Object& result) { result.setString("debuggerId"_s, "summit-worker"_s); }, worker);
        return;
    }
    forwardAnswerHaiku(session, method, WTF::move(parameters), WTF::move(completion), nullptr, worker);
}

static Ref<JSON::Object> pageTargetInfoHaiku(WebExtensionDebuggerSessionHaiku& session, WebPageProxy& page)
{
    Ref info = JSON::Object::create();
    info->setString("targetId"_s, session.pageTargetId());
    info->setString("type"_s, session.targetId().isEmpty() ? "page"_s : "background_page"_s);
    info->setString("title"_s, page.pageLoadState().title());
    info->setString("url"_s, page.currentURL());
    info->setBoolean("attached"_s, true);
    info->setBoolean("canAccessOpener"_s, false);
    info->setString("browserContextId"_s, "default"_s);
    return info;
}

static bool targetCommandHaiku(WebExtensionContext& context, Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku& completion)
{
    auto workerInfo = [](const WebExtensionDebuggerSessionHaiku::Worker& worker) {
        Ref info = JSON::Object::create();
        info->setString("targetId"_s, worker.workerId);
        info->setString("type"_s, "worker"_s);
        info->setString("title"_s, worker.url);
        info->setString("url"_s, worker.url);
        info->setBoolean("attached"_s, !worker.sessionId.isEmpty());
        info->setBoolean("canAccessOpener"_s, false);
        return info;
    };
    if (method == "Target.setAutoAttach"_s) {
        bool on = parameters.getBoolean("autoAttach"_s).value_or(false);
        bool was = std::exchange(session->autoAttach, on);
        if (on && !was) {
            // Workers are the page's other targets (frames share its process).
            session->send("Worker.enable"_s);
            for (auto& worker : session->workers)
                session->announceWorker(worker);
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Target.setDiscoverTargets"_s) {
        session->discoverTargets = parameters.getBoolean("discover"_s).value_or(false);
        if (session->discoverTargets) {
            session->send("Worker.enable"_s);
            Ref event = JSON::Object::create();
            event->setObject("targetInfo"_s, pageTargetInfoHaiku(session, page));
            session->fireEvent("Target.targetCreated"_s, WTF::move(event));
            for (auto& worker : session->workers) {
                Ref workerEvent = JSON::Object::create();
                workerEvent->setObject("targetInfo"_s, workerInfo(worker));
                session->fireEvent("Target.targetCreated"_s, WTF::move(workerEvent));
            }
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Target.getTargets"_s) {
        Ref infos = JSON::Array::create();
        infos->pushObject(pageTargetInfoHaiku(session, page));
        for (auto& worker : session->workers)
            infos->pushObject(workerInfo(worker));
        Ref result = JSON::Object::create();
        result->setArray("targetInfos"_s, WTF::move(infos));
        completion(result->toJSONString());
        return true;
    }
    if (method == "Target.getTargetInfo"_s) {
        auto targetId = parameters.getString("targetId"_s);
        Ref result = JSON::Object::create();
        if (targetId.isEmpty() || targetId == session->pageTargetId()) {
            result->setObject("targetInfo"_s, pageTargetInfoHaiku(session, page));
            completion(result->toJSONString());
            return true;
        }
        for (auto& worker : session->workers) {
            if (worker.workerId == targetId) {
                result->setObject("targetInfo"_s, workerInfo(worker));
                completion(result->toJSONString());
                return true;
            }
        }
        errorAnswerHaiku(WTF::move(completion), "No target with given id found"_s);
        return true;
    }
    if (method == "Target.attachToTarget"_s) {
        auto targetId = parameters.getString("targetId"_s);
        Ref result = JSON::Object::create();
        if (targetId == session->pageTargetId()) {
            auto sessionId = session->newPageSession();
            session->pageSessions.add(sessionId);
            result->setString("sessionId"_s, sessionId);
            completion(result->toJSONString());
            return true;
        }
        for (auto& worker : session->workers) {
            if (worker.workerId == targetId) {
                bool announced = !worker.sessionId.isEmpty();
                if (!announced)
                    session->announceWorker(worker);
                result->setString("sessionId"_s, worker.sessionId);
                completion(result->toJSONString());
                return true;
            }
        }
        errorAnswerHaiku(WTF::move(completion), "No target with given id found"_s);
        return true;
    }
    if (method == "Target.detachFromTarget"_s) {
        auto sessionId = parameters.getString("sessionId"_s);
        if (session->pageSessions.remove(sessionId)) {
            emptyAnswerHaiku(WTF::move(completion));
            return true;
        }
        for (auto& worker : session->workers) {
            if (!sessionId.isEmpty() && worker.sessionId == sessionId) {
                worker.sessionId = { };
                Ref event = JSON::Object::create();
                event->setString("sessionId"_s, sessionId);
                event->setString("targetId"_s, worker.workerId);
                session->fireEvent("Target.detachedFromTarget"_s, WTF::move(event));
                emptyAnswerHaiku(WTF::move(completion));
                return true;
            }
        }
        errorAnswerHaiku(WTF::move(completion), "No session with given id"_s);
        return true;
    }
    if (method == "Target.activateTarget"_s || method == "Target.closeTarget"_s) {
        auto targetId = parameters.getString("targetId"_s);
        RefPtr tab = session->targetId().isEmpty() && targetId == session->pageTargetId() ? context.getTab(session->tab()) : nullptr;
        if (!tab) {
            errorAnswerHaiku(WTF::move(completion), "No target with given id found"_s);
            return true;
        }
        bool close = method == "Target.closeTarget"_s;
        auto done = [completion = WTF::move(completion), close](std::expected<void, WebExtensionError>&& result) mutable {
            if (!close) {
                emptyAnswerHaiku(WTF::move(completion));
                return;
            }
            Ref answer = JSON::Object::create();
            answer->setBoolean("success"_s, !!result);
            completion(answer->toJSONString());
        };
        if (close)
            tab->close(WTF::move(done));
        else
            tab->activate(WTF::move(done));
        return true;
    }
    if (method == "Target.createTarget"_s || method == "Target.createBrowserContext"_s || method == "Target.disposeBrowserContext"_s
        || method == "Target.exposeDevToolsProtocol"_s || method == "Target.setRemoteLocations"_s) {
        notSupportedHaiku(WTF::move(completion), method, "an extension's session is with one tab (tabs.create opens one)"_s);
        return true;
    }
    return false;
}

// Emulation.*: the page's agent (user agent, media, screen size, script),
// the view's layout size (device metrics) and the bootstrap script
// (geolocation, touch).
// An emulation set while a document is loaded applies to it at once, as in
// Chrome (turning one off takes effect from the next document).
static void applyEmulationNowHaiku(Ref<WebExtensionDebuggerSessionHaiku>& session, DebuggerCompletionHaiku&& completion)
{
    auto script = session->emulationScript();
    if (script.isEmpty()) {
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    evaluateValueHaiku(session, script, [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&&) mutable {
        emptyAnswerHaiku(WTF::move(completion));
    });
}

static bool emulationCommandHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku& completion)
{
    if (method == "Emulation.setUserAgentOverride"_s || method == "Network.setUserAgentOverride"_s) {
        auto userAgent = parameters.getString("userAgent"_s);
        if (userAgent.isEmpty())
            session->clearSticky("user-agent"_s);
        else {
            ensurePageAgentHaiku(session);
            Ref override = JSON::Object::create();
            override->setString("value"_s, userAgent);
            session->setSticky("user-agent"_s, "Page.overrideUserAgent"_s, WTF::move(override), "Page.overrideUserAgent"_s, JSON::Object::create());
        }
        // acceptLanguage: as an Accept-Language header on the page's requests.
        auto language = parameters.getString("acceptLanguage"_s);
        if (!language.isEmpty()) {
            Ref headers = JSON::Object::create();
            headers->setString("Accept-Language"_s, language);
            Ref extra = JSON::Object::create();
            extra->setObject("headers"_s, WTF::move(headers));
            Ref reset = JSON::Object::create();
            reset->setObject("headers"_s, JSON::Object::create());
            session->setSticky("accept-language"_s, "Network.setExtraHTTPHeaders"_s, WTF::move(extra), "Network.setExtraHTTPHeaders"_s, WTF::move(reset));
        } else
            session->clearSticky("accept-language"_s);
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setDeviceMetricsOverride"_s || method == "Emulation.setVisibleSize"_s) {
        auto width = parameters.getDouble("width"_s);
        auto height = parameters.getDouble("height"_s);
        if (!width || !height || *width < 0 || *height < 0 || *width > 10000000 || *height > 10000000) {
            errorAnswerHaiku(WTF::move(completion), "Width and height values must be positive, not greater than 10000000"_s, -32602);
            return true;
        }
        double scale = parameters.getDouble("deviceScaleFactor"_s).value_or(0);
        if (scale < 0) {
            errorAnswerHaiku(WTF::move(completion), "deviceScaleFactor must be non-negative"_s, -32602);
            return true;
        }
        WebExtensionDebuggerSessionHaiku::DeviceMetrics metrics { static_cast<int>(*width), static_cast<int>(*height), scale };
        if (!metrics.width && !metrics.height && !scale) {
            page.setUseFixedLayout(false);
            session->deviceMetrics = std::nullopt;
            session->clearSticky("screen-size"_s);
            emptyAnswerHaiku(WTF::move(completion));
            return true;
        }
        session->deviceMetrics = metrics;
        // The page is laid out at that size (media queries and layout see it);
        // the view keeps its own size, so the page shows at its top left.
        double zoom = page.pageZoomFactor() > 0 ? page.pageZoomFactor() : 1;
        auto viewSize = page.viewSize();
        int layoutWidth = metrics.width ? static_cast<int>(metrics.width * zoom) : viewSize.width();
        int layoutHeight = metrics.height ? static_cast<int>(metrics.height * zoom) : viewSize.height();
        page.setUseFixedLayout(true);
        page.setFixedLayoutSize({ std::max(1, layoutWidth), std::max(1, layoutHeight) });
        int screenWidth = parameters.getInteger("screenWidth"_s).value_or(metrics.width);
        int screenHeight = parameters.getInteger("screenHeight"_s).value_or(metrics.height);
        if (screenWidth > 0 && screenHeight > 0) {
            ensurePageAgentHaiku(session);
            Ref screen = JSON::Object::create();
            screen->setInteger("width"_s, screenWidth);
            screen->setInteger("height"_s, screenHeight);
            session->setSticky("screen-size"_s, "Page.setScreenSizeOverride"_s, WTF::move(screen), "Page.setScreenSizeOverride"_s, JSON::Object::create());
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Emulation.clearDeviceMetricsOverride"_s) {
        if (session->deviceMetrics)
            page.setUseFixedLayout(false);
        session->deviceMetrics = std::nullopt;
        session->clearSticky("screen-size"_s);
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setEmulatedMedia"_s) {
        ensurePageAgentHaiku(session);
        auto media = parameters.getString("media"_s);
        if (media.isEmpty())
            session->clearSticky("media"_s);
        else {
            Ref set = JSON::Object::create();
            set->setString("media"_s, media);
            Ref reset = JSON::Object::create();
            reset->setString("media"_s, emptyString());
            session->setSticky("media"_s, "Page.setEmulatedMedia"_s, WTF::move(set), "Page.setEmulatedMedia"_s, WTF::move(reset));
        }
        // The user preferences WebKit can override; other features are left.
        static constexpr std::array<std::pair<ASCIILiteral, ASCIILiteral>, 3> preferences { {
            { "prefers-color-scheme"_s, "PrefersColorScheme"_s }, { "prefers-reduced-motion"_s, "PrefersReducedMotion"_s }, { "prefers-contrast"_s, "PrefersContrast"_s } } };
        RefPtr features = parameters.getArray("features"_s);
        for (auto& [feature, name] : preferences) {
            String value;
            if (features) {
                for (Ref entryValue : *features) {
                    RefPtr entry = entryValue->asObject();
                    if (entry && entry->getString("name"_s) == feature)
                        value = entry->getString("value"_s);
                }
            }
            String webkitValue = value == "dark"_s ? "Dark"_s : value == "light"_s ? "Light"_s : value == "reduce"_s ? "Reduce"_s
                : value == "more"_s ? "More"_s : value == "no-preference"_s ? "NoPreference"_s : String();
            auto key = makeString("preference:"_s, feature);
            if (webkitValue.isEmpty()) {
                session->clearSticky(key);
                continue;
            }
            Ref set = JSON::Object::create();
            set->setString("name"_s, name);
            set->setString("value"_s, webkitValue);
            Ref reset = JSON::Object::create();
            reset->setString("name"_s, name);
            session->setSticky(key, "Page.overrideUserPreference"_s, WTF::move(set), "Page.overrideUserPreference"_s, WTF::move(reset));
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setScriptExecutionDisabled"_s) {
        ensurePageAgentHaiku(session);
        if (!parameters.getBoolean("value"_s).value_or(false))
            session->clearSticky("script"_s);
        else {
            Ref set = JSON::Object::create();
            set->setString("setting"_s, "ScriptEnabled"_s);
            set->setBoolean("value"_s, false);
            Ref reset = JSON::Object::create();
            reset->setString("setting"_s, "ScriptEnabled"_s);
            session->setSticky("script"_s, "Page.overrideSetting"_s, WTF::move(set), "Page.overrideSetting"_s, WTF::move(reset));
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setTouchEmulationEnabled"_s) {
        ensurePageAgentHaiku(session);
        if (parameters.getBoolean("enabled"_s).value_or(false))
            session->touchPoints = std::max(1, parameters.getInteger("maxTouchPoints"_s).value_or(1));
        else
            session->touchPoints = std::nullopt;
        session->updateBootstrapScript();
        applyEmulationNowHaiku(session, WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setGeolocationOverride"_s || method == "Emulation.clearGeolocationOverride"_s) {
        ensurePageAgentHaiku(session);
        if (method == "Emulation.clearGeolocationOverride"_s)
            session->geolocation = std::nullopt;
        else {
            double nan = std::numeric_limits<double>::quiet_NaN();
            session->geolocation = std::array<double, 3> { parameters.getDouble("latitude"_s).value_or(nan), parameters.getDouble("longitude"_s).value_or(nan),
                parameters.getDouble("accuracy"_s).value_or(0) };
        }
        session->updateBootstrapScript();
        applyEmulationNowHaiku(session, WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setEmitTouchEventsForMouse"_s) {
        if (parameters.getBoolean("enabled"_s).value_or(false))
            notSupportedHaiku(WTF::move(completion), method, "the engine has no touch events on this system"_s);
        else
            emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Emulation.setTimezoneOverride"_s || method == "Emulation.setLocaleOverride"_s || method == "Emulation.setCPUThrottlingRate"_s
        || method == "Emulation.setIdleOverride"_s || method == "Emulation.setAutoDarkModeOverride"_s || method == "Emulation.setPageScaleFactor"_s
        || method == "Emulation.setDefaultBackgroundColorOverride"_s || method == "Emulation.setHardwareConcurrencyOverride"_s
        || method == "Emulation.setVirtualTimePolicy"_s || method == "Emulation.setSensorOverrideEnabled"_s) {
        // Chrome treats an empty override as clearing it.
        if ((method == "Emulation.setTimezoneOverride"_s && parameters.getString("timezoneId"_s).isEmpty())
            || (method == "Emulation.setLocaleOverride"_s && parameters.getString("locale"_s).isEmpty())
            || (method == "Emulation.setCPUThrottlingRate"_s && parameters.getDouble("rate"_s).value_or(1) <= 1)
            || (method == "Emulation.setDefaultBackgroundColorOverride"_s && !parameters.getObject("color"_s))) {
            emptyAnswerHaiku(WTF::move(completion));
            return true;
        }
        notSupportedHaiku(WTF::move(completion), method, "WebKit's inspector has no such override"_s);
        return true;
    }
    if (method == "Emulation.canEmulate"_s) {
        Ref result = JSON::Object::create();
        result->setBoolean("result"_s, true);
        completion(result->toJSONString());
        return true;
    }
    return false;
}

// Network.* and Fetch.* that are not the Web Inspector's as they are.
static bool networkCommandHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku& completion)
{
    if (method == "Network.setCacheDisabled"_s) {
        if (!parameters.getBoolean("cacheDisabled"_s).value_or(false))
            session->clearSticky("cache"_s);
        else {
            Ref set = JSON::Object::create();
            set->setBoolean("disabled"_s, true);
            Ref reset = JSON::Object::create();
            reset->setBoolean("disabled"_s, false);
            session->setSticky("cache"_s, "Network.setResourceCachingDisabled"_s, WTF::move(set), "Network.setResourceCachingDisabled"_s, WTF::move(reset));
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Network.setExtraHTTPHeaders"_s) {
        RefPtr headers = parameters.getObject("headers"_s);
        if (!headers || !headers->size())
            session->clearSticky("headers"_s);
        else {
            Ref set = JSON::Object::create();
            set->setObject("headers"_s, headers.releaseNonNull());
            Ref reset = JSON::Object::create();
            reset->setObject("headers"_s, JSON::Object::create());
            session->setSticky("headers"_s, "Network.setExtraHTTPHeaders"_s, WTF::move(set), "Network.setExtraHTTPHeaders"_s, WTF::move(reset));
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Network.emulateNetworkConditions"_s || method == "Network.emulateNetworkConditionsByRule"_s) {
        bool offline = parameters.getBoolean("offline"_s).value_or(false);
        double latency = std::max(0.0, parameters.getDouble("latency"_s).value_or(0));
        double download = parameters.getDouble("downloadThroughput"_s).value_or(-1);
        if (session->offline != offline) {
            session->offline = offline;
            session->updateInterceptions();
        }
        if (latency <= 0 && download <= 0) {
            session->clearSticky("conditions"_s);
            emptyAnswerHaiku(WTF::move(completion));
            return true;
        }
        // Throttling (WebKit's is the network session's, for all its pages).
        Ref set = JSON::Object::create();
        set->setInteger("bandwidth"_s, download > 0 ? static_cast<int>(download) : 0);
        set->setInteger("latency"_s, static_cast<int>(latency));
        session->command("Network.setEmulatedConditions"_s, set.copyRef(), [session, set, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            Ref reset = JSON::Object::create();
            reset->setInteger("bandwidth"_s, 0);
            reset->setInteger("latency"_s, 0);
            session->setSticky("conditions"_s, "Network.setEmulatedConditions"_s, WTF::move(set), "Network.setEmulatedConditions"_s, WTF::move(reset));
            emptyAnswerHaiku(WTF::move(completion));
        });
        return true;
    }
    if (method == "Network.setBlockedURLs"_s) {
        session->blockedURLs.clear();
        if (RefPtr urls = parameters.getArray("urls"_s)) {
            for (Ref url : *urls) {
                if (!url->asString().isEmpty())
                    session->blockedURLs.append(url->asString());
            }
        }
        // Chrome 136's form: {urlPatterns: [{urlPattern, block}]} (URLPattern syntax, * as wildcard here).
        if (RefPtr patterns = parameters.getArray("urlPatterns"_s)) {
            for (Ref value : *patterns) {
                RefPtr pattern = value->asObject();
                if (pattern && pattern->getBoolean("block"_s).value_or(true) && !pattern->getString("urlPattern"_s).isEmpty())
                    session->blockedURLs.append(pattern->getString("urlPattern"_s));
            }
        }
        session->updateInterceptions();
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Network.getRequestPostData"_s) {
        auto found = session->requests.find(parameters.getString("requestId"_s));
        auto postData = found != session->requests.end() ? found->value.request->getString("postData"_s) : String();
        if (postData.isNull()) {
            errorAnswerHaiku(WTF::move(completion), "No post data available for the request"_s);
            return true;
        }
        Ref result = JSON::Object::create();
        result->setString("postData"_s, postData);
        completion(result->toJSONString());
        return true;
    }
    if (method == "Network.getCookies"_s || method == "Network.getAllCookies"_s || method == "Network.setCookie"_s || method == "Network.setCookies"_s
        || method == "Network.deleteCookies"_s || method == "Network.clearBrowserCookies"_s || method == "Storage.getCookies"_s
        || method == "Storage.setCookies"_s || method == "Storage.clearCookies"_s) {
        cookieCommandHaiku(page, method, parameters, WTF::move(completion));
        return true;
    }
    if (method == "Network.clearBrowserCache"_s) {
        // The profile's memory and disk caches, as Chrome clears its own.
        page.websiteDataStore().removeData({ WebsiteDataType::MemoryCache, WebsiteDataType::DiskCache }, -WallTime::infinity(), [completion = WTF::move(completion)]() mutable {
            emptyAnswerHaiku(WTF::move(completion));
        });
        return true;
    }
    if (method == "Network.canClearBrowserCache"_s || method == "Network.canClearBrowserCookies"_s || method == "Network.canEmulateNetworkConditions"_s) {
        Ref result = JSON::Object::create();
        result->setBoolean("result"_s, true);
        completion(result->toJSONString());
        return true;
    }
    if (method == "Network.setRequestInterception"_s) {
        session->legacyPatterns.clear();
        if (RefPtr patterns = parameters.getArray("patterns"_s)) {
            for (Ref value : *patterns) {
                RefPtr pattern = value->asObject();
                if (!pattern)
                    continue;
                auto urlPattern = pattern->getString("urlPattern"_s);
                session->legacyPatterns.append({ urlPattern.isNull() ? "*"_s : urlPattern, pattern->getString("resourceType"_s),
                    pattern->getString("interceptionStage"_s) == "HeadersReceived"_s });
            }
        }
        session->legacyInterception = !session->legacyPatterns.isEmpty();
        session->updateInterceptions();
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Fetch.enable"_s) {
        session->fetchPatterns.clear();
        RefPtr patterns = parameters.getArray("patterns"_s);
        if (!patterns || !patterns->length())
            session->fetchPatterns.append({ "*"_s, { }, false });
        else {
            for (Ref value : *patterns) {
                RefPtr pattern = value->asObject();
                if (!pattern)
                    continue;
                auto urlPattern = pattern->getString("urlPattern"_s);
                session->fetchPatterns.append({ urlPattern.isNull() ? "*"_s : urlPattern, pattern->getString("resourceType"_s),
                    pattern->getString("requestStage"_s) == "Response"_s });
            }
        }
        session->fetchEnabled = true;
        session->updateInterceptions();
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Fetch.disable"_s) {
        session->fetchEnabled = false;
        session->fetchPatterns.clear();
        session->updateInterceptions();
        // What waits goes on, as Chrome lets it.
        Vector<String> released;
        for (auto& entry : session->paused) {
            if (entry.value.legacy)
                continue;
            Ref answer = JSON::Object::create();
            answer->setString("requestId"_s, entry.value.requestId);
            answer->setString("stage"_s, entry.value.response ? "response"_s : "request"_s);
            session->send("Network.interceptContinue"_s, WTF::move(answer));
            released.append(entry.key);
        }
        for (auto& key : released)
            session->paused.remove(key);
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    bool isFetch = method.startsWith("Fetch."_s);
    if (isFetch || method == "Network.continueInterceptedRequest"_s || method == "Network.getResponseBodyForInterception"_s) {
        auto pausedId = parameters.getString(isFetch ? "requestId"_s : "interceptionId"_s);
        auto found = session->paused.find(pausedId);
        if (found == session->paused.end()) {
            errorAnswerHaiku(WTF::move(completion), isFetch ? "Invalid InterceptionId."_s : "Invalid InterceptionId."_s);
            return true;
        }
        auto paused = found->value;
        auto requestId = paused.requestId;
        auto stage = paused.response ? "response"_s : "request"_s;
        auto finish = [&](ASCIILiteral webkitMethod, Ref<JSON::Object>&& webkitParameters) {
            session->paused.remove(pausedId);
            session->command(webkitMethod, WTF::move(webkitParameters), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
                if (!answer) {
                    completion(makeUnexpected(answer.error()->toJSONString()));
                    return;
                }
                emptyAnswerHaiku(WTF::move(completion));
            });
        };
        if (method == "Fetch.getResponseBody"_s || method == "Network.getResponseBodyForInterception"_s || method == "Fetch.takeResponseBodyAsStream"_s) {
            // The Web Inspector's interception holds a response before its body arrives.
            errorAnswerHaiku(WTF::move(completion), paused.response ? "Summit cannot read an intercepted response's body before it continues; fulfill the request with a body instead"_s
                : "Can only get response body on requests captured after headers received."_s);
            return true;
        }
        if (method == "Fetch.failRequest"_s || (method == "Network.continueInterceptedRequest"_s && !parameters.getString("errorReason"_s).isEmpty())) {
            if (paused.response) {
                errorAnswerHaiku(WTF::move(completion), "Summit cannot fail a request whose response arrived"_s);
                return true;
            }
            auto reason = parameters.getString("errorReason"_s);
            Ref fail = JSON::Object::create();
            fail->setString("requestId"_s, requestId);
            fail->setString("errorType"_s, reason == "Aborted"_s ? "Cancellation"_s : reason == "TimedOut"_s ? "Timeout"_s
                : reason == "AccessDenied"_s || reason == "BlockedByClient"_s || reason == "BlockedByResponse"_s ? "AccessControl"_s : "General"_s);
            finish("Network.interceptRequestWithError"_s, WTF::move(fail));
            return true;
        }
        // A response the extension gives: Fetch.fulfillRequest's parts, or
        // the old API's raw HTTP response.
        std::optional<int> status;
        String statusText;
        Ref headers = JSON::Object::create();
        String body;
        bool haveResponse = false;
        if (method == "Fetch.fulfillRequest"_s) {
            haveResponse = true;
            status = parameters.getInteger("responseCode"_s);
            statusText = parameters.getString("responsePhrase"_s);
            headers = headerObjectHaiku(parameters.getArray("responseHeaders"_s));
            body = parameters.getString("body"_s);
        } else if (method == "Network.continueInterceptedRequest"_s && !parameters.getString("rawResponse"_s).isEmpty()) {
            auto raw = base64Decode(parameters.getString("rawResponse"_s));
            if (!raw) {
                errorAnswerHaiku(WTF::move(completion), "Invalid rawResponse"_s, -32602);
                return true;
            }
            auto text = String::fromLatin1(byteCast<char>(raw->span()));
            auto end = text.find("\r\n\r\n"_s);
            auto head = end == notFound ? text : text.left(end);
            auto lines = head.split("\r\n"_s);
            if (!lines.isEmpty()) {
                auto statusLine = lines[0].split(' ');
                if (statusLine.size() >= 2)
                    status = parseInteger<int>(statusLine[1]);
                StringBuilder phrase;
                for (size_t i = 2; i < statusLine.size(); ++i)
                    phrase.append(i > 2 ? " "_s : ""_s, statusLine[i]);
                statusText = phrase.toString();
                for (size_t i = 1; i < lines.size(); ++i) {
                    auto colon = lines[i].find(':');
                    if (colon != notFound)
                        headers->setString(lines[i].left(colon).trim(isASCIIWhitespace<char16_t>), lines[i].substring(colon + 1).trim(isASCIIWhitespace<char16_t>));
                }
            }
            auto bodyBytes = end == notFound ? std::span<const uint8_t> { } : raw->span().subspan(end + 4);
            body = base64EncodeToString(bodyBytes);
            haveResponse = true;
        }
        if (haveResponse) {
            if (!status || *status < 100 || *status > 999) {
                errorAnswerHaiku(WTF::move(completion), "Invalid http status code or phrase"_s, -32602);
                return true;
            }
            auto contentType = String();
            for (auto& [name, value] : headers.get()) {
                if (equalLettersIgnoringASCIICase(name, "content-type"_s))
                    contentType = value->asString();
            }
            auto mimeType = contentType.left(contentType.find(';')).trim(isASCIIWhitespace<char16_t>);
            Ref response = JSON::Object::create();
            response->setString("requestId"_s, requestId);
            response->setString("content"_s, body.isNull() ? emptyString() : body);
            response->setBoolean("base64Encoded"_s, true);
            response->setString("mimeType"_s, mimeType.isEmpty() ? "text/plain"_s : mimeType);
            response->setInteger("status"_s, *status);
            response->setString("statusText"_s, statusText.isNull() ? emptyString() : statusText);
            response->setObject("headers"_s, WTF::move(headers));
            finish(paused.response ? "Network.interceptWithResponse"_s : "Network.interceptRequestWithResponse"_s, WTF::move(response));
            return true;
        }
        if (method == "Fetch.continueRequest"_s || method == "Network.continueInterceptedRequest"_s) {
            auto url = parameters.getString("url"_s);
            auto requestMethod = parameters.getString("method"_s);
            auto postData = parameters.getString("postData"_s);
            RefPtr headerEntries = parameters.getArray("headers"_s);
            RefPtr headerMap = parameters.getObject("headers"_s);
            bool changed = !url.isEmpty() || !requestMethod.isEmpty() || !postData.isNull() || headerEntries || headerMap;
            if (!changed || paused.response) {
                Ref answer = JSON::Object::create();
                answer->setString("requestId"_s, requestId);
                answer->setString("stage"_s, stage);
                finish("Network.interceptContinue"_s, WTF::move(answer));
                return true;
            }
            Ref changedRequest = JSON::Object::create();
            changedRequest->setString("requestId"_s, requestId);
            if (!url.isEmpty())
                changedRequest->setString("url"_s, url);
            if (!requestMethod.isEmpty())
                changedRequest->setString("method"_s, requestMethod);
            if (headerEntries)
                changedRequest->setObject("headers"_s, headerObjectHaiku(headerEntries));
            else if (headerMap)
                changedRequest->setObject("headers"_s, headerMap.releaseNonNull());
            if (!postData.isNull()) {
                // Fetch's postData is base64; the old API's is text. WebKit takes base64.
                changedRequest->setString("postData"_s, isFetch ? postData : base64EncodeToString(byteCast<uint8_t>(makeUTF8CString(postData).span())));
            }
            finish("Network.interceptWithRequest"_s, WTF::move(changedRequest));
            return true;
        }
        if (method == "Fetch.continueResponse"_s) {
            if (!paused.response) {
                errorAnswerHaiku(WTF::move(completion), "Can only use continueResponse for response stage interception"_s);
                return true;
            }
            if (parameters.getInteger("responseCode"_s) || parameters.getArray("responseHeaders"_s)) {
                errorAnswerHaiku(WTF::move(completion), "Summit cannot change an intercepted response's status or headers without its body; use Fetch.fulfillRequest"_s);
                return true;
            }
            Ref answer = JSON::Object::create();
            answer->setString("requestId"_s, requestId);
            answer->setString("stage"_s, "response"_s);
            finish("Network.interceptContinue"_s, WTF::move(answer));
            return true;
        }
        if (method == "Fetch.continueWithAuth"_s) {
            errorAnswerHaiku(WTF::move(completion), "Summit does not pause for authentication (handleAuthRequests)"_s);
            return true;
        }
        errorAnswerHaiku(WTF::move(completion), makeString("'"_s, method, "' wasn't found"_s), -32601);
        return true;
    }
    return false;
}

// DOM.*, Overlay.*, Accessibility.* made from the Web Inspector's DOM and script.
static bool domCommandHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku& completion)
{
    if (method == "DOM.enable"_s || method == "DOM.disable"_s) {
        session->domEnabled = method == "DOM.enable"_s;
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "DOM.getBoxModel"_s) {
        callOnNodeHaiku(session, parameters, boxModelFunctionHaiku(), JSON::Array::create(), [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            RefPtr object = value ? value.value()->asObject() : nullptr;
            if (object && !object->getString("error"_s).isNull()) {
                errorAnswerHaiku(WTF::move(completion), object->getString("error"_s));
                return;
            }
            valueAnswerHaiku(WTF::move(completion), WTF::move(value));
        });
        return true;
    }
    if (method == "DOM.getContentQuads"_s) {
        callOnNodeHaiku(session, parameters, contentQuadsFunctionHaiku(), JSON::Array::create(), [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            valueAnswerHaiku(WTF::move(completion), WTF::move(value));
        });
        return true;
    }
    if (method == "DOM.scrollIntoViewIfNeeded"_s) {
        callOnNodeHaiku(session, parameters, "function() { const element = this.nodeType === 1 ? this : this.parentElement; if (!element) return {};"
            " if (element.scrollIntoViewIfNeeded) element.scrollIntoViewIfNeeded(true); else element.scrollIntoView({ block: 'center', inline: 'center' }); return {}; }"_s,
            JSON::Array::create(), [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
                valueAnswerHaiku(WTF::move(completion), WTF::move(value));
            });
        return true;
    }
    if (method == "DOM.describeNode"_s) {
        int depth = parameters.getInteger("depth"_s).value_or(0);
        Ref arguments = JSON::Array::create();
        Ref depthArgument = JSON::Object::create();
        depthArgument->setInteger("value"_s, depth);
        arguments->pushObject(WTF::move(depthArgument));
        auto nodeId = parameters.getInteger("nodeId"_s);
        if (!nodeId)
            nodeId = parameters.getInteger("backendNodeId"_s);
        callOnNodeHaiku(session, parameters, String { describeNodeFunctionHaiku }, WTF::move(arguments), [nodeId, completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            RefPtr object = value ? value.value()->asObject() : nullptr;
            RefPtr node = object ? object->getObject("node"_s) : nullptr;
            if (node) {
                // The node's identifiers are those it was named by, or none (0) for an object.
                node->setInteger("nodeId"_s, nodeId.value_or(0));
                node->setInteger("backendNodeId"_s, nodeId.value_or(0));
            }
            valueAnswerHaiku(WTF::move(completion), WTF::move(value));
        });
        return true;
    }
    if (method == "DOM.setFileInputFiles"_s) {
        // The files are read here and given to the input as File objects, as
        // a person choosing them would (input and change events follow).
        RefPtr files = parameters.getArray("files"_s);
        if (!files) {
            errorAnswerHaiku(WTF::move(completion), "Invalid parameters: files"_s, -32602);
            return true;
        }
        Ref list = JSON::Array::create();
        size_t total = 0;
        for (Ref value : *files) {
            auto path = value->asString();
            auto data = path.isEmpty() ? std::nullopt : FileSystem::readEntireFile(path);
            if (!data) {
                errorAnswerHaiku(WTF::move(completion), makeString("Cannot read file: "_s, path));
                return true;
            }
            total += data->size();
            if (total > 64 * 1024 * 1024) {
                errorAnswerHaiku(WTF::move(completion), "The files are too large (64 MB at most)"_s);
                return true;
            }
            Ref file = JSON::Object::create();
            file->setString("name"_s, FileSystem::pathFileName(path));
            file->setString("type"_s, WebCore::MIMETypeRegistry::mimeTypeForPath(path));
            file->setString("data"_s, base64EncodeToString(data->span()));
            if (auto modified = FileSystem::fileModificationTime(path))
                file->setDouble("lastModified"_s, modified->secondsSinceEpoch().milliseconds());
            list->pushObject(WTF::move(file));
        }
        Ref arguments = JSON::Array::create();
        Ref argument = JSON::Object::create();
        argument->setArray("value"_s, WTF::move(list));
        arguments->pushObject(WTF::move(argument));
        callOnNodeHaiku(session, parameters, "function(files) { if (!(this instanceof HTMLInputElement) || this.type !== 'file') return { error: 'Node is not a file input element' };"
            " const transfer = new DataTransfer(); for (const file of files) { const text = atob(file.data); const bytes = new Uint8Array(text.length);"
            " for (let i = 0; i < text.length; ++i) bytes[i] = text.charCodeAt(i); transfer.items.add(new File([bytes], file.name, { type: file.type, lastModified: file.lastModified || Date.now() })); }"
            " this.files = transfer.files; this.dispatchEvent(new Event('input', { bubbles: true, composed: true })); this.dispatchEvent(new Event('change', { bubbles: true })); return {}; }"_s,
            WTF::move(arguments), [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
                RefPtr object = value ? value.value()->asObject() : nullptr;
                if (object && !object->getString("error"_s).isNull()) {
                    errorAnswerHaiku(WTF::move(completion), object->getString("error"_s));
                    return;
                }
                valueAnswerHaiku(WTF::move(completion), WTF::move(value));
            });
        return true;
    }
    if (method == "DOM.getNodeForLocation"_s) {
        auto x = parameters.getDouble("x"_s).value_or(0), y = parameters.getDouble("y"_s).value_or(0);
        Ref evaluate = JSON::Object::create();
        evaluate->setString("expression"_s, makeString("document.elementFromPoint("_s, x, ", "_s, y, ")"_s));
        evaluate->setString("objectGroup"_s, "summit-debugger"_s);
        session->command("Runtime.evaluate"_s, WTF::move(evaluate), [session, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            RefPtr result = answer ? answer.value()->getObject("result"_s) : nullptr;
            auto objectId = result ? result->getString("objectId"_s) : String();
            if (objectId.isEmpty()) {
                errorAnswerHaiku(WTF::move(completion), "No node found at given location"_s);
                return;
            }
            Ref request = JSON::Object::create();
            request->setString("objectId"_s, objectId);
            session->command("DOM.requestNode"_s, WTF::move(request), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
                auto nodeId = answer ? answer.value()->getInteger("nodeId"_s) : std::nullopt;
                if (!nodeId) {
                    errorAnswerHaiku(WTF::move(completion), "No node found at given location (DOM.getDocument first)"_s);
                    return;
                }
                Ref result = JSON::Object::create();
                result->setInteger("backendNodeId"_s, *nodeId);
                result->setInteger("nodeId"_s, *nodeId);
                result->setString("frameId"_s, emptyString());
                completion(result->toJSONString());
            });
        });
        return true;
    }
    if (method == "DOM.pushNodesByBackendIdsToFrontend"_s) {
        Ref result = JSON::Object::create();
        RefPtr ids = parameters.getArray("backendNodeIds"_s);
        result->setArray("nodeIds"_s, ids ? ids.releaseNonNull() : JSON::Array::create());
        completion(result->toJSONString());
        return true;
    }
    if (method == "DOM.getFrameOwner"_s) {
        notSupportedHaiku(WTF::move(completion), method, "frames are not separate targets here"_s);
        return true;
    }
    if (method.startsWith("DOM."_s)) {
        // The Web Inspector's own: node identifiers are backend node identifiers too.
        Ref forwarded = JSON::Value::parseJSON(parameters.toJSONString())->asObject().releaseNonNull();
        nodeIdFromBackendHaiku(forwarded);
        if (method == "DOM.getDocument"_s || method == "DOM.getFlattenedDocument"_s) {
            // WebKit's document comes two levels deep; a deeper depth (-1: all)
            // has the rest pushed (setChildNodes events), which also makes the
            // page report changes of those nodes (childNodeInserted, attributeModified...).
            int depth = parameters.getInteger("depth"_s).value_or(1);
            forwarded->remove("depth"_s);
            forwarded->remove("pierce"_s);
            if (depth < 0 || depth > 2) {
                session->command("DOM.getDocument"_s, WTF::move(forwarded), [session, depth, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
                    if (!answer) {
                        completion(makeUnexpected(answer.error()->toJSONString()));
                        return;
                    }
                    addBackendNodeIdsHaiku(answer.value().get());
                    RefPtr root = answer.value()->getObject("root"_s);
                    if (root)
                        addBackendNodeIdsHaiku(*root);
                    auto rootId = root ? root->getInteger("nodeId"_s) : std::nullopt;
                    if (!rootId) {
                        completion(answer.value()->toJSONString());
                        return;
                    }
                    Ref request = JSON::Object::create();
                    request->setInteger("nodeId"_s, *rootId);
                    request->setInteger("depth"_s, depth);
                    Ref result = answer.value();
                    session->command("DOM.requestChildNodes"_s, WTF::move(request), [result = WTF::move(result), completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&&) mutable {
                        completion(result->toJSONString());
                    });
                });
                return true;
            }
        }
        if (method == "DOM.resolveNode"_s)
            forwarded->remove("executionContextId"_s);
        forwardAnswerHaiku(session, method == "DOM.getFlattenedDocument"_s ? "DOM.getDocument"_s : method, WTF::move(forwarded), WTF::move(completion), [](JSON::Object& result) {
            addBackendNodeIdsHaiku(result);
            if (RefPtr root = result.getObject("root"_s))
                addBackendNodeIdsHaiku(*root);
        });
        return true;
    }
    if (method == "Overlay.enable"_s || method == "Overlay.disable"_s) {
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Overlay.highlightNode"_s) {
        Ref forwarded = JSON::Value::parseJSON(parameters.toJSONString())->asObject().releaseNonNull();
        nodeIdFromBackendHaiku(forwarded);
        if (!forwarded->getObject("highlightConfig"_s))
            forwarded->setObject("highlightConfig"_s, JSON::Object::create());
        forwarded->remove("selector"_s);
        session->highlighted = true;
        forwardAnswerHaiku(session, "DOM.highlightNode"_s, WTF::move(forwarded), WTF::move(completion));
        return true;
    }
    if (method == "Overlay.highlightRect"_s || method == "Overlay.highlightQuad"_s) {
        session->highlighted = true;
        Ref forwarded = JSON::Value::parseJSON(parameters.toJSONString())->asObject().releaseNonNull();
        forwardAnswerHaiku(session, method == "Overlay.highlightRect"_s ? "DOM.highlightRect"_s : "DOM.highlightQuad"_s, WTF::move(forwarded), WTF::move(completion));
        return true;
    }
    if (method == "Overlay.hideHighlight"_s) {
        session->highlighted = false;
        forwardAnswerHaiku(session, "DOM.hideHighlight"_s, JSON::Object::create(), WTF::move(completion));
        return true;
    }
    if (method == "Overlay.setInspectMode"_s) {
        bool on = parameters.getString("mode"_s) == "searchForNode"_s || parameters.getString("mode"_s) == "searchForUAShadowDOM"_s;
        Ref forwarded = JSON::Object::create();
        forwarded->setBoolean("enabled"_s, on);
        RefPtr config = parameters.getObject("highlightConfig"_s);
        forwarded->setObject("highlightConfig"_s, config ? config.releaseNonNull() : JSON::Object::create());
        session->highlighted = on;
        forwardAnswerHaiku(session, "DOM.setInspectModeEnabled"_s, WTF::move(forwarded), WTF::move(completion));
        return true;
    }
    if (method == "Overlay.setShowPaintRects"_s || method == "Overlay.setShowDebugBorders"_s) {
        ensurePageAgentHaiku(session);
        bool on = parameters.getBoolean("result"_s).value_or(parameters.getBoolean("show"_s).value_or(false));
        auto key = method == "Overlay.setShowPaintRects"_s ? "paint-rects"_s : "debug-borders"_s;
        if (!on)
            session->clearSticky(key);
        else if (method == "Overlay.setShowPaintRects"_s) {
            Ref set = JSON::Object::create();
            set->setBoolean("result"_s, true);
            Ref reset = JSON::Object::create();
            reset->setBoolean("result"_s, false);
            session->setSticky(key, "Page.setShowPaintRects"_s, WTF::move(set), "Page.setShowPaintRects"_s, WTF::move(reset));
        } else {
            Ref set = JSON::Object::create();
            set->setString("setting"_s, "ShowDebugBorders"_s);
            set->setBoolean("value"_s, true);
            Ref reset = JSON::Object::create();
            reset->setString("setting"_s, "ShowDebugBorders"_s);
            session->setSticky(key, "Page.overrideSetting"_s, WTF::move(set), "Page.overrideSetting"_s, WTF::move(reset));
        }
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method.startsWith("Overlay."_s)) {
        notSupportedHaiku(WTF::move(completion), method, "WebKit's overlay draws node highlights, rectangles and quads only"_s);
        return true;
    }
    if (method == "Accessibility.enable"_s || method == "Accessibility.disable"_s) {
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Accessibility.getFullAXTree"_s || method == "Accessibility.getRootAXNode"_s) {
        int depth = parameters.getInteger("depth"_s).value_or(method == "Accessibility.getRootAXNode"_s ? 0 : -1);
        evaluateValueHaiku(session, makeString(accessibilityTreeScriptHaiku, '(', depth, ')'), [method, completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            RefPtr object = value ? value.value()->asObject() : nullptr;
            RefPtr nodes = object ? object->getArray("nodes"_s) : nullptr;
            if (method == "Accessibility.getRootAXNode"_s && nodes && nodes->length()) {
                Ref result = JSON::Object::create();
                result->setObject("node"_s, nodes->get(0)->asObject().releaseNonNull());
                completion(result->toJSONString());
                return;
            }
            valueAnswerHaiku(WTF::move(completion), WTF::move(value));
        });
        return true;
    }
    if (method == "Accessibility.getPartialAXTree"_s) {
        // The node's properties as the platform's accessibility gives them.
        auto nodeId = parameters.getInteger("nodeId"_s);
        if (!nodeId)
            nodeId = parameters.getInteger("backendNodeId"_s);
        if (!nodeId) {
            errorAnswerHaiku(WTF::move(completion), "Either nodeId or backendNodeId must be specified (objects: DOM.requestNode first)"_s, -32602);
            return true;
        }
        Ref request = JSON::Object::create();
        request->setInteger("nodeId"_s, *nodeId);
        session->command("DOM.getAccessibilityPropertiesForNode"_s, WTF::move(request), [nodeId = *nodeId, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            RefPtr properties = answer.value()->getObject("properties"_s);
            if (!properties) {
                errorAnswerHaiku(WTF::move(completion), "No accessibility properties"_s);
                return;
            }
            Ref node = JSON::Object::create();
            node->setString("nodeId"_s, String::number(nodeId));
            node->setBoolean("ignored"_s, !properties->getBoolean("exists"_s).value_or(false) || properties->getBoolean("ignored"_s).value_or(false));
            Ref role = JSON::Object::create();
            role->setString("type"_s, "role"_s);
            role->setString("value"_s, properties->getString("role"_s));
            node->setObject("role"_s, WTF::move(role));
            Ref name = JSON::Object::create();
            name->setString("type"_s, "computedString"_s);
            name->setString("value"_s, properties->getString("label"_s));
            node->setObject("name"_s, WTF::move(name));
            Ref list = JSON::Array::create();
            for (auto key : { "focused"_s, "disabled"_s, "required"_s, "busy"_s, "hidden"_s, "selected"_s, "expanded"_s, "pressed"_s, "readonly"_s }) {
                if (auto flag = properties->getBoolean(key)) {
                    Ref property = JSON::Object::create();
                    property->setString("name"_s, key);
                    Ref propertyValue = JSON::Object::create();
                    propertyValue->setString("type"_s, "boolean"_s);
                    propertyValue->setBoolean("value"_s, *flag);
                    property->setObject("value"_s, WTF::move(propertyValue));
                    list->pushObject(WTF::move(property));
                }
            }
            if (auto checked = properties->getString("checked"_s); !checked.isNull()) {
                Ref property = JSON::Object::create();
                property->setString("name"_s, "checked"_s);
                Ref propertyValue = JSON::Object::create();
                propertyValue->setString("type"_s, "tristate"_s);
                propertyValue->setString("value"_s, checked);
                property->setObject("value"_s, WTF::move(propertyValue));
                list->pushObject(WTF::move(property));
            }
            node->setArray("properties"_s, WTF::move(list));
            node->setInteger("backendDOMNodeId"_s, nodeId);
            Ref nodes = JSON::Array::create();
            nodes->pushObject(WTF::move(node));
            Ref result = JSON::Object::create();
            result->setArray("nodes"_s, WTF::move(nodes));
            completion(result->toJSONString());
        });
        return true;
    }
    if (method.startsWith("Accessibility."_s)) {
        notSupportedHaiku(WTF::move(completion), method, "the accessibility tree is read whole or one node at a time"_s);
        return true;
    }
    UNUSED_PARAM(page);
    return false;
}

// Runtime.*, Debugger.*, Profiler.*, HeapProfiler.*, Performance.*, Tracing.*
// beyond what the session forwards as it is.
static bool runtimeCommandHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku& completion)
{
    if (method == "Runtime.callFunctionOn"_s) {
        auto call = [session](Ref<JSON::Object> parameters, String objectId, DebuggerCompletionHaiku&& completion) {
            Ref webkit = JSON::Object::create();
            webkit->setString("objectId"_s, objectId);
            webkit->setString("functionDeclaration"_s, parameters->getString("functionDeclaration"_s));
            if (RefPtr arguments = parameters->getArray("arguments"_s)) {
                Ref converted = JSON::Array::create();
                for (Ref value : *arguments) {
                    RefPtr argument = value->asObject();
                    Ref webkitArgument = JSON::Object::create();
                    if (argument) {
                        if (!argument->getString("objectId"_s).isEmpty())
                            webkitArgument->setString("objectId"_s, argument->getString("objectId"_s));
                        else if (RefPtr plain = argument->getValue("value"_s))
                            webkitArgument->setValue("value"_s, plain.releaseNonNull());
                        else if (auto unserializable = argument->getString("unserializableValue"_s); !unserializable.isNull()) {
                            // NaN, Infinity, -0 and BigInt literals: as numbers where JSON has them.
                            if (unserializable == "-0"_s)
                                webkitArgument->setDouble("value"_s, -0.0);
                            else if (auto number = parseInteger<int64_t>(StringView { unserializable }.left(unserializable.length() - (unserializable.endsWith('n') ? 1 : 0))))
                                webkitArgument->setDouble("value"_s, static_cast<double>(*number));
                        }
                    }
                    converted->pushObject(WTF::move(webkitArgument));
                }
                webkit->setArray("arguments"_s, WTF::move(converted));
            }
            webkit->setBoolean("returnByValue"_s, parameters->getBoolean("returnByValue"_s).value_or(false));
            webkit->setBoolean("generatePreview"_s, parameters->getBoolean("generatePreview"_s).value_or(false));
            webkit->setBoolean("awaitPromise"_s, parameters->getBoolean("awaitPromise"_s).value_or(false));
            webkit->setBoolean("emulateUserGesture"_s, parameters->getBoolean("userGesture"_s).value_or(false));
            webkit->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, parameters->getBoolean("silent"_s).value_or(false));
            session->command("Runtime.callFunctionOn"_s, WTF::move(webkit), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
                if (!answer) {
                    completion(makeUnexpected(answer.error()->toJSONString()));
                    return;
                }
                completion(evaluationResultHaiku(WTF::move(answer.value()))->toJSONString());
            });
        };
        Ref copy = JSON::Value::parseJSON(parameters.toJSONString())->asObject().releaseNonNull();
        auto objectId = parameters.getString("objectId"_s);
        if (!objectId.isEmpty()) {
            call(WTF::move(copy), objectId, WTF::move(completion));
            return true;
        }
        // CDP calls with the context's global object as this.
        Ref evaluate = JSON::Object::create();
        evaluate->setString("expression"_s, "globalThis"_s);
        evaluate->setString("objectGroup"_s, parameters.getString("objectGroup"_s).isEmpty() ? "summit-debugger"_s : parameters.getString("objectGroup"_s));
        if (auto contextId = parameters.getInteger("executionContextId"_s))
            evaluate->setInteger("contextId"_s, *contextId);
        session->command("Runtime.evaluate"_s, WTF::move(evaluate), [call, copy = WTF::move(copy), completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            RefPtr result = answer ? answer.value()->getObject("result"_s) : nullptr;
            auto objectId = result ? result->getString("objectId"_s) : String();
            if (objectId.isEmpty()) {
                errorAnswerHaiku(WTF::move(completion), "Cannot find context with specified id"_s);
                return;
            }
            call(WTF::move(copy), objectId, WTF::move(completion));
        });
        return true;
    }
    if (method == "Runtime.getProperties"_s) {
        Ref forwarded = JSON::Object::create();
        forwarded->setString("objectId"_s, parameters.getString("objectId"_s));
        forwarded->setBoolean("ownProperties"_s, parameters.getBoolean("ownProperties"_s).value_or(false));
        forwarded->setBoolean("generatePreview"_s, parameters.getBoolean("generatePreview"_s).value_or(false));
        forwardAnswerHaiku(session, method, WTF::move(forwarded), WTF::move(completion), [](JSON::Object& result) {
            if (RefPtr properties = result.getArray("properties"_s)) {
                result.setArray("result"_s, properties.releaseNonNull());
                result.remove("properties"_s);
            } else
                result.setArray("result"_s, JSON::Array::create());
        });
        return true;
    }
    if (method == "Runtime.awaitPromise"_s) {
        Ref forwarded = JSON::Object::create();
        forwarded->setString("promiseObjectId"_s, parameters.getString("promiseObjectId"_s));
        forwarded->setBoolean("returnByValue"_s, parameters.getBoolean("returnByValue"_s).value_or(false));
        forwarded->setBoolean("generatePreview"_s, parameters.getBoolean("generatePreview"_s).value_or(false));
        session->command(method, WTF::move(forwarded), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            completion(evaluationResultHaiku(WTF::move(answer.value()))->toJSONString());
        });
        return true;
    }
    if (method == "Runtime.addBinding"_s || method == "Runtime.removeBinding"_s) {
        auto name = parameters.getString("name"_s);
        if (name.isEmpty()) {
            errorAnswerHaiku(WTF::move(completion), "Invalid parameters: name"_s, -32602);
            return true;
        }
        ensurePageAgentHaiku(session);
        if (method == "Runtime.addBinding"_s) {
            // Its calls come back as console messages: the page's Console is needed.
            if (session->bindings.isEmpty()) {
                session->send("Runtime.enable"_s);
                session->send("Console.enable"_s);
            }
            session->bindings.add(name);
        } else
            session->bindings.remove(name);
        session->updateBootstrapScript();
        if (method == "Runtime.removeBinding"_s) {
            emptyAnswerHaiku(WTF::move(completion));
            return true;
        }
        // In the page already loaded too.
        Ref nameValue = JSON::Value::create(name);
        auto expression = makeString("(() => { const debug = console.debug.bind(console); const name = "_s, nameValue->toJSONString(),
            "; Object.defineProperty(window, name, { configurable: true, writable: true, value: (payload) => { if (typeof payload !== 'string') throw new TypeError('The binding takes a string');"
            " debug("_s, JSON::Value::create(String { bindingPrefixHaiku })->toJSONString(), " + JSON.stringify([name, payload])); } }); })()"_s);
        evaluateValueHaiku(session, expression, [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&&) mutable {
            emptyAnswerHaiku(WTF::move(completion));
        });
        return true;
    }
    if (method == "Runtime.getHeapUsage"_s) {
        evaluateValueHaiku(session, "(() => { const memory = performance.memory; return memory ? { usedSize: memory.usedJSHeapSize, totalSize: memory.totalJSHeapSize } : null; })()"_s,
            [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
                if (value && value.value()->asObject()) {
                    valueAnswerHaiku(WTF::move(completion), WTF::move(value));
                    return;
                }
                errorAnswerHaiku(WTF::move(completion), "Runtime.getHeapUsage is not supported in Summit: the page does not report its heap"_s);
            });
        return true;
    }
    if (method == "Runtime.getIsolateId"_s) {
        Ref result = JSON::Object::create();
        result->setString("id"_s, makeString("summit-"_s, page.identifier().toUInt64()));
        completion(result->toJSONString());
        return true;
    }
    if (method == "Runtime.compileScript"_s) {
        Ref forwarded = JSON::Object::create();
        forwarded->setString("source"_s, parameters.getString("expression"_s));
        session->command("Runtime.parse"_s, WTF::move(forwarded), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            Ref result = JSON::Object::create();
            if (answer.value()->getString("result"_s) != "none"_s) {
                RefPtr range = answer.value()->getObject("range"_s);
                Ref details = JSON::Object::create();
                details->setInteger("exceptionId"_s, 1);
                details->setString("text"_s, answer.value()->getString("message"_s));
                details->setInteger("lineNumber"_s, range ? range->getInteger("startOffset"_s).value_or(0) : 0);
                details->setInteger("columnNumber"_s, 0);
                result->setObject("exceptionDetails"_s, WTF::move(details));
            }
            completion(result->toJSONString());
        });
        return true;
    }
    if (method == "Debugger.enable"_s) {
        bool was = std::exchange(session->debuggerEnabled, true);
        if (was) {
            Ref result = JSON::Object::create();
            result->setString("debuggerId"_s, "summit"_s);
            completion(result->toJSONString());
            return true;
        }
        forwardAnswerHaiku(session, method, JSON::Object::create(), WTF::move(completion), [](JSON::Object& result) { result.setString("debuggerId"_s, "summit"_s); });
        // As in Chrome: breakpoints active and debugger statements pausing
        // (both off in JavaScriptCore until a frontend turns them on).
        Ref active = JSON::Object::create();
        active->setBoolean("active"_s, true);
        Ref inactive = JSON::Object::create();
        inactive->setBoolean("active"_s, false);
        session->setSticky("breakpoints-active"_s, "Debugger.setBreakpointsActive"_s, WTF::move(active), "Debugger.setBreakpointsActive"_s, WTF::move(inactive));
        Ref pause = JSON::Object::create();
        pause->setBoolean("enabled"_s, true);
        Ref noPause = JSON::Object::create();
        noPause->setBoolean("enabled"_s, false);
        session->setSticky("debugger-statements"_s, "Debugger.setPauseOnDebuggerStatements"_s, WTF::move(pause), "Debugger.setPauseOnDebuggerStatements"_s, WTF::move(noPause));
        return true;
    }
    if (method == "Debugger.disable"_s) {
        session->debuggerEnabled = false;
        session->clearSticky("breakpoints-active"_s);
        session->clearSticky("debugger-statements"_s);
        if (session->paused_)
            session->send("Debugger.resume"_s);
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Debugger.setBreakpointByUrl"_s || method == "Debugger.setBreakpoint"_s) {
        Ref forwarded = JSON::Value::parseJSON(parameters.toJSONString())->asObject().releaseNonNull();
        auto condition = forwarded->getString("condition"_s);
        forwarded->remove("condition"_s);
        forwarded->remove("scriptHash"_s);
        if (!condition.isEmpty()) {
            Ref options = JSON::Object::create();
            options->setString("condition"_s, condition);
            forwarded->setObject("options"_s, WTF::move(options));
        }
        session->command(method, WTF::move(forwarded), [session, method, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            auto identifier = answer.value()->getString("breakpointId"_s);
            if (!identifier.isEmpty())
                session->breakpoints.add(identifier);
            // setBreakpoint's one location is actualLocation in both.
            if (method == "Debugger.setBreakpointByUrl"_s && !answer.value()->getArray("locations"_s))
                answer.value()->setArray("locations"_s, JSON::Array::create());
            completion(answer.value()->toJSONString());
        });
        return true;
    }
    if (method == "Debugger.removeBreakpoint"_s) {
        session->breakpoints.remove(parameters.getString("breakpointId"_s));
        return false;
    }
    if (method == "Debugger.evaluateOnCallFrame"_s) {
        Ref forwarded = JSON::Object::create();
        forwarded->setString("callFrameId"_s, parameters.getString("callFrameId"_s));
        forwarded->setString("expression"_s, parameters.getString("expression"_s));
        forwarded->setString("objectGroup"_s, parameters.getString("objectGroup"_s).isEmpty() ? "summit-debugger"_s : parameters.getString("objectGroup"_s));
        forwarded->setBoolean("includeCommandLineAPI"_s, parameters.getBoolean("includeCommandLineAPI"_s).value_or(false));
        forwarded->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, parameters.getBoolean("silent"_s).value_or(false));
        forwarded->setBoolean("returnByValue"_s, parameters.getBoolean("returnByValue"_s).value_or(false));
        forwarded->setBoolean("generatePreview"_s, parameters.getBoolean("generatePreview"_s).value_or(false));
        session->command(method, WTF::move(forwarded), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            completion(evaluationResultHaiku(WTF::move(answer.value()))->toJSONString());
        });
        return true;
    }
    if (method == "Debugger.setSkipAllPauses"_s) {
        Ref forwarded = JSON::Object::create();
        forwarded->setBoolean("active"_s, !parameters.getBoolean("skip"_s).value_or(false));
        forwardAnswerHaiku(session, "Debugger.setBreakpointsActive"_s, WTF::move(forwarded), WTF::move(completion));
        return true;
    }
    if (method == "Debugger.setAsyncCallStackDepth"_s) {
        Ref forwarded = JSON::Object::create();
        forwarded->setInteger("depth"_s, parameters.getInteger("maxDepth"_s).value_or(0));
        forwardAnswerHaiku(session, "Debugger.setAsyncStackTraceDepth"_s, WTF::move(forwarded), WTF::move(completion));
        return true;
    }
    if (method == "Profiler.enable"_s || method == "Profiler.disable"_s || method == "Profiler.setSamplingInterval"_s
        || method == "HeapProfiler.enable"_s || method == "HeapProfiler.disable"_s || method == "Performance.enable"_s || method == "Performance.disable"_s
        || method == "Security.enable"_s || method == "Security.disable"_s || method == "Inspector.enable"_s || method == "Inspector.disable"_s
        || method == "ServiceWorker.enable"_s || method == "ServiceWorker.disable"_s || method == "Audits.enable"_s || method == "Audits.disable"_s
        || method == "Media.enable"_s || method == "Media.disable"_s || method == "Autofill.enable"_s || method == "Autofill.disable"_s) {
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Profiler.start"_s) {
#if !ENABLE(SAMPLING_PROFILER)
        // Without JavaScriptCore's sampling profiler a profile has no samples.
        notSupportedHaiku(WTF::move(completion), method, "this build of JavaScriptCore has no sampling profiler"_s);
        return true;
#endif
        if (session->profileCompletion) {
            errorAnswerHaiku(WTF::move(completion), "Profile is already being recorded"_s);
            return true;
        }
        Ref start = JSON::Object::create();
        start->setBoolean("includeSamples"_s, true);
        // The profile starts at its first sample (the profiler's clock is its own).
        session->profileStart = 0;
        session->profileCompletion = [](RefPtr<JSON::Object>&&) { };
        forwardAnswerHaiku(session, "ScriptProfiler.startTracking"_s, WTF::move(start), WTF::move(completion));
        return true;
    }
    if (method == "Profiler.stop"_s) {
        if (!session->profileCompletion) {
            errorAnswerHaiku(WTF::move(completion), "No recording profiles found"_s);
            return true;
        }
        session->profileCompletion = [start = session->profileStart, completion = WTF::move(completion)](RefPtr<JSON::Object>&& tracking) mutable {
            if (!tracking) {
                errorAnswerHaiku(WTF::move(completion), navigatedOrClosedHaiku);
                return;
            }
            completion(cdpProfileHaiku(*tracking, start)->toJSONString());
        };
        session->send("ScriptProfiler.stopTracking"_s);
        return true;
    }
    if (method == "HeapProfiler.collectGarbage"_s) {
        forwardAnswerHaiku(session, "Heap.gc"_s, JSON::Object::create(), WTF::move(completion));
        return true;
    }
    if (method == "Performance.getMetrics"_s) {
        evaluateValueHaiku(session, String { performanceMetricsScriptHaiku }, [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            valueAnswerHaiku(WTF::move(completion), WTF::move(value));
        });
        return true;
    }
    if (method.startsWith("Profiler."_s) || method.startsWith("HeapProfiler."_s) || method.startsWith("Tracing."_s) || method.startsWith("Performance."_s)
        || method.startsWith("Security."_s) || method.startsWith("Memory."_s) || method.startsWith("Audits."_s) || method.startsWith("Media."_s)
        || method.startsWith("WebAuthn."_s) || method.startsWith("Autofill."_s) || method.startsWith("BackgroundService."_s) || method.startsWith("Cast."_s)
        || method.startsWith("SystemInfo."_s) || method.startsWith("Preload."_s) || method.startsWith("PWA."_s) || method.startsWith("FedCm."_s)) {
        notSupportedHaiku(WTF::move(completion), method, method.startsWith("Tracing."_s) ? "use Profiler.start and Profiler.stop for a JavaScript profile"_s
            : method.startsWith("HeapProfiler."_s) ? "JavaScriptCore's heap snapshots are not V8's (HeapProfiler.collectGarbage works)"_s
            : "WebKit's inspector has no equivalent"_s);
        return true;
    }
    return false;
}

// Page.* that are not the Web Inspector's as they are.
static bool pageCommandHaiku(Ref<WebExtensionDebuggerSessionHaiku> session, WebPageProxy& page, const String& method, JSON::Object& parameters, DebuggerCompletionHaiku& completion)
{
    if (method == "Page.getLayoutMetrics"_s) {
        evaluateValueHaiku(session, String { layoutMetricsScriptHaiku }, [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
            valueAnswerHaiku(WTF::move(completion), WTF::move(value));
        });
        return true;
    }
    if (method == "Page.addScriptToEvaluateOnNewDocument"_s) {
        auto source = parameters.getString("source"_s);
        if (source.isNull()) {
            errorAnswerHaiku(WTF::move(completion), "Invalid parameters: source"_s, -32602);
            return true;
        }
        // worldName: an isolated world is not possible here; the script runs in the page's.
        ensurePageAgentHaiku(session);
        auto identifier = String::number(++session->nextNewDocumentScript);
        session->newDocumentScripts.append({ identifier, source });
        session->updateBootstrapScript();
        Ref result = JSON::Object::create();
        result->setString("identifier"_s, identifier);
        if (!parameters.getBoolean("runImmediately"_s).value_or(false)) {
            completion(result->toJSONString());
            return true;
        }
        Ref evaluate = JSON::Object::create();
        evaluate->setString("expression"_s, source);
        evaluate->setString("objectGroup"_s, "summit-debugger"_s);
        evaluate->setBoolean("doNotPauseOnExceptionsAndMuteConsole"_s, true);
        session->command("Runtime.evaluate"_s, WTF::move(evaluate), [result = WTF::move(result), completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&&) mutable {
            completion(result->toJSONString());
        });
        return true;
    }
    if (method == "Page.removeScriptToEvaluateOnNewDocument"_s) {
        auto identifier = parameters.getString("identifier"_s);
        if (!session->newDocumentScripts.removeFirstMatching([&](auto& entry) { return entry.first == identifier; })) {
            errorAnswerHaiku(WTF::move(completion), "Script not found"_s);
            return true;
        }
        session->updateBootstrapScript();
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Page.setBypassCSP"_s) {
        if (parameters.getBoolean("enabled"_s).value_or(false))
            notSupportedHaiku(WTF::move(completion), method, "WebKit applies a page's Content Security Policy always"_s);
        else
            emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Page.createIsolatedWorld"_s) {
        notSupportedHaiku(WTF::move(completion), method, "WebKit's inspector cannot make script worlds (Runtime.evaluate runs in the page's)"_s);
        return true;
    }
    if (method == "Page.printToPDF"_s) {
        printToPDFHaiku(page, parameters, WTF::move(completion));
        return true;
    }
    if (method == "Page.captureSnapshot"_s) {
        auto format = parameters.getString("format"_s);
        if (!format.isEmpty() && format != "mhtml"_s) {
            errorAnswerHaiku(WTF::move(completion), "Unsupported snapshot format"_s, -32602);
            return true;
        }
#if ENABLE(MHTML)
        page.getContentsAsMHTMLData([completion = WTF::move(completion)](API::Data* data) mutable {
            if (!data || !data->size()) {
                errorAnswerHaiku(WTF::move(completion), "Failed to generate MHTML"_s);
                return;
            }
            Ref result = JSON::Object::create();
            result->setString("data"_s, String::fromUTF8WithLatin1Fallback(data->span()));
            completion(result->toJSONString());
        });
#else
        notSupportedHaiku(WTF::move(completion), method, "this build has no MHTML"_s);
#endif
        return true;
    }
    if (method == "Page.stopLoading"_s) {
        page.stopLoading();
        emptyAnswerHaiku(WTF::move(completion));
        return true;
    }
    if (method == "Page.setDocumentContent"_s) {
        Ref html = JSON::Value::create(parameters.getString("html"_s));
        evaluateValueHaiku(session, makeString("(() => { document.open(); document.write("_s, html->toJSONString(), "); document.close(); return {}; })()"_s),
            [completion = WTF::move(completion)](std::expected<Ref<JSON::Value>, String>&& value) mutable {
                valueAnswerHaiku(WTF::move(completion), WTF::move(value));
            });
        return true;
    }
    if (method == "Page.resetNavigationHistory"_s || method == "Page.setInterceptFileChooserDialog"_s || method == "Page.setDownloadBehavior"_s
        || method == "Page.setWebLifecycleState"_s || method == "Page.crash"_s || method == "Page.setAdBlockingEnabled"_s) {
        if (method == "Page.setInterceptFileChooserDialog"_s && !parameters.getBoolean("enabled"_s).value_or(false)) {
            emptyAnswerHaiku(WTF::move(completion));
            return true;
        }
        notSupportedHaiku(WTF::move(completion), method, "the browser has no such control for extensions"_s);
        return true;
    }
    return false;
}

static void sendCommandHaiku(WebExtensionContext& context, Ref<WebExtensionDebuggerSessionHaiku> session, const String& method, Ref<JSON::Object> parameters, DebuggerCompletionHaiku&& completion)
{
    RefPtr page = session->page();
    if (!page) {
        completion(makeUnexpected(protocolErrorHaiku(navigatedOrClosedHaiku)));
        return;
    }
    // Domains: turned on in the page (where other frontends may use them
    // too); turning one off only stops this session's events.
    if (method == "Page.enable"_s || method == "Runtime.enable"_s || method == "Network.enable"_s) {
        bool alreadyOn = method == "Page.enable"_s ? std::exchange(session->pageEnabled, true)
            : method == "Runtime.enable"_s ? std::exchange(session->runtimeEnabled, true) : std::exchange(session->networkEnabled, true);
        if (alreadyOn) {
            emptyAnswerHaiku(WTF::move(completion));
            return;
        }
        if (method == "Runtime.enable"_s)
            session->command("Console.enable"_s, JSON::Object::create(), [](WebExtensionDebuggerSessionHaiku::Answer&&) { });
        session->command(method, JSON::Object::create(), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            // "Already enabled": another frontend of the page turned it on.
            if (!answer && !answer.error()->getString("message"_s).contains("already enabled"_s)) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            emptyAnswerHaiku(WTF::move(completion));
        });
        return;
    }
    if (method == "Page.disable"_s || method == "Runtime.disable"_s || method == "Network.disable"_s) {
        (method == "Page.disable"_s ? session->pageEnabled : method == "Runtime.disable"_s ? session->runtimeEnabled : session->networkEnabled) = false;
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    if (method == "Log.enable"_s || method == "Log.disable"_s) {
        session->logEnabled = method == "Log.enable"_s;
        if (session->logEnabled)
            session->send("Console.enable"_s);
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    if (method == "CSS.enable"_s || method == "CSS.disable"_s) {
        session->cssEnabled = method == "CSS.enable"_s;
        if (session->cssEnabled)
            session->send("CSS.enable"_s);
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    // Accepted without an equivalent: the page keeps its focus state, the
    // network its service workers, and screencasts (which extensions start
    // to keep a background tab painting) are not needed for screenshots here.
    static constexpr std::array accepted { "Emulation.setFocusEmulationEnabled"_s, "Network.setBypassServiceWorker"_s, "Page.startScreencast"_s,
        "Page.stopScreencast"_s, "Page.screencastFrameAck"_s, "Input.cancelDragging"_s, "Page.setLifecycleEventsEnabled"_s,
        "Runtime.runIfWaitingForDebugger"_s, "Network.setAttachDebugStack"_s, "Page.setRPHRegistrationMode"_s, "Page.setSPCTransactionMode"_s,
        "Input.setIgnoreInputEvents"_s, "Runtime.setAsyncCallStackDepth"_s, "Runtime.discardConsoleEntries"_s, "Log.clear"_s,
        "Log.startViolationsReport"_s, "Log.stopViolationsReport"_s, "Page.setFontFamilies"_s, "Page.setFontSizes"_s };
    if (std::ranges::find(accepted, method) != accepted.end()) {
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    if (method == "Runtime.evaluate"_s) {
        runtimeEvaluateHaiku(session, parameters, WTF::move(completion));
        return;
    }
    if (method == "Page.captureScreenshot"_s) {
        captureScreenshotHaiku(session, *page, parameters, WTF::move(completion));
        return;
    }
    if (method == "Input.dispatchMouseEvent"_s) {
        dispatchMouseEventHaiku(session, *page, parameters, WTF::move(completion));
        return;
    }
    if (method == "Input.dispatchTouchEvent"_s) {
        dispatchTouchEventHaiku(session, *page, parameters, WTF::move(completion));
        return;
    }
    if (method == "Input.dispatchKeyEvent"_s) {
        dispatchKeyEventHaiku(*page, parameters, WTF::move(completion));
        return;
    }
    if (method == "Input.insertText"_s || method == "Input.imeSetComposition"_s) {
        auto text = parameters->getString("text"_s);
        if (!text.isEmpty())
            page->executeEditCommand("InsertText"_s, text);
        whenInputHandledHaiku(Ref { *page }, WTF::move(completion));
        return;
    }
    if (method == "Page.getFrameTree"_s) {
        session->command("Page.getResourceTree"_s, JSON::Object::create(), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                completion(makeUnexpected(answer.error()->toJSONString()));
                return;
            }
            RefPtr tree = answer.value()->getObject("frameTree"_s);
            Ref result = JSON::Object::create();
            result->setObject("frameTree"_s, tree ? frameTreeHaiku(*tree) : JSON::Object::create());
            completion(result->toJSONString());
        });
        return;
    }
    if (method == "Page.bringToFront"_s) {
        RefPtr tab = session->targetId().isEmpty() ? context.getTab(session->tab()) : nullptr;
        if (!tab) {
            completion(makeUnexpected(protocolErrorHaiku(session->targetId().isEmpty() ? navigatedOrClosedHaiku : "Not a tab"_s)));
            return;
        }
        tab->activate([completion = WTF::move(completion)](std::expected<void, WebExtensionError>&&) mutable {
            emptyAnswerHaiku(WTF::move(completion));
        });
        return;
    }
    if (method == "Page.close"_s) {
        RefPtr tab = session->targetId().isEmpty() ? context.getTab(session->tab()) : nullptr;
        if (!tab) {
            completion(makeUnexpected(protocolErrorHaiku("Not a tab"_s)));
            return;
        }
        tab->close([completion = WTF::move(completion)](std::expected<void, WebExtensionError>&&) mutable {
            emptyAnswerHaiku(WTF::move(completion));
        });
        return;
    }
    if (method == "Page.handleJavaScriptDialog"_s) {
        // The oldest dialog the page is showing: its window closes with the answer.
        if (session->dialogs.isEmpty()) {
            completion(makeUnexpected(protocolErrorHaiku("No dialog is showing"_s)));
            return;
        }
        auto answer = WTF::move(session->dialogs.first().second);
        session->dialogs.removeAt(0);
        auto accept = parameters->getBoolean("accept"_s);
        if (!accept) {
            completion(makeUnexpected(protocolErrorHaiku("Invalid parameters"_s, -32602)));
            return;
        }
        if (answer)
            answer(*accept, parameters->getString("promptText"_s));
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    if (method == "Browser.getVersion"_s) {
        Ref result = JSON::Object::create();
        result->setString("protocolVersion"_s, "1.3"_s);
        result->setString("product"_s, "Summit"_s);
        result->setString("revision"_s, emptyString());
        result->setString("userAgent"_s, page->userAgent());
        result->setString("jsVersion"_s, emptyString());
        completion(result->toJSONString());
        return;
    }
    if (method == "Page.navigate"_s) {
        // The Web Inspector has no such command; the page loads the address as typed into the browser.
        URL url { parameters->getString("url"_s) };
        if (!url.isValid() || url.protocolIsJavaScript()) {
            completion(makeUnexpected(protocolErrorHaiku("Cannot navigate to invalid URL"_s)));
            return;
        }
        page->loadRequest(WebCore::ResourceRequest { WTF::move(url) });
        Ref result = JSON::Object::create();
        result->setString("frameId"_s, emptyString());
        result->setString("loaderId"_s, emptyString());
        completion(result->toJSONString());
        return;
    }
    if (method == "Page.reload"_s) {
        // scriptToEvaluateOnLoad: once, in the next document, as the bootstrap script.
        auto script = parameters->getString("scriptToEvaluateOnLoad"_s);
        OptionSet<WebCore::ReloadOption> options;
        if (parameters->getBoolean("ignoreCache"_s).value_or(false))
            options.add(WebCore::ReloadOption::FromOrigin);
        if (!script.isEmpty()) {
            ensurePageAgentHaiku(session);
            Ref bootstrap = JSON::Object::create();
            bootstrap->setString("source"_s, script);
            session->send("Page.setBootstrapScript"_s, WTF::move(bootstrap));
            // Back to the session's own once the document has its script.
            RunLoop::mainSingleton().dispatchAfter(1_s, [session] {
                if (session->hasSticky("bootstrap"_s))
                    session->updateBootstrapScript();
                else if (session->page()) {
                    Ref reset = JSON::Object::create();
                    reset->setString("source"_s, emptyString());
                    session->send("Page.setBootstrapScript"_s, WTF::move(reset));
                }
            });
        }
        page->reload(options);
        emptyAnswerHaiku(WTF::move(completion));
        return;
    }
    if (targetCommandHaiku(context, session, *page, method, parameters, completion)
        || emulationCommandHaiku(session, *page, method, parameters, completion)
        || networkCommandHaiku(session, *page, method, parameters, completion)
        || domCommandHaiku(session, *page, method, parameters, completion)
        || runtimeCommandHaiku(session, *page, method, parameters, completion)
        || pageCommandHaiku(session, *page, method, parameters, completion))
        return;
    // The rest: the Web Inspector's own command of that name, which many are.
    session->command(method, WTF::move(parameters), [completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
        answerHaiku(completion, WTF::move(answer));
    });
}

// The extension's own background page as a target ("background-ID"), and
// other extensions' (listed, not attachable), as Chrome's getTargets lists
// background pages.
static String backgroundTargetIdHaiku(const WebExtensionContext& context)
{
    return makeString("background-"_s, context.uniqueIdentifier());
}

void WebExtensionContext::debuggerHaiku(const String& method, const String& argumentsJSON, DebuggerCompletionHaiku&& completion)
{
    auto apiName = makeString("debugger."_s, method, "()"_s);
    if (!hasPermission("debugger"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no debugger permission"_s));
        return;
    }
    RefPtr arguments = JSON::Value::parseJSON(argumentsJSON);
    RefPtr object = arguments ? arguments->asObject() : nullptr;
    if (!object) {
        completion(toWebExtensionError(apiName, nullString(), "an object is expected"_s));
        return;
    }

    if (method == "getTargets"_s) {
        Ref targets = JSON::Array::create();
        Vector<std::pair<Ref<JSON::Object>, String>> needIcons;
        for (Ref tab : openTabs()) {
            Ref target = JSON::Object::create();
            target->setString("id"_s, makeString("tab-"_s, tab->identifier().toUInt64()));
            target->setString("type"_s, "page"_s);
            target->setString("title"_s, tab->title());
            target->setString("url"_s, tab->url().string());
            target->setDouble("tabId"_s, toWebAPI(tab->identifier()));
            target->setBoolean("attached"_s, !!debuggerSessionHaiku(tab->identifier()));
            if (isURLForThisExtension(tab->url()))
                target->setString("extensionId"_s, uniqueIdentifier());
            if (tab->url().protocolIsInHTTPFamily())
                needIcons.append({ target.copyRef(), tab->url().string() });
            targets->pushObject(WTF::move(target));
        }
        if (RefPtr controller = extensionController()) {
            for (Ref context : controller->extensionContexts()) {
                RefPtr background = context->backgroundWebView();
                if (!background || background->isClosed())
                    continue;
                Ref target = JSON::Object::create();
                auto targetId = backgroundTargetIdHaiku(context);
                target->setString("id"_s, targetId);
                target->setString("type"_s, "background_page"_s);
                target->setString("title"_s, protect(context->extension())->displayName());
                target->setString("url"_s, background->currentURL());
                target->setString("extensionId"_s, context->uniqueIdentifier());
                target->setBoolean("attached"_s, !!debuggerSessionHaiku(targetId));
                targets->pushObject(WTF::move(target));
            }
        }
        if (needIcons.isEmpty()) {
            completion(targets->toJSONString());
            return;
        }
        // faviconUrl: the icon the browser shows for the page (a data: address).
        auto aggregator = MainRunLoopCallbackAggregator::create([targets, completion = WTF::move(completion)]() mutable {
            completion(targets->toJSONString());
        });
        for (auto& [target, pageURL] : needIcons) {
            BMessage message(B_WEBKIT_BROWSER_COMMAND);
            if (message.AddUInt32("command", B_WEBKIT_BROWSER_FAVICON) != B_OK || message.AddString("page_url", makeUTF8CString(pageURL).legacyCStringPointer()) != B_OK
                || message.AddInt32("size", 32) != B_OK)
                continue;
            sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [target = target.copyRef(), aggregator](std::expected<String, WebExtensionError>&& result) {
                RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
                RefPtr answer = value ? value->asObject() : nullptr;
                auto dataURL = answer ? answer->getString("dataURL"_s) : String();
                if (dataURL.startsWith("data:image/"_s))
                    target->setString("faviconUrl"_s, dataURL);
            });
        }
        return;
    }

    RefPtr target = object->getObject("target"_s);
    if (!target) {
        completion(toWebExtensionError(apiName, "target"_s, "an object is expected"_s));
        return;
    }
    // A background page by its targetId: the extension's own only (Chrome's
    // rule for other extensions' pages).
    auto targetId = target->getString("targetId"_s);
    RefPtr<WebExtensionDebuggerSessionHaiku> session;
    std::optional<WebExtensionTabIdentifier> tabIdentifier;
    if (targetId.startsWith("background-"_s)) {
        if (targetId != backgroundTargetIdHaiku(*this)) {
            completion(makeUnexpected("Cannot access a chrome-extension:// URL of different extension"_s));
            return;
        }
        session = debuggerSessionHaiku(targetId);
    } else {
        String error;
        tabIdentifier = debuggeeTabHaiku(*target, error);
        if (!tabIdentifier) {
            completion(makeUnexpected(error));
            return;
        }
        session = debuggerSessionHaiku(*tabIdentifier);
    }
    auto notAttached = [&] {
        if (!tabIdentifier)
            return makeString("Debugger is not attached to the target with id: "_s, targetId, "."_s);
        return makeString("Debugger is not attached to the tab with id: "_s, tabIdentifier->toUInt64(), "."_s);
    };

    if (method == "attach"_s) {
        auto version = object->getString("requiredVersion"_s);
        // The protocol's version is 1.3; Chrome accepts any 1.x up to it.
        if (!version.isEmpty() && !version.startsWith("1."_s)) {
            completion(makeUnexpected(makeString("Requested protocol version is not supported: "_s, version, "."_s)));
            return;
        }
        if (session) {
            completion(makeUnexpected(tabIdentifier ? makeString("Another debugger is already attached to the tab with id: "_s, tabIdentifier->toUInt64(), "."_s)
                : makeString("Another debugger is already attached to the target with id: "_s, targetId, "."_s)));
            return;
        }
        if (!tabIdentifier) {
            RefPtr background = backgroundWebView();
            if (!background || background->isClosed()) {
                completion(makeUnexpected("No target with given id found."_s));
                return;
            }
            Ref newSession = WebExtensionDebuggerSessionHaiku::create(*this, WebExtensionTabConstants::NoneIdentifier, *background, targetId);
            debuggerSessionsHaiku().append(newSession);
            newSession->connect();
            completion(String { "null"_s });
            return;
        }
        RefPtr tab = getTab(*tabIdentifier);
        RefPtr page = tab ? tab->nativePage() : nullptr;
        if (!tab || !tab->isOpen() || !page || page->isClosed()) {
            completion(makeUnexpected(makeString("No tab with given id "_s, tabIdentifier->toUInt64(), "."_s)));
            return;
        }
        String error;
        if (!canDebugTabHaiku(*this, *tab, error)) {
            completion(makeUnexpected(error));
            return;
        }
        Ref newSession = WebExtensionDebuggerSessionHaiku::create(*this, *tabIdentifier, *page);
        debuggerSessionsHaiku().append(newSession);
        newSession->connect();
        completion(String { "null"_s });
        return;
    }

    if (!session || session->context() != this) {
        completion(makeUnexpected(notAttached()));
        return;
    }
    if (method == "detach"_s) {
        removeDebuggerSessionHaiku(*session);
        completion(String { "null"_s });
        return;
    }
    if (method == "sendCommand"_s) {
        auto command = object->getString("method"_s);
        RefPtr parameters = object->getObject("params"_s);
        if (command.isEmpty()) {
            completion(toWebExtensionError(apiName, "method"_s, "a string is expected"_s));
            return;
        }
        if (!session->page()) {
            // The tab's page is gone: the session ends as Chrome ends it.
            removeDebuggerSessionHaiku(*session);
            completion(makeUnexpected(notAttached()));
            return;
        }
        // Flat sessions: a worker's, or the page's own (Target.attachToTarget).
        auto sessionId = target->getString("sessionId"_s);
        if (!sessionId.isEmpty() && !session->pageSessions.contains(sessionId)) {
            auto* worker = session->workerForSession(sessionId);
            if (!worker) {
                completion(makeUnexpected(protocolErrorHaiku(makeString("No session with given id: "_s, sessionId))));
                return;
            }
            workerCommandHaiku(session.releaseNonNull(), String { worker->workerId }, command, parameters ? parameters.releaseNonNull() : JSON::Object::create(), WTF::move(completion));
            return;
        }
        sendCommandHaiku(*this, session.releaseNonNull(), command, parameters ? parameters.releaseNonNull() : JSON::Object::create(), WTF::move(completion));
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

void WebExtensionContext::debuggerTabClosedHaiku(WebExtensionTabIdentifier tab)
{
    RefPtr session = debuggerSessionHaiku(tab);
    if (!session)
        return;
    RefPtr context = session->context();
    Ref source = session->debuggee();
    removeDebuggerSessionHaiku(*session);
    if (!context)
        return;
    Ref arguments = JSON::Array::create();
    arguments->pushObject(WTF::move(source));
    arguments->pushString("target_closed"_s);
    fireDebuggerEventHaiku(*context, WebExtensionEventListenerType::DebuggerOnDetachHaiku, WTF::move(arguments));
}

void WebExtensionContext::detachDebuggersHaiku()
{
    Vector<Ref<WebExtensionDebuggerSessionHaiku>> mine;
    for (auto& session : debuggerSessionsHaiku()) {
        if (session->context() == this || !session->context())
            mine.append(session);
    }
    for (auto& session : mine)
        removeDebuggerSessionHaiku(session);
}

// ---- JavaScript dialogs ----

static RefPtr<WebExtensionDebuggerSessionHaiku> debuggerSessionForPageHaiku(WebPageProxy& page)
{
    for (auto& session : debuggerSessionsHaiku()) {
        if (session->page().get() == &page)
            return session.ptr();
    }
    return nullptr;
}

void debuggerJavaScriptDialogOpeningHaiku(WebPageProxy& page, uint64_t dialog, const String& type, const String& message, const String& defaultPrompt,
    const String& url, Function<void(bool, const String&)>&& answer)
{
    RefPtr session = debuggerSessionForPageHaiku(page);
    if (!session)
        return;
    session->dialogs.append({ dialog, WTF::move(answer) });
    RefPtr context = session->context();
    if (!context || !session->pageEnabled)
        return;
    Ref parameters = JSON::Object::create();
    parameters->setString("url"_s, url);
    parameters->setString("frameId"_s, emptyString());
    parameters->setString("message"_s, message);
    parameters->setString("type"_s, type);
    parameters->setBoolean("hasBrowserHandler"_s, true);
    parameters->setString("defaultPrompt"_s, defaultPrompt);
    Ref arguments = JSON::Array::create();
    arguments->pushObject(session->debuggee());
    arguments->pushString("Page.javascriptDialogOpening"_s);
    arguments->pushObject(WTF::move(parameters));
    fireDebuggerEventHaiku(*context, WebExtensionEventListenerType::DebuggerOnEventHaiku, WTF::move(arguments));
}

void debuggerJavaScriptDialogClosedHaiku(WebPageProxy& page, uint64_t dialog, bool accepted, const String& userInput)
{
    RefPtr session = debuggerSessionForPageHaiku(page);
    if (!session)
        return;
    bool known = session->dialogs.removeFirstMatching([&](auto& entry) { return entry.first == dialog; });
    UNUSED_PARAM(known);
    RefPtr context = session->context();
    if (!context || !session->pageEnabled)
        return;
    Ref parameters = JSON::Object::create();
    parameters->setBoolean("result"_s, accepted);
    parameters->setString("userInput"_s, userInput);
    parameters->setString("frameId"_s, emptyString());
    Ref arguments = JSON::Array::create();
    arguments->pushObject(session->debuggee());
    arguments->pushString("Page.javascriptDialogClosed"_s);
    arguments->pushObject(WTF::move(parameters));
    fireDebuggerEventHaiku(*context, WebExtensionEventListenerType::DebuggerOnEventHaiku, WTF::move(arguments));
}

// ---- The developer tools' own sessions (devtools.inspectedWindow) ----

class DevToolsInspectorHaiku final : public RefCountedAndCanMakeWeakPtr<DevToolsInspectorHaiku> {
public:
    static Ref<DevToolsInspectorHaiku> create(WebExtensionContext& context, WebPageProxy& page)
    {
        return adoptRef(*new DevToolsInspectorHaiku(context, page));
    }

    ~DevToolsInspectorHaiku()
    {
        m_session->observer = nullptr;
        m_session->disconnect();
    }

    WebExtensionDebuggerSessionHaiku& session() { return m_session; }

    // The page's execution contexts, newest last (a frame's main world and
    // content worlds); those of documents gone fail when used.
    struct ExecutionContext {
        int id { 0 };
        String type;
        String name;
        String frameId;
    };
    Vector<ExecutionContext> contexts;
    bool clearInjectedScriptOnLoad { false };

private:
    DevToolsInspectorHaiku(WebExtensionContext& context, WebPageProxy& page)
        : m_session(WebExtensionDebuggerSessionHaiku::create(context, WebExtensionTabConstants::NoneIdentifier, page))
    {
        m_session->quiet = true;
        m_session->observer = [weakThis = WeakPtr { *this }](const String& method, JSON::Object& parameters) {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->observe(method, parameters);
        };
        // Enabled in each new target of the page too.
        m_session->pageEnabled = true;
        m_session->runtimeEnabled = true;
        m_session->connect();
        m_session->send("Page.enable"_s);
        m_session->send("Runtime.enable"_s);
    }

    void observe(const String& method, JSON::Object& parameters)
    {
        if (method == "Runtime.executionContextCreated"_s) {
            RefPtr description = parameters.getObject("context"_s);
            auto identifier = description ? description->getInteger("id"_s) : std::nullopt;
            if (!identifier)
                return;
            if (contexts.size() >= 256)
                contexts.removeAt(0);
            contexts.append({ *identifier, description->getString("type"_s), description->getString("name"_s), description->getString("frameId"_s) });
            return;
        }
        if (method == "Target.didCommitProvisionalTarget"_s) {
            contexts.clear();
            return;
        }
        if (method == "Page.loadEventFired"_s && clearInjectedScriptOnLoad) {
            // reload's injectedScript is for that load only.
            clearInjectedScriptOnLoad = false;
            m_session->clearSticky("injected-script"_s);
        }
    }

    Ref<WebExtensionDebuggerSessionHaiku> m_session;
};

static HashMap<uint64_t, Ref<DevToolsInspectorHaiku>>& devToolsInspectorsHaiku()
{
    static NeverDestroyed<HashMap<uint64_t, Ref<DevToolsInspectorHaiku>>> inspectors;
    return inspectors;
}

static Ref<DevToolsInspectorHaiku> devToolsInspectorHaiku(WebExtensionContext& context, uint64_t tools, WebPageProxy& inspected)
{
    auto& inspectors = devToolsInspectorsHaiku();
    auto found = inspectors.find(tools);
    if (found != inspectors.end()) {
        if (found->value->session().page() == &inspected)
            return found->value;
        inspectors.remove(found);
    }
    Ref inspector = DevToolsInspectorHaiku::create(context, inspected);
    inspectors.set(tools, inspector);
    return inspector;
}

void devToolsInspectorCommandHaiku(WebExtensionContext& context, uint64_t tools, WebPageProxy& inspected, const String& method, Ref<JSON::Object>&& parameters,
    CompletionHandler<void(DevToolsInspectorAnswerHaiku&&)>&& completion)
{
    Ref inspector = devToolsInspectorHaiku(context, tools, inspected);
    inspector->session().command(method, WTF::move(parameters), [inspector, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
        if (!answer) {
            auto message = answer.error()->getString("message"_s);
            completion(makeUnexpected(message.isEmpty() ? String { navigatedOrClosedHaiku } : message));
            return;
        }
        completion(WTF::move(answer.value()));
    });
}

static String devToolsExceptionInfoHaiku(ASCIILiteral code, const String& description)
{
    Ref information = JSON::Object::create();
    information->setBoolean("isError"_s, true);
    information->setString("code"_s, code);
    information->setString("description"_s, description);
    information->setArray("details"_s, JSON::Array::create());
    Ref answer = JSON::Object::create();
    answer->setObject("exceptionInfo"_s, WTF::move(information));
    return answer->toJSONString();
}

// The frame of a resource tree whose address is url (empty: the main frame).
static String devToolsFrameHaiku(JSON::Object& tree, const String& url)
{
    RefPtr frame = tree.getObject("frame"_s);
    if (frame && (url.isEmpty() || frame->getString("url"_s) == url))
        return frame->getString("id"_s);
    if (RefPtr children = tree.getArray("childFrames"_s)) {
        for (Ref child : *children) {
            RefPtr childTree = child->asObject();
            auto found = childTree ? devToolsFrameHaiku(*childTree, url) : String();
            if (!found.isEmpty())
                return found;
        }
    }
    return { };
}

static void devToolsEvaluateInHaiku(Ref<DevToolsInspectorHaiku> inspector, const String& expression, Vector<int>&& candidates, CompletionHandler<void(String&&)>&& completion)
{
    if (candidates.isEmpty()) {
        completion(devToolsExceptionInfoHaiku("E_NOTFOUND"_s, "The frame has no such script context (it has navigated, or the extension's content scripts have not run in it)"_s));
        return;
    }
    int contextId = candidates.takeLast();
    Ref evaluate = JSON::Object::create();
    evaluate->setString("expression"_s, expression);
    evaluate->setInteger("contextId"_s, contextId);
    evaluate->setString("objectGroup"_s, "summit-devtools"_s);
    evaluate->setBoolean("returnByValue"_s, true);
    inspector->session().command("Runtime.evaluate"_s, WTF::move(evaluate),
        [inspector, expression, candidates = WTF::move(candidates), completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            if (!answer) {
                // An execution context of a document gone: the one before it.
                auto message = answer.error()->getString("message"_s);
                if (message.contains("execution context"_s) || message.contains("injected script"_s)) {
                    devToolsEvaluateInHaiku(WTF::move(inspector), expression, WTF::move(candidates), WTF::move(completion));
                    return;
                }
                completion(devToolsExceptionInfoHaiku("E_FAILED"_s, message));
                return;
            }
            RefPtr result = answer.value()->getObject("result"_s);
            Ref reply = JSON::Object::create();
            if (answer.value()->getBoolean("wasThrown"_s).value_or(false)) {
                Ref information = JSON::Object::create();
                information->setBoolean("isException"_s, true);
                information->setString("value"_s, result ? result->getString("description"_s) : String());
                reply->setObject("exceptionInfo"_s, WTF::move(information));
            } else {
                RefPtr value = result ? result->getValue("value"_s) : nullptr;
                reply->setValue("result"_s, value ? value.releaseNonNull() : JSON::Value::null());
            }
            completion(reply->toJSONString());
        });
}

void devToolsInspectorEvaluateHaiku(WebExtensionContext& context, uint64_t tools, WebPageProxy& inspected, const String& expression, const String& worldName,
    const String& frameURL, CompletionHandler<void(String&&)>&& completion)
{
    Ref inspector = devToolsInspectorHaiku(context, tools, inspected);
    inspector->session().command("Page.getResourceTree"_s, JSON::Object::create(),
        [inspector, expression, worldName, frameURL, completion = WTF::move(completion)](WebExtensionDebuggerSessionHaiku::Answer&& answer) mutable {
            RefPtr tree = answer ? answer.value()->getObject("frameTree"_s) : nullptr;
            auto frameId = tree ? devToolsFrameHaiku(*tree, frameURL) : String();
            if (frameId.isEmpty()) {
                completion(devToolsExceptionInfoHaiku("E_NOTFOUND"_s, frameURL.isEmpty() ? "The inspected page has no frame"_s : makeString("No frame has the address "_s, frameURL)));
                return;
            }
            // The newest context of that world in the frame is tried first.
            Vector<int> candidates;
            for (auto& entry : inspector->contexts) {
                if (entry.frameId != frameId)
                    continue;
                if (worldName.isEmpty() ? entry.type == "normal"_s : entry.name == worldName)
                    candidates.append(entry.id);
            }
            devToolsEvaluateInHaiku(WTF::move(inspector), expression, WTF::move(candidates), WTF::move(completion));
        });
}

void devToolsInspectorPrepareReloadHaiku(WebExtensionContext& context, uint64_t tools, WebPageProxy& inspected, const String& userAgent, const String& injectedScript)
{
    if (userAgent.isNull() && injectedScript.isEmpty())
        return;
    Ref inspector = devToolsInspectorHaiku(context, tools, inspected);
    auto& session = inspector->session();
    if (!userAgent.isNull()) {
        // Chrome keeps it while its tools are open, for requests and navigator.userAgent.
        if (userAgent.isEmpty())
            session.clearSticky("user-agent"_s);
        else {
            Ref override = JSON::Object::create();
            override->setString("value"_s, userAgent);
            session.setSticky("user-agent"_s, "Page.overrideUserAgent"_s, WTF::move(override), "Page.overrideUserAgent"_s, JSON::Object::create());
        }
    }
    if (!injectedScript.isEmpty()) {
        Ref bootstrap = JSON::Object::create();
        bootstrap->setString("source"_s, injectedScript);
        Ref reset = JSON::Object::create();
        reset->setString("source"_s, emptyString());
        session.setSticky("injected-script"_s, "Page.setBootstrapScript"_s, WTF::move(bootstrap), "Page.setBootstrapScript"_s, WTF::move(reset));
        inspector->clearInjectedScriptOnLoad = true;
    }
}

void devToolsInspectorClosedHaiku(uint64_t tools)
{
    devToolsInspectorsHaiku().remove(tools);
}

// ---- runtime.getContexts ----

void WebExtensionContext::runtimeGetContextsHaiku(const String& filterJSON, DebuggerCompletionHaiku&& completion)
{
    static constexpr auto apiName = "runtime.getContexts()"_s;
    RefPtr filterValue = JSON::Value::parseJSON(filterJSON);
    RefPtr filter = filterValue ? filterValue->asObject() : nullptr;
    if (!filter) {
        completion(toWebExtensionError(apiName, "filter"_s, "an object is expected"_s));
        return;
    }
    // The filter's lists: a context matches when each list given holds its
    // value (checked per frame below).
    // The pages of the extension, then each one's frames that are the
    // extension's (an extension page in an iframe of another is a context
    // too), with the document identifiers sender.documentId and
    // runtime.getDocumentId() give: the frames come from the web processes.
    struct Candidate {
        Ref<WebPageProxy> page;
        ASCIILiteral type;
        double tabId;
        double windowId;
        bool isPrivate;
    };
    Vector<Candidate> candidates;
    HashSet<WebPageProxyIdentifier> seen;
    auto add = [&](WebPageProxy& page, ASCIILiteral type, double tabId, double windowId, bool isPrivate) {
        if (page.isClosed() || !seen.add(page.identifier()).isNewEntry)
            return;
        candidates.append({ page, type, tabId, windowId, isPrivate });
    };

    if (m_backgroundWebView)
        add(*m_backgroundWebView, "BACKGROUND"_s, -1, -1, false);
#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    if (m_offscreenWebView)
        add(*m_offscreenWebView, "OFFSCREEN_DOCUMENT"_s, -1, -1, false);
#endif
    for (auto entry : m_popupPageActionMap) {
        RefPtr tab = entry.value->tab();
        RefPtr window = tab ? tab->window() : entry.value->window();
        add(entry.key, "POPUP"_s, tab ? toWebAPI(tab->identifier()) : -1, window ? toWebAPI(window->identifier()) : -1, tab && tab->isPrivate());
    }
    RefPtr controller = extensionController();
    if (controller) {
        for (Ref page : controller->allPages()) {
            URL url { page->currentURL() };
            if (url.isEmpty())
                url = page->pageLoadState().pendingAPIRequestURL();
            if (!isURLForThisExtension(url))
                continue;
            if (RefPtr tab = getTab(page->identifier(), std::nullopt, IncludeExtensionViews::Yes)) {
                RefPtr window = tab->window();
                add(page, "TAB"_s, toWebAPI(tab->identifier()), window ? toWebAPI(window->identifier()) : -1, tab->isPrivate());
                continue;
            }
            // An extension view the browser shows beside its tabs: the
            // sidebar, in the window that shows it.
            double windowId = -1;
#if PLATFORM(HAIKU)
            auto* client = static_cast<WebView*>(page->pageClient());
            BLooper* looper = nullptr;
            if (client && client->page() == page.ptr())
                client->nativeView().Target(&looper);
            if (looper) {
                BMessenger nativeWindow(looper);
                for (auto& entry : controller->nativeBrowserTabs()->windows()) {
                    if (entry.messenger != nativeWindow)
                        continue;
                    for (Ref window : openWindows()) {
                        if (window->nativeWindowIdentifier() == entry.identifier)
                            windowId = toWebAPI(window->identifier());
                    }
                }
            }
#endif
            add(page, m_devToolsPagesHaiku.contains(page.get()) ? "DEVELOPER_TOOLS"_s : "SIDE_PANEL"_s, -1, windowId, false);
        }
    }

    struct Results : RefCounted<Results> {
        Vector<Ref<JSON::Array>> contexts;
        size_t pending { 0 };
        DebuggerCompletionHaiku completion;
    };
    Ref results = adoptRef(*new Results);
    results->completion = WTF::move(completion);
    results->pending = candidates.size() + 1;
    for (size_t i = 0; i < candidates.size(); ++i)
        results->contexts.append(JSON::Array::create());
    auto finish = [](Results& results) {
        if (--results.pending)
            return;
        Ref all = JSON::Array::create();
        for (auto& list : results.contexts) {
            for (Ref context : list.get())
                all->pushValue(WTF::move(context));
        }
        results.completion(all->toJSONString());
    };
    auto filterJSONCopy = filter->toJSONString();
    bool backgroundIsWorker = protect(extension())->backgroundContentIsServiceWorker();
    for (size_t i = 0; i < candidates.size(); ++i) {
        auto& candidate = candidates[i];
        Ref page = candidate.page;
        // A service worker is not a document: as in Chrome, its context has
        // frameId -1 and no documentId, documentUrl or documentOrigin.
        bool isWorker = backgroundIsWorker && candidate.type == "BACKGROUND"_s;
        page->getAllFrames([this, protectedThis = Ref { *this }, results, i, finish, filterJSON = filterJSONCopy, type = candidate.type, tabId = candidate.tabId, isWorker,
            windowId = candidate.windowId, isPrivate = candidate.isPrivate, pageIdentifier = page->identifier(), pageURL = page->currentURL()](std::optional<FrameTreeNodeData>&& tree) mutable {
            RefPtr filterValue = JSON::Value::parseJSON(filterJSON);
            RefPtr filter = filterValue ? filterValue->asObject() : nullptr;
            auto matchesString = [&](ASCIILiteral key, const String& value) {
                RefPtr list = filter ? filter->getArray(key) : nullptr;
                if (!list)
                    return true;
                for (Ref item : *list) {
                    if (item->asString() == value)
                        return true;
                }
                return false;
            };
            auto matchesNumber = [&](ASCIILiteral key, double value) {
                RefPtr list = filter ? filter->getArray(key) : nullptr;
                if (!list)
                    return true;
                for (Ref item : *list) {
                    if (item->asDouble() == value)
                        return true;
                }
                return false;
            };
            auto incognito = filter ? filter->getBoolean("incognito"_s) : std::nullopt;
            Ref contexts = results->contexts[i];
            auto addContext = [&](const URL& documentURL, double frameId, const String& documentId, const String& contextId) {
                String origin = documentURL.isValid() ? WebCore::SecurityOriginData::fromURL(documentURL).toString() : String();
                if (!matchesString("contextTypes"_s, String { type }) || !matchesString("contextIds"_s, contextId) || !matchesNumber("tabIds"_s, tabId)
                    || !matchesNumber("windowIds"_s, windowId) || !matchesString("documentIds"_s, documentId) || !matchesNumber("frameIds"_s, frameId)
                    || !matchesString("documentUrls"_s, documentURL.string()) || !matchesString("documentOrigins"_s, origin) || (incognito && *incognito != isPrivate))
                    return;
                Ref context = JSON::Object::create();
                context->setString("contextType"_s, type);
                context->setString("contextId"_s, contextId);
                context->setDouble("tabId"_s, tabId);
                context->setDouble("windowId"_s, windowId);
                if (!documentId.isEmpty())
                    context->setString("documentId"_s, documentId);
                context->setDouble("frameId"_s, frameId);
                if (!documentURL.isEmpty()) {
                    context->setString("documentUrl"_s, documentURL.string());
                    context->setString("documentOrigin"_s, origin);
                }
                context->setBoolean("incognito"_s, isPrivate);
                contexts->pushObject(WTF::move(context));
            };
            if (isWorker) {
                addContext(URL { }, -1, String(), makeString("summit-context-"_s, pageIdentifier.toUInt64()));
                finish(results.get());
                return;
            }
            if (!tree) {
                // The web process did not answer (it is gone or starting): the page, without its document.
                addContext(URL { pageURL }, 0, String(), makeString("summit-context-"_s, pageIdentifier.toUInt64()));
                finish(results.get());
                return;
            }
            auto visit = [&](auto&& self, const FrameTreeNodeData& node, bool root) -> void {
                URL url = node.info.request.url();
                if (root || isURLForThisExtension(url)) {
                    double frameId = root ? toWebAPI(WebExtensionFrameConstants::MainFrameIdentifier) : toWebAPI(toWebExtensionFrameIdentifier(std::optional { node.info.frameID }));
                    auto documentId = node.info.documentID ? node.info.documentID->object().toString() : String();
                    auto contextId = root ? makeString("summit-context-"_s, pageIdentifier.toUInt64())
                        : makeString("summit-context-"_s, pageIdentifier.toUInt64(), '-', node.info.frameID.toUInt64());
                    addContext(root && url.isEmpty() ? URL { pageURL } : url, frameId, documentId, contextId);
                }
                for (auto& child : node.children)
                    self(self, child, false);
            };
            visit(visit, *tree, true);
            finish(results.get());
        });
    }
    finish(results.get());
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

