// libmpv playback below the window's own drawing.
#pragma once
#include <stddef.h>
#include <stdint.h>

// indices into the array bf_player_state fills.
enum {
    BF_PLAYER_STATUS,      // BF_STATUS_*
    BF_PLAYER_POSITION_MS,
    BF_PLAYER_DURATION_MS,
    BF_PLAYER_PAUSED,
    BF_PLAYER_BUFFERING,
    BF_PLAYER_VOLUME,
    BF_PLAYER_MUTED,
    BF_PLAYER_CACHED_MS,   // position the demuxer has read up to
    BF_PLAYER_LOAD,        // the load the status belongs to
    BF_PLAYER_FIELDS,
};

enum { BF_STATUS_IDLE, BF_STATUS_LOADING, BF_STATUS_PLAYING, BF_STATUS_ENDED, BF_STATUS_FAILED };

// one player at a time. answers 0 on success, or a BF_OPEN_* reason.
enum { BF_OPEN_OK, BF_OPEN_GRAPHICS, BF_OPEN_MPV, BF_OPEN_BUSY };
uint32_t bf_player_open(uint64_t host, uint32_t w_pt, uint32_t h_pt);
void     bf_player_close(void);
void     bf_player_resize(uint64_t host, uint32_t w_pt, uint32_t h_pt);
// stops the screen from blanking while video plays.
void     bf_player_keep_awake(uint32_t awake);
// hides the mouse pointer while it is over the window.
void     bf_player_hide_cursor(uint64_t host, uint32_t hidden);
// 1 when the window has to draw the video itself, as an image it gets from bf_player_present.
uint32_t bf_player_copies(void);
// puts the newest frame in the window's image `image`, or in a new one for 0. answers the image, or
// 0 when there is no new frame.
uint32_t bf_player_present(uint64_t host, uint32_t image);
// readable when bf_player_state has something new. the same descriptor for the whole process.
int32_t  bf_player_fd(void);
void     bf_player_state(int64_t *out, size_t len);
// strings are utf-8 without a terminator. answers the number of the new load, 0 on failure.
uint32_t bf_player_load(const uint8_t *url, size_t url_len, const uint8_t *auth, size_t auth_len,
                        const uint8_t *title, size_t title_len, uint64_t start_ms);
// goes to an exact place in what is playing.
void     bf_player_seek(uint64_t ms);
// nul-separated mpv command words.
uint32_t bf_player_command(const uint8_t *words, size_t len);
uint32_t bf_player_set(const uint8_t *name, size_t name_len, const uint8_t *value, size_t value_len);
// copies a property as text; answers its full length, 0 when unavailable.
size_t   bf_player_get(const uint8_t *name, size_t name_len, uint8_t *out, size_t cap);
