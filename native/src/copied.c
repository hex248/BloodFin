#include "copied.h"

#include <math.h>
#include <stdlib.h>

// copying more than this every frame costs more than the extra sharpness is worth.
#define MAX_PIXELS (1920.0 * 1080.0)
#define ALIGN      64

typedef struct {
    uint8_t *pixels;
    size_t   cap;
    uint32_t w, h;
} Frame;

struct BfCopied {
    BfMutex mu;
    // drawn to by the render thread, waiting to be shown, and lent to the ui. `fresh` and swaps of
    // `waiting` are guarded by mu.
    Frame drawing, waiting, lent;
    bool  fresh;
};

static bool fit(Frame *f, uint32_t w, uint32_t h) {
    size_t need = (size_t)w * h * 4;
    if (need > f->cap) {
        free(f->pixels);
        f->pixels = aligned_alloc(ALIGN, need + (ALIGN - need % ALIGN) % ALIGN);
        f->cap = f->pixels ? need : 0;
    }
    f->w = w;
    f->h = h;
    return f->pixels != NULL;
}

static bool copied_open(void *target, mpv_handle *mpv, mpv_render_context **out) {
    (void)target;
    mpv_render_param params[] = { { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_SW }, { 0 } };
    return mpv_render_context_create(out, mpv, params) >= 0;
}

static void copied_draw(void *target, mpv_render_context *render, uint32_t w_pt, uint32_t h_pt, double scale) {
    BfCopied *c = target;
    double shrink = fmin(scale, sqrt(MAX_PIXELS / ((double)w_pt * h_pt)));
    // rows of whole cache lines, which mpv's converter is quickest with.
    uint32_t w = ((uint32_t)(w_pt * shrink) + 15) / 16 * 16, h = (uint32_t)(h_pt * shrink);
    if (!h) h = 1;
    if (!fit(&c->drawing, w, h)) return;
    int    size[2] = { (int)w, (int)h };
    size_t stride = (size_t)w * 4;
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_SW_SIZE, size },
        { MPV_RENDER_PARAM_SW_FORMAT, "rgb0" },
        { MPV_RENDER_PARAM_SW_STRIDE, &stride },
        { MPV_RENDER_PARAM_SW_POINTER, c->drawing.pixels },
        { 0 },
    };
    if (mpv_render_context_render(render, params) < 0) return;
    // mpv leaves the fourth byte undefined, and the window reads it as opacity.
    for (size_t i = 3; i < stride * h; i += 4) c->drawing.pixels[i] = 255;
    bf_lock(&c->mu);
    Frame done = c->drawing;
    c->drawing = c->waiting;
    c->waiting = done;
    c->fresh = true;
    bf_unlock(&c->mu);
    mpv_render_context_report_swap(render);
    bf_signal_raise(BF_SIGNAL_PLAYER);
}

static void copied_close(void *target) { (void)target; }

const BfRenderTarget bf_copied_target = { copied_open, NULL, copied_draw, copied_close };

BfCopied *bf_copied_new(void) {
    BfCopied *c = calloc(1, sizeof(*c));
    if (c) bf_mutex_init(&c->mu);
    return c;
}

void bf_copied_free(BfCopied *c) {
    free(c->drawing.pixels);
    free(c->waiting.pixels);
    free(c->lent.pixels);
    bf_mutex_drop(&c->mu);
    free(c);
}

size_t bf_copied_take(BfCopied *c, const uint8_t **pixels, uint32_t *w, uint32_t *h) {
    bf_lock(&c->mu);
    bool fresh = c->fresh;
    if (fresh) {
        Frame next = c->waiting;
        c->waiting = c->lent;
        c->lent = next;
        c->fresh = false;
    }
    bf_unlock(&c->mu);
    if (!fresh) return 0;
    *pixels = c->lent.pixels;
    *w = c->lent.w;
    *h = c->lent.h;
    return (size_t)c->lent.w * c->lent.h * 4;
}
