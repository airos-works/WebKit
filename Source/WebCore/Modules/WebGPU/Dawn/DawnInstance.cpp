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

#include "config.h"
#include "DawnInstance.h"

#if USE(DAWN)

#include "DawnAdapter.h"
#include "DawnConversions.h"
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebGPU::Dawn {

static RefPtr<Instance>& processInstanceStorage()
{
    static NeverDestroyed<RefPtr<Instance>> instance;
    return instance;
}

WGPUInstance processDawnInstance()
{
    RefPtr instance = processInstanceStorage();
    return instance ? instance->backing() : nullptr;
}

// Event pumping. Dawn delivers AllowProcessEvents callbacks from wgpuInstanceProcessEvents(), so
// while any is outstanding a main run loop timer calls it every millisecond. While devices are
// alive it still runs every 100 ms, for the work Dawn does on its own: freeing what the GPU has
// finished with, and noticing a lost device.
static unsigned s_pendingCallbacks;
static unsigned s_liveDevices;

static void updatePumpTimer();

static RunLoop::Timer& pumpTimer()
{
    static NeverDestroyed<RunLoop::Timer> timer(RunLoop::mainSingleton(), "DawnEventPump"_s, [] {
        DawnEventPump::processEvents();
        updatePumpTimer();
    });
    return timer;
}

static Seconds s_pumpInterval;

static void updatePumpTimer()
{
    Seconds interval;
    if (s_pendingCallbacks)
        interval = 1_ms;
    else if (s_liveDevices)
        interval = 100_ms;
    auto& timer = pumpTimer();
    if (!interval) {
        if (timer.isActive())
            timer.stop();
        s_pumpInterval = { };
        return;
    }
    if (timer.isActive() && s_pumpInterval == interval)
        return;
    s_pumpInterval = interval;
    timer.startRepeating(interval);
}

void DawnEventPump::willWaitForCallback()
{
    ASSERT(isMainThread());
    ++s_pendingCallbacks;
    updatePumpTimer();
}

void DawnEventPump::didReceiveCallback()
{
    ASSERT(isMainThread());
    ASSERT(s_pendingCallbacks);
    if (s_pendingCallbacks)
        --s_pendingCallbacks;
    // The timer slows down after its next run, not here: this runs inside processEvents().
}

unsigned DawnEventPump::pendingCallbackCount()
{
    return s_pendingCallbacks;
}

void DawnEventPump::deviceCreated()
{
    ++s_liveDevices;
    updatePumpTimer();
}

void DawnEventPump::deviceDestroyed()
{
    if (s_liveDevices)
        --s_liveDevices;
}

void DawnEventPump::processEvents()
{
    static bool processing;
    if (processing)
        return;
    if (auto instance = processDawnInstance()) {
        processing = true;
        wgpuInstanceProcessEvents(instance);
        processing = false;
    }
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(Instance);

RefPtr<Instance> Instance::processInstance()
{
    ASSERT(isMainThread());
    auto& instance = processInstanceStorage();
    if (!instance) {
        // TimedWaitAny lets the canvas wait for its read-back copy (PresentationContext).
        static const WGPUInstanceFeatureName features[] = { WGPUInstanceFeatureName_TimedWaitAny };
        WGPUInstanceDescriptor descriptor = WGPU_INSTANCE_DESCRIPTOR_INIT;
        descriptor.requiredFeatureCount = std::size(features);
        descriptor.requiredFeatures = features;
        auto backing = adoptWebGPU(wgpuCreateInstance(&descriptor));
        if (!backing) {
            WTFLogAlways("WebGPU: Dawn could not create an instance");
            return nullptr;
        }
        instance = adoptRef(*new Instance(WTF::move(backing)));
    }
    return instance;
}

Instance::Instance(WebGPUPtr<WGPUInstance>&& instance)
    : m_backing(WTF::move(instance))
{
}

Instance::~Instance() = default;

WebGPU::DispatchEventsResult Instance::dispatchEvents(Seconds)
{
    // The pump runs the callbacks on its own. A caller that waits runs one turn of it.
    unsigned pending = DawnEventPump::pendingCallbackCount();
    if (!pending)
        return WebGPU::DispatchEventsResult::TimedOut;
    DawnEventPump::processEvents();
    return DawnEventPump::pendingCallbackCount() < pending ? WebGPU::DispatchEventsResult::Dispatched : WebGPU::DispatchEventsResult::TimedOut;
}

void Instance::requestAdapter(const WebGPU::RequestAdapterOptions& options, CompletionHandler<void(RefPtr<WebGPU::Adapter>&&)>&& callback)
{
    // Dawn's Vulkan backend is the only one built for Haiku (besides Null, which is never asked
    // for). The fallback adapter is a CPU Vulkan driver (lavapipe) where one is installed.
    WGPURequestAdapterOptions backingOptions = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    backingOptions.featureLevel = WGPUFeatureLevel_Core;
    backingOptions.backendType = WGPUBackendType_Vulkan;
    backingOptions.forceFallbackAdapter = options.forceFallbackAdapter;
    if (options.powerPreference)
        backingOptions.powerPreference = toWGPU(*options.powerPreference);

    wgpuInstanceRequestAdapter(m_backing.get(), &backingOptions, makeDawnCallbackInfo<WGPURequestAdapterCallbackInfo>([protectedThis = Ref { *this }, callback = WTF::move(callback), pending = DawnPendingCallback { }](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message) mutable {
        auto adoptedAdapter = adoptWebGPU(adapter);
        if (status != WGPURequestAdapterStatus_Success || !adoptedAdapter) {
            if (status != WGPURequestAdapterStatus_Unavailable)
                WTFLogAlways("WebGPU: no adapter (%d): %s", static_cast<int>(status), makeUTF8CString(fromWGPUStringView(message)).legacyCStringPointer());
            callback(nullptr);
            return;
        }
        callback(Adapter::create(WTF::move(adoptedAdapter), protectedThis.get()));
    }));
}

void Instance::destroy()
{
    // The instance is the process's, and other pages' integrations share it.
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
