/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "Sensor.h"

#if ENABLE(GENERIC_SENSORS)

#include "ContextDestructionObserverInlines.h"
#include "DOMException.h"
#include "Document.h"
#include "DocumentInlines.h"
#include "DocumentPage.h"
#include "Event.h"
#include "EventNames.h"
#include "EventTargetInlines.h"
#include "FocusController.h"
#include "LocalDOMWindow.h"
#include "LocalFrame.h"
#include "LocalFrameInlines.h"
#include "Page.h"
#include "Performance.h"
#include "PlatformScreen.h"
#include "ScreenOrientationManager.h"
#include "SecurityOrigin.h"
#include "SensorErrorEvent.h"
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Sensor);

Sensor::Sensor(ScriptExecutionContext& context, SensorType type, std::optional<double> frequency)
    : ActiveDOMObject(&context)
    , m_type(type)
    , m_frequency(std::min(frequency.value_or(defaultSensorFrequency), maximumSensorFrequency))
{
}

Sensor::~Sensor()
{
    unobserve();
}

Document* Sensor::document() const
{
    return downcast<Document>(scriptExecutionContext());
}

ScriptExecutionContext* Sensor::scriptExecutionContext() const
{
    return ActiveDOMObject::scriptExecutionContext();
}

std::optional<DOMHighResTimeStamp> Sensor::timestamp() const
{
    if (!hasReading())
        return std::nullopt;
    RefPtr document = this->document();
    RefPtr window = document ? document->window() : nullptr;
    if (!window)
        return std::nullopt;
    return protect(window->performance())->relativeTimeFromTimeOriginInReducedResolution(m_reading->timestamp);
}

std::optional<double> Sensor::value(size_t index) const
{
    if (!hasReading())
        return std::nullopt;
    return m_reading->values[index];
}

// https://w3c.github.io/sensors/#construct-sensor-object (with the checks of
// each sensor's specification: permissions policy, then a positive frequency)
ExceptionOr<void> Sensor::checkConstruction(ScriptExecutionContext& context, std::initializer_list<PermissionsPolicy::Feature> features, ASCIILiteral featureName, std::optional<double> frequency)
{
    RefPtr document = dynamicDowncast<Document>(context);
    if (!document)
        return Exception { ExceptionCode::NotSupportedError };
    for (auto feature : features) {
        if (!PermissionsPolicy::isFeatureEnabled(feature, *document, PermissionsPolicy::ShouldReportViolation::Yes))
            return Exception { ExceptionCode::SecurityError, makeString("Access to "_s, featureName, " features is disallowed by permissions policy"_s) };
    }
    if (frequency && !(*frequency > 0))
        return Exception { ExceptionCode::TypeError, "Frequency must be positive"_s };
    return { };
}

unsigned Sensor::screenAngle() const
{
    RefPtr document = this->document();
    RefPtr page = document ? document->page() : nullptr;
    RefPtr manager = page ? page->screenOrientationManager() : nullptr;
    if (!manager)
        return 0;
    bool naturalIsPortrait = isPortrait(naturalScreenOrientationType());
    switch (manager->currentOrientation()) {
    case ScreenOrientationType::PortraitPrimary:
        return naturalIsPortrait ? 0 : 90;
    case ScreenOrientationType::PortraitSecondary:
        return naturalIsPortrait ? 180 : 270;
    case ScreenOrientationType::LandscapePrimary:
        return naturalIsPortrait ? 90 : 0;
    case ScreenOrientationType::LandscapeSecondary:
        return naturalIsPortrait ? 270 : 180;
    }
    return 0;
}

// https://w3c.github.io/accelerometer/#accelerometer-local-coordinate-system
// (and the gyroscope's and magnetometer's): the "screen" frame turns x and y
// with the screen. A device turned 90° counter-clockwise has its x axis up,
// where the screen's y is.
std::optional<double> Sensor::axis(size_t index, Frame frame) const
{
    auto x = value(0);
    if (!x)
        return std::nullopt;
    if (frame == Frame::Device || index == 2)
        return value(index);

    double y = *value(1);
    switch (screenAngle()) {
    case 90:
        return index ? *x : -y;
    case 180:
        return index ? -y : -*x;
    case 270:
        return index ? -*x : y;
    default:
        return index ? y : *x;
    }
}

// https://w3c.github.io/sensors/#sensor-start
void Sensor::startSensor()
{
    if (m_state != State::Idle)
        return;
    m_state = State::Activating;
    observe();
    if (m_state != State::Activating)
        return;

    // Another sensor object has it running already: its latest reading
    // activates this one.
    RefPtr page = m_observedPage.get();
    CheckedPtr controller = SensorController::from(page.get());
    if (controller && controller->lastReading(m_type)) {
        queueTaskKeepingObjectAlive(*this, TaskSource::DOMManipulation, [](auto& sensor) {
            RefPtr page = sensor.m_observedPage.get();
            CheckedPtr controller = SensorController::from(page.get());
            if (sensor.m_state != State::Activating || !controller || !sensor.canExposeReadings())
                return;
            if (auto& reading = controller->lastReading(sensor.m_type))
                sensor.activate(*reading);
        });
    }
}

// https://w3c.github.io/sensors/#sensor-stop
void Sensor::stopSensor()
{
    if (m_state == State::Idle)
        return;
    m_state = State::Idle;
    unobserve();
    m_reading = std::nullopt;
    m_lastEventTime = std::nullopt;
}

void Sensor::observe()
{
    RefPtr document = this->document();
    RefPtr page = document ? document->page() : nullptr;
    CheckedPtr controller = SensorController::from(page.get());
    if (!controller) {
        fail(ExceptionCode::NotReadableError, "Could not connect to a sensor"_s);
        return;
    }
    m_observedPage = page.get();
    controller->addObserver(m_type, *this, m_frequency);
}

void Sensor::unobserve()
{
    RefPtr page = std::exchange(m_observedPage, nullptr).get();
    if (CheckedPtr controller = SensorController::from(page.get()))
        controller->removeObserver(m_type, *this);
}

// https://w3c.github.io/sensors/#can-expose-sensor-readings: the document is
// visible and has the focus, or is same origin with the frame that has it.
bool Sensor::canExposeReadings() const
{
    RefPtr document = this->document();
    if (!document || document->hidden())
        return false;
    RefPtr page = document->page();
    if (!page || !page->focusController().isActive())
        return false;
    RefPtr focusedFrame = page->focusController().focusedOrMainFrame();
    RefPtr focusedDocument = focusedFrame ? focusedFrame->document() : nullptr;
    return focusedDocument && focusedDocument->securityOrigin().isSameOriginAs(document->securityOrigin());
}

void Sensor::sensorReadingChanged(SensorType, const SensorReading& reading)
{
    if (m_state == State::Idle || !canExposeReadings())
        return;
    if (m_state == State::Activating) {
        activate(reading);
        return;
    }

    if (m_reading && !isSignificantChange(*m_reading, reading))
        return;
    m_reading = reading;
    // Reading events come at the frequency asked for, at most.
    if (m_lastEventTime && reading.timestamp - *m_lastEventTime < Seconds(0.9 / m_frequency))
        return;
    m_lastEventTime = reading.timestamp;
    queueTaskToDispatchEvent(*this, TaskSource::DOMManipulation, Event::create(eventNames().readingEvent, Event::CanBubble::No, Event::IsCancelable::No));
}

// https://w3c.github.io/sensors/#notify-activated-state
void Sensor::activate(const SensorReading& reading)
{
    m_state = State::Activated;
    m_reading = reading;
    m_lastEventTime = reading.timestamp;
    queueTaskToDispatchEvent(*this, TaskSource::DOMManipulation, Event::create(eventNames().activateEvent, Event::CanBubble::No, Event::IsCancelable::No));
    queueTaskToDispatchEvent(*this, TaskSource::DOMManipulation, Event::create(eventNames().readingEvent, Event::CanBubble::No, Event::IsCancelable::No));
}

void Sensor::sensorFailed(SensorType)
{
    // The controller has let go of every observer of the sensor.
    m_observedPage = nullptr;
    if (m_state == State::Idle)
        return;
    fail(ExceptionCode::NotReadableError, "Could not connect to a sensor"_s);
}

// https://w3c.github.io/sensors/#notify-error
void Sensor::fail(ExceptionCode code, const String& message)
{
    m_state = State::Idle;
    unobserve();
    m_reading = std::nullopt;
    m_lastEventTime = std::nullopt;
    queueTaskToDispatchEvent(*this, TaskSource::DOMManipulation, SensorErrorEvent::create(eventNames().errorEvent, DOMException::create(code, message)));
}

bool Sensor::virtualHasPendingActivity() const
{
    return m_state != State::Idle && m_hasListeners;
}

void Sensor::suspend(ReasonForSuspension)
{
    unobserve();
}

void Sensor::resume()
{
    if (m_state != State::Idle && !m_observedPage)
        observe();
}

void Sensor::stop()
{
    m_state = State::Idle;
    unobserve();
}

void Sensor::eventListenersDidChange()
{
    auto& names = eventNames();
    m_hasListeners = hasEventListeners(names.readingEvent) || hasEventListeners(names.activateEvent) || hasEventListeners(names.errorEvent);
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
