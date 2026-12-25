#include "player.h"
#include "protocols/idle-inhibit-unstable-v1.h"
#include "queue.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <errno.h>
#include <locale.h>
#include <mpv/client.h>
#include <mpv/render_gl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>

uint64_t blood_linux_wayland_surface(uint64_t handle, struct wl_display **display, struct wl_surface **surface);
void     blood_linux_wayland_hide_cursor(uint64_t handle, bool hidden);

#define FRAME_WAIT_MS 100

typedef struct {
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

    mpv_handle         *mpv;
    mpv_render_context *render;

    pthread_t render_thread;
    pthread_t event_thread;
    bool      render_started, event_started;

    pthread_mutex_t mu;
    pthread_cond_t  wake;
    // guarded by mu.
    bool     quit, dirty, ready, failed;
    uint32_t w_pt, h_pt, scale;
    int64_t  state[BF_PLAYER_FIELDS];
    uint32_t loads;
    // mpv sends a stop for the file a newer load replaces; only the current entry may end playback.
    int64_t  entry;
    // the entry of the newest load, 0 until mpv has named it.
    int64_t  wanted;
} Player;

static Player        *g_player; // owned by the ui thread
static atomic_int     g_event_fd = -1;

int32_t bf_player_fd(void) {
    int fd = atomic_load(&g_event_fd);
    if (fd < 0) {
        fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        atomic_store(&g_event_fd, fd);
    }
    return fd;
}

static void drain_events(void) {
    uint64_t drained;
    int fd = atomic_load(&g_event_fd);
    if (fd >= 0) (void)!read(fd, &drained, sizeof(drained));
}

static void notify_ui(void) {
    uint64_t one = 1;
    int fd = atomic_load(&g_event_fd);
    if (fd >= 0) (void)!write(fd, &one, sizeof(one));
}

// wayland

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *iface, uint32_t version) {
    Player *p = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        p->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(iface, wl_subcompositor_interface.name) == 0) {
        p->subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
    } else if (strcmp(iface, zwp_idle_inhibit_manager_v1_interface.name) == 0) {
        p->idle = wl_registry_bind(registry, name, &zwp_idle_inhibit_manager_v1_interface, 1);
    }
}
static void on_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data; (void)registry; (void)name;
}
static const struct wl_registry_listener registry_events = { on_global, on_global_remove };

static bool create_surface(Player *p) {
    p->queue = wl_display_create_queue(p->display);
    struct wl_display *wrapped = p->queue ? wl_proxy_create_wrapper(p->display) : NULL;
    if (!wrapped) return false;
    wl_proxy_set_queue((struct wl_proxy *)wrapped, p->queue);
    p->registry = wl_display_get_registry(wrapped);
    wl_proxy_wrapper_destroy(wrapped);
    if (!p->registry) return false;
    wl_registry_add_listener(p->registry, &registry_events, p);
    if (wl_display_roundtrip_queue(p->display, p->queue) < 0 || !p->compositor || !p->subcompositor) return false;

    p->surface = wl_compositor_create_surface(p->compositor);
    if (!p->surface) return false;
    p->subsurface = wl_subcompositor_get_subsurface(p->subcompositor, p->surface, p->parent);
    if (!p->subsurface) return false;
    wl_subsurface_place_below(p->subsurface, p->parent);
    wl_subsurface_set_desync(p->subsurface);
    // all input belongs to the ui above.
    struct wl_region *none = wl_compositor_create_region(p->compositor);
    if (none) {
        wl_surface_set_input_region(p->surface, none);
        wl_region_destroy(none);
    }
    return true;
}

static void destroy_surface(Player *p) {
    if (p->inhibitor) zwp_idle_inhibitor_v1_destroy(p->inhibitor);
    if (p->idle) zwp_idle_inhibit_manager_v1_destroy(p->idle);
    if (p->frame) wl_callback_destroy(p->frame);
    if (p->window) wl_egl_window_destroy(p->window);
    if (p->subsurface) wl_subsurface_destroy(p->subsurface);
    if (p->surface) wl_surface_destroy(p->surface);
    if (p->subcompositor) wl_subcompositor_destroy(p->subcompositor);
    if (p->compositor) wl_compositor_destroy(p->compositor);
    if (p->registry) wl_registry_destroy(p->registry);
    if (p->queue) wl_event_queue_destroy(p->queue);
    wl_display_flush(p->display);
}

static void on_frame(void *data, struct wl_callback *callback, uint32_t time) {
    (void)time;
    Player *p = data;
    wl_callback_destroy(callback);
    p->frame = NULL;
}
static const struct wl_callback_listener frame_events = { on_frame };

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// waits until the compositor wants another frame. a covered window never asks, so this gives up
// after a while rather than stalling mpv and shutdown.
static void wait_for_frame(Player *p) {
    int64_t deadline = now_ms() + FRAME_WAIT_MS;
    while (p->frame) {
        while (wl_display_prepare_read_queue(p->display, p->queue) != 0) {
            if (wl_display_dispatch_queue_pending(p->display, p->queue) < 0) return;
        }
        if (!p->frame) {
            wl_display_cancel_read(p->display);
            return;
        }
        wl_display_flush(p->display);
        int64_t left = deadline - now_ms();
        struct pollfd fd = { .fd = wl_display_get_fd(p->display), .events = POLLIN };
        int got = left > 0 ? poll(&fd, 1, (int)left) : 0;
        if (got <= 0) {
            wl_display_cancel_read(p->display);
            if (got < 0 && errno == EINTR) continue;
            wl_callback_destroy(p->frame);
            p->frame = NULL;
            return;
        }
        if (wl_display_read_events(p->display) < 0) return;
        if (wl_display_dispatch_queue_pending(p->display, p->queue) < 0) return;
    }
}

// rendering

static bool create_context(Player *p) {
    p->egl = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, p->display, NULL);
    if (p->egl == EGL_NO_DISPLAY || !eglInitialize(p->egl, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) return false;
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
    if (!eglChooseConfig(p->egl, config_attrs, &config, 1, &count) || count < 1) return false;
    p->context = eglCreateContext(p->egl, config, EGL_NO_CONTEXT, context_attrs);
    if (p->context == EGL_NO_CONTEXT) return false;
    p->window = wl_egl_window_create(p->surface, (int)(p->w_pt * p->scale), (int)(p->h_pt * p->scale));
    if (!p->window) return false;
    p->target = eglCreatePlatformWindowSurface(p->egl, config, p->window, NULL);
    if (p->target == EGL_NO_SURFACE || !eglMakeCurrent(p->egl, p->target, p->target, p->context)) return false;
    // the frame callback paces us. a blocking swap would hang while the window is hidden.
    eglSwapInterval(p->egl, 0);
    return true;
}

static void destroy_context(Player *p) {
    if (p->egl == EGL_NO_DISPLAY) return;
    eglMakeCurrent(p->egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (p->target != EGL_NO_SURFACE) eglDestroySurface(p->egl, p->target);
    if (p->context != EGL_NO_CONTEXT) eglDestroyContext(p->egl, p->context);
    eglReleaseThread();
}

static void *gl_address(void *ctx, const char *name) {
    (void)ctx;
    return (void *)eglGetProcAddress(name);
}

static void on_render_update(void *ctx) {
    Player *p = ctx;
    pthread_mutex_lock(&p->mu);
    p->dirty = true;
    pthread_cond_signal(&p->wake);
    pthread_mutex_unlock(&p->mu);
}

static bool create_render(Player *p) {
    mpv_opengl_init_params gl = { .get_proc_address = gl_address };
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_OPENGL },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl },
        { MPV_RENDER_PARAM_WL_DISPLAY, p->display },
        { 0 },
    };
    if (mpv_render_context_create(&p->render, p->mpv, params) < 0) return false;
    mpv_render_context_set_update_callback(p->render, on_render_update, p);
    return true;
}

static void draw(Player *p, uint32_t w_pt, uint32_t h_pt, uint32_t scale) {
    int w = (int)(w_pt * scale), h = (int)(h_pt * scale);
    wl_egl_window_resize(p->window, w, h, 0, 0);
    wl_surface_set_buffer_scale(p->surface, (int32_t)scale);
    struct wl_region *all = wl_compositor_create_region(p->compositor);
    if (all) {
        wl_region_add(all, 0, 0, (int32_t)w_pt, (int32_t)h_pt);
        wl_surface_set_opaque_region(p->surface, all);
        wl_region_destroy(all);
    }
    mpv_opengl_fbo fbo = { .fbo = 0, .w = w, .h = h };
    int flip = 1;
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
        { MPV_RENDER_PARAM_FLIP_Y, &flip },
        { 0 },
    };
    mpv_render_context_render(p->render, params);
    p->frame = wl_surface_frame(p->surface);
    if (p->frame) wl_callback_add_listener(p->frame, &frame_events, p);
    eglSwapBuffers(p->egl, p->target);
    mpv_render_context_report_swap(p->render);
}

static void *render_main(void *arg) {
    Player *p = arg;
    bool ok = create_context(p) && create_render(p);
    pthread_mutex_lock(&p->mu);
    p->ready = true;
    p->failed = !ok;
    pthread_cond_broadcast(&p->wake);
    uint32_t w = 0, h = 0, scale = 0;
    while (ok) {
        while (!p->quit && !p->dirty) pthread_cond_wait(&p->wake, &p->mu);
        if (p->quit) break;
        p->dirty = false;
        bool resized = w != p->w_pt || h != p->h_pt || scale != p->scale;
        w = p->w_pt;
        h = p->h_pt;
        scale = p->scale;
        pthread_mutex_unlock(&p->mu);
        if ((mpv_render_context_update(p->render) & MPV_RENDER_UPDATE_FRAME) || resized) {
            wait_for_frame(p);
            draw(p, w, h, scale);
        }
        pthread_mutex_lock(&p->mu);
    }
    pthread_mutex_unlock(&p->mu);
    // mpv's gl objects must go while their context is current.
    if (p->render) mpv_render_context_free(p->render);
    destroy_context(p);
    return NULL;
}

// events

enum { WATCH_POSITION = 1, WATCH_DURATION, WATCH_PAUSE, WATCH_BUFFERING, WATCH_VOLUME, WATCH_MUTE, WATCH_CACHE };

static void observe(mpv_handle *mpv) {
    mpv_observe_property(mpv, WATCH_POSITION, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, WATCH_DURATION, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, WATCH_PAUSE, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, WATCH_BUFFERING, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, WATCH_VOLUME, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, WATCH_MUTE, "mute", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, WATCH_CACHE, "demuxer-cache-time", MPV_FORMAT_DOUBLE);
}

// true when the change is worth waking the ui for. position moves every frame, and the ui only
// shows it to the quarter second.
static bool apply_property(Player *p, uint64_t id, const mpv_event_property *prop) {
    static const int fields[] = {
        [WATCH_POSITION] = BF_PLAYER_POSITION_MS, [WATCH_DURATION] = BF_PLAYER_DURATION_MS,
        [WATCH_PAUSE] = BF_PLAYER_PAUSED, [WATCH_BUFFERING] = BF_PLAYER_BUFFERING,
        [WATCH_VOLUME] = BF_PLAYER_VOLUME, [WATCH_MUTE] = BF_PLAYER_MUTED, [WATCH_CACHE] = BF_PLAYER_CACHED_MS,
    };
    if (id < WATCH_POSITION || id > WATCH_CACHE) return false;
    int64_t value = 0;
    if (prop->format == MPV_FORMAT_FLAG) value = *(int *)prop->data;
    else if (prop->format == MPV_FORMAT_DOUBLE) value = (int64_t)(*(double *)prop->data * (id == WATCH_VOLUME ? 1 : 1000));
    int64_t *slot = &p->state[fields[id]];
    bool coarse = id == WATCH_POSITION || id == WATCH_CACHE;
    bool changed = coarse ? *slot / 250 != value / 250 : *slot != value;
    *slot = value;
    return changed;
}

// the playlist entry a finished loadfile created.
static int64_t entry_of(const mpv_event_command *done) {
    if (done->result.format != MPV_FORMAT_NODE_MAP) return 0;
    const mpv_node_list *map = done->result.u.list;
    for (int i = 0; i < map->num; i++) {
        if (strcmp(map->keys[i], "playlist_entry_id") == 0 && map->values[i].format == MPV_FORMAT_INT64) return map->values[i].u.int64;
    }
    return 0;
}

// prints a message without the queries of its urls and without headers, which can hold the access token.
static void print_log(const mpv_event_log_message *log) {
    if (strcasestr(log->text, "authorization") || strcasestr(log->text, "token=")) return;
    fprintf(stderr, "mpv %s: ", log->prefix);
    for (const char *c = log->text; *c; c++) {
        fputc(*c, stderr);
        if (*c == '?') while (c[1] && !strchr(" \n'\"", c[1])) c++;
    }
}

static void *event_main(void *arg) {
    Player *p = arg;
    for (;;) {
        mpv_event *event = mpv_wait_event(p->mpv, -1);
        if (event->event_id == MPV_EVENT_SHUTDOWN) return NULL;
        bool changed = false;
        pthread_mutex_lock(&p->mu);
        bool quit = p->quit;
        switch (event->event_id) {
        case MPV_EVENT_PROPERTY_CHANGE:
            changed = apply_property(p, event->reply_userdata, event->data);
            break;
        case MPV_EVENT_START_FILE:
            p->entry = ((mpv_event_start_file *)event->data)->playlist_entry_id;
            break;
        case MPV_EVENT_COMMAND_REPLY:
            if (!event->reply_userdata || event->reply_userdata != p->loads) break;
            if (event->error < 0) {
                p->state[BF_PLAYER_STATUS] = BF_STATUS_FAILED;
                changed = true;
            } else p->wanted = entry_of(event->data);
            break;
        case MPV_EVENT_FILE_LOADED:
            if (p->entry != p->wanted) break;
            p->state[BF_PLAYER_STATUS] = BF_STATUS_PLAYING;
            changed = true;
            break;
        case MPV_EVENT_END_FILE: {
            mpv_event_end_file *end = event->data;
            if (end->playlist_entry_id != p->wanted) break;
            if (end->reason == MPV_END_FILE_REASON_EOF) p->state[BF_PLAYER_STATUS] = BF_STATUS_ENDED;
            else if (end->reason == MPV_END_FILE_REASON_ERROR) p->state[BF_PLAYER_STATUS] = BF_STATUS_FAILED;
            else break;
            changed = true;
            break;
        }
        default: break;
        }
        pthread_mutex_unlock(&p->mu);
        if (event->event_id == MPV_EVENT_LOG_MESSAGE) {
            mpv_event_log_message *log = event->data;
            print_log(log);
        }
        if (quit) return NULL;
        if (changed) notify_ui();
    }
}

// lifecycle

static bool create_mpv(Player *p) {
    // mpv refuses to start under a locale that writes decimals with a comma.
    setlocale(LC_NUMERIC, "C");
    p->mpv = mpv_create();
    if (!p->mpv) return false;
    static const char *const options[][2] = {
        { "vo", "libmpv" }, { "hwdec", "auto-safe" }, { "ytdl", "no" }, { "osc", "no" }, { "osd-level", "0" },
        { "input-default-bindings", "no" }, { "input-vo-keyboard", "no" }, { "load-scripts", "no" },
        { "audio-client-name", "BloodFin" }, { "audio-fallback-to-null", "yes" }, { "demuxer-mkv-probe-start-time", "no" },
        { "hr-seek", "yes" }, { "sub-auto", "no" }, { "network-timeout", "30" }, { "user-agent", "BloodFin" }, { "tls-verify", "yes" },
        // blocking on mpv's own timing would hold up the render thread's shutdown.
        { "video-timing-offset", "0" },
    };
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
        int error = mpv_set_option_string(p->mpv, options[i][0], options[i][1]);
        if (error < 0) fprintf(stderr, "mpv option %s: %s\n", options[i][0], mpv_error_string(error));
    }
    mpv_request_log_messages(p->mpv, getenv("BLOODFIN_MPV_LOG") ? "v" : "error");
    if (mpv_initialize(p->mpv) < 0) return false;
    observe(p->mpv);
    return true;
}

static void destroy_player(Player *p) {
    pthread_mutex_lock(&p->mu);
    p->quit = true;
    pthread_cond_broadcast(&p->wake);
    pthread_mutex_unlock(&p->mu);
    if (p->event_started) {
        mpv_wakeup(p->mpv);
        pthread_join(p->event_thread, NULL);
    }
    if (p->render_started) pthread_join(p->render_thread, NULL);
    if (p->mpv) mpv_terminate_destroy(p->mpv);
    destroy_surface(p);
    pthread_cond_destroy(&p->wake);
    pthread_mutex_destroy(&p->mu);
    free(p);
}

uint32_t bf_player_open(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    if (g_player) return BF_OPEN_BUSY;
    Player *p = calloc(1, sizeof(*p));
    if (!p) return BF_OPEN_MPV;
    uint64_t scale = blood_linux_wayland_surface(host, &p->display, &p->parent);
    if (!scale) {
        free(p);
        return BF_OPEN_NOT_WAYLAND;
    }
    pthread_mutex_init(&p->mu, NULL);
    pthread_cond_init(&p->wake, NULL);
    p->w_pt = w_pt ? w_pt : 1;
    p->h_pt = h_pt ? h_pt : 1;
    p->scale = (uint32_t)scale;
    bf_player_fd();

    uint32_t reason = BF_OPEN_GRAPHICS;
    if (!create_surface(p)) goto fail;
    reason = BF_OPEN_MPV;
    if (!create_mpv(p)) goto fail;
    reason = BF_OPEN_GRAPHICS;
    if (pthread_create(&p->render_thread, NULL, render_main, p) != 0) goto fail;
    p->render_started = true;
    pthread_mutex_lock(&p->mu);
    while (!p->ready) pthread_cond_wait(&p->wake, &p->mu);
    bool failed = p->failed;
    pthread_mutex_unlock(&p->mu);
    if (failed) goto fail;
    if (pthread_create(&p->event_thread, NULL, event_main, p) != 0) goto fail;
    p->event_started = true;
    g_player = p;
    return BF_OPEN_OK;
fail:
    destroy_player(p);
    return reason;
}

void bf_player_close(void) {
    Player *p = g_player;
    g_player = NULL;
    if (p) destroy_player(p);
    // nobody reads the player's state now, and a leftover signal would wake the event loop forever.
    drain_events();
}

void bf_player_resize(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    Player *p = g_player;
    if (!p || !w_pt || !h_pt) return;
    struct wl_display *display;
    struct wl_surface *surface;
    uint64_t scale = blood_linux_wayland_surface(host, &display, &surface);
    if (!scale) return;
    pthread_mutex_lock(&p->mu);
    if (p->w_pt != w_pt || p->h_pt != h_pt || p->scale != scale) {
        p->w_pt = w_pt;
        p->h_pt = h_pt;
        p->scale = (uint32_t)scale;
        p->dirty = true;
        pthread_cond_signal(&p->wake);
    }
    pthread_mutex_unlock(&p->mu);
}

void bf_player_hide_cursor(uint64_t host, uint32_t hidden) { blood_linux_wayland_hide_cursor(host, hidden != 0); }

void bf_player_keep_awake(uint32_t awake) {
    Player *p = g_player;
    if (!p || !p->idle || (awake != 0) == (p->inhibitor != NULL)) return;
    if (awake) {
        p->inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(p->idle, p->surface);
    } else {
        zwp_idle_inhibitor_v1_destroy(p->inhibitor);
        p->inhibitor = NULL;
    }
    wl_display_flush(p->display);
}

void bf_player_state(int64_t *out, size_t len) {
    drain_events();
    memset(out, 0, len * sizeof(*out));
    Player *p = g_player;
    if (!p) return;
    pthread_mutex_lock(&p->mu);
    memcpy(out, p->state, (len < BF_PLAYER_FIELDS ? len : BF_PLAYER_FIELDS) * sizeof(*out));
    pthread_mutex_unlock(&p->mu);
}

uint32_t bf_player_load(const uint8_t *url, size_t url_len, const uint8_t *auth, size_t auth_len,
                        const uint8_t *title, size_t title_len, uint64_t start_ms) {
    Player *p = g_player;
    if (!p) return 0;
    char *url_text = bf_dup(url, url_len);
    char *auth_text = bf_dup(auth, auth_len);
    char *title_text = bf_dup(title, title_len);
    uint32_t load = 0;
    if (url_text && auth_text && title_text) {
        // the list setter takes the header whole, so its commas need no escaping.
        const char *clear[] = { "change-list", "http-header-fields", "clr", "", NULL };
        const char *append[] = { "change-list", "http-header-fields", "append", auth_text, NULL };
        mpv_command(p->mpv, clear);
        if (auth_len) mpv_command(p->mpv, append);
        mpv_set_property_string(p->mpv, "force-media-title", title_text);
        char start[32];
        snprintf(start, sizeof(start), "%llu.%03u", (unsigned long long)(start_ms / 1000), (unsigned)(start_ms % 1000));
        mpv_set_property_string(p->mpv, "start", start);
        int resume = 0;
        mpv_set_property(p->mpv, "pause", MPV_FORMAT_FLAG, &resume);

        pthread_mutex_lock(&p->mu);
        load = ++p->loads;
        p->wanted = 0;
        p->state[BF_PLAYER_STATUS] = BF_STATUS_LOADING;
        p->state[BF_PLAYER_LOAD] = load;
        p->state[BF_PLAYER_POSITION_MS] = (int64_t)start_ms;
        p->state[BF_PLAYER_DURATION_MS] = 0;
        p->state[BF_PLAYER_CACHED_MS] = 0;
        pthread_mutex_unlock(&p->mu);
        const char *command[] = { "loadfile", url_text, "replace", NULL };
        if (mpv_command_async(p->mpv, load, command) < 0) load = 0;
    }
    if (auth_text) explicit_bzero(auth_text, auth_len);
    if (url_text) explicit_bzero(url_text, url_len);
    free(url_text);
    free(auth_text);
    free(title_text);
    return load;
}

uint32_t bf_player_command(const uint8_t *words, size_t len) {
    enum { MAX_WORDS = 15 };
    Player *p = g_player;
    if (!p || !len) return 0;
    char *text = malloc(len + 1);
    if (!text) return 0;
    memcpy(text, words, len);
    text[len] = 0;
    const char *args[MAX_WORDS + 1] = { 0 };
    size_t count = 0;
    for (size_t at = 0; at < len && count < MAX_WORDS; at += strlen(text + at) + 1) args[count++] = text + at;
    bool ok = mpv_command_async(p->mpv, 0, args) >= 0;
    free(text);
    return ok;
}

uint32_t bf_player_set(const uint8_t *name, size_t name_len, const uint8_t *value, size_t value_len) {
    Player *p = g_player;
    if (!p) return 0;
    char *name_text = bf_dup(name, name_len);
    char *value_text = bf_dup(value, value_len);
    bool ok = name_text && value_text && mpv_set_property_string(p->mpv, name_text, value_text) >= 0;
    free(name_text);
    free(value_text);
    return ok;
}

size_t bf_player_get(const uint8_t *name, size_t name_len, uint8_t *out, size_t cap) {
    Player *p = g_player;
    char *name_text = p ? bf_dup(name, name_len) : NULL;
    char *value = name_text ? mpv_get_property_string(p->mpv, name_text) : NULL;
    size_t len = value ? strlen(value) : 0;
    if (len) memcpy(out, value, len < cap ? len : cap);
    mpv_free(value);
    free(name_text);
    return len;
}
