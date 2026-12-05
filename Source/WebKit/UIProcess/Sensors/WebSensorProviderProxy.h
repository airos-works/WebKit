/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "MessageReceiver.h"
#include "SensorBackend.h"
#include <WebCore/PageIdentifier.h>
#include <wtf/RefCounted.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/WeakPtr.h>

namespace WebKit {

class WebPageProxy;
class WebProcessProxy;
struct SharedPreferencesForWebProcess;

// A page's sensors (WebSensorProvider in its web process) from the
// device's (SensorBackend). Readings go only to a page that is on screen.
class WebSensorProviderProxy final : public IPC::MessageReceiver, public RefCounted<WebSensorProviderProxy>, public SensorBackendClient {
    WTF_MAKE_TZONE_ALLOCATED(WebSensorProviderProxy);
public:
    static Ref<WebSensorProviderProxy> create(WebPageProxy&);
    ~WebSensorProviderProxy();

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    std::optional<SharedPreferencesForWebProcess> sharedPreferencesForWebProcess(IPC::Connection&) const;

private:
    explicit WebSensorProviderProxy(WebPageProxy&);

    // IPC::MessageReceiver
    void didReceiveMessage(IPC::Connection&, IPC::Decoder&) final;

    // Messages
    void startSensor(uint8_t type, double frequency);
    void stopSensor(uint8_t type);

    // SensorBackendClient
    void sensorReadingChanged(WebCore::SensorType, const WebCore::SensorReading&) final;
    void sensorFailed(WebCore::SensorType) final;

    WeakPtr<WebPageProxy> m_page;
    const Ref<WebProcessProxy> m_process;
    const WebCore::PageIdentifier m_pageID;
};

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS)
