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

#include "config.h"
#include "GraphicsContextGLThreadedSummit.h"

#if ENABLE(WEBGL) && USE(SUMMIT)

#include "GraphicsLayerContentsDisplayDelegate.h"
#include "NativeImage.h"
#include "VideoFrame.h"
#include <atomic>
#include <cstdlib>
#include <wtf/Condition.h>
#include <wtf/Lock.h>
#include <wtf/MainThread.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Threading.h>
#include <wtf/UniqueRef.h>

WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN

namespace WebCore {

static thread_local bool s_isWebGLThread = false;

bool isWebGLThreadSummit()
{
    return s_isWebGLThread;
}

bool GraphicsContextGLThreadedSummit::isEnabled()
{
    static bool enabled = [] {
        const char* value = getenv("SUMMIT_WEBGL_THREAD");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}

// The commands, in blocks that the main thread fills and the WebGL thread
// empties: one writer and one reader, and no lock while both are busy.
class GraphicsContextGLThreadedSummit::Queue {
    WTF_MAKE_NONCOPYABLE(Queue);
public:
    static Queue& singleton()
    {
        static NeverDestroyed<Queue> queue;
        return queue;
    }

    Queue()
    {
        m_writeBlock = m_readBlock = newBlock(blockSize);
        m_thread = Thread::create("WebGL"_s, [this] {
            s_isWebGLThread = true;
            run();
        }, ThreadType::Graphics, Thread::QOS::UserInteractive);
    }

    void* reserve(size_t size)
    {
        size = roundUp(size);
        if (m_writeOffset + size > m_writeBlock->capacity) {
            // The page records faster than the GPU draws (no frame to wait
            // for, as in a compute loop): wait for the WebGL thread rather
            // than queue without end.
            if (m_blocksInFlight.load(std::memory_order_relaxed) >= maximumBlocksInFlight && !m_draining) {
                m_draining = true;
                runAndWait(nullptr, [](GraphicsContextGL*) { });
                m_draining = false;
            }
            auto* next = newBlock(std::max(blockSize, size));
            m_writeBlock->next = next;
            m_writeBlock->sealed.store(true, std::memory_order_seq_cst);
            wakeReader(Wake::Now);
            m_writeBlock = next;
            m_writeOffset = 0;
        }
        auto* command = m_writeBlock->data + m_writeOffset;
        reinterpret_cast<Command*>(command)->size = size;
        return command;
    }

    // A sleeping WebGL thread is woken for a batch of commands, not each
    // one: a wake-up costs the main thread a system call, and the two threads
    // often share a core.
    enum class Wake : bool { Batched, Now };
    void commit(void* command, Wake wake = Wake::Batched)
    {
        ASSERT(command == m_writeBlock->data + m_writeOffset);
        auto size = reinterpret_cast<Command*>(command)->size;
        m_writeOffset += size;
        m_unwokenBytes += size;
        m_writeBlock->written.store(m_writeOffset, std::memory_order_seq_cst);
        wakeReader(wake);
    }

    // Has everything queued run soon, as when nothing will wait for it.
    void flush() { wakeReader(Wake::Now); }

    void runAndWait(GraphicsContextGL* context, const Function<void(GraphicsContextGL*)>& function)
    {
        struct Record {
            Command header;
            const Function<void(GraphicsContextGL*)>* function;
            std::atomic<bool>* done;
        };
        std::atomic<bool> done { false };
        auto* record = static_cast<Record*>(reserve(sizeof(Record)));
        record->function = &function;
        record->done = &done;
        record->header.context = context;
        record->header.invoke = [](Command& command, GraphicsContextGL* context) {
            auto& record = reinterpret_cast<Record&>(command);
            (*record.function)(context);
            record.done->store(true, std::memory_order_seq_cst);
            if (Queue::singleton().m_writerWaiting.load(std::memory_order_seq_cst)) {
                Locker locker { Queue::singleton().m_lock };
                Queue::singleton().m_writerCondition.notifyAll();
            }
        };
        commit(record, Wake::Now);

        // The WebGL thread usually answers within microseconds: spin first.
        auto spinUntil = MonotonicTime::now() + 50_us;
        while (!done.load(std::memory_order_acquire)) {
            if (MonotonicTime::now() < spinUntil) {
                Thread::yield();
                continue;
            }
            Locker locker { m_lock };
            m_writerWaiting.store(true, std::memory_order_seq_cst);
            while (!done.load(std::memory_order_seq_cst))
                m_writerCondition.wait(m_lock);
            m_writerWaiting.store(false, std::memory_order_relaxed);
        }
    }

private:
    static constexpr size_t blockSize = 1024 * 1024;
    static constexpr unsigned maximumBlocksInFlight = 16;
    static constexpr size_t wakeBatchBytes = 32 * 1024;
    static constexpr size_t alignment = alignof(std::max_align_t);
    static size_t roundUp(size_t size) { return (size + alignment - 1) & ~(alignment - 1); }

    struct Block {
        Block* next { nullptr };
        std::atomic<size_t> written { 0 };
        std::atomic<bool> sealed { false };
        size_t capacity { 0 };
        alignas(std::max_align_t) uint8_t data[1];
    };

    Block* newBlock(size_t capacity)
    {
        m_blocksInFlight.fetch_add(1, std::memory_order_relaxed);
        if (capacity == blockSize) {
            Locker locker { m_freeLock };
            if (!m_freeBlocks.isEmpty()) {
                auto* block = new (m_freeBlocks.takeLast()) Block { };
                block->capacity = blockSize;
                return block;
            }
        }
        auto* memory = fastAlignedMalloc(alignment, sizeof(Block) + capacity);
        auto* block = new (memory) Block { };
        block->capacity = capacity;
        return block;
    }

    void recycle(Block* block)
    {
        m_blocksInFlight.fetch_sub(1, std::memory_order_relaxed);
        if (block->capacity == blockSize) {
            Locker locker { m_freeLock };
            if (m_freeBlocks.size() < 4) {
                block->~Block();
                m_freeBlocks.append(block);
                return;
            }
        }
        block->~Block();
        fastFree(block);
    }

    void wakeReader(Wake wake)
    {
        if (wake == Wake::Batched && m_unwokenBytes < wakeBatchBytes)
            return;
        m_unwokenBytes = 0;
        if (!m_readerSleeping.load(std::memory_order_seq_cst))
            return;
        Locker locker { m_lock };
        m_readerCondition.notifyOne();
    }

    bool hasWork()
    {
        return m_readOffset < m_readBlock->written.load(std::memory_order_seq_cst) || m_readBlock->sealed.load(std::memory_order_seq_cst);
    }

    void run()
    {
        while (true) {
            size_t written = m_readBlock->written.load(std::memory_order_acquire);
            if (m_readOffset < written) {
                do {
                    auto& command = *reinterpret_cast<Command*>(m_readBlock->data + m_readOffset);
                    auto size = command.size;
                    command.invoke(command, command.context);
                    m_readOffset += size;
                } while (m_readOffset < written);
                continue;
            }
            if (m_readBlock->sealed.load(std::memory_order_acquire)) {
                if (m_readOffset < m_readBlock->written.load(std::memory_order_acquire))
                    continue;
                auto* next = m_readBlock->next;
                recycle(m_readBlock);
                m_readBlock = next;
                m_readOffset = 0;
                continue;
            }
            // Nothing to do: spin a little, as the page usually sends more
            // within a frame, then sleep until it does.
            auto spinUntil = MonotonicTime::now() + 20_us;
            bool found = false;
            while (MonotonicTime::now() < spinUntil) {
                if (hasWork()) {
                    found = true;
                    break;
                }
                Thread::yield();
            }
            if (found)
                continue;
            Locker locker { m_lock };
            m_readerSleeping.store(true, std::memory_order_seq_cst);
            while (!hasWork())
                m_readerCondition.wait(m_lock);
            m_readerSleeping.store(false, std::memory_order_relaxed);
        }
    }

    // The main thread's.
    Block* m_writeBlock { nullptr };
    size_t m_writeOffset { 0 };
    bool m_draining { false };
    size_t m_unwokenBytes { 0 };
    std::atomic<unsigned> m_blocksInFlight { 0 };
    // The WebGL thread's.
    Block* m_readBlock { nullptr };
    size_t m_readOffset { 0 };

    Lock m_lock;
    Condition m_readerCondition;
    Condition m_writerCondition;
    std::atomic<bool> m_readerSleeping { false };
    std::atomic<bool> m_writerWaiting { false };

    Lock m_freeLock;
    Vector<Block*> m_freeBlocks WTF_GUARDED_BY_LOCK(m_freeLock);
    RefPtr<Thread> m_thread;
};

// The ANGLE context's client, on the WebGL thread: it tells the main thread.
class GraphicsContextGLThreadedSummit::ClientBridge final : public ThreadSafeRefCounted<ClientBridge>, public GraphicsContextGL::Client {
public:
    static Ref<ClientBridge> create(GraphicsContextGLThreadedSummit& owner) { return adoptRef(*new ClientBridge(owner)); }

    // Main thread.
    void detach() { m_owner = nullptr; }

    // WebGL's thread: the frame is presented (its buffer is the layer's).
    void frameDone(uint64_t frame, const Mirror& mirror)
    {
        {
            Locker locker { m_frameLock };
            m_framesDone = frame;
            m_mirror = mirror;
            m_frameCondition.notifyAll();
        }
        callOnMainThread([bridge = Ref { *this }, frame] {
            if (auto* owner = bridge->m_owner)
                owner->frameDoneOnWebGLThread(frame);
        });
    }

    // Main thread: waits until the frame is presented, and returns the
    // context's state as of then.
    Mirror waitForFrame(uint64_t frame)
    {
        Locker locker { m_frameLock };
        while (m_framesDone < frame)
            m_frameCondition.wait(m_frameLock);
        return m_mirror;
    }

    void forceContextLost() final
    {
        callOnMainThread([bridge = Ref { *this }] {
            if (auto* owner = bridge->m_owner)
                owner->contextLostOnWebGLThread();
        });
    }

    void addDebugMessage(GCGLenum type, GCGLenum id, GCGLenum severity, std::span<const char8_t> message) final
    {
        callOnMainThread([bridge = Ref { *this }, type, id, severity, message = Vector<char8_t> { message }]() mutable {
            if (auto* owner = bridge->m_owner)
                owner->debugMessageOnWebGLThread(type, id, severity, WTF::move(message));
        });
    }

    void didChangeMemoryCost() final
    {
        callOnMainThread([bridge = Ref { *this }] {
            if (auto* owner = bridge->m_owner)
                owner->memoryCostChangedOnWebGLThread();
        });
    }

private:
    explicit ClientBridge(GraphicsContextGLThreadedSummit& owner)
        : m_owner(&owner)
    {
    }

    GraphicsContextGLThreadedSummit* m_owner;
    Lock m_frameLock;
    Condition m_frameCondition;
    uint64_t m_framesDone WTF_GUARDED_BY_LOCK(m_frameLock) { 0 };
    Mirror m_mirror WTF_GUARDED_BY_LOCK(m_frameLock);
};

RefPtr<GraphicsContextGL> GraphicsContextGLThreadedSummit::create(const GraphicsContextGLAttributes& attributes, Function<RefPtr<GraphicsContextGL>(const GraphicsContextGLAttributes&)>&& create)
{
    Ref context = adoptRef(*new GraphicsContextGLThreadedSummit(attributes));
    Mirror mirror;
    std::optional<GraphicsContextGLAttributes> madeAttributes;
    RefPtr<GraphicsLayerContentsDisplayDelegate> delegate;
    context->m_queue.runAndWait(nullptr, [&](GraphicsContextGL*) {
        context->m_context = create(attributes);
        if (!context->m_context)
            return;
        context->m_context->setClient(context->m_bridge.ptr());
        mirror = mirrorOf(*context->m_context);
        madeAttributes = context->m_context->contextAttributes();
        delegate = context->m_context->layerContentsDisplayDelegate();
    });
    if (!madeAttributes)
        return nullptr;
    context->setContextAttributes(*madeAttributes);
    context->updateFrom(mirror);
    context->m_layerContentsDisplayDelegate = WTF::move(delegate);
    return context;
}

GraphicsContextGLThreadedSummit::GraphicsContextGLThreadedSummit(const GraphicsContextGLAttributes& attributes)
    : GraphicsContextGL(attributes)
    , m_queue(Queue::singleton())
    , m_bridge(ClientBridge::create(*this))
{
}

GraphicsContextGLThreadedSummit::~GraphicsContextGLThreadedSummit()
{
    m_bridge->detach();
    if (!m_context)
        return;
    // The ANGLE context goes on the WebGL thread, after its last commands.
    auto* target = m_context.get();
    postTo(target, [context = WTF::move(m_context)](GraphicsContextGL&) mutable {
        context->setClient(nullptr);
        context = nullptr;
    });
    m_queue.flush();
}

GraphicsContextGLThreadedSummit::Mirror GraphicsContextGLThreadedSummit::mirrorOf(GraphicsContextGL& context)
{
    static uint64_t sequence; // WebGL's thread only.
    auto size = context.getInternalFramebufferSize();
    return { ++sequence, context.isContextLost(), size.width(), size.height(), context.estimatedMemoryCost() };
}

void GraphicsContextGLThreadedSummit::updateFrom(const Mirror& mirror)
{
    // A frame's state can be older than a later call's that waited.
    if (mirror.sequence <= m_mirrorSequence)
        return;
    m_mirrorSequence = mirror.sequence;
    m_currentWidth = mirror.width;
    m_currentHeight = mirror.height;
    m_estimatedMemoryCost = mirror.estimatedMemoryCost;
    if (mirror.contextLost && !m_contextLost)
        contextLostOnWebGLThread();
}

void* GraphicsContextGLThreadedSummit::reserve(size_t size)
{
    return m_queue.reserve(size);
}

void GraphicsContextGLThreadedSummit::commit(void* command)
{
    m_queue.commit(command);
}

void GraphicsContextGLThreadedSummit::runAndWait(const Function<void(GraphicsContextGL&)>& function)
{
    Mirror mirror;
    m_queue.runAndWait(m_context.get(), [&](GraphicsContextGL* context) {
        function(*context);
        mirror = mirrorOf(*context);
    });
    updateFrom(mirror);
}

void GraphicsContextGLThreadedSummit::contextLostOnWebGLThread()
{
    if (m_contextLost)
        return;
    m_contextLost = true;
    if (m_client)
        m_client->forceContextLost();
}

void GraphicsContextGLThreadedSummit::debugMessageOnWebGLThread(GCGLenum type, GCGLenum id, GCGLenum severity, Vector<char8_t>&& message)
{
    if (m_client)
        m_client->addDebugMessage(type, id, severity, message.span());
}

void GraphicsContextGLThreadedSummit::memoryCostChangedOnWebGLThread()
{
    if (m_client)
        m_client->didChangeMemoryCost();
}

RefPtr<GraphicsLayerContentsDisplayDelegate> GraphicsContextGLThreadedSummit::layerContentsDisplayDelegate()
{
    return m_layerContentsDisplayDelegate;
}

std::optional<size_t> GraphicsContextGLThreadedSummit::estimatedMemoryCost()
{
    // WebGL asks after every draw: the cost as of the last call that waited
    // (each frame's prepareForDisplay) is recent enough.
    return m_estimatedMemoryCost;
}

GCGLErrorCodeSet GraphicsContextGLThreadedSummit::getErrors()
{
    if (isContextLost())
        return { };
    return sync([&](GraphicsContextGL& gl) { return gl.getErrors(); });
}

void GraphicsContextGLThreadedSummit::readPixels(IntRect rect, GCGLenum format, GCGLenum type, std::span<uint8_t> data, GCGLint packAlignment, GCGLint packRowLength, GCGLboolean packReverseRowOrder)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.readPixels(rect, format, type, data, packAlignment, packRowLength, packReverseRowOrder); });
}

void GraphicsContextGLThreadedSummit::getBufferSubData(GCGLenum target, GCGLintptr offset, std::span<uint8_t> data)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.getBufferSubData(target, offset, data); });
}

void GraphicsContextGLThreadedSummit::invalidateFramebuffer(GCGLenum target, std::span<const GCGLenum> attachments)
{
    if (isContextLost())
        return;
    postWithData(attachments, [target](GraphicsContextGL& gl, std::span<const GCGLenum> copied) { gl.invalidateFramebuffer(target, copied); });
}

void GraphicsContextGLThreadedSummit::invalidateSubFramebuffer(GCGLenum target, std::span<const GCGLenum> attachments, GCGLint x, GCGLint y, GCGLsizei width, GCGLsizei height)
{
    if (isContextLost())
        return;
    postWithData(attachments, [target, x, y, width, height](GraphicsContextGL& gl, std::span<const GCGLenum> copied) { gl.invalidateSubFramebuffer(target, copied, x, y, width, height); });
}

void GraphicsContextGLThreadedSummit::drawBuffers(std::span<const GCGLenum> bufs)
{
    if (isContextLost())
        return;
    postWithData(bufs, [](GraphicsContextGL& gl, std::span<const GCGLenum> copied) { gl.drawBuffers(copied); });
}

void GraphicsContextGLThreadedSummit::drawBuffersEXT(std::span<const GCGLenum> bufs)
{
    if (isContextLost())
        return;
    postWithData(bufs, [](GraphicsContextGL& gl, std::span<const GCGLenum> copied) { gl.drawBuffersEXT(copied); });
}

void GraphicsContextGLThreadedSummit::framebufferDiscard(GCGLenum target, std::span<const GCGLenum> attachments)
{
    if (isContextLost())
        return;
    postWithData(attachments, [target](GraphicsContextGL& gl, std::span<const GCGLenum> copied) { gl.framebufferDiscard(target, copied); });
}

#if ENABLE(WEBXR) && USE(OPENXR)
WTF::UnixFileDescriptor GraphicsContextGLThreadedSummit::exportExternalSync(GCGLExternalSync sync)
{
    if (isContextLost())
        return { };
    return this->sync([&](GraphicsContextGL& gl) { return gl.exportExternalSync(sync); });
}
#endif

// The multi-draw calls are rare: they wait rather than copy several spans.
void GraphicsContextGLThreadedSummit::multiDrawArraysANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLint, const GCGLsizei> firstsAndCounts)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.multiDrawArraysANGLE(mode, firstsAndCounts); });
}

void GraphicsContextGLThreadedSummit::multiDrawArraysInstancedANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLint, const GCGLsizei, const GCGLsizei> firstsCountsAndInstanceCounts)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.multiDrawArraysInstancedANGLE(mode, firstsCountsAndInstanceCounts); });
}

void GraphicsContextGLThreadedSummit::multiDrawElementsANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLsizei, const GCGLsizei> countsAndOffsets, GCGLenum type)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.multiDrawElementsANGLE(mode, countsAndOffsets, type); });
}

void GraphicsContextGLThreadedSummit::multiDrawElementsInstancedANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLsizei, const GCGLsizei, const GCGLsizei> countsOffsetsAndInstanceCounts, GCGLenum type)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.multiDrawElementsInstancedANGLE(mode, countsOffsetsAndInstanceCounts, type); });
}

void GraphicsContextGLThreadedSummit::multiDrawArraysInstancedBaseInstanceANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLint, const GCGLsizei, const GCGLsizei, const GCGLuint> firstsCountsInstanceCountsAndBaseInstances)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.multiDrawArraysInstancedBaseInstanceANGLE(mode, firstsCountsInstanceCountsAndBaseInstances); });
}

void GraphicsContextGLThreadedSummit::multiDrawElementsInstancedBaseVertexBaseInstanceANGLE(GCGLenum mode, GCGLSpanTuple<const GCGLsizei, const GCGLsizei, const GCGLsizei, const GCGLint, const GCGLuint> countsOffsetsInstanceCountsBaseVerticesAndBaseInstances, GCGLenum type)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.multiDrawElementsInstancedBaseVertexBaseInstanceANGLE(mode, countsOffsetsInstanceCountsBaseVerticesAndBaseInstances, type); });
}

bool GraphicsContextGLThreadedSummit::supportsExtension(GCGLExtension extension)
{
    return sync([&](GraphicsContextGL& gl) { return gl.supportsExtension(extension); });
}

bool GraphicsContextGLThreadedSummit::enableExtension(GCGLExtension extension)
{
    return sync([&](GraphicsContextGL& gl) { return gl.enableExtension(extension); });
}

#define SUMMIT_FORWARD_LIMIT(type, name) \
    type GraphicsContextGLThreadedSummit::name() \
    { \
        return sync([&](GraphicsContextGL& gl) { return gl.name(); }); \
    }

SUMMIT_FORWARD_LIMIT(GCGLint, maxCombinedTextureImageUnits)
SUMMIT_FORWARD_LIMIT(GCGLint, maxVertexAttribs)
SUMMIT_FORWARD_LIMIT(GCGLint, maxTextureSize)
SUMMIT_FORWARD_LIMIT(GCGLint, maxCubeMapTextureSize)
SUMMIT_FORWARD_LIMIT(GCGLint, maxRenderbufferSize)
SUMMIT_FORWARD_LIMIT(GCGLint, maxSamples)
SUMMIT_FORWARD_LIMIT(GCGLint, maxTransformFeedbackSeparateAttribs)
SUMMIT_FORWARD_LIMIT(GCGLint, maxUniformBufferBindings)
SUMMIT_FORWARD_LIMIT(GCGLint, uniformBufferOffsetAlignment)
SUMMIT_FORWARD_LIMIT(GCGLint, max3DTextureSize)
SUMMIT_FORWARD_LIMIT(GCGLint, maxArrayTextureLayers)

#undef SUMMIT_FORWARD_LIMIT

std::array<GCGLint, 2> GraphicsContextGLThreadedSummit::maxViewportDims()
{
    return sync([&](GraphicsContextGL& gl) { return gl.maxViewportDims(); });
}

std::array<GCGLint, 2> GraphicsContextGLThreadedSummit::maxDrawingBufferSize()
{
    return sync([&](GraphicsContextGL& gl) { return gl.maxDrawingBufferSize(); });
}

void GraphicsContextGLThreadedSummit::reshape(int width, int height)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.reshape(width, height); });
}

void GraphicsContextGLThreadedSummit::setDrawingBufferColorSpace(const ColorSpace& colorSpace)
{
    if (isContextLost())
        return;
    sync([&](GraphicsContextGL& gl) { gl.setDrawingBufferColorSpace(colorSpace); });
}

void GraphicsContextGLThreadedSummit::prepareForDisplay()
{
    if (isContextLost())
        return;
    // The frame is presented from WebGL's thread, which hands its buffer to
    // the layer: the page goes on to its next frame meanwhile, as WebGL's
    // thread draws this one. Not more than one frame waits: the layer then
    // shows the frame before this one.
    waitForFrame(m_framesPosted);
    auto frame = ++m_framesPosted;
    post([bridge = m_bridge.copyRef(), frame](GraphicsContextGL& gl) {
        gl.prepareForDisplay();
        bridge->frameDone(frame, mirrorOf(gl));
    });
    m_queue.flush();
}

void GraphicsContextGLThreadedSummit::waitForFrame(uint64_t frame)
{
    updateFrom(m_bridge->waitForFrame(frame));
}

void GraphicsContextGLThreadedSummit::frameDoneOnWebGLThread(uint64_t frame)
{
    // The layer took the frame before this one, if any: it shows this one
    // only if asked, which the page's next frame would otherwise do.
    if (frame == m_framesPosted && m_client)
        m_client->displayBufferReadySummit();
}

RefPtr<NativeImage> GraphicsContextGLThreadedSummit::copyNativeImage(SurfaceBuffer buffer)
{
    if (isContextLost())
        return nullptr;
    return sync([&](GraphicsContextGL& gl) { return gl.copyNativeImage(buffer); });
}

RefPtr<VideoFrame> GraphicsContextGLThreadedSummit::surfaceBufferToVideoFrame(SurfaceBuffer buffer)
{
    if (isContextLost())
        return nullptr;
    return sync([&](GraphicsContextGL& gl) { return gl.surfaceBufferToVideoFrame(buffer); });
}

void GraphicsContextGLThreadedSummit::simulateEventForTesting(SimulatedEventForTesting event)
{
    sync([&](GraphicsContextGL& gl) { gl.simulateEventForTesting(event); });
}

bool GraphicsContextGLThreadedSummit::copyTextureFromVideoFrame(VideoFrame& frame, PlatformGLObject texture, GCGLenum target, GCGLint level, GCGLenum internalFormat, GCGLenum type, bool unpackFlipY, bool unpackPremultiplyAlpha)
{
    if (isContextLost())
        return false;
    return sync([&](GraphicsContextGL& gl) { return gl.copyTextureFromVideoFrame(frame, texture, target, level, internalFormat, type, unpackFlipY, unpackPremultiplyAlpha); });
}

RefPtr<NativeImage> GraphicsContextGLThreadedSummit::videoFrameToNativeImage(VideoFrame& frame)
{
    if (isContextLost())
        return nullptr;
    return sync([&](GraphicsContextGL& gl) { return gl.videoFrameToNativeImage(frame); });
}

void GraphicsContextGLThreadedSummit::forceContextLost()
{
    contextLostOnWebGLThread();
}

} // namespace WebCore

WTF_ALLOW_UNSAFE_BUFFER_USAGE_END

#endif // ENABLE(WEBGL) && USE(SUMMIT)
