#include "render.h"

static void on_update(void *ctx) {
    BfRenderer *r = ctx;
    bf_lock(&r->mu);
    r->dirty = true;
    bf_wake_all(&r->wake);
    bf_unlock(&r->mu);
}

static BF_THREAD render_main(void *arg) {
    BfRenderer *r = arg;
    bool ok = r->ops->open(r->target, r->mpv, &r->render);
    if (ok) mpv_render_context_set_update_callback(r->render, on_update, r);
    bf_lock(&r->mu);
    r->ready = true;
    r->failed = !ok;
    bf_wake_all(&r->wake);
    uint32_t w = 0, h = 0;
    double scale = 0;
    while (ok) {
        while (!r->quit && !r->dirty) bf_wait(&r->wake, &r->mu);
        if (r->quit) break;
        r->dirty = false;
        bool resized = w != r->w_pt || h != r->h_pt || scale != r->scale;
        w = r->w_pt;
        h = r->h_pt;
        scale = r->scale;
        bf_unlock(&r->mu);
        if ((mpv_render_context_update(r->render) & MPV_RENDER_UPDATE_FRAME) || resized) {
            if (r->ops->wait) r->ops->wait(r->target);
            r->ops->draw(r->target, r->render, w, h, scale);
        }
        bf_lock(&r->mu);
    }
    bf_unlock(&r->mu);
    // mpv's own graphics objects must go while their context is current.
    if (r->render) mpv_render_context_free(r->render);
    r->render = NULL;
    r->ops->close(r->target);
    return BF_THREAD_END;
}

void bf_renderer_init(BfRenderer *r, const BfRenderTarget *ops, void *target, uint32_t w_pt, uint32_t h_pt, double scale) {
    *r = (BfRenderer){ .ops = ops, .target = target, .w_pt = w_pt ? w_pt : 1, .h_pt = h_pt ? h_pt : 1, .scale = scale };
    bf_mutex_init(&r->mu);
    bf_cond_init(&r->wake);
}

bool bf_renderer_start(BfRenderer *r, mpv_handle *mpv) {
    r->mpv = mpv;
    if (!bf_thread_start(&r->thread, render_main, r)) return false;
    r->started = true;
    bf_lock(&r->mu);
    while (!r->ready) bf_wait(&r->wake, &r->mu);
    bool failed = r->failed;
    bf_unlock(&r->mu);
    return !failed;
}

void bf_renderer_stop(BfRenderer *r) {
    if (!r->started) return;
    bf_lock(&r->mu);
    r->quit = true;
    bf_wake_all(&r->wake);
    bf_unlock(&r->mu);
    bf_thread_join(r->thread);
    r->started = false;
}

void bf_renderer_drop(BfRenderer *r) {
    bf_cond_drop(&r->wake);
    bf_mutex_drop(&r->mu);
}

void bf_renderer_resize(BfRenderer *r, uint32_t w_pt, uint32_t h_pt, double scale) {
    if (!w_pt || !h_pt) return;
    bf_lock(&r->mu);
    if (r->w_pt != w_pt || r->h_pt != h_pt || r->scale != scale) {
        r->w_pt = w_pt;
        r->h_pt = h_pt;
        r->scale = scale;
        r->dirty = true;
        bf_wake_all(&r->wake);
    }
    bf_unlock(&r->mu);
}

bool bf_renderer_quitting(BfRenderer *r) {
    bf_lock(&r->mu);
    bool quit = r->quit;
    bf_unlock(&r->mu);
    return quit;
}
