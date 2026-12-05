/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#if ENABLE(WEB_BLUETOOTH)
#include "BluetoothGATTObjects.h"
#include "ContextDestructionObserverInlines.h"
#include "Document.h"
#include "EventDispatcher.h"
#include "Event.h"
#include "EventNames.h"
#include "EventTargetInlines.h"
#include "JSDOMConvertBufferSource.h"
#include "JSDOMConvertInterface.h"
#include "JSDOMConvertNullable.h"
#include "JSDOMConvertSequences.h"
#include "JSDOMGlobalObjectInlines.h"
#include "JSDOMPromiseDeferred.h"
#include "JSBluetoothRemoteGATTServer.h"
#include "JSBluetoothRemoteGATTService.h"
#include "JSBluetoothRemoteGATTCharacteristic.h"
#include "JSBluetoothRemoteGATTDescriptor.h"
#include "JSValueInWrappedObjectInlines.h"
#include "ScriptWrappableInlines.h"
#include <JavaScriptCore/JSCInlines.h>
#include <wtf/TZoneMallocInlines.h>
namespace WebCore {
WTF_MAKE_TZONE_ALLOCATED_IMPL(BluetoothRemoteGATTService);
WTF_MAKE_TZONE_ALLOCATED_IMPL(BluetoothRemoteGATTDescriptor);
WTF_MAKE_TZONE_ALLOCATED_IMPL(BluetoothRemoteGATTCharacteristic);

template<typename T, bool single, typename Factory, typename Promise>
static void discover(BluetoothDevice& device, const String& generation, Ref<JSON::Object>&& args,
    std::optional<BluetoothUUIDValue>&& query, BluetoothHaiku::UUIDKind kind, Factory&& factory, Promise&& promise)
{
    if (query) {
        auto resolved = BluetoothUUID::resolve(kind, *query);
        if (resolved.hasException()) { promise.reject(resolved.releaseException()); return; }
        args->setString("uuid"_s, resolved.releaseReturnValue());
    }
    device.perform(generation, WTF::move(args), { }, [factory = std::forward<Factory>(factory), promise = WTF::move(promise)](auto&& result, auto&&, auto) mutable {
        if (result.hasException()) { promise.reject(result.releaseException()); return; }
        Vector<Ref<T>> items;
        if (auto values = result.releaseReturnValue()->getArray("items"_s)) {
            for (auto& value : *values) if (auto object = value->asObject()) items.append(factory(object.releaseNonNull()));
        }
        if constexpr (single) {
            if (items.isEmpty()) promise.reject(ExceptionCode::NotFoundError, "The requested GATT attribute was not found"_s);
            else promise.resolve(items[0].copyRef());
        } else promise.resolve(WTF::move(items));
    });
}
void BluetoothRemoteGATTServer::connect(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTServer>>&& promise) { m_device->connect(WTF::move(promise)); }
void BluetoothRemoteGATTServer::getPrimaryService(BluetoothUUIDValue&& query, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTService>>&& promise)
{
    discover<BluetoothRemoteGATTService, true>(m_device, m_device->generation(), m_device->arguments("services"_s), WTF::move(query), BluetoothHaiku::UUIDKind::Service,
        [device = m_device.copyRef()](auto&& data) { return device->service(WTF::move(data)); }, WTF::move(promise));
}
void BluetoothRemoteGATTServer::getPrimaryServices(std::optional<BluetoothUUIDValue>&& query, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTService>>>&& promise)
{
    discover<BluetoothRemoteGATTService, false>(m_device, m_device->generation(), m_device->arguments("services"_s), WTF::move(query), BluetoothHaiku::UUIDKind::Service,
        [device = m_device.copyRef()](auto&& data) { return device->service(WTF::move(data)); }, WTF::move(promise));
}
BluetoothRemoteGATTService::BluetoothRemoteGATTService(BluetoothDevice& device, Ref<JSON::Object>&& data)
    : m_device(device), m_uuid(data->getString("uuid"_s)), m_generation(device.generation()), m_handle(data->getInteger("handle"_s).value_or(0)), m_primary(data->getBoolean("primary"_s).value_or(true)) { }
void BluetoothRemoteGATTService::getCharacteristic(BluetoothUUIDValue&& query, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&& promise)
{
    auto args = m_device->arguments("characteristics"_s); args->setInteger("handle"_s, m_handle);
    discover<BluetoothRemoteGATTCharacteristic, true>(m_device, m_generation, WTF::move(args), WTF::move(query), BluetoothHaiku::UUIDKind::Characteristic,
        [self = Ref { *this }](auto&& data) { return self->device().characteristic(self, WTF::move(data)); }, WTF::move(promise));
}
void BluetoothRemoteGATTService::getCharacteristics(std::optional<BluetoothUUIDValue>&& query, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTCharacteristic>>>&& promise)
{
    auto args = m_device->arguments("characteristics"_s); args->setInteger("handle"_s, m_handle);
    discover<BluetoothRemoteGATTCharacteristic, false>(m_device, m_generation, WTF::move(args), WTF::move(query), BluetoothHaiku::UUIDKind::Characteristic,
        [self = Ref { *this }](auto&& data) { return self->device().characteristic(self, WTF::move(data)); }, WTF::move(promise));
}
void BluetoothRemoteGATTService::getIncludedService(BluetoothUUIDValue&& query, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTService>>&& promise)
{
    auto args = m_device->arguments("includedServices"_s); args->setInteger("handle"_s, m_handle);
    discover<BluetoothRemoteGATTService, true>(m_device, m_generation, WTF::move(args), WTF::move(query), BluetoothHaiku::UUIDKind::Service,
        [device = m_device.copyRef()](auto&& data) { return device->service(WTF::move(data)); }, WTF::move(promise));
}
void BluetoothRemoteGATTService::getIncludedServices(std::optional<BluetoothUUIDValue>&& query, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTService>>>&& promise)
{
    auto args = m_device->arguments("includedServices"_s); args->setInteger("handle"_s, m_handle);
    discover<BluetoothRemoteGATTService, false>(m_device, m_generation, WTF::move(args), WTF::move(query), BluetoothHaiku::UUIDKind::Service,
        [device = m_device.copyRef()](auto&& data) { return device->service(WTF::move(data)); }, WTF::move(promise));
}
void BluetoothRemoteGATTService::dispatchEvent(Event& event)
{
    Ref protectedThis { *this }; RefPtr bluetooth = m_device->bluetooth();
    if (bluetooth) EventDispatcher::dispatchEvent(std::initializer_list<EventTarget*> { this, m_device.ptr(), bluetooth.get() }, event);
    else EventDispatcher::dispatchEvent(std::initializer_list<EventTarget*> { this, m_device.ptr() }, event);
}

Ref<BluetoothRemoteGATTCharacteristic> BluetoothRemoteGATTCharacteristic::create(BluetoothRemoteGATTService& service, Ref<JSON::Object>&& data)
{
    auto result = adoptRef(*new BluetoothRemoteGATTCharacteristic(service, WTF::move(data))); result->suspendIfNeeded(); return result;
}
BluetoothRemoteGATTCharacteristic::BluetoothRemoteGATTCharacteristic(BluetoothRemoteGATTService& service, Ref<JSON::Object>&& data)
    : ActiveDOMObject(service.scriptExecutionContext()), m_service(service)
    , m_properties(BluetoothCharacteristicProperties::create(data->getInteger("properties"_s).value_or(0), data->getInteger("extendedProperties"_s).value_or(0)))
    , m_uuid(data->getString("uuid"_s)), m_handle(data->getInteger("handle"_s).value_or(0)) { }
BluetoothRemoteGATTCharacteristic::~BluetoothRemoteGATTCharacteristic() = default;
Ref<JSON::Object> BluetoothRemoteGATTCharacteristic::arguments(ASCIILiteral operation) const
{
    auto args = m_service->device().arguments(operation); args->setInteger("handle"_s, m_handle); args->setBoolean("descriptor"_s, false); return args;
}
void BluetoothRemoteGATTCharacteristic::getDescriptor(BluetoothUUIDValue&& query, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTDescriptor>>&& promise)
{
    discover<BluetoothRemoteGATTDescriptor, true>(m_service->device(), m_service->generation(), arguments("descriptors"_s), WTF::move(query), BluetoothHaiku::UUIDKind::Descriptor,
        [self = Ref { *this }](auto&& data) {
            unsigned handle = data->getInteger("handle"_s).value_or(0);
            if (auto it = self->m_descriptors.find(handle); it != self->m_descriptors.end() && it->value) return Ref { *it->value };
            auto descriptor = BluetoothRemoteGATTDescriptor::create(self, WTF::move(data)); self->m_descriptors.set(handle, descriptor); return descriptor;
        }, WTF::move(promise));
}
void BluetoothRemoteGATTCharacteristic::getDescriptors(std::optional<BluetoothUUIDValue>&& query, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTDescriptor>>>&& promise)
{
    discover<BluetoothRemoteGATTDescriptor, false>(m_service->device(), m_service->generation(), arguments("descriptors"_s), WTF::move(query), BluetoothHaiku::UUIDKind::Descriptor,
        [self = Ref { *this }](auto&& data) {
            unsigned handle = data->getInteger("handle"_s).value_or(0);
            if (auto it = self->m_descriptors.find(handle); it != self->m_descriptors.end() && it->value) return Ref { *it->value };
            auto descriptor = BluetoothRemoteGATTDescriptor::create(self, WTF::move(data)); self->m_descriptors.set(handle, descriptor); return descriptor;
        }, WTF::move(promise));
}

template<typename Wrapper> static JSC::JSValue cachedDataView(JSC::JSGlobalObject& global, const Wrapper& wrapper)
{
    auto scope = DECLARE_THROW_SCOPE(global.vm());
    return cachedPropertyValue(scope, global, wrapper, wrapper.wrapped().cachedValue(), [&](JSC::ThrowScope&) {
        return toJS<IDLNullable<IDLDataView>>(global, *wrapper.realm(), wrapper.wrapped().value());
    });
}
JSC::JSValue JSBluetoothRemoteGATTCharacteristic::value(JSC::JSGlobalObject& global) const { return cachedDataView(global, *this); }
JSC::JSValue JSBluetoothRemoteGATTDescriptor::value(JSC::JSGlobalObject& global) const { return cachedDataView(global, *this); }
template<typename Visitor> void JSBluetoothRemoteGATTCharacteristic::visitAdditionalChildrenInGCThread(Visitor& visitor) { wrapped().cachedValue().visitInGCThread(visitor); }
template<typename Visitor> void JSBluetoothRemoteGATTDescriptor::visitAdditionalChildrenInGCThread(Visitor& visitor) { wrapped().cachedValue().visitInGCThread(visitor); }
DEFINE_VISIT_ADDITIONAL_CHILDREN_IN_GC_THREAD(JSBluetoothRemoteGATTCharacteristic);
DEFINE_VISIT_ADDITIONAL_CHILDREN_IN_GC_THREAD(JSBluetoothRemoteGATTDescriptor);
template<typename T, typename Wrapper> static void resolveValue(T& object, Ref<DeferredPromise>&& promise)
{
    promise->resolveWithCallback([&](JSDOMGlobalObject& global) {
        auto value = toJS<IDLInterface<T>>(global, global, object);
        auto* wrapper = dynamicDowncast<Wrapper>(value);
        return wrapper ? cachedDataView(global, *wrapper) : JSC::jsNull();
    });
}
void BluetoothRemoteGATTCharacteristic::setValue(Vector<uint8_t>&& bytes)
{ m_value = JSC::DataView::create(JSC::ArrayBuffer::create(bytes.span())); m_cachedValue.clear(); }
void BluetoothRemoteGATTCharacteristic::readValue(Ref<DeferredPromise>&& promise)
{
    m_service->device().perform(m_service->generation(), arguments("read"_s), { }, [self = Ref { *this }, promise = WTF::move(promise)](auto&& result, auto&& bytes, auto) mutable {
        if (result.hasException()) { promise->reject(result.releaseException()); return; }
        self->setValue(WTF::move(bytes));
        // Resolve with the same cached DataView exposed by .value, including
        // when a listener reads that property during the value-change event.
        resolveValue<BluetoothRemoteGATTCharacteristic, JSBluetoothRemoteGATTCharacteristic>(self, WTF::move(promise));
        self->dispatchEvent(Event::create(eventNames().characteristicvaluechangedEvent, Event::CanBubble::Yes, Event::IsCancelable::No));
    });
}
void BluetoothRemoteGATTCharacteristic::write(BufferSource&& value, bool response, DOMPromiseDeferred<void>&& promise)
{
    if (value.byteLength() > 512) { promise.reject(ExceptionCode::InvalidModificationError, "Bluetooth attributes are limited to 512 bytes"_s); return; }
    auto args = arguments("write"_s); args->setBoolean("response"_s, response);
    m_service->device().perform(m_service->generation(), WTF::move(args), Vector<uint8_t>(value.span()), [self = Ref { *this }, value = Vector<uint8_t>(value.span()), promise = WTF::move(promise)](auto&& result, auto&&, auto) mutable {
        if (result.hasException()) { promise.reject(result.releaseException()); return; }
        self->setValue(WTF::move(value)); promise.resolve();
    });
}
void BluetoothRemoteGATTCharacteristic::writeValue(BufferSource&& value, DOMPromiseDeferred<void>&& promise) { write(WTF::move(value), m_properties->write(), WTF::move(promise)); }
void BluetoothRemoteGATTCharacteristic::writeValueWithResponse(BufferSource&& value, DOMPromiseDeferred<void>&& promise) { write(WTF::move(value), true, WTF::move(promise)); }
void BluetoothRemoteGATTCharacteristic::writeValueWithoutResponse(BufferSource&& value, DOMPromiseDeferred<void>&& promise) { write(WTF::move(value), false, WTF::move(promise)); }
void BluetoothRemoteGATTCharacteristic::setNotifications(bool enabled, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&& promise)
{
    auto args = arguments("notifications"_s); args->setBoolean("enable"_s, enabled);
    m_service->device().perform(m_service->generation(), WTF::move(args), { }, [self = Ref { *this }, enabled, promise = WTF::move(promise)](auto&& result, auto&&, auto) mutable {
        if (result.hasException()) { promise.reject(result.releaseException()); return; }
        self->m_notifying = enabled; promise.resolve(self.copyRef());
    });
}
void BluetoothRemoteGATTCharacteristic::startNotifications(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&& promise) { setNotifications(true, WTF::move(promise)); }
void BluetoothRemoteGATTCharacteristic::stopNotifications(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&& promise) { setNotifications(false, WTF::move(promise)); }
void BluetoothRemoteGATTCharacteristic::notification(Vector<uint8_t>&& bytes)
{
    if (!m_notifying || !m_service->device().connected()) return;
    setValue(WTF::move(bytes)); dispatchEvent(Event::create(eventNames().characteristicvaluechangedEvent, Event::CanBubble::Yes, Event::IsCancelable::No));
}
void BluetoothRemoteGATTCharacteristic::dispatchEvent(Event& event)
{
    Ref protectedThis { *this }; RefPtr bluetooth = m_service->device().bluetooth();
    if (bluetooth) EventDispatcher::dispatchEvent(std::initializer_list<EventTarget*> { this, m_service.ptr(), &m_service->device(), bluetooth.get() }, event);
    else EventDispatcher::dispatchEvent(std::initializer_list<EventTarget*> { this, m_service.ptr(), &m_service->device() }, event);
}

BluetoothRemoteGATTDescriptor::BluetoothRemoteGATTDescriptor(BluetoothRemoteGATTCharacteristic& characteristic, Ref<JSON::Object>&& data)
    : m_characteristic(characteristic), m_uuid(data->getString("uuid"_s)), m_handle(data->getInteger("handle"_s).value_or(0)) { }
Ref<JSON::Object> BluetoothRemoteGATTDescriptor::arguments(ASCIILiteral operation) const
{
    auto args = m_characteristic->service().device().arguments(operation); args->setInteger("handle"_s, m_handle); args->setBoolean("descriptor"_s, true); return args;
}
void BluetoothRemoteGATTDescriptor::setValue(Vector<uint8_t>&& bytes)
{ m_value = JSC::DataView::create(JSC::ArrayBuffer::create(bytes.span())); m_cachedValue.clear(); }
void BluetoothRemoteGATTDescriptor::readValue(Ref<DeferredPromise>&& promise)
{
    auto& service = m_characteristic->service();
    service.device().perform(service.generation(), arguments("read"_s), { }, [self = Ref { *this }, promise = WTF::move(promise)](auto&& result, auto&& bytes, auto) mutable {
        if (result.hasException()) { promise->reject(result.releaseException()); return; }
        self->setValue(WTF::move(bytes));
        resolveValue<BluetoothRemoteGATTDescriptor, JSBluetoothRemoteGATTDescriptor>(self, WTF::move(promise));
    });
}
void BluetoothRemoteGATTDescriptor::writeValue(BufferSource&& value, DOMPromiseDeferred<void>&& promise)
{
    if (value.byteLength() > 512) { promise.reject(ExceptionCode::InvalidModificationError, "Bluetooth attributes are limited to 512 bytes"_s); return; }
    auto& service = m_characteristic->service(); auto args = arguments("write"_s); args->setBoolean("response"_s, true);
    service.device().perform(service.generation(), WTF::move(args), Vector<uint8_t>(value.span()), [self = Ref { *this }, value = Vector<uint8_t>(value.span()), promise = WTF::move(promise)](auto&& result, auto&&, auto) mutable {
        if (result.hasException()) { promise.reject(result.releaseException()); return; }
        self->setValue(WTF::move(value)); promise.resolve();
    });
}
}
#endif
