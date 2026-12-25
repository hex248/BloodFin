// a layer between the window's backing and the toolkit's own metal layer, fed with iosurfaces that mpv
// draws into through opengl.
#include "desktop.h"
#include "render.h"
#include "video.h"

#define GL_SILENCE_DEPRECATION
#import <AppKit/AppKit.h>
#import <IOSurface/IOSurface.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/CGLIOSurface.h>
#import <OpenGL/gl3.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <mpv/render_gl.h>

void *blood_mac_nswindow(uint64_t host);

#define SURFACES 3

typedef struct {
    IOSurfaceRef surface;
    GLuint       texture, buffer;
} Target;

struct BfVideo {
    BfRenderer    renderer;
    CALayer      *layer;
    CGLContextObj gl;
    Target        targets[SURFACES];
    int           w, h, next;
};

static bool g_cursor_hidden;

static void drop_targets(BfVideo *v) {
    for (int i = 0; i < SURFACES; i++) {
        Target *t = &v->targets[i];
        if (t->buffer) glDeleteFramebuffers(1, &t->buffer);
        if (t->texture) glDeleteTextures(1, &t->texture);
        if (t->surface) CFRelease(t->surface);
        *t = (Target){ 0 };
    }
}

static bool make_targets(BfVideo *v, int w, int h) {
    drop_targets(v);
    v->w = v->h = 0;
    NSDictionary *shape = @{
        (id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h), (id)kIOSurfaceBytesPerElement: @4,
        (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA'),
    };
    for (int i = 0; i < SURFACES; i++) {
        Target *t = &v->targets[i];
        t->surface = IOSurfaceCreate((__bridge CFDictionaryRef)shape);
        if (!t->surface) return false;
        glGenTextures(1, &t->texture);
        glBindTexture(GL_TEXTURE_RECTANGLE, t->texture);
        if (CGLTexImageIOSurface2D(v->gl, GL_TEXTURE_RECTANGLE, GL_RGBA8, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, t->surface, 0) != kCGLNoError) return false;
        glGenFramebuffers(1, &t->buffer);
        glBindFramebuffer(GL_FRAMEBUFFER, t->buffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, t->texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
    }
    v->w = w;
    v->h = h;
    return true;
}

static void *gl_address(void *ctx, const char *name) {
    (void)ctx;
    static void *library;
    if (!library) library = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_LOCAL);
    return library ? dlsym(library, name) : NULL;
}

static bool mac_open(void *target, mpv_handle *mpv, mpv_render_context **out) {
    BfVideo *v = target;
    const CGLPixelFormatAttribute hardware[] = {
        kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core, kCGLPFAAccelerated,
        kCGLPFAAllowOfflineRenderers, kCGLPFASupportsAutomaticGraphicsSwitching, 0,
    };
    // virtual machines have no accelerated renderer.
    const CGLPixelFormatAttribute any[] = { kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core, 0 };
    CGLPixelFormatObj format = NULL;
    GLint count = 0;
    if ((CGLChoosePixelFormat(hardware, &format, &count) != kCGLNoError || !format)
        && (CGLChoosePixelFormat(any, &format, &count) != kCGLNoError || !format)) return false;
    CGLError error = CGLCreateContext(format, NULL, &v->gl);
    CGLDestroyPixelFormat(format);
    if (error != kCGLNoError || CGLSetCurrentContext(v->gl) != kCGLNoError) return false;
    mpv_opengl_init_params gl = { .get_proc_address = gl_address };
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_OPENGL },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl },
        { 0 },
    };
    return mpv_render_context_create(out, mpv, params) >= 0;
}

static void mac_draw(void *target, mpv_render_context *render, uint32_t w_pt, uint32_t h_pt, double scale) {
    BfVideo *v = target;
    int w = (int)lround(w_pt * scale), h = (int)lround(h_pt * scale);
    if ((w != v->w || h != v->h) && !make_targets(v, w, h)) return;
    // the window server may still be reading the last ones.
    Target *t = &v->targets[v->next];
    for (int i = 0; i < SURFACES && IOSurfaceIsInUse(t->surface); i++) {
        v->next = (v->next + 1) % SURFACES;
        t = &v->targets[v->next];
    }
    v->next = (v->next + 1) % SURFACES;
    mpv_opengl_fbo fbo = { .fbo = (int)t->buffer, .w = w, .h = h };
    // surfaces start at the top, as opengl's buffers would if they were not upside down.
    int flip = 0;
    mpv_render_param params[] = { { MPV_RENDER_PARAM_OPENGL_FBO, &fbo }, { MPV_RENDER_PARAM_FLIP_Y, &flip }, { 0 } };
    mpv_render_context_render(render, params);
    glFlush();
    @autoreleasepool {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        v->layer.contents = (__bridge id)t->surface;
        [CATransaction commit];
    }
    mpv_render_context_report_swap(render);
}

static void mac_close(void *target) {
    BfVideo *v = target;
    if (!v->gl) return;
    drop_targets(v);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(v->gl);
    v->gl = NULL;
}

static const BfRenderTarget mac_target = { mac_open, NULL, mac_draw, mac_close };

static double window_scale(uint64_t host) {
    NSWindow *window = (__bridge NSWindow *)blood_mac_nswindow(host);
    return window ? window.backingScaleFactor : 0;
}

BfVideo *bf_video_open(uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    @autoreleasepool {
        NSView *root = ((__bridge NSWindow *)blood_mac_nswindow(host)).contentView;
        // the toolkit's metal view is the first one backed by a metal layer; the one below it is opaque.
        NSView *backing = nil;
        for (NSView *view in root.subviews) {
            if ([view.layer isKindOfClass:[CAMetalLayer class]]) break;
            backing = view;
        }
        if (!backing.layer) return NULL;
        BfVideo *v = calloc(1, sizeof(*v));
        if (!v) return NULL;
        CALayer *layer = [CALayer layer];
        layer.frame = backing.layer.bounds;
        layer.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
        layer.contentsGravity = kCAGravityResize;
        layer.backgroundColor = NSColor.blackColor.CGColor;
        layer.opaque = YES;
        layer.actions = @{ @"contents": NSNull.null, @"bounds": NSNull.null, @"position": NSNull.null };
        [backing.layer addSublayer:layer];
        v->layer = layer;
        bf_renderer_init(&v->renderer, &mac_target, v, w_pt, h_pt, window_scale(host));
        return v;
    }
}

bool bf_video_configure(BfVideo *v, mpv_handle *mpv) {
    (void)v;
    return mpv_set_option_string(mpv, "vo", "libmpv") >= 0 && mpv_set_option_string(mpv, "hwdec", "auto-safe") >= 0;
}

bool bf_video_start(BfVideo *v, mpv_handle *mpv) { return bf_renderer_start(&v->renderer, mpv); }
void bf_video_stop(BfVideo *v) { bf_renderer_stop(&v->renderer); }

void bf_video_close(BfVideo *v) {
    bf_desktop_keep_awake(false);
    bf_renderer_drop(&v->renderer);
    [v->layer removeFromSuperlayer];
    v->layer = nil;
    free(v);
}

void bf_video_resize(BfVideo *v, uint64_t host, uint32_t w_pt, uint32_t h_pt) {
    double scale = window_scale(host);
    if (scale > 0) bf_renderer_resize(&v->renderer, w_pt, h_pt, scale);
}

void bf_video_keep_awake(BfVideo *v, bool awake) {
    (void)v;
    bf_desktop_keep_awake(awake);
}

// appkit counts these, so every hide needs exactly one unhide.
void bf_video_hide_cursor(uint64_t host, bool hidden) {
    (void)host;
    if (hidden == g_cursor_hidden) return;
    g_cursor_hidden = hidden;
    if (hidden) [NSCursor hide];
    else [NSCursor unhide];
}

bool   bf_video_is_copied(const BfVideo *v) { (void)v; return false; }
size_t bf_video_frame(BfVideo *v, const uint8_t **pixels, uint32_t *w, uint32_t *h) {
    (void)v; (void)pixels; (void)w; (void)h;
    return 0;
}
