/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionTab.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "BrowserTabRegistryHaiku.h"
#include "PageLoadState.h"
#include "WebExtensionContext.h"
#include "WebExtensionPermission.h"
#include "WebExtensionController.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionTabParameters.h"
#include "WebPageProxy.h"
#include "WebsiteDataStore.h"
#include <WebCore/MediaProducer.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebKit {

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebExtensionTab);

WebExtensionTab::WebExtensionTab(const WebExtensionContext& context, WebPageProxy& page)
    : m_extensionContext(context)
    , m_nativePage(page)
{
}

WebExtensionContext* WebExtensionTab::extensionContext() const { return m_extensionContext.get(); }

RefPtr<WebPageProxy> WebExtensionTab::nativePage() const
{
    RefPtr page = m_nativePage.get();
    return page && !page->isClosed() ? page : nullptr;
}

bool WebExtensionTab::isValid() const
{
    RefPtr context = m_extensionContext.get();
    return context && context->isValidTab(*this);
}

bool WebExtensionTab::operator==(const WebExtensionTab& other) const { return this == &other; }
bool WebExtensionTab::isOpen() const { return m_isOpen && isValid(); }

void WebExtensionTab::didOpen()
{
    ASSERT(!m_isOpen);
    m_isOpen = true;
}

void WebExtensionTab::addChangedProperties(OptionSet<ChangedProperties> properties)
{
    m_changedProperties.add(properties);
}

void WebExtensionTab::clearChangedProperties()
{
    m_changedProperties = { };
    ++m_changedPropertiesBatch;
}

bool WebExtensionTab::extensionHasAccess() const
{
    return isValid() && (!isPrivate() || m_extensionContext->hasAccessToPrivateData());
}

bool WebExtensionTab::extensionHasPermission() const
{
    RefPtr context = m_extensionContext.get();
    return context && extensionHasAccess() && context->hasPermission(url(), const_cast<WebExtensionTab*>(this));
}

URL WebExtensionTab::nativeCommittedOrigin() const
{
    RefPtr page = nativePage();
    if (!page || !isValid())
        return { };
    auto& origin = page->pageLoadState().origin();
    return origin.isOpaque() ? URL { } : origin.toURL();
}

bool WebExtensionTab::shouldGrantPermissionsOnUserGesture() const
{
    RefPtr context = m_extensionContext.get();
    if (!context || !isOpen() || !extensionHasAccess())
        return false;
    auto origin = nativeCommittedOrigin();
    return origin.isValid() && (origin.protocolIsInHTTPFamily() || (origin.protocolIsFile() && context->hasAccessToFileURLs()));
}

bool WebExtensionTab::grantNativeTemporaryPermission()
{
    if (!shouldGrantPermissionsOnUserGesture())
        return false;
    Ref context = *m_extensionContext;
    if (!m_nativeActiveTabGrant.grant(nativeCommittedOrigin(), context->hasAccessToFileURLs()))
        return false;
    m_temporaryPermissionMatchPattern = m_nativeActiveTabGrant.pattern();
    return true;
}

bool WebExtensionTab::hasNativeTemporaryPermission(const URL& requestedURL) const
{
    RefPtr context = m_extensionContext.get();
    if (!context || !isOpen() || !extensionHasAccess() || !context->hasPermission(WebExtensionPermission::activeTab()))
        return false;
    if (!m_nativeActiveTabGrant.matchesURL(nativeCommittedOrigin(), requestedURL, context->hasAccessToFileURLs()))
        return false;
    // Read only the persistent policy here: passing this tab would recurse.
    // A current denial always overrides a previous user invocation.
    auto state = context->permissionState(requestedURL, nullptr, WebExtensionContext::PermissionStateOptions::SkipRequestedPermissions);
    return state != WebExtensionContext::PermissionState::DeniedExplicitly && state != WebExtensionContext::PermissionState::DeniedImplicitly;
}

bool WebExtensionTab::extensionHasTemporaryPermission() const
{
    return hasNativeTemporaryPermission(nativeCommittedOrigin());
}

bool WebExtensionTab::clearNativeUserGesture()
{
    bool changed = m_activeUserGesture || m_nativeActiveTabGrant.isGranted();
    m_activeUserGesture = false;
    m_nativeActiveTabGrant.clear();
    m_temporaryPermissionMatchPattern = nullptr;
    return changed;
}

void WebExtensionTab::nativeDidCommitNavigation()
{
    m_activeUserGesture = false;
    if (m_nativeActiveTabGrant.revokeForNavigation(nativeCommittedOrigin()))
        m_temporaryPermissionMatchPattern = nullptr;
}

bool WebExtensionTab::isPrivate() const
{
    RefPtr page = nativePage();
    return page && page->websiteDataStore().sessionID().isEphemeral();
}

RefPtr<WebExtensionWindow> WebExtensionTab::window() const
{
    RefPtr context = m_extensionContext.get();
    RefPtr page = nativePage();
    if (!context || !page || !isValid())
        return nullptr;
    RefPtr controller = context->extensionController();
    auto state = controller->nativeBrowserTabs()->tab(page->identifier());
    return state ? context->getOrCreateNativeWindow(state->windowIdentifier) : nullptr;
}

size_t WebExtensionTab::index() const
{
    RefPtr context = m_extensionContext.get();
    RefPtr page = nativePage();
    if (!context || !page || !isValid())
        return notFound;
    RefPtr controller = context->extensionController();
    auto state = controller->nativeBrowserTabs()->tab(page->identifier());
    return state ? state->index : notFound;
}

bool WebExtensionTab::isActive() const
{
    RefPtr context = m_extensionContext.get();
    RefPtr page = nativePage();
    if (!context || !page || !isValid())
        return false;
    RefPtr controller = context->extensionController();
    auto state = controller->nativeBrowserTabs()->tab(page->identifier());
    return state && state->active;
}

bool WebExtensionTab::isSelected() const { return isActive(); }

// What an unloaded tab shows until it loads (BWebKitContext::SetBrowserTabDiscarded).
static const BrowserTabRegistryHaiku::DiscardedTab* discardedTabHaiku(const WebExtensionContext* context, const WebPageProxy& page)
{
    RefPtr controller = context ? context->extensionController() : nullptr;
    return controller ? controller->nativeBrowserTabs()->discardedTab(page.identifier()) : nullptr;
}

String WebExtensionTab::title() const
{
    RefPtr page = nativePage();
    if (!page || !isValid())
        return nullString();
    if (auto* discarded = discardedTabHaiku(m_extensionContext.get(), *page); discarded && page->pageLoadState().activeURL().isEmpty())
        return discarded->title;
    return page->pageLoadState().title();
}

URL WebExtensionTab::url() const
{
    RefPtr page = nativePage();
    if (!page || !isValid())
        return URL { };
    if (auto* discarded = discardedTabHaiku(m_extensionContext.get(), *page); discarded && page->pageLoadState().activeURL().isEmpty())
        return URL { discarded->url };
    return page->pageLoadState().activeURL();
}

URL WebExtensionTab::pendingURL() const
{
    RefPtr page = nativePage();
    return page && isValid() ? page->pageLoadState().provisionalURL() : URL { };
}

bool WebExtensionTab::isLoadingComplete() const
{
    RefPtr page = nativePage();
    return page && isValid() && !page->pageLoadState().isLoading();
}

bool WebExtensionTab::isReaderModeAvailable() const
{
    RefPtr page = nativePage();
    RefPtr context = m_extensionContext.get();
    RefPtr controller = context ? context->extensionController() : nullptr;
    return page && isValid() && controller && controller->nativeBrowserTabs()->reader(page->identifier()).available;
}

bool WebExtensionTab::isReaderModeActive() const
{
    RefPtr page = nativePage();
    RefPtr context = m_extensionContext.get();
    RefPtr controller = context ? context->extensionController() : nullptr;
    return page && isValid() && controller && controller->nativeBrowserTabs()->reader(page->identifier()).active;
}

bool WebExtensionTab::isDiscarded() const
{
    // The browser reports its unloaded tabs (BWebKitContext::SetBrowserTabDiscarded).
    RefPtr page = nativePage();
    RefPtr context = m_extensionContext.get();
    RefPtr controller = context ? context->extensionController() : nullptr;
    return page && isValid() && controller && controller->nativeBrowserTabs()->isDiscarded(page->identifier());
}

// The browser's tab group of the tab (BWebKitContext::SetBrowserWindowTabGroups), -1 for none.
static int32_t groupIdentifierHaiku(const WebExtensionContext* context, RefPtr<WebPageProxy>&& page)
{
    RefPtr controller = context ? context->extensionController() : nullptr;
    return page && controller ? controller->nativeBrowserTabs()->groupOf(page->identifier()) : -1;
}

// What the browser, the page and extensions said of the tab beyond its place.
static const BrowserTabRegistryHaiku::TabExtras* tabExtrasHaiku(const WebExtensionContext* context, const RefPtr<WebPageProxy>& page)
{
    RefPtr controller = context ? context->extensionController() : nullptr;
    return page && controller ? controller->nativeBrowserTabs()->extrasIfExists(page->identifier()) : nullptr;
}

// Firefox's sharingState: what the page captures.
static uint8_t sharingStateHaiku(const WebPageProxy& page)
{
    using State = WebCore::MediaProducerMediaState;
    auto state = page.reportedMediaState();
    uint8_t result = 0;
    if (state.containsAny({ State::HasActiveVideoCaptureDevice, State::HasMutedVideoCaptureDevice }))
        result |= WebExtensionTabParameters::SharingCamera;
    if (state.containsAny({ State::HasActiveAudioCaptureDevice, State::HasMutedAudioCaptureDevice }))
        result |= WebExtensionTabParameters::SharingMicrophone;
    if (state.containsAny({ State::HasActiveScreenCaptureDevice, State::HasActiveWindowCaptureDevice, State::HasMutedScreenCaptureDevice, State::HasMutedWindowCaptureDevice }))
        result |= WebExtensionTabParameters::SharingScreen;
    return result;
}

static void addTabExtrasHaiku(WebExtensionTabParameters& result, const WebExtensionContext& context, const RefPtr<WebPageProxy>& page, bool hasPermission, OptionSet<WebExtensionTab::ChangedProperties> properties, bool whole)
{
    using Property = WebExtensionTab::ChangedProperties;
    auto* extras = tabExtrasHaiku(&context, page);
    if (whole || properties.contains(Property::Icon)) {
        if (hasPermission && extras && !extras->iconURL.isEmpty())
            result.favIconURL = extras->iconURL;
        else if (!whole && hasPermission)
            result.favIconURL = emptyString();
    }
    if (whole || properties.contains(Property::AutoDiscardable))
        result.autoDiscardable = extras ? extras->autoDiscardable : true;
    if (whole || properties.contains(Property::Hidden))
        result.hidden = extras && extras->hidden;
    if (whole || properties.contains(Property::Attention))
        result.attention = extras && extras->attention;
    if (whole || properties.contains(Property::SplitView))
        result.splitViewIdentifier = extras ? extras->splitView : -1;
    if ((whole || properties.contains(Property::SharingState)) && page)
        result.sharingState = sharingStateHaiku(*page);
    if (whole || properties.contains(Property::Muted)) {
        if (extras && !extras->mutedReason.isEmpty()) {
            result.mutedReason = extras->mutedReason;
            if (extras->mutedReason == "extension"_s)
                result.mutedExtensionIdentifier = extras->mutedExtension;
        }
    }
    if (!whole)
        return;
    result.frozen = false;
    if (extras && extras->lastAccessed)
        result.lastAccessed = extras->lastAccessed;
    result.successorTabIdentifier = -1;
    if (extras && extras->successor) {
        if (RefPtr successor = context.getTab(*extras->successor); successor && successor->extensionHasAccess())
            result.successorTabIdentifier = toWebAPI(successor->identifier());
    }
    if (page) {
        auto size = page->viewSize();
        if (!size.isEmpty())
            result.size = WebCore::DoubleSize { static_cast<double>(size.width()), static_cast<double>(size.height()) };
        // Chrome's pendingUrl: while a navigation has not committed.
        // Before the load starts (a tab just created), the address asked for.
        auto& loadState = page->pageLoadState();
        URL pending { loadState.provisionalURL() };
        if (pending.isEmpty())
            pending = loadState.pendingAPIRequestURL();
        if (hasPermission && pending.isValid() && pending != loadState.url() && (loadState.isLoading() || loadState.url().isEmpty()))
            result.pendingURL = WTF::move(pending);
    }
}

WebExtensionTabParameters WebExtensionTab::parameters() const
{
    WebExtensionTabParameters result;
    result.identifier = identifier();
    if (!extensionHasAccess())
        return result;
    bool hasPermission = extensionHasPermission() || m_extensionContext->hasPermission(WebExtensionPermission::tabs(), const_cast<WebExtensionTab*>(this));
    // Without permission a tab has no url, title or favIconUrl at all, as in
    // Chrome and Firefox ('url' in tab is false).
    if (hasPermission) {
        result.url = url();
        result.title = title();
    }
    RefPtr window = this->window();
    result.windowIdentifier = window ? window->identifier() : WebExtensionWindowConstants::NoneIdentifier;
    result.index = index();
    result.active = isActive();
    result.selected = isSelected();
    result.loading = !isLoadingComplete();
    result.discarded = isDiscarded();
    result.privateBrowsing = isPrivate();
    if (RefPtr page = nativePage()) {
        result.audible = page->isPlayingAudio();
        result.muted = page->isAudioMuted();
        // Cookie managers (Cookie AutoDelete) decide which cookie stores are in use
        // from tab.cookieStoreId, else from Chrome's "0"/"1". Neither matched
        // Summit's storeIds, so cookies of open tabs were treated as unused.
        result.cookieStoreIdentifier = webExtensionCookieStoreIdentifier(m_extensionContext->cookieStoreSessionHaiku(page->websiteDataStore()),
            webExtensionPackageFamily(m_extensionContext->uniqueIdentifier()));
        if (RefPtr controller = m_extensionContext->extensionController()) {
            if (auto openerPage = controller->openerPageHaiku(page->identifier())) {
                if (RefPtr opener = m_extensionContext->getTab(*openerPage); opener && opener->extensionHasAccess())
                    result.parentTabIdentifier = opener->identifier();
            }
        }
    }
    result.pinned = isPinned();
    result.readerModeAvailable = isReaderModeAvailable();
    result.showingReaderMode = isReaderModeActive();
    result.groupIdentifier = groupIdentifierHaiku(m_extensionContext.get(), nativePage());
    addTabExtrasHaiku(result, *m_extensionContext, nativePage(), hasPermission, { }, true);
    return result;
}

WebExtensionTabParameters WebExtensionTab::changedParameters(OptionSet<ChangedProperties> properties) const
{
    WebExtensionTabParameters result;
    if (!extensionHasAccess())
        return result;
    if (properties.isEmpty())
        properties = changedProperties();
    bool hasPermission = extensionHasPermission() || m_extensionContext->hasPermission(WebExtensionPermission::tabs(), const_cast<WebExtensionTab*>(this));
    // Without permission url and title changes are not reported; an update
    // left with nothing in it is not sent (WebExtensionContext::didChangeTabProperties).
    if (properties.contains(ChangedProperties::URL) && hasPermission)
        result.url = url();
    if (properties.contains(ChangedProperties::Title) && hasPermission)
        result.title = title();
    if (properties.contains(ChangedProperties::Loading))
        result.loading = !isLoadingComplete();
    if (properties.contains(ChangedProperties::Pinned))
        result.pinned = isPinned();
    if (properties.contains(ChangedProperties::Muted))
        result.muted = isMuted();
    if (properties.contains(ChangedProperties::ReaderMode)) {
        result.readerModeAvailable = isReaderModeAvailable();
        result.showingReaderMode = isReaderModeActive();
    }
    if (properties.contains(ChangedProperties::GroupIdentifier))
        result.groupIdentifier = groupIdentifierHaiku(m_extensionContext.get(), nativePage());
    if (properties.contains(ChangedProperties::PlayingAudio))
        result.audible = isPlayingAudio();
    if (properties.contains(ChangedProperties::Discarded))
        result.discarded = isDiscarded();
    addTabExtrasHaiku(result, *m_extensionContext, nativePage(), hasPermission, properties, false);
    return result;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
