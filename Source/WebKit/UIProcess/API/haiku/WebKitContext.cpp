/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebKitContext.h"

#include "APIPageConfiguration.h"
#include "BrowserCommandBrokerHaiku.h"
#include "BrowserTabRegistryHaiku.h"
#include "ContextualIdentitiesHaiku.h"
#include <cmath>
#include "DownloadRegistryHaiku.h"
#include "ExtensionPermissionPromptHaiku.h"
#include "ExtensionPackageRegistryHaiku.h"
#include "UIProcess/Extensions/haiku/WebExtensionContextMenusHaiku.h"
#include <wtf/JSONValues.h>
#include <limits>
#include "WebPageProxy.h"
#include "WebViewPrivate.h"
#include "WebViewStateHaiku.h"
#include <MessageRunner.h>
#include "WebKitView.h"
#include "WebKitEmbedding.h"
#include "WebsiteDataFetchOption.h"
#include "WebsiteDataRecord.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataType.h"
#include <Application.h>
#include <WebCore/RegistrableDomain.h>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <cstdlib>
#include <cstring>
#include <wtf/FileSystem.h>
#include <wtf/RunLoop.h>
#include <wtf/Threading.h>
#include "WebViewContextHaiku.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "SitePermissionsHaiku.h"
#include "Extensions/haiku/WebExtensionNamespacesHaiku.h"

BWebKitContext::BWebKitContext(const char* profilePath, bool privateBrowsing)
    : m_private(privateBrowsing)
{
    m_status = BWebKitInitialize();
    if (m_status == B_OK)
        m_context = WebKit::WebViewContextHaiku::create(profilePath, privateBrowsing, m_status);
}

BWebKitContext::BWebKitContext(const std::shared_ptr<BWebKitContext>& extensionHost)
    : m_private(true)
{
    m_status = BWebKitInitialize();
    if (m_status != B_OK)
        return;
    if (!extensionHost || extensionHost->InitCheck() != B_OK || extensionHost->IsPrivate()) {
        m_status = B_BAD_VALUE;
        return;
    }
    // Like the other constructor, on the application thread (WebKit's main).
    m_context = WebKit::WebViewContextHaiku::createPrivate(extensionHost->m_context);
    if (!m_context)
        m_status = B_ERROR;
}

BWebKitContext::BWebKitContext(const std::shared_ptr<BWebKitContext>& profile, uint32 container)
    : m_private(false)
    , m_container(container)
{
    m_status = BWebKitInitialize();
    if (m_status != B_OK)
        return;
    if (!profile || profile->InitCheck() != B_OK || profile->IsPrivate() || profile->Container() || !container) {
        m_status = B_BAD_VALUE;
        return;
    }
    m_context = WebKit::WebViewContextHaiku::createContainer(profile->m_context, container);
    if (!m_context)
        m_status = B_BAD_VALUE;
}

BWebKitContext::~BWebKitContext() = default;

status_t BWebKitContext::InitCheck() const { return m_status; }
bool BWebKitContext::IsPrivate() const { return m_private; }
uint32 BWebKitContext::Container() const { return m_container; }

status_t BWebKitContext::GetContainers(std::vector<BWebKitContainer>& result) const
{
    if (m_status != B_OK)
        return m_status;
    auto& containers = m_context->containers();
    if (!containers)
        return B_NOT_SUPPORTED;
    result.clear();
    for (auto& entry : containers->snapshot())
        result.push_back({ entry.identifier, entry.name, entry.color, entry.icon, entry.rgb });
    return B_OK;
}

status_t BWebKitContext::SetContainerListener(const BMessenger& listener)
{
    if (m_status != B_OK)
        return m_status;
    auto& containers = m_context->containers();
    if (!containers)
        return B_NOT_SUPPORTED;
    containers->setListener(listener);
    return B_OK;
}

// Views of a profile and of its containers belong to one family of tabs
// (one tab registry, one set of windows); a private context is its own.
static bool sameTabFamilyHaiku(const std::shared_ptr<WebKit::WebViewContextHaiku>& first, const std::shared_ptr<WebKit::WebViewContextHaiku>& second)
{
    return first == second || (first && second && &first->tabFamily() == &second->tabFamily());
}

status_t BWebKitContext::PrepareExtension(const char* path, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!path || !identifier || identifier == std::numeric_limits<uint64>::max())
        return B_BAD_VALUE;
    if (!reply.IsValid() || !reply.IsTargetLocal())
        return B_BAD_VALUE;
    auto copiedPath = String::fromUTF8(path).isolatedCopy();
    if (copiedPath.isEmpty() || !copiedPath.startsWith('/'))
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto operation = [context = m_context, path = WTF::move(copiedPath), reply, identifier]() mutable {
        context->extensionPackages()->prepare(WTF::move(path), reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

void BWebKitContext::CancelExtensionPreparation(uint64 identifier)
{
#if ENABLE(WK_WEB_EXTENSIONS)
    if (m_status == B_OK) {
        auto operation = [context = m_context, identifier] {
            context->extensionPackages()->cancel(identifier);
        };
        if (RunLoop::isMain())
            operation();
        else
            RunLoop::mainSingleton().dispatch(WTF::move(operation));
    }
#else
    UNUSED_PARAM(identifier);
#endif
}

void BWebKitContext::DiscardPreparedExtension(const char* token, const BMessenger& reply, uint64 identifier)
{
#if ENABLE(WK_WEB_EXTENSIONS)
    if (m_status == B_OK && token && (!reply.IsValid() || reply.IsTargetLocal())) {
        auto copiedToken = String::fromUTF8(token).isolatedCopy();
        auto operation = [context = m_context, token = WTF::move(copiedToken), reply, identifier] {
            context->extensionPackages()->discard(token, reply, identifier);
        };
        if (RunLoop::isMain())
            operation();
        else
            RunLoop::mainSingleton().dispatch(WTF::move(operation));
    }
#else
    UNUSED_PARAM(token);
    UNUSED_PARAM(reply);
    UNUSED_PARAM(identifier);
#endif
}

bool BWebKitContext::HasPendingExtensionPreparations() const
{
#if ENABLE(WK_WEB_EXTENSIONS)
    return m_context && m_context->extensionPackages()->hasPendingPreparations();
#else
    return false;
#endif
}

status_t BWebKitContext::LoadPreparedExtension(const char* token, const BWebKitExtensionLoadOptions& options, const BMessenger& reply, uint64 identifier)
{
    return LoadPreparedExtension(token, options, BWebKitExtensionInstallation { }, reply, identifier);
}

status_t BWebKitContext::LoadPreparedExtension(const char* token, const BWebKitExtensionLoadOptions& options,
    const BWebKitExtensionInstallation& installation, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!token || !*token || !identifier || identifier == std::numeric_limits<uint64>::max()
        || !reply.IsValid() || !reply.IsTargetLocal())
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto copiedToken = String::fromUTF8(token).isolatedCopy();
    if (copiedToken.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, token = WTF::move(copiedToken), options, installation, reply, identifier] {
        context->extensionPackages()->load(token, options, installation, reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    UNUSED_PARAM(options);
    UNUSED_PARAM(installation);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::SetExtensionPrivateAccess(const char* extensionIdentifier, bool allowed)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    if (name.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, name = WTF::move(name), allowed] {
        context->extensionPackages()->setPrivateAccess(name, allowed);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    UNUSED_PARAM(allowed);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::PreloadExtensionAction(const char* extensionIdentifier, const BMessenger& window,
    uint64 loadIdentifier, uint64 pageIdentifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !window.IsValid() || !window.IsTargetLocal() || !loadIdentifier || !pageIdentifier)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    if (name.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, name = WTF::move(name), window, loadIdentifier, pageIdentifier] {
        context->extensionPackages()->preloadAction(name, window, loadIdentifier, pageIdentifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::ExtensionNotificationClicked(const char* extensionIdentifier, const char* notification, int32 button)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !notification || !*notification || button < -1 || button > 1)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    auto identifier = String::fromUTF8(notification).isolatedCopy();
    if (name.isEmpty() || identifier.isEmpty())
        return B_BAD_VALUE;
    std::optional<uint64_t> choice;
    if (button >= 0)
        choice = button;
    auto operation = [context = m_context, name = WTF::move(name), identifier = WTF::move(identifier), choice] {
        context->extensionPackages()->notificationClicked(name, identifier, choice);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    UNUSED_PARAM(button);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::GetExtensionCommands(const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!reply.IsValid() || !reply.IsTargetLocal() || !identifier || identifier == std::numeric_limits<uint64>::max())
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto operation = [context = m_context, reply, identifier] {
        context->extensionPackages()->commands(reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::PerformExtensionCommand(const char* extensionIdentifier, const char* command, const BMessenger& window)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !command || !*command || !window.IsValid() || !window.IsTargetLocal())
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    auto commandName = String::fromUTF8(command).isolatedCopy();
    if (name.isEmpty() || commandName.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, name = WTF::move(name), commandName = WTF::move(commandName), window] {
        context->extensionPackages()->performCommand(name, commandName, window);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::SetExtensionCommandShortcut(const char* extensionIdentifier, const char* command, const char* shortcut,
    const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !command || !*command || (shortcut && std::strlen(shortcut) > 64)
        || (reply.IsValid() && (!reply.IsTargetLocal() || !identifier || identifier == std::numeric_limits<uint64>::max())))
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    auto commandName = String::fromUTF8(command).isolatedCopy();
    std::optional<String> keys;
    if (shortcut)
        keys = *shortcut ? String::fromUTF8(shortcut).isolatedCopy() : emptyString();
    if (name.isEmpty() || commandName.isEmpty() || (keys && keys->isNull()))
        return B_BAD_VALUE;
    auto operation = [context = m_context, name = WTF::move(name), commandName = WTF::move(commandName), keys = WTF::move(keys), reply, identifier] {
        context->extensionPackages()->setCommandShortcut(name, commandName, keys, reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::RemoveExtensionData(const char* extensionIdentifier, const char* package, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !reply.IsValid() || !reply.IsTargetLocal()
        || !identifier || identifier == std::numeric_limits<uint64>::max() || (package && *package && *package != '/'))
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    auto archive = package ? String::fromUTF8(package).isolatedCopy() : String();
    if (name.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, name = WTF::move(name), archive = WTF::move(archive), reply, identifier] {
        context->extensionPackages()->removeData(name, archive, reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

BWebKitView* BWebKitContext::CreateExtensionView(BRect frame, const char* name, const char* extensionIdentifier,
    const BMessenger& target, status_t* error)
{
    auto fail = [&](status_t status) -> BWebKitView* {
        if (error)
            *error = status;
        return nullptr;
    };
    if (m_status != B_OK)
        return fail(m_status);
    if (!RunLoop::isMain())
        return fail(B_BAD_THREAD_ID);
    if (!extensionIdentifier || !*extensionIdentifier || !target.IsValid() || !target.IsTargetLocal()
        || !frame.IsValid() || !std::isfinite(frame.left) || !std::isfinite(frame.top)
        || !std::isfinite(frame.right) || !std::isfinite(frame.bottom) || std::ceil(frame.Width()) + 1 > 8192 || std::ceil(frame.Height()) + 1 > 8192)
        return fail(B_BAD_VALUE);
#if ENABLE(WK_WEB_EXTENSIONS)
    auto configuration = m_context->extensionPackages()->viewConfiguration(String::fromUTF8(extensionIdentifier));
    if (!configuration)
        return fail(B_NAME_NOT_FOUND);
    auto state = std::make_shared<WebKit::WebViewStateHaiku>(target);
    state->context = m_context;
    state->status = B_OK;
    state->geometry.size = { static_cast<int>(std::ceil(frame.Width()) + 1), static_cast<int>(std::ceil(frame.Height()) + 1) };
    state->client = WebKit::WebView::createForExtensionPage(state, configuration.releaseNonNull());
    auto* view = new BWebKitView(frame, name, std::move(state));
    if (error)
        *error = view->InitCheck();
    return view;
#else
    UNUSED_PARAM(name);
    return fail(B_NOT_SUPPORTED);
#endif
}

#if ENABLE(WK_WEB_EXTENSIONS)
static bool validExtensionViewFrameHaiku(BRect frame)
{
    return frame.IsValid() && std::isfinite(frame.left) && std::isfinite(frame.top) && std::isfinite(frame.right) && std::isfinite(frame.bottom)
        && std::ceil(frame.Width()) + 1 <= 8192 && std::ceil(frame.Height()) + 1 <= 8192;
}

#endif

status_t BWebKitContext::CreateExtensionDevToolsPages(BRect frame, BWebKitView& inspected, uint64 tools, const char* theme,
    const BMessenger& target, std::vector<DevToolsPage>& pages)
{
    pages.clear();
    if (m_status != B_OK)
        return m_status;
    if (!RunLoop::isMain())
        return B_BAD_THREAD_ID;
    if (!tools || !target.IsValid() || !target.IsTargetLocal() || !validExtensionViewFrameHaiku(frame))
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto inspectedState = inspected.m_state;
    RefPtr inspectedPage = inspectedState && inspectedState->client ? inspectedState->client->page() : nullptr;
    if (!inspectedPage || inspectedPage->isClosed())
        return B_BAD_VALUE;
    auto registry = m_context->extensionPackages();
    if (!registry)
        return B_NOT_SUPPORTED;
    String themeName = theme && !std::strcmp(theme, "dark") ? "dark"_s : "light"_s;
    // As CreateExtensionView makes its view; the page is returned with it.
    auto createView = [&](const char* name, Ref<API::PageConfiguration>&& configuration, RefPtr<WebKit::WebPageProxy>& page) {
        auto state = std::make_shared<WebKit::WebViewStateHaiku>(target);
        state->context = m_context;
        state->status = B_OK;
        state->geometry.size = { static_cast<int>(std::ceil(frame.Width()) + 1), static_cast<int>(std::ceil(frame.Height()) + 1) };
        state->client = WebKit::WebView::createForExtensionPage(state, WTF::move(configuration));
        page = state->client ? state->client->page() : nullptr;
        auto* view = new BWebKitView(frame, name, std::move(state));
        if (view->InitCheck() != B_OK)
            page = nullptr;
        return view;
    };
    for (Ref extensionContext : registry->loadedContexts()) {
        auto url = extensionContext->devToolsPageURLHaiku();
        if (!url.isValid())
            continue;
        // Hidden like a background page: its timers are not throttled.
        RefPtr configuration = extensionContext->webViewConfiguration(WebKit::WebExtensionContext::WebViewPurpose::Inspector);
        if (!configuration)
            continue;
        RefPtr<WebKit::WebPageProxy> page;
        auto* view = createView("extension-devtools-page", configuration.releaseNonNull(), page);
        // Registered before it loads, so that its first script sees devtools.
        if (!page || !extensionContext->addDevToolsPageHaiku(*page, *inspectedPage, tools, 0, themeName)) {
            delete view;
            continue;
        }
        view->LoadURL(makeUTF8CString(url.string()).legacyCStringPointer());
        pages.push_back({ view, makeUTF8CString(extensionContext->uniqueIdentifier()).legacyCStringPointer() });
    }
    return B_OK;
#else
    UNUSED_PARAM(inspected);
    UNUSED_PARAM(theme);
    return B_NOT_SUPPORTED;
#endif
}

BWebKitView* BWebKitContext::CreateExtensionDevToolsPanel(BRect frame, uint64 panel, const BMessenger& target, status_t* error)
{
    auto fail = [&](status_t status) -> BWebKitView* {
        if (error)
            *error = status;
        return nullptr;
    };
    if (m_status != B_OK)
        return fail(m_status);
    if (!RunLoop::isMain())
        return fail(B_BAD_THREAD_ID);
    if (!panel || !target.IsValid() || !target.IsTargetLocal() || !validExtensionViewFrameHaiku(frame))
        return fail(B_BAD_VALUE);
#if ENABLE(WK_WEB_EXTENSIONS)
    auto registry = m_context->extensionPackages();
    if (!registry)
        return fail(B_NOT_SUPPORTED);
    // As CreateExtensionView makes its view; the page is returned with it.
    auto createView = [&](const char* name, Ref<API::PageConfiguration>&& configuration, RefPtr<WebKit::WebPageProxy>& page) {
        auto state = std::make_shared<WebKit::WebViewStateHaiku>(target);
        state->context = m_context;
        state->status = B_OK;
        state->geometry.size = { static_cast<int>(std::ceil(frame.Width()) + 1), static_cast<int>(std::ceil(frame.Height()) + 1) };
        state->client = WebKit::WebView::createForExtensionPage(state, WTF::move(configuration));
        page = state->client ? state->client->page() : nullptr;
        auto* view = new BWebKitView(frame, name, std::move(state));
        if (view->InitCheck() != B_OK)
            page = nullptr;
        return view;
    };
    for (Ref extensionContext : registry->loadedContexts()) {
        auto details = extensionContext->devToolsPanelHaiku(panel);
        if (!details)
            continue;
        RefPtr inspected = details->inspected.get();
        RefPtr configuration = extensionContext->webViewConfiguration(WebKit::WebExtensionContext::WebViewPurpose::Tab);
        if (!inspected || !configuration)
            return fail(B_NAME_NOT_FOUND);
        RefPtr<WebKit::WebPageProxy> page;
        auto* view = createView("extension-devtools-panel", configuration.releaseNonNull(), page);
        if (!page || !extensionContext->addDevToolsPageHaiku(*page, *inspected, details->tools, panel, details->theme)) {
            delete view;
            return fail(B_ERROR);
        }
        view->LoadURL(makeUTF8CString(details->url.string()).legacyCStringPointer());
        if (error)
            *error = B_OK;
        return view;
    }
    return fail(B_NAME_NOT_FOUND);
#else
    return fail(B_NOT_SUPPORTED);
#endif
}

status_t BWebKitContext::DevToolsExtensionEvent(uint64 tools, const char* event, const char* argumentJSON, uint64 panel)
{
    if (m_status != B_OK)
        return m_status;
    if (!tools || !event || !*event)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(event).isolatedCopy();
    auto argument = argumentJSON ? String::fromUTF8(argumentJSON).isolatedCopy() : String();
    if (argument.isNull() && argumentJSON)
        return B_BAD_VALUE;
    auto operation = [context = m_context, tools, name = WTF::move(name), argument = WTF::move(argument), panel] {
        auto registry = context->extensionPackages();
        if (!registry)
            return;
        for (Ref extensionContext : registry->loadedContexts())
            extensionContext->devToolsEventHaiku(tools, name, argument, panel);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    UNUSED_PARAM(argumentJSON);
    UNUSED_PARAM(panel);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::UnloadExtension(const char* extensionIdentifier, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !identifier || identifier == std::numeric_limits<uint64>::max()
        || !reply.IsValid() || !reply.IsTargetLocal())
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto copiedIdentifier = String::fromUTF8(extensionIdentifier).isolatedCopy();
    if (copiedIdentifier.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, extensionIdentifier = WTF::move(copiedIdentifier), reply, identifier] {
        context->extensionPackages()->unload(extensionIdentifier, reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::SetExtensionActionListener(const BMessenger& listener)
{
    if (m_status != B_OK)
        return m_status;
    if (!RunLoop::isMain())
        return B_BAD_THREAD_ID;
#if ENABLE(WK_WEB_EXTENSIONS)
    return m_context->extensionPackages()->setActionListener(listener);
#else
    UNUSED_PARAM(listener);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::GetExtensionActions(const BMessenger& window, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!window.IsValid() || !window.IsTargetLocal() || !reply.IsValid() || !reply.IsTargetLocal()
        || !identifier || identifier == std::numeric_limits<uint64>::max())
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto operation = [context = m_context, window, reply, identifier] {
        context->extensionPackages()->actions(window, reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::ActivateExtensionAction(const char* extensionIdentifier, const BMessenger& window,
    uint64 loadIdentifier, uint64 pageIdentifier, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !window.IsValid() || !window.IsTargetLocal()
        || !reply.IsValid() || !reply.IsTargetLocal() || !identifier || identifier == std::numeric_limits<uint64>::max()
        || !loadIdentifier || !pageIdentifier)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    if (name.isEmpty())
        return B_BAD_VALUE;
    auto operation = [context = m_context, name = WTF::move(name), window, loadIdentifier, pageIdentifier, reply, identifier] {
        context->extensionPackages()->activateAction(name, window, loadIdentifier, pageIdentifier, reply, identifier);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}

#if ENABLE(WK_WEB_EXTENSIONS)
// Firefox's OnClickData {modifiers, button} from a click on the browser's own
// buttons and menus; pages see Command as Control (NativeWebEventsHaiku.cpp).
static Vector<String> extensionClickModifiersHaiku(uint32 modifiers)
{
    Vector<String> names;
    if (modifiers & B_SHIFT_KEY)
        names.append("Shift"_s);
    if (modifiers & B_CONTROL_KEY)
        names.append("Alt"_s);
    if (modifiers & B_COMMAND_KEY)
        names.append("Ctrl"_s);
    if (modifiers & B_OPTION_KEY)
        names.append("Command"_s);
    return names;
}

static String extensionClickDataHaiku(uint32 modifiers, int32 button)
{
    Ref data = JSON::Object::create();
    Ref names = JSON::Array::create();
    for (auto& name : extensionClickModifiersHaiku(modifiers))
        names->pushString(name);
    data->setArray("modifiers"_s, WTF::move(names));
    data->setInteger("button"_s, button);
    return data->toJSONString();
}

// The page of a view of this context's family, on the main thread.
static std::optional<WebKit::WebPageProxyIdentifier> extensionViewPageHaiku(const std::shared_ptr<WebKit::WebViewStateHaiku>& state)
{
    if (!state || state->closed || !state->client || !state->client->page())
        return std::nullopt;
    return state->client->page()->identifier();
}
#endif

status_t BWebKitContext::ActivateExtensionAction(const char* extensionIdentifier, const BMessenger& window,
    uint64 loadIdentifier, uint64 pageIdentifier, const BMessenger& reply, uint64 identifier,
    bool pageAction, uint32 modifiers, int32 button)
{
    if (m_status != B_OK)
        return m_status;
    if (!extensionIdentifier || !*extensionIdentifier || !window.IsValid() || !window.IsTargetLocal()
        || !reply.IsValid() || !reply.IsTargetLocal() || !identifier || identifier == std::numeric_limits<uint64>::max()
        || !loadIdentifier || !pageIdentifier)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = String::fromUTF8(extensionIdentifier).isolatedCopy();
    if (name.isEmpty())
        return B_BAD_VALUE;
    auto clickData = extensionClickDataHaiku(modifiers, button).isolatedCopy();
    auto operation = [context = m_context, name = WTF::move(name), window, loadIdentifier, pageIdentifier, reply, identifier, pageAction, clickData = WTF::move(clickData)] {
        context->extensionPackages()->activateAction(name, window, loadIdentifier, pageIdentifier, reply, identifier, pageAction, clickData);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
    return B_OK;
#else
    UNUSED_PARAM(pageAction);
    UNUSED_PARAM(modifiers);
    UNUSED_PARAM(button);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::GetExtensionMenu(const char* extensionIdentifier, const char* menuContext, BWebKitView* tab,
    const BMessenger& reply, uint64 identifier, bool pageAction, const char* bookmarkIdentifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!menuContext || !reply.IsValid() || !reply.IsTargetLocal() || !identifier || identifier == std::numeric_limits<uint64>::max())
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = extensionIdentifier ? String::fromUTF8(extensionIdentifier).isolatedCopy() : String();
    auto kind = String::fromUTF8(menuContext).isolatedCopy();
    auto bookmark = bookmarkIdentifier ? String::fromUTF8(bookmarkIdentifier).isolatedCopy() : String();
    auto state = tab ? tab->m_state : nullptr;
    RunLoop::mainSingleton().dispatch([context = m_context, name = WTF::move(name), kind = WTF::move(kind), bookmark = WTF::move(bookmark), state, reply, identifier, pageAction] {
        context->extensionPackages()->extensionMenu(name, kind, extensionViewPageHaiku(state), pageAction, bookmark, reply, identifier);
    });
    return B_OK;
#else
    UNUSED_PARAM(extensionIdentifier);
    UNUSED_PARAM(tab);
    UNUSED_PARAM(pageAction);
    UNUSED_PARAM(bookmarkIdentifier);
    return B_NOT_SUPPORTED;
#endif
}

void BWebKitContext::PerformExtensionMenuItem(uint64 token, uint32 modifiers, int32 button)
{
    if (m_status != B_OK || !token)
        return;
#if ENABLE(WK_WEB_EXTENSIONS) && ENABLE(CONTEXT_MENUS)
    RunLoop::mainSingleton().dispatch([token, modifiers, button] {
        WebKit::performExtensionMenuItemHaiku(token, extensionClickModifiersHaiku(modifiers), button);
    });
#else
    UNUSED_PARAM(modifiers);
    UNUSED_PARAM(button);
#endif
}

void BWebKitContext::ExtensionMenuClosed()
{
    if (m_status != B_OK)
        return;
#if ENABLE(WK_WEB_EXTENSIONS)
    RunLoop::mainSingleton().dispatch([context = m_context] {
        context->extensionPackages()->extensionMenuClosed();
    });
#endif
}

status_t BWebKitContext::NotifyExtensionUIEvent(const char* extensionIdentifier, const char* event, const char* json, BWebKitView* tab)
{
    if (m_status != B_OK)
        return m_status;
    if (!event || !*event)
        return B_BAD_VALUE;
#if ENABLE(WK_WEB_EXTENSIONS)
    auto name = extensionIdentifier ? String::fromUTF8(extensionIdentifier).isolatedCopy() : String();
    auto kind = String::fromUTF8(event).isolatedCopy();
    auto arguments = json ? String::fromUTF8(json).isolatedCopy() : String("{}"_s);
    auto state = tab ? tab->m_state : nullptr;
    RunLoop::mainSingleton().dispatch([context = m_context, name = WTF::move(name), kind = WTF::move(kind), arguments = WTF::move(arguments), state] {
        context->extensionPackages()->uiEvent(name, kind, arguments, extensionViewPageHaiku(state));
    });
    return B_OK;
#else
    UNUSED_PARAM(extensionIdentifier);
    UNUSED_PARAM(json);
    UNUSED_PARAM(tab);
    return B_NOT_SUPPORTED;
#endif
}

status_t BWebKitContext::SetExtensionPermissionListener(const BMessenger& listener)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    auto prompts = m_context->permissionPrompts();
    return prompts ? prompts->setListener(listener) : B_NOT_SUPPORTED;
}

void BWebKitContext::RespondToExtensionPermissionRequest(const char* identifier, bool allowed)
{
    if (m_status != B_OK || !identifier)
        return;
    auto copiedIdentifier = String::fromUTF8(identifier).isolatedCopy();
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, identifier = WTF::move(copiedIdentifier), allowed] {
        if (auto prompts = context->permissionPrompts())
            prompts->respond(identifier, allowed);
    });
}

void BWebKitContext::CancelExtensionPermissionRequests()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context] {
        if (auto prompts = context->permissionPrompts())
            prompts->cancelAll();
    });
}

status_t BWebKitContext::SetDownloadListener(const BMessenger& listener)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    return m_context->downloads()->setListener(listener);
}

status_t BWebKitContext::SetDownloadDirectory(const char* directory)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    return m_context->downloads()->setDirectory(directory);
}

void BWebKitContext::CancelDownload(uint64 identifier)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, identifier] {
        context->downloads()->cancel(identifier);
    });
}

void BWebKitContext::CancelAllDownloads()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context] {
        context->downloads()->cancelAll();
    });
}

void BWebKitContext::PauseDownload(uint64 identifier)
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, identifier] {
        context->downloads()->pause(identifier);
    });
}

void BWebKitContext::PauseAllDownloads()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context] {
        context->downloads()->pauseAll();
    });
}

void BWebKitContext::SetDownloadDestination(uint64 identifier, const char* path)
{
    if (m_status != B_OK || !identifier)
        return;
    auto chosen = String::fromUTF8(path ? path : "");
    if (path && *path && chosen.isNull())
        chosen = emptyString();
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, identifier, chosen = WTF::move(chosen).isolatedCopy()] {
        context->downloads()->setDestination(identifier, chosen);
    });
}

status_t BWebKitContext::SetKeepFailedDownloads(bool keep)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    return m_context->downloads()->setKeepFailedDownloads(keep);
}

status_t BWebKitContext::ResumeDownload(const char* url, const char* path, const char* validator, int64 expectedSize,
    const BMessenger& view, uint64* identifier)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    if (!url || !*url || !identifier)
        return B_BAD_VALUE;
    auto address = String::fromUTF8(url);
    auto file = String::fromUTF8(path ? path : "");
    auto check = String::fromUTF8(validator ? validator : "");
    if (address.isNull() || (path && *path && file.isNull()) || (validator && *validator && check.isNull()))
        return B_BAD_VALUE;
    uint64_t created = 0;
    auto status = m_context->resumeDownload(address, file, check, expectedSize, view, created);
    if (status == B_OK)
        *identifier = created;
    return status;
}

bool BWebKitContext::HasPendingDownloads() const
{
    return m_context && m_context->downloads()->hasPendingDownloads();
}

status_t BWebKitContext::SetBrowserCommandListener(const BMessenger& listener)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    auto commands = m_context->browserCommands();
    return commands ? commands->setListener(listener) : B_NOT_SUPPORTED;
}

void BWebKitContext::RespondToBrowserCommand(uint64 identifier, status_t status,
    const std::vector<BWebKitView*>& createdViews, const char* error)
{
    if (m_status != B_OK || !identifier)
        return;
    std::vector<std::shared_ptr<WebKit::WebViewStateHaiku>> states;
    states.reserve(createdViews.size());
    for (auto* view : createdViews) {
        if (!view) {
            // A host that lost its new view must not report a successful tab.
            status = status == B_OK ? B_BAD_VALUE : status;
            continue;
        }
        states.push_back(view->m_state);
    }
    auto description = error ? String::fromUTF8(error).isolatedCopy() : String();
    // Always queue, even on the application thread: a preceding
    // SetBrowserWindowTabs submission must reach the registry first.
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, states = std::move(states), identifier, status, description = WTF::move(description)]() mutable {
        auto commands = context->browserCommands();
        if (!commands)
            return;
        WebKit::BrowserCommandBrokerHaiku::Result result { status, WTF::move(description), { } };
        for (auto& state : states) {
            if (!sameTabFamilyHaiku(state->context, context) || state->closed || !state->client || !state->client->page() || state->client->page()->isClosed()) {
                if (result.status == B_OK)
                    result.status = !sameTabFamilyHaiku(state->context, context) ? B_BAD_VALUE : B_CANCELED;
                continue;
            }
            result.createdPages.append(state->client->page()->identifier());
        }
        if (result.status != B_OK)
            result.createdPages.clear();
        commands->respond(identifier, WTF::move(result));
    });
}

void BWebKitContext::RespondToBrowserCommandWithData(uint64 identifier, status_t status, const char* json, const char* error)
{
    if (m_status != B_OK || !identifier)
        return;
    auto data = json ? String::fromUTF8(json).isolatedCopy() : String();
    auto description = error ? String::fromUTF8(error).isolatedCopy() : String();
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, identifier, status, data = WTF::move(data), description = WTF::move(description)]() mutable {
        if (auto commands = context->browserCommands())
            commands->respond(identifier, WebKit::BrowserCommandBrokerHaiku::Result { status, WTF::move(description), { }, WTF::move(data) });
    });
}

void BWebKitContext::SetBrowserWindowTabs(const BMessenger& window, const std::vector<BWebKitView*>& views,
    BWebKitView* activeView, bool focused, const BMessenger& reply, uint64 identifier)
{
    auto respond = [reply, identifier](status_t error, uint64 windowIdentifier, int32 tabCount, int32 activeIndex) {
        if (!reply.IsValid())
            return;
        BMessage result(B_WEBKIT_BROWSER_WINDOW_UPDATED);
        result.AddUInt64("identifier", identifier);
        result.AddInt32("error", error);
        if (error == B_OK) {
            result.AddUInt64("window_identifier", windowIdentifier);
            result.AddInt32("tab_count", tabCount);
            result.AddInt32("active_index", activeIndex);
        }
        auto status = reply.SendMessage(&result, static_cast<BHandler*>(nullptr), 0);
        if (status == B_WOULD_BLOCK || status == B_TIMED_OUT)
            BMessageRunner::StartSending(reply, &result, 10000, 1);
    };
    if (m_status != B_OK) {
        respond(m_status, 0, 0, -1);
        return;
    }
    if (views.size() > static_cast<size_t>(std::numeric_limits<int32>::max())) {
        respond(B_BAD_VALUE, 0, 0, -1);
        return;
    }
    std::vector<std::shared_ptr<WebKit::WebViewStateHaiku>> states;
    states.reserve(views.size());
    int32 activeIndex = -1;
    for (size_t index = 0; index < views.size(); ++index) {
        auto* view = views[index];
        if (!view) {
            respond(B_BAD_VALUE, 0, 0, -1);
            return;
        }
        states.push_back(view->m_state);
        if (view == activeView)
            activeIndex = static_cast<int32>(index);
    }
    if (activeView && activeIndex == -1) {
        respond(B_BAD_VALUE, 0, 0, -1);
        return;
    }
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, states = std::move(states), window, focused, activeIndex, respond] {
        Vector<WebKit::WebPageProxyIdentifier> pages;
        for (auto& state : states) {
            if (!sameTabFamilyHaiku(state->context, context)) {
                respond(B_BAD_VALUE, 0, 0, -1);
                return;
            }
            if (state->closed || !state->client || !state->client->page() || state->client->page()->isClosed()) {
                respond(B_CANCELED, 0, 0, -1);
                return;
            }
            pages.append(state->client->page()->identifier());
        }
        auto activePage = activeIndex >= 0 ? std::optional { pages[activeIndex] } : std::nullopt;
        auto result = context->browserTabs()->update(window, pages, activePage, focused);
        respond(result ? B_OK : result.error(), result ? *result : 0, static_cast<int32>(pages.size()), activeIndex);
    });
}

void BWebKitContext::SetBrowserTabDiscarded(BWebKitView* view, bool discarded, const char* url, const char* title)
{
    if (m_status != B_OK || !view)
        return;
    std::optional<WebKit::BrowserTabRegistryHaiku::DiscardedTab> tab;
    if (discarded)
        tab = WebKit::BrowserTabRegistryHaiku::DiscardedTab { String::fromUTF8(url ? url : "").isolatedCopy(), String::fromUTF8(title ? title : "").isolatedCopy() };
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, state = view->m_state, tab = WTF::move(tab)]() mutable {
        if (!sameTabFamilyHaiku(state->context, context) || state->closed || !state->client || !state->client->page())
            return;
        context->browserTabs()->setDiscarded(state->client->page()->identifier(), WTF::move(tab));
    });
}

// {extension: {key: value JSON}} as the browser kept it (TABS "sessionValue").
static HashMap<String, HashMap<String, String>> sessionValuesHaiku(const String& json)
{
    HashMap<String, HashMap<String, String>> result;
    RefPtr value = JSON::Value::parseJSON(json);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return result;
    for (auto& extension : object->keys()) {
        RefPtr values = object->getObject(extension);
        if (!values)
            continue;
        HashMap<String, String> entries;
        for (auto& key : values->keys()) {
            auto text = values->getString(key);
            if (!text.isNull() && text.length() <= 1024 * 1024)
                entries.set(key, text);
        }
        if (!entries.isEmpty())
            result.set(extension, WTF::move(entries));
    }
    return result;
}

void BWebKitContext::SetBrowserTabProperties(BWebKitView* view, const BMessage& properties)
{
    if (m_status != B_OK || !view)
        return;
    std::optional<bool> hidden, attention;
    std::optional<int32_t> splitView;
    std::optional<String> sessionValues;
    bool flag;
    int32 number;
    const char* text;
    if (properties.FindBool("hidden", &flag) == B_OK)
        hidden = flag;
    if (properties.FindBool("attention", &flag) == B_OK)
        attention = flag;
    if (properties.FindInt32("split_view", &number) == B_OK)
        splitView = std::max<int32>(number, -1);
    if (properties.FindString("session_values", &text) == B_OK)
        sessionValues = String::fromUTF8(text).isolatedCopy();
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, state = view->m_state, hidden, attention, splitView, sessionValues = WTF::move(sessionValues)] {
        if (!sameTabFamilyHaiku(state->context, context) || state->closed || !state->client || !state->client->page())
            return;
        auto page = state->client->page()->identifier();
        auto registry = context->browserTabs();
        auto& extras = registry->extras(page);
        uint32_t changes = 0;
        if (hidden && *hidden != extras.hidden) {
            extras.hidden = *hidden;
            changes |= WebKit::BrowserTabRegistryHaiku::TabChangeHidden;
        }
        if (attention && *attention != extras.attention) {
            extras.attention = *attention;
            changes |= WebKit::BrowserTabRegistryHaiku::TabChangeAttention;
        }
        if (splitView && *splitView != extras.splitView) {
            extras.splitView = *splitView;
            changes |= WebKit::BrowserTabRegistryHaiku::TabChangeSplitView;
        }
        if (sessionValues)
            extras.sessionValues = sessionValuesHaiku(*sessionValues);
        registry->tabDidChange(page, changes);
    });
}

void BWebKitContext::SetBrowserWindowProperties(const BMessenger& window, const BMessage& properties)
{
    if (m_status != B_OK || !window.IsValid())
        return;
    const char* text;
    std::optional<String> type, state, sessionValues;
    if (properties.FindString("type", &text) == B_OK && (!strcmp(text, "normal") || !strcmp(text, "popup")))
        type = String::fromUTF8(text).isolatedCopy();
    if (properties.FindString("state", &text) == B_OK
        && (!strcmp(text, "normal") || !strcmp(text, "minimized") || !strcmp(text, "maximized") || !strcmp(text, "fullscreen")))
        state = String::fromUTF8(text).isolatedCopy();
    if (properties.FindString("session_values", &text) == B_OK)
        sessionValues = String::fromUTF8(text).isolatedCopy();
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, window, type = WTF::move(type), state = WTF::move(state), sessionValues = WTF::move(sessionValues)] {
        auto& extras = context->browserTabs()->windowExtras(window);
        if (type)
            extras.type = *type;
        if (state)
            extras.state = *state;
        if (sessionValues)
            extras.sessionValues = sessionValuesHaiku(*sessionValues);
    });
}

void BWebKitContext::SetBrowserTabReplaced(BWebKitView* old, BWebKitView* replacement)
{
    if (m_status != B_OK || !old || !replacement || old == replacement)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, oldState = old->m_state, newState = replacement->m_state] {
        if (!sameTabFamilyHaiku(oldState->context, context) || !sameTabFamilyHaiku(newState->context, context)
            || !oldState->client || !oldState->client->page() || !newState->client || !newState->client->page() || newState->closed)
            return;
        auto oldPage = oldState->client->page()->identifier();
        auto newPage = newState->client->page()->identifier();
        context->browserTabs()->setReplacement(oldPage, newPage);
        // The copy keeps the opener (Tree Style Tab's tree).
        Ref controller = context->extensionController();
        if (auto opener = controller->openerPageHaiku(oldPage); opener && !controller->openerPageHaiku(newPage))
            controller->setOpenerPageHaiku(newPage, *opener);
    });
}

void BWebKitContext::SetBrowserTabReader(BWebKitView* view, bool available, bool active)
{
    if (m_status != B_OK || !view)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, state = view->m_state, available, active] {
        if (!sameTabFamilyHaiku(state->context, context) || state->closed || !state->client || !state->client->page())
            return;
        auto page = state->client->page()->identifier();
        if (context->browserTabs()->setReader(page, { available, active }))
            Ref { context->extensionController() }->didChangeTabReaderModeHaiku(page);
    });
}

void BWebKitContext::SetBrowserTabPinned(BWebKitView* view, bool pinned)
{
    if (m_status != B_OK || !view)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, state = view->m_state, pinned] {
        if (!sameTabFamilyHaiku(state->context, context) || state->closed || !state->client || !state->client->page())
            return;
        context->browserTabs()->setPinned(state->client->page()->identifier(), pinned);
    });
}

void BWebKitContext::SetBrowserWindowTabGroups(const BMessenger& window, const std::vector<BWebKitTabGroup>& groups)
{
    if (m_status != B_OK)
        return;
    struct Group {
        int32 identifier;
        String title, color;
        bool collapsed;
        std::vector<std::shared_ptr<WebKit::WebViewStateHaiku>> states;
    };
    std::vector<Group> submitted;
    for (auto& group : groups) {
        Group copy { group.identifier, String::fromUTF8(group.title.c_str()).isolatedCopy(), String::fromUTF8(group.color.c_str()).isolatedCopy(), group.collapsed, { } };
        for (auto* view : group.views) {
            if (view)
                copy.states.push_back(view->m_state);
        }
        submitted.push_back(WTF::move(copy));
    }
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, window, submitted = WTF::move(submitted)] {
        Vector<WebKit::BrowserTabRegistryHaiku::TabGroup> groups;
        for (auto& group : submitted) {
            WebKit::BrowserTabRegistryHaiku::TabGroup copy;
            copy.identifier = group.identifier;
            copy.title = group.title;
            copy.color = group.color;
            copy.collapsed = group.collapsed;
            for (auto& state : group.states) {
                if (sameTabFamilyHaiku(state->context, context) && !state->closed && state->client && state->client->page() && !state->client->page()->isClosed())
                    copy.pages.append(state->client->page()->identifier());
            }
            groups.append(WTF::move(copy));
        }
        context->browserTabs()->setWindowGroups(window, WTF::move(groups));
    });
}

void BWebKitContext::NotifyHistoryChanged(const char* event, const char* json)
{
    if (m_status != B_OK || !event || !json)
        return;
    std::optional<WebKit::WebExtensionEventListenerType> type;
    if (!strcmp(event, "visited"))
        type = WebKit::WebExtensionEventListenerType::HistoryOnVisited;
    else if (!strcmp(event, "removed"))
        type = WebKit::WebExtensionEventListenerType::HistoryOnVisitRemoved;
    else if (!strcmp(event, "titleChanged"))
        type = WebKit::WebExtensionEventListenerType::HistoryOnTitleChanged;
    if (!type)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, type = *type, json = String::fromUTF8(json).isolatedCopy()] {
        Ref controller = context->extensionController();
        controller->didChangeHistoryHaiku(type, json);
    });
}

void BWebKitContext::NotifyExtensionEvent(const char* event, const char* json)
{
    if (m_status != B_OK || !event || !json)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, event = String::fromUTF8(event).isolatedCopy(), json = String::fromUTF8(json).isolatedCopy()] {
        Ref controller = context->extensionController();
        WebKit::dispatchExtensionNamespaceEventHaiku(controller.get(), event, json);
    });
}

void BWebKitContext::NotifyBookmarksChanged(const char* event, const char* identifier, const char* json)
{
    if (m_status != B_OK || !event || !identifier || !json)
        return;
    std::optional<WebKit::WebExtensionEventListenerType> type;
    if (!strcmp(event, "created"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnCreated;
    else if (!strcmp(event, "removed"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnRemoved;
    else if (!strcmp(event, "changed"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnChanged;
    else if (!strcmp(event, "moved"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnMoved;
    else if (!strcmp(event, "childrenReordered"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnChildrenReordered;
    else if (!strcmp(event, "importBegan"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnImportBegan;
    else if (!strcmp(event, "importEnded"))
        type = WebKit::WebExtensionEventListenerType::BookmarksOnImportEnded;
    if (!type)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, type = *type, identifier = String::fromUTF8(identifier).isolatedCopy(), json = String::fromUTF8(json).isolatedCopy()] {
        Ref controller = context->extensionController();
        controller->didChangeBookmarksHaiku(type, identifier, json);
    });
}

void BWebKitContext::NotifySessionsChanged()
{
    if (m_status != B_OK)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context] {
        Ref controller = context->extensionController();
        controller->didChangeSessionsHaiku();
    });
}

namespace WebKit {
// UIProcess/Extensions/haiku/WebExtensionManagementHaiku.h (not on this file's include path).
void webExtensionsChangedHaiku(WebExtensionController&, const String& event, const String& extension, const String& json);
}

void BWebKitContext::NotifyExtensionsChanged(const char* event, const char* extension, const char* json)
{
    if (m_status != B_OK || !event || !extension || !json)
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, event = String::fromUTF8(event).isolatedCopy(), extension = String::fromUTF8(extension).isolatedCopy(), json = String::fromUTF8(json).isolatedCopy()] {
        Ref controller = context->extensionController();
        WebKit::webExtensionsChangedHaiku(controller, event, extension, json);
    });
}

void BWebKitContext::SetBrowserWindowFrame(const BMessenger& window, BRect frame)
{
    if (m_status != B_OK || !window.IsValid() || !frame.IsValid())
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, window, frame] {
        context->browserTabs()->setFrame(window, frame);
    });
}

void BWebKitContext::SetExtensionActionAnchor(const BMessenger& window, const char* extensionIdentifier, BRect button)
{
    if (m_status != B_OK || !window.IsValid() || !extensionIdentifier || !*extensionIdentifier)
        return;
    auto extension = String::fromUTF8(extensionIdentifier);
    if (extension.isNull())
        return;
    WTF::RunLoop::mainSingleton().dispatch([context = m_context, window, extension = WTF::move(extension).isolatedCopy(), button] {
        context->browserTabs()->setActionAnchor(window, extension, button);
    });
}

void BWebKitContext::AllowServerCertificate(const char* host, const char* sha256)
{
    if (m_status != B_OK || !host || !*host || !sha256 || !*sha256)
        return;
    auto operation = [context = m_context, host = String::fromUTF8(host).isolatedCopy(),
        sha256 = String::fromUTF8(sha256).isolatedCopy()] {
        context->allowServerCertificate(host, sha256);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::ForgetServerCertificates(const char* host)
{
    if (m_status != B_OK)
        return;
    auto operation = [context = m_context, host = String::fromUTF8(host ? host : "").isolatedCopy()] {
        context->forgetServerCertificates(host);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

// Runs operation on the WebKit main thread with the context's site permissions.
template<typename Operation>
static void withSitePermissionsHaiku(const std::shared_ptr<WebKit::WebViewContextHaiku>& context, Operation&& operation)
{
    auto run = [context, operation = std::forward<Operation>(operation)]() mutable {
        if (auto permissions = context->sitePermissions())
            operation(*permissions);
    };
    if (RunLoop::isMain())
        run();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(run));
}

status_t BWebKitContext::SetPermissionListener(const BMessenger& listener)
{
    if (m_status != B_OK)
        return m_status;
    withSitePermissionsHaiku(m_context, [listener](WebKit::SitePermissionsHaiku& permissions) {
        permissions.setListener(listener);
    });
    return B_OK;
}

void BWebKitContext::RespondToPermissionRequest(uint64 identifier, bool allowed)
{
    if (m_status != B_OK)
        return;
    withSitePermissionsHaiku(m_context, [identifier, allowed](WebKit::SitePermissionsHaiku& permissions) {
        permissions.respond(identifier, allowed);
    });
}

void BWebKitContext::RespondToMediaPermissionRequest(uint64 identifier, bool allowed, const char* deviceId)
{
    RespondToMediaPermissionRequest(identifier, allowed, deviceId, false);
}

void BWebKitContext::RespondToMediaPermissionRequest(uint64 identifier, bool allowed, const char* deviceId, bool shareAudio)
{
    if (m_status != B_OK)
        return;
    withSitePermissionsHaiku(m_context, [identifier, allowed, shareAudio, deviceId = String::fromUTF8(deviceId ? deviceId : "").isolatedCopy()](WebKit::SitePermissionsHaiku& permissions) {
        permissions.respond(identifier, allowed, deviceId, shareAudio);
    });
}

void BWebKitContext::SetSitePermission(const char* permission, const char* origin, int32 state)
{
    if (m_status != B_OK || !permission || !origin || !*origin)
        return;
    if (!std::strcmp(permission, "autoplay") || !std::strcmp(permission, "popups")
        || !std::strcmp(permission, "cross-site-tracking") || !std::strcmp(permission, "cross-site-cookies")
        || !std::strcmp(permission, "content-blocker") || !std::strcmp(permission, "fingerprinting")
#if USE(SUMMIT)
        // Summit's shields (#319, #337).
        || !std::strcmp(permission, "cookie-notices") || !std::strcmp(permission, "annoyances")
        || !std::strcmp(permission, "javascript") || !std::strcmp(permission, "https-only")
#endif
        ) {
        auto operation = [context = m_context, policy = String::fromUTF8(permission).isolatedCopy(),
            origin = String::fromUTF8(origin).isolatedCopy(), state] {
            context->setSitePolicy(policy, origin, state);
        };
        if (RunLoop::isMain())
            operation();
        else
            RunLoop::mainSingleton().dispatch(WTF::move(operation));
        return;
    }
    auto kind = WebKit::SitePermissionsHaiku::kindForName(String::fromUTF8(permission));
    if (!kind)
        return;
    std::optional<bool> allowed;
    if (state >= 0)
        allowed = state > 0;
    withSitePermissionsHaiku(m_context, [kind = *kind, origin = String::fromUTF8(origin).isolatedCopy(), allowed](WebKit::SitePermissionsHaiku& permissions) {
        permissions.setDecision(kind, origin, allowed);
    });
}

void BWebKitContext::SetFingerprintingScriptHosts(const std::vector<std::string>& sites)
{
    if (m_status != B_OK)
        return;
    Vector<String> hosts;
    for (auto& site : sites)
        hosts.append(String::fromUTF8(site.c_str()).isolatedCopy());
    auto operation = [context = m_context, hosts = WTF::move(hosts)]() mutable {
        context->setFingerprintingScriptHosts(WTF::move(hosts));
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::NotificationClicked(uint64 identifier)
{
    if (m_status != B_OK)
        return;
    withSitePermissionsHaiku(m_context, [identifier](WebKit::SitePermissionsHaiku& permissions) {
        permissions.notificationClicked(identifier);
    });
}

void BWebKitContext::NotificationClosed(uint64 identifier)
{
    if (m_status != B_OK)
        return;
    withSitePermissionsHaiku(m_context, [identifier](WebKit::SitePermissionsHaiku& permissions) {
        permissions.notificationClosed(identifier);
    });
}

void BWebKitContext::SetGeolocationPosition(double latitude, double longitude, double accuracy, double timestamp)
{
    if (m_status != B_OK)
        return;
    withSitePermissionsHaiku(m_context, [=](WebKit::SitePermissionsHaiku& permissions) {
        permissions.setPosition(latitude, longitude, accuracy, timestamp);
    });
}

void BWebKitContext::GeolocationUnavailable(const char* message)
{
    if (m_status != B_OK)
        return;
    withSitePermissionsHaiku(m_context, [message = String::fromUTF8(message ? message : "").isolatedCopy()](WebKit::SitePermissionsHaiku& permissions) {
        permissions.positionUnavailable(message);
    });
}

status_t BWebKitContext::EnableRemoteAutomation(const char* address, uint16 port, const char* browserName, const char* browserVersion)
{
    if (m_status != B_OK)
        return m_status;
    if (!be_app || be_app->Thread() != find_thread(nullptr))
        return B_BAD_THREAD_ID;
    if (m_private || m_container)
        return B_NOT_ALLOWED;
    if (!address || !*address || !port)
        return B_BAD_VALUE;
    return m_context->enableRemoteAutomation(String::fromUTF8(address), port,
        String::fromUTF8(browserName ? browserName : ""), String::fromUTF8(browserVersion ? browserVersion : ""));
}

// B_WEBKIT_DATA_* as WebKit's types: those removed by time (or whole), and
// the storage removed per origin (so that extensions' own origins can stay).
static void websiteDataTypesHaiku(uint32 types, OptionSet<WebKit::WebsiteDataType>& timed, OptionSet<WebKit::WebsiteDataType>& byOrigin)
{
    using WebKit::WebsiteDataType;
    // Camera and microphone ids' salts and HTTP authentication go with the
    // cookies, the origin private file system with the storage (#424).
    if (types & B_WEBKIT_DATA_COOKIES)
        timed.add({ WebsiteDataType::Cookies, WebsiteDataType::DeviceIdHashSalt, WebsiteDataType::Credentials });
    if (types & B_WEBKIT_DATA_CACHE)
        timed.add({ WebsiteDataType::DiskCache, WebsiteDataType::MemoryCache });
    if (types & B_WEBKIT_DATA_TRACKING_RECORDS)
        timed.add(WebsiteDataType::ResourceLoadStatistics);
    if (types & B_WEBKIT_DATA_LOCAL_STORAGE)
        byOrigin.add({ WebsiteDataType::LocalStorage, WebsiteDataType::SessionStorage, WebsiteDataType::FileSystem });
    if (types & B_WEBKIT_DATA_INDEXED_DB)
        byOrigin.add(WebsiteDataType::IndexedDBDatabases);
    if (types & B_WEBKIT_DATA_SERVICE_WORKERS)
        byOrigin.add({ WebsiteDataType::ServiceWorkerRegistrations, WebsiteDataType::DOMCache });
}

static OptionSet<WebKit::WebsiteDataType> websiteDataTypesHaiku(uint32 types)
{
    OptionSet<WebKit::WebsiteDataType> timed, byOrigin;
    websiteDataTypesHaiku(types, timed, byOrigin);
    return timed | byOrigin;
}

// A site's record without extensions' own origins; false when nothing is left.
static bool websiteRecordWithoutExtensionsHaiku(WebKit::WebsiteDataRecord& record)
{
    record.origins.removeIf([](const WebCore::SecurityOriginData& origin) {
        return (origin.protocol() == "webkit-extension"_s || origin.protocol() == "chrome-extension"_s || origin.protocol() == "moz-extension"_s);
    });
    return !record.origins.isEmpty() || !record.cookieHostNames.isEmpty();
}

// Every store has a network process of its own on Haiku (WebsiteDataStore's
// networkProcessForSession), and the browser asks every container's store
// for its data sizes or clears them all (Preferences, Clear Browsing Data,
// browsingData). That started a network process for each container, which
// then stayed until Summit quit (four on the laptop, never used again). Once
// a container's data operations are done and, 30 s later, none of its pages
// is open, no other operation runs and nothing downloads, its network
// process ends; the next use starts it again.
static HashMap<WebKit::WebsiteDataStore*, unsigned>& containerDataOperationsHaiku()
{
    static NeverDestroyed<HashMap<WebKit::WebsiteDataStore*, unsigned>> operations;
    return operations;
}

static void beginContainerDataOperationHaiku(const std::shared_ptr<WebKit::WebViewContextHaiku>& context)
{
    if (context->container())
        ++containerDataOperationsHaiku().add(&context->dataStore(), 0).iterator->value;
}

static void endContainerDataOperationHaiku(const std::shared_ptr<WebKit::WebViewContextHaiku>& context)
{
    if (!context->container())
        return;
    auto& operations = containerDataOperationsHaiku();
    Ref store = context->dataStore();
    auto found = operations.find(store.ptr());
    if (found != operations.end() && !--found->value)
        operations.remove(found);
    RunLoop::mainSingleton().dispatchAfter(30_s, [weakContext = std::weak_ptr<WebKit::WebViewContextHaiku>(context)] {
        auto context = weakContext.lock();
        if (!context)
            return;
        Ref store = context->dataStore();
        if (!store->networkProcessIfExists() || containerDataOperationsHaiku().contains(store.ptr()))
            return;
        if (context->downloads() && context->downloads()->hasPendingDownloads())
            return;
        for (auto& pool : WebKit::WebProcessPool::allProcessPools()) {
            for (auto& process : pool->processes()) {
                if (process->websiteDataStore() == store.ptr())
                    return;
            }
        }
        store->terminateNetworkProcess();
    });
}

void BWebKitContext::FetchWebsiteDataSizes(uint32 types, const BMessenger& reply, uint64 identifier)
{
    if (m_status != B_OK) {
        BMessage message(B_WEBKIT_WEBSITE_DATA_SIZES);
        message.AddUInt64("identifier", identifier);
        message.AddString("error", "The website data could not be opened");
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
        return;
    }
    auto operation = [context = m_context, types, reply, identifier] {
        Ref store = context->dataStore();
        beginContainerDataOperationHaiku(context);
        store->fetchData(websiteDataTypesHaiku(types), WebKit::WebsiteDataFetchOption::ComputeSizes,
            [context, reply, identifier](Vector<WebKit::WebsiteDataRecord> records) mutable {
                endContainerDataOperationHaiku(context);
                BMessage message(B_WEBKIT_WEBSITE_DATA_SIZES);
                message.AddUInt64("identifier", identifier);
                for (auto& record : records) {
                    if (record.displayName.isEmpty() || !websiteRecordWithoutExtensionsHaiku(record))
                        continue;
                    message.AddString("site", makeUTF8CString(record.displayName).legacyCStringPointer());
                    message.AddUInt64("size", record.size ? record.size->totalSize : 0);
                }
                reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
            });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::SetNetworkSettings(const char* json)
{
    if (m_status != B_OK)
        return;
    auto operation = [context = m_context, json = String::fromUTF8(json ? json : "").isolatedCopy()]() mutable {
        context->setNetworkSettings(WTF::move(json));
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::SetNavigationFilter(std::shared_ptr<BWebKitNavigationFilter> filter)
{
    if (m_status != B_OK)
        return;
    auto operation = [context = m_context, filter = WTF::move(filter)]() mutable {
        context->setNavigationFilter(WTF::move(filter));
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
namespace WebKit {
// WebExtensionContextAPIProxyHaiku.cpp
void setExtensionProxyHandlerHaiku(Function<void(const String&, const String&, const String&, const String&)>&&);
void setExtensionPrivacyDefaultsHaiku(const String&);
void setExtensionPrivacyHandlerHaiku(Function<void(const String&, const String&)>&&);
}
#endif

void BWebKitContext::SetExtensionPrivacyDefaults(const std::string& json)
{
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
    auto operation = [json = String::fromUTF8(json.c_str())]() {
        WebKit::setExtensionPrivacyDefaultsHaiku(json);
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
#else
    (void)json;
#endif
}

void BWebKitContext::SetExtensionPrivacyHandler(std::function<void(const std::string&, const std::string&)> handler)
{
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
    auto operation = [handler = WTF::move(handler)]() mutable {
        if (!handler) {
            WebKit::setExtensionPrivacyHandlerHaiku(nullptr);
            return;
        }
        WebKit::setExtensionPrivacyHandlerHaiku([handler = WTF::move(handler)](const String& regularJSON, const String& privateJSON) {
            handler(makeUTF8CString(regularJSON).toStdString(), makeUTF8CString(privateJSON).toStdString());
        });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
#else
    (void)handler;
#endif
}

void BWebKitContext::SetExtensionProxyHandler(std::function<void(const std::string&, const std::string&, const std::string&, const std::string&)> handler)
{
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
    auto operation = [handler = WTF::move(handler)]() mutable {
        if (!handler) {
            WebKit::setExtensionProxyHandlerHaiku(nullptr);
            return;
        }
        WebKit::setExtensionProxyHandlerHaiku([handler = WTF::move(handler)](const String& regularJSON, const String& regularExtension,
            const String& privateJSON, const String& privateExtension) {
            handler(makeUTF8CString(regularJSON).toStdString(), makeUTF8CString(regularExtension).toStdString(), makeUTF8CString(privateJSON).toStdString(),
                makeUTF8CString(privateExtension).toStdString());
        });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
#else
    (void)handler;
#endif
}

void BWebKitContext::HadUserInteraction(const char* site, std::function<void(bool)> answer)
{
    if (!answer)
        return;
    if (m_status != B_OK || !site || !*site) {
        answer(false);
        return;
    }
    auto operation = [context = m_context, site = String::fromUTF8(site).isolatedCopy(), answer = WTF::move(answer)]() mutable {
        URL url { site.contains("://"_s) ? site : makeString("https://"_s, site) };
        if (!url.isValid() || !context->dataStore().trackingPreventionEnabled()) {
            answer(false);
            return;
        }
        context->dataStore().hasHadUserInteraction(url, [answer = WTF::move(answer)](bool interacted) {
            answer(interacted);
        });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::RemoveWebsiteDataOfSites(uint32 types, const std::vector<std::string>& sites, const BMessenger& reply, uint64 identifier)
{
    auto respond = [reply, identifier](const char* error) {
        BMessage message(B_WEBKIT_WEBSITE_DATA_REMOVED);
        message.AddUInt64("identifier", identifier);
        if (error)
            message.AddString("error", error);
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    };
    if (m_status != B_OK) {
        respond("The website data could not be opened");
        return;
    }
    HashSet<String> names;
    for (const auto& site : sites) {
        if (!site.empty())
            names.add(String::fromUTF8(site.c_str()).isolatedCopy());
    }
    auto operation = [context = m_context, types, names = WTF::move(names), respond] {
        Ref store = context->dataStore();
        const auto dataTypes = websiteDataTypesHaiku(types);
        beginContainerDataOperationHaiku(context);
        store->fetchData(dataTypes, { }, [context, store, dataTypes, names, respond](Vector<WebKit::WebsiteDataRecord> records) mutable {
            Vector<WebKit::WebsiteDataRecord> removable;
            for (auto& record : records) {
                if (names.contains(record.displayName) && websiteRecordWithoutExtensionsHaiku(record))
                    removable.append(WTF::move(record));
            }
            if (removable.isEmpty()) {
                endContainerDataOperationHaiku(context);
                respond(nullptr);
                return;
            }
            store->removeData(dataTypes, removable, [context, respond] {
                endContainerDataOperationHaiku(context);
                respond(nullptr);
            });
        });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::RemoveWebsiteDataSince(uint32 types, int64 since, const std::vector<std::string>& hosts, const BMessenger& reply,
    uint64 identifier)
{
    auto respond = [reply, identifier](const char* error) {
        BMessage message(B_WEBKIT_WEBSITE_DATA_REMOVED);
        message.AddUInt64("identifier", identifier);
        if (error)
            message.AddString("error", error);
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    };
    if (m_status != B_OK) {
        respond("The website data could not be opened");
        return;
    }
    HashSet<String> domains;
    for (const auto& host : hosts) {
        auto domain = WebCore::RegistrableDomain::uncheckedCreateFromHost(String::fromUTF8(host.c_str()));
        if (!domain.isEmpty())
            domains.add(domain.string().isolatedCopy());
    }
    auto operation = [context = m_context, types, since, domains = WTF::move(domains), respond] {
        using WebKit::WebsiteDataType;
        OptionSet<WebsiteDataType> timed;
        OptionSet<WebsiteDataType> bySite;
        websiteDataTypesHaiku(types, timed, bySite);
        Ref store = context->dataStore();
        auto pending = std::make_shared<unsigned>(2);
        beginContainerDataOperationHaiku(context);
        auto finished = [pending, respond, context] {
            if (!--*pending) {
                endContainerDataOperationHaiku(context);
                respond(nullptr);
            }
        };
        if (timed)
            store->removeData(timed, WallTime::fromRawSeconds(std::max<int64>(since, 0)), [finished] { finished(); });
        else
            finished();
        if (!bySite || domains.isEmpty()) {
            finished();
            return;
        }
        store->fetchData(bySite, { }, [store, bySite, domains, finished](Vector<WebKit::WebsiteDataRecord> records) mutable {
            Vector<WebKit::WebsiteDataRecord> removable;
            for (auto& record : records) {
                record.origins.removeIf([&](const WebCore::SecurityOriginData& origin) {
                    return (origin.protocol() == "webkit-extension"_s || origin.protocol() == "chrome-extension"_s || origin.protocol() == "moz-extension"_s)
                        || !domains.contains(WebCore::RegistrableDomain::uncheckedCreateFromHost(origin.host()).string());
                });
                if (!record.origins.isEmpty())
                    removable.append(WTF::move(record));
            }
            if (removable.isEmpty()) {
                finished();
                return;
            }
            store->removeData(bySite, removable, WTF::move(finished));
        });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitContext::RemoveWebsiteData(uint32 types, const BMessenger& reply, uint64 identifier, bool includeExtensions)
{
    auto respond = [reply, identifier](const char* error) {
        BMessage message(B_WEBKIT_WEBSITE_DATA_REMOVED);
        message.AddUInt64("identifier", identifier);
        if (error)
            message.AddString("error", error);
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    };
    if (m_status != B_OK) {
        respond("The website data could not be opened");
        return;
    }
    auto operation = [context = m_context, types, includeExtensions, respond] {
        using WebKit::WebsiteDataType;
        // Cookies and caches are removed whole; storage is removed per origin
        // so that extensions' own origins can be kept.
        OptionSet<WebsiteDataType> whole;
        OptionSet<WebsiteDataType> byOrigin;
        websiteDataTypesHaiku(types, whole, byOrigin);
        if (types & B_WEBKIT_DATA_CACHE) {
            // The scripts' compiled code (CachedScriptSourceProviderHaiku.cpp).
            const char* bytecode = getenv("WEBKIT_HAIKU_BYTECODE_CACHE");
            if (context->dataStore().isPersistent() && bytecode && *bytecode == '/') {
                Thread::create("Bytecode cache removal"_s, [path = String::fromUTF8(bytecode)] {
                    FileSystem::deleteNonEmptyDirectory(path);
                })->detach();
            }
        }
        if (includeExtensions) {
            whole.add(byOrigin);
            byOrigin = { };
        }
        Ref store = context->dataStore();
        auto pending = std::make_shared<unsigned>(2);
        beginContainerDataOperationHaiku(context);
        auto finished = [pending, respond, context] {
            if (!--*pending) {
                endContainerDataOperationHaiku(context);
                respond(nullptr);
            }
        };
        if (whole)
            store->removeData(whole, WallTime::fromRawSeconds(0), [finished] { finished(); });
        else
            finished();
        if (!byOrigin) {
            finished();
            return;
        }
        store->fetchData(byOrigin, { }, [store, byOrigin, finished](Vector<WebKit::WebsiteDataRecord> records) mutable {
            Vector<WebKit::WebsiteDataRecord> removable;
            for (auto& record : records) {
                record.origins.removeIf([](const WebCore::SecurityOriginData& origin) {
                    return (origin.protocol() == "webkit-extension"_s || origin.protocol() == "chrome-extension"_s || origin.protocol() == "moz-extension"_s);
                });
                if (!record.origins.isEmpty())
                    removable.append(WTF::move(record));
            }
            if (removable.isEmpty()) {
                finished();
                return;
            }
            store->removeData(byOrigin, removable, WTF::move(finished));
        });
    };
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}
