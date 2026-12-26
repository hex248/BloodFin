#include "player.h"
#include "os.h"
#include "queue.h"
#include "video.h"

#include <ctype.h>
#include <locale.h>
#include <mpv/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the toolkit's own upload, which replaces image `image`, or makes one for 0.
uint64_t blood_ui_image(uint64_t host, uint64_t image, const uint8_t *rgba, uint64_t rgba_len, uint64_t w, uint64_t h);

typedef struct {
    BfVideo    *video;
    mpv_handle *mpv;
    BfThread    event_thread;
    bool        event_started, video_started;
    bool        converted; // the newest load is a stream the server converts. ui thread only.

    BfMutex mu;
    // guarded by mu.
    bool     quit;
    int64_t  state[BF_PLAYER_FIELDS];
    uint32_t loads;
    // mpv sends a stop for the file a newer load replaces; only the current entry may end playback.
    int64_t  entry;
    // the entry of the newest load, 0 until mpv has named it.
    int64_t  wanted;
} Player;

static Player *g_player; // owned by the ui thread

int32_t bf_player_fd(void) { return bf_signal_fd(BF_SIGNAL_PLAYER); }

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

static bool mentions(const char *text, const char *lower) {
    for (; *text; text++) {
        size_t i = 0;
        while (lower[i] && tolower((unsigned char)text[i]) == lower[i]) i++;
        if (!lower[i]) return true;
    }
    return false;
}

// prints a message without the queries of its urls and without headers, which can hold the access token.
static void print_log(const mpv_event_log_message *log) {
    if (mentions(log->text, "authorization") || mentions(log->text, "token=")) return;
    fprintf(stderr, "mpv %s: ", log->prefix);
    for (const char *c = log->text; *c; c++) {
        fputc(*c, stderr);
        if (*c == '?') while (c[1] && !strchr(" \n'\"", c[1])) c++;
    }
}

static BF_THREAD event_main(void *arg) {
    Player *p = arg;
    for (;;) {
        mpv_event *event = mpv_wait_event(p->mpv, -1);
        if (event->event_id == MPV_EVENT_SHUTDOWN) return BF_THREAD_END;
        bool changed = false;
        bf_lock(&p->mu);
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
        bf_unlock(&p->mu);
        if (event->event_id == MPV_EVENT_LOG_MESSAGE) {
            mpv_event_log_message *log = event->data;
            print_log(log);
        }
        if (quit) return BF_THREAD_END;
        if (changed) bf_signal_raise(BF_SIGNAL_PLAYER);
    }
}

// lifecycle

static bool create_mpv(Player *p) {
    // mpv refuses to start under a locale that writes decimals with a comma.
    setlocale(LC_NUMERIC, "C");
    p->mpv = mpv_create();
    if (!p->mpv) return false;
    static const char *const options[][2] = {
        { "ytdl", "no" }, { "osc", "no" }, { "osd-level", "0" },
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
    if (bf_ca_file() && mpv_set_option_string(p->mpv, "tls-ca-file", bf_ca_file()) < 0) return false;
    if (!bf_video_configure(p->video, p->mpv) || mpv_initialize(p->mpv) < 0) return false;
    observe(p->mpv);
    return true;
}

static void destroy_player(Player *p) {
    bf_lock(&p->mu);
    p->quit = true;
    bf_unlock(&p->mu);
    if (p->event_started) {
        mpv_wakeup(p->mpv);
        bf_thread_join(p->event_thread);
    }
    if (p->video_started) bf_video_stop(p->video);
    if (p->mpv) mpv_terminate_destroy(p->mpv);
    if (p->video) bf_video_close(p->video);
    bf_mutex_drop(&p->mu);
    free(p);
}

uint32_t bf_player_open(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    if (g_player) return BF_OPEN_BUSY;
    Player *p = calloc(1, sizeof(*p));
    if (!p) return BF_OPEN_MPV;
    bf_mutex_init(&p->mu);
    uint32_t reason = BF_OPEN_GRAPHICS;
    p->video = bf_video_open(host, w_pt, h_pt);
    if (!p->video) goto fail;
    reason = BF_OPEN_MPV;
    if (!create_mpv(p)) goto fail;
    reason = BF_OPEN_GRAPHICS;
    p->video_started = true;
    if (!bf_video_start(p->video, p->mpv)) goto fail;
    if (!bf_thread_start(&p->event_thread, event_main, p)) goto fail;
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
    bf_signal_clear(BF_SIGNAL_PLAYER);
}

void bf_player_resize(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    if (g_player && w_pt && h_pt) bf_video_resize(g_player->video, host, w_pt, h_pt);
}

void bf_player_hide_cursor(uint64_t host, uint32_t hidden) { bf_video_hide_cursor(host, hidden != 0); }

void bf_player_keep_awake(uint32_t awake) {
    if (g_player) bf_video_keep_awake(g_player->video, awake != 0);
}

uint32_t bf_player_copies(void) { return g_player && bf_video_is_copied(g_player->video); }

uint32_t bf_player_present(uint64_t host, uint32_t image) {
    const uint8_t *pixels;
    uint32_t w, h;
    size_t len = g_player ? bf_video_frame(g_player->video, &pixels, &w, &h) : 0;
    return len ? (uint32_t)blood_ui_image(host, image, pixels, len, w, h) : 0;
}

void bf_player_state(int64_t *out, size_t len) {
    bf_signal_clear(BF_SIGNAL_PLAYER);
    memset(out, 0, len * sizeof(*out));
    Player *p = g_player;
    if (!p) return;
    bf_lock(&p->mu);
    memcpy(out, p->state, (len < BF_PLAYER_FIELDS ? len : BF_PLAYER_FIELDS) * sizeof(*out));
    bf_unlock(&p->mu);
}

// converted streams are HLS, which mpv can't seek to the very start of: the seek fails, and playback
// goes on from wherever the download had got to.
enum { HLS_FIRST_MS = 100 };

// mpv 0.34 and older come with an ffmpeg that lands on the first keyframe after the place it was
// asked for. asking for an earlier one leaves mpv to skip the rest. longer than keyframes are apart.
#if MPV_CLIENT_API_VERSION < MPV_MAKE_VERSION(2, 0)
enum { HLS_LEAD_MS = 12000 };
#else
enum { HLS_LEAD_MS = 0 };
#endif

static void seconds_text(char out[32], uint64_t ms) { snprintf(out, 32, "%llu.%03u", (unsigned long long)(ms / 1000), (unsigned)(ms % 1000)); }

// how much earlier than `ms` mpv has the file read from.
static void set_lead(Player *p, uint64_t ms) {
    if (!HLS_LEAD_MS) return;
    uint64_t lead = !p->converted ? 0 : ms < HLS_FIRST_MS + HLS_LEAD_MS ? ms - HLS_FIRST_MS : HLS_LEAD_MS;
    char text[32];
    seconds_text(text, lead);
    mpv_set_property_string(p->mpv, "hr-seek-demuxer-offset", text);
}

void bf_player_seek(uint64_t ms) {
    Player *p = g_player;
    if (!p) return;
    if (p->converted && ms < HLS_FIRST_MS) ms = HLS_FIRST_MS;
    set_lead(p, ms);
    char to[32];
    seconds_text(to, ms);
    const char *command[] = { "seek", to, "absolute", NULL };
    mpv_command_async(p->mpv, 0, command);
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
        p->converted = strstr(url_text, ".m3u8") != NULL;
        // showing a few seconds twice is better than leaving them out.
        if (p->converted && start_ms < HLS_FIRST_MS + HLS_LEAD_MS) start_ms = 0;
        char start[32] = "none";
        if (start_ms) {
            set_lead(p, start_ms);
            seconds_text(start, start_ms);
        }
        mpv_set_property_string(p->mpv, "start", start);
        int resume = 0;
        mpv_set_property(p->mpv, "pause", MPV_FORMAT_FLAG, &resume);

        bf_lock(&p->mu);
        load = ++p->loads;
        p->wanted = 0;
        p->state[BF_PLAYER_STATUS] = BF_STATUS_LOADING;
        p->state[BF_PLAYER_LOAD] = load;
        p->state[BF_PLAYER_POSITION_MS] = (int64_t)start_ms;
        p->state[BF_PLAYER_DURATION_MS] = 0;
        p->state[BF_PLAYER_CACHED_MS] = 0;
        bf_unlock(&p->mu);
        const char *command[] = { "loadfile", url_text, "replace", NULL };
        if (mpv_command_async(p->mpv, load, command) < 0) load = 0;
    }
    if (auth_text) bf_wipe(auth_text, auth_len);
    if (url_text) bf_wipe(url_text, url_len);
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
