// where the picture goes. each system shows it below the window's own drawing in its own way.
#pragma once
#include <mpv/client.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct BfVideo BfVideo;

// attaches to the window. NULL when it can't show video.
BfVideo *bf_video_open(uint64_t host, uint32_t w_pt, uint32_t h_pt);
// sets mpv's video options, before it is initialized.
bool     bf_video_configure(BfVideo *v, mpv_handle *mpv);
// starts drawing, once mpv is initialized.
bool     bf_video_start(BfVideo *v, mpv_handle *mpv);
// stops drawing. must come before mpv is destroyed.
void     bf_video_stop(BfVideo *v);
// detaches from the window. comes after mpv is destroyed.
void     bf_video_close(BfVideo *v);
void     bf_video_resize(BfVideo *v, uint64_t host, uint32_t w_pt, uint32_t h_pt);
void     bf_video_keep_awake(BfVideo *v, bool awake);
void     bf_video_hide_cursor(uint64_t host, bool hidden);
// for windows that can't hold a layer below their own: lends the newest frame as rgba, which stays
// valid until the next call. answers its byte length, 0 when there is nothing new.
size_t   bf_video_frame(BfVideo *v, const uint8_t **pixels, uint32_t *w, uint32_t *h);
// true when frames have to be fetched with bf_video_frame.
bool     bf_video_is_copied(const BfVideo *v);
