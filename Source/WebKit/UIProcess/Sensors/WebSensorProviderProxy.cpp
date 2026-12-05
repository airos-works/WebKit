/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebSensorProviderProxy.h"

#if ENABLE(GENERIC_SENSORS)

#include "MessageSenderInlines.h"
#include "SharedPreferencesForWebProcess.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"
#include "WebSensorProviderMessages.h"
#include "WebSensorProviderProxyMessages.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebSensorProviderProxy);

Ref<WebSensorProviderProxy> WebSensorProviderProxy::create(WebPageProxy& page)
{
    return adoptRef(*new WebSensorProviderProxy(page));
}

WebSensorProviderProxy::WebSensorProviderProxy(WebPageProxy& page)
    : m_page(page)
    , m_process(page.legacyMainFrameProcess())
    , m_pageID(page.webPageIDInMainFrameProcess())
{
    m_process->addMessageReceiver(Messages::WebSensorProviderProxy::messageReceiverName(), m_pageID, *this);
}

WebSensorProviderProxy::~WebSensorProviderProxy()
{
    SensorBackend::singleton().removeClient(*this);
    m_process->removeMessageReceiver(Messages::WebSensorProviderProxy::messageReceiverName(), m_pageID);
}

std::optional<SharedPreferencesForWebProcess> WebSensorProviderProxy::sharedPreferencesForWebProcess(IPC::Connection& connection) const
{
    return WebProcessProxy::fromConnection(connection)->sharedPreferencesForWebProcess();
}

void WebSensorProviderProxy::startSensor(uint8_t type, double frequency)
{
    auto sensorType = sensorTypeFromInteger(type);
    if (!sensorType || !(frequency > 0))
        return;
    SensorBackend::singleton().addClient(*sensorType, *this, std::min(frequency, maximumSensorFrequency));
}

void WebSensorProviderProxy::stopSensor(uint8_t type)
{
    if (auto sensorType = sensorTypeFromInteger(type))
        SensorBackend::singleton().removeClient(*sensorType, *this);
}

void WebSensorProviderProxy::sensorReadingChanged(SensorType type, const SensorReading& reading)
{
    RefPtr page = m_page.get();
    if (!page || !page->isViewVisible())
        return;
    auto& values = reading.values;
    m_process->send(Messages::WebSensorProvider::SensorReadingChanged(static_cast<uint8_t>(type), reading.timestamp, values[0], values[1], values[2], values[3]), m_pageID);
}

void WebSensorProviderProxy::sensorFailed(SensorType type)
{
    m_process->send(Messages::WebSensorProvider::SensorFailed(static_cast<uint8_t>(type)), m_pageID);
}

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS)
