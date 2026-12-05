/*
 * Copyright (C) 2021-2023 Apple Inc. All rights reserved.
 * Copyright (C) 2019 Google Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "GraphicsContextGLEGL.h"
#if PLATFORM(HAIKU)
#include <OS.h>
#include <wtf/MainThread.h>
#endif

#if ENABLE(WEBGL) && (USE(GRAPHICS_LAYER_WC) || USE(COORDINATED_GRAPHICS))

#include "ANGLEHeaders.h"
#include "ANGLEUtilities.h"
#include "GLContext.h"
#include "Logging.h"
#include "PixelBuffer.h"
#include "PlatformDisplay.h"
#include <wtf/StdLibExtras.h>
#include <wtf/TZoneMallocInlines.h>

#if USE(SUMMIT)
#include "GraphicsContextGLThreadedSummit.h"
#endif

#if ENABLE(MEDIA_STREAM) || ENABLE(WEB_CODECS)
#include "VideoFrame.h"
#if USE(SUMMIT)
#include "NativeImage.h"
#endif
#if USE(GSTREAMER)
#include "PixelBufferConversion.h"
#include "TypedArrayPixelBuffer.h"
#include "VideoFrameContentHint.h"
#include "VideoFrameGStreamer.h"
#endif
#endif

#if USE(COORDINATED_GRAPHICS)
#include "GraphicsContextGLCoordinated.h"
#else
#include "PlatformLayerDisplayDelegate.h"
#include "TextureMapperGCGLPlatformLayer.h"
#endif

#if OS(ANDROID)
#include "GraphicsContextGLAndroid.h"
#endif

#if USE(GBM)
#include "GraphicsContextGLGBM.h"
#include "GraphicsLayerContentsDisplayDelegateCoordinated.h"
#endif

#if PLATFORM(GTK) || PLATFORM(WPE) || USE(SUMMIT)
#include "GLFence.h"
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(GraphicsContextGLEGL);

bool GraphicsContextGLANGLE::makeContextCurrent()
{
#if USE(SUMMIT)
    if (m_nativeSharingContextHaiku && m_nativeSharingContextHaiku->resourceState().isLost()) {
        if (!m_destroyingContextHaiku && !isContextLost())
            forceContextLost();
        return false;
    }
#endif
    auto* texmapContext = static_cast<GraphicsContextGLEGL*>(this);
    if (texmapContext->isCurrent())
        return true;

    if (EGL_MakeCurrent(m_displayObj, m_surfaceObj, m_surfaceObj, m_contextObj)) {
        texmapContext->didMakeContextCurrent();
        return true;
    }

    return false;
}

void GraphicsContextGLANGLE::checkGPUStatus()
{
#if USE(SUMMIT)
    // Called on every draw and clear: the extension lookup (a string search)
    // and the reset status (a call through ANGLE into the driver) took 7-8 %
    // of the main thread in WebGL Aquarium (#140). The robustness extension is
    // resolved once and the reset status asked at most every 8 ms; a lost
    // shared native context is still noticed on every call. Reading the
    // clock on every call was itself 2.3 % of the Aquarium's main thread with
    // 30,000 fish (a draw every 5 us), so it is read every 32nd call.
    GCGLenum resetStatus = GL_NO_ERROR;
    MonotonicTime now;
    if (!m_statusChecksBeforeClockHaiku) {
        m_statusChecksBeforeClockHaiku = 32;
        now = MonotonicTime::now();
    }
    --m_statusChecksBeforeClockHaiku;
    if (now && now - m_lastResetStatusCheckHaiku >= 8_ms && static_cast<GraphicsContextGLEGL*>(this)->isCurrent()) {
        m_lastResetStatusCheckHaiku = now;
        if (!m_robustnessHaiku)
            m_robustnessHaiku = isExtensionEnabledImpl("GL_KHR_robustness"_s) ? 1 : isExtensionEnabledImpl("GL_EXT_robustness"_s) ? 2 : 3;
        if (m_robustnessHaiku == 1)
            resetStatus = GL_GetGraphicsResetStatusKHR();
        else if (m_robustnessHaiku == 2)
            resetStatus = GL_GetGraphicsResetStatusEXT();
    }
    if (!isContextLost() && ((m_nativeSharingContextHaiku && m_nativeSharingContextHaiku->resourceState().isLost())
        || resetStatus != GL_NO_ERROR)) {
        if (m_nativeSharingContextHaiku)
            m_nativeSharingContextHaiku->resourceState().markLost();
        forceContextLost();
        return;
    }
#endif
    if (m_failNextStatusCheck) {
        m_failNextStatusCheck = false;
        forceContextLost();
    }
}

void GraphicsContextGLANGLE::platformReleaseThreadResources()
{
}

#if !USE(COORDINATED_GRAPHICS)
RefPtr<PixelBuffer> GraphicsContextGLEGL::readCompositedResults()
{
    if (!m_isCompositorTextureInitialized)
        return nullptr;
    if (!makeContextCurrent())
        return nullptr;
    if (getInternalFramebufferSize().isEmpty())
        return nullptr;
    // swapCompositorTexture() leaves m_fbo attached to the texture that will be rendered into
    // next, so the presented frame lives in m_compositorTexture and needs a framebuffer of its own.
    ScopedScratchReadFramebufferBinding fboBinding(m_isForWebGL2, m_state.boundReadFBO, m_compositorTexture);
    return readPixelsForPaintResults();
}
#endif

RefPtr<GraphicsContextGL> createWebProcessGraphicsContextGL(const GraphicsContextGLAttributes& attributes)
{
#if USE(SUMMIT) && OS(ANDROID) && USE(COORDINATED_GRAPHICS) && !ENABLE(WEBXR)
    // The page's WebGL runs on the WebGL thread (#405): the main thread only
    // records the calls. Workers' contexts stay on their threads.
    if (isMainThread() && GraphicsContextGLThreadedSummit::isEnabled()) {
        // The compositor's sharing context is made on the main thread.
        PlatformDisplay::sharedDisplay().sharingGLContext();
        return GraphicsContextGLThreadedSummit::create(attributes, [](const GraphicsContextGLAttributes& attributes) -> RefPtr<GraphicsContextGL> {
            return GraphicsContextGLCoordinated::create(GraphicsContextGLAttributes { attributes });
        });
    }
#endif
#if OS(ANDROID) && ENABLE(WEBXR)
    const auto& eglExtensions = PlatformDisplay::sharedDisplay().eglExtensions();
    if (eglExtensions.ANDROID_get_native_client_buffer && eglExtensions.ANDROID_image_native_buffer) {
        if (auto context = GraphicsContextGLAndroid::create(GraphicsContextGLAttributes { attributes }))
            return context;
        LOG_ERROR("Failed to create an Android graphics context, the fallback is not expected to work for WebXR content");
    } else {
        LOG_ERROR("Cannot create an Android graphics context: extension EGL_ANDROID_get_native_client_buffer %s, ANDROID_image_native_buffer %s; textures fallback not expected to work",
            eglExtensions.ANDROID_get_native_client_buffer ? "found" : "missing", eglExtensions.ANDROID_image_native_buffer ? "found" : "missing");
    }
#elif USE(GBM)
    if (GraphicsContextGLGBM::checkRequirements()) {
        RefPtr delegate = GraphicsLayerContentsDisplayDelegateCoordinated::create();
        if (auto context = GraphicsContextGLGBM::create(GraphicsContextGLAttributes { attributes }, WTF::move(delegate)))
            return context;
        LOG_ERROR("Failed to create a graphics context for WebGL using GBM, falling back to textures");
    }
#endif
#if USE(COORDINATED_GRAPHICS)
    return GraphicsContextGLCoordinated::create(GraphicsContextGLAttributes { attributes });
#else
    return GraphicsContextGLEGL::create(GraphicsContextGLAttributes { attributes });
#endif
}

#if !USE(COORDINATED_GRAPHICS)
RefPtr<GraphicsContextGLEGL> GraphicsContextGLEGL::create(GraphicsContextGLAttributes&& attributes)
{
    Ref context = adoptRef(*new GraphicsContextGLEGL(WTF::move(attributes)));
    if (!context->initialize())
        return nullptr;
    return context;
}
#endif

GraphicsContextGLEGL::GraphicsContextGLEGL(GraphicsContextGLAttributes&& attributes)
    : GraphicsContextGLANGLE(WTF::move(attributes))
{
}

GraphicsContextGLEGL::~GraphicsContextGLEGL()
{
#if USE(SUMMIT)
    // The GL objects of a context that cannot be made current (lost with
    // its share group) are left, but its EGL objects are still destroyed.
    m_destroyingContextHaiku = true;
    if (makeContextCurrent()) {
#else
    // A context that cannot be made current is not destroyed.
    if (makeContextCurrent()) {
#endif
#if !USE(COORDINATED_GRAPHICS)
        if (m_compositorTexture)
            GL_DeleteTextures(1, &m_compositorTexture);
#endif

        GL_Disable(DEBUG_OUTPUT);

        if (m_texture)
            GL_DeleteTextures(1, &m_texture);

        GL_DeleteFramebuffers(1, &m_fbo);
#if USE(SUMMIT)
    }
    {
#endif

        if (m_contextObj) {
            for (auto* image : m_eglImages.values()) {
                bool result = EGL_DestroyImageKHR(m_displayObj, image);
                ASSERT_UNUSED(result, !!result);
            }
            for (auto* sync : m_eglSyncs.values()) {
                bool result = EGL_DestroySync(m_displayObj, sync);
                ASSERT_UNUSED(result, !!result);
            }
#if PLATFORM(WIN)
            EGL_MakeCurrent(m_displayObj, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
#endif
            EGL_DestroyContext(m_displayObj, m_contextObj);
        }

#if !PLATFORM(WIN)
        if (m_angleSharingContextObj)
            EGL_DestroyContext(m_displayObj, m_angleSharingContextObj);

        // Ideally this should go before the m_contextObj destruction, but there are platforms where it breaks
        // the destruction m_contextObj. Putting it here works for all the platforms that I've tested.
        EGL_MakeCurrent(m_displayObj, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
#endif

        if (m_surfaceObj)
            EGL_DestroySurface(m_displayObj, m_surfaceObj);
    }

    m_texture = 0;
    m_fbo = 0;
    m_eglImages.clear();
    m_eglSyncs.clear();
    m_contextObj = nullptr;
    m_angleSharingContextObj = nullptr;
    m_surfaceObj = nullptr;
    // The display belongs to the PlatformDisplay.
    m_displayObj = nullptr;
}

RefPtr<GraphicsLayerContentsDisplayDelegate> GraphicsContextGLEGL::layerContentsDisplayDelegate()
{
    return m_layerContentsDisplayDelegate;
}

#if ENABLE(VIDEO)
bool GraphicsContextGLEGL::copyTextureFromVideoFrame(VideoFrame&, PlatformGLObject, GCGLenum, GCGLint, GCGLenum, GCGLenum, bool, bool)
{
    // FIXME: Implement copy-free (or at least, software copy-free) texture transfer.
    recordVideoUploadForTesting(VideoUploadOutcome::Unsupported, 0);
    return false;
}
#endif

#if ENABLE(MEDIA_STREAM) || ENABLE(WEB_CODECS)
RefPtr<VideoFrame> GraphicsContextGLEGL::surfaceBufferToVideoFrame(SurfaceBuffer buffer)
{
#if USE(GSTREAMER)
    RefPtr pixelBuffer = buffer == SurfaceBuffer::DrawingBuffer ? readRenderingResultsForPainting() : readCompositedResults();
    if (!pixelBuffer)
        return nullptr;
    // GStreamer video frames have straight alpha, so the contents of a premultiplied context are
    // unpremultiplied. The contents of a context without alpha are RGBX8, which has no alpha to undo.
    auto format = pixelBuffer->format();
    if (format.alphaFormat == AlphaPremultiplication::Premultiplied && format.pixelFormat == PixelFormat::RGBA8) {
        PixelBufferFormat unpremultipliedFormat { AlphaPremultiplication::Unpremultiplied, format.pixelFormat, format.colorSpace };
        RefPtr unpremultipliedPixelBuffer = ByteArrayPixelBuffer::tryCreate(unpremultipliedFormat, pixelBuffer->size());
        if (!unpremultipliedPixelBuffer)
            return nullptr;
        unsigned bytesPerRow = static_cast<unsigned>(pixelBuffer->size().width()) * PixelBuffer::bytesPerPixel(format.pixelFormat);
        ConstPixelBufferConversionView source {
            .format = format,
            .bytesPerRow = bytesPerRow,
            .rows = pixelBuffer->bytes(),
        };
        PixelBufferConversionView destination {
            .format = unpremultipliedFormat,
            .bytesPerRow = bytesPerRow,
            .rows = unpremultipliedPixelBuffer->bytes(),
        };
        convertImagePixels(source, destination, pixelBuffer->size());
        pixelBuffer = WTF::move(unpremultipliedPixelBuffer);
    }
    VideoFrameGStreamer::CreateOptions options;
    options.rotation = VideoFrameGStreamer::Rotation::UpsideDown;
    options.isMirrored = true;
    return VideoFrameGStreamer::createFromPixelBuffer(pixelBuffer.releaseNonNull(), { }, 30, options);
#elif USE(SUMMIT)
    // Canvas capture needs the presented WebGL buffer, including when the
    // drawing buffer is discarded after presentation. copyNativeImage reads
    // that buffer and flips GL's bottom-up rows. The native-image conversion
    // also handles opaque RGBX and unpremultiplies alpha for VideoFrameHaiku.
    if (RefPtr image = copyNativeImage(buffer))
        return VideoFrame::fromNativeImage(*image);
    return nullptr;
#else
    UNUSED_PARAM(buffer);
    return nullptr;
#endif
}
#endif

bool GraphicsContextGLEGL::platformInitializeContext()
{
    auto& sharedDisplay = PlatformDisplay::sharedDisplay();
    m_displayObj = sharedDisplay.angleEGLDisplay();
    if (m_displayObj == EGL_NO_DISPLAY)
        return false;

    const char* displayExtensions = EGL_QueryString(m_displayObj, EGL_EXTENSIONS);
    LOG(WebGL, "Extensions: %s", displayExtensions);

    bool isSurfacelessContextSupported = GLContext::isExtensionSupported(displayExtensions, "EGL_KHR_surfaceless_context");

    EGLint configAttributes[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
#if USE(COORDINATED_GRAPHICS)
        EGL_SURFACE_TYPE, !isSurfacelessContextSupported || sharedDisplay.type() == PlatformDisplay::Type::Surfaceless ? EGL_PBUFFER_BIT : EGL_WINDOW_BIT,
#endif
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0,
        EGL_STENCIL_SIZE, 0,
        EGL_NONE
    };
    EGLint numberConfigsReturned = 0;
    EGL_ChooseConfig(m_displayObj, configAttributes, &m_configObj, 1, &numberConfigsReturned);
    if (numberConfigsReturned != 1) {
        LOG(WebGL, "EGLConfig Initialization failed.");
#if USE(SUMMIT)
        WTFLogAlways("WebGL: no EGL config (EGL error 0x%x)", EGL_GetError());
#endif
        return false;
    }
    LOG(WebGL, "Got EGLConfig");

    if (!isSurfacelessContextSupported) {
        static const int pbufferAttributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        m_surfaceObj = EGL_CreatePbufferSurface(m_displayObj, m_configObj, pbufferAttributes);
        if (m_surfaceObj == EGL_NO_SURFACE) {
            LOG(WebGL, "Surfaceless context is not supported and we failed to create a pbuffer surface");
            return false;
        }
    }

    EGL_BindAPI(EGL_OPENGL_ES_API);
    if (EGL_GetError() != EGL_SUCCESS) {
        LOG(WebGL, "Unable to bind to OPENGL_ES_API");
        return false;
    }

    Vector<EGLint> eglContextAttributes;
    if (m_isForWebGL2) {
        eglContextAttributes.append(EGL_CONTEXT_CLIENT_VERSION);
        eglContextAttributes.append(3);
    } else {
        eglContextAttributes.append(EGL_CONTEXT_CLIENT_VERSION);
        eglContextAttributes.append(2);
        // ANGLE will upgrade the context to ES3 automatically unless this is specified.
        eglContextAttributes.append(EGL_CONTEXT_OPENGL_BACKWARDS_COMPATIBLE_ANGLE);
        eglContextAttributes.append(EGL_FALSE);
    }
    eglContextAttributes.append(EGL_CONTEXT_WEBGL_COMPATIBILITY_ANGLE);
    eglContextAttributes.append(EGL_TRUE);
    // WebGL requires that all resources are cleared at creation.
#if USE(SUMMIT)
    if (GLContext::isExtensionSupported(displayExtensions, "EGL_EXT_create_context_robustness")) {
        eglContextAttributes.append(EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT);
        eglContextAttributes.append(EGL_LOSE_CONTEXT_ON_RESET_EXT);
        eglContextAttributes.append(EGL_CONTEXT_OPENGL_ROBUST_ACCESS_EXT);
        eglContextAttributes.append(EGL_TRUE);
    }
#endif
    eglContextAttributes.append(EGL_ROBUST_RESOURCE_INITIALIZATION_ANGLE);
    eglContextAttributes.append(EGL_TRUE);
    // WebGL doesn't allow client arrays.
    eglContextAttributes.append(EGL_CONTEXT_CLIENT_ARRAYS_ENABLED_ANGLE);
    eglContextAttributes.append(EGL_FALSE);
    // WebGL doesn't allow implicit creation of objects on bind.
    eglContextAttributes.append(EGL_CONTEXT_BIND_GENERATES_RESOURCE_CHROMIUM);
    eglContextAttributes.append(EGL_FALSE);
#if USE(COORDINATED_GRAPHICS) || USE(SUMMIT)
    eglContextAttributes.append(EGL_CONTEXT_VIRTUALIZATION_GROUP_ANGLE);
#if USE(SUMMIT)
    // ANGLE reuses a group's native context even if a different share context
    // is requested. Give a replacement native root a new group while old
    // WebGL contexts are still alive, and keep every worker thread separate.
    static std::atomic<EGLint> nextVirtualizationGroup { 0 };
    thread_local EGLint virtualizationGroup = ++nextVirtualizationGroup;
    thread_local std::weak_ptr<GLContext> virtualizationRoot;
    if (isMainThread() || isWebGLThreadSummit()) {
        m_nativeSharingContextHaiku = sharedDisplay.sharingGLContext();
        if (virtualizationRoot.lock() != m_nativeSharingContextHaiku) {
            virtualizationRoot = m_nativeSharingContextHaiku;
            virtualizationGroup = ++nextVirtualizationGroup;
        }
    }
    eglContextAttributes.append(virtualizationGroup);
#else
    eglContextAttributes.append(0);
#endif
#endif

    if (WTF::contains(unsafeSpan(displayExtensions), "EGL_ANGLE_power_preference"_span)) {
        eglContextAttributes.append(EGL_POWER_PREFERENCE_ANGLE);
        // EGL_LOW_POWER_ANGLE is the default. Change to
        // EGL_HIGH_POWER_ANGLE if desired.
        eglContextAttributes.append(EGL_LOW_POWER_ANGLE);
    }
    eglContextAttributes.append(EGL_NONE);

#if USE(SUMMIT)
    if (!isMainThread() && !isWebGLThreadSummit()) {
        // Worker OffscreenCanvas publishes CPU snapshots/ImageBitmaps. It has
        // no reason to make the main-thread compositor's sharing context
        // current here; doing that races the compositor's native context.
        m_contextObj = EGL_CreateContext(m_displayObj, m_configObj, EGL_NO_CONTEXT, eglContextAttributes.span().data());
    } else
#endif
#if PLATFORM(WIN)
    m_contextObj = EGL_CreateContext(m_displayObj, m_configObj, sharedDisplay.angleSharingGLContext(sharedDisplay.sharingGLContext()), eglContextAttributes.span().data());
#else
    {
#if USE(SUMMIT)
    auto nativeSharingContext = m_nativeSharingContextHaiku;
#else
    auto nativeSharingContext = sharedDisplay.sharingGLContext();
#endif
    m_angleSharingContextObj = sharedDisplay.angleSharingGLContext(nativeSharingContext);
    if (m_angleSharingContextObj == EGL_NO_CONTEXT) {
        LOG(WebGL, "ANGLE sharing EGLContext Initialization failed.");
#if USE(SUMMIT)
        WTFLogAlways("WebGL: no ANGLE context sharing the compositor's (EGL error 0x%x)", EGL_GetError());
#endif
        return false;
    }

    m_contextObj = EGL_CreateContext(m_displayObj, m_configObj, m_angleSharingContextObj, eglContextAttributes.span().data());
    }
#endif
    if (m_contextObj == EGL_NO_CONTEXT) {
        LOG(WebGL, "EGLContext Initialization failed.");
#if USE(SUMMIT)
        WTFLogAlways("WebGL: ANGLE made no context (EGL error 0x%x)", EGL_GetError());
#endif
        return false;
    }
    if (!makeContextCurrent()) {
        LOG(WebGL, "ANGLE makeContextCurrent failed.");
#if USE(SUMMIT)
        WTFLogAlways("WebGL: the ANGLE context could not be made current (EGL error 0x%x)", EGL_GetError());
#endif
        return false;
    }
    LOG(WebGL, "Got EGLContext");
    return true;
}

#if !USE(COORDINATED_GRAPHICS)
bool GraphicsContextGLEGL::platformInitialize()
{
    lazyInitialize(m_texmapLayer, makeUnique<TextureMapperGCGLPlatformLayer>(*this));
    m_layerContentsDisplayDelegate = PlatformLayerDisplayDelegate::create(m_texmapLayer.get());

    GL_GenTextures(1, &m_compositorTexture);
    GL_BindTexture(GL_TEXTURE_2D, m_compositorTexture);
    GL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    GL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    GL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    GL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GL_BindTexture(GL_TEXTURE_2D, 0);

    return true;
}
#endif

void GraphicsContextGLEGL::attachDrawingBufferTexture()
{
    ScopedRestoreReadFramebufferBinding fboBinding(m_isForWebGL2, m_state.boundReadFBO, m_fbo);
    GL_FramebufferTexture2D(fboBinding.framebufferTarget(), GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);

    GL_Flush();
}

#if !USE(COORDINATED_GRAPHICS)
bool GraphicsContextGLEGL::reshapeDrawingBuffer()
{
    auto attrs = contextAttributes();
    const auto size = getInternalFramebufferSize();
    const int width = size.width();
    const int height = size.height();
    GLuint colorFormat = attrs.alpha ? GL_RGBA : GL_RGB;
    GLuint internalColorFormat = colorFormat;
    ScopedRestoreTextureBinding restoreBinding(GL_TEXTURE_BINDING_2D, GL_TEXTURE_2D);
    ScopedBufferBinding scopedPixelUnpackBufferReset(GL_PIXEL_UNPACK_BUFFER, 0, m_isForWebGL2);

    GL_BindTexture(GL_TEXTURE_2D, m_compositorTexture);
    GL_TexImage2D(GL_TEXTURE_2D, 0, internalColorFormat, width, height, 0, colorFormat, GL_UNSIGNED_BYTE, 0);
    GL_BindTexture(GL_TEXTURE_2D, m_texture);
    GL_TexImage2D(GL_TEXTURE_2D, 0, internalColorFormat, width, height, 0, colorFormat, GL_UNSIGNED_BYTE, 0);

    m_isCompositorTextureInitialized = false;

    return true;
}

void GraphicsContextGLEGL::prepareForDisplay()
{
    if (!makeContextCurrent())
        return;

    prepareTexture();
    std::swap(m_texture, m_compositorTexture);
    m_isCompositorTextureInitialized = true;
    attachDrawingBufferTexture();
}
#endif

GLContextWrapper::Type GraphicsContextGLEGL::type() const
{
    return GLContextWrapper::Type::Angle;
}

bool GraphicsContextGLEGL::makeCurrentImpl()
{
#if USE(SUMMIT)
    if (m_nativeSharingContextHaiku && m_nativeSharingContextHaiku->resourceState().isLost())
        return false;
#endif
    return !!EGL_MakeCurrent(m_displayObj, m_surfaceObj, m_surfaceObj, m_contextObj);
}

bool GraphicsContextGLEGL::unmakeCurrentImpl()
{
    return !!EGL_MakeCurrent(m_displayObj, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

unsigned GraphicsContextGLEGL::glVersion() const
{
    if (!m_version) {
        auto* versionString = byteCast<char>(GL_GetString(GL_VERSION));
        m_version = GLContext::versionFromString(versionString);
    }
    return m_version;
}

#if ENABLE(WEBXR)
GCGLExternalSync GraphicsContextGLEGL::createExternalSync(ExternalSyncSource&&)
{
    const auto& display = PlatformDisplay::sharedDisplay();
    if (!display.eglCheckVersion(1, 5) || !display.eglExtensions().ANDROID_native_fence_sync)
        return { };

    auto eglSync = EGL_CreateSync(m_displayObj, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
    if (!eglSync) {
        addError(GCGLErrorCode::InvalidOperation);
        return { };
    }

    GL_Flush();
    auto newName = ++m_nextExternalSyncName;
    m_eglSyncs.add(newName, eglSync);
    return newName;
}

#if USE(OPENXR)
UnixFileDescriptor GraphicsContextGLEGL::exportExternalSync(GCGLExternalSync sync)
{
    if (!sync)
        return { };

    auto eglSync = m_eglSyncs.get(sync);
    if (!eglSync) {
        addError(GCGLErrorCode::InvalidOperation);
        return { };
    }

    return UnixFileDescriptor { EGL_DupNativeFenceFDANDROID(m_displayObj, eglSync), UnixFileDescriptor::Adopt };
}
#endif

bool GraphicsContextGLEGL::addFoveation(IntSize, IntSize, IntSize, std::span<const GCGLfloat>, std::span<const GCGLfloat>, std::span<const GCGLfloat>)
{
    return false;
}

void GraphicsContextGLEGL::enableFoveation(GCGLuint)
{
}

void GraphicsContextGLEGL::disableFoveation()
{
}

bool GraphicsContextGLEGL::enableRequiredWebXRExtensions()
{
    if (!makeContextCurrent())
        return false;

    return enableExtensionsImpl({
        "GL_ANGLE_framebuffer_multisample"_s,
        "GL_ANGLE_framebuffer_blit"_s,
        "GL_EXT_discard_framebuffer"_s,
        "GL_OES_EGL_image"_s,
        "GL_OES_rgb8_rgba8"_s
    });
}
#endif

} // namespace WebCore

#endif // ENABLE(WEBGL) && (USE(GRAPHICS_LAYER_WC) || USE(COORDINATED_GRAPHICS))
