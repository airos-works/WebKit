/*
 *  Copyright (C) 2000 Harri Porten (porten@kde.org)
 *  Copyright (c) 2000 Daniel Molkentin (molkentin@kde.org)
 *  Copyright (c) 2000 Stefan Schimanski (schimmi@kde.org)
 *  Copyright (C) 2003-2025 Apple Inc. All rights reserved.
 *  Copyright (C) 2008 Nokia Corporation and/or its subsidiary(-ies)
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "config.h"
#include "Navigator.h"

#if USE(DAWN)
#include "Modules/WebGPU/Dawn/WebGPUCreateDawn.h"
#endif
#if ENABLE(WEBUSB)
#include "HID.h"
#include "USB.h"
#endif
#if ENABLE(WEB_BLUETOOTH)
#include "Bluetooth.h"
#endif

#include "AdvancedPrivacyProtections.h"
#include "BadgeClient.h"
#include "Chrome.h"
#include "ChromeClient.h"
#include "ProtocolHandlerUtilities.h"
#include "CookieJar.h"
#include "DOMMimeType.h"
#include "DOMMimeTypeArray.h"
#include "DOMPlugin.h"
#include "DOMPluginArray.h"
#include "DocumentPage.h"
#include "DocumentQuirks.h"
#include "FrameInlines.h"
#include "FrameLoader.h"
#include "GPU.h"
#include "Geolocation.h"
#include "JSDOMPromiseDeferred.h"
#include "LoaderStrategy.h"
#include "LocalFrameInlines.h"
#include "LocalFrameLoaderClient.h"
#include "LocalizedStrings.h"
#include "NavigatorUAData.h"
#include "PermissionsPolicy.h"
#include "PlatformStrategies.h"
#include "PluginData.h"
#include "ResourceLoadObserver.h"
#include "ScriptController.h"
#include "ScriptWrappableInlines.h"
#include "SecurityOrigin.h"
#include "Settings.h"
#include "ShareData.h"
#include "ShareDataReader.h"
#include "SharedBuffer.h"
#include "UserAgentStringData.h"
#include "UserAgentStringParser.h"
#include "inspector/InspectorInstrumentation.h"
#include <JavaScriptCore/ConsoleTypes.h>
#include <optional>
#include <wtf/Borrow.h>
#include <wtf/Language.h>
#include <wtf/RunLoop.h>
#include <wtf/StdLibExtras.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/WeakPtr.h>

namespace WebCore {
#if ENABLE(WEBUSB)
USB& Navigator::usb()
{
    if (!m_usb)
        m_usb = USB::create(*document());
    return *m_usb;
}
HID& Navigator::hid()
{
    if (!m_hid)
        m_hid = HID::create(*document());
    return *m_hid;
}
#endif
#if ENABLE(WEB_BLUETOOTH)
Bluetooth& Navigator::bluetooth()
{
    if (!m_bluetooth)
        m_bluetooth = Bluetooth::create(*document());
    return *m_bluetooth;
}
#endif


WTF_MAKE_TZONE_ALLOCATED_IMPL(Navigator);

Navigator::Navigator(ScriptExecutionContext* context, LocalDOMWindow& window)
    : NavigatorBase(context)
    , LocalDOMWindowProperty(&window)
{
}

Navigator::~Navigator() = default;

String Navigator::appVersion() const
{
    RefPtr frame = this->frame();
    if (!frame)
        return String();
    if (frame->settings().webAPIStatisticsEnabled())
        ResourceLoadObserver::singleton().logNavigatorAPIAccessed(*protect(frame->document()), NavigatorAPIsAccessed::AppVersion);
    return NavigatorBase::appVersion();
}

const String& Navigator::userAgent() const
{
    RefPtr frame = this->frame();
    if (!frame || !frame->page())
        return m_userAgent;
    if (frame->settings().webAPIStatisticsEnabled())
        ResourceLoadObserver::singleton().logNavigatorAPIAccessed(*protect(frame->document()), NavigatorAPIsAccessed::UserAgent);

#if PLATFORM(IOS_FAMILY)
    if (RefPtr document = frame->document(); document && document->quirks().needsChromeOSNavigatorUserAgentQuirk(*document)) {
        static NeverDestroyed<String> chromeOSUserAgent = "Mozilla/5.0 (X11; CrOS x86_64 15917.71.0) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/127.0.0.0 Safari/537.36"_s;
        return chromeOSUserAgent.get();
    }
#endif

    if (m_userAgent.isNull())
        m_userAgent = frame->loader().userAgent(protect(frame->document())->url());
    return m_userAgent;
}

String Navigator::platform() const
{
    RefPtr frame = this->frame();
    if (!frame || !frame->page())
        return m_platform;

    if (m_platform.isNull())
        m_platform = frame->loader().navigatorPlatform();

    if (m_platform.isNull())
        m_platform = NavigatorBase::platform();
    return m_platform;
}

void Navigator::userAgentChanged()
{
    m_userAgent = String();
}

bool Navigator::onLine() const
{
    return platformStrategies()->loaderStrategy()->isOnLine();
}

#if ENABLE(CUSTOM_PROTOCOL_HANDLERS)
static ExceptionOr<URL> normalizeProtocolHandler(Document& document, const String& scheme, const String& value)
{
    if (!isAllowedProtocolHandlerScheme(scheme))
        return Exception { ExceptionCode::SecurityError, "This scheme cannot be registered by a website."_s };
    if (!value.contains("%s"_s))
        return Exception { ExceptionCode::SyntaxError, "A protocol handler URL must contain %s."_s };
    auto url = document.encodingParseURL(value);
    if (!url.isValid())
        return Exception { ExceptionCode::SyntaxError, "Invalid protocol handler URL."_s };
    if (!url.protocolIsInHTTPFamily() || !document.securityOrigin().isSameOriginAs(SecurityOrigin::create(url)))
        return Exception { ExceptionCode::SecurityError, "A protocol handler must be an HTTP(S) URL on this origin."_s };
    if (!document.isFullyActive())
        return Exception { ExceptionCode::InvalidStateError, "The registering document is not active."_s };
    return url;
}

ExceptionOr<void> Navigator::registerProtocolHandler(const String& scheme, const String& value)
{
    RefPtr document = this->document();
    RefPtr frame = this->frame();
    if (!document || !frame || !frame->page())
        return Exception { ExceptionCode::InvalidStateError };
    auto normalizedScheme = scheme.convertToASCIILowercase();
    auto result = normalizeProtocolHandler(*document, normalizedScheme, value);
    if (result.hasException())
        return result.releaseException();
    frame->page()->chrome().client().protocolHandlerRequested(*frame, normalizedScheme, result.releaseReturnValue(), false);
    return { };
}

ExceptionOr<void> Navigator::unregisterProtocolHandler(const String& scheme, const String& value)
{
    RefPtr document = this->document();
    RefPtr frame = this->frame();
    if (!document || !frame || !frame->page())
        return Exception { ExceptionCode::InvalidStateError };
    auto normalizedScheme = scheme.convertToASCIILowercase();
    auto result = normalizeProtocolHandler(*document, normalizedScheme, value);
    if (result.hasException())
        return result.releaseException();
    frame->page()->chrome().client().protocolHandlerRequested(*frame, normalizedScheme, result.releaseReturnValue(), true);
    return { };
}
#endif

static std::optional<URL> shareableURLForShareData(ScriptExecutionContext& context, const ShareData& data)
{
    if (data.url.isNull())
        return std::nullopt;

    auto url = context.encodingParseURL(data.url);
    if (!url.isValid())
        return std::nullopt;
    if (!url.protocolIsInHTTPFamily())
        return std::nullopt;

    return url;
}

static bool validateWebSharePolicy(Document& document)
{
    return PermissionsPolicy::isFeatureEnabled(PermissionsPolicy::Feature::WebShare, document);
}

bool Navigator::canShare(Document& document, const ShareData& data)
{
    if (!document.isFullyActive() || !validateWebSharePolicy(document))
        return false;

    bool hasShareableFiles = document.settings().webShareFileAPIEnabled() && !data.files.isEmpty();

    if (data.title.isNull() && data.text.isNull() && data.url.isNull() && !hasShareableFiles)
        return false;

    return data.url.isNull() || shareableURLForShareData(document, data);
}

void Navigator::share(Document& document, const ShareData& data, Ref<DeferredPromise>&& promise)
{
    if (!document.isFullyActive()) {
        promise->reject(ExceptionCode::InvalidStateError);
        return;
    }

    if (!validateWebSharePolicy(document)) {
        promise->reject(ExceptionCode::NotAllowedError, "Third-party iframes are not allowed to call share() unless explicitly allowed via Feature-Policy (web-share)"_s);
        return;
    }

    if (m_hasPendingShare) {
        promise->reject(ExceptionCode::InvalidStateError, "share() is already in progress"_s);
        return;
    }

    RefPtr window = this->window();
    if (!window || !window->consumeTransientActivation()) {
        promise->reject(ExceptionCode::NotAllowedError);
        return;
    }

    if (!canShare(document, data)) {
        promise->reject(ExceptionCode::TypeError);
        return;
    }

    std::optional<URL> url = shareableURLForShareData(document, data);
    ShareDataWithParsedURL shareData = {
        data,
        url,
        { },
        ShareDataOriginator::Web,
    };
    if (document.settings().webShareFileAPIEnabled() && !data.files.isEmpty()) {
        RefPtr loader = m_loader;
        if (loader)
            loader->cancel();

        loader = ShareDataReader::create([this, protectedThis = Ref { *this }, promise = WTF::move(promise)](ExceptionOr<ShareDataWithParsedURL&> readData) mutable {
            showShareData(readData, WTF::move(promise));
        });
        m_loader = loader.copyRef();
        loader->start(&document, WTF::move(shareData));
        return;
    }
    this->showShareData(shareData, WTF::move(promise));
}

void Navigator::showShareData(ExceptionOr<ShareDataWithParsedURL&> readData, Ref<DeferredPromise>&& promise)
{
    if (readData.hasException()) {
        promise->reject(readData.releaseException());
        return;
    }

    RefPtr frame = this->frame();
    if (!frame || !frame->page())
        return;

    m_hasPendingShare = true;

    if (frame->page()->isControlledByAutomation()) {
        RunLoop::mainSingleton().dispatch([promise = WTF::move(promise), weakThis = WeakPtr { *this }] {
            if (weakThis)
                weakThis->m_hasPendingShare = false;
            promise->resolve();
        });
        return;
    }

    auto shareData = readData.returnValue();

    frame->page()->chrome().showShareSheet(WTF::move(shareData), [promise = WTF::move(promise), weakThis = WeakPtr { *this }](bool completed) {
        if (weakThis)
            weakThis->m_hasPendingShare = false;
        if (completed) {
            promise->resolve();
            return;
        }
        promise->reject(Exception { ExceptionCode::AbortError, "Abort due to cancellation of share."_s });
    });
}

// https://html.spec.whatwg.org/multipage/system-state.html#pdf-viewing-support
// Section 8.9.1.6 states that if pdfViewerEnabled is true, we must return a list
// of exactly five PDF view plugins, in a particular order.
constexpr ASCIILiteral genericPDFViewerName { "PDF Viewer"_s };

static const Vector<String>& dummyPDFPluginNames()
{
    static NeverDestroyed<Vector<String>> dummyPluginNames(std::initializer_list<String> {
        genericPDFViewerName,
        "Chrome PDF Viewer"_s,
        "Chromium PDF Viewer"_s,
        "Microsoft Edge PDF Viewer"_s,
        "WebKit built-in PDF"_s,
    });
    return dummyPluginNames;
}

void Navigator::initializePluginAndMimeTypeArrays()
{
    if (m_plugins)
        return;

    RefPtr frame = this->frame();
    bool needsEmptyNavigatorPluginsQuirk = frame && frame->document() && protect(frame->document())->quirks().shouldNavigatorPluginsBeEmpty();
    if (!frame || !frame->page() || needsEmptyNavigatorPluginsQuirk) {
        if (needsEmptyNavigatorPluginsQuirk)
            protect(frame->document())->addConsoleMessage(MessageSource::Other, MessageLevel::Info, "QUIRK: Navigator plugins / mimeTypes empty on marcus.com. More information at https://bugs.webkit.org/show_bug.cgi?id=248798"_s);
        m_plugins = DOMPluginArray::create(*this);
        m_mimeTypes = DOMMimeTypeArray::create(*this);
        return;
    }

    m_pdfViewerEnabled = frame->loader().client().canShowMIMEType("application/pdf"_s);
    if (!m_pdfViewerEnabled) {
        m_plugins = DOMPluginArray::create(*this);
        m_mimeTypes = DOMMimeTypeArray::create(*this);
        return;
    }

    // macOS uses a PDF Plugin (which may be disabled). Other ports handle PDF's through native
    // platform views outside the engine, or use pdf.js.
    PluginInfo pdfPluginInfo = protect(frame->page())->pluginData().builtInPDFPlugin().value_or(PluginData::dummyPDFPluginInfo());

    Vector<Ref<DOMPlugin>> domPlugins;
    Vector<Ref<DOMMimeType>> domMimeTypes;

    // https://html.spec.whatwg.org/multipage/system-state.html#pdf-viewing-support
    // Section 8.9.1.6 states that if pdfViewerEnabled is true, we must return a list
    // of exactly five PDF view plugins, in a particular order. They also must return
    // a specific plain English string for 'Navigator.plugins[x].description':
    constexpr auto navigatorPDFDescription = "Portable Document Format"_s;
    for (auto& currentDummyName : borrow(dummyPDFPluginNames())) {
        pdfPluginInfo.name = currentDummyName;
        pdfPluginInfo.desc = navigatorPDFDescription;
        domPlugins.append(DOMPlugin::create(*this, pdfPluginInfo));

        // Register the copy of the PluginInfo using the generic 'PDF Viewer' name
        // as the handler for PDF MIME type to match the specification.
        if (currentDummyName == genericPDFViewerName)
            domMimeTypes.appendVector(borrow(domPlugins)->last()->mimeTypes());
    }

    m_plugins = DOMPluginArray::create(*this, WTF::move(domPlugins));
    m_mimeTypes = DOMMimeTypeArray::create(*this, WTF::move(domMimeTypes));
}

DOMPluginArray& Navigator::plugins()
{
    if (RefPtr frame = this->frame(); frame && frame->settings().webAPIStatisticsEnabled())
        ResourceLoadObserver::singleton().logNavigatorAPIAccessed(*protect(frame->document()), NavigatorAPIsAccessed::Plugins);

    initializePluginAndMimeTypeArrays();
    return *m_plugins;
}

DOMMimeTypeArray& Navigator::mimeTypes()
{
    if (RefPtr frame = this->frame(); frame && frame->settings().webAPIStatisticsEnabled())
        ResourceLoadObserver::singleton().logNavigatorAPIAccessed(*protect(frame->document()), NavigatorAPIsAccessed::MimeTypes);

    initializePluginAndMimeTypeArrays();
    return *m_mimeTypes;
}

bool Navigator::pdfViewerEnabled()
{
    // https://html.spec.whatwg.org/multipage/system-state.html#pdf-viewing-support
    initializePluginAndMimeTypeArrays();
    return m_pdfViewerEnabled;
}

bool Navigator::cookieEnabled() const
{
    RefPtr frame = this->frame();
    if (!frame)
        return false;

    if (frame->settings().webAPIStatisticsEnabled())
        ResourceLoadObserver::singleton().logNavigatorAPIAccessed(*protect(frame->document()), NavigatorAPIsAccessed::CookieEnabled);

    RefPtr page = frame->page();
    if (!page)
        return false;

    if (!page->settings().cookieEnabled())
        return false;

    RefPtr document = frame->document();
    if (!document)
        return false;

    return page->cookieJar().cookiesEnabled(*document);
}

#if ENABLE(NAVIGATOR_STANDALONE)

bool Navigator::standalone() const
{
    auto* frame = this->frame();
    return frame && frame->settings().standalone();
}

#endif

#if HAVE(WEBGPU_IMPLEMENTATION) || USE(DAWN)
// Used both for the first backing of navigator.gpu and for each one that replaces a lost backing.
static RefPtr<WebGPUIntegration> createGPUForWebGPU(LocalFrame& frame)
{
    if (!frame.settings().webGPUEnabled())
        return nullptr;
    RefPtr page = frame.page();
    if (!page)
        return nullptr;
#if USE(DAWN)
    // WebGPU on Dawn runs in the web process (as WebGL does on this port), on the main
    // thread's Dawn instance (Modules/WebGPU/Dawn).
    return createDawnGPU();
#else
    return page->chrome().createGPUForWebGPU();
#endif
}
#endif

GPU* Navigator::gpu()
{
#if HAVE(WEBGPU_IMPLEMENTATION) || USE(DAWN)
    if (!m_gpuForWebGPU) {
        RefPtr frame = this->frame();
        if (!frame)
            return nullptr;
        RefPtr gpu = createGPUForWebGPU(*frame);
        if (!gpu)
            return nullptr;

        lazyInitialize(m_gpuForWebGPU, GPU::create(*gpu, [weakFrame = WeakPtr { *frame }] -> RefPtr<WebGPUIntegration> {
            RefPtr frame = weakFrame;
            if (!frame)
                return nullptr;
            return createGPUForWebGPU(*frame);
        }));
#if USE(SUMMIT)
        // Fingerprinting protection (Summit #323): no GPU names.
        if (RefPtr page = frame->page(); page && page->advancedPrivacyProtections().contains(AdvancedPrivacyProtections::FingerprintingProtections))
            m_gpuForWebGPU->setHidesAdapterInfo(true);
#endif
    }
#endif

    return m_gpuForWebGPU.get();
}

Page* Navigator::page()
{
    auto* frame = this->frame();
    return frame ? frame->page() : nullptr;
}

const Document* Navigator::document() const
{
    auto* frame = this->frame();
    return frame ? frame->document() : nullptr;
}

Document* Navigator::document()
{
    auto* frame = this->frame();
    return frame ? frame->document() : nullptr;
}

void Navigator::setAppBadge(ScriptExecutionContext& callingContext, std::optional<unsigned long long> badge, Ref<DeferredPromise>&& promise)
{
    RefPtr frame = this->frame();
    if (!frame) {
        promise->reject(ExceptionCode::InvalidStateError);
        return;
    }

    RefPtr page = frame->page();
    if (!page) {
        promise->reject(ExceptionCode::InvalidStateError);
        return;
    }

    RefPtr document = frame->document();
    if (document && !document->isFullyActive()) {
        promise->reject(ExceptionCode::InvalidStateError);
        return;
    }

    RefPtr callingOrigin = callingContext.securityOrigin();
    if (!callingOrigin) {
        promise->reject(ExceptionCode::InvalidStateError);
        return;
    }

    Ref topOrigin = callingContext.topOrigin();
    if (!callingOrigin->isSameOriginAs(topOrigin.get())) {
        promise->reject(ExceptionCode::SecurityError);
        return;
    }

    page->badgeClient().setAppBadge(frame.get(), SecurityOriginData::fromFrame(*frame), badge);
    promise->resolve();
}

void Navigator::clearAppBadge(ScriptExecutionContext& callingContext, Ref<DeferredPromise>&& promise)
{
    setAppBadge(callingContext, 0, WTF::move(promise));
}

int Navigator::maxTouchPoints() const
{
#if ENABLE(IOS_TOUCH_EVENTS) && !PLATFORM(MACCATALYST)
    RefPtr document = this->document();
    if (document && (document->quirks().needsZeroMaxTouchPointsQuirk() || document->settings().shouldReportZeroMaxTouchPoints()))
        return 0;

    return 5;
#else
    return 0;
#endif
}

NavigatorUAData& Navigator::userAgentData() const
{
    RefPtr frame = this->frame();
    if (frame && frame->page()) {
        RefPtr client = frame->loader().client();
        if (client->hasCustomUserAgent() || (frame->document() && protect(frame->document())->quirks().needsCustomUserAgentData())) {
            auto userAgentString = frame->loader().userAgent({ });
            Ref parser = UserAgentStringParser::create(userAgentString);
            std::optional userAgentStringData = parser->parse();
            if (userAgentStringData) {
                m_navigatorUAData = NavigatorUAData::create(WTF::move(*userAgentStringData));
                return *m_navigatorUAData;
            }
        }
    }

    m_navigatorUAData = NavigatorUAData::create();
    return *m_navigatorUAData;
};

} // namespace WebCore
