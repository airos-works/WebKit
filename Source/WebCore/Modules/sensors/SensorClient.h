/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include <WebCore/SensorType.h>
#include <wtf/AbstractRefCounted.h>

namespace WebCore {

// What a port implements to give a page its platform sensors. Answers go to
// the page's SensorController: didReceiveReading() for every new reading,
// didFail() when the sensor is not there or stopped working.
class SensorClient : public AbstractRefCounted {
public:
    virtual ~SensorClient() = default;

    // Starts the sensor, or changes how often it reports (Hz).
    virtual void startSensor(SensorType, double frequency) = 0;
    virtual void stopSensor(SensorType) = 0;
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
