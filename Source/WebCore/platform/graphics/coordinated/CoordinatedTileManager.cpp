/*
 * Copyright (C) 2026 Igalia S.L.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above
 *    copyright notice, this list of conditions and the following
 *    disclaimer in the documentation and/or other materials provided
 *    with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "CoordinatedTileManager.h"

#if USE(COORDINATED_GRAPHICS)
#include "CoordinatedPlatformLayer.h"
#include "CoordinatedTileBuffer.h"
#include "GraphicsLayerCoordinated.h"
#include "IntRect.h"
#include "PlatformDisplay.h"
#include "ProcessCapabilities.h"
#include "RenderingMode.h"
#include <wtf/NumberOfCores.h>
#include <wtf/SystemTracing.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/StringToIntegerConversion.h>

#if USE(SKIA)
#include "SkiaPaintingEngine.h"
#include "SkiaRecordingResult.h"
#if USE(SUMMIT)
#include <cstdlib>
#include <cstring>
#endif
#elif USE(CAIRO)
#include "CairoPaintingContext.h"
#include "CairoPaintingEngine.h"
#include "FloatRect.h"
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(CoordinatedTileManager);

#if USE(SKIA)

static bool canPerformAcceleratedRendering()
{
#if PLATFORM(HAIKU)
    // Where GPU tiles were measured to be faster (SUMMIT_GPU_TILES).
    return SkiaPaintingEngine::paintsTilesOnGPUHaiku();
#else
    return ProcessCapabilities::canUseAcceleratedBuffers() && PlatformDisplay::sharedDisplay().skiaGLContext();
#endif
}

unsigned CoordinatedTileManager::numberOfPaintingThreads()
{
    static std::once_flag onceFlag;
    static unsigned numberOfThreads = 0;

    std::call_once(onceFlag, [] {
#if PLATFORM(HAIKU)
        // The shared-memory compositor leaves layout and script work on the
        // WebProcess main thread. On the 32-logical-core workstation two tile
        // painters avoided the severe Speedometer stalls seen with eight
        // (October). On 6 Nov four kept Speedometer level (8.45, 7.89 against
        // 8.02, 8.48 with two) and raised MotionMark 344 -> 371, whose Design
        // test is bound by tile painting (six: 390, Speedometer 7.9): a
        // quarter of the logical cores, two to four. The Pi and the ROCK 5
        // keep two.
        numberOfThreads = std::max(2, std::min(4, WTF::numberOfProcessorCores() / 4));
        numberOfThreads = std::min<unsigned>(numberOfThreads, std::max(1, WTF::numberOfProcessorCores() / 2));
#else
        numberOfThreads = std::max(1, std::min(8, WTF::numberOfProcessorCores() / 2)); // By default, use half the CPU cores, capped at 8.
#endif

        const char* envString = getenv("WEBKIT_SKIA_TILE_PAINTING_THREADS");
        if (!envString)
            envString = getenv("WEBKIT_SKIA_CPU_PAINTING_THREADS");

        if (envString) {
            auto newValue = parseInteger<unsigned>(StringView::fromLatin1(envString));
            if (newValue && *newValue >= 1 && *newValue <= 8)
                numberOfThreads = *newValue;
            else
                WTFLogAlways("The number of Skia painting threads is not between 1 and 8. Using the default value %u\n", numberOfThreads);
        }
    });

    return numberOfThreads;
}

static Ref<WorkerPool> createWorkerPool()
{
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    // GPU tiles are painted with each painting thread's own Skia GL context,
    // on the process's pool of GPU painting threads.
    if (canPerformAcceleratedRendering()) {
        if (RefPtr pool = SkiaPaintingEngine::gpuPaintingWorkerPoolHaiku())
            return pool.releaseNonNull();
    }
#endif
    return WorkerPool::create("SkiaWorker"_s, CoordinatedTileManager::numberOfPaintingThreads());
}

std::unique_ptr<CoordinatedTileManager> CoordinatedTileManager::create(sk_sp<GrContextThreadSafeProxy>&& threadSafeGrContext)
{
    return makeUnique<CoordinatedTileManager>(WTF::move(threadSafeGrContext));
}

CoordinatedTileManager::CoordinatedTileManager(sk_sp<GrContextThreadSafeProxy>&& threadSafeGrContext)
    : m_paintingEngine(SkiaPaintingEngine::create(WTF::move(threadSafeGrContext)))
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    , m_maxPaintingRunnersSummit(std::max(1u, canPerformAcceleratedRendering() ? SkiaPaintingEngine::numberOfGPUPaintingThreads() : numberOfPaintingThreads()))
#elif USE(SUMMIT)
    , m_maxPaintingRunnersSummit(std::max(1u, numberOfPaintingThreads()))
#endif
    , m_paintingWorkerPool(createWorkerPool())
{
#if USE(TEXTURE_MAPPER)
    // The TextureMapper compositor's GL context is not Skia's: its tiles are recorded and replayed without one.
    ASSERT(!m_paintingEngine->threadSafeGrContext());
#endif
}

CoordinatedTileManager::~CoordinatedTileManager()
{
    auto tasks = [&] {
        Locker locker { m_paintingTaskQueueLock };
        return std::exchange(m_paintingTaskQueue, { });
    }();

    for (auto& task : tasks) {
        if (auto tileRenderingUpdateID = task.buffer->cancelPainting()) {
            // FIXME: pass tileRenderingUpdateID to didPaintTile() when we support starting next rendering
            // update while waiting for previous composition.
            task.layer->didPaintTile();
        }
    }

#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    // The pool may be the process's, which goes on without this manager: its
    // tasks for this one find the queue empty now, and finish.
    Locker locker { m_paintingTaskQueueLock };
    m_paintingRunnersConditionHaiku.wait(m_paintingTaskQueueLock, [&] {
        assertIsHeld(m_paintingTaskQueueLock);
        return !m_paintingRunnersSummit;
    });
#endif
}

const sk_sp<GrContextThreadSafeProxy>& CoordinatedTileManager::threadSafeGrContext() const
{
    return m_paintingEngine->threadSafeGrContext();
}

#if USE(SUMMIT)
void CoordinatedTileManager::setThreadSafeGrContextSummit(sk_sp<GrContextThreadSafeProxy>&& threadSafeGrContext)
{
    m_paintingEngine->setThreadSafeGrContextSummit(WTF::move(threadSafeGrContext));
}
#endif

Ref<SkiaRecordingResult> CoordinatedTileManager::record(const GraphicsLayerCoordinated& layer, const IntRect& recordRect, bool contentsOpaque, float contentsScale, unsigned dirtyTilesCount)
{
    return m_paintingEngine->record(layer, recordRect, canPerformAcceleratedRendering() ? RenderingMode::Accelerated : RenderingMode::Unaccelerated, contentsOpaque, contentsScale, dirtyTilesCount);
}

Ref<CoordinatedTileBuffer> CoordinatedTileManager::scheduleReplay(const GraphicsLayerCoordinated& layer, const Ref<SkiaRecordingResult>& recording, const IntRect& tileRect, const IntRect& dirtyRect, unsigned distance, bool isInScrollDirection)
{
    Ref buffer = [&] -> Ref<CoordinatedTileBuffer> {
        std::optional<uint64_t> tileRenderingUpdateID;
        if (!distance)
            tileRenderingUpdateID = m_currentRenderingUpdate;

        auto flags = recording->contentsOpaque() ? CoordinatedTileBuffer::NoFlags : CoordinatedTileBuffer::SupportsAlpha;
        auto inScrollDirection = isInScrollDirection ? CoordinatedTileBuffer::IsInScrollDirection::Yes : CoordinatedTileBuffer::IsInScrollDirection::No;
        if (recording->renderingMode() == RenderingMode::Unaccelerated)
            return CoordinatedUnacceleratedTileBuffer::create(dirtyRect.size(), flags, distance, inScrollDirection, tileRenderingUpdateID);

#if USE(TEXTURE_MAPPER)
        // A texture of the dirty rect's size, painted with the painting thread's own Skia GL context.
        return CoordinatedAcceleratedTileBuffer::create(dirtyRect.size(), flags, distance, inScrollDirection, tileRenderingUpdateID);
#else
        return CoordinatedAcceleratedTileBuffer::create(threadSafeGrContext(), tileRect.size(), flags, distance, inScrollDirection, tileRenderingUpdateID);
#endif
    }();

    Ref platformLayer = layer.coordinatedPlatformLayer();
    if (!distance) {
        // FIXME: pass m_currentRenderingUpdate to willPaintTile() when we support starting next rendering
        // update while waiting for previous composition.
        platformLayer->willPaintTile();
    }

    WTFBeginSignpost(this, QueueTilePaintingTask);
    {
        Locker locker { m_paintingTaskQueueLock };
        PaintingTaskPriority priority = { distance, isInScrollDirection, m_nextTaskSequence++ };
        size_t position = std::upper_bound(m_paintingTaskQueue.begin(), m_paintingTaskQueue.end(), priority, [](auto& priority, auto& task) {
            return priority < task.priority;
        }) - m_paintingTaskQueue.begin();
#if PLATFORM(HAIKU)
        m_paintingTaskQueue.insert(position, { WTF::move(priority), WTF::move(platformLayer), buffer.copyRef(), recording.copyRef(), tileRect, dirtyRect, !layer.isMaskLayer() });
#else
        m_paintingTaskQueue.insert(position, { WTF::move(priority), WTF::move(platformLayer), buffer.copyRef(), recording.copyRef(), tileRect, dirtyRect });
#endif
    }
    WTFEndSignpost(this, QueueTilePaintingTask);

#if USE(SUMMIT)
    postPaintingTaskSummit();
#else
    m_paintingWorkerPool->postTask([this] {
        auto task = [&] -> std::optional<PaintingTask> {
            Locker locker { m_paintingTaskQueueLock };
            if (m_paintingTaskQueue.isEmpty())
                return std::nullopt;
            return m_paintingTaskQueue.takeLast();
        }();

        if (!task)
            return;

        switch (task->buffer->beginPainting()) {
        case CoordinatedTileBuffer::BeginPaintingResult::Cancelled:
            return;
        case CoordinatedTileBuffer::BeginPaintingResult::Failed:
            break;
        case CoordinatedTileBuffer::BeginPaintingResult::Started:
            m_paintingEngine->replay(task->buffer, task->recording, task->tileRect, task->dirtyRect);
            break;
        }

        // FIXME: pass tileRenderingUpdateID to didPaintTile() when we support starting next rendering
        // update while waiting for previous composition.
        if (auto tileRenderingUpdateID = task->buffer->completePainting())
            task->layer->didPaintTile();
        else
            task->layer->didPaintPreRenderedTile();
    });
#endif
    return buffer;
}

#if USE(SUMMIT)
// A pool task paints the queue's tasks, in priority order, until none is left, and another is started only while
// fewer run than the pool has threads: each started task wakes a worker (ParkingLot), and with one task per tile
// that was 5 % of the web process's main thread in MotionMark on the ROCK 5, hundreds of wakeups a frame; on
// Android the main thread waited on the pool's lock against the waking workers in Speedometer on the Find N2.
// SUMMIT_TILE_JOB_RUNNERS=0: one pool task per tile, as upstream.
void CoordinatedTileManager::postPaintingTaskSummit()
{
    static const bool drains = [] {
        const char* value = getenv("SUMMIT_TILE_JOB_RUNNERS");
        return !value || strcmp(value, "0");
    }();

    {
        Locker locker { m_paintingTaskQueueLock };
        if (drains && m_paintingRunnersSummit >= m_maxPaintingRunnersSummit)
            return;
        ++m_paintingRunnersSummit;
    }

    m_paintingWorkerPool->postTask([this] {
        while (true) {
            std::optional<PaintingTask> task;
            {
                Locker locker { m_paintingTaskQueueLock };
                // Decided under the lock: a task queued after this sees one runner fewer and starts another.
                if (m_paintingTaskQueue.isEmpty()) {
                    --m_paintingRunnersSummit;
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
                    m_paintingRunnersConditionHaiku.notifyAll();
#endif
                    return;
                }
                task = m_paintingTaskQueue.takeLast();
            }

            paintTaskSummit(WTF::move(*task));

            if (!drains) {
                Locker locker { m_paintingTaskQueueLock };
                --m_paintingRunnersSummit;
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
                m_paintingRunnersConditionHaiku.notifyAll();
#endif
                return;
            }
        }
    });
}

void CoordinatedTileManager::paintTaskSummit(PaintingTask&& task)
{
    switch (task.buffer->beginPainting()) {
    case CoordinatedTileBuffer::BeginPaintingResult::Cancelled:
        return;
    case CoordinatedTileBuffer::BeginPaintingResult::Failed:
        break;
    case CoordinatedTileBuffer::BeginPaintingResult::Started:
#if PLATFORM(HAIKU)
        m_paintingEngine->replay(task.buffer, task.recording, task.tileRect, task.dirtyRect, task.mayHaveNoTexture);
#else
        m_paintingEngine->replay(task.buffer, task.recording, task.tileRect, task.dirtyRect);
#endif
        break;
    }

    // FIXME: pass tileRenderingUpdateID to didPaintTile() when we support starting next rendering
    // update while waiting for previous composition.
    if (auto tileRenderingUpdateID = task.buffer->completePainting())
        task.layer->didPaintTile();
    else
        task.layer->didPaintPreRenderedTile();
}
#endif

void CoordinatedTileManager::didFinishRenderingUpdate()
{
    if (!m_paintingTaskQueueNeedsUpdate)
        return;

    m_paintingTaskQueueNeedsUpdate = false;

    WTFBeginSignpost(this, TilePaintingTaskQueueSort);

    Locker locker { m_paintingTaskQueueLock };
    m_paintingTaskQueue.removeAllMatching([](auto& task) {
        if (task.buffer->paintingState() == CoordinatedTileBuffer::PaintingState::Cancelled)
            return true;

        auto bufferPriority = task.buffer->priority();
        task.priority.distance = bufferPriority.distance;
        task.priority.isInScrollDirection = bufferPriority.isInScrollDirection == CoordinatedTileBuffer::IsInScrollDirection::Yes;
        return false;
    });

    std::sort(m_paintingTaskQueue.begin(), m_paintingTaskQueue.end(), [](auto& a, auto& b) {
        return a.priority < b.priority;
    });

    WTFEndSignpost(this, TilePaintingTaskQueueSort);
}

#elif USE(CAIRO)

std::unique_ptr<CoordinatedTileManager> CoordinatedTileManager::create()
{
    return makeUnique<CoordinatedTileManager>();
}

CoordinatedTileManager::CoordinatedTileManager()
    : m_paintingEngine(Cairo::PaintingEngine::create())
{
}

Ref<CoordinatedTileBuffer> CoordinatedTileManager::schedulePaint(GraphicsLayerCoordinated& layer, const IntRect& dirtyRect, bool contentsOpaque, float contentsScale)
{
    FloatRect scaledDirtyRect(dirtyRect);
    scaledDirtyRect.scale(1 / contentsScale);

    auto buffer = CoordinatedUnacceleratedTileBuffer::create(dirtyRect.size(), contentsOpaque ? CoordinatedTileBuffer::NoFlags : CoordinatedTileBuffer::SupportsAlpha, 0, CoordinatedTileBuffer::IsInScrollDirection::No, std::nullopt);
    m_paintingEngine->paint(layer, buffer.get(), dirtyRect, enclosingIntRect(scaledDirtyRect), IntRect { { }, dirtyRect.size() }, contentsScale);
    return buffer;
}

CoordinatedTileManager::~CoordinatedTileManager() = default;

#endif

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS)
