/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "MessageReceiver.h"
#include <WebCore/PageIdentifier.h>
#include <WebCore/SensorClient.h>
#include <wtf/RefCounted.h>
#include <wtf/WeakPtr.h>

namespace WebKit {

class WebPage;

// A page's sensors, from the UI process (WebSensorProviderProxy), which
// reads the hardware.
class WebSensorProvider final : public WebCore::SensorClient, public RefCounted<WebSensorProvider>, private IPC::MessageReceiver {
public:
    static Ref<WebSensorProvider> create(WebPage& page) { return adoptRef(*new WebSensorProvider(page)); }
    ~WebSensorProvider();

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

private:
    explicit WebSensorProvider(WebPage&);

    // WebCore::SensorClient
    void startSensor(WebCore::SensorType, double frequency) final;
    void stopSensor(WebCore::SensorType) final;

    // IPC::MessageReceiver
    void didReceiveMessage(IPC::Connection&, IPC::Decoder&) final;

    // Messages
    void sensorReadingChanged(uint8_t type, MonotonicTime, double x, double y, double z, double w);
    void sensorFailed(uint8_t type);

    WeakPtr<WebPage> m_page;
    WebCore::PageIdentifier m_pageIdentifier;
};

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS)
