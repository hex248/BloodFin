// loads libmpv when the player first opens. it brings some 200 other libraries, which would
// otherwise hold up every start. these stand in for its functions, so callers needn't know.
#include <dlfcn.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <stdio.h>

// every function but mpv_create needs a handle from it, so only that one has to load the library.
#define FORWARDED(X) \
    X(int, mpv_initialize, (mpv_handle *mpv), (mpv)) \
    X(void, mpv_terminate_destroy, (mpv_handle *mpv), (mpv)) \
    X(const char *, mpv_error_string, (int error), (error)) \
    X(int, mpv_set_option_string, (mpv_handle *mpv, const char *name, const char *value), (mpv, name, value)) \
    X(int, mpv_set_property, (mpv_handle *mpv, const char *name, mpv_format format, void *value), (mpv, name, format, value)) \
    X(int, mpv_set_property_string, (mpv_handle *mpv, const char *name, const char *value), (mpv, name, value)) \
    X(char *, mpv_get_property_string, (mpv_handle *mpv, const char *name), (mpv, name)) \
    X(int, mpv_observe_property, (mpv_handle *mpv, uint64_t id, const char *name, mpv_format format), (mpv, id, name, format)) \
    X(int, mpv_command, (mpv_handle *mpv, const char **args), (mpv, args)) \
    X(int, mpv_command_async, (mpv_handle *mpv, uint64_t id, const char **args), (mpv, id, args)) \
    X(int, mpv_request_log_messages, (mpv_handle *mpv, const char *level), (mpv, level)) \
    X(mpv_event *, mpv_wait_event, (mpv_handle *mpv, double timeout), (mpv, timeout)) \
    X(void, mpv_wakeup, (mpv_handle *mpv), (mpv)) \
    X(int, mpv_render_context_create, (mpv_render_context **out, mpv_handle *mpv, mpv_render_param *params), (out, mpv, params)) \
    X(void, mpv_render_context_set_update_callback, (mpv_render_context *render, mpv_render_update_fn callback, void *data), (render, callback, data)) \
    X(uint64_t, mpv_render_context_update, (mpv_render_context *render), (render)) \
    X(int, mpv_render_context_render, (mpv_render_context *render, mpv_render_param *params), (render, params)) \
    X(void, mpv_render_context_report_swap, (mpv_render_context *render), (render)) \
    X(void, mpv_render_context_free, (mpv_render_context *render), (render))

static struct {
    mpv_handle *(*mpv_create)(void);
    void (*mpv_free)(void *data);
#define FIELD(result, name, params, args) result (*name) params;
    FORWARDED(FIELD)
#undef FIELD
} real;

static void *find(void *library, const char *name) {
    void *function = dlsym(library, name);
    if (!function) fprintf(stderr, "bloodfin: libmpv has no %s\n", name);
    return function;
}

static bool load(void) {
    static bool loaded; // the ui thread opens every player.
    if (loaded) return true;
    // the library is numbered after the version of its functions, which has to be the one built against.
    char name[32];
    snprintf(name, sizeof(name), "libmpv.so.%lu", MPV_CLIENT_API_VERSION >> 16);
    void *library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        fprintf(stderr, "bloodfin: %s\n", dlerror());
        return false;
    }
    loaded = (real.mpv_create = find(library, "mpv_create")) && (real.mpv_free = find(library, "mpv_free"));
#define FIND(result, name, params, args) loaded = loaded && (real.name = find(library, #name));
    FORWARDED(FIND)
#undef FIND
    return loaded;
}

mpv_handle *mpv_create(void) { return load() ? real.mpv_create() : NULL; }
void mpv_free(void *data) { if (data) real.mpv_free(data); }

#define FORWARD(result, name, params, args) result name params { return real.name args; }
FORWARDED(FORWARD)
