/*
 * Copyright (C) 2026 air/OS. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if ENABLE(WEBGL) && USE(SUMMIT)

#include "GCGLSpan.h"
#include "GraphicsContextGL.h"
#include <array>
#include <wtf/Function.h>
#include <wtf/ThreadSafeRefCounted.h>

namespace WebCore {

// Summit (#405): WebGL on a thread of its own, as Chrome's command buffer
// does. The page's main thread records the calls; one WebGL thread, shared by
// every main-thread WebGL context, replays them on the ANGLE context, which
// it creates, owns and destroys. Calls that return nothing are queued (with a
// copy of their input data); calls that return something wait for the WebGL
// thread, which has run everything queued before them by then. A frame is
// presented from the WebGL thread too (prepareForDisplay): the page records
// its next frame meanwhile, and the layer shows each frame one frame later.
// SUMMIT_WEBGL_THREAD=0 in the environment turns all of it off.
//
// The calls are generated from GraphicsContextGL.h's list by
// Tools/Scripts/generate-webgl-thread-summit
// (GraphicsContextGLThreadedSummitFunctions.{h,cpp}).

// Whether the current thread is the WebGL thread: its contexts are made as
// the main thread's are, sharing the compositor's (GraphicsContextGLEGL).
#if PLATFORM(WPE)
WEBCORE_EXPORT bool isWebGLThreadSummit();
#else
inline bool isWebGLThreadSummit() { return false; }
#endif

#if PLATFORM(WPE)
class GraphicsContextGLThreadedSummit final : public GraphicsContextGL {
public:
    // Makes the context on the WebGL thread with create(), which runs there.
    static RefPtr<GraphicsContextGL> create(const GraphicsContextGLAttributes&, Function<RefPtr<GraphicsContextGL>(const GraphicsContextGLAttributes&)>&& create);
    // SUMMIT_WEBGL_THREAD=0 in the environment turns it off.
    static bool isEnabled();
    virtual ~GraphicsContextGLThreadedSummit();

#include "GraphicsContextGLThreadedSummitFunctions.h"

    RefPtr<GraphicsLayerContentsDisplayDelegate> layerContentsDisplayDelegate() final;
    std::optional<size_t> estimatedMemoryCost() final;
    GCGLErrorCodeSet getErrors() final;
    void readPixels(IntRect, GCGLenum format, GCGLenum type, std::span<uint8_t> data, GCGLint packAlignment, GCGLint packRowLength, GCGLboolean packReverseRowOrder) final;
    void getBufferSubData(GCGLenum target, GCGLintptr offset, std::span<uint8_t> data) final;
    void invalidateFramebuffer(GCGLenum target, std::span<const GCGLenum> attachments) final;
    void invalidateSubFramebuffer(GCGLenum target, std::span<const GCGLenum> attachments, GCGLint x, GCGLint y, GCGLsizei width, GCGLsizei height) final;
    void drawBuffers(std::span<const GCGLenum> bufs) final;
#if ENABLE(WEBXR) && USE(OPENXR)
    WTF::UnixFileDescriptor exportExternalSync(GCGLExternalSync) final;
#endif
    void multiDrawArraysANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLint, const GCGLsizei> firstsAndCounts) final;
    void multiDrawArraysInstancedANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLint, const GCGLsizei, const GCGLsizei> firstsCountsAndInstanceCounts) final;
    void multiDrawElementsANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLsizei, const GCGLsizei> countsAndOffsets, GCGLenum type) final;
    void multiDrawElementsInstancedANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLsizei, const GCGLsizei, const GCGLsizei> countsOffsetsAndInstanceCounts, GCGLenum type) final;
    bool supportsExtension(GCGLExtension) final;
    bool enableExtension(GCGLExtension) final;
    void drawBuffersEXT(std::span<const GCGLenum> bufs) final;
    void multiDrawArraysInstancedBaseInstanceANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLint, const GCGLsizei, const GCGLsizei, const GCGLuint> firstsCountsInstanceCountsAndBaseInstances) final;
    void multiDrawElementsInstancedBaseVertexBaseInstanceANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLsizei, const GCGLsizei, const GCGLsizei, const GCGLint, const GCGLuint> countsOffsetsInstanceCountsBaseVerticesAndBaseInstances, GCGLenum type) final;
    void framebufferDiscard(GCGLenum, std::span<const GCGLenum>) final;
    GCGLint maxCombinedTextureImageUnits() final;
    GCGLint maxVertexAttribs() final;
    GCGLint maxTextureSize() final;
    GCGLint maxCubeMapTextureSize() final;
    GCGLint maxRenderbufferSize() final;
    std::array<GCGLint, 2> maxViewportDims() final;
    std::array<GCGLint, 2> maxDrawingBufferSize() final;
    GCGLint maxSamples() final;
    GCGLint maxTransformFeedbackSeparateAttribs() final;
    GCGLint maxUniformBufferBindings() final;
    GCGLint uniformBufferOffsetAlignment() final;
    GCGLint max3DTextureSize() final;
    GCGLint maxArrayTextureLayers() final;
    void reshape(int width, int height) final;
    void setDrawingBufferColorSpace(const ColorSpace&) final;
    void prepareForDisplay() final;
    RefPtr<NativeImage> copyNativeImage(SurfaceBuffer) final;
    RefPtr<VideoFrame> surfaceBufferToVideoFrame(SurfaceBuffer) final;
    void simulateEventForTesting(SimulatedEventForTesting) final;
    bool copyTextureFromVideoFrame(VideoFrame&, PlatformGLObject texture, GCGLenum target, GCGLint level, GCGLenum internalFormat, GCGLenum type, bool unpackFlipY, bool unpackPremultiplyAlpha) final;
    RefPtr<NativeImage> videoFrameToNativeImage(VideoFrame&) final;
    void forceContextLost() final;

    // A command in the WebGL thread's queue. invoke runs it and destroys it.
    struct Command {
        void (*invoke)(Command&, GraphicsContextGL*);
        GraphicsContextGL* context;
        uint32_t size;
    };

private:
    class ClientBridge;
    class Queue;

    GraphicsContextGLThreadedSummit(const GraphicsContextGLAttributes&);

    // What the main thread keeps of the context's state; the WebGL thread
    // gives it with each call that waits.
    struct Mirror {
        // Made on WebGL's thread in this order: 0 is none.
        uint64_t sequence { 0 };
        bool contextLost { false };
        int width { 0 };
        int height { 0 };
        std::optional<size_t> estimatedMemoryCost;
    };
    void updateFrom(const Mirror&);
    static Mirror mirrorOf(GraphicsContextGL&);

    // Space for a command of size bytes in the queue; commit() hands it over.
    void* reserve(size_t);
    void commit(void*);

    template<typename F> void post(F&& function)
    {
        postTo(m_context.get(), std::forward<F>(function));
    }

    template<typename F> void postTo(GraphicsContextGL* target, F&& function)
    {
        using Function = std::decay_t<F>;
        struct Record {
            Command header;
            Function function;
        };
        auto* record = static_cast<Record*>(reserve(sizeof(Record)));
        new (&record->function) Function(std::forward<F>(function));
        record->header.invoke = [](Command& command, GraphicsContextGL* context) {
            auto& record = reinterpret_cast<Record&>(command);
            record.function(*context);
            record.function.~Function();
        };
        record->header.context = target;
        commit(record);
    }

    // The data is copied into the command, after the function.
WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN
    template<typename T, size_t Extent, typename F> void postWithData(std::span<T, Extent> data, F&& function)
    {
        using Value = std::remove_const_t<T>;
        using Function = std::decay_t<F>;
        struct Record {
            Command header;
            Function function;
            size_t count;
            bool isNull;
        };
        constexpr size_t dataOffset = (sizeof(Record) + alignof(std::max_align_t) - 1) & ~(alignof(std::max_align_t) - 1);
        auto* record = static_cast<Record*>(reserve(dataOffset + data.size_bytes()));
        new (&record->function) Function(std::forward<F>(function));
        record->count = data.size();
        record->isNull = !data.data();
        if (!data.empty())
            memcpy(reinterpret_cast<uint8_t*>(record) + dataOffset, data.data(), data.size_bytes());
        record->header.invoke = [](Command& command, GraphicsContextGL* context) {
            auto& record = reinterpret_cast<Record&>(command);
            std::span<const Value> copied;
            if (!record.isNull)
                copied = std::span<const Value> { reinterpret_cast<const Value*>(reinterpret_cast<uint8_t*>(&record) + dataOffset), record.count };
            record.function(*context, copied);
            record.function.~Function();
        };
        record->header.context = m_context.get();
        commit(record);
    }
WTF_ALLOW_UNSAFE_BUFFER_USAGE_END

    // Runs function on the WebGL thread after everything queued, and waits.
    template<typename F> auto sync(F&& function) -> decltype(function(std::declval<GraphicsContextGL&>()))
    {
        using Result = decltype(function(std::declval<GraphicsContextGL&>()));
        if constexpr (std::is_void_v<Result>) {
            runAndWait([&](GraphicsContextGL& context) {
                function(context);
            });
        } else {
            std::optional<Result> result;
            runAndWait([&](GraphicsContextGL& context) {
                result.emplace(function(context));
            });
            if (!result)
                return Result { };
            return WTF::move(*result);
        }
    }
    void runAndWait(const Function<void(GraphicsContextGL&)>&);

    template<typename T, size_t N> static std::array<std::remove_const_t<T>, N> copySpanSummit(std::span<T, N> span)
    {
        std::array<std::remove_const_t<T>, N> array;
        std::copy(span.begin(), span.end(), array.begin());
        return array;
    }

    void frameDoneOnWebGLThread(uint64_t frame);
    void waitForFrame(uint64_t frame);
    void contextLostOnWebGLThread();
    void debugMessageOnWebGLThread(GCGLenum, GCGLenum, GCGLenum, Vector<char8_t>&&);
    void memoryCostChangedOnWebGLThread();

    Queue& m_queue;
    // Made and destroyed on the WebGL thread; only used there.
    RefPtr<GraphicsContextGL> m_context;
    Ref<ClientBridge> m_bridge;
    RefPtr<GraphicsLayerContentsDisplayDelegate> m_layerContentsDisplayDelegate;
    std::optional<size_t> m_estimatedMemoryCost;
    // Frames given to WebGL's thread to present (prepareForDisplay).
    uint64_t m_framesPosted { 0 };
    uint64_t m_mirrorSequence { 0 };
};
#endif // PLATFORM(WPE)

} // namespace WebCore

#endif // ENABLE(WEBGL) && USE(SUMMIT)
