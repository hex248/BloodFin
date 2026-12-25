// mpv draws into a child window. the toolkit's own drawing is composed on top of every child, so it
// covers the video wherever it isn't see-through.
#include "desktop.h"
#include "os.h"
#include "video.h"

#include <stdio.h>
#include <stdlib.h>

void *ui_win_hwnd_for_host(uint64_t host);
void  blood_win_hide_cursor(uint64_t host, bool hidden); // from our patch to the toolkit

struct BfVideo { HWND window; };

static void fill(HWND window) {
    RECT r;
    if (GetClientRect(GetParent(window), &r)) SetWindowPos(window, HWND_BOTTOM, 0, 0, r.right, r.bottom, SWP_NOACTIVATE);
}

BfVideo *bf_video_open(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    (void)w_pt; (void)h_pt;
    HWND parent = ui_win_hwnd_for_host(host);
    if (!parent) return NULL;
    static ATOM class_atom;
    if (!class_atom) {
        WNDCLASSW c = { .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"BloodFinVideo",
                        .hbrBackground = GetStockObject(BLACK_BRUSH) };
        class_atom = RegisterClassW(&c);
        if (!class_atom) return NULL;
    }
    BfVideo *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    // disabled, so every click and key still goes to the window itself.
    v->window = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"BloodFinVideo", L"", WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                0, 0, 1, 1, parent, NULL, GetModuleHandleW(NULL), NULL);
    if (!v->window) {
        free(v);
        return NULL;
    }
    fill(v->window);
    return v;
}

bool bf_video_configure(BfVideo *v, mpv_handle *mpv) {
    char window[24];
    snprintf(window, sizeof(window), "%lld", (long long)(intptr_t)v->window);
    return mpv_set_option_string(mpv, "wid", window) >= 0 && mpv_set_option_string(mpv, "vo", "gpu-next,gpu") >= 0
        && mpv_set_option_string(mpv, "hwdec", "auto-safe") >= 0 && mpv_set_option_string(mpv, "force-window", "yes") >= 0
        && mpv_set_option_string(mpv, "input-cursor", "no") >= 0 && mpv_set_option_string(mpv, "cursor-autohide", "no") >= 0
        // the system's playback controls and the screensaver are ours to manage.
        && mpv_set_option_string(mpv, "stop-screensaver", "no") >= 0 && mpv_set_option_string(mpv, "input-media-keys", "no") >= 0;
}

bool bf_video_start(BfVideo *v, mpv_handle *mpv) { (void)v; (void)mpv; return true; }
void bf_video_stop(BfVideo *v) { (void)v; }

void bf_video_close(BfVideo *v) {
    bf_desktop_keep_awake(false);
    DestroyWindow(v->window);
    free(v);
}

void bf_video_resize(BfVideo *v, uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    (void)host; (void)w_pt; (void)h_pt;
    RECT now, want;
    if (GetClientRect(v->window, &now) && GetClientRect(GetParent(v->window), &want) && !EqualRect(&now, &want)) fill(v->window);
}

void bf_video_keep_awake(BfVideo *v, bool awake) {
    (void)v;
    bf_desktop_keep_awake(awake);
}

void   bf_video_hide_cursor(uint64_t host, bool hidden) { blood_win_hide_cursor(host, hidden); }
bool   bf_video_is_copied(const BfVideo *v) { (void)v; return false; }
size_t bf_video_frame(BfVideo *v, const uint8_t **pixels, uint32_t *w, uint32_t *h) {
    (void)v; (void)pixels; (void)w; (void)h;
    return 0;
}
