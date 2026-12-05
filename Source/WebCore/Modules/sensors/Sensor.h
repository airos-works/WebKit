/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "ActiveDOMObject.h"
#include "DOMHighResTimeStamp.h"
#include "EventTarget.h"
#include "EventTargetInterfaces.h"
#include "ExceptionCode.h"
#include "ExceptionOr.h"
#include "PermissionsPolicy.h"
#include "SensorController.h"
#include <wtf/RefCounted.h>

namespace WebCore {

class Document;
class Page;

// https://w3c.github.io/sensors/#the-sensor-interface
class Sensor : public RefCounted<Sensor>, public ActiveDOMObject, public EventTarget, public SensorObserver {
    WTF_MAKE_TZONE_ALLOCATED(Sensor);
public:
    virtual ~Sensor();

    // ContextDestructionObserver.
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);

    bool activated() const { return m_state == State::Activated; }
    bool hasReading() const { return activated() && m_reading; }
    std::optional<DOMHighResTimeStamp> timestamp() const;
    void startSensor();
    void stopSensor();

protected:
    Sensor(ScriptExecutionContext&, SensorType, std::optional<double> frequency);

    // A value of the latest reading, or null while there is none to expose.
    std::optional<double> value(size_t index) const;
    // A value of a reading that is a vector (x, y, z), with x and y turned
    // with the screen when it is to be read in the screen's coordinates.
    enum class Frame : bool { Device, Screen };
    std::optional<double> axis(size_t index, Frame) const;
    // The screen's angle from its natural orientation, counter-clockwise, as
    // screen.orientation.angle has it.
    unsigned screenAngle() const;
    Document* document() const;

    // What the constructors of every sensor check: the permissions policy
    // features the sensor needs, and the frequency.
    static ExceptionOr<void> checkConstruction(ScriptExecutionContext&, std::initializer_list<PermissionsPolicy::Feature>, ASCIILiteral featureName, std::optional<double> frequency);
    template<typename SensorClass, typename... Arguments>
    static Ref<SensorClass> createSuspendable(Arguments&&... arguments)
    {
        Ref sensor = adoptRef(*new SensorClass(std::forward<Arguments>(arguments)...));
        sensor->suspendIfNeeded();
        return sensor;
    }

    // Whether a reading differs enough from the last one exposed to be a new
    // reading (the ambient light sensor ignores small changes).
    virtual bool isSignificantChange(const SensorReading&, const SensorReading&) const { return true; }

private:
    enum class State : uint8_t { Idle, Activating, Activated };

    // SensorObserver.
    void sensorReadingChanged(SensorType, const SensorReading&) final;
    void sensorFailed(SensorType) final;

    void observe();
    void unobserve();
    void activate(const SensorReading&);
    void fail(ExceptionCode, const String& message);
    bool canExposeReadings() const;

    // ActiveDOMObject.
    bool virtualHasPendingActivity() const final;
    void suspend(ReasonForSuspension) final;
    void resume() final;
    void stop() final;

    // EventTarget.
    ScriptExecutionContext* scriptExecutionContext() const final;
    void refEventTarget() final { RefCounted::ref(); }
    void derefEventTarget() final { RefCounted::deref(); }
    void eventListenersDidChange() final;

    const SensorType m_type;
    const double m_frequency;
    State m_state { State::Idle };
    bool m_hasListeners { false };
    WeakPtr<Page> m_observedPage;
    std::optional<SensorReading> m_reading;
    std::optional<MonotonicTime> m_lastEventTime;
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
