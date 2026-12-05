/*
 * Copyright (C) 2025 Igalia S.L.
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
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 * PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WPEBufferAndroid.h"

#if OS(ANDROID)
#include <android/hardware_buffer.h>
#include <drm/drm_fourcc.h>
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <wtf/glib/GUniquePtr.h>
#include <wtf/glib/WTFGType.h>
#include <wtf/unix/UnixFileDescriptor.h>

/**
 * WPEBufferAndroid:
 *
 * A #WPEBuffer backed by an AHardwareBuffer.
 *
 * #WPEBufferAndroid is a #WPEBuffer that wraps an Android `AHardwareBuffer`.
 * It is only available on Android builds of the WPE platform library.
 */
struct _WPEBufferAndroidPrivate {
    AHardwareBuffer* ahb;
    EGLImage eglImage { EGL_NO_IMAGE };
};
WEBKIT_DEFINE_FINAL_TYPE(WPEBufferAndroid, wpe_buffer_android, WPE_TYPE_BUFFER, WPEBuffer)

static std::function<EGLImage(EGLDisplay, EGLClientBuffer)> s_createImage = nullptr;
static PFNEGLDESTROYIMAGEKHRPROC s_eglDestroyImage = nullptr;
static PFNEGLCREATEIMAGEKHRPROC s_eglCreateImageKHR = nullptr;
static PFNEGLCREATEIMAGEPROC s_eglCreateImage = nullptr;

static EGLImage createImageEGL15(EGLDisplay display, EGLClientBuffer clientBuffer)
{
    static constexpr std::array<EGLAttrib, 3> attributes = { EGL_IMAGE_PRESERVED, EGL_TRUE, EGL_NONE };
    return s_eglCreateImage(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuffer, attributes.data());
}

static EGLImage createImageKHRImageBase(EGLDisplay display, EGLClientBuffer clientBuffer)
{
    static constexpr std::array<EGLint, 3> attributes = { EGL_IMAGE_PRESERVED, EGL_TRUE, EGL_NONE };
    return s_eglCreateImageKHR(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuffer, attributes.data());
}

static void wpeBufferAndroidDisposeEGLImageIfNeeded(WPEBufferAndroid* androidBuffer)
{
    auto* priv = androidBuffer->priv;
    if (priv->eglImage == EGL_NO_IMAGE)
        return;

    RELEASE_ASSERT(s_eglDestroyImage);

    auto* eglImage = std::exchange(priv->eglImage, EGL_NO_IMAGE);
    auto* display = wpe_buffer_get_display(WPE_BUFFER(androidBuffer));
    if (!display)
        return;

    if (auto* eglDisplay = wpe_display_get_egl_display(display, nullptr))
        s_eglDestroyImage(eglDisplay, eglImage);
}

static void wpeBufferAndroidDispose(GObject* object)
{
    auto* androidBuffer = WPE_BUFFER_ANDROID(object);

    wpeBufferAndroidDisposeEGLImageIfNeeded(androidBuffer);
    g_clear_pointer(&androidBuffer->priv->ahb, AHardwareBuffer_release);

    G_OBJECT_CLASS(wpe_buffer_android_parent_class)->dispose(object);
}

static gpointer wpeBufferAndroidImportToEGLImage(WPEBuffer* buffer, GError** error)
{
    auto* priv = WPE_BUFFER_ANDROID(buffer)->priv;
    auto* display = wpe_buffer_get_display(buffer);
    if (!display) {
        priv->eglImage = EGL_NO_IMAGE;
        g_set_error_literal(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "The WPE display of the buffer has already been closed");
        return nullptr;
    }

    if (priv->eglImage)
        return priv->eglImage;

    GUniqueOutPtr<GError> eglError;
    auto* eglDisplay = wpe_display_get_egl_display(display, &eglError.outPtr());
    if (eglDisplay == EGL_NO_DISPLAY) {
        g_set_error(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "Failed to get EGLDisplay when importing buffer to EGL image: %s", eglError->message);
        return nullptr;
    }

    if (!s_createImage) {
        if (epoxy_egl_version(eglDisplay) >= 15) {
            s_eglCreateImage = reinterpret_cast<PFNEGLCREATEIMAGEPROC>(epoxy_eglGetProcAddress("eglCreateImage"));
            s_eglDestroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEPROC>(epoxy_eglGetProcAddress("eglDestroyImage"));
            if (s_eglCreateImage && s_eglDestroyImage)
                s_createImage = createImageEGL15;
        }
        if (!s_createImage && epoxy_has_egl_extension(eglDisplay, "EGL_KHR_image_base")) {
            s_eglCreateImageKHR = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(epoxy_eglGetProcAddress("eglCreateImageKHR"));
            s_eglDestroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(epoxy_eglGetProcAddress("eglDestroyImageKHR"));
            if (s_eglCreateImageKHR && s_eglDestroyImage)
                s_createImage = createImageKHRImageBase;
        }
        if (!s_createImage) {
            g_set_error_literal(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "No EGLImage support, EGL 1.5 or EGL_KHR_image needed");
            return nullptr;
        }
    }
    RELEASE_ASSERT(s_createImage);
    RELEASE_ASSERT(s_eglDestroyImage);

    EGLClientBuffer clientBuffer = eglGetNativeClientBufferANDROID(priv->ahb);
    if (!clientBuffer) [[unlikely]] {
        g_set_error(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "Failed to import buffer to EGL image: eglGetNativeClientBufferANDROID failed with error %#04x", eglGetError());
        return EGL_NO_IMAGE;
    }

    priv->eglImage = s_createImage(eglDisplay, clientBuffer);
    if (priv->eglImage == EGL_NO_IMAGE)
        g_set_error(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "Failed to import buffer to EGL image: eglCreateImageKHR failed with error %#04x", eglGetError());
    return priv->eglImage;
}

#if USE(SUMMIT)
// The buffer's pixels (RGBA, top row first), for snapshots such as WebDriver's
// screenshots: read back through GL on a context of its own, made when first
// needed. Not by locking the AHardwareBuffer, which needs CPU usage when it is
// allocated and could cost the GPU's compressed layouts on every frame.
static GBytes* wpeBufferAndroidLockToPixels(WPEBuffer* buffer, GError** error)
{
    // Without the EGL import (the emulator's EGL): the buffer locked for the
    // CPU, which drivers may refuse for a buffer not allocated for it.
    auto* ahb = WPE_BUFFER_ANDROID(buffer)->priv->ahb;
    AHardwareBuffer_Desc description;
    AHardwareBuffer_describe(ahb, &description);
    if (description.format != AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM && description.format != AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM) {
        g_set_error_literal(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "The buffer's format cannot be read");
        return nullptr;
    }
    void* address = nullptr;
    if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_RARELY, -1, nullptr, &address) || !address) {
        g_set_error_literal(error, WPE_BUFFER_ERROR, WPE_BUFFER_ERROR_IMPORT_FAILED, "The buffer cannot be read by the CPU");
        return nullptr;
    }
    gsize rowBytes = static_cast<gsize>(description.width) * 4;
    auto* data = static_cast<uint8_t*>(g_malloc(rowBytes * description.height));
    for (uint32_t row = 0; row < description.height; ++row)
        memcpy(data + row * rowBytes, static_cast<const uint8_t*>(address) + static_cast<gsize>(row) * description.stride * 4, rowBytes);
    AHardwareBuffer_unlock(ahb, nullptr);
    return g_bytes_new_take(data, rowBytes * description.height);
}

static GBytes* wpeBufferAndroidImportToPixels(WPEBuffer* buffer, GError** error)
{
    EGLDisplay eglDisplay = wpe_display_get_egl_display(wpe_buffer_get_display(buffer), nullptr);
    if (eglDisplay == EGL_NO_DISPLAY || !epoxy_has_egl_extension(eglDisplay, "EGL_ANDROID_get_native_client_buffer"))
        return wpeBufferAndroidLockToPixels(buffer, error);
    static EGLContext context = EGL_NO_CONTEXT;
    if (context == EGL_NO_CONTEXT) {
        static constexpr EGLint configAttributes[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
        static constexpr EGLint contextAttributes[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        EGLConfig config;
        EGLint count = 0;
        if (!eglChooseConfig(eglDisplay, configAttributes, &config, 1, &count) || !count
            || (context = eglCreateContext(eglDisplay, config, EGL_NO_CONTEXT, contextAttributes)) == EGL_NO_CONTEXT)
            return wpeBufferAndroidLockToPixels(buffer, error);
    }
    EGLDisplay previousDisplay = eglGetCurrentDisplay();
    EGLContext previousContext = eglGetCurrentContext();
    EGLSurface previousDraw = eglGetCurrentSurface(EGL_DRAW);
    EGLSurface previousRead = eglGetCurrentSurface(EGL_READ);
    auto restore = [&] {
        if (previousContext != EGL_NO_CONTEXT)
            eglMakeCurrent(previousDisplay, previousDraw, previousRead, previousContext);
        else
            eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    };
    // Current first: libepoxy finds EGL's extension functions through the
    // current display (the import's eglGetNativeClientBufferANDROID).
    if (!eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
        restore();
        return wpeBufferAndroidLockToPixels(buffer, error);
    }
    auto image = static_cast<EGLImage>(wpe_buffer_import_to_egl_image(buffer, nullptr));
    if (!image) {
        restore();
        return wpeBufferAndroidLockToPixels(buffer, error);
    }
    int width = wpe_buffer_get_width(buffer);
    int height = wpe_buffer_get_height(buffer);
    GLuint texture = 0;
    GLuint framebuffer = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, image);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    GBytes* pixels = nullptr;
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        gsize size = static_cast<gsize>(width) * height * 4;
        auto* data = static_cast<uint8_t*>(g_malloc(size));
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, data);
        pixels = g_bytes_new_take(data, size);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);
    restore();
    return pixels ? pixels : wpeBufferAndroidLockToPixels(buffer, error);
}
#endif

static void wpe_buffer_android_class_init(WPEBufferAndroidClass* bufferAndroidClass)
{
    GObjectClass* objectClass = G_OBJECT_CLASS(bufferAndroidClass);
    objectClass->dispose = wpeBufferAndroidDispose;

    // FIXME(297316): Implement import_to_pixels vfunc.
    WPEBufferClass* bufferClass = WPE_BUFFER_CLASS(bufferAndroidClass);
    bufferClass->import_to_egl_image = wpeBufferAndroidImportToEGLImage;
#if USE(SUMMIT)
    bufferClass->import_to_pixels = wpeBufferAndroidImportToPixels;
#endif
}

/**
 * wpe_buffer_android_new: (constructor)
 * @display: a #WPEDisplay
 * @ahb: an #AHardwareBuffer
 *
 * Create a new #WPEBufferAndroid for the given buffer.
 *
 * The reference count of the @ahb will be incremented using
 * `AHardwareBuffer_acquire()`.
 *
 * Returns: (transfer full): a #WPEBufferAndroid
 */
WPEBufferAndroid* wpe_buffer_android_new(WPEDisplay* display, AHardwareBuffer* ahb)
{
    g_return_val_if_fail(WPE_IS_DISPLAY(display), nullptr);
    g_return_val_if_fail(ahb != nullptr, nullptr);

    AHardwareBuffer_acquire(ahb);

    AHardwareBuffer_Desc description;
    AHardwareBuffer_describe(ahb, &description);

    auto* buffer = WPE_BUFFER_ANDROID(g_object_new(WPE_TYPE_BUFFER_ANDROID,
        "display", display,
        "width", description.width,
        "height", description.height,
        nullptr));

    buffer->priv->ahb = ahb;

    return buffer;
}

/**
 * wpe_buffer_android_get_hardware_buffer:
 * @buffer: a #WPEBufferAndroid
 *
 * Get the underlying #AHardwareBuffer for @buffer.
 * Note that the returned #AHardwareBuffer might be destroyed along with
 * the @buffer; and `AHardwareBuffer_acquire()` may be called on the
 * returned value to ensure that the underlying #AHardwareBuffer stays
 * valid.
 *
 * Returns: (transfer none): a valid #AHardwareBuffer pointer.
 */
AHardwareBuffer* wpe_buffer_android_get_hardware_buffer(WPEBufferAndroid* buffer)
{
    g_return_val_if_fail(WPE_IS_BUFFER_ANDROID(buffer), nullptr);

    return buffer->priv->ahb;
}

/**
 * wpe_buffer_android_get_format:
 * @buffer: a #WPEBufferAndroid
 *
 * Get the pixel format of the @buffer as a DRM FourCC code.
 *
 * Returns: a DRM FourCC code.
 */
guint32 wpe_buffer_android_get_format(WPEBufferAndroid* buffer)
{
    g_return_val_if_fail(WPE_IS_BUFFER_ANDROID(buffer), 0);

    AHardwareBuffer_Desc description;
    AHardwareBuffer_describe(buffer->priv->ahb, &description);

    switch (description.format) {
    case AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM:
        return DRM_FORMAT_RGBA8888;
    case AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM:
        return DRM_FORMAT_RGBX8888;
    case AHARDWAREBUFFER_FORMAT_R8G8B8_UNORM:
        return DRM_FORMAT_RGB888;
    case AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM:
        return DRM_FORMAT_RGB565;
    case AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM:
        return DRM_FORMAT_RGBA1010102;
    default:
        RELEASE_ASSERT_NOT_REACHED();
        return 0;
    }
}
#endif // OS(ANDROID)
