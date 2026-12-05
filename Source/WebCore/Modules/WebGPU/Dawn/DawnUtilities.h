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

#pragma once

#if USE(DAWN)

#include <bit>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <webgpu/webgpu.h>
#include <wtf/RefPtr.h>
#include <wtf/StdLibExtras.h>
#include <wtf/text/CString.h>
#include <wtf/text/WTFString.h>

// Summit's WebGPU implementation on Dawn (Haiku), a peer of WebGPU::Metal: the classes of the WebGPU
// C++ API (WebGPUCpp.h) on Dawn's C API (webgpu/webgpu.h). Everything runs on the web process's main
// thread, which has the one Dawn instance of the process (DawnInstance.cpp).
namespace WebGPU::Dawn {

template<typename WGPUT>
struct WebGPUPtrTraits {
    using StorageType = WGPUT;

    template<typename U>
    static ALWAYS_INLINE StorageType exchange(StorageType& ptr, U&& newValue) { return std::exchange(ptr, newValue); }

    static ALWAYS_INLINE void swap(StorageType& a, StorageType& b) { std::swap(a, b); }
    static ALWAYS_INLINE WGPUT unwrap(const StorageType& ptr) { return ptr; }

    static StorageType hashTableDeletedValue() { return std::bit_cast<StorageType>(static_cast<uintptr_t>(-1)); }
    static ALWAYS_INLINE bool isHashTableDeletedValue(const StorageType& ptr) { return ptr == hashTableDeletedValue(); }
};

template <typename T, void (*reference)(T), void(*release)(T)> struct BaseWebGPURefDerefTraits {
    static ALWAYS_INLINE T refIfNotNull(T t)
    {
        if (t) [[likely]]
            reference(t);
        return t;
    }

    static ALWAYS_INLINE void derefIfNotNull(T t)
    {
        if (t) [[likely]]
            release(t);
    }
};

template <typename> struct WebGPURefDerefTraits;

#define WEBGPU_DAWN_REF_DEREF_TRAITS(Type) \
    template <> struct WebGPURefDerefTraits<WGPU##Type> : public BaseWebGPURefDerefTraits<WGPU##Type, wgpu##Type##AddRef, wgpu##Type##Release> { };

WEBGPU_DAWN_REF_DEREF_TRAITS(Adapter)
WEBGPU_DAWN_REF_DEREF_TRAITS(BindGroup)
WEBGPU_DAWN_REF_DEREF_TRAITS(BindGroupLayout)
WEBGPU_DAWN_REF_DEREF_TRAITS(Buffer)
WEBGPU_DAWN_REF_DEREF_TRAITS(CommandBuffer)
WEBGPU_DAWN_REF_DEREF_TRAITS(CommandEncoder)
WEBGPU_DAWN_REF_DEREF_TRAITS(ComputePassEncoder)
WEBGPU_DAWN_REF_DEREF_TRAITS(ComputePipeline)
WEBGPU_DAWN_REF_DEREF_TRAITS(Device)
WEBGPU_DAWN_REF_DEREF_TRAITS(Instance)
WEBGPU_DAWN_REF_DEREF_TRAITS(PipelineLayout)
WEBGPU_DAWN_REF_DEREF_TRAITS(QuerySet)
WEBGPU_DAWN_REF_DEREF_TRAITS(Queue)
WEBGPU_DAWN_REF_DEREF_TRAITS(RenderBundle)
WEBGPU_DAWN_REF_DEREF_TRAITS(RenderBundleEncoder)
WEBGPU_DAWN_REF_DEREF_TRAITS(RenderPassEncoder)
WEBGPU_DAWN_REF_DEREF_TRAITS(RenderPipeline)
WEBGPU_DAWN_REF_DEREF_TRAITS(Sampler)
WEBGPU_DAWN_REF_DEREF_TRAITS(ShaderModule)
WEBGPU_DAWN_REF_DEREF_TRAITS(Texture)
WEBGPU_DAWN_REF_DEREF_TRAITS(TextureView)

#undef WEBGPU_DAWN_REF_DEREF_TRAITS

template <typename T> using WebGPUPtr = RefPtr<std::remove_pointer_t<T>, WebGPUPtrTraits<T>, WebGPURefDerefTraits<T>>;

// T is always an opaque WGPU* handle, so it can never be a complete type here.
template <typename T> SUPPRESS_FORWARD_DECL_ARG inline WebGPUPtr<T> adoptWebGPU(T t)
{
    return adoptRef<std::remove_pointer_t<T>, WebGPUPtrTraits<T>, WebGPURefDerefTraits<T>>(t);
}

// Every asynchronous Dawn call is made with WGPUCallbackMode_AllowProcessEvents, so its callback runs
// inside wgpuInstanceProcessEvents() on the main thread. Each one is bracketed by
// willWaitForCallback() / didReceiveCallback() (a DawnPendingCallback captured in its lambda), which
// keep a main run loop timer calling wgpuInstanceProcessEvents() while anything is outstanding.
class DawnEventPump {
public:
    static void willWaitForCallback();
    static void didReceiveCallback();
    static unsigned pendingCallbackCount();
    // Devices that are alive also get ticked now and then, so that Dawn frees what the GPU has
    // finished with and reports device loss.
    static void deviceCreated();
    static void deviceDestroyed();
    // Runs wgpuInstanceProcessEvents() now.
    static void processEvents();
};

// The Dawn instance of the process (DawnInstance.cpp), for the synchronous waits
// (wgpuInstanceWaitAny) of the canvas read-back.
WGPUInstance processDawnInstance();

template<typename Function, typename CallbackType> struct DawnCallbackTrampoline;
template<typename Function, typename... Arguments> struct DawnCallbackTrampoline<Function, void(*)(Arguments...)> {
    static void call(Arguments... arguments)
    {
        auto tuple = std::forward_as_tuple(arguments...);
        constexpr size_t argumentCount = sizeof...(Arguments) - 2;
        std::unique_ptr<Function> function(static_cast<Function*>(std::get<argumentCount>(tuple)));
        [&]<size_t... indices>(std::index_sequence<indices...>) {
            (*function)(std::get<indices>(tuple)...);
        }(std::make_index_sequence<argumentCount>());
    }
};

// A Dawn C callback info (WGPUBufferMapCallbackInfo, ...) that calls a lambda once, with the C
// callback's arguments minus the two user data pointers. Dawn calls every such callback exactly
// once, also when it is cancelled, so the lambda is always freed. Capture a DawnPendingCallback in
// the lambda, so that the pump runs until it has been called.
template<typename CallbackInfo, typename Lambda>
CallbackInfo makeDawnCallbackInfo(Lambda&& lambda, WGPUCallbackMode mode = WGPUCallbackMode_AllowProcessEvents)
{
    using Function = std::decay_t<Lambda>;
    CallbackInfo info { };
    info.mode = mode;
    info.callback = DawnCallbackTrampoline<Function, decltype(info.callback)>::call;
    info.userdata1 = new Function(std::forward<Lambda>(lambda));
    return info;
}

class DawnPendingCallback {
public:
    DawnPendingCallback() { DawnEventPump::willWaitForCallback(); }
    ~DawnPendingCallback()
    {
        if (m_pending)
            DawnEventPump::didReceiveCallback();
    }
    DawnPendingCallback(DawnPendingCallback&& other)
        : m_pending(std::exchange(other.m_pending, false))
    {
    }
    DawnPendingCallback(const DawnPendingCallback&) = delete;
    DawnPendingCallback& operator=(const DawnPendingCallback&) = delete;
    DawnPendingCallback& operator=(DawnPendingCallback&&) = delete;
private:
    bool m_pending { true };
};

inline WGPUStringView toWGPUStringView(const UTF8CString& string LIFETIME_BOUND)
{
    auto bytes = byteCast<char>(string.span());
    return { bytes.data(), bytes.size() };
}

inline String fromWGPUStringView(WGPUStringView view)
{
    if (!view.data)
        return emptyString();
    size_t length = view.length == WGPU_STRLEN ? strlen(view.data) : view.length;
    return String::fromUTF8WithLatin1Fallback(std::span { reinterpret_cast<const char8_t*>(view.data), length });
}

// Owns the UTF-8 encoding of a String and converts implicitly to a WGPUStringView borrowing it, so
// the bytes outlive the conversion. Bind it to a named local when the view has to outlive the full
// expression, as it does for a descriptor field.
class BackingStringView {
public:
    explicit BackingStringView(const String& string)
        : m_utf8(makeUTF8CString(string))
    {
    }

    operator WGPUStringView() const LIFETIME_BOUND
    {
        return toWGPUStringView(m_utf8);
    }

private:
    UTF8CString m_utf8;
};

inline BackingStringView toBackingStringView(const String& string)
{
    return BackingStringView { string };
}

// Literals have static storage, so nothing needs to own them.
inline WGPUStringView toBackingStringView(ASCIILiteral literal)
{
    return { literal.characters(), literal.length() };
}

} // namespace WebGPU::Dawn

#endif // USE(DAWN)
