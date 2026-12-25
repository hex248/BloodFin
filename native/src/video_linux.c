#include "copied.h"
#include "desktop.h"
#include "protocols/idle-inhibit-unstable-v1.h"
#include "render.h"
#include "video.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <errno.h>
#include <mpv/render_gl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include <wayland-egl.h>

// from our patch to the toolkit.
uint64_t blood_linux_wayland_surface(uint64_t handle, struct wl_display **display, struct wl_surface **surface);
void     blood_linux_hide_cursor(uint64_t handle, bool hidden);

#define FRAME_WAIT_MS 100

// on wayland, a surface below the window's own. on x11 there is no such thing, so the window draws
// copies of the frames itself.
struct BfVideo {
    BfRenderer renderer;
    BfCopied  *copied; // NULL on wayland

    // wayland objects live on their own queue, so the render thread never runs the ui's listeners.
    struct wl_display       *display;
    struct wl_surface       *parent;
    struct wl_event_queue   *queue;
    struct wl_registry      *registry;
    struct wl_compositor    *compositor;
    struct wl_subcompositor *subcompositor;
    struct wl_surface       *surface;
    struct wl_subsurface    *subsurface;
    struct wl_egl_window    *window;
    struct wl_callback      *frame;
    struct zwp_idle_inhibit_manager_v1 *idle;
    struct zwp_idle_inhibitor_v1       *inhibitor; // ui thread only

    EGLDisplay egl;
    EGLContext context;
    EGLSurface target;
};

// wayland

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *iface, uint32_t version) {
    BfVideo *v = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        v->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(iface, wl_subcompositor_interface.name) == 0) {
        v->subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
    } else if (strcmp(iface, zwp_idle_inhibit_manager_v1_interface.name) == 0) {
        v->idle = wl_registry_bind(registry, name, &zwp_idle_inhibit_manager_v1_interface, 1);
    }
}
static void on_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data; (void)registry; (void)name;
}
static const struct wl_registry_listener registry_events = { on_global, on_global_remove };

static bool create_surface(BfVideo *v) {
    v->queue = wl_display_create_queue(v->display);
    struct wl_display *wrapped = v->queue ? wl_proxy_create_wrapper(v->display) : NULL;
    if (!wrapped) return false;
    wl_proxy_set_queue((struct wl_proxy *)wrapped, v->queue);
    v->registry = wl_display_get_registry(wrapped);
    wl_proxy_wrapper_destroy(wrapped);
    if (!v->registry) return false;
    wl_registry_add_listener(v->registry, &registry_events, v);
    if (wl_display_roundtrip_queue(v->display, v->queue) < 0 || !v->compositor || !v->subcompositor) return false;

    v->surface = wl_compositor_create_surface(v->compositor);
    if (!v->surface) return false;
    v->subsurface = wl_subcompositor_get_subsurface(v->subcompositor, v->surface, v->parent);
    if (!v->subsurface) return false;
    wl_subsurface_place_below(v->subsurface, v->parent);
    wl_subsurface_set_desync(v->subsurface);
    // all input belongs to the ui above.
    struct wl_region *none = wl_compositor_create_region(v->compositor);
    if (none) {
        wl_surface_set_input_region(v->surface, none);
        wl_region_destroy(none);
    }
    return true;
}

static void destroy_surface(BfVideo *v) {
    if (v->inhibitor) zwp_idle_inhibitor_v1_destroy(v->inhibitor);
    if (v->idle) zwp_idle_inhibit_manager_v1_destroy(v->idle);
    if (v->frame) wl_callback_destroy(v->frame);
    if (v->window) wl_egl_window_destroy(v->window);
    if (v->subsurface) wl_subsurface_destroy(v->subsurface);
    if (v->surface) wl_surface_destroy(v->surface);
    if (v->subcompositor) wl_subcompositor_destroy(v->subcompositor);
    if (v->compositor) wl_compositor_destroy(v->compositor);
    if (v->registry) wl_registry_destroy(v->registry);
    if (v->queue) wl_event_queue_destroy(v->queue);
    wl_display_flush(v->display);
}

static void on_frame(void *data, struct wl_callback *callback, uint32_t time) {
    (void)time;
    BfVideo *v = data;
    wl_callback_destroy(callback);
    v->frame = NULL;
}
static const struct wl_callback_listener frame_events = { on_frame };

// waits until the compositor wants another frame. a covered window never asks, so this gives up
// after a while rather than stalling mpv and shutdown.
static void wayland_wait(void *target) {
    BfVideo *v = target;
    int64_t deadline = bf_now_ms() + FRAME_WAIT_MS;
    while (v->frame) {
        while (wl_display_prepare_read_queue(v->display, v->queue) != 0) {
            if (wl_display_dispatch_queue_pending(v->display, v->queue) < 0) return;
        }
        if (!v->frame) {
            wl_display_cancel_read(v->display);
            return;
        }
        wl_display_flush(v->display);
        int64_t left = deadline - bf_now_ms();
        struct pollfd fd = { .fd = wl_display_get_fd(v->display), .events = POLLIN };
        int got = left > 0 ? poll(&fd, 1, (int)left) : 0;
        if (got <= 0) {
            wl_display_cancel_read(v->display);
            if (got < 0 && errno == EINTR) continue;
            wl_callback_destroy(v->frame);
            v->frame = NULL;
            return;
        }
        if (wl_display_read_events(v->display) < 0) return;
        if (wl_display_dispatch_queue_pending(v->display, v->queue) < 0) return;
    }
}

// rendering

static bool create_context(BfVideo *v) {
    v->egl = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, v->display, NULL);
    if (v->egl == EGL_NO_DISPLAY || !eglInitialize(v->egl, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) return false;
    static const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_NONE,
    };
    static const EGLint context_attrs[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE,
    };
    EGLConfig config;
    EGLint count = 0;
    if (!eglChooseConfig(v->egl, config_attrs, &config, 1, &count) || count < 1) return false;
    v->context = eglCreateContext(v->egl, config, EGL_NO_CONTEXT, context_attrs);
    if (v->context == EGL_NO_CONTEXT) return false;
    v->window = wl_egl_window_create(v->surface, 16, 16);
    if (!v->window) return false;
    v->target = eglCreatePlatformWindowSurface(v->egl, config, v->window, NULL);
    if (v->target == EGL_NO_SURFACE || !eglMakeCurrent(v->egl, v->target, v->target, v->context)) return false;
    // the frame callback paces us. a blocking swap would hang while the window is hidden.
    eglSwapInterval(v->egl, 0);
    return true;
}

static void destroy_context(BfVideo *v) {
    if (v->egl == EGL_NO_DISPLAY) return;
    eglMakeCurrent(v->egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (v->target != EGL_NO_SURFACE) eglDestroySurface(v->egl, v->target);
    if (v->context != EGL_NO_CONTEXT) eglDestroyContext(v->egl, v->context);
    eglReleaseThread();
}

static void *gl_address(void *ctx, const char *name) {
    (void)ctx;
    return (void *)eglGetProcAddress(name);
}

static bool wayland_open(void *target, mpv_handle *mpv, mpv_render_context **out) {
    BfVideo *v = target;
    if (!create_context(v)) return false;
    mpv_opengl_init_params gl = { .get_proc_address = gl_address };
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_OPENGL },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl },
        { MPV_RENDER_PARAM_WL_DISPLAY, v->display },
        { 0 },
    };
    return mpv_render_context_create(out, mpv, params) >= 0;
}

static void wayland_draw(void *target, mpv_render_context *render, uint32_t w_pt, uint32_t h_pt, double scale) {
    BfVideo *v = target;
    int w = (int)(w_pt * scale), h = (int)(h_pt * scale);
    wl_egl_window_resize(v->window, w, h, 0, 0);
    wl_surface_set_buffer_scale(v->surface, (int32_t)scale);
    struct wl_region *all = wl_compositor_create_region(v->compositor);
    if (all) {
        wl_region_add(all, 0, 0, (int32_t)w_pt, (int32_t)h_pt);
        wl_surface_set_opaque_region(v->surface, all);
        wl_region_destroy(all);
    }
    mpv_opengl_fbo fbo = { .fbo = 0, .w = w, .h = h };
    int flip = 1;
    mpv_render_param params[] = { { MPV_RENDER_PARAM_OPENGL_FBO, &fbo }, { MPV_RENDER_PARAM_FLIP_Y, &flip }, { 0 } };
    mpv_render_context_render(render, params);
    v->frame = wl_surface_frame(v->surface);
    if (v->frame) wl_callback_add_listener(v->frame, &frame_events, v);
    eglSwapBuffers(v->egl, v->target);
    mpv_render_context_report_swap(render);
}

static void wayland_close(void *target) { destroy_context(target); }

static const BfRenderTarget wayland_target = { wayland_open, wayland_wait, wayland_draw, wayland_close };

// lifecycle

BfVideo *bf_video_open(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    BfVideo *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    uint64_t scale = blood_linux_wayland_surface(host, &v->display, &v->parent);
    if (scale && create_surface(v)) {
        bf_renderer_init(&v->renderer, &wayland_target, v, w_pt, h_pt, (double)scale);
        return v;
    }
    if (scale) destroy_surface(v);
    *v = (BfVideo){ .copied = bf_copied_new() };
    if (!v->copied) {
        free(v);
        return NULL;
    }
    bf_renderer_init(&v->renderer, &bf_copied_target, v->copied, w_pt, h_pt, 1.0);
    return v;
}

bool bf_video_configure(BfVideo *v, mpv_handle *mpv) {
    return mpv_set_option_string(mpv, "vo", "libmpv") >= 0
        && mpv_set_option_string(mpv, "hwdec", v->copied ? "auto-copy-safe" : "auto-safe") >= 0;
}

bool bf_video_start(BfVideo *v, mpv_handle *mpv) { return bf_renderer_start(&v->renderer, mpv); }
void bf_video_stop(BfVideo *v) { bf_renderer_stop(&v->renderer); }

void bf_video_close(BfVideo *v) {
    bf_video_keep_awake(v, false);
    bf_renderer_drop(&v->renderer);
    if (v->copied) bf_copied_free(v->copied);
    else destroy_surface(v);
    free(v);
}

void bf_video_resize(BfVideo *v, uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    struct wl_display *display;
    struct wl_surface *surface;
    uint64_t scale = v->copied ? 1 : blood_linux_wayland_surface(host, &display, &surface);
    if (scale) bf_renderer_resize(&v->renderer, w_pt, h_pt, (double)scale);
}

void bf_video_hide_cursor(uint64_t host, bool hidden) { blood_linux_hide_cursor(host, hidden); }

void bf_video_keep_awake(BfVideo *v, bool awake) {
    if (!v->idle) {
        bf_desktop_keep_awake(awake);
        return;
    }
    if (awake == (v->inhibitor != NULL)) return;
    if (awake) {
        v->inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(v->idle, v->surface);
    } else {
        zwp_idle_inhibitor_v1_destroy(v->inhibitor);
        v->inhibitor = NULL;
    }
    wl_display_flush(v->display);
}

bool   bf_video_is_copied(const BfVideo *v) { return v->copied != NULL; }
size_t bf_video_frame(BfVideo *v, const uint8_t **pixels, uint32_t *w, uint32_t *h) {
    return v->copied ? bf_copied_take(v->copied, pixels, w, h) : 0;
}
