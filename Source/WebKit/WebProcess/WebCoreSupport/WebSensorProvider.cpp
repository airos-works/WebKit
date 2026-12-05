/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebSensorProvider.h"

#if ENABLE(GENERIC_SENSORS)

#include "MessageSenderInlines.h"
#include "WebPage.h"
#include "WebProcess.h"
#include "WebSensorProviderMessages.h"
#include "WebSensorProviderProxyMessages.h"
#include <WebCore/Page.h>
#include <WebCore/SensorController.h>

namespace WebKit {

WebSensorProvider::WebSensorProvider(WebPage& page)
    : m_page(page)
    , m_pageIdentifier(page.identifier())
{
    WebProcess::singleton().addMessageReceiver(Messages::WebSensorProvider::messageReceiverName(), m_pageIdentifier, *this);
}

WebSensorProvider::~WebSensorProvider()
{
    WebProcess::singleton().removeMessageReceiver(Messages::WebSensorProvider::messageReceiverName(), m_pageIdentifier);
}

void WebSensorProvider::startSensor(WebCore::SensorType type, double frequency)
{
    if (RefPtr page = m_page.get())
        page->send(Messages::WebSensorProviderProxy::StartSensor(static_cast<uint8_t>(type), frequency));
}

void WebSensorProvider::stopSensor(WebCore::SensorType type)
{
    if (RefPtr page = m_page.get())
        page->send(Messages::WebSensorProviderProxy::StopSensor(static_cast<uint8_t>(type)));
}

void WebSensorProvider::sensorReadingChanged(uint8_t type, MonotonicTime timestamp, double x, double y, double z, double w)
{
    auto sensorType = WebCore::sensorTypeFromInteger(type);
    RefPtr page = m_page.get();
    RefPtr corePage = page ? page->corePage() : nullptr;
    CheckedPtr controller = WebCore::SensorController::from(corePage.get());
    if (!sensorType || !controller)
        return;
    controller->didReceiveReading(*sensorType, { timestamp, { x, y, z, w } });
}

void WebSensorProvider::sensorFailed(uint8_t type)
{
    auto sensorType = WebCore::sensorTypeFromInteger(type);
    RefPtr page = m_page.get();
    RefPtr corePage = page ? page->corePage() : nullptr;
    CheckedPtr controller = WebCore::SensorController::from(corePage.get());
    if (!sensorType || !controller)
        return;
    controller->didFail(*sensorType);
}

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS)
