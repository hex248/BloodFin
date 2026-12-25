#include "desktop.h"
#include "queue.h"

#include <math.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <gio/gio.h>
#include <ifaddrs.h>
#include <libsecret/secret.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define APP_ID "dev.bloodfin.BloodFin"

// everything below that touches glib runs on this one thread's main context.
static GMainContext *g_context;
static atomic_int    g_writes; // keyring writes not finished yet

static gpointer glib_main(gpointer context) {
    g_main_context_push_thread_default(context);
    g_main_loop_run(g_main_loop_new(context, FALSE));
    return NULL;
}

static void on_glib(GSourceFunc run, gpointer job) {
    static gsize once;
    if (g_once_init_enter(&once)) {
        g_context = g_main_context_new();
        g_thread_unref(g_thread_new("glib", glib_main, g_context));
        g_once_init_leave(&once, 1);
    }
    g_main_context_invoke(g_context, run, job);
}

// keyring

static const SecretSchema token_schema = {
    APP_ID, SECRET_SCHEMA_NONE,
    { { "server", SECRET_SCHEMA_ATTRIBUTE_STRING }, { "user", SECRET_SCHEMA_ATTRIBUTE_STRING }, { NULL, 0 } },
    0, 0, 0, 0, 0, 0, 0, 0,
};

typedef enum { SECRET_LOOKUP, SECRET_STORE, SECRET_CLEAR } SecretOp;
typedef struct {
    SecretOp op;
    uint32_t id;
    char    *server, *user, *token;
} SecretJob;

static void free_secret(SecretJob *job) {
    if (job->op != SECRET_LOOKUP) atomic_fetch_sub(&g_writes, 1);
    if (job->token) explicit_bzero(job->token, strlen(job->token));
    free(job->server);
    free(job->user);
    free(job->token);
    free(job);
}

static void on_secret(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    SecretJob *job = data;
    GError *error = NULL;
    if (job->op == SECRET_LOOKUP) {
        gchar *token = secret_password_lookup_finish(result, &error);
        bf_queue_push_copy(BF_EVENT_SECRET, job->id, error ? -1 : token != NULL, token, token ? strlen(token) : 0);
        secret_password_free(token);
    } else if (job->op == SECRET_STORE) {
        gboolean stored = secret_password_store_finish(result, &error);
        bf_queue_push_copy(BF_EVENT_SECRET, job->id, stored ? 1 : -1, NULL, 0);
    } else {
        secret_password_clear_finish(result, &error);
    }
    if (error) {
        g_printerr("bloodfin keyring: %s\n", error->message);
        g_error_free(error);
    }
    free_secret(job);
}

static gboolean run_secret(gpointer data) {
    SecretJob *job = data;
    if (job->op == SECRET_LOOKUP) {
        secret_password_lookup(&token_schema, NULL, on_secret, job, "server", job->server, "user", job->user, NULL);
    } else if (job->op == SECRET_STORE) {
        secret_password_store(&token_schema, SECRET_COLLECTION_DEFAULT, "BloodFin sign-in", job->token, NULL,
                              on_secret, job, "server", job->server, "user", job->user, NULL);
    } else {
        secret_password_clear(&token_schema, NULL, on_secret, job, "server", job->server, "user", job->user, NULL);
    }
    return G_SOURCE_REMOVE;
}

static void start_secret(SecretOp op, uint32_t id, const uint8_t *server, size_t server_len,
                         const uint8_t *user, size_t user_len, const uint8_t *token, size_t token_len) {
    SecretJob *job = calloc(1, sizeof(*job));
    if (!job) return;
    *job = (SecretJob){ op, id, bf_dup(server, server_len), bf_dup(user, user_len), bf_dup(token, token_len) };
    if (op != SECRET_LOOKUP) atomic_fetch_add(&g_writes, 1);
    if (!job->server || !job->user || !job->token) {
        bf_queue_push_copy(BF_EVENT_SECRET, id, -1, NULL, 0);
        free_secret(job);
        return;
    }
    on_glib(run_secret, job);
}

void bf_secret_lookup(uint32_t id, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    start_secret(SECRET_LOOKUP, id, server, server_len, user, user_len, NULL, 0);
}

void bf_secret_store(uint32_t id, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len,
                     const uint8_t *token, size_t token_len) {
    start_secret(SECRET_STORE, id, server, server_len, user, user_len, token, token_len);
}

void bf_secret_clear(const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    start_secret(SECRET_CLEAR, 0, server, server_len, user, user_len, NULL, 0);
}

void bf_desktop_stop(void) {
    for (int i = 0; i < 100 && atomic_load(&g_writes) > 0; i++) g_usleep(20000);
}

// mpris

#define MPRIS_PATH   "/org/mpris/MediaPlayer2"
#define MPRIS_PLAYER "org.mpris.MediaPlayer2.Player"
#define TRACK_PATH   "/dev/bloodfin/track/%u"

static const char mpris_xml[] =
    "<node><interface name='org.mpris.MediaPlayer2'>"
    "<method name='Raise'/><method name='Quit'/>"
    "<property name='CanQuit' type='b' access='read'/><property name='CanRaise' type='b' access='read'/>"
    "<property name='HasTrackList' type='b' access='read'/><property name='Identity' type='s' access='read'/>"
    "<property name='DesktopEntry' type='s' access='read'/>"
    "<property name='SupportedUriSchemes' type='as' access='read'/>"
    "<property name='SupportedMimeTypes' type='as' access='read'/>"
    "</interface><interface name='org.mpris.MediaPlayer2.Player'>"
    "<method name='Next'/><method name='Previous'/><method name='Pause'/><method name='PlayPause'/>"
    "<method name='Stop'/><method name='Play'/>"
    "<method name='Seek'><arg name='Offset' type='x' direction='in'/></method>"
    "<method name='SetPosition'><arg name='TrackId' type='o' direction='in'/><arg name='Position' type='x' direction='in'/></method>"
    "<method name='OpenUri'><arg name='Uri' type='s' direction='in'/></method>"
    "<signal name='Seeked'><arg name='Position' type='x'/></signal>"
    "<property name='PlaybackStatus' type='s' access='read'/><property name='Rate' type='d' access='readwrite'/>"
    "<property name='Metadata' type='a{sv}' access='read'/><property name='Volume' type='d' access='readwrite'/>"
    "<property name='Position' type='x' access='read'/>"
    "<property name='MinimumRate' type='d' access='read'/><property name='MaximumRate' type='d' access='read'/>"
    "<property name='CanGoNext' type='b' access='read'/><property name='CanGoPrevious' type='b' access='read'/>"
    "<property name='CanPlay' type='b' access='read'/><property name='CanPause' type='b' access='read'/>"
    "<property name='CanSeek' type='b' access='read'/><property name='CanControl' type='b' access='read'/>"
    "</interface></node>";

typedef struct {
    char    *title, *subtitle, *art;
    int64_t  duration_us, position_us;
    int64_t  position_at; // g_get_monotonic_time when position_us was true
    double   volume;
    uint32_t flags;
    unsigned track; // a new number for every item
    bool     playing;
} Media;

// all of these belong to the glib thread.
static Media            g_media;
static guint            g_bus_name;
static GDBusConnection *g_bus;
static guint            g_root_object, g_player_object;

static int64_t media_position(void) {
    int64_t at = g_media.position_us;
    if (g_media.playing) at += g_get_monotonic_time() - g_media.position_at;
    return g_media.duration_us > 0 && at > g_media.duration_us ? g_media.duration_us : at;
}

static void track_path(char out[48]) { snprintf(out, 48, TRACK_PATH, g_media.track); }

static void send_media(uint32_t action, int64_t value) {
    bf_queue_push_copy(BF_EVENT_MEDIA, action, value, NULL, 0);
}

static void on_method(GDBusConnection *bus, const gchar *sender, const gchar *path, const gchar *iface,
                      const gchar *method, GVariant *args, GDBusMethodInvocation *call, gpointer data) {
    (void)bus; (void)sender; (void)path; (void)iface; (void)data;
    static const struct { const char *name; uint32_t action; } plain[] = {
        { "PlayPause", BF_MEDIA_PLAY_PAUSE }, { "Play", BF_MEDIA_PLAY }, { "Pause", BF_MEDIA_PAUSE },
        { "Stop", BF_MEDIA_STOP }, { "Next", BF_MEDIA_NEXT }, { "Previous", BF_MEDIA_PREVIOUS },
    };
    for (size_t i = 0; i < G_N_ELEMENTS(plain); i++) {
        if (strcmp(method, plain[i].name) == 0) send_media(plain[i].action, 0);
    }
    if (strcmp(method, "Seek") == 0) {
        gint64 offset;
        g_variant_get(args, "(x)", &offset);
        send_media(BF_MEDIA_SEEK_BY_MS, offset / 1000);
    } else if (strcmp(method, "SetPosition") == 0) {
        const gchar *track;
        gint64 position;
        g_variant_get(args, "(&ox)", &track, &position);
        char current[48];
        track_path(current);
        // a request for a track that already ended must not move the new one.
        if (strcmp(track, current) == 0 && position >= 0) send_media(BF_MEDIA_SEEK_TO_MS, position / 1000);
    }
    g_dbus_method_invocation_return_value(call, NULL);
}

static GVariant *metadata(void) {
    GVariantBuilder b;
    char track[48];
    track_path(track);
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "mpris:trackid", g_variant_new_object_path(track));
    g_variant_builder_add(&b, "{sv}", "mpris:length", g_variant_new_int64(g_media.duration_us));
    g_variant_builder_add(&b, "{sv}", "xesam:title", g_variant_new_string(g_media.title ? g_media.title : ""));
    if (g_media.subtitle && *g_media.subtitle) {
        const gchar *artists[] = { g_media.subtitle };
        g_variant_builder_add(&b, "{sv}", "xesam:artist", g_variant_new_strv(artists, 1));
    }
    if (g_media.art && *g_media.art) g_variant_builder_add(&b, "{sv}", "mpris:artUrl", g_variant_new_string(g_media.art));
    return g_variant_builder_end(&b);
}

static GVariant *on_get(GDBusConnection *bus, const gchar *sender, const gchar *path, const gchar *iface,
                        const gchar *name, GError **error, gpointer data) {
    (void)bus; (void)sender; (void)path; (void)iface; (void)error; (void)data;
    if (!strcmp(name, "Identity")) return g_variant_new_string("BloodFin");
    if (!strcmp(name, "DesktopEntry")) return g_variant_new_string(APP_ID);
    if (!strcmp(name, "SupportedUriSchemes") || !strcmp(name, "SupportedMimeTypes")) return g_variant_new_strv(NULL, 0);
    if (!strcmp(name, "PlaybackStatus")) return g_variant_new_string(g_media.playing ? "Playing" : "Paused");
    if (!strcmp(name, "Metadata")) return metadata();
    if (!strcmp(name, "Volume")) return g_variant_new_double(g_media.volume);
    if (!strcmp(name, "Position")) return g_variant_new_int64(media_position());
    if (strstr(name, "Rate")) return g_variant_new_double(1.0);
    if (!strcmp(name, "CanGoNext")) return g_variant_new_boolean((g_media.flags & BF_MEDIA_CAN_NEXT) != 0);
    if (!strcmp(name, "CanGoPrevious")) return g_variant_new_boolean((g_media.flags & BF_MEDIA_CAN_PREVIOUS) != 0);
    bool can = !strcmp(name, "CanPlay") || !strcmp(name, "CanPause") || !strcmp(name, "CanSeek") || !strcmp(name, "CanControl");
    return g_variant_new_boolean(can);
}

static gboolean on_set(GDBusConnection *bus, const gchar *sender, const gchar *path, const gchar *iface,
                       const gchar *name, GVariant *value, GError **error, gpointer data) {
    (void)bus; (void)sender; (void)path; (void)iface; (void)error; (void)data;
    if (!strcmp(name, "Volume")) {
        double level = g_variant_get_double(value);
        if (isfinite(level)) send_media(BF_MEDIA_VOLUME, (int64_t)(CLAMP(level, 0.0, 1.0) * 100.0 + 0.5));
    }
    return TRUE;
}

static const GDBusInterfaceVTable mpris_calls = { on_method, on_get, on_set, { 0 } };

static void emit_changed(const char *const *names) {
    if (!g_bus) return;
    GVariantBuilder changed;
    g_variant_builder_init(&changed, G_VARIANT_TYPE_VARDICT);
    for (; *names; names++) {
        g_variant_builder_add(&changed, "{sv}", *names, on_get(NULL, NULL, NULL, NULL, *names, NULL, NULL));
    }
    g_dbus_connection_emit_signal(g_bus, NULL, MPRIS_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                  g_variant_new("(sa{sv}as)", MPRIS_PLAYER, &changed, NULL), NULL);
}

static void on_bus(GDBusConnection *bus, const gchar *name, gpointer data) {
    (void)name; (void)data;
    static GDBusNodeInfo *node;
    if (!node) node = g_dbus_node_info_new_for_xml(mpris_xml, NULL);
    g_bus = bus;
    g_root_object = g_dbus_connection_register_object(bus, MPRIS_PATH, node->interfaces[0], &mpris_calls, NULL, NULL, NULL);
    g_player_object = g_dbus_connection_register_object(bus, MPRIS_PATH, node->interfaces[1], &mpris_calls, NULL, NULL, NULL);
}

static void free_media_text(Media *m) {
    free(m->title);
    free(m->subtitle);
    free(m->art);
    m->title = m->subtitle = m->art = NULL;
}

static gboolean run_show(gpointer data) {
    Media *next = data;
    static unsigned tracks;
    bool same = g_media.track && g_strcmp0(next->title, g_media.title) == 0
        && g_strcmp0(next->subtitle, g_media.subtitle) == 0 && g_strcmp0(next->art, g_media.art) == 0;
    next->track = same ? g_media.track : ++tracks;
    next->position_us = same ? media_position() : 0;
    free_media_text(&g_media);
    next->volume = g_media.volume;
    next->playing = g_media.playing;
    next->position_at = g_get_monotonic_time();
    g_media = *next;
    free(next);
    if (!g_bus_name) {
        g_bus_name = g_bus_own_name(G_BUS_TYPE_SESSION, "org.mpris.MediaPlayer2.bloodfin", G_BUS_NAME_OWNER_FLAGS_NONE,
                                    on_bus, NULL, NULL, NULL, NULL);
    } else {
        emit_changed((const char *const[]){ "Metadata", "CanGoNext", "CanGoPrevious", NULL });
    }
    return G_SOURCE_REMOVE;
}

void bf_media_show(const uint8_t *title, size_t title_len, const uint8_t *subtitle, size_t subtitle_len,
                   const uint8_t *art_url, size_t art_len, uint64_t duration_ms, uint32_t flags) {
    Media *m = calloc(1, sizeof(*m));
    if (!m) return;
    m->title = bf_dup(title, title_len);
    m->subtitle = bf_dup(subtitle, subtitle_len);
    m->art = bf_dup(art_url, art_len);
    m->duration_us = (int64_t)duration_ms * 1000;
    m->flags = flags;
    on_glib(run_show, m);
}

typedef struct { int64_t position_us; double volume; bool playing, seeked; } Progress;

static gboolean run_progress(gpointer data) {
    Progress *p = data;
    bool changed = p->playing != g_media.playing || p->volume != g_media.volume;
    g_media.playing = p->playing;
    g_media.volume = p->volume;
    g_media.position_us = p->position_us;
    g_media.position_at = g_get_monotonic_time();
    if (changed) emit_changed((const char *const[]){ "PlaybackStatus", "Volume", NULL });
    if (p->seeked && g_bus) {
        g_dbus_connection_emit_signal(g_bus, NULL, MPRIS_PATH, MPRIS_PLAYER, "Seeked",
                                      g_variant_new("(x)", p->position_us), NULL);
    }
    free(p);
    return G_SOURCE_REMOVE;
}

void bf_media_progress(uint32_t playing, uint64_t position_ms, uint32_t volume, uint32_t seeked) {
    Progress *p = malloc(sizeof(*p));
    if (!p) return;
    *p = (Progress){ (int64_t)position_ms * 1000, volume / 100.0, playing != 0, seeked != 0 };
    on_glib(run_progress, p);
}

static gboolean run_hide(gpointer data) {
    (void)data;
    if (g_bus) {
        g_dbus_connection_unregister_object(g_bus, g_root_object);
        g_dbus_connection_unregister_object(g_bus, g_player_object);
        g_bus = NULL;
    }
    if (g_bus_name) g_bus_unown_name(g_bus_name);
    g_bus_name = 0;
    free_media_text(&g_media);
    g_media = (Media){ 0 };
    return G_SOURCE_REMOVE;
}

void bf_media_hide(void) { on_glib(run_hide, NULL); }

// discovery

#define DISCOVERY_PORT 7359
#define DISCOVERY_MS   3000
#define MAX_REPLIES    64

static atomic_bool g_discovering;

static void ask(int fd, struct in_addr to) {
    static const char question[] = "Who is JellyfinServer?";
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(DISCOVERY_PORT), .sin_addr = to };
    (void)!sendto(fd, question, sizeof(question) - 1, 0, (struct sockaddr *)&addr, sizeof(addr));
}

static void ask_every_network(int fd) {
    ask(fd, (struct in_addr){ htonl(INADDR_LOOPBACK) });
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
        if ((i->ifa_flags & IFF_BROADCAST) && i->ifa_broadaddr) ask(fd, ((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr);
    }
    freeifaddrs(list);
}

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void *discover_main(void *arg) {
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
        ask_every_network(fd);
        int64_t deadline = now_ms() + DISCOVERY_MS, left;
        int replies = 0;
        while (replies < MAX_REPLIES && (left = deadline - now_ms()) > 0) {
            struct pollfd p = { .fd = fd, .events = POLLIN };
            if (poll(&p, 1, (int)left) <= 0) continue;
            char reply[4096];
            ssize_t n = recv(fd, reply, sizeof(reply), 0);
            if (n <= 0) continue;
            replies++;
            bf_queue_push_copy(BF_EVENT_SERVER, 0, 1, reply, (size_t)n);
        }
        close(fd);
    }
    atomic_store(&g_discovering, false);
    bf_queue_push_copy(BF_EVENT_SERVER, 0, 0, NULL, 0);
    return NULL;
}

void bf_discover(void) {
    if (atomic_exchange(&g_discovering, true)) return;
    pthread_t thread;
    if (pthread_create(&thread, NULL, discover_main, NULL) == 0) pthread_detach(thread);
    else {
        atomic_store(&g_discovering, false);
        bf_queue_push_copy(BF_EVENT_SERVER, 0, 0, NULL, 0);
    }
}
