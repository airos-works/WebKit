/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// BWebKitView's embedding interfaces (WebKitEmbedding.h): user scripts,
// script messages with replies, script evaluation and URL scheme handlers.

#include "config.h"
#include "FrameInfoHaiku.h"
#include "WebKitView.h"

#include "APIArray.h"
#include "APIData.h"
#include "APIContentWorld.h"
#include "APIDictionary.h"
#include "APIFrameInfo.h"
#include "APIHTTPCookieStore.h"
#include "APINumber.h"
#include "APIPageConfiguration.h"
#include "APIString.h"
#include "APIUserScript.h"
#include "APIUserStyleSheet.h"
#include "ContentAsStringIncludesChildFrames.h"
#include "FrameInfoData.h"
#include "InjectUserScriptImmediately.h"
#include "JavaScriptEvaluationResult.h"
#include "PageLoadState.h"
#include "RunJavaScriptParameters.h"
#include "WebBackForwardList.h"
#include "WebPageProxy.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "ProcessTerminationReason.h"
#include "WebPageMessages.h"
#include "PrintInfo.h"
#include "WebFrameProxy.h"
#include <WebCore/SharedMemory.h>
#include "WebScriptMessageHandler.h"
#include "WebURLSchemeHandler.h"
#include "WebURLSchemeTask.h"
#include "WebUserContentControllerProxy.h"
#include "EmbeddingHaiku.h"
#include "WebViewPrivate.h"
#include "WebViewStateHaiku.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataType.h"
#include <Message.h>
#include <WebCore/Cookie.h>
#include <WebCore/ExceptionDetails.h>
#include <WebCore/ForcedAccessibilityValue.h>
#include <WebCore/FormData.h>
#include <WebCore/HTTPParsers.h>
#include <WebCore/MIMETypeRegistry.h>
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceResponse.h>
#include <WebCore/RunJavaScriptParameters.h>
#include <WebCore/SecurityOrigin.h>
#include <WebCore/ShareData.h>
#include <WebCore/SharedBuffer.h>
#include <WebCore/UserScript.h>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/URLParser.h>
#include <wtf/WallTime.h>
#include <wtf/text/StringBuilder.h>

using namespace WebKit;
using namespace WebCore;

namespace {

using ScriptReplyHaiku = CompletionHandler<void(std::expected<JavaScriptEvaluationResult, String>&&)>;

std::string copyTextHaiku(const char* text)
{
    return text ? std::string(text) : std::string();
}

String stringHaiku(const std::string& text)
{
    return String::fromUTF8WithLatin1Fallback(std::span<const char> { text.data(), text.size() });
}

// Main thread only: the page of a live view, or null.
WebPageProxy* pageHaiku(const std::shared_ptr<WebViewStateHaiku>& state)
{
    if (state->closed || !state->client)
        return nullptr;
    return state->client->page();
}

BMessenger viewOfStateHaiku(const std::shared_ptr<WebViewStateHaiku>& state)
{
    std::lock_guard guard(state->mutex);
    return state->view;
}

// The native view showing a page. Every page client of this port is a WebView;
// pages opened by window.open() share their opener's scripts and handlers, so
// a message names the view it came from rather than the one that registered.
BMessenger viewOfPageHaiku(WebPageProxy& page)
{
    if (auto* client = page.pageClient())
        return static_cast<WebView*>(client)->nativeView();
    return BMessenger();
}

void addStringHaiku(BMessage& message, const char* name, const String& text)
{
    auto utf8 = makeUTF8CString(text);
    // CString::data() is char8_t in this WebKit; BMessage takes char.
    const char* characters = utf8.legacyCStringPointer();
    message.AddString(name, characters ? characters : "");
}

// Converted values may be cyclic; anything deeper than this becomes null.
constexpr unsigned maximumJSONDepthHaiku = 256;

Ref<JSON::Value> jsonFromAPIHaiku(API::Object* object, unsigned depth)
{
    if (!object || depth > maximumJSONDepthHaiku)
        return JSON::Value::null();
    switch (object->type()) {
    case API::Object::Type::String:
        return JSON::Value::create(downcast<API::String>(*object).string());
    case API::Object::Type::Boolean:
        return JSON::Value::create(downcast<API::Boolean>(*object).value());
    case API::Object::Type::Double: {
        double value = downcast<API::Double>(*object).value();
        return std::isfinite(value) ? JSON::Value::create(value) : JSON::Value::null();
    }
    case API::Object::Type::UInt64:
        return JSON::Value::create(static_cast<double>(downcast<API::UInt64>(*object).value()));
    case API::Object::Type::Int64:
        return JSON::Value::create(static_cast<double>(downcast<API::Int64>(*object).value()));
    case API::Object::Type::Array: {
        auto array = JSON::Array::create();
        for (auto& element : downcast<API::Array>(*object).elements())
            array->pushValue(jsonFromAPIHaiku(element.get(), depth + 1));
        return array;
    }
    case API::Object::Type::Dictionary: {
        auto result = JSON::Object::create();
        for (auto& [key, value] : downcast<API::Dictionary>(*object).map())
            result->setValue(key, jsonFromAPIHaiku(value.get(), depth + 1));
        return result;
    }
    default:
        return JSON::Value::null();
    }
}

// Adds a script value as valueField/typeField: "string" (exact), "json" or
// "undefined". See B_WEBKIT_SCRIPT_MESSAGE and B_WEBKIT_JAVASCRIPT_RESULT.
void addScriptValueHaiku(BMessage& message, JavaScriptEvaluationResult&& value, const char* valueField, const char* typeField)
{
    auto root = value.map().find(value.root());
    if (root != value.map().end()) {
        if (auto* string = std::get_if<String>(&root->value)) {
            addStringHaiku(message, valueField, *string);
            message.AddString(typeField, "string");
            return;
        }
        if (auto* empty = std::get_if<JavaScriptEvaluationResult::EmptyType>(&root->value)) {
            bool isNull = *empty == JavaScriptEvaluationResult::EmptyType::Null;
            message.AddString(valueField, isNull ? "null" : "");
            message.AddString(typeField, isNull ? "json" : "undefined");
            return;
        }
    }
    RefPtr object = value.toAPI();
    addStringHaiku(message, valueField, jsonFromAPIHaiku(object.get(), 0)->toJSONString());
    message.AddString(typeField, "json");
}

// Replies the host owes to pages, by token. Main thread only.
HashMap<uint64_t, ScriptReplyHaiku>& pendingScriptRepliesHaiku()
{
    static NeverDestroyed<HashMap<uint64_t, ScriptReplyHaiku>> replies;
    return replies.get();
}

class ScriptMessageClientHaiku final : public WebScriptMessageHandler::Client {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(ScriptMessageClientHaiku);
public:
    ScriptMessageClientHaiku(const String& name, BMessenger target)
        : m_name(name), m_target(target) { }

    void didPostMessage(WebPageProxy& page, FrameInfoData&& frame, API::ContentWorld&, JavaScriptEvaluationResult&& body, ScriptReplyHaiku&& completion) override
    {
        static uint64_t lastToken;
        const uint64_t token = ++lastToken;
        BMessage message(B_WEBKIT_SCRIPT_MESSAGE);
        message.AddMessenger("view", viewOfPageHaiku(page));
        addStringHaiku(message, "name", m_name);
        addScriptValueHaiku(message, WTF::move(body), "body", "body_type");
        message.AddUInt64("reply_token", token);
        message.AddBool("main_frame", isMainFrameHaiku(frame, &page));
        addStringHaiku(message, "frame_url", frame.request.url().string());
        auto origin = securityOriginHaiku(frame);
        addStringHaiku(message, "origin", origin.isOpaque() ? "null"_s : origin.toString());
        pendingScriptRepliesHaiku().add(token, WTF::move(completion));
        if (m_target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK) {
            if (auto reply = pendingScriptRepliesHaiku().take(token))
                reply(std::unexpected(String("The script message handler is gone"_s)));
        }
    }

private:
    const String m_name;
    const BMessenger m_target;
};

// URL scheme requests the host has yet to answer, by identifier. Main thread only.
HashMap<uint64_t, Ref<WebURLSchemeTask>>& pendingSchemeTasksHaiku()
{
    static NeverDestroyed<HashMap<uint64_t, Ref<WebURLSchemeTask>>> tasks;
    return tasks.get();
}

std::optional<uint64_t> takeSchemeTaskHaiku(WebURLSchemeTask& task)
{
    for (auto& [identifier, pending] : pendingSchemeTasksHaiku()) {
        if (pending.ptr() == &task) {
            uint64_t found = identifier;
            pendingSchemeTasksHaiku().remove(found);
            return found;
        }
    }
    return std::nullopt;
}

class URLSchemeHandlerHaiku final : public WebURLSchemeHandler {
public:
    static Ref<URLSchemeHandlerHaiku> create(const String& scheme, BMessenger target)
    {
        return adoptRef(*new URLSchemeHandlerHaiku(scheme, target));
    }

private:
    URLSchemeHandlerHaiku(const String& scheme, BMessenger target)
        : m_scheme(scheme), m_target(target) { }

    void platformStartTask(WebPageProxy& page, WebURLSchemeTask& task) final
    {
        static uint64_t lastIdentifier;
        const uint64_t identifier = ++lastIdentifier;
        auto request = task.request();
        BMessage message(B_WEBKIT_URL_SCHEME_REQUEST);
        message.AddMessenger("view", viewOfPageHaiku(page));
        message.AddUInt64("identifier", identifier);
        addStringHaiku(message, "scheme", m_scheme);
        addStringHaiku(message, "url", request.url().string());
        addStringHaiku(message, "method", request.httpMethod());
        for (auto& header : request.httpHeaderFields()) {
            addStringHaiku(message, "header_name", header.key);
            addStringHaiku(message, "header_value", header.value);
        }
        if (RefPtr body = request.httpBody()) {
            auto data = body->flatten();
            if (!data.isEmpty())
                message.AddData("body", B_RAW_TYPE, data.span().data(), data.size());
        }
        message.AddBool("main_frame", task.frameInfo().isMainFrame());
        pendingSchemeTasksHaiku().add(identifier, Ref { task });
        if (m_target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK) {
            pendingSchemeTasksHaiku().remove(identifier);
            task.didComplete(ResourceError("WebKitURLSchemeHandler"_s, 0, request.url(), "The URL scheme handler is gone"_s));
        }
    }

    void platformStopTask(WebPageProxy& page, WebURLSchemeTask& task) final
    {
        auto identifier = takeSchemeTaskHaiku(task);
        if (!identifier)
            return;
        BMessage message(B_WEBKIT_URL_SCHEME_REQUEST_STOPPED);
        message.AddMessenger("view", viewOfPageHaiku(page));
        message.AddUInt64("identifier", *identifier);
        m_target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }

    void platformTaskCompleted(WebURLSchemeTask& task) final
    {
        takeSchemeTaskHaiku(task);
    }

    const String m_scheme;
    const BMessenger m_target;
};

struct BeforeUnloadBehaviorHaiku {
    uint32 behavior { B_WEBKIT_BEFORE_UNLOAD_PROMPT };
    BMessenger target;
};

// By page, which outlives no identifier: identifiers are never reused. Main thread only.
HashMap<WebPageProxyIdentifier, BeforeUnloadBehaviorHaiku>& beforeUnloadBehaviorsHaiku()
{
    static NeverDestroyed<HashMap<WebPageProxyIdentifier, BeforeUnloadBehaviorHaiku>> behaviors;
    return behaviors.get();
}

} // namespace

bool WebKit::answerBeforeUnloadHaiku(WebPageProxy& page, Function<void(bool)>& completion)
{
    auto found = beforeUnloadBehaviorsHaiku().find(page.identifier());
    if (found == beforeUnloadBehaviorsHaiku().end() || found->value.behavior == B_WEBKIT_BEFORE_UNLOAD_PROMPT)
        return false;
    bool leave = found->value.behavior == B_WEBKIT_BEFORE_UNLOAD_PROCEED;
    if (!leave) {
        BMessage message(B_WEBKIT_BEFORE_UNLOAD_PREVENTED);
        message.AddMessenger("view", viewOfPageHaiku(page));
        found->value.target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
    completion(leave);
    return true;
}

void BWebKitView::SetBeforeUnloadBehavior(uint32 behavior, BMessenger target)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, behavior, target] {
        if (auto* page = pageHaiku(state))
            beforeUnloadBehaviorsHaiku().set(page->identifier(), BeforeUnloadBehaviorHaiku { behavior, target });
    });
}

void BWebKitView::SetZoomFactor(double factor)
{
    if (m_status != B_OK || !std::isfinite(factor) || factor <= 0)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, factor] {
        if (auto* page = pageHaiku(state))
            page->setPageZoomFactor(factor);
    });
}

void BWebKitView::PerformSpellingCommand(uint32 command, const char* word)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, command, word = copyTextHaiku(word)] {
        if (auto* page = pageHaiku(state))
            performSpellingCommandHaiku(*page, command, stringHaiku(word));
    });
}

void BWebKitView::SetAudioMuted(bool muted)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, muted] {
        auto* page = pageHaiku(state);
        if (!page)
            return;
        auto flags = page->mutedStateFlags();
        if (muted)
            flags.add(WebCore::MediaProducerMutedState::AudioIsMuted);
        else
            flags.remove(WebCore::MediaProducerMutedState::AudioIsMuted);
        page->setMuted(flags, WebPageProxy::FromApplication::Yes);
        if (state->client)
            state->client->notifyState();
    });
}

void BWebKitView::DrawPagesForPrinting(BMessenger reply, uint64 identifier, float paperWidth, float paperHeight,
    BRect margins, float scale, uint32 first, uint32 count, float rasterScale, bool backgrounds)
{
    DrawFramePagesForPrinting(reply, identifier, 0, 0, paperWidth, paperHeight, margins, scale, first, count, rasterScale, backgrounds);
}

void BWebKitView::DrawFramePagesForPrinting(BMessenger reply, uint64 identifier, uint64 frameIdentifier, uint64 expectedGeneration,
    float paperWidth, float paperHeight, BRect margins, float scale, uint32 first, uint32 count, float rasterScale, bool backgrounds)
{
    auto fail = [reply, identifier](const char* error) mutable {
        BMessage message(B_WEBKIT_PRINT_PAGES);
        message.AddUInt64("identifier", identifier);
        message.AddString("error", error);
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    };
    if (m_status != B_OK || !count || !(paperWidth > 0) || !(paperHeight > 0) || !(scale > 0)
        || !std::isfinite(paperWidth) || !std::isfinite(paperHeight) || !std::isfinite(scale) || !std::isfinite(rasterScale)
        || !std::isfinite(margins.left) || !std::isfinite(margins.top) || !std::isfinite(margins.right) || !std::isfinite(margins.bottom)
        || (frameIdentifier && !FrameIdentifier::isValidIdentifier(frameIdentifier))) {
        fail("The page cannot be printed");
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, reply, identifier, frameIdentifier, expectedGeneration, paperWidth, paperHeight, margins, scale, first, count, rasterScale, backgrounds, fail]() mutable {
        auto* page = pageHaiku(state);
        RefPtr frame = frameIdentifier ? WebFrameProxy::webFrame(FrameIdentifier { frameIdentifier }) : (page ? page->mainFrame() : nullptr);
        if (!page || !frame || frame->page() != page || !page->hasRunningProcess() || state->load.pending
            || (expectedGeneration && state->load.generation != expectedGeneration)) {
            fail("The page cannot be printed");
            return;
        }
        const auto generation = state->load.generation;
        // Points to CSS pixels: the web process lays pages out in pixels.
        constexpr float pixelsPerPoint = 96.0f / 72.0f;
        const float left = std::max(0.0f, margins.left), top = std::max(0.0f, margins.top);
        const float right = std::max(0.0f, margins.right), bottom = std::max(0.0f, margins.bottom);
        PrintInfo info;
        info.pageSetupScaleFactor = scale;
        info.availablePaperWidth = std::max(36.0f, paperWidth - left - right) * pixelsPerPoint / scale;
        info.availablePaperHeight = std::max(36.0f, paperHeight - top - bottom) * pixelsPerPoint / scale;
        info.margin = WebCore::FloatBoxExtent(top * pixelsPerPoint / scale, right * pixelsPerPoint / scale,
            bottom * pixelsPerPoint / scale, left * pixelsPerPoint / scale);
        Ref process = frame->process();
        process->sendWithAsyncReply(Messages::WebPage::DrawPagesForPrintingHaiku(frame->frameID(), info, first, count, rasterScale, backgrounds),
            [state, generation, reply, identifier, first, rasterScale, fail](std::optional<WebCore::SharedMemory::Handle>&& handle, uint32_t pageCount, WebCore::IntSize size) mutable {
                if (state->closed || state->load.pending || state->load.generation != generation) {
                    fail("The document changed while printing");
                    return;
                }
                RefPtr memory = handle ? WebCore::SharedMemory::map(WTF::move(*handle), WebCore::SharedMemory::Protection::ReadOnly) : nullptr;
                if (!memory) {
                    if (pageCount && first >= pageCount) {
                        BMessage message(B_WEBKIT_PRINT_PAGES);
                        message.AddUInt64("identifier", identifier);
                        message.AddInt32("pageCount", pageCount);
                        message.AddInt32("first", first);
                        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
                        return;
                    }
                    fail("The page could not be drawn for printing");
                    return;
                }
                BMessage message(B_WEBKIT_PRINT_PAGES);
                message.AddUInt64("identifier", identifier);
                message.AddInt32("pageCount", pageCount);
                message.AddInt32("first", first);
                auto bytes = memory->span();
                if (rasterScale <= 0)
                    message.AddData("pdf", B_RAW_TYPE, bytes.data(), bytes.size(), false);
                else {
                    const size_t pageBytes = static_cast<size_t>(size.width()) * size.height() * 4;
                    message.AddInt32("width", size.width());
                    message.AddInt32("height", size.height());
                    for (size_t offset = 0; pageBytes && offset + pageBytes <= bytes.size(); offset += pageBytes)
                        message.AddData("page", B_RAW_TYPE, bytes.data() + offset, pageBytes, false);
                }
                reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            }, page->webPageIDInProcess(process));
    });
}

void BWebKitView::EnterPictureInPicture(const char* token, BMessenger target, BSize size)
{
    if (m_status != B_OK || !token)
        return;
    BMessage carrier;
    carrier.AddMessenger("target", target);
    std::string flattened(carrier.FlattenedSize(), '\0');
    if (carrier.Flatten(flattened.data(), flattened.size()) != B_OK)
        return;
    static constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (unsigned char byte : flattened) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, token = copyTextHaiku(token), hex = std::move(hex), size]() mutable {
        if (auto* page = pageHaiku(state); page && page->hasRunningProcess())
            protect(page->legacyMainFrameProcess())->send(Messages::WebPage::EnterPictureInPictureHaiku(stringHaiku(token), stringHaiku(hex),
                WebCore::IntSize(std::lround(size.width), std::lround(size.height))), page->webPageIDInMainFrameProcess());
    });
}

void BWebKitView::SetPictureInPictureSize(BSize size)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, size] {
        if (auto* page = pageHaiku(state); page && page->hasRunningProcess())
            protect(page->legacyMainFrameProcess())->send(Messages::WebPage::SetPictureInPictureSizeHaiku(
                WebCore::IntSize(std::lround(size.width), std::lround(size.height))), page->webPageIDInMainFrameProcess());
    });
}

void BWebKitView::PictureInPictureCommand(const char* command)
{
    if (m_status != B_OK || !command)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, command = copyTextHaiku(command)] {
        if (auto* page = pageHaiku(state); page && page->hasRunningProcess())
            protect(page->legacyMainFrameProcess())->send(Messages::WebPage::PictureInPictureCommandHaiku(stringHaiku(command)), page->webPageIDInMainFrameProcess());
    });
}

void BWebKitView::SendMediaCommand(const char* command)
{
    if (m_status != B_OK || !command)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, command = copyTextHaiku(command)] {
        if (auto* page = pageHaiku(state); page && page->hasRunningProcess())
            protect(page->legacyMainFrameProcess())->send(Messages::WebPage::MediaRemoteCommandHaiku(stringHaiku(command)), page->webPageIDInMainFrameProcess());
    });
}

void BWebKitView::ExitPictureInPicture()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state] {
        if (auto* page = pageHaiku(state); page && page->hasRunningProcess())
            protect(page->legacyMainFrameProcess())->send(Messages::WebPage::ExitPictureInPictureHaiku(), page->webPageIDInMainFrameProcess());
    });
}

void BWebKitView::SetNotificationTarget(BMessenger target)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, target] {
        if (state->closed)
            return;
        state->target = target;
        if (state->client)
            state->client->notifyState();
    });
}

void BWebKitView::TerminateWebProcess()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state] {
        if (auto* page = pageHaiku(state); page && page->hasRunningProcess())
            protect(page->legacyMainFrameProcess())->requestTermination(ProcessTerminationReason::RequestedByClient);
    });
}

// The browser's own isolated world (B_WEBKIT_BROWSER_WORLD): one for all
// views, never reachable from the pages' scripts, with the original
// prototypes whatever a page overrides.
static Ref<API::ContentWorld> scriptWorldHaiku(bool browserWorld)
{
    if (!browserWorld)
        return API::ContentWorld::pageContentWorldSingleton();
    static NeverDestroyed<Ref<API::ContentWorld>> world = API::ContentWorld::sharedWorldWithName("summit-browser"_s,
        { ContentWorldOption::DisableLegacyBuiltinOverrides });
    return world.get();
}

void BWebKitView::AddUserScript(const char* source, bool atDocumentStart, bool allFrames)
{
    AddUserScript(source, atDocumentStart, allFrames, false);
}

void BWebKitView::AddUserScript(const char* source, bool atDocumentStart, bool allFrames, bool browserWorld)
{
    if (m_status != B_OK || !source)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, source = copyTextHaiku(source), atDocumentStart, allFrames, browserWorld] {
        auto* page = pageHaiku(state);
        if (!page)
            return;
        WebCore::UserScript script { stringHaiku(source), URL { }, { }, { },
            atDocumentStart ? UserScriptInjectionTime::DocumentStart : UserScriptInjectionTime::DocumentEnd,
            allFrames ? UserContentInjectedFrames::InjectInAllFrames : UserContentInjectedFrames::InjectInTopFrameOnly };
        Ref userScript = API::UserScript::create(WTF::move(script), scriptWorldHaiku(browserWorld));
        page->configuration().userContentController().addUserScript(userScript.get(), InjectUserScriptImmediately::No);
    });
}

void BWebKitView::SetUserStyleSheet(const char* source)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, source = copyTextHaiku(source ? source : "")] {
        auto* page = pageHaiku(state);
        if (!page)
            return;
        // One sheet a content controller, so other style sheets stay.
        static NeverDestroyed<HashMap<Ref<WebUserContentControllerProxy>, Ref<API::UserStyleSheet>>> sheets;
        Ref controller = page->configuration().userContentController();
        if (auto old = sheets->take(controller))
            controller->removeUserStyleSheet(*old);
        String text = stringHaiku(source);
        if (text.isEmpty())
            return;
        Ref sheet = API::UserStyleSheet::create(WebCore::UserStyleSheet { text, URL { }, { }, { }, UserContentInjectedFrames::InjectInAllFrames,
            UserContentMatchParentFrame::Never, WebCore::UserStyleLevel::User }, API::ContentWorld::pageContentWorldSingleton());
        controller->addUserStyleSheet(sheet.get());
        sheets->set(WTF::move(controller), WTF::move(sheet));
    });
}

void BWebKitView::RemoveAllUserScripts()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state] {
        if (auto* page = pageHaiku(state)) {
            page->configuration().userContentController().removeAllUserScripts(scriptWorldHaiku(false));
            page->configuration().userContentController().removeAllUserScripts(scriptWorldHaiku(true));
        }
    });
}

void BWebKitView::AddScriptMessageHandler(const char* name, BMessenger target)
{
    AddScriptMessageHandler(name, target, false);
}

void BWebKitView::AddScriptMessageHandler(const char* name, BMessenger target, bool browserWorld)
{
    if (m_status != B_OK || !name || !*name)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, name = copyTextHaiku(name), target, browserWorld] {
        auto* page = pageHaiku(state);
        if (!page)
            return;
        String handlerName = stringHaiku(name);
        Ref handler = WebScriptMessageHandler::create(makeUnique<ScriptMessageClientHaiku>(handlerName, target),
            handlerName, scriptWorldHaiku(browserWorld));
        page->configuration().userContentController().addUserScriptMessageHandler(handler.get());
    });
}

void BWebKitView::RemoveScriptMessageHandler(const char* name)
{
    if (m_status != B_OK || !name)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, name = copyTextHaiku(name)] {
        if (auto* page = pageHaiku(state)) {
            page->configuration().userContentController().removeUserMessageHandlerForName(stringHaiku(name), scriptWorldHaiku(false));
            page->configuration().userContentController().removeUserMessageHandlerForName(stringHaiku(name), scriptWorldHaiku(true));
        }
    });
}

void BWebKitView::ReplyToScriptMessage(uint64 replyToken, const char* reply, const char* error)
{
    std::optional<std::string> errorText;
    if (error)
        errorText = error;
    WTF::RunLoop::mainSingleton().dispatch([replyToken, reply = copyTextHaiku(reply), errorText = std::move(errorText)] {
        auto completion = pendingScriptRepliesHaiku().take(replyToken);
        if (!completion)
            return;
        if (errorText) {
            completion(std::unexpected(stringHaiku(*errorText)));
            return;
        }
        auto result = JavaScriptEvaluationResult::extract(API::String::create(stringHaiku(reply)).ptr());
        if (!result) {
            completion(std::unexpected(String("The reply could not be passed to the page"_s)));
            return;
        }
        completion(WTF::move(*result));
    });
}

void BWebKitView::SetAuthenticationRequests(bool enabled)
{
    m_state->asksForAuthentication = enabled;
}

void BWebKitView::AnswerAuthentication(uint64 identifier, const char* name, const char* password, uint32 persistence)
{
    auto answer = name ? AuthenticationAnswerHaiku::SignIn : AuthenticationAnswerHaiku::Continue;
    WTF::RunLoop::mainSingleton().dispatch([identifier, answer, name = copyTextHaiku(name), password = copyTextHaiku(password), persistence] {
        answerAuthenticationHaiku(identifier, answer, stringHaiku(name), stringHaiku(password), persistence == B_WEBKIT_CREDENTIAL_FOR_SESSION);
    });
}

void BWebKitView::CancelAuthentication(uint64 identifier)
{
    WTF::RunLoop::mainSingleton().dispatch([identifier] {
        answerAuthenticationHaiku(identifier, AuthenticationAnswerHaiku::Cancel, { }, { }, false);
    });
}

void BWebKitView::SetPasskeyRequests(bool enabled)
{
    m_state->asksForPasskeys = enabled;
}

void BWebKitView::SetPasskeyRequests(bool enabled, bool verifiesUsers)
{
    m_state->asksForPasskeys = enabled;
    m_state->verifiesPasskeyUsers = verifiesUsers;
}

void BWebKitView::AnswerPasskeyRequest(uint64 identifier, int32 account)
{
    AnswerPasskeyRequest(identifier, account, false);
}

void BWebKitView::AnswerPasskeyRequest(uint64 identifier, int32 account, bool userVerified)
{
#if ENABLE(WEB_AUTHN)
    WTF::RunLoop::mainSingleton().dispatch([identifier, account, userVerified] {
        answerPasskeyRequestHaiku(identifier, account, userVerified);
    });
#else
    UNUSED_PARAM(identifier);
    UNUSED_PARAM(account);
    UNUSED_PARAM(userVerified);
#endif
}

void BWebKitView::AnswerSecurityKey(uint64 identifier, const char* pin, int32 account)
{
#if ENABLE(WEB_AUTHN)
    // The PIN is copied here, on the caller's thread, and travels as a
    // String; the caller clears its own copy.
    String value = pin ? String::fromUTF8(pin) : String();
    WTF::RunLoop::mainSingleton().dispatch([identifier, value = WTF::move(value).isolatedCopy(), account] {
        answerSecurityKeyHaiku(identifier, value, account);
    });
#else
    UNUSED_PARAM(identifier);
    UNUSED_PARAM(pin);
    UNUSED_PARAM(account);
#endif
}

void BWebKitView::RunBookmarklet(const char* source, BMessenger reply, uint64 identifier, uint64 expectedGeneration)
{
    BMessage message(B_WEBKIT_JAVASCRIPT_RESULT);
    message.AddUInt64("identifier", identifier);
    message.AddUInt64("generation", expectedGeneration);
    if (m_status != B_OK || !source || strlen(source) > 65536 || strncasecmp(source, "javascript:", 11)) {
        message.AddString("error", "Invalid bookmarklet");
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
        return;
    }
    RunLoop::mainSingleton().dispatch([state = m_state, source = copyTextHaiku(source), reply, message = WTF::move(message), expectedGeneration]() mutable {
        message.AddMessenger("view", viewOfStateHaiku(state));
        RefPtr page = pageHaiku(state);
        RefPtr frame = page ? page->mainFrame() : nullptr;
        URL url { stringHaiku(source) };
        if (!page || !frame || !page->hasRunningProcess() || !expectedGeneration
            || state->load.generation != expectedGeneration || state->load.pending || !state->documentIdentifier
            || !url.protocolIsJavaScript()) {
            message.AddString("error", "The document changed or is still loading");
            reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            return;
        }
        Ref process = frame->process();
        process->sendWithAsyncReply(Messages::WebPage::RunBookmarkletHaiku(url, *state->documentIdentifier),
            [reply, message = WTF::move(message)](String&& error) mutable {
                if (!error.isEmpty()) addStringHaiku(message, "error", error);
                else message.AddBool("result", true);
                reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            }, page->webPageIDInProcess(process));
    });
}

void BWebKitView::EvaluateJavaScript(const char* source, BMessenger reply, uint64 identifier, bool asAsyncFunction)
{
    auto fail = [&](const char* error) {
        BMessage message(B_WEBKIT_JAVASCRIPT_RESULT);
        message.AddUInt64("identifier", identifier);
        message.AddString("error", error);
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    };
    if (m_status != B_OK) {
        fail("The view has no page");
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, source = copyTextHaiku(source), reply, identifier, asAsyncFunction] {
        BMessage message(B_WEBKIT_JAVASCRIPT_RESULT);
        message.AddMessenger("view", viewOfStateHaiku(state));
        message.AddUInt64("identifier", identifier);
        auto* page = pageHaiku(state);
        auto string = page ? IPC::TransferString::create(stringHaiku(source)) : std::nullopt;
        if (!string) {
            message.AddString("error", page ? "Out of memory" : "The view is closed");
            reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            return;
        }
        WebKit::RunJavaScriptParameters parameters {
            WTF::move(*string),
            JSC::SourceTaintedOrigin::Untainted,
            // The browser's own script, not the page's: without an address
            // WebCore names it after the document, so the inspector listed
            // it as one of the page's scripts and breakpoints on the page's
            // address bound into it.
            URL { "user-script:summit"_s },
            asAsyncFunction ? RunAsAsyncFunction::Yes : RunAsAsyncFunction::No,
            // An async function needs an (empty) argument list: ScriptController
            // iterates it unconditionally, as callAsyncJavaScript passes one.
            asAsyncFunction ? std::optional { Vector<std::pair<String, JavaScriptEvaluationResult>> { } } : std::nullopt,
            ForceUserGesture::Yes,
            RemoveTransientActivation::Yes
        };
        page->runJavaScriptInMainFrame(WTF::move(parameters), true, [message = WTF::move(message), reply](auto&& result) mutable {
            if (result)
                addScriptValueHaiku(message, WTF::move(*result), "result", "result_type");
            else if (!result.error())
                message.AddString("error", "The script returned a value that cannot be passed back");
            else {
                auto& details = *result.error();
                StringBuilder builder;
                if (!details.sourceURL.isEmpty()) {
                    builder.append(details.sourceURL);
                    if (details.lineNumber > 0)
                        builder.append(':', details.lineNumber);
                    builder.append(": "_s);
                }
                builder.append(details.message);
                addStringHaiku(message, "error", builder.toString());
            }
            reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
        });
    });
}

void BWebKitView::EvaluateJavaScriptIsolated(const char* source, BMessenger reply, uint64 identifier, uint64 expectedGeneration)
{
    EvaluateJavaScriptIsolated(source, reply, identifier, expectedGeneration, false);
}

void BWebKitView::EvaluateJavaScriptIsolated(const char* source, BMessenger reply, uint64 identifier, uint64 expectedGeneration, bool keepWorld)
{
    if (m_status != B_OK) {
        BMessage message(B_WEBKIT_JAVASCRIPT_RESULT);
        message.AddUInt64("identifier", identifier);
        message.AddString("error", "The view has no page");
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
        return;
    }
    RunLoop::mainSingleton().dispatch([state = m_state, source = copyTextHaiku(source), reply, identifier, expectedGeneration, keepWorld] {
        BMessage message(B_WEBKIT_JAVASCRIPT_RESULT);
        message.AddMessenger("view", viewOfStateHaiku(state));
        message.AddUInt64("identifier", identifier);
        message.AddUInt64("generation", expectedGeneration);
        auto* page = pageHaiku(state);
        if (!page || state->load.generation != expectedGeneration || state->load.pending) {
            message.AddString("error", "The document changed");
            reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            return;
        }
        auto string = IPC::TransferString::create(stringHaiku(source));
        if (!string) {
            message.AddString("error", "Out of memory");
            reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            return;
        }
        auto world = [&]() -> Ref<API::ContentWorld> {
            if (!keepWorld)
                return API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
            if (!state->inspectionWorld)
                state->inspectionWorld = API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
            return *state->inspectionWorld;
        }();
        WebKit::RunJavaScriptParameters parameters { WTF::move(*string), JSC::SourceTaintedOrigin::Untainted, URL { "user-script:summit"_s },
            RunAsAsyncFunction::No, std::nullopt, ForceUserGesture::No, RemoveTransientActivation::No };
        page->runJavaScriptInFrameInScriptWorld(WTF::move(parameters), std::nullopt, world, true,
            [state, world, message = WTF::move(message), reply, expectedGeneration](auto&& result) mutable {
                if (state->closed || state->load.generation != expectedGeneration || state->load.pending)
                    message.AddString("error", "The document changed");
                else if (result)
                    addScriptValueHaiku(message, WTF::move(*result), "result", "result_type");
                else
                    message.AddString("error", "Could not inspect this document");
                reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            });
    });
}

void BWebKitView::SetCustomUserAgent(const char* userAgent)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, userAgent = copyTextHaiku(userAgent)] {
        if (auto* page = pageHaiku(state))
            page->setCustomUserAgent(stringHaiku(userAgent));
    });
}

status_t WebKit::validatePageSettingsHaiku(const BMessage& settings)
{
    static constexpr struct { const char* name; type_code type; } fields[] {
        { "standardFont", B_STRING_TYPE }, { "serifFont", B_STRING_TYPE },
        { "sansSerifFont", B_STRING_TYPE }, { "fixedFont", B_STRING_TYPE },
        { "standardFontSize", B_INT32_TYPE }, { "fixedFontSize", B_INT32_TYPE },
        { "javascriptEnabled", B_BOOL_TYPE }, { "userAgent", B_STRING_TYPE },
        { "minimumFontSize", B_INT32_TYPE }, { "caretBrowsing", B_BOOL_TYPE },
        { "reducedMotion", B_BOOL_TYPE }, { "increasedContrast", B_BOOL_TYPE },
        { "httpsFirst", B_BOOL_TYPE }
    };
    int32 supplied = 0;
    for (const auto& field : fields) {
        type_code type;
        int32 count;
        if (settings.GetInfo(field.name, &type, &count) != B_OK)
            continue;
        if (type != field.type || count != 1)
            return B_BAD_VALUE;
        ++supplied;
        if (type == B_STRING_TYPE) {
            const char* value = settings.GetString(field.name, "");
            if (String::fromUTF8(value).isNull() || (!*value && strcmp(field.name, "userAgent")))
                return B_BAD_VALUE;
        } else if (type == B_INT32_TYPE) {
            int32 value = settings.GetInt32(field.name, 0);
            bool minimum = !strcmp(field.name, "minimumFontSize");
            if (value < (minimum ? 0 : 1) || value > (minimum ? 72 : 512))
                return B_BAD_VALUE;
        }
    }
    if (supplied != settings.CountNames(B_ANY_TYPE))
        return B_BAD_VALUE;
    return B_OK;
}

void WebKit::applyPageSettingsHaiku(WebPageProxy& page, const BMessage& settings)
{
    if (!settings.CountNames(B_ANY_TYPE))
        return;
    // Opened pages may share their configuration's preferences object.
    // Never mutate it in place when a host changes one native view.
    Ref preferences = page.preferences().copy();
    const char* value;
    if (settings.FindString("standardFont", &value) == B_OK)
        preferences->setStandardFontFamily(String::fromUTF8(value));
    if (settings.FindString("serifFont", &value) == B_OK)
        preferences->setSerifFontFamily(String::fromUTF8(value));
    if (settings.FindString("sansSerifFont", &value) == B_OK)
        preferences->setSansSerifFontFamily(String::fromUTF8(value));
    if (settings.FindString("fixedFont", &value) == B_OK)
        preferences->setFixedFontFamily(String::fromUTF8(value));
    int32 size;
    if (settings.FindInt32("standardFontSize", &size) == B_OK)
        preferences->setDefaultFontSize(size);
    if (settings.FindInt32("fixedFontSize", &size) == B_OK)
        preferences->setDefaultFixedFontSize(size);
    bool enabled;
    if (settings.FindBool("javascriptEnabled", &enabled) == B_OK)
        preferences->setJavaScriptEnabled(enabled);
    if (settings.FindInt32("minimumFontSize", &size) == B_OK)
        preferences->setMinimumFontSize(size);
    if (settings.FindBool("caretBrowsing", &enabled) == B_OK)
        preferences->setCaretBrowsingEnabled(enabled);
    auto forced = [](bool on) { return static_cast<uint32_t>(on ? WebCore::ForcedAccessibilityValue::On : WebCore::ForcedAccessibilityValue::System); };
    if (settings.FindBool("reducedMotion", &enabled) == B_OK)
        preferences->setForcedPrefersReducedMotionAccessibilityValue(forced(enabled));
    if (settings.FindBool("increasedContrast", &enabled) == B_OK)
        preferences->setForcedPrefersContrastAccessibilityValue(forced(enabled));
    // HTTPS-First (#160); SUMMIT_HTTPS_FIRST=0 keeps it off.
    if (settings.FindBool("httpsFirst", &enabled) == B_OK) {
        const char* environment = std::getenv("SUMMIT_HTTPS_FIRST");
        preferences->setHTTPSByDefaultEnabled(enabled && !(environment && !std::strcmp(environment, "0")));
    }
    page.setPreferences(preferences);
    if (settings.FindString("userAgent", &value) == B_OK)
        page.setCustomUserAgent(String::fromUTF8(value));
}

status_t BWebKitView::SetPageSettings(const BMessage& settings)
{
    if (m_status != B_OK)
        return m_status;
    if (status_t status = validatePageSettingsHaiku(settings); status != B_OK)
        return status;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, settings] {
        if (auto* page = pageHaiku(state))
            applyPageSettingsHaiku(*page, settings);
    });
    return B_OK;
}

void BWebKitView::SetURLSchemeHandler(const char* scheme, BMessenger target, uint32 flags)
{
    if (m_status != B_OK || !scheme || !*scheme)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, scheme = copyTextHaiku(scheme), target, flags] {
        auto* page = pageHaiku(state);
        if (!page)
            return;
        auto canonical = WTF::URLParser::maybeCanonicalizeScheme(stringHaiku(scheme));
        if (!canonical || WTF::URLParser::isSpecialScheme(*canonical) || page->urlSchemeHandlerForScheme(*canonical))
            return;
        String name = *canonical;
        auto& pool = page->configuration().processPool();
        if (flags & B_WEBKIT_SCHEME_SECURE)
            pool.registerURLSchemeAsSecure(name);
        if (flags & B_WEBKIT_SCHEME_CORS_ENABLED)
            pool.registerURLSchemeAsCORSEnabled(name);
        if (flags & B_WEBKIT_SCHEME_BYPASS_CSP)
            pool.registerURLSchemeAsBypassingContentSecurityPolicy(name);
        if (flags & B_WEBKIT_SCHEME_LOCAL)
            pool.registerURLSchemeAsLocal(name);
        page->setURLSchemeHandlerForScheme(URLSchemeHandlerHaiku::create(name, target), name);
    });
}

void BWebKitView::RespondToURLSchemeRequest(uint64 identifier, int32 status, const char* mimeType,
    const BMessage* headers, const void* data, size_t size)
{
    std::vector<std::pair<std::string, std::string>> headerList;
    if (headers) {
        const char* name;
        const char* value;
        for (int32 index = 0; headers->FindString("name", index, &name) == B_OK
            && headers->FindString("value", index, &value) == B_OK; ++index)
            headerList.emplace_back(name, value);
    }
    std::vector<uint8_t> body;
    if (data && size)
        body.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    WTF::RunLoop::mainSingleton().dispatch([identifier, status, mimeType = copyTextHaiku(mimeType),
        headerList = std::move(headerList), body = std::move(body)] {
        auto task = pendingSchemeTasksHaiku().take(identifier);
        if (!task)
            return;
        URL url = task->request().url();
        String mediaType = stringHaiku(mimeType);
        String type = extractMIMETypeFromMediaType(mediaType);
        if (type.isEmpty())
            type = MIMETypeRegistry::mimeTypeForPath(url.path());
        ResourceResponse response(URL { url }, String { type }, static_cast<long long>(body.size()), extractCharsetFromMediaType(mediaType).toString());
        response.setHTTPStatusCode(status);
        response.setHTTPStatusText(status >= 200 && status < 300 ? String { "OK"_s } : String { });
        bool hasContentType = false;
        for (auto& [name, value] : headerList) {
            String headerName = stringHaiku(name);
            hasContentType |= equalLettersIgnoringASCIICase(headerName, "content-type"_s);
            response.setHTTPHeaderField(headerName, stringHaiku(value));
        }
        if (!hasContentType && !type.isEmpty())
            response.setHTTPHeaderField(HTTPHeaderName::ContentType, mediaType.isEmpty() ? type : mediaType);
        task->didReceiveResponse(WTF::move(response));
        if (!body.empty())
            task->didReceiveData(SharedBuffer::create(std::span<const uint8_t> { body.data(), body.size() }));
        task->didComplete({ });
    });
}

void BWebKitView::FailURLSchemeRequest(uint64 identifier, const char* description)
{
    WTF::RunLoop::mainSingleton().dispatch([identifier, description = copyTextHaiku(description)] {
        auto task = pendingSchemeTasksHaiku().take(identifier);
        if (!task)
            return;
        task->didComplete(ResourceError("WebKitURLSchemeHandler"_s, 0, task->request().url(),
            description.empty() ? "The request failed"_s : stringHaiku(description)));
    });
}

namespace {

void addCookieHaiku(BMessage& message, const WebCore::Cookie& cookie)
{
    BMessage entry;
    addStringHaiku(entry, "name", cookie.name);
    addStringHaiku(entry, "value", cookie.value);
    addStringHaiku(entry, "domain", cookie.domain);
    addStringHaiku(entry, "path", cookie.path);
    entry.AddString("sameSite", cookie.sameSite == WebCore::Cookie::SameSitePolicy::Strict ? "strict"
        : cookie.sameSite == WebCore::Cookie::SameSitePolicy::Lax ? "lax" : "none");
    entry.AddBool("httpOnly", cookie.httpOnly);
    entry.AddBool("secure", cookie.secure);
    entry.AddBool("session", cookie.session || !cookie.expires);
    if (cookie.expires && !cookie.session)
        entry.AddDouble("expires", *cookie.expires);
    message.AddMessage("cookie", &entry);
}

void replyHaiku(BMessenger reply, uint32 what, uint64 identifier, const char* error = nullptr)
{
    BMessage message(what);
    message.AddUInt64("identifier", identifier);
    if (error)
        message.AddString("error", error);
    reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

} // namespace

void BWebKitView::GetCookies(const char* url, BMessenger reply, uint64 identifier)
{
    if (m_status != B_OK) {
        replyHaiku(reply, B_WEBKIT_COOKIES, identifier, "The view has no page");
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, url = copyTextHaiku(url), reply, identifier] {
        auto* page = pageHaiku(state);
        if (!page) {
            replyHaiku(reply, B_WEBKIT_COOKIES, identifier, "The view is closed");
            return;
        }
        auto deliver = [reply, identifier](Vector<WebCore::Cookie>&& cookies) {
            BMessage message(B_WEBKIT_COOKIES);
            message.AddUInt64("identifier", identifier);
            for (auto& cookie : cookies)
                addCookieHaiku(message, cookie);
            reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
        };
        auto& store = page->websiteDataStore().cookieStore();
        if (url.empty())
            store.cookies(WTF::move(deliver));
        else
            store.cookiesForURL(URL { stringHaiku(url) }, WTF::move(deliver));
    });
}

void BWebKitView::SetCookie(const BMessage& fields, BMessenger reply, uint64 identifier)
{
    if (m_status != B_OK) {
        replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier, "The view has no page");
        return;
    }
    WebCore::Cookie cookie;
    cookie.name = String::fromUTF8(fields.GetString("name", ""));
    cookie.value = String::fromUTF8(fields.GetString("value", ""));
    cookie.domain = String::fromUTF8(fields.GetString("domain", ""));
    cookie.path = String::fromUTF8(fields.GetString("path", "/"));
    cookie.httpOnly = fields.GetBool("httpOnly", false);
    cookie.secure = fields.GetBool("secure", false);
    double expires;
    if (fields.FindDouble("expires", &expires) == B_OK && !fields.GetBool("session", false))
        cookie.expires = expires;
    else
        cookie.session = true;
    cookie.created = WallTime::now().secondsSinceEpoch().milliseconds();
    std::string sameSite = fields.GetString("sameSite", "none");
    cookie.sameSite = sameSite == "strict" ? WebCore::Cookie::SameSitePolicy::Strict
        : sameSite == "lax" ? WebCore::Cookie::SameSitePolicy::Lax : WebCore::Cookie::SameSitePolicy::None;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, cookie = WTF::move(cookie), reply, identifier]() mutable {
        auto* page = pageHaiku(state);
        if (!page) {
            replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier, "The view is closed");
            return;
        }
        page->websiteDataStore().cookieStore().setCookies({ WTF::move(cookie) }, [reply, identifier] {
            replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier);
        });
    });
}

void BWebKitView::DeleteCookies(const char* url, const char* name, BMessenger reply, uint64 identifier)
{
    if (m_status != B_OK) {
        replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier, "The view has no page");
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, url = copyTextHaiku(url), name = copyTextHaiku(name), reply, identifier] {
        auto* page = pageHaiku(state);
        if (!page) {
            replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier, "The view is closed");
            return;
        }
        Ref<API::HTTPCookieStore> store = page->websiteDataStore().cookieStore();
        auto remove = [store, name = stringHaiku(name), reply, identifier](Vector<WebCore::Cookie>&& cookies) {
            Vector<WebCore::Cookie> doomed;
            for (auto& cookie : cookies) {
                if (name.isEmpty() || cookie.name == name)
                    doomed.append(cookie);
            }
            if (doomed.isEmpty()) {
                replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier);
                return;
            }
            // Answer once, after the last deletion.
            auto remaining = std::make_shared<size_t>(doomed.size());
            for (auto& cookie : doomed) {
                store->deleteCookie(cookie, [remaining, reply, identifier] {
                    if (!--*remaining)
                        replyHaiku(reply, B_WEBKIT_COOKIES_CHANGED, identifier);
                });
            }
        };
        if (url.empty())
            store->cookies(WTF::move(remove));
        else
            store->cookiesForURL(URL { stringHaiku(url) }, WTF::move(remove));
    });
}

void BWebKitView::RemoveWebsiteData(uint32 types, BMessenger reply, uint64 identifier)
{
    if (m_status != B_OK) {
        replyHaiku(reply, B_WEBKIT_WEBSITE_DATA_REMOVED, identifier, "The view has no page");
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, types, reply, identifier] {
        auto* page = pageHaiku(state);
        if (!page) {
            replyHaiku(reply, B_WEBKIT_WEBSITE_DATA_REMOVED, identifier, "The view is closed");
            return;
        }
        OptionSet<WebsiteDataType> data;
        if (types & B_WEBKIT_DATA_COOKIES)
            data.add({ WebsiteDataType::Cookies, WebsiteDataType::DeviceIdHashSalt, WebsiteDataType::Credentials });
        if (types & B_WEBKIT_DATA_CACHE)
            data.add({ WebsiteDataType::DiskCache, WebsiteDataType::MemoryCache });
        if (types & B_WEBKIT_DATA_TRACKING_RECORDS)
            data.add(WebsiteDataType::ResourceLoadStatistics);
        if (types & B_WEBKIT_DATA_LOCAL_STORAGE)
            data.add({ WebsiteDataType::LocalStorage, WebsiteDataType::SessionStorage, WebsiteDataType::FileSystem });
        if (types & B_WEBKIT_DATA_INDEXED_DB)
            data.add(WebsiteDataType::IndexedDBDatabases);
        if (types & B_WEBKIT_DATA_SERVICE_WORKERS)
            data.add({ WebsiteDataType::ServiceWorkerRegistrations, WebsiteDataType::DOMCache });
        page->websiteDataStore().removeData(data, WallTime::fromRawSeconds(0), [reply, identifier] {
            replyHaiku(reply, B_WEBKIT_WEBSITE_DATA_REMOVED, identifier);
        });
    });
}

namespace {

void addBackForwardItemHaiku(BMessage& message, const char* name, WebBackForwardListItem& item)
{
    BMessage entry;
    entry.AddUInt64("item", item.identifier().object().toUInt64());
    addStringHaiku(entry, "url", item.url());
    addStringHaiku(entry, "title", item.title());
    message.AddMessage(name, &entry);
}

void replyPageContentsHaiku(BMessenger reply, uint64 identifier, uint32 format, const String& url,
    std::span<const uint8_t> data, const String& mimeType, const char* error)
{
    BMessage message(B_WEBKIT_PAGE_CONTENTS);
    message.AddUInt64("identifier", identifier);
    message.AddUInt32("format", format);
    addStringHaiku(message, "url", url);
    if (error)
        message.AddString("error", error);
    else {
        message.AddData("data", B_RAW_TYPE, data.data(), data.size(), false);
        addStringHaiku(message, "mime_type", mimeType);
    }
    reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

// Views whose host shows a share menu (SetShareRequests). Main thread only.
// The weak pointer tells a view that is gone from a later one at its address.
HashMap<const WebViewStateHaiku*, std::weak_ptr<WebViewStateHaiku>>& shareRequestViewsHaiku()
{
    static NeverDestroyed<HashMap<const WebViewStateHaiku*, std::weak_ptr<WebViewStateHaiku>>> views;
    return views.get();
}

bool takesShareRequestsHaiku(const WebViewStateHaiku& state)
{
    auto entry = shareRequestViewsHaiku().find(&state);
    if (entry == shareRequestViewsHaiku().end())
        return false;
    auto live = entry->value.lock();
    return live.get() == &state && !state.closed;
}

// Pages waiting for the share menu, by identifier. Main thread only.
HashMap<uint64_t, CompletionHandler<void(bool)>>& pendingSharesHaiku()
{
    static NeverDestroyed<HashMap<uint64_t, CompletionHandler<void(bool)>>> shares;
    return shares.get();
}

} // namespace

RefPtr<WebBackForwardListItem> WebKit::backForwardItemHaiku(WebPageProxy& page, uint64_t item)
{
    if (!item)
        return nullptr;
    auto& list = page.backForwardList();
    for (Ref entries : { list.backList(), list.forwardList() }) {
        for (size_t index = 0; index < entries->size(); ++index) {
            RefPtr entry = entries->at<WebBackForwardListItem>(index);
            if (entry && entry->identifier().object().toUInt64() == item)
                return entry;
        }
    }
    return nullptr;
}

void BWebKitView::GetBackForwardList(BMessenger reply, uint64 identifier, uint32 limit)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, reply, identifier, limit]() mutable {
        BMessage message(B_WEBKIT_BACK_FORWARD_LIST);
        message.AddUInt64("identifier", identifier);
        if (auto* page = pageHaiku(state)) {
            auto& list = page->backForwardList();
            if (RefPtr current = list.currentItem())
                addBackForwardItemHaiku(message, "current", *current);
            // The back list comes oldest first.
            Ref back = list.backListAsAPIArrayWithLimit(limit);
            for (size_t index = back->size(); index--;) {
                if (RefPtr item = back->at<WebBackForwardListItem>(index))
                    addBackForwardItemHaiku(message, "back", *item);
            }
            Ref forward = list.forwardListAsAPIArrayWithLimit(limit);
            for (size_t index = 0; index < forward->size(); ++index) {
                if (RefPtr item = forward->at<WebBackForwardListItem>(index))
                    addBackForwardItemHaiku(message, "forward", *item);
            }
        }
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    });
}

void BWebKitView::GoToBackForwardItem(uint64 item)
{
    if (m_status != B_OK || !item)
        return;
    ++m_state->findRequestIdentifier;
    ++m_state->nativeDropRequest;
    BMessage message(viewBackHaiku);
    message.AddUInt64("item", item);
    dispatchViewMessageHaiku(m_state, std::move(message));
}

void BWebKitView::GetPageContents(uint32 format, BMessenger reply, uint64 identifier)
{
    if (m_status != B_OK || format > B_WEBKIT_PAGE_TEXT) {
        replyPageContentsHaiku(reply, identifier, format, { }, { }, { }, "The page cannot be saved");
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, format, reply, identifier] {
        auto* page = pageHaiku(state);
        RefPtr frame = page ? page->mainFrame() : nullptr;
        if (!page || !frame || !page->hasRunningProcess()) {
            replyPageContentsHaiku(reply, identifier, format, { }, { }, { }, "The page cannot be saved");
            return;
        }
        String url = page->pageLoadState().url().string();
        auto dataReply = [reply, identifier, format, url](String mimeType) {
            return [reply, identifier, format, url, mimeType = WTF::move(mimeType)](API::Data* data) {
                if (!data)
                    replyPageContentsHaiku(reply, identifier, format, url, { }, { }, "The page gave nothing to save");
                else
                    replyPageContentsHaiku(reply, identifier, format, url, data->span(), mimeType, nullptr);
            };
        };
        switch (format) {
        case B_WEBKIT_PAGE_ARCHIVE:
#if ENABLE(MHTML)
            page->getContentsAsMHTMLData(dataReply("multipart/related"_s));
#else
            replyPageContentsHaiku(reply, identifier, format, url, { }, { }, "Web archives are not supported");
#endif
            break;
        case B_WEBKIT_PAGE_SOURCE:
            page->getMainResourceDataOfFrame(frame.get(), dataReply(frame->mimeType()));
            break;
        case B_WEBKIT_PAGE_TEXT:
            page->getContentsAsString(ContentAsStringIncludesChildFrames::Yes, [reply, identifier, format, url](const String& text) {
                auto utf8 = makeUTF8CString(text);
                replyPageContentsHaiku(reply, identifier, format, url, byteCast<uint8_t>(utf8.span()), "text/plain"_s, nullptr);
            });
            break;
        }
    });
}

void BWebKitView::SetShareRequests(bool enabled)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([state = m_state, enabled] {
        if (enabled)
            shareRequestViewsHaiku().set(state.get(), state);
        else
            shareRequestViewsHaiku().remove(state.get());
    });
}

void BWebKitView::AnswerShareRequest(uint64 identifier, bool shared)
{
    WTF::RunLoop::mainSingleton().dispatch([identifier, shared] {
        if (auto completion = pendingSharesHaiku().take(identifier))
            completion(shared);
    });
}

namespace WebKit {

bool WebView::showShareSheet(ShareDataWithParsedURL&& share, CompletionHandler<void(bool)>&& completion)
{
    if (!m_page || !takesShareRequestsHaiku(*m_state)) {
        completion(false);
        return true;
    }
    static uint64_t lastShare;
    const uint64_t identifier = ++lastShare;
    BMessage message(B_WEBKIT_SHARE_REQUESTED);
    message.AddMessenger("view", nativeView());
    message.AddUInt64("identifier", identifier);
    addStringHaiku(message, "origin", SecurityOrigin::create(m_page->pageLoadState().url())->toString());
    if (!share.shareData.title.isNull())
        addStringHaiku(message, "title", share.shareData.title);
    if (!share.shareData.text.isNull())
        addStringHaiku(message, "text", share.shareData.text);
    if (share.url)
        addStringHaiku(message, "url", share.url->string());
    for (size_t index = 0; index < share.files.size(); ++index) {
        auto& file = share.files[index];
        BMessage entry;
        addStringHaiku(entry, "name", file.fileName);
        addStringHaiku(entry, "type", index < share.shareData.files.size() ? share.shareData.files[index]->type() : String());
        auto bytes = file.fileData ? file.fileData->span() : std::span<const uint8_t> { };
        entry.AddData("data", B_RAW_TYPE, bytes.data(), bytes.size(), false);
        message.AddMessage("file", &entry);
    }
    pendingSharesHaiku().set(identifier, WTF::move(completion));
    if (m_state->target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) != B_OK) {
        if (auto pending = pendingSharesHaiku().take(identifier))
            pending(false);
    }
    return true;
}

} // namespace WebKit
