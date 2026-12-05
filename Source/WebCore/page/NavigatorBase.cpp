/*
 * Copyright (C) 2008 Apple Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. 
 *
 */

#include "config.h"
#include "NavigatorBase.h"

#include "AdvancedPrivacyProtections.h"
#include "ContextDestructionObserverInlines.h"
#include "Document.h"
#include "GPU.h"
#include "ScriptTrackingPrivacyCategory.h"
#include "ServiceWorkerContainer.h"
#include "Settings.h"
#include "StorageManager.h"
#include "WebCoreOpaqueRoot.h"
#include "WebLockManager.h"
#include <mutex>
#include <wtf/Language.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/NumberOfCores.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/UniqueRef.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/WTFString.h>

#if OS(LINUX)
#include "sys/utsname.h"
#include <wtf/StdLibExtras.h>
#endif

#if PLATFORM(IOS_FAMILY)
#import <pal/system/ios/Device.h>
#endif

#ifndef WEBCORE_NAVIGATOR_PRODUCT
#define WEBCORE_NAVIGATOR_PRODUCT "Gecko"_s
#endif // ifndef WEBCORE_NAVIGATOR_PRODUCT

#ifndef WEBCORE_NAVIGATOR_PRODUCT_SUB
#define WEBCORE_NAVIGATOR_PRODUCT_SUB "20030107"_s
#endif // ifndef WEBCORE_NAVIGATOR_PRODUCT_SUB

#ifndef WEBCORE_NAVIGATOR_VENDOR
#define WEBCORE_NAVIGATOR_VENDOR "Apple Computer, Inc."_s
#endif // ifndef WEBCORE_NAVIGATOR_VENDOR

#ifndef WEBCORE_NAVIGATOR_VENDOR_SUB
#define WEBCORE_NAVIGATOR_VENDOR_SUB emptyString()
#endif // ifndef WEBCORE_NAVIGATOR_VENDOR_SUB

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(NavigatorBase);

NavigatorBase::NavigatorBase(ScriptExecutionContext* context)
    : ContextDestructionObserver(context)
{
}

NavigatorBase::~NavigatorBase() = default;

String NavigatorBase::appName()
{
    return "Netscape"_s;
}

String NavigatorBase::appVersion() const
{
    // Version is everything in the user agent string past the "Mozilla/" prefix.
    const String& agent = userAgent();
    return agent.substring(agent.find('/') + 1);
}

#if USE(SUMMIT) && OS(HAIKU)
// The platform a user agent string names, for a user agent of another
// system (Summit's user agent presets, #123, and its mobile agent): the
// value that browser reports, so navigator.platform agrees with
// navigator.userAgent in pages and workers (#323). Null for Summit's own
// agent and anything unrecognised.
static String platformForUserAgent(const String& agent)
{
    if (agent.isEmpty() || agent.contains("Haiku"_s))
        return { };
    if (agent.contains("iPhone"_s))
        return "iPhone"_s;
    if (agent.contains("iPad"_s))
        return "iPad"_s;
    if (agent.contains("Windows"_s))
        return "Win32"_s;
    if (agent.contains("Macintosh"_s))
        return "MacIntel"_s;
    if (agent.contains("Android"_s))
        return "Linux armv8l"_s;
    if (agent.contains("Linux"_s))
        return agent.contains("aarch64"_s) ? "Linux aarch64"_s : "Linux x86_64"_s;
    return { };
}
#endif

String NavigatorBase::platform() const
{
#if USE(SUMMIT) && OS(HAIKU)
    if (auto platform = platformForUserAgent(userAgent()); !platform.isNull())
        return platform;
#endif
#if OS(LINUX)
    static NeverDestroyed<String> platformName = [] {
        struct utsname osname;
        return uname(&osname) >= 0 ? makeString(unsafeSpan(osname.sysname), " "_s, unsafeSpan(osname.machine)) : emptyString();
    }();
    return platformName->isolatedCopy();
#elif PLATFORM(IOS_FAMILY)
    return PAL::deviceName();
#elif OS(MACOS)
    return "MacIntel"_s;
#elif OS(WINDOWS)
    return "Win32"_s;
#elif OS(HAIKU)
    return "Haiku"_s;
#else
    return ""_s;
#endif
}

String NavigatorBase::appCodeName()
{
    return "Mozilla"_s;
}

String NavigatorBase::product()
{
    return WEBCORE_NAVIGATOR_PRODUCT;
}

String NavigatorBase::productSub()
{
    return WEBCORE_NAVIGATOR_PRODUCT_SUB;
}

#if USE(SUMMIT) && OS(HAIKU)
String NavigatorBase::vendor() const
{
    // A user agent preset of another browser (#123) reports its vendor, so
    // navigator.vendor agrees with navigator.userAgent (#323).
    auto& agent = userAgent();
    if (!agent.contains("Haiku"_s)) {
        if (agent.contains("Firefox/"_s))
            return emptyString();
        if (agent.contains("Chrome/"_s) || agent.contains("CriOS/"_s))
            return "Google Inc."_s;
    }
    return WEBCORE_NAVIGATOR_VENDOR;
}
#else
String NavigatorBase::vendor()
{
    return WEBCORE_NAVIGATOR_VENDOR;
}
#endif

String NavigatorBase::vendorSub()
{
    return WEBCORE_NAVIGATOR_VENDOR_SUB;
}

String NavigatorBase::language()
{
    return defaultLanguage();
}

Vector<String> NavigatorBase::languages()
{
    // We intentionally expose only the primary language for privacy reasons.
    return { defaultLanguage() };
}

StorageManager& NavigatorBase::storage()
{
    if (!m_storageManager)
        lazyInitialize(m_storageManager, StorageManager::create(*this));

    return *m_storageManager;
}

WebLockManager& NavigatorBase::locks()
{
    if (!m_webLockManager)
        lazyInitialize(m_webLockManager, WebLockManager::create(*this));

    return *m_webLockManager;
}

ServiceWorkerContainer& NavigatorBase::serviceWorker()
{
    ASSERT(!scriptExecutionContext() || scriptExecutionContext()->settingsValues().serviceWorkersEnabled);
    if (!m_serviceWorkerContainer)
        lazyInitialize(m_serviceWorkerContainer, ServiceWorkerContainer::create(protect(scriptExecutionContext()).get(), *this).moveToUniquePtr());
    return *m_serviceWorkerContainer;
}

ExceptionOr<ServiceWorkerContainer&> NavigatorBase::serviceWorker(ScriptExecutionContext& context)
{
    if (RefPtr document = dynamicDowncast<Document>(context); document && document->isSandboxed(SandboxFlag::Origin))
        return Exception { ExceptionCode::SecurityError, "Service Worker is disabled because the context is sandboxed and lacks the 'allow-same-origin' flag"_s };
    return serviceWorker();
}

int NavigatorBase::hardwareConcurrency(ScriptExecutionContext& context)
{
    if (context.requiresScriptTrackingPrivacyProtection(ScriptTrackingPrivacyCategory::HardwareConcurrency))
        return context.advancedPrivacyProtections().contains(AdvancedPrivacyProtections::OverrideHardwareConcurrency) ? 8 : 4;

#if USE(SUMMIT)
    // Fingerprinting protection (Summit #323): one value for every machine,
    // the most common one, instead of 4 or 8 by the processor count.
    if (context.advancedPrivacyProtections().contains(AdvancedPrivacyProtections::FingerprintingProtections))
        return 8;
#endif

    // Enforce a maximum for the number of cores reported to mitigate
    // fingerprinting for the minority of machines with large numbers of cores.
    // If machines with more than 8 cores become commonplace, we should bump this number.
    // see https://bugs.webkit.org/show_bug.cgi?id=132588 for the
    // rationale behind this decision.
    static int numberOfCores = WTF::numberOfProcessorCores() < 8 ? 4 : 8;
    return numberOfCores;
}

WebCoreOpaqueRoot root(NavigatorBase* navigator)
{
    return WebCoreOpaqueRoot { navigator };
}

} // namespace WebCore
