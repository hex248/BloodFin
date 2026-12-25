// one thread that draws mpv's frames through its render api, for systems where we own the target.
#pragma once
#include <mpv/render.h>
#include "os.h"

typedef struct {
    // these run on the render thread. `open` makes the graphics context current and creates `*out`.
    bool (*open)(void *target, mpv_handle *mpv, mpv_render_context **out);
    // waits until the screen is ready for another frame.
    void (*wait)(void *target);
    void (*draw)(void *target, mpv_render_context *render, uint32_t w_pt, uint32_t h_pt, double scale);
    void (*close)(void *target);
} BfRenderTarget;

typedef struct {
    const BfRenderTarget *ops;
    void                 *target;
    mpv_handle           *mpv;
    mpv_render_context   *render;
    BfThread thread;
    bool     started;
    BfMutex  mu;
    BfCond   wake;
    // guarded by mu.
    bool     quit, dirty, ready, failed;
    uint32_t w_pt, h_pt;
    double   scale;
} BfRenderer;

void bf_renderer_init(BfRenderer *r, const BfRenderTarget *ops, void *target, uint32_t w_pt, uint32_t h_pt, double scale);
bool bf_renderer_start(BfRenderer *r, mpv_handle *mpv);
void bf_renderer_stop(BfRenderer *r);
void bf_renderer_drop(BfRenderer *r);
void bf_renderer_resize(BfRenderer *r, uint32_t w_pt, uint32_t h_pt, double scale);
bool bf_renderer_quitting(BfRenderer *r);
