/*
 * Copyright (C) 2010 Nokia Corporation and/or its subsidiary(-ies)
 * Copyright (C) 2015, 2025, 2026 Igalia S.L.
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

#include "config.h"
#include "BitmapTexturePool.h"

#if PLATFORM(HAIKU)
#if USE(LIBEPOXY)
#include <epoxy/egl.h>
#else
#include <EGL/egl.h>
#endif
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <wtf/Assertions.h>
#if USE(LIBEPOXY)
#include <epoxy/gl.h>
#else
#include <GLES2/gl2.h>
#endif
#endif

#include "GLContext.h"
#include "GLContextWrapper.h"
#include "PlatformDisplay.h"
#include <wtf/MainThread.h>
#include <wtf/TZoneMallocInlines.h>

#if USE(GLIB)
#include <wtf/glib/RunLoopSourcePriority.h>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(BitmapTexturePool);

#if defined(BITMAP_TEXTURE_POOL_MAX_SIZE_IN_MB) && BITMAP_TEXTURE_POOL_MAX_SIZE_IN_MB > 0
static constexpr size_t s_poolSizeLimitInBytes = BITMAP_TEXTURE_POOL_MAX_SIZE_IN_MB * MB;
#else
static constexpr size_t s_poolSizeLimitInBytes = std::numeric_limits<size_t>::max();
#endif

static constexpr Seconds s_releaseUnusedSecondsTolerance { 3_s };

// Each new GPU texture costs milliseconds on the laptop's amdgpu (the
// allocation ioctl), so on Haiku textures stay in the pool for 15 seconds
// instead of 3: a page scrolled again after a pause of a few seconds takes
// its tiles from the pool rather than making them again.
// SUMMIT_POOL_KEEP_SECONDS sets it.
static Seconds defaultReleaseUnusedSecondsTolerance()
{
#if PLATFORM(HAIKU)
    static const Seconds tolerance = [] {
        const char* value = getenv("SUMMIT_POOL_KEEP_SECONDS");
        return Seconds(value ? std::max(0.1, atof(value)) : 15);
    }();
    return tolerance;
#else
    return s_releaseUnusedSecondsTolerance;
#endif
}
static constexpr Seconds s_releaseUnusedTexturesTimerInterval { 500_ms };
static constexpr Seconds s_releaseUnusedSecondsToleranceOnLimitExceeded { 50_ms };
static constexpr Seconds s_releaseUnusedTexturesTimerIntervalOnLimitExceeded { 200_ms };

BitmapTexturePool& BitmapTexturePool::singleton()
{
    static NeverDestroyed<BitmapTexturePool> pool;
    return pool;
}

BitmapTexturePool::BitmapTexturePool()
    : m_releaseUnusedTexturesTimer(RunLoop::mainSingleton(), "BitmapTexturePool::ReleaseUnusedTexturesTimer"_s, this, &BitmapTexturePool::releaseUnusedTexturesTimerFired)
    , m_releaseUnusedSecondsTolerance(defaultReleaseUnusedSecondsTolerance())
    , m_releaseUnusedTexturesTimerInterval(s_releaseUnusedTexturesTimerInterval)
{
#if USE(GLIB)
    m_releaseUnusedTexturesTimer.setPriority(RunLoopSourcePriority::ReleaseUnusedResourcesTimer);
#endif
}

#if PLATFORM(HAIKU)
// Textures the pool made because none of the right size was free, for the
// compositor's timing trace.
static std::atomic<unsigned> s_createdTexturesHaiku;

unsigned takeCreatedPoolTexturesHaiku()
{
    return s_createdTexturesHaiku.exchange(0, std::memory_order_relaxed);
}
#endif

#if PLATFORM(HAIKU)
// The grid that bucketed textures' storage is on (SUMMIT_TEXTURE_BUCKETS:
// 0 or 1 for exact sizes, or another grid in pixels). Edge tiles are a
// layer's size modulo the tile size, and intermediate surfaces the size of
// what they hold: a layer resized or moved by a fraction of a pixel asked
// for a texture of a new size in every frame, and every one was a new GPU
// texture (a blurred layer animated in size made three a frame).
static int textureBucketGridHaiku()
{
    static const int grid = [] {
        const char* value = getenv("SUMMIT_TEXTURE_BUCKETS");
        if (!value)
            return 64;
        int grid = atoi(value);
        return grid > 1 ? std::min(grid, 1024) : 0;
    }();
    return grid;
}

static IntSize bucketedSizeHaiku(const IntSize& size, int grid)
{
    static const int maxTextureSize = [] {
        GLint max = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max);
        return max > 0 ? max : 4096;
    }();
    auto bucket = [&](int value) {
        return std::max(value, std::min(maxTextureSize, (value + grid - 1) / grid * grid));
    };
    return { bucket(size.width()), bucket(size.height()) };
}

Ref<BitmapTexture> BitmapTexturePool::acquireTexture(const IntSize& size, OptionSet<BitmapTexture::Flags> flags)
{
    return acquireTextureHaiku(size, size, flags, SizeMatchHaiku::Exact);
}

Ref<BitmapTexture> BitmapTexturePool::acquireBucketedTextureHaiku(const IntSize& size, OptionSet<BitmapTexture::Flags> flags)
{
    int grid = textureBucketGridHaiku();
    if (!grid || size.isEmpty())
        return acquireTextureHaiku(size, size, flags, SizeMatchHaiku::Exact);
    return acquireTextureHaiku(size, bucketedSizeHaiku(size, grid), flags, SizeMatchHaiku::Bucketed);
}

Ref<BitmapTexture> BitmapTexturePool::acquireTextureWithAllocationHaiku(const IntSize& size, const IntSize& allocatedSize, OptionSet<BitmapTexture::Flags> flags)
{
    return acquireTextureHaiku(size, allocatedSize, flags, SizeMatchHaiku::Allocation);
}

Ref<BitmapTexture> BitmapTexturePool::acquireTextureHaiku(const IntSize& size, const IntSize& allocatedSize, OptionSet<BitmapTexture::Flags> flags, SizeMatchHaiku match)
#else
Ref<BitmapTexture> BitmapTexturePool::acquireTexture(const IntSize& size, OptionSet<BitmapTexture::Flags> flags)
#endif
{
    ASSERT(GLContextWrapper::currentContext());
    Locker locker { m_lock };
#if PLATFORM(HAIKU)
    m_textures.removeAllMatching([&](const Entry& entry) {
        if (!entry.texture->hasLostContextHaiku())
            return false;
        m_poolSizeInBytes -= entry.texture->sizeInBytes();
        return true;
    });
    // Bucketed: a free texture whose storage holds the size and is at most a
    // grid step larger than the bucket's (and at most twice its area); the
    // smallest such one.
    const int grid = match == SizeMatchHaiku::Bucketed ? textureBucketGridHaiku() : 0;
    const uint64_t maxArea = 2 * uint64_t(allocatedSize.width()) * allocatedSize.height();
    auto sizeMatches = [&](const IntSize& storage) {
        switch (match) {
        case SizeMatchHaiku::Exact:
            return storage == size;
        case SizeMatchHaiku::Allocation:
            return storage == allocatedSize;
        case SizeMatchHaiku::Bucketed:
            return storage.width() >= size.width() && storage.height() >= size.height()
                && storage.width() <= allocatedSize.width() + grid && storage.height() <= allocatedSize.height() + grid
                && uint64_t(storage.width()) * storage.height() <= maxArea;
        }
        return false;
    };
#endif
    auto entryMatches = [&](Entry& entry) {
        return entry.texture->refCount() == 1
#if PLATFORM(HAIKU)
            && entry.texture->belongsToCurrentContextHaiku()
            && sizeMatches(entry.texture->allocatedSize())
#else
            && entry.texture->size() == size
#endif
#if USE(GBM)
            && entry.texture->flags().contains(BitmapTexture::Flags::BackedByDMABuf) == flags.contains(BitmapTexture::Flags::BackedByDMABuf)
            && entry.texture->flags().contains(BitmapTexture::Flags::ForceLinearBuffer) == flags.contains(BitmapTexture::Flags::ForceLinearBuffer)
            && entry.texture->flags().contains(BitmapTexture::Flags::ForceVivanteSuperTiledBuffer) == flags.contains(BitmapTexture::Flags::ForceVivanteSuperTiledBuffer)
#endif
            && entry.texture->flags().contains(BitmapTexture::Flags::UseBGRALayout) == flags.contains(BitmapTexture::Flags::UseBGRALayout)
#if PLATFORM(HAIKU)
            && entry.texture->flags().contains(BitmapTexture::Flags::SingleChannel) == flags.contains(BitmapTexture::Flags::SingleChannel)
            && entry.texture->flags().contains(BitmapTexture::Flags::TwoChannel) == flags.contains(BitmapTexture::Flags::TwoChannel)
#endif
            && entry.texture->flags().contains(BitmapTexture::Flags::NearestFiltering) == flags.contains(BitmapTexture::Flags::NearestFiltering);
    };
    Entry* selectedEntry = std::find_if(m_textures.begin(), m_textures.end(), entryMatches);
#if PLATFORM(HAIKU)
    if (match == SizeMatchHaiku::Bucketed && selectedEntry != m_textures.end()) {
        auto area = [](const Entry& entry) {
            auto storage = entry.texture->allocatedSize();
            return uint64_t(storage.width()) * storage.height();
        };
        for (auto* entry = selectedEntry + 1; entry != m_textures.end(); ++entry) {
            if (area(*entry) < area(*selectedEntry) && entryMatches(*entry))
                selectedEntry = entry;
        }
    }
#endif

    if (selectedEntry == m_textures.end()) {
#if PLATFORM(HAIKU)
        s_createdTexturesHaiku.fetch_add(1, std::memory_order_relaxed);
        static const bool tracePool = getenv("SUMMIT_POOL_TRACE");
        if (tracePool) {
            fprintf(stderr, "Summit texture pool: new %dx%d flags=0x%x storage=%dx%d (%zu textures)\n", size.width(), size.height(), flags.toRaw(), allocatedSize.width(), allocatedSize.height(), m_textures.size());
            if (!strcmp(getenv("SUMMIT_POOL_TRACE"), "2"))
                WTFReportBacktraceWithPrefix("    ");
        }
        m_textures.append(Entry(BitmapTexture::createHaiku(size, allocatedSize, flags)));
#else
        m_textures.append(Entry(BitmapTexture::create(size, flags)));
#endif
        selectedEntry = &m_textures.last();
        m_poolSizeInBytes += selectedEntry->texture->sizeInBytes();
    } else {
#if PLATFORM(HAIKU)
        if (match == SizeMatchHaiku::Bucketed)
            selectedEntry->texture->resetWithinAllocationHaiku(size, flags);
        else if (match == SizeMatchHaiku::Allocation) {
            RELEASE_ASSERT(allocatedSize == selectedEntry->texture->allocatedSize());
            selectedEntry->texture->resetWithinAllocationHaiku(size, flags);
        } else {
            RELEASE_ASSERT(size == selectedEntry->texture->allocatedSize());
            selectedEntry->texture->reset(size, flags);
        }
        RELEASE_ASSERT(size == selectedEntry->texture->size());
#else
        RELEASE_ASSERT(size == selectedEntry->texture->size());
        selectedEntry->texture->reset(size, flags);
#endif
    }

    enterLimitExceededModeIfNeeded();

    scheduleReleaseUnusedTextures();

    selectedEntry->markIsInUse();
    return selectedEntry->texture;
}

#if !PLATFORM(PLAYSTATION)
Ref<BitmapTexture> BitmapTexturePool::createTextureForImage(EGLImage image, const IntSize& size, OptionSet<BitmapTexture::Flags> flags)
{
    ASSERT(GLContextWrapper::currentContext());
    Locker locker { m_lock };
    auto texture = BitmapTexture::create(image, size, flags);
    m_imageTextures.append(texture.copyRef());
    scheduleReleaseUnusedTextures();
    return texture;
}
#endif

void BitmapTexturePool::releaseAllTextures()
{
    ASSERT(isMainThread());
    ASSERT(GLContextWrapper::currentContext());
    Locker locker { m_lock };
    m_releaseUnusedTexturesTimer.stop();
    m_textures.clear();
    m_imageTextures.clear();
    m_poolSizeInBytes = 0;
    exitLimitExceededModeIfNeeded();
}

void BitmapTexturePool::scheduleReleaseUnusedTextures()
{
    assertIsHeld(m_lock);
    if (m_releaseTimerActive && !m_releaseTimerImmediate)
        return;

    // A worker may hold m_lock while the timer fires on the main thread. The
    // timer's Haiku RunLoop operations take the main BLooper lock, so doing
    // them here from that worker deadlocks against the timer callback waiting
    // for m_lock. Only touch the timer on its owning run loop.
    if (!RunLoop::isMain()) {
        if (m_releaseTimerSchedulePending)
            return;
        m_releaseTimerSchedulePending = true;
        RunLoop::mainSingleton().dispatch([this] {
            Locker locker { m_lock };
            m_releaseTimerSchedulePending = false;
            scheduleReleaseUnusedTextures();
        });
        return;
    }

    bool immediate = m_releaseTimerImmediate;
    m_releaseTimerImmediate = false;
    m_releaseTimerActive = true;
    m_releaseUnusedTexturesTimer.startOneShot(immediate ? 0_s : m_releaseUnusedTexturesTimerInterval);
}

void BitmapTexturePool::releaseUnusedTexturesTimerFired()
{
    Locker locker { m_lock };
    m_releaseTimerActive = false;

    auto hasTextures = [this] -> bool {
        assertIsHeld(m_lock);
        if (!m_textures.isEmpty())
            return true;
        if (!m_imageTextures.isEmpty())
            return true;
        return false;
    };

    if (!hasTextures())
        return;

    MonotonicTime minUsedTime = MonotonicTime::now() - m_releaseUnusedSecondsTolerance;
#if PLATFORM(HAIKU)
    // Most idle pages keep all of their tile textures alive. Do not make a GL
    // context current twice a second when there is nothing we can release.
    bool hasReleasableTextures = std::any_of(m_textures.begin(), m_textures.end(), [&](const Entry& entry) {
        return entry.canBeReleased(minUsedTime);
    });
#if USE(GBM)
    hasReleasableTextures |= std::any_of(m_imageTextures.begin(), m_imageTextures.end(), [](const Ref<BitmapTexture>& texture) {
        return texture->refCount() == 1;
    });
#endif
    if (!hasReleasableTextures) {
        scheduleReleaseUnusedTextures();
        return;
    }
#endif

    auto releaseTexturesIfNeeded = [&] {
        assertIsHeld(m_lock);
        if (!m_textures.isEmpty()) {
            // Delete entries, which have been unused in releaseUnusedSecondsTolerance.
            auto matchCount = m_textures.removeAllMatching([this, &minUsedTime](const Entry& entry) {
                assertIsHeld(m_lock);
                if (entry.canBeReleased(minUsedTime)) {
                    m_poolSizeInBytes -= entry.texture->sizeInBytes();
                    return true;
                }
                return false;
            });

            if (matchCount)
                exitLimitExceededModeIfNeeded();
        }

        if (!m_imageTextures.isEmpty()) {
            m_imageTextures.removeAllMatching([](const BitmapTexture& texture) {
                return texture.refCount() == 1;
            });
        }
    };

#if PLATFORM(HAIKU)
    // The textures belong to the sharing context's group. Another context
    // current here (a canvas's or WebGL's, which is no GLContext) cannot
    // delete them: they were dropped undeleted and their GPU memory leaked.
    auto sharing = PlatformDisplay::sharedDisplay().sharingGLContext();
    auto* current = GLContext::current();
    bool currentCanDelete = current && current->platformContext() == eglGetCurrentContext()
        && (!sharing || current->resourceState().sharesObjectsWith(sharing->resourceState()));
    if (currentCanDelete)
        releaseTexturesIfNeeded();
    else if (sharing) {
        GLContext::ScopedGLContextCurrent scopedCurrent(*sharing);
        releaseTexturesIfNeeded();
    }
#else
    if (GLContextWrapper::currentContext())
        releaseTexturesIfNeeded();
#if !PLATFORM(WIN)
    else if (auto context = PlatformDisplay::sharedDisplay().sharingGLContext()) {
        GLContext::ScopedGLContextCurrent scopedCurrent(*context);
        releaseTexturesIfNeeded();
    }
#endif
#endif

    if (hasTextures())
        scheduleReleaseUnusedTextures();
}

void BitmapTexturePool::enterLimitExceededModeIfNeeded()
{
    assertIsHeld(m_lock);
    if (m_onLimitExceededMode)
        return;

    if (m_poolSizeInBytes > s_poolSizeLimitInBytes) {
        // If we allocated a new texture and this caused that we went over the size limit, enter limit exceeded mode,
        // set values for tolerance and interval for this mode, and trigger an immediate request to release textures.
        // While on limit exceeded mode, we are more aggressive releasing textures, by polling more often and keeping
        // the unused textures in the pool for smaller periods of time.
        m_onLimitExceededMode = true;
        m_releaseUnusedSecondsTolerance = s_releaseUnusedSecondsToleranceOnLimitExceeded;
        m_releaseUnusedTexturesTimerInterval = s_releaseUnusedTexturesTimerIntervalOnLimitExceeded;
        m_releaseTimerImmediate = true;
    }
}

void BitmapTexturePool::exitLimitExceededModeIfNeeded()
{
    assertIsHeld(m_lock);
    if (!m_onLimitExceededMode)
        return;

    // If we're in limit exceeded mode and the pool size has become smaller than the limit,
    // exit the limit exceeded mode and set the default values for interval and tolerance again.
    if (m_poolSizeInBytes <= s_poolSizeLimitInBytes) {
        m_onLimitExceededMode = false;
        m_releaseUnusedSecondsTolerance = defaultReleaseUnusedSecondsTolerance();
        m_releaseUnusedTexturesTimerInterval = s_releaseUnusedTexturesTimerInterval;
    }
}

} // namespace WebCore
