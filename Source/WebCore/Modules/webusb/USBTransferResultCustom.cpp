/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#if ENABLE(WEBUSB)
#include "JSDOMConstructor.h"
#include "JSDOMConvertBufferSource.h"
#include "JSDOMConvertEnumeration.h"
#include "JSDOMConvertInterface.h"
#include "JSDOMConvertNullable.h"
#include "JSDOMConvertOptional.h"
#include "JSDOMConvertSequences.h"
#include "JSDOMGlobalObjectInlines.h"
#include "JSUSBTransferStatus.h"
#include "JSUSBInTransferResult.h"
#include "JSUSBIsochronousInTransferPacket.h"
#include "JSUSBIsochronousInTransferResult.h"

namespace WebCore {
using namespace JSC;

EncodedJSValue constructJSUSBInTransferResult(JSGlobalObject* lexicalGlobalObject, CallFrame& frame)
{
    using JSUSBInTransferResultDOMConstructor = JSDOMConstructor<JSUSBInTransferResult>;
    auto* callFrame = &frame;
    auto& vm = lexicalGlobalObject->vm();
    auto throwScope = DECLARE_THROW_SCOPE(vm);
    auto* castedThis = uncheckedDowncast<JSUSBInTransferResultDOMConstructor>(callFrame->jsCallee());
    ASSERT(castedThis);
    if (callFrame->argumentCount() < 1) [[unlikely]]
        return throwVMError(lexicalGlobalObject, throwScope, createNotEnoughArgumentsError(lexicalGlobalObject));
    EnsureStillAliveScope argument0 = callFrame->uncheckedArgument(0);
    auto statusConversionResult = convert<IDLEnumeration<USBTransferStatus>>(*lexicalGlobalObject, argument0.value(), [](JSC::JSGlobalObject& lexicalGlobalObject, JSC::ThrowScope& scope) { throwArgumentMustBeEnumError(lexicalGlobalObject, scope, 0, "status"_s, "USBInTransferResult"_s, nullptr, expectedEnumerationValues<USBTransferStatus>()); });
    if (statusConversionResult.hasException(throwScope)) [[unlikely]]
       return encodedJSValue();
    EnsureStillAliveScope argument1 = callFrame->argument(1);
    auto dataConversionResult = convertOptionalWithDefault<IDLNullable<IDLDataView>>(*lexicalGlobalObject, argument1.value(), [&] -> ConversionResult<IDLNullable<IDLDataView>> { return typename Converter<IDLNullable<IDLDataView>>::ReturnType { nullptr }; }, [](JSC::JSGlobalObject& lexicalGlobalObject, JSC::ThrowScope& scope) { throwArgumentTypeError(lexicalGlobalObject, scope, 1, "data"_s, "USBInTransferResult"_s, nullptr, "DataView"_s); });
    if (dataConversionResult.hasException(throwScope)) [[unlikely]]
       return encodedJSValue();
    auto object = USBInTransferResult::create(statusConversionResult.releaseReturnValue(), dataConversionResult.releaseReturnValue());
    if constexpr (IsExceptionOr<decltype(object)>)
        RETURN_IF_EXCEPTION(throwScope, { });
    static_assert(TypeOrExceptionOrUnderlyingType<decltype(object)>::isRef);
    auto jsValue = toJSNewlyCreated<IDLInterface<USBInTransferResult>>(*lexicalGlobalObject, *castedThis->realm(), throwScope, WTF::move(object));
    if constexpr (IsExceptionOr<decltype(object)>)
        RETURN_IF_EXCEPTION(throwScope, { });
    setSubclassStructureIfNeeded<USBInTransferResult>(lexicalGlobalObject, callFrame, asObject(jsValue));
    RETURN_IF_EXCEPTION(throwScope, { });
    // The IDL conversion holds a native view over the same buffer, but wrapping
    // it again would create a different JavaScript DataView. Retain the supplied
    // object in the generated, GC-traced attribute cache. Native transfer results
    // populate this cache lazily on their first data access.
    auto* wrapper = uncheckedDowncast<JSUSBInTransferResult>(asObject(jsValue));
    wrapper->m_data.set(vm, wrapper, argument1.value().isUndefined() ? jsNull() : argument1.value());
    return JSValue::encode(jsValue);
}

EncodedJSValue constructJSUSBIsochronousInTransferPacket(JSGlobalObject* lexicalGlobalObject, CallFrame& frame)
{
    using JSUSBIsochronousInTransferPacketDOMConstructor = JSDOMConstructor<JSUSBIsochronousInTransferPacket>;
    auto* callFrame = &frame;
    auto& vm = lexicalGlobalObject->vm();
    auto throwScope = DECLARE_THROW_SCOPE(vm);
    auto* castedThis = uncheckedDowncast<JSUSBIsochronousInTransferPacketDOMConstructor>(callFrame->jsCallee());
    ASSERT(castedThis);
    if (callFrame->argumentCount() < 1) [[unlikely]]
        return throwVMError(lexicalGlobalObject, throwScope, createNotEnoughArgumentsError(lexicalGlobalObject));
    EnsureStillAliveScope argument0 = callFrame->uncheckedArgument(0);
    auto statusConversionResult = convert<IDLEnumeration<USBTransferStatus>>(*lexicalGlobalObject, argument0.value(), [](JSC::JSGlobalObject& lexicalGlobalObject, JSC::ThrowScope& scope) { throwArgumentMustBeEnumError(lexicalGlobalObject, scope, 0, "status"_s, "USBIsochronousInTransferPacket"_s, nullptr, expectedEnumerationValues<USBTransferStatus>()); });
    if (statusConversionResult.hasException(throwScope)) [[unlikely]]
       return encodedJSValue();
    EnsureStillAliveScope argument1 = callFrame->argument(1);
    auto dataConversionResult = convertOptionalWithDefault<IDLNullable<IDLDataView>>(*lexicalGlobalObject, argument1.value(), [&] -> ConversionResult<IDLNullable<IDLDataView>> { return typename Converter<IDLNullable<IDLDataView>>::ReturnType { nullptr }; }, [](JSC::JSGlobalObject& lexicalGlobalObject, JSC::ThrowScope& scope) { throwArgumentTypeError(lexicalGlobalObject, scope, 1, "data"_s, "USBIsochronousInTransferPacket"_s, nullptr, "DataView"_s); });
    if (dataConversionResult.hasException(throwScope)) [[unlikely]]
       return encodedJSValue();
    auto object = USBIsochronousInTransferPacket::create(statusConversionResult.releaseReturnValue(), dataConversionResult.releaseReturnValue());
    if constexpr (IsExceptionOr<decltype(object)>)
        RETURN_IF_EXCEPTION(throwScope, { });
    static_assert(TypeOrExceptionOrUnderlyingType<decltype(object)>::isRef);
    auto jsValue = toJSNewlyCreated<IDLInterface<USBIsochronousInTransferPacket>>(*lexicalGlobalObject, *castedThis->realm(), throwScope, WTF::move(object));
    if constexpr (IsExceptionOr<decltype(object)>)
        RETURN_IF_EXCEPTION(throwScope, { });
    setSubclassStructureIfNeeded<USBIsochronousInTransferPacket>(lexicalGlobalObject, callFrame, asObject(jsValue));
    RETURN_IF_EXCEPTION(throwScope, { });
    // The IDL conversion holds a native view over the same buffer, but wrapping
    // it again would create a different JavaScript DataView. Retain the supplied
    // object in the generated, GC-traced attribute cache. Native transfer results
    // populate this cache lazily on their first data access.
    auto* wrapper = uncheckedDowncast<JSUSBIsochronousInTransferPacket>(asObject(jsValue));
    wrapper->m_data.set(vm, wrapper, argument1.value().isUndefined() ? jsNull() : argument1.value());
    return JSValue::encode(jsValue);
}

EncodedJSValue constructJSUSBIsochronousInTransferResult(JSGlobalObject* lexicalGlobalObject, CallFrame& frame)
{
    using JSUSBIsochronousInTransferResultDOMConstructor = JSDOMConstructor<JSUSBIsochronousInTransferResult>;
    auto* callFrame = &frame;
    auto& vm = lexicalGlobalObject->vm();
    auto throwScope = DECLARE_THROW_SCOPE(vm);
    auto* castedThis = uncheckedDowncast<JSUSBIsochronousInTransferResultDOMConstructor>(callFrame->jsCallee());
    ASSERT(castedThis);
    if (callFrame->argumentCount() < 1) [[unlikely]]
        return throwVMError(lexicalGlobalObject, throwScope, createNotEnoughArgumentsError(lexicalGlobalObject));
    EnsureStillAliveScope argument0 = callFrame->uncheckedArgument(0);
    auto packetsConversionResult = convert<IDLSequence<IDLInterface<USBIsochronousInTransferPacket>>>(*lexicalGlobalObject, argument0.value());
    if (packetsConversionResult.hasException(throwScope)) [[unlikely]]
       return encodedJSValue();
    EnsureStillAliveScope argument1 = callFrame->argument(1);
    auto dataConversionResult = convertOptionalWithDefault<IDLNullable<IDLDataView>>(*lexicalGlobalObject, argument1.value(), [&] -> ConversionResult<IDLNullable<IDLDataView>> { return typename Converter<IDLNullable<IDLDataView>>::ReturnType { nullptr }; }, [](JSC::JSGlobalObject& lexicalGlobalObject, JSC::ThrowScope& scope) { throwArgumentTypeError(lexicalGlobalObject, scope, 1, "data"_s, "USBIsochronousInTransferResult"_s, nullptr, "DataView"_s); });
    if (dataConversionResult.hasException(throwScope)) [[unlikely]]
       return encodedJSValue();
    auto object = USBIsochronousInTransferResult::create(packetsConversionResult.releaseReturnValue(), dataConversionResult.releaseReturnValue());
    if constexpr (IsExceptionOr<decltype(object)>)
        RETURN_IF_EXCEPTION(throwScope, { });
    static_assert(TypeOrExceptionOrUnderlyingType<decltype(object)>::isRef);
    auto jsValue = toJSNewlyCreated<IDLInterface<USBIsochronousInTransferResult>>(*lexicalGlobalObject, *castedThis->realm(), throwScope, WTF::move(object));
    if constexpr (IsExceptionOr<decltype(object)>)
        RETURN_IF_EXCEPTION(throwScope, { });
    setSubclassStructureIfNeeded<USBIsochronousInTransferResult>(lexicalGlobalObject, callFrame, asObject(jsValue));
    RETURN_IF_EXCEPTION(throwScope, { });
    // The IDL conversion holds a native view over the same buffer, but wrapping
    // it again would create a different JavaScript DataView. Retain the supplied
    // object in the generated, GC-traced attribute cache. Native transfer results
    // populate this cache lazily on their first data access.
    auto* wrapper = uncheckedDowncast<JSUSBIsochronousInTransferResult>(asObject(jsValue));
    wrapper->m_data.set(vm, wrapper, argument1.value().isUndefined() ? jsNull() : argument1.value());
    return JSValue::encode(jsValue);
}

} // namespace WebCore
#endif
