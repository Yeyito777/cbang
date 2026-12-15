/* gpu.c: the GPU as a floor device. See gpu_dispatch.h for device selection.
 * This translation unit also supplies the optional WebGPU backend.
 *
 * A program gets shaders (WGSL text), buffers, textures, render and compute
 * pipelines, and draw calls. Everything is named by integer handles that are
 * checked on every use. wgpu-native does the real validation and talks to the
 * machine's own API (Metal, Vulkan, Direct3D 12): a bad shader or a mismatched
 * draw becomes an Error with a message, never a crash.
 *
 * A frame is drawn into the canvas, a texture the size the program chose.
 * With a window there are two, taking turns: the finished one is shown by
 * drawing it onto the window's surface while the next is drawn into the other,
 * entirely on the GPU. Without one, or for `cbang shot`, it is copied back on
 * request. A tick never waits for the GPU: if two frames are still unfinished,
 * starting another returns Busy. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include <math.h>
#include <pthread.h>
#include <time.h>

static char gpu_msg[1024] = "";

static void set_msg(const char *text, size_t n) {
    if (n >= sizeof gpu_msg) n = sizeof gpu_msg - 1;
    memcpy(gpu_msg, text, n);
    gpu_msg[n] = 0;
}

static int fail(int code, const char *why) {
    set_msg(why, strlen(why));
    return code;
}

/* copies the text of the last GPU error into dst; returns its length */
static int32_t g_message(CbCtx *c, CbSlice dst) {
    (void)c;
    size_t n = strlen(gpu_msg);
    if (n > dst.n) n = dst.n;
    memcpy(dst.p, gpu_msg, n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}

static int window_w, window_h;      /* the window in physical pixels, told to us by the floor */
static void compat_gpu_window_size(int w, int h) {
    __atomic_store_n(&window_w, w, __ATOMIC_RELAXED);
    __atomic_store_n(&window_h, h, __ATOMIC_RELAXED);
}

#ifndef CB_GPU

/* built without wgpu: the device is simply absent */
static int no_gpu(void) { return fail(CB_E_NOGPU, "this cbang was built without GPU support"); }
static int32_t g_ok(CbCtx *c) { (void)c; return 0; }
static int32_t g_width(CbCtx *c) { (void)c; return 0; }
static int32_t g_height(CbCtx *c) { (void)c; return 0; }
static int g_resize(CbCtx *c, int32_t w, int32_t h) { (void)c; (void)w; (void)h; return no_gpu(); }
static int g_shader(CbCtx *c, CbSlice s, int32_t *o) { (void)c; (void)s; (void)o; return no_gpu(); }
static int g_buffer(CbCtx *c, int32_t n, int32_t k, int32_t *o) { (void)c; (void)n; (void)k; (void)o; return no_gpu(); }
static int g_write(CbCtx *c, int32_t b, int32_t off, CbSlice d) { (void)c; (void)b; (void)off; (void)d; return no_gpu(); }
static int g_texture(CbCtx *c, int32_t w, int32_t h, int32_t f, int32_t *o) { (void)c; (void)w; (void)h; (void)f; (void)o; return no_gpu(); }
static int g_texture_with(CbCtx *c, int32_t w, int32_t h, int32_t f, int32_t fl, int32_t *o) { (void)c; (void)w; (void)h; (void)f; (void)fl; (void)o; return no_gpu(); }
static int g_texture_write(CbCtx *c, int32_t t, CbSlice d) { (void)c; (void)t; (void)d; return no_gpu(); }
static int g_texture_write_rect(CbCtx *c, int32_t t, int32_t x, int32_t y, int32_t w, int32_t h, CbSlice d) { (void)c; (void)t; (void)x; (void)y; (void)w; (void)h; (void)d; return no_gpu(); }
static int g_texture_write_bytes(CbCtx *c, int32_t t, CbSlice d) { (void)c; (void)t; (void)d; return no_gpu(); }
static int g_texture_write_floats(CbCtx *c, int32_t t, CbSlice d) { (void)c; (void)t; (void)d; return no_gpu(); }
static int g_pipeline(CbCtx *c, int32_t s, CbSlice a, int32_t f, int32_t *o) { (void)c; (void)s; (void)a; (void)f; (void)o; return no_gpu(); }
static int g_pipeline_with(CbCtx *c, int32_t s, CbSlice a, int32_t *o) { (void)c; (void)s; (void)a; (void)o; return no_gpu(); }
static int g_bind(CbCtx *c, int32_t p, CbSlice r, int32_t *o) { (void)c; (void)p; (void)r; (void)o; return no_gpu(); }
static int g_begin(CbCtx *c, int32_t t, int32_t col) { (void)c; (void)t; (void)col; return no_gpu(); }
static int g_resume(CbCtx *c, int32_t t) { (void)c; (void)t; return no_gpu(); }
static int g_begin_depth(CbCtx *c, int32_t t, int32_t d, int32_t col) { (void)c; (void)t; (void)d; (void)col; return no_gpu(); }
static int g_resume_depth(CbCtx *c, int32_t t, int32_t d) { (void)c; (void)t; (void)d; return no_gpu(); }
static int g_begin_targets(CbCtx *c, CbSlice t, int32_t d, int32_t col) { (void)c; (void)t; (void)d; (void)col; return no_gpu(); }
static int g_draw(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t f, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)f; (void)n; return no_gpu(); }
static int g_draw_indexed(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t f, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)f; (void)n; return no_gpu(); }
static int g_draw_instanced(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t f, int32_t n, int32_t k) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)f; (void)n; (void)k; return no_gpu(); }
static int g_draw_indexed_instanced(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t x, int32_t f, int32_t n, int32_t k) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)x; (void)f; (void)n; (void)k; return no_gpu(); }
static int g_scissor(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) { (void)c; (void)x; (void)y; (void)w; (void)h; return no_gpu(); }
static int g_viewport(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) { (void)c; (void)x; (void)y; (void)w; (void)h; return no_gpu(); }
static int g_end(CbCtx *c) { (void)c; return no_gpu(); }
static int g_compute(CbCtx *c, int32_t s, int32_t *o) { (void)c; (void)s; (void)o; return no_gpu(); }
static int g_run(CbCtx *c, int32_t p, int32_t b, int32_t x, int32_t y, int32_t z) { (void)c; (void)p; (void)b; (void)x; (void)y; (void)z; return no_gpu(); }
static int g_read_request(CbCtx *c, int32_t b) { (void)c; (void)b; return no_gpu(); }
static int32_t g_read(CbCtx *c, int32_t b, int32_t off, CbSlice d) { (void)c; (void)b; (void)off; (void)d; return 0; }
static int g_free(CbCtx *c, int32_t h) { (void)c; (void)h; return no_gpu(); }
static int g_antialias(CbCtx *c, int32_t on) { (void)c; (void)on; return no_gpu(); }
static int32_t g_busy(CbCtx *c) { (void)c; return 0; }
static int32_t g_show(CbCtx *c) { (void)c; return 0; }
static uint64_t compat_gpu_frame_count(void) { return 0; }
static int g_draw_from(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t f, int32_t n, int32_t fi, int32_t k) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)f; (void)n; (void)fi; (void)k; return no_gpu(); }
static int g_draw_indexed_from(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t x, int32_t f, int32_t n, int32_t bv, int32_t fi, int32_t k) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)x; (void)f; (void)n; (void)bv; (void)fi; (void)k; return no_gpu(); }
static int g_draw_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, CbSlice l, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)l; (void)n; return no_gpu(); }
static int g_draw_indexed_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t x, CbSlice l, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)x; (void)l; (void)n; return no_gpu(); }
static int g_texture_array(CbCtx *c, int32_t w, int32_t h, int32_t l, int32_t f, int32_t *o) { (void)c; (void)w; (void)h; (void)l; (void)f; (void)o; return no_gpu(); }
static int g_texture_3d(CbCtx *c, int32_t w, int32_t h, int32_t d, int32_t f, int32_t fl, int32_t *o) { (void)c; (void)w; (void)h; (void)d; (void)f; (void)fl; (void)o; return no_gpu(); }
static int g_texture_write_layer(CbCtx *c, int32_t t, int32_t l, CbSlice d) { (void)c; (void)t; (void)l; (void)d; return no_gpu(); }
static void compat_gpu_tick_end(int patient) { (void)patient; }
static void compat_gpu_restart(void) { }
static void compat_gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) { (void)old_hash; (void)new_hash; (void)text; (void)n; }
static void compat_gpu_set_default_size(int w, int h) { (void)w; (void)h; }
static const uint8_t *compat_gpu_capture(int *w, int *h, int wait_ms) { (void)w; (void)h; (void)wait_ms; return NULL; }
static int compat_gpu_window_attach(int kind, void *a, void *b) { (void)kind; (void)a; (void)b; return 0; }
static int compat_gpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas) { (void)fb; (void)fbw; (void)fbh; (void)show_canvas; return 0; }
static int compat_gpu_window_shown(void) { return 0; }
static void compat_gpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h) { (void)show_canvas; *w = fbw; *h = fbh; }
static void compat_gpu_shutdown(void) { }
static int compat_gpu_resume_devices(DeviceState *d, int load) {
    if (load && d->gpu) return -1;
    for (int i = 1; i < 65536; i++) if (d->resources[i]) return -1;
    return 0;
}
static void compat_gpu_stats(Buf *b) { buf_puts(b, "no GPU support in this build\n"); }

#else

#include "webgpu/webgpu.h"
#include "webgpu/wgpu.h"
#ifdef __APPLE__
#include <objc/message.h>
#include <objc/runtime.h>
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);
#endif

#define MAX_RES 65536
#define MAX_CANVAS 8192
#define MAX_TEXTURE 8192
#define MAX_BUFFER_BYTES (256 * 1024 * 1024)
#define MAX_TOTAL_BYTES ((int64_t)2048 * 1024 * 1024)
#define MAX_DRAW_COUNT (64 * 1024 * 1024)
#define MAX_ATTRS 8
#define MAX_TARGETS 4

/* texture formats a program can ask for; the codes are part of the floor */
enum { F_RGBA8 = 1, F_R8, F_RGBA16F, F_RGBA32F, F_R32F, F_DEPTH, F_COUNT };
static const struct { WGPUTextureFormat fmt; int bytes; int target; } formats[F_COUNT] = {
    { 0, 0, 0 },
    { WGPUTextureFormat_RGBA8Unorm, 4, 1 },
    { WGPUTextureFormat_R8Unorm, 1, 1 },
    { WGPUTextureFormat_RGBA16Float, 8, 1 },
    { WGPUTextureFormat_RGBA32Float, 16, 1 },
    { WGPUTextureFormat_R32Float, 4, 1 },
    { WGPUTextureFormat_Depth32Float, 4, 0 },
};

/* how a pipeline is built: everything gpu_pipeline_with can say */
typedef struct {
    int nv, ni;                         /* per-vertex and per-instance attributes */
    int32_t v[MAX_ATTRS], i[MAX_ATTRS]; /* 1..4 floats, or 11 (u32), 12 (i32) */
    int blend, topo, depth, cull, bias;
    int ntargets;                       /* 0: depth only, no colour is written */
    int32_t targets[MAX_TARGETS];       /* F_ codes */
} PipeDesc;

enum { R_FREE, R_SHADER, R_BUFFER, R_TEXTURE, R_PIPELINE, R_BIND, R_COMPUTE };

typedef struct {
    int kind;
    uint32_t gen;
    int64_t bytes;
    WGPUShaderModule shader;
    char text_hash[33];     /* which text a shader was made from */
    WGPUBuffer buffer;
    int usage;              /* 1 vertex, 2 index, 3 uniform, 4 storage (also usable as vertices) */
    WGPUBuffer staging;     /* a copy on its way back to the CPU */
    uint8_t *cpu;           /* the last copy that arrived */
    int read_state;         /* 1 while a copy is on its way */
    int have_cpu;
    WGPUTexture texture;
    WGPUTextureView view;
    WGPUSampler sampler;
    int w, h, format, mips;
    WGPUTexture smooth;         /* antialiased: drawing goes here, four samples a pixel, and is averaged into `texture` */
    WGPUTextureView smooth_view;
    int samples, cube, layers;
    int vol;                    /* a 3D texture: how deep it is (0 for every other kind) */
    WGPURenderPipeline pipeline;
    WGPURenderPipeline variant[4];  /* the same pipeline for other kinds of pass: +1 depth it does not look at, +2 antialiased */
    WGPUShaderModule made_from;
    PipeDesc *desc;
    WGPUComputePipeline compute;
    int vstride, istride;   /* bytes per vertex and per instance; 0 if the shader takes none */
    WGPUBindGroup bind;
    WGPUBindGroup bind_variant[4];  /* the same set, for each of the pipeline's variants */
    WGPUBindGroupEntry *entries;    /* what the set holds, each kept alive, so the copy can be made later */
    int nentries;
    int bind_pipeline;      /* the pipeline handle a binding set was made for */
    int32_t made_of[32];    /* ... and the buffers and textures it holds: it is only usable while all are alive */
    int nmade;
} Res;

static Res res[MAX_RES];
static int state;           /* 0 not tried, 1 working, -1 unavailable */
static WGPUInstance inst;
static WGPUAdapter adapter;
static WGPUDevice dev;
static WGPUQueue queue;
static int64_t total_bytes;
static int max_layers = 256;
static int uncaptured;      /* an error arrived outside any scope */
static int lost;

/* the canvas: what a pass on the screen draws into */
static pthread_mutex_t canvas_mu = PTHREAD_MUTEX_INITIALIZER;   /* the presenter reads it while the game may replace it */
static WGPUTexture canvas, canvas_depth, front, canvas_smooth;
static WGPUTextureView canvas_view, canvas_depth_view, front_view, canvas_smooth_view;
/* With a window there are two canvases taking turns. `canvas` is the one being
 * drawn into; `front` is the last finished frame, the one the window shows.
 * They change places when a tick that drew ends, so the window never shows a
 * frame the program is halfway through, and nothing is copied. */
static int front_ready;     /* front holds a finished frame */
static int carry;           /* the canvas does not hold the last frame's picture: a pass that keeps what is there must fetch it first */
static int canvas_aa, canvas_made_aa;   /* antialiased: passes on the screen draw four samples a pixel, averaged into the canvas */
static WGPUSurface surface;             /* the window, when frames are shown straight from the GPU */
static int surface_ok;
static int canvas_w = 960, canvas_h = 720, canvas_made_w, canvas_made_h;
static int default_w = 960, default_h = 720;    /* the canvas a program starts with */
static uint32_t canvas_serial;          /* changes whenever the canvas texture is replaced */

static void compat_gpu_set_default_size(int w, int h) {
    if (state || w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return;
    canvas_w = default_w = w;
    canvas_h = default_h = h;
}

/* frames: how many were handed to the GPU, and how many it has finished.
 * The GPU reports from whichever thread happens to be talking to it, so
 * frames_finished is only touched atomically. */
static uint64_t frames_sent, frames_finished, frames_refused, draws, computes;
static int tick_drew;       /* a pass on the screen was handed over during this tick */

static WGPUCommandEncoder enc;
static WGPURenderPassEncoder pass;
static int in_pass, pass_screen, pass_w, pass_h, pass_depth, pass_smooth;
static WGPURenderPipeline set_pipe;     /* what the open pass already has set: setting it again costs time for nothing */
static WGPUBindGroup set_bind;
static WGPUBuffer set_vb, set_nb, set_ib;

/* how long building objects has held up a tick */
static double build_last[3], build_max[3], build_sum[3];
static uint64_t build_n[3];
enum { B_SHADER, B_PIPELINE, B_BIND };

static double ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

static void built(int kind, double t0) {
    double took = ms_now() - t0;
    build_last[kind] = took;
    build_sum[kind] += took;
    build_n[kind]++;
    if (took > build_max[kind]) build_max[kind] = took;
}

static WGPUStringView sv(const char *s) { return (WGPUStringView){ s, strlen(s) }; }

/* the thread that draws the canvas onto the window; its mishaps are not the program's */
static pthread_t presenter;
static int have_presenter;
static uint64_t present_errors;

static void on_uncaptured(WGPUDevice const *d, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)type; (void)u1; (void)u2;
    if (__atomic_load_n(&have_presenter, __ATOMIC_ACQUIRE) && pthread_equal(pthread_self(), presenter)) { __atomic_add_fetch(&present_errors, 1, __ATOMIC_RELAXED); return; }
    uncaptured = 1;
    set_msg(msg.data ? msg.data : "GPU error", msg.data ? msg.length : 9);
}

static void on_lost(WGPUDevice const *d, WGPUDeviceLostReason reason, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)reason; (void)u1; (void)u2;
    if (state != 1) return;         /* our own shutdown */
    lost = 1;
    set_msg(msg.data ? msg.data : "the GPU device was lost", msg.data ? msg.length : 23);
}

static void on_adapter(WGPURequestAdapterStatus st, WGPUAdapter a, WGPUStringView msg, void *u1, void *u2) {
    (void)u1; (void)u2;
    if (st == WGPURequestAdapterStatus_Success) adapter = a;
    else set_msg(msg.data ? msg.data : "no GPU adapter", msg.data ? msg.length : 14);
}

static void on_device(WGPURequestDeviceStatus st, WGPUDevice d, WGPUStringView msg, void *u1, void *u2) {
    (void)u1; (void)u2;
    if (st == WGPURequestDeviceStatus_Success) dev = d;
    else set_msg(msg.data ? msg.data : "no GPU device", msg.data ? msg.length : 13);
}

static void on_log(WGPULogLevel level, WGPUStringView msg, void *u) { (void)level; (void)msg; (void)u; }

static void pump(void) {
    wgpuInstanceProcessEvents(inst);
    if (dev) wgpuDevicePoll(dev, 0, NULL);
}

/* ---- errors: every wgpu call that can be refused runs inside a scope ---- */
static int scope_done, scope_failed;

static void on_scope(WGPUPopErrorScopeStatus st, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)st; (void)u1; (void)u2;
    scope_done = 1;
    if (type == WGPUErrorType_NoError) return;
    scope_failed = 1;
    set_msg(msg.data ? msg.data : "GPU validation error", msg.data ? msg.length : 20);
}

/* The device keeps one stack of scopes for every thread, and popping an empty
 * one aborts. So whoever opens a scope holds this lock until it closes it: the
 * game thread for as long as a pass is open, the presenter while it draws a
 * frame onto the window. Neither ever waits for the display while holding it. */
static pthread_mutex_t scope_mu = PTHREAD_MUTEX_INITIALIZER;
static int scope_depth;         /* the game thread's own nesting */

static void scope_push(void) {
    if (scope_depth++ == 0) pthread_mutex_lock(&scope_mu);
    wgpuDevicePushErrorScope(dev, WGPUErrorFilter_Validation);
}

static void scope_begin(void) {
    scope_push();
    uncaptured = 0;
}

/* returns 1 if anything inside the scope was refused; gpu_msg then says why */
static int scope_end(void) {
    scope_done = scope_failed = 0;
    WGPUPopErrorScopeCallbackInfo info = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_scope };
    wgpuDevicePopErrorScope(dev, info);
    for (int i = 0; !scope_done && i < 200; i++) pump();
    int bad = scope_failed || uncaptured || !scope_done;
    if (--scope_depth == 0) pthread_mutex_unlock(&scope_mu);
    return bad;
}

/* Handing work to the GPU is the one step that cannot be taken back: the GPU
 * library aborts the whole process if anything is wrong with it. So nothing
 * is submitted unless the scope it was put together in came out clean, and
 * (see drop) nothing it could refer to is ever destroyed under it. */
static void hand_over(WGPUCommandBuffer cb) {
    if (!lost) wgpuQueueSubmit(queue, 1, &cb);
}

static WGPUTexture make_texture_full(int w, int h, WGPUTextureFormat fmt, WGPUTextureUsage usage, int mips, int layers, int samples) {
    WGPUTextureDescriptor td = { .usage = usage, .dimension = WGPUTextureDimension_2D, .size = { (uint32_t)w, (uint32_t)h, (uint32_t)layers },
                                 .format = fmt, .mipLevelCount = (uint32_t)mips, .sampleCount = (uint32_t)samples };
    return wgpuDeviceCreateTexture(dev, &td);
}

static WGPUTexture make_texture(int w, int h, WGPUTextureFormat fmt, WGPUTextureUsage usage, int mips) {
    return make_texture_full(w, h, fmt, usage, mips, 1, 1);
}

/* The size is changed under the lock: the presenter reads it there. */
static int make_canvas(int w, int h) {
    if (canvas && canvas_made_w == w && canvas_made_h == h && canvas_made_aa == canvas_aa) return 0;
    scope_begin();
    pthread_mutex_lock(&canvas_mu);
    canvas_w = w;
    canvas_h = h;
    if (canvas_smooth_view) wgpuTextureViewRelease(canvas_smooth_view);
    if (canvas_smooth) wgpuTextureRelease(canvas_smooth);
    canvas_smooth = NULL;
    canvas_smooth_view = NULL;
    if (canvas_view) wgpuTextureViewRelease(canvas_view);
    if (canvas) wgpuTextureRelease(canvas);
    if (canvas_depth_view) wgpuTextureViewRelease(canvas_depth_view);
    if (canvas_depth) wgpuTextureRelease(canvas_depth);
    if (front_view) wgpuTextureViewRelease(front_view);
    if (front) wgpuTextureRelease(front);
    canvas = canvas_depth = front = NULL;
    canvas_view = canvas_depth_view = front_view = NULL;
    front_ready = carry = 0;
    WGPUTextureUsage canvas_use = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
    canvas = make_texture(canvas_w, canvas_h, WGPUTextureFormat_RGBA8Unorm, canvas_use, 1);
    if (canvas) canvas_view = wgpuTextureCreateView(canvas, NULL);
    if (surface) {
        front = make_texture(canvas_w, canvas_h, WGPUTextureFormat_RGBA8Unorm, canvas_use, 1);
        if (front) front_view = wgpuTextureCreateView(front, NULL);
    }
    if (canvas_aa) {
        canvas_smooth = make_texture_full(canvas_w, canvas_h, WGPUTextureFormat_RGBA8Unorm, WGPUTextureUsage_RenderAttachment, 1, 1, 4);
        if (canvas_smooth) canvas_smooth_view = wgpuTextureCreateView(canvas_smooth, NULL);
    }
    int bad = !canvas || !canvas_view || (surface && !front_view) || (canvas_aa && !canvas_smooth_view);
    canvas_made_w = canvas_w;
    canvas_made_h = canvas_h;
    canvas_made_aa = canvas_aa;
    canvas_serial++;
    pthread_mutex_unlock(&canvas_mu);
    return scope_end() || bad ? -1 : 0;
}

/* the screen's own depth buffer, made the first time a pass asks for it */
static WGPUTextureView screen_depth(void) {
    if (!canvas_depth) {
        canvas_depth = make_texture_full(canvas_w, canvas_h, WGPUTextureFormat_Depth32Float, WGPUTextureUsage_RenderAttachment, 1, 1, canvas_aa ? 4 : 1);
        if (canvas_depth) canvas_depth_view = wgpuTextureCreateView(canvas_depth, NULL);
    }
    return canvas_depth_view;
}

static int gpu_start(void) {
    if (lost) return 0;
    if (state) return state == 1;
    state = -1;
    wgpuSetLogCallback(on_log, NULL);
    wgpuSetLogLevel(WGPULogLevel_Off);
    if (!inst) inst = wgpuCreateInstance(NULL);
    if (!inst) { fail(0, "cannot start wgpu"); return 0; }
    WGPURequestAdapterOptions opts = { .powerPreference = WGPUPowerPreference_HighPerformance, .compatibleSurface = surface };
    WGPURequestAdapterCallbackInfo ai = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_adapter };
    wgpuInstanceRequestAdapter(inst, &opts, ai);
    for (int i = 0; !adapter && i < 200; i++) wgpuInstanceProcessEvents(inst);
    if (!adapter) return 0;
    WGPUDeviceDescriptor dd = { 0 };
    /* everything at its standard limit, except array textures, which get as many layers as the machine has (up to 2048) */
    WGPULimits have = WGPU_LIMITS_INIT, want = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(adapter, &have) == WGPUStatus_Success && have.maxTextureArrayLayers > 256 && have.maxTextureArrayLayers != WGPU_LIMIT_U32_UNDEFINED) {
        max_layers = have.maxTextureArrayLayers < 2048 ? (int)have.maxTextureArrayLayers : 2048;
        want.maxTextureArrayLayers = (uint32_t)max_layers;
        dd.requiredLimits = &want;
    }
    dd.uncapturedErrorCallbackInfo.callback = on_uncaptured;
    dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    dd.deviceLostCallbackInfo.callback = on_lost;
    WGPURequestDeviceCallbackInfo di = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_device };
    wgpuAdapterRequestDevice(adapter, &dd, di);
    for (int i = 0; !dev && i < 200; i++) wgpuInstanceProcessEvents(inst);
    if (!dev) return 0;
    queue = wgpuDeviceGetQueue(dev);
    if (make_canvas(canvas_w, canvas_h)) return 0;
    state = 1;
    return 1;
}

#define NEED_GPU() do { if (!gpu_start()) return gpu_msg[0] ? CB_E_NOGPU : fail(CB_E_NOGPU, "no GPU is available"); } while (0)

/* ---- pipelines ---- */
static int attr_bytes(int code) { return code >= 1 && code <= 4 ? code * 4 : (code == 11 || code == 12) ? 4 : 0; }

static WGPUVertexFormat attr_format(int code) {
    static const WGPUVertexFormat f[5] = { 0, WGPUVertexFormat_Float32, WGPUVertexFormat_Float32x2, WGPUVertexFormat_Float32x3, WGPUVertexFormat_Float32x4 };
    return code == 11 ? WGPUVertexFormat_Uint32 : code == 12 ? WGPUVertexFormat_Sint32 : f[code];
}

/* checks a description; NULL if it is fine, else what is wrong */
static const char *desc_problem(const PipeDesc *d) {
    if (d->nv + d->ni > MAX_ATTRS) return "a pipeline takes at most 8 vertex attributes in all";
    for (int i = 0; i < d->nv; i++) if (!attr_bytes(d->v[i])) return "a vertex attribute is 1 to 4 floats, GPU_U32 or GPU_I32";
    for (int i = 0; i < d->ni; i++) if (!attr_bytes(d->i[i])) return "an instance attribute is 1 to 4 floats, GPU_U32 or GPU_I32";
    if (d->blend < 0 || d->blend > 4) return "unknown blend mode";
    if (d->topo < 0 || d->topo > 4) return "unknown topology";
    if (d->depth < 0 || d->depth > 3) return "unknown depth mode";
    if (d->cull < 0 || d->cull > 2) return "unknown cull mode";
    if (d->bias < -1000 || d->bias > 1000) return "the depth bias must be between -1000 and 1000";
    if (d->ntargets < 0 || d->ntargets > MAX_TARGETS) return "a pipeline draws to at most 4 targets";
    if (d->ntargets == 0 && !d->depth) return "a pipeline with no colour target (GPU_NONE) needs a depth test";
    for (int i = 0; i < d->ntargets; i++)
        if (d->targets[i] < 1 || d->targets[i] >= F_COUNT || !formats[d->targets[i]].target) return "a target format must be GPU_RGBA8, GPU_R8, GPU_RGBA16F, GPU_RGBA32F or GPU_R32F";
    return NULL;
}

/* ignore_depth: for a pipeline with no depth test, a copy that can still draw
 * in a pass that has depth, leaving it alone. layout: NULL to read it off the shader. */
static WGPURenderPipeline make_pipeline(WGPUDevice d, WGPUShaderModule module, const PipeDesc *pd, int *vstride_out, int *istride_out,
                                        int ignore_depth, int samples, WGPUPipelineLayout layout) {
    WGPUVertexAttribute va[MAX_ATTRS], ia[MAX_ATTRS];
    memset(va, 0, sizeof va);
    memset(ia, 0, sizeof ia);
    int vstride = 0, istride = 0;
    for (int i = 0; i < pd->nv; i++) {
        va[i].format = attr_format(pd->v[i]);
        va[i].offset = (uint64_t)vstride;
        va[i].shaderLocation = (uint32_t)i;
        vstride += attr_bytes(pd->v[i]);
    }
    for (int i = 0; i < pd->ni; i++) {
        ia[i].format = attr_format(pd->i[i]);
        ia[i].offset = (uint64_t)istride;
        ia[i].shaderLocation = (uint32_t)(pd->nv + i);
        istride += attr_bytes(pd->i[i]);
    }
    /* slot 0 holds the per-vertex data and slot 1 the per-instance data, always */
    WGPUVertexBufferLayout vb[2];
    memset(vb, 0, sizeof vb);
    vb[0].stepMode = WGPUVertexStepMode_Vertex;
    vb[0].arrayStride = (uint64_t)vstride;
    vb[0].attributeCount = (size_t)pd->nv;
    vb[0].attributes = va;
    vb[1].stepMode = WGPUVertexStepMode_Instance;
    vb[1].arrayStride = (uint64_t)istride;
    vb[1].attributeCount = (size_t)pd->ni;
    vb[1].attributes = ia;
    WGPUBlendState blend;
    blend.color.operation = blend.alpha.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = pd->blend == 3 ? WGPUBlendFactor_One : pd->blend == 4 ? WGPUBlendFactor_Zero : WGPUBlendFactor_SrcAlpha;
    blend.color.dstFactor = pd->blend == 2 ? WGPUBlendFactor_One : pd->blend == 4 ? WGPUBlendFactor_Src : WGPUBlendFactor_OneMinusSrcAlpha;
    blend.alpha.srcFactor = pd->blend == 4 ? WGPUBlendFactor_Zero : WGPUBlendFactor_One;
    blend.alpha.dstFactor = pd->blend == 2 || pd->blend == 4 ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
    WGPUColorTargetState targets[MAX_TARGETS];
    memset(targets, 0, sizeof targets);
    for (int i = 0; i < pd->ntargets; i++) {
        targets[i].format = formats[pd->targets[i]].fmt;
        targets[i].blend = pd->blend ? &blend : NULL;
        targets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUFragmentState frag = { .module = module, .entryPoint = sv("fs_main"), .targetCount = (size_t)pd->ntargets, .targets = targets };
    WGPUStencilFaceState keep = { WGPUCompareFunction_Always, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep };
    WGPUDepthStencilState ds = { .format = WGPUTextureFormat_Depth32Float,
                                 .depthWriteEnabled = pd->depth == 2 ? WGPUOptionalBool_False : WGPUOptionalBool_True,
                                 .depthCompare = pd->depth == 3 ? WGPUCompareFunction_LessEqual : WGPUCompareFunction_Less,
                                 .stencilFront = keep, .stencilBack = keep };
    static const WGPUPrimitiveTopology topo[5] = { WGPUPrimitiveTopology_TriangleList, WGPUPrimitiveTopology_LineList, WGPUPrimitiveTopology_PointList,
                                                   WGPUPrimitiveTopology_TriangleStrip, WGPUPrimitiveTopology_LineStrip };
    WGPURenderPipelineDescriptor d2 = { 0 };
    d2.vertex.module = module;
    d2.vertex.entryPoint = sv("vs_main");
    d2.vertex.bufferCount = pd->ni ? 2 : pd->nv ? 1 : 0;
    d2.vertex.buffers = vb;
    d2.primitive.topology = topo[pd->topo];
    if (pd->topo >= 3) d2.primitive.stripIndexFormat = WGPUIndexFormat_Uint32;
    d2.primitive.frontFace = WGPUFrontFace_CCW;
    d2.primitive.cullMode = pd->cull == 1 ? WGPUCullMode_Back : pd->cull == 2 ? WGPUCullMode_Front : WGPUCullMode_None;
    ds.depthBias = pd->bias;                    /* pushes what is drawn a little further away: shadow maps need it */
    ds.depthBiasSlopeScale = (float)pd->bias;
    if (ignore_depth) {
        ds.depthWriteEnabled = WGPUOptionalBool_False;
        ds.depthCompare = WGPUCompareFunction_Always;
    }
    d2.depthStencil = pd->depth || ignore_depth ? &ds : NULL;
    d2.layout = layout;
    d2.multisample.count = (uint32_t)samples;
    d2.multisample.mask = 0xFFFFFFFFu;
    d2.fragment = pd->ntargets ? &frag : NULL;      /* depth only: no fs_main is needed */
    if (vstride_out) *vstride_out = vstride;
    if (istride_out) *istride_out = istride;
    return wgpuDeviceCreateRenderPipeline(d, &d2);
}

/* ---- compiling ahead ----
 * Turning a shader into something the GPU can run takes the driver tens of
 * milliseconds, and it happens when a pipeline is built, inside a tick. But
 * the driver remembers: the same shader built a second time costs a fraction
 * of a millisecond, even on another device. So when `cbang apply` brings a
 * changed shader file, the swap's background thread builds it once on a
 * scratch device, the way the program last built the old version. By the time
 * the program builds it for real, the slow part is already done. */
typedef struct { char hash[33]; PipeDesc d; } Recipe;
#define MAX_RECIPES 256
static Recipe recipes[MAX_RECIPES];
static int nrecipes;
static pthread_mutex_t recipe_mu = PTHREAD_MUTEX_INITIALIZER;
static WGPUDevice scratch;
static uint64_t warmed;
static double warm_ms;

static void remember(const char *hash, const PipeDesc *d) {
    if (!hash[0]) return;
    pthread_mutex_lock(&recipe_mu);
    int have = 0;
    for (int i = 0; i < nrecipes && !have; i++) have = !strcmp(recipes[i].hash, hash) && !memcmp(&recipes[i].d, d, sizeof *d);
    if (!have) {
        Recipe *r = &recipes[nrecipes < MAX_RECIPES ? nrecipes++ : (int)(warmed % MAX_RECIPES)];
        memset(r, 0, sizeof *r);
        snprintf(r->hash, sizeof r->hash, "%s", hash);
        r->d = *d;
    }
    pthread_mutex_unlock(&recipe_mu);
}

/* ---- reading a shader's vertex inputs ----
 * For a shader file the program has never built, nobody has said how its
 * vertices are laid out. The shader says so itself: the @location inputs of
 * vs_main. This reads just enough WGSL to find them. A wrong guess costs
 * nothing: the scratch build is refused and the program builds as it would
 * have anyway. */
static int attr_code(const char *t, size_t n) {
    static const struct { const char *name; int code; } types[] = {
        { "f32", 1 }, { "vec2f", 2 }, { "vec3f", 3 }, { "vec4f", 4 }, { "vec2<f32>", 2 }, { "vec3<f32>", 3 }, { "vec4<f32>", 4 },
        { "u32", 11 }, { "i32", 12 }, { NULL, 0 }
    };
    for (int i = 0; types[i].name; i++)
        if (strlen(types[i].name) == n && !memcmp(types[i].name, t, n)) return types[i].code;
    return 0;
}

static int is_word(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'; }

/* the type written after the next ':' in [p, end), spaces removed; returns where it ended */
static const char *read_type(const char *p, const char *end, char out[48]) {
    size_t n = 0;
    int depth = 0;
    out[0] = 0;
    while (p < end && *p != ':') p++;
    if (p < end) p++;
    for (; p < end; p++) {
        if (*p == '<') depth++;
        if (*p == '>') depth--;
        if (depth == 0 && (*p == ',' || *p == ')' || *p == '}' || *p == ';')) break;
        if (*p != ' ' && *p != '\n' && *p != '\t' && *p != '\r' && n < 47) out[n++] = *p;
    }
    out[n] = 0;
    return p;
}

/* notes every `@location(k) name: type` in [p, end); 0 if one cannot be a vertex attribute */
static int scan_locations(const char *p, const char *end, int32_t codes[MAX_ATTRS]) {
    for (;;) {
        const char *at = NULL;
        for (const char *q = p; q + 10 <= end; q++)
            if (!memcmp(q, "@location(", 10)) { at = q; break; }
        if (!at) return 1;
        long k = strtol(at + 10, NULL, 10);
        char type[48];
        p = read_type(at + 10, end, type);
        int code = attr_code(type, strlen(type));
        if (k < 0 || k >= MAX_ATTRS || !code) return 0;
        codes[k] = code;
    }
}

/* the vertex layout vs_main asks for: the number of attributes, or -1 if it cannot be told */
static int guess_attrs(const char *raw, size_t len, int32_t codes[MAX_ATTRS]) {
    char *text = malloc(len + 1);
    if (!text) return -1;
    memcpy(text, raw, len);
    text[len] = 0;
    for (char *p = text; *p; p++) {                 /* blank out comments */
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') *p++ = ' '; if (!*p) break; }
        else if (p[0] == '/' && p[1] == '*') {
            while (*p && !(p[0] == '*' && p[1] == '/')) *p++ = ' ';
            if (!*p) break;
            p[0] = p[1] = ' ';
        }
    }
    int result = -1;
    memset(codes, 0, sizeof(int32_t) * MAX_ATTRS);
    const char *fn = strstr(text, "fn vs_main");
    const char *open = fn ? strchr(fn, '(') : NULL;
    if (open && strstr(text, "fn fs_main")) {
        const char *close = open;
        for (int depth = 0; *close; close++) {
            if (*close == '(') depth++;
            if (*close == ')' && --depth == 0) break;
        }
        int ok = *close && scan_locations(open, close, codes);
        /* inputs may also arrive bundled in a struct */
        for (const char *p = open; ok && p < close; ) {
            char type[48];
            p = read_type(p, close, type);
            if (p < close) p++;
            if (!type[0] || attr_code(type, strlen(type)) || !strcmp(type, "bool")) continue;
            const char *def = text;
            size_t tn = strlen(type);
            while ((def = strstr(def, "struct")) != NULL) {
                const char *name = def + 6;
                while (*name == ' ' || *name == '\n' || *name == '\t') name++;
                if (!strncmp(name, type, tn) && !is_word(name[tn])) break;
                def += 6;
            }
            const char *body = def ? strchr(def, '{') : NULL, *stop = body ? strchr(body, '}') : NULL;
            if (body && stop) ok = scan_locations(body, stop, codes);
        }
        if (ok) {
            int n = 0;
            while (n < MAX_ATTRS && codes[n]) n++;
            int gap = 0;
            for (int i = n; i < MAX_ATTRS; i++) gap |= codes[i] != 0;
            if (!gap) result = n;
        }
    }
    free(text);
    return result;
}

static int scratch_refused;
/* a refused build on the scratch device is nobody's business: the program will hear about it when it builds for real */
static void on_scratch_error(WGPUDevice const *d, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)type; (void)msg; (void)u1; (void)u2;
    scratch_refused = 1;
}
static void on_scratch(WGPURequestDeviceStatus st, WGPUDevice d, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u1; (void)u2;
    if (st == WGPURequestDeviceStatus_Success) scratch = d;
}

/* Runs on the swap's background thread. old_hash is the content the file had
 * (NULL for a new file), new_hash and text what it has now. Touches only the
 * scratch device. */
static void compat_gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) {
    if (state != 1 || lost || n == 0 || n > 1024 * 1024) return;
    size_t len = strnlen(text, n);
    static Recipe todo[16];
    int ntodo = 0;
    pthread_mutex_lock(&recipe_mu);
    for (int i = 0; old_hash && i < nrecipes && ntodo < 16; i++)
        if (!strcmp(recipes[i].hash, old_hash)) todo[ntodo++] = recipes[i];
    pthread_mutex_unlock(&recipe_mu);
    int known = ntodo > 0, is_compute = 0;
    if (!known) {
        /* never built: read the layout off the shader, and cover every way it could be drawn */
        int32_t codes[MAX_ATTRS];
        int na = guess_attrs(text, len, codes);
        if (na < 0) {
            char *copy = malloc(len + 1);
            if (!copy) return;
            memcpy(copy, text, len);
            copy[len] = 0;
            is_compute = strstr(copy, "fn cs_main") != NULL;
            free(copy);
            if (!is_compute) return;
        }
        for (int blend = 0; !is_compute && blend < 3; blend++)
            for (int topo = 0; topo < 3; topo++) {
                Recipe *r = &todo[ntodo++];
                memset(r, 0, sizeof *r);
                r->d.nv = na;
                memcpy(r->d.v, codes, sizeof(int32_t) * (size_t)na);
                r->d.blend = blend;
                r->d.topo = topo;
                r->d.ntargets = 1;
                r->d.targets[0] = F_RGBA8;
            }
    }
    double t0 = ms_now();
    if (!scratch) {
        WGPUDeviceDescriptor dd = { 0 };
        dd.uncapturedErrorCallbackInfo.callback = on_scratch_error;
        WGPURequestDeviceCallbackInfo di = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_scratch };
        wgpuAdapterRequestDevice(adapter, &dd, di);
        if (!scratch) return;
    }
    scratch_refused = 0;
    WGPUShaderSourceWGSL src = { .chain = { .sType = WGPUSType_ShaderSourceWGSL }, .code = { text, len } };
    WGPUShaderModuleDescriptor d = { .nextInChain = &src.chain };
    WGPUShaderModule module = wgpuDeviceCreateShaderModule(scratch, &d);
    if (!module) return;
    if (is_compute && !scratch_refused) {
        WGPUComputePipelineDescriptor cd = { .compute = { .module = module, .entryPoint = sv("cs_main") } };
        WGPUComputePipeline cp = wgpuDeviceCreateComputePipeline(scratch, &cd);
        if (cp) wgpuComputePipelineRelease(cp);
    }
    for (int i = 0; i < ntodo && !scratch_refused; i++) {
        WGPURenderPipeline p = make_pipeline(scratch, module, &todo[i].d, NULL, NULL, 0, 1, NULL);
        if (p) wgpuRenderPipelineRelease(p);
        if (known && !scratch_refused) remember(new_hash, &todo[i].d);     /* so the next edit of the file is covered too */
    }
    wgpuShaderModuleRelease(module);
    if (scratch_refused) return;
    pthread_mutex_lock(&recipe_mu);
    warmed++;
    warm_ms += ms_now() - t0;
    pthread_mutex_unlock(&recipe_mu);
}

/* ---- handles ---- */
/* A handle is a slot number (16 bits) and the slot's generation (15 bits). */
static uint32_t res_top = 1;            /* slots below this have been used at some time */
static uint16_t free_ring[MAX_RES];     /* freed slots, reused oldest first so generations last */
static uint32_t free_head, free_count;

static Res *get(int32_t h, int kind) {
    uint32_t idx = (uint32_t)h & 0xFFFF, gen = (uint32_t)h >> 16;
    if (h <= 0 || idx == 0 || res[idx].kind != kind || res[idx].gen != gen) return NULL;
    return &res[idx];
}

static int take_slot(int kind, Res **out, int32_t *handle) {
    uint32_t i;
    /* a fresh slot while there are any; a freed one only once many are waiting, so none comes round again soon */
    if (res_top < MAX_RES && free_count < 1024) i = res_top++;
    else if (free_count) {
        i = free_ring[free_head];
        free_head = (free_head + 1) % MAX_RES;
        free_count--;
    } else return fail(CB_E_TOOMANY, "too many GPU objects are alive (65535); free some with gpu_free");
    uint32_t gen = res[i].gen + 1;
    if (gen >= (1u << 15)) gen = 1;
    memset(&res[i], 0, sizeof res[i]);
    res[i].kind = kind;
    res[i].gen = gen;
    *out = &res[i];
    *handle = (int32_t)((gen << 16) | i);
    return 0;
}

/* Nothing here is destroyed, only let go of. A binding set or work already
 * handed over may still hold a buffer or texture; the GPU library keeps it
 * alive until they are gone too, and frees it then. Destroying it at once
 * would make that later work fatal. */
static void drop(Res *r) {
    if (r->shader) wgpuShaderModuleRelease(r->shader);
    if (r->staging) wgpuBufferRelease(r->staging);
    if (r->buffer) wgpuBufferRelease(r->buffer);
    free(r->cpu);
    if (r->view) wgpuTextureViewRelease(r->view);
    if (r->smooth_view) wgpuTextureViewRelease(r->smooth_view);
    if (r->smooth) wgpuTextureRelease(r->smooth);
    if (r->sampler) wgpuSamplerRelease(r->sampler);
    if (r->texture) wgpuTextureRelease(r->texture);
    if (r->pipeline) wgpuRenderPipelineRelease(r->pipeline);
    for (int v = 1; v < 4; v++) if (r->variant[v]) wgpuRenderPipelineRelease(r->variant[v]);
    if (r->made_from) wgpuShaderModuleRelease(r->made_from);
    free(r->desc);
    if (r->compute) wgpuComputePipelineRelease(r->compute);
    if (r->bind) wgpuBindGroupRelease(r->bind);
    for (int v = 1; v < 4; v++) if (r->bind_variant[v]) wgpuBindGroupRelease(r->bind_variant[v]);
    for (int i = 0; i < r->nentries; i++) {
        if (r->entries[i].buffer) wgpuBufferRelease(r->entries[i].buffer);
        if (r->entries[i].textureView) wgpuTextureViewRelease(r->entries[i].textureView);
        if (r->entries[i].sampler) wgpuSamplerRelease(r->entries[i].sampler);
    }
    free(r->entries);
    total_bytes -= r->bytes;
    uint32_t gen = r->gen;
    memset(r, 0, sizeof *r);
    r->gen = gen;
    free_ring[(free_head + free_count) % MAX_RES] = (uint16_t)(r - res);
    free_count++;
}

static int32_t g_ok(CbCtx *c) { (void)c; return gpu_start(); }
static int32_t g_width(CbCtx *c) { (void)c; return canvas_w; }
static int32_t g_height(CbCtx *c) { (void)c; return canvas_h; }

static int g_resize(CbCtx *c, int32_t w, int32_t h) {
    (void)c;
    NEED_GPU();
    if (w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return fail(CB_E_BOUNDS, "the canvas must be between 1 and 8192 pixels on each side");
    if (in_pass) return fail(CB_E_BUSY, "the canvas cannot change size while a pass is open");
    if (make_canvas(w, h)) return CB_E_GPU;
    return 0;
}

/* Smooths the edges of everything drawn on the screen from now on. It costs
 * GPU memory (about five times the canvas) and some speed. */
static int g_antialias(CbCtx *c, int32_t on) {
    (void)c;
    NEED_GPU();
    if (in_pass) return fail(CB_E_BUSY, "antialiasing cannot change while a pass is open");
    int was = canvas_aa;
    canvas_aa = on != 0;
    if (make_canvas(canvas_w, canvas_h)) {
        canvas_aa = was;
        make_canvas(canvas_w, canvas_h);
        return CB_E_GPU;
    }
    return 0;
}

static int g_shader(CbCtx *c, CbSlice text, int32_t *out) {
    NEED_GPU();
    if (text.n == 0 || text.n > 1024 * 1024) return fail(CB_E_BOUNDS, "shader text must be between 1 byte and 1 MB");
    c->budget -= text.n / 4 + 1000;
    Res *r;
    int e = take_slot(R_SHADER, &r, out);
    if (e) return e;
    double t0 = ms_now();
    scope_begin();
    WGPUShaderSourceWGSL src = { .chain = { .sType = WGPUSType_ShaderSourceWGSL }, .code = { text.p, (size_t)cb_textlen(text) } };
    WGPUShaderModuleDescriptor d = { .nextInChain = &src.chain };
    r->shader = wgpuDeviceCreateShaderModule(dev, &d);
    int bad = scope_end() || !r->shader;
    built(B_SHADER, t0);
    if (bad) { drop(r); return CB_E_GPU; }
    cb_content_hash(text.p, (size_t)cb_textlen(text), r->text_hash);
    return 0;
}

static int g_buffer(CbCtx *c, int32_t bytes, int32_t usage, int32_t *out) {
    NEED_GPU();
    if (bytes < 4 || bytes > MAX_BUFFER_BYTES) return fail(CB_E_BOUNDS, "a buffer must be between 4 bytes and 256 MB");
    if (usage < 1 || usage > 4) return fail(CB_E_BOUNDS, "the buffer kind must be GPU_VERTEX, GPU_INDEX, GPU_UNIFORM or GPU_STORAGE");
    int64_t size = ((int64_t)bytes + 3) & ~(int64_t)3;
    if (total_bytes + size > MAX_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_BUFFER, &r, out);
    if (e) return e;
    static const WGPUBufferUsage kinds[5] = { 0, WGPUBufferUsage_Vertex, WGPUBufferUsage_Index, WGPUBufferUsage_Uniform,
                                              WGPUBufferUsage_Storage | WGPUBufferUsage_Vertex | WGPUBufferUsage_CopySrc };
    scope_begin();
    WGPUBufferDescriptor d = { .size = (uint64_t)size, .usage = WGPUBufferUsage_CopyDst | kinds[usage] };
    r->buffer = wgpuDeviceCreateBuffer(dev, &d);
    r->usage = usage;
    if (scope_end() || !r->buffer) { drop(r); return CB_E_GPU; }
    r->bytes = size;
    total_bytes += size;
    return 0;
}

/* data is 4-byte elements: float or int */
static int g_write(CbCtx *c, int32_t buffer, int32_t offset, CbSlice data) {
    NEED_GPU();
    Res *r = get(buffer, R_BUFFER);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU buffer");
    int64_t n = (int64_t)data.n * 4;
    if (offset < 0 || (offset & 3) || offset + n > r->bytes) return fail(CB_E_BOUNDS, "the write does not fit in the buffer (offsets are in bytes and multiples of 4)");
    c->budget -= n / 64 + 10;
    wgpuQueueWriteBuffer(queue, r->buffer, (uint64_t)offset, data.p, (size_t)n);
    return 0;
}

/* ---- textures ---- */
/* layers: 0 for an ordinary texture, else how many same-sized pictures an array texture holds */
static int texture_make(CbCtx *c, int32_t w, int32_t h, int32_t format, int32_t flags, int32_t layers, int32_t *out) {
    NEED_GPU();
    if (w < 1 || h < 1 || w > MAX_TEXTURE || h > MAX_TEXTURE) return fail(CB_E_BOUNDS, "a texture must be between 1 and 8192 pixels on each side");
    if (format < 1 || format >= F_COUNT) return fail(CB_E_BOUNDS, "unknown texture format");
    if (flags & ~63) return fail(CB_E_BOUNDS, "texture flags are GPU_LINEAR, GPU_REPEAT, GPU_MIPS, GPU_ANTIALIAS, GPU_CUBE and GPU_ANISOTROPIC");
    int smooth = (flags & 8) != 0, cube = (flags & 16) != 0, nl = cube ? 6 : layers ? layers : 1;
    if (layers && (layers < 1 || layers > max_layers)) return fail(CB_E_BOUNDS, "this GPU cannot hold that many layers in one array texture (256 everywhere, usually 2048)");
    if (layers && (cube || smooth || format != F_RGBA8)) return fail(CB_E_BOUNDS, "an array texture is GPU_RGBA8, and neither a cube nor antialiased");
    if (cube && (w != h || format != F_RGBA8 || smooth)) return fail(CB_E_BOUNDS, "a cube texture is square, GPU_RGBA8 and not antialiased");
    if (smooth && (format == F_RGBA32F || format == F_R32F)) return fail(CB_E_BOUNDS, "32-bit float textures cannot be antialiased");
    int mips = 1;
    if ((flags & 4) && format != F_DEPTH)
        for (int s = w > h ? w : h; s > 1; s >>= 1) mips++;
    int64_t size = (int64_t)w * h * formats[format].bytes * (mips > 1 ? 4 : 3) / 3 * nl * (smooth ? 5 : 1);
    if (total_bytes + size > MAX_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_TEXTURE, &r, out);
    if (e) return e;
    scope_begin();
    int ok = 1;
    if (format == F_DEPTH && smooth) {
        /* depth for an antialiased pass: four samples a pixel itself, and only ever a pass's depth */
        r->texture = make_texture_full(w, h, formats[format].fmt, WGPUTextureUsage_RenderAttachment, 1, 1, 4);
    } else {
        WGPUTextureUsage usage = WGPUTextureUsage_TextureBinding | (nl > 1 || layers ? 0 : WGPUTextureUsage_RenderAttachment) | (format == F_DEPTH ? 0 : WGPUTextureUsage_CopyDst);
        r->texture = make_texture_full(w, h, formats[format].fmt, usage, mips, nl, 1);
        if (smooth) {
            r->smooth = make_texture_full(w, h, formats[format].fmt, WGPUTextureUsage_RenderAttachment, 1, 1, 4);
            if (r->smooth) r->smooth_view = wgpuTextureCreateView(r->smooth, NULL);
            ok = r->smooth_view != NULL;
        }
    }
    if (r->texture) {
        WGPUTextureViewDescriptor vd = { .format = formats[format].fmt, .dimension = cube ? WGPUTextureViewDimension_Cube : WGPUTextureViewDimension_2DArray,
                                         .mipLevelCount = (uint32_t)mips, .arrayLayerCount = (uint32_t)nl, .aspect = WGPUTextureAspect_All };
        r->view = wgpuTextureCreateView(r->texture, cube || layers ? &vd : NULL);
    }
    /* a float texture with 32 bits per channel cannot be filtered; a depth texture is compared against */
    int filterable = format != F_RGBA32F && format != F_R32F;
    int sharp = (flags & 32) && filterable && format != F_DEPTH;       /* stays sharp seen at a slant; needs smooth filtering throughout */
    int linear = ((flags & 1) || sharp) && filterable;
    WGPUFilterMode f = linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    WGPUAddressMode wrap = (flags & 2) ? WGPUAddressMode_Repeat : WGPUAddressMode_ClampToEdge;
    WGPUSamplerDescriptor sd = { .addressModeU = wrap, .addressModeV = wrap, .addressModeW = wrap, .magFilter = f, .minFilter = f,
                                 .mipmapFilter = (mips > 1 && linear) || sharp ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest,
                                 .lodMinClamp = 0, .lodMaxClamp = 32, .maxAnisotropy = sharp ? 16 : 1 };
    if (format == F_DEPTH) {
        sd.compare = WGPUCompareFunction_LessEqual;
        sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
    }
    r->sampler = wgpuDeviceCreateSampler(dev, &sd);
    r->w = w;
    r->h = h;
    r->format = format;
    r->mips = mips;
    r->samples = smooth ? 4 : 1;
    r->cube = cube || layers;       /* filled a layer at a time, and never drawn into */
    r->layers = nl;
    if (scope_end() || !ok || !r->texture || !r->view || !r->sampler) { drop(r); return CB_E_GPU; }
    r->bytes = size;
    total_bytes += size;
    return 0;
}

static int g_texture_with(CbCtx *c, int32_t w, int32_t h, int32_t format, int32_t flags, int32_t *out) { return texture_make(c, w, h, format, flags, 0, out); }
static int g_texture_array(CbCtx *c, int32_t w, int32_t h, int32_t layers, int32_t flags, int32_t *out) {
    if (layers < 1) return fail(CB_E_BOUNDS, "an array texture has at least one layer");
    return texture_make(c, w, h, F_RGBA8, flags, layers, out);
}

/* A block of pixels read with three coordinates, as texture_3d<f32>: light or
 * fog through a space, lookup tables. Cannot be drawn into. */
static int g_texture_3d(CbCtx *c, int32_t w, int32_t h, int32_t d, int32_t format, int32_t flags, int32_t *out) {
    NEED_GPU();
    if (w < 1 || h < 1 || d < 1 || w > 2048 || h > 2048 || d > 2048) return fail(CB_E_BOUNDS, "a 3D texture must be between 1 and 2048 pixels on each side");
    if (format < 1 || format >= F_COUNT || format == F_DEPTH) return fail(CB_E_BOUNDS, "a 3D texture is GPU_RGBA8, GPU_R8, GPU_RGBA16F, GPU_RGBA32F or GPU_R32F");
    if (flags & ~3) return fail(CB_E_BOUNDS, "the flags of a 3D texture are GPU_LINEAR and GPU_REPEAT");
    int64_t size = (int64_t)w * h * d * formats[format].bytes;
    if (total_bytes + size > MAX_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_TEXTURE, &r, out);
    if (e) return e;
    scope_begin();
    WGPUTextureDescriptor td = { .usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst, .dimension = WGPUTextureDimension_3D,
                                 .size = { (uint32_t)w, (uint32_t)h, (uint32_t)d }, .format = formats[format].fmt, .mipLevelCount = 1, .sampleCount = 1 };
    r->texture = wgpuDeviceCreateTexture(dev, &td);
    if (r->texture) r->view = wgpuTextureCreateView(r->texture, NULL);
    int linear = (flags & 1) && format != F_RGBA32F && format != F_R32F;
    WGPUFilterMode f = linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    WGPUAddressMode wrap = (flags & 2) ? WGPUAddressMode_Repeat : WGPUAddressMode_ClampToEdge;
    WGPUSamplerDescriptor sd = { .addressModeU = wrap, .addressModeV = wrap, .addressModeW = wrap, .magFilter = f, .minFilter = f,
                                 .mipmapFilter = WGPUMipmapFilterMode_Nearest, .lodMinClamp = 0, .lodMaxClamp = 32, .maxAnisotropy = 1 };
    r->sampler = wgpuDeviceCreateSampler(dev, &sd);
    r->w = w;
    r->h = h;
    r->vol = d;
    r->layers = d;      /* gpu_texture_write_layer fills one slice */
    r->cube = 1;        /* never drawn into, never written as one flat picture */
    r->format = format;
    r->mips = 1;
    r->samples = 1;
    if (scope_end() || !r->texture || !r->view || !r->sampler) { drop(r); return CB_E_GPU; }
    r->bytes = size;
    total_bytes += size;
    return 0;
}

static int g_texture(CbCtx *c, int32_t w, int32_t h, int32_t filter, int32_t *out) {
    return g_texture_with(c, w, h, F_RGBA8, filter ? 1 : 0, out);
}

/* uploads one level; rows are tightly packed */
static int upload_layer;     /* which face of a cube, layer of an array or slice of a 3D texture the next uploads go to */
static int upload_depth = 1; /* how many slices of a 3D texture the next upload fills */
static void upload(Res *r, int level, int x, int y, int w, int h, const void *data, int bytes_per_pixel) {
    WGPUTexelCopyTextureInfo dst = { .texture = r->texture, .mipLevel = (uint32_t)level, .origin = { (uint32_t)x, (uint32_t)y, (uint32_t)upload_layer }, .aspect = WGPUTextureAspect_All };
    WGPUTexelCopyBufferLayout layout = { .bytesPerRow = (uint32_t)(w * bytes_per_pixel), .rowsPerImage = (uint32_t)h };
    WGPUExtent3D size = { (uint32_t)w, (uint32_t)h, (uint32_t)upload_depth };
    wgpuQueueWriteTexture(queue, &dst, data, (size_t)w * (size_t)h * (size_t)bytes_per_pixel * (size_t)upload_depth, &layout, &size);
}

/* uploads a whole RGBA8 image and, if the texture has them, its smaller copies */
static void upload_rgba(Res *r, uint8_t *rgba) {
    upload(r, 0, 0, 0, r->w, r->h, rgba, 4);
    int w = r->w, h = r->h;
    for (int level = 1; level < r->mips; level++) {
        int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                int x0 = x * 2, y0 = y * 2, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
                for (int ch = 0; ch < 4; ch++)
                    rgba[(y * nw + x) * 4 + ch] = (uint8_t)((rgba[(y0 * w + x0) * 4 + ch] + rgba[(y0 * w + x1) * 4 + ch] +
                                                             rgba[(y1 * w + x0) * 4 + ch] + rgba[(y1 * w + x1) * 4 + ch] + 2) / 4);
            }
        w = nw;
        h = nh;
        upload(r, level, 0, 0, w, h, rgba, 4);
    }
}

static uint8_t *argb_to_rgba(const uint32_t *src, size_t count) {
    uint8_t *rgba = malloc(count ? count * 4 : 1);
    if (!rgba) return NULL;
    for (size_t i = 0; i < count; i++) {
        uint32_t v = src[i];
        rgba[i * 4] = (uint8_t)(v >> 16);
        rgba[i * 4 + 1] = (uint8_t)(v >> 8);
        rgba[i * 4 + 2] = (uint8_t)v;
        rgba[i * 4 + 3] = (uint8_t)(v >> 24);
    }
    return rgba;
}

/* pixels are 0xAARRGGBB, one int each, row by row from the top. layer: which
 * face of a cube texture (+x, -x, +y, -y, +z, -z are 0 to 5); 0 for any other. */
static int g_texture_write_layer(CbCtx *c, int32_t texture, int32_t layer, CbSlice px) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    if (r->format != F_RGBA8) return fail(CB_E_BADHANDLE, "gpu_texture_write fills GPU_RGBA8 textures; use gpu_texture_write_bytes or _floats for other formats");
    if (layer < 0 || layer >= r->layers) return fail(CB_E_BOUNDS, "no such layer: a cube has faces 0 to 5, an array or 3D texture the layers it was made with, any other texture only 0");
    size_t count = (size_t)r->w * (size_t)r->h;
    if (px.n < count) return fail(CB_E_BOUNDS, "the array holds fewer pixels than the texture");
    c->budget -= (int64_t)count / 16 + 10;
    uint8_t *rgba = argb_to_rgba(px.p, count);
    if (!rgba) return fail(CB_E_NOMEM, "out of memory");
    scope_begin();
    upload_layer = layer;
    upload_rgba(r, rgba);
    upload_layer = 0;
    int bad = scope_end();
    free(rgba);
    return bad ? CB_E_GPU : 0;
}

static int g_texture_write(CbCtx *c, int32_t texture, CbSlice px) {
    Res *r = get(texture, R_TEXTURE);
    if (r && r->cube) return fail(CB_E_BADHANDLE, "a cube, array or 3D texture is filled one layer at a time, with gpu_texture_write_layer");
    return g_texture_write_layer(c, texture, 0, px);
}

/* replaces a w x h block at (x, y); smaller copies of a GPU_MIPS texture are not redone */
static int g_texture_write_rect(CbCtx *c, int32_t texture, int32_t x, int32_t y, int32_t w, int32_t h, CbSlice px) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    if (r->format != F_RGBA8 || r->cube) return fail(CB_E_BADHANDLE, "gpu_texture_write_rect fills GPU_RGBA8 textures that are not cubes");
    if (x < 0 || y < 0 || w < 1 || h < 1 || (int64_t)x + w > r->w || (int64_t)y + h > r->h) return fail(CB_E_BOUNDS, "the block does not fit in the texture");
    size_t count = (size_t)w * (size_t)h;
    if (px.n < count) return fail(CB_E_BOUNDS, "the array holds fewer pixels than the block");
    c->budget -= (int64_t)count / 16 + 10;
    uint8_t *rgba = argb_to_rgba(px.p, count);
    if (!rgba) return fail(CB_E_NOMEM, "out of memory");
    scope_begin();
    upload(r, 0, x, y, w, h, rgba, 4);
    int bad = scope_end();
    free(rgba);
    return bad ? CB_E_GPU : 0;
}

/* raw bytes: one per pixel for GPU_R8, four (red, green, blue, alpha) for GPU_RGBA8 */
static int g_texture_write_bytes(CbCtx *c, int32_t texture, CbSlice data) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    if ((r->format != F_R8 && r->format != F_RGBA8) || (r->cube && !r->vol)) return fail(CB_E_BADHANDLE, "gpu_texture_write_bytes fills GPU_R8 and GPU_RGBA8 textures that are not cubes or arrays");
    size_t need = (size_t)r->w * (size_t)r->h * (size_t)formats[r->format].bytes * (size_t)(r->vol ? r->vol : 1);
    upload_depth = r->vol ? r->vol : 1;     /* a 3D texture is filled whole, slice after slice */
    if (data.n < need) return fail(CB_E_BOUNDS, "the array holds fewer bytes than the texture");
    c->budget -= (int64_t)need / 64 + 10;
    scope_begin();
    if (r->format == F_RGBA8 && r->mips > 1) {
        uint8_t *copy = malloc(need);
        if (!copy) { scope_end(); return fail(CB_E_NOMEM, "out of memory"); }
        memcpy(copy, data.p, need);
        upload_rgba(r, copy);
        free(copy);
    } else upload(r, 0, 0, 0, r->w, r->h, data.p, formats[r->format].bytes);
    upload_depth = 1;
    return scope_end() ? CB_E_GPU : 0;
}

static uint16_t to_half(float f) {
    uint32_t x;
    memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u, mant = x & 0x7FFFFFu;
    int exp = (int)((x >> 23) & 0xFF) - 127 + 15;
    if (((x >> 23) & 0xFF) == 0xFF) return (uint16_t)(sign | 0x7C00u | (mant ? 0x200u : 0));     /* inf, nan */
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x800000u) >> (1 - exp);
        return (uint16_t)(sign | (mant >> 13));
    }
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

/* floats: four per pixel for GPU_RGBA16F and GPU_RGBA32F, one for GPU_R32F */
static int g_texture_write_floats(CbCtx *c, int32_t texture, CbSlice data) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    if (r->format != F_RGBA16F && r->format != F_RGBA32F && r->format != F_R32F) return fail(CB_E_BADHANDLE, "gpu_texture_write_floats fills GPU_RGBA16F, GPU_RGBA32F and GPU_R32F textures");
    size_t need = (size_t)r->w * (size_t)r->h * (r->format == F_R32F ? 1 : 4) * (size_t)(r->vol ? r->vol : 1);
    upload_depth = r->vol ? r->vol : 1;
    if (data.n < need) return fail(CB_E_BOUNDS, "the array holds fewer floats than the texture");
    c->budget -= (int64_t)need / 16 + 10;
    scope_begin();
    if (r->format == F_RGBA16F) {
        uint16_t *half = malloc(need * 2);
        if (!half) { scope_end(); return fail(CB_E_NOMEM, "out of memory"); }
        const float *src = data.p;
        for (size_t i = 0; i < need; i++) half[i] = to_half(src[i]);
        upload(r, 0, 0, 0, r->w, r->h, half, 8);
        free(half);
    } else upload(r, 0, 0, 0, r->w, r->h, data.p, formats[r->format].bytes);
    upload_depth = 1;
    return scope_end() ? CB_E_GPU : 0;
}

/* ---- pipelines ---- */
static int build_pipeline(CbCtx *c, int32_t shader, const PipeDesc *pd, int32_t *out) {
    Res *s = get(shader, R_SHADER);
    if (!s) return fail(CB_E_BADHANDLE, "not a live GPU shader");
    const char *problem = desc_problem(pd);
    if (problem) return fail(CB_E_BOUNDS, problem);
    c->budget -= 20000;
    Res *r;
    int e = take_slot(R_PIPELINE, &r, out);
    if (e) return e;
    double t0 = ms_now();
    scope_begin();
    r->pipeline = make_pipeline(dev, s->shader, pd, &r->vstride, &r->istride, 0, 1, NULL);
    int bad = scope_end() || !r->pipeline;
    built(B_PIPELINE, t0);
    r->desc = malloc(sizeof *pd);
    if (bad || !r->desc) { drop(r); return bad ? CB_E_GPU : fail(CB_E_NOMEM, "out of memory"); }
    *r->desc = *pd;
    wgpuShaderModuleAddRef(s->shader);
    r->made_from = s->shader;
    remember(s->text_hash, pd);
    return 0;
}

/* a scope whose outcome is ours alone: the message a program may read is left as it was */
static int quiet_end(void) {
    char keep[sizeof gpu_msg];
    memcpy(keep, gpu_msg, sizeof keep);
    int was = uncaptured, bad = scope_end();
    bad = scope_failed || !scope_done;
    if (bad && getenv("CBANG_GPU_DEBUG")) fprintf(stderr, "quiet: %s\n", gpu_msg);
    memcpy(gpu_msg, keep, sizeof keep);
    uncaptured = was;
    return bad;
}

/* The GPU wants a pipeline built for exactly the kind of pass it draws in. A
 * program should not have to care: a pipeline with no depth test must still
 * draw in a pass that has depth (a HUD over a 3D scene), and any pipeline
 * must draw in an antialiased pass. So each pipeline has up to three more
 * forms, each made the first time it is needed. */
static WGPURenderPipeline pipeline_variant(Res *p, int v) {
    if (v == 0) return p->pipeline;
    if (p->variant[v]) return p->variant[v];
    double t0 = ms_now();
    scope_push();
    WGPURenderPipeline made = make_pipeline(dev, p->made_from, p->desc, NULL, NULL, v & 1, v & 2 ? 4 : 1, NULL);
    if (quiet_end() && made) { wgpuRenderPipelineRelease(made); made = NULL; }
    built(B_PIPELINE, t0);
    p->variant[v] = made;
    return made;
}

/* ... and a binding set belongs to the one pipeline it was made for, so each form needs its own */
static WGPUBindGroup bind_variant(Res *bg, int v, WGPURenderPipeline for_pipeline) {
    if (v == 0) return bg->bind;
    if (bg->bind_variant[v]) return bg->bind_variant[v];
    if (!bg->entries) return NULL;
    double t0 = ms_now();
    scope_push();
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(for_pipeline, 0);
    WGPUBindGroup made = NULL;
    if (layout) {
        WGPUBindGroupDescriptor d = { .layout = layout, .entryCount = (size_t)bg->nentries, .entries = bg->entries };
        made = wgpuDeviceCreateBindGroup(dev, &d);
        wgpuBindGroupLayoutRelease(layout);
    }
    if (quiet_end() && made) { wgpuBindGroupRelease(made); made = NULL; }
    built(B_BIND, t0);
    bg->bind_variant[v] = made;
    return made;
}

/* attrs: how many floats each vertex attribute has, in location order (0 ends the list).
 * flags: a blend mode plus a topology. Entry points are vs_main and fs_main. */
static int g_pipeline(CbCtx *c, int32_t shader, CbSlice attrs, int32_t flags, int32_t *out) {
    NEED_GPU();
    PipeDesc pd;
    memset(&pd, 0, sizeof pd);
    const int32_t *counts = attrs.p;
    for (uint32_t i = 0; i < attrs.n && counts[i] != 0; i++) {
        if (pd.nv == MAX_ATTRS) return fail(CB_E_BOUNDS, "a pipeline takes at most 8 vertex attributes");
        if (counts[i] < 1 || counts[i] > 4) return fail(CB_E_BOUNDS, "each vertex attribute has 1 to 4 floats");
        pd.v[pd.nv++] = counts[i];
    }
    pd.blend = flags & 15;
    pd.topo = (flags >> 4) & 15;
    if (pd.blend > 2 || pd.topo > 2 || (flags & ~0xFF)) return fail(CB_E_BOUNDS, "unknown pipeline flags");
    pd.ntargets = 1;
    pd.targets[0] = F_RGBA8;
    return build_pipeline(c, shader, &pd, out);
}

/* options: a list of keys, each followed by its value or values. Zeros between
 * entries are skipped, so a longer array than needed is fine. */
enum { K_ATTRS = 1001, K_INSTANCE_ATTRS, K_BLEND, K_TOPOLOGY, K_DEPTH, K_CULL, K_TARGETS, K_DEPTH_BIAS };
static int g_pipeline_with(CbCtx *c, int32_t shader, CbSlice options, int32_t *out) {
    NEED_GPU();
    PipeDesc pd;
    memset(&pd, 0, sizeof pd);
    const int32_t *o = options.p;
    uint32_t i = 0;
    while (i < options.n) {
        int32_t key = o[i++];
        if (key == 0) continue;
        if (key == K_ATTRS || key == K_INSTANCE_ATTRS || key == K_TARGETS) {
            int *count = key == K_ATTRS ? &pd.nv : key == K_INSTANCE_ATTRS ? &pd.ni : &pd.ntargets;
            int32_t *list = key == K_ATTRS ? pd.v : key == K_INSTANCE_ATTRS ? pd.i : pd.targets;
            int max = key == K_TARGETS ? MAX_TARGETS : MAX_ATTRS;
            *count = 0;
            while (i < options.n && o[i] != 0 && o[i] < 1000) {
                if (*count == max) return fail(CB_E_BOUNDS, key == K_TARGETS ? "a pipeline draws to at most 4 targets" : "a pipeline takes at most 8 attributes of each kind");
                list[(*count)++] = o[i++];
            }
        } else if (key == K_BLEND || key == K_TOPOLOGY || key == K_DEPTH || key == K_CULL || key == K_DEPTH_BIAS) {
            if (i >= options.n) return fail(CB_E_BOUNDS, "a pipeline option is missing its value");
            int32_t v = o[i++];
            if (key == K_BLEND) pd.blend = v;
            else if (key == K_TOPOLOGY) { if (v < 0 || (v & 15)) return fail(CB_E_BOUNDS, "unknown topology"); pd.topo = v >> 4; }
            else if (key == K_DEPTH) pd.depth = v;
            else if (key == K_DEPTH_BIAS) pd.bias = v;
            else pd.cull = v;
        } else return fail(CB_E_BOUNDS, "pipeline options are GPU_ATTRS, GPU_INSTANCE_ATTRS, GPU_BLEND, GPU_TOPOLOGY, GPU_DEPTH_TEST, GPU_DEPTH_BIAS, GPU_CULL and GPU_TARGETS, each followed by its value");
    }
    if (!pd.ntargets) { pd.ntargets = 1; pd.targets[0] = F_RGBA8; }
    if (pd.ntargets == 1 && pd.targets[0] == -2) pd.ntargets = 0;      /* GPU_NONE */
    return build_pipeline(c, shader, &pd, out);
}

static int g_compute(CbCtx *c, int32_t shader, int32_t *out) {
    NEED_GPU();
    Res *s = get(shader, R_SHADER);
    if (!s) return fail(CB_E_BADHANDLE, "not a live GPU shader");
    c->budget -= 20000;
    Res *r;
    int e = take_slot(R_COMPUTE, &r, out);
    if (e) return e;
    double t0 = ms_now();
    scope_begin();
    WGPUComputePipelineDescriptor d = { .compute = { .module = s->shader, .entryPoint = sv("cs_main") } };
    r->compute = wgpuDeviceCreateComputePipeline(dev, &d);
    int bad = scope_end() || !r->compute;
    built(B_PIPELINE, t0);
    if (bad) { drop(r); return CB_E_GPU; }
    return 0;
}

/* whether everything a binding set was made from is still alive */
static int bind_whole(const Res *bg) {
    static int unchecked = -1;      /* test hook: skip the check, to show that a stale set is then harmless, not fatal */
    if (unchecked < 0) unchecked = getenv("CBANG_TEST_STALE_SETS") != NULL;
    if (unchecked) return 1;
    for (int i = 0; i < bg->nmade; i++) {
        uint32_t idx = (uint32_t)bg->made_of[i] & 0xFFFF, gen = (uint32_t)bg->made_of[i] >> 16;
        if (res[idx].kind == R_FREE || res[idx].gen != gen) return 0;
    }
    return 1;
}
#define STALE_SET "this binding set holds a buffer or texture that has been freed: make the set again with gpu_bind"

/* resources: what the shader's @group(0) reads, in binding order. A buffer
 * takes one binding; a texture takes two, the texture and then its sampler,
 * unless GPU_NO_SAMPLER comes before it. Works for render and compute pipelines. */
static int g_bind(CbCtx *c, int32_t pipeline, CbSlice resources, int32_t *out) {
    NEED_GPU();
    Res *p = get(pipeline, R_PIPELINE), *cp = get(pipeline, R_COMPUTE);
    if (!p && !cp) return fail(CB_E_BADHANDLE, "not a live GPU pipeline");
    WGPUBindGroupEntry en[32];
    memset(en, 0, sizeof en);
    const int32_t *hs = resources.p;
    int32_t made_of[32];
    int n = 0, bare = 0, nmade = 0;
    for (uint32_t i = 0; i < resources.n && hs[i] != 0; i++) {
        if (hs[i] == -1) { bare = 1; continue; }
        if (n + 2 > 32) return fail(CB_E_BOUNDS, "too many resources in one binding set");
        made_of[nmade++] = hs[i];
        Res *b = get(hs[i], R_BUFFER), *t = get(hs[i], R_TEXTURE);
        if (b && (b->usage == 3 || b->usage == 4)) {
            en[n].binding = (uint32_t)n;
            en[n].buffer = b->buffer;
            en[n].size = (uint64_t)b->bytes;
            n++;
        } else if (t) {
            if (t->format == F_DEPTH && t->samples > 1) return fail(CB_E_BADHANDLE, "an antialiased depth texture can only be a pass's depth; a shader cannot read it");
            en[n].binding = (uint32_t)n;
            en[n].textureView = t->view;
            n++;
            if (!bare) {
                en[n].binding = (uint32_t)n;
                en[n].sampler = t->sampler;
                n++;
            }
        } else return fail(CB_E_BADHANDLE, "a binding set takes GPU_UNIFORM and GPU_STORAGE buffers and textures");
        bare = 0;
    }
    c->budget -= 500;
    Res *r;
    int e = take_slot(R_BIND, &r, out);
    if (e) return e;
    double t0 = ms_now();
    scope_begin();
    WGPUBindGroupLayout layout = p ? wgpuRenderPipelineGetBindGroupLayout(p->pipeline, 0) : wgpuComputePipelineGetBindGroupLayout(cp->compute, 0);
    if (layout) {
        WGPUBindGroupDescriptor d = { .layout = layout, .entryCount = (size_t)n, .entries = en };
        r->bind = wgpuDeviceCreateBindGroup(dev, &d);
        wgpuBindGroupLayoutRelease(layout);
    }
    r->bind_pipeline = pipeline;
    memcpy(r->made_of, made_of, sizeof(int32_t) * (size_t)nmade);
    r->nmade = nmade;
    int bad = scope_end() || !r->bind;
    built(B_BIND, t0);
    if (!bad && p && n) r->entries = malloc(sizeof *en * (size_t)n);
    if (bad) { drop(r); return CB_E_GPU; }
    if (r->entries) {
        memcpy(r->entries, en, sizeof *en * (size_t)n);
        r->nentries = n;
        for (int i = 0; i < n; i++) {
            if (en[i].buffer) wgpuBufferAddRef(en[i].buffer);
            if (en[i].textureView) wgpuTextureViewAddRef(en[i].textureView);
            if (en[i].sampler) wgpuSamplerAddRef(en[i].sampler);
        }
    }
    return 0;
}

/* ---- passes ---- */
static void on_frame_done(WGPUQueueWorkDoneStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)st; (void)msg; (void)u1; (void)u2;
    __atomic_add_fetch(&frames_finished, 1, __ATOMIC_RELAXED);
}

static uint64_t frames_in_flight(void) { return frames_sent - __atomic_load_n(&frames_finished, __ATOMIC_RELAXED); }

/* A screen pass that does not clear expects last frame's picture under it.
 * After the canvases changed places that picture is in the other one: copy it
 * across. A frame that begins by clearing, as most do, never pays for this. */
static void carry_over(void) {
    carry = 0;
    if (!front_ready || !front || !canvas) return;
    scope_push();
    WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev, NULL);
    WGPUTexelCopyTextureInfo src = { .texture = front, .aspect = WGPUTextureAspect_All }, dst = { .texture = canvas, .aspect = WGPUTextureAspect_All };
    WGPUExtent3D size = { (uint32_t)canvas_w, (uint32_t)canvas_h, 1 };
    WGPUCommandBuffer cb = NULL;
    if (e) {
        wgpuCommandEncoderCopyTextureToTexture(e, &src, &dst, &size);
        cb = wgpuCommandEncoderFinish(e, NULL);
        wgpuCommandEncoderRelease(e);
    }
    int bad = quiet_end();
    if (cb && !bad) hand_over(cb);
    if (cb) wgpuCommandBufferRelease(cb);
}

/* whether a frame for the screen would be refused right now */
static int screen_busy(void) {
    if (tick_drew) return 0;                    /* a frame already begun is always allowed to finish */
    if (frames_in_flight() >= 2) pump();        /* a frame finished since the last tick ended is heard of here, not a tick late */
    return frames_in_flight() >= 2;
}

/* targets: 0 for the screen (then alone) or textures; none at all for a pass
 * that only fills a depth texture. depth: 0 none, -1 the screen's own, or a GPU_DEPTH texture. */
static int begin_pass(const int32_t *targets, int ntargets, int32_t depth, int clear, int32_t color) {
    NEED_GPU();
    if (in_pass) return fail(CB_E_BUSY, "a pass is already open; call gpu_end first");
    if (ntargets == 1 && targets[0] == -2) ntargets = 0;        /* GPU_NONE */
    if (ntargets < 0 || ntargets > MAX_TARGETS) return fail(CB_E_BOUNDS, "a pass draws to at most 4 targets");
    if (ntargets == 0 && depth <= 0) return fail(CB_E_BADHANDLE, "a pass with no colour target (GPU_NONE) needs a GPU_DEPTH texture");
    WGPUTextureView views[MAX_TARGETS], resolves[MAX_TARGETS], depth_view = NULL;
    int w = 0, h = 0, screen = 0, smooth = 0;
    for (int i = 0; i < ntargets; i++) {
        if (targets[i] == 0) {
            if (ntargets != 1) return fail(CB_E_BADHANDLE, "the screen cannot be one of several targets");
            /* asked once per frame: a frame already begun is always allowed to finish */
            /* asked once per frame. Without the look inside screen_busy, a GPU that needs most of a tick for a
             * frame was refused every third frame (80 a second at a 120 Hz display) */
            if (screen_busy()) { frames_refused++; return fail(CB_E_BUSY, "the GPU has not finished the last two frames"); }
            if (!clear && carry) carry_over();
            views[i] = canvas_aa ? canvas_smooth_view : canvas_view;
            resolves[i] = canvas_aa ? canvas_view : NULL;
            smooth = canvas_aa;
            screen = 1;
            w = canvas_w;
            h = canvas_h;
        } else {
            Res *t = get(targets[i], R_TEXTURE);
            if (!t || !formats[t->format].target || t->cube) return fail(CB_E_BADHANDLE, "a target must be 0 for the screen or a live colour texture that is not a cube, an array or 3D");
            if (i && (t->w != w || t->h != h)) return fail(CB_E_BOUNDS, "all targets of a pass must be the same size");
            if (i && (t->samples > 1) != smooth) return fail(CB_E_BOUNDS, "the targets of a pass must all be antialiased, or none");
            smooth = t->samples > 1;
            views[i] = smooth ? t->smooth_view : t->view;
            resolves[i] = smooth ? t->view : NULL;
            w = t->w;
            h = t->h;
        }
    }
    if (depth == -1) {
        if (!screen) return fail(CB_E_BADHANDLE, "GPU_SCREEN_DEPTH goes with the screen; give a texture target its own GPU_DEPTH texture");
    } else if (depth != 0) {
        Res *d = get(depth, R_TEXTURE);
        if (!d || d->format != F_DEPTH) return fail(CB_E_BADHANDLE, "the depth of a pass must be 0, GPU_SCREEN_DEPTH or a live GPU_DEPTH texture");
        if (ntargets == 0) { w = d->w; h = d->h; smooth = d->samples > 1; }
        if (d->w != w || d->h != h) return fail(CB_E_BOUNDS, "the depth texture must be the size of the targets");
        if ((d->samples > 1) != smooth) return fail(CB_E_BOUNDS, "the depth texture must be made with GPU_ANTIALIAS exactly when the targets are");
        depth_view = d->view;
    }
    scope_begin();
    if (depth == -1) depth_view = screen_depth();
    enc = wgpuDeviceCreateCommandEncoder(dev, NULL);
    uint32_t v = (uint32_t)color;
    WGPURenderPassColorAttachment att[MAX_TARGETS];
    memset(att, 0, sizeof att);
    for (int i = 0; i < ntargets; i++) {
        att[i].view = views[i];
        att[i].resolveTarget = resolves[i];
        att[i].depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
        att[i].loadOp = clear ? WGPULoadOp_Clear : WGPULoadOp_Load;
        att[i].storeOp = WGPUStoreOp_Store;
        att[i].clearValue = (WGPUColor){ ((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0, (v & 255) / 255.0, screen ? 1.0 : (v >> 24) / 255.0 };
    }
    WGPURenderPassDepthStencilAttachment da = { .view = depth_view, .depthLoadOp = clear ? WGPULoadOp_Clear : WGPULoadOp_Load,
                                                .depthStoreOp = WGPUStoreOp_Store, .depthClearValue = 1.0f };
    WGPURenderPassDescriptor d = { .colorAttachmentCount = (size_t)ntargets, .colorAttachments = att, .depthStencilAttachment = depth_view ? &da : NULL };
    pass = enc && (depth == 0 || depth_view) ? wgpuCommandEncoderBeginRenderPass(enc, &d) : NULL;
    if (!enc || !pass) {
        scope_end();
        if (pass) wgpuRenderPassEncoderRelease(pass);
        if (enc) wgpuCommandEncoderRelease(enc);
        enc = NULL;
        pass = NULL;
        return CB_E_GPU;
    }
    in_pass = 1;
    set_pipe = NULL;
    set_bind = NULL;
    set_vb = set_nb = set_ib = NULL;
    pass_smooth = smooth;
    pass_depth = depth_view != NULL;
    pass_screen = screen;
    pass_w = w;
    pass_h = h;
    return 0;
}

/* Whether gpu_begin on the screen would return Busy now. A game asks before
 * the work that leads up to its screen pass (shadow maps, offscreen
 * pictures), which would otherwise be done for a frame that is then refused. */
static int32_t g_busy(CbCtx *c) {
    c->budget -= 20;
    return state == 1 && !lost && !in_pass && screen_busy();
}

static int g_begin(CbCtx *c, int32_t target, int32_t color) { c->budget -= 200; return begin_pass(&target, 1, 0, 1, color); }
static int g_resume(CbCtx *c, int32_t target) { c->budget -= 200; return begin_pass(&target, 1, 0, 0, 0); }
static int g_begin_depth(CbCtx *c, int32_t target, int32_t depth, int32_t color) { c->budget -= 200; return begin_pass(&target, 1, depth, 1, color); }
static int g_resume_depth(CbCtx *c, int32_t target, int32_t depth) { c->budget -= 200; return begin_pass(&target, 1, depth, 0, 0); }

static int g_begin_targets(CbCtx *c, CbSlice targets, int32_t depth, int32_t color) {
    c->budget -= 200;
    const int32_t *t = targets.p;
    int n = 0;
    while ((uint32_t)n < targets.n && t[n] != 0) n++;
    if (n > MAX_TARGETS) return fail(CB_E_BOUNDS, "a pass draws to at most 4 targets");
    if (n == 0) return fail(CB_E_BOUNDS, "gpu_begin_targets takes textures; use gpu_begin for the screen");
    return begin_pass(t, n, depth, 1, color);
}

/* what a draw uses, checked once; the ranges drawn with it are checked one by one */
typedef struct { Res *p, *vb, *nb, *ib; } DrawSet;

static int draw_setup(int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t indices, int indexed, DrawSet *d) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    Res *p = get(pipeline, R_PIPELINE), *bg = NULL;
    if (!p) return fail(CB_E_BADHANDLE, "not a live render pipeline");
    memset(d, 0, sizeof *d);
    d->p = p;
    if (p->vstride) {
        d->vb = get(vertices, R_BUFFER);
        if (!d->vb || (d->vb->usage != 1 && d->vb->usage != 4)) return fail(CB_E_BADHANDLE, "this pipeline needs a GPU_VERTEX (or GPU_STORAGE) buffer of vertices");
    }
    if (p->istride) {
        d->nb = get(instances, R_BUFFER);
        if (!d->nb || (d->nb->usage != 1 && d->nb->usage != 4)) return fail(CB_E_BADHANDLE, "this pipeline needs a GPU_VERTEX (or GPU_STORAGE) buffer of instances");
    }
    if (indexed) {
        d->ib = get(indices, R_BUFFER);
        if (!d->ib || d->ib->usage != 2) return fail(CB_E_BADHANDLE, "an indexed draw needs a GPU_INDEX buffer");
    }
    if (bindings) {
        bg = get(bindings, R_BIND);
        if (!bg) return fail(CB_E_BADHANDLE, "not a live binding set");
        if (bg->bind_pipeline != pipeline) return fail(CB_E_BADHANDLE, "this binding set was made for a different pipeline");
        if (!bind_whole(bg)) return fail(CB_E_BADHANDLE, STALE_SET);
    }
    if (p->desc->depth && !pass_depth) return fail(CB_E_BADHANDLE, "this pipeline tests depth, but the pass has none: begin the pass with gpu_begin_depth");
    int form = (!p->desc->depth && pass_depth ? 1 : 0) | (pass_smooth ? 2 : 0);
    WGPURenderPipeline use = pipeline_variant(p, form);
    WGPUBindGroup use_bind = use && bg ? bind_variant(bg, form, use) : NULL;
    if (!use || (bg && !use_bind)) return fail(CB_E_GPU, "this pipeline could not be prepared for this kind of pass");
    if (use != set_pipe) { wgpuRenderPassEncoderSetPipeline(pass, use); set_pipe = use; }
    if (use_bind && use_bind != set_bind) { wgpuRenderPassEncoderSetBindGroup(pass, 0, use_bind, 0, NULL); set_bind = use_bind; }
    if (d->vb && d->vb->buffer != set_vb) { wgpuRenderPassEncoderSetVertexBuffer(pass, 0, d->vb->buffer, 0, (uint64_t)d->vb->bytes); set_vb = d->vb->buffer; }
    /* a pipeline with per-instance attributes only still has an empty slot 0, and
     * the GPU wants a buffer there: give it the instance buffer, which it reads nothing from */
    if (!d->vb && d->nb && d->nb->buffer != set_vb) { wgpuRenderPassEncoderSetVertexBuffer(pass, 0, d->nb->buffer, 0, (uint64_t)d->nb->bytes); set_vb = d->nb->buffer; }
    if (d->nb && d->nb->buffer != set_nb) { wgpuRenderPassEncoderSetVertexBuffer(pass, 1, d->nb->buffer, 0, (uint64_t)d->nb->bytes); set_nb = d->nb->buffer; }
    if (d->ib && d->ib->buffer != set_ib) { wgpuRenderPassEncoderSetIndexBuffer(pass, d->ib->buffer, WGPUIndexFormat_Uint32, 0, (uint64_t)d->ib->bytes); set_ib = d->ib->buffer; }
    return 0;
}

/* one range: `count` vertices (or indices) from `first`, drawn `n` times starting at instance `first_instance`.
 * base: added to every index, so one index buffer can serve many meshes. */
static int draw_range(CbCtx *c, const DrawSet *d, int32_t first, int32_t count, int32_t base, int32_t first_instance, int32_t n) {
    if (first < 0 || count < 0 || count > MAX_DRAW_COUNT || n < 1 || n > MAX_DRAW_COUNT || first_instance < 0 || base < 0)
        return fail(CB_E_BOUNDS, "the draw range is out of bounds");
    if (d->nb && ((int64_t)first_instance + n) * d->p->istride > d->nb->bytes) return fail(CB_E_BOUNDS, "the draw reads past the end of the instance buffer");
    if (d->ib) {
        if (((int64_t)first + count) * 4 > d->ib->bytes) return fail(CB_E_BOUNDS, "the draw reads past the end of the index buffer");
        if (d->vb && (int64_t)base * d->p->vstride >= d->vb->bytes && count) return fail(CB_E_BOUNDS, "the draw starts past the end of the vertex buffer");
    } else if (d->vb && ((int64_t)first + count) * d->p->vstride > d->vb->bytes) {
        return fail(CB_E_BOUNDS, "the draw reads past the end of the vertex buffer");
    }
    c->budget -= (int64_t)count * n / 4096 + 20;
    draws++;
    if (d->ib) wgpuRenderPassEncoderDrawIndexed(pass, (uint32_t)count, (uint32_t)n, (uint32_t)first, base, (uint32_t)first_instance);
    else wgpuRenderPassEncoderDraw(pass, (uint32_t)count, (uint32_t)n, (uint32_t)first, (uint32_t)first_instance);
    return 0;
}

static int draw(CbCtx *c, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t indices, int indexed,
                int32_t first, int32_t count, int32_t base, int32_t first_instance, int32_t n) {
    DrawSet d;
    c->budget -= 80;
    int e = draw_setup(pipeline, bindings, vertices, instances, indices, indexed, &d);
    return e ? e : draw_range(c, &d, first, count, base, first_instance, n);
}

static int g_draw(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t first, int32_t count) { return draw(c, p, b, v, 0, 0, 0, first, count, 0, 0, 1); }
static int g_draw_indexed(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t first, int32_t count) { return draw(c, p, b, v, 0, i, 1, first, count, 0, 0, 1); }
static int g_draw_instanced(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t first, int32_t count, int32_t n) { return draw(c, p, b, v, inst, 0, 0, first, count, 0, 0, n); }
static int g_draw_indexed_instanced(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t i, int32_t first, int32_t count, int32_t n) {
    return draw(c, p, b, v, inst, i, 1, first, count, 0, 0, n);
}
static int g_draw_from(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t first, int32_t count, int32_t first_instance, int32_t n) {
    return draw(c, p, b, v, inst, 0, 0, first, count, 0, first_instance, n);
}
static int g_draw_indexed_from(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t i, int32_t first, int32_t count, int32_t base,
                               int32_t first_instance, int32_t n) {
    return draw(c, p, b, v, inst, i, 1, first, count, base, first_instance, n);
}

/* Many ranges in one call, all with the same pipeline, bindings and buffers:
 * how thousands of separate meshes kept in one big buffer are drawn. Each of
 * the n records is four ints (first, count, first instance, instances), or
 * five for an indexed draw (first, count, base vertex, first instance, instances). */
static int draw_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t i, int indexed, CbSlice list, int32_t n) {
    int width = indexed ? 5 : 4;
    if (n < 0 || (int64_t)n * width > (int64_t)list.n) return fail(CB_E_BOUNDS, "the list holds fewer records than asked for");
    DrawSet d;
    c->budget -= 80;
    int e = draw_setup(p, b, v, inst, i, indexed, &d);
    const int32_t *r = list.p;
    for (int32_t k = 0; !e && k < n; k++, r += width)
        e = indexed ? draw_range(c, &d, r[0], r[1], r[2], r[3], r[4]) : draw_range(c, &d, r[0], r[1], 0, r[2], r[3]);
    return e;
}
static int g_draw_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, CbSlice list, int32_t n) { return draw_list(c, p, b, v, inst, 0, 0, list, n); }
static int g_draw_indexed_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t i, CbSlice list, int32_t n) {
    return draw_list(c, p, b, v, inst, i, 1, list, n);
}

/* later draws of this pass touch only this rectangle */
static int g_scissor(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c;
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    int64_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = (int64_t)x + w, y1 = (int64_t)y + h;
    if (x1 > pass_w) x1 = pass_w;
    if (y1 > pass_h) y1 = pass_h;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    wgpuRenderPassEncoderSetScissorRect(pass, (uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0));
    return 0;
}

/* later draws of this pass are squeezed into this rectangle of the target */
static int g_viewport(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c;
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    if (x < 0 || y < 0 || w < 1 || h < 1 || (int64_t)x + w > pass_w || (int64_t)y + h > pass_h) return fail(CB_E_BOUNDS, "the viewport must lie inside the target");
    wgpuRenderPassEncoderSetViewport(pass, (float)x, (float)y, (float)w, (float)h, 0, 1);
    return 0;
}

/* closes the pass; `submit` 0 throws the work away */
static int end_pass(int submit) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open");
    in_pass = 0;
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    pass = NULL;
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    enc = NULL;
    int bad = scope_end();
    if (cb && submit && !bad) {
        hand_over(cb);
        if (pass_screen) {
            tick_drew = 1;
            carry = 0;              /* cleared, or fetched before it began: the canvas is this frame's now */
            floor_show_gpu(1);
        }
    }
    if (cb) wgpuCommandBufferRelease(cb);
    return bad ? CB_E_GPU : 0;
}

static int g_end(CbCtx *c) { c->budget -= 200; return end_pass(1); }

/* ---- compute ---- */
static int g_run(CbCtx *c, int32_t compute, int32_t bindings, int32_t x, int32_t y, int32_t z) {
    NEED_GPU();
    if (in_pass) return fail(CB_E_BUSY, "a compute step cannot run while a drawing pass is open");
    Res *p = get(compute, R_COMPUTE), *bg = NULL;
    if (!p) return fail(CB_E_BADHANDLE, "not a live compute pipeline");
    if (x < 1 || y < 1 || z < 1 || x > 65535 || y > 65535 || z > 65535) return fail(CB_E_BOUNDS, "each group count must be between 1 and 65535");
    if (bindings) {
        bg = get(bindings, R_BIND);
        if (!bg) return fail(CB_E_BADHANDLE, "not a live binding set");
        if (bg->bind_pipeline != compute) return fail(CB_E_BADHANDLE, "this binding set was made for a different pipeline");
        if (!bind_whole(bg)) return fail(CB_E_BADHANDLE, STALE_SET);
    }
    c->budget -= (int64_t)x * y * z / 16 + 500;
    computes++;
    scope_begin();
    WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev, NULL);
    WGPUComputePassEncoder cp = e ? wgpuCommandEncoderBeginComputePass(e, NULL) : NULL;
    if (cp) {
        wgpuComputePassEncoderSetPipeline(cp, p->compute);
        if (bg) wgpuComputePassEncoderSetBindGroup(cp, 0, bg->bind, 0, NULL);
        wgpuComputePassEncoderDispatchWorkgroups(cp, (uint32_t)x, (uint32_t)y, (uint32_t)z);
        wgpuComputePassEncoderEnd(cp);
        wgpuComputePassEncoderRelease(cp);
    }
    WGPUCommandBuffer cb = e ? wgpuCommandEncoderFinish(e, NULL) : NULL;
    if (e) wgpuCommandEncoderRelease(e);
    int bad = scope_end() || !cb;
    if (cb && !bad) hand_over(cb);
    if (cb) wgpuCommandBufferRelease(cb);
    return bad ? CB_E_GPU : 0;
}

/* ---- bringing a storage buffer's contents back ----
 * The GPU answers later, so this is in two steps: gpu_read_request asks for a
 * copy, and gpu_read_floats / gpu_read_ints return the latest copy that has
 * arrived. Neither waits. */
/* The GPU's answer may arrive on another thread, so it only leaves a note:
 * which buffer (slot and generation) and whether the copy worked. */
static uint32_t read_note[MAX_RES];
static int reads_pending;

static void on_read(WGPUMapAsyncStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u2;
    uintptr_t tag = (uintptr_t)u1;
    uint32_t gen = (uint32_t)(tag >> 16);
    __atomic_store_n(&read_note[tag & 0xFFFF], (gen << 2) | (st == WGPUMapAsyncStatus_Success ? 1u : 2u), __ATOMIC_RELEASE);
}

static int g_read_request(CbCtx *c, int32_t buffer) {
    NEED_GPU();
    Res *r = get(buffer, R_BUFFER);
    if (!r || r->usage != 4) return fail(CB_E_BADHANDLE, "only a GPU_STORAGE buffer can be read back");
    if (r->read_state == 1) return fail(CB_E_BUSY, "the last request for this buffer has not arrived yet");
    c->budget -= r->bytes / 64 + 100;
    scope_begin();
    if (!r->staging) {
        WGPUBufferDescriptor d = { .usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst, .size = (uint64_t)r->bytes };
        r->staging = wgpuDeviceCreateBuffer(dev, &d);
    }
    WGPUCommandEncoder e = r->staging ? wgpuDeviceCreateCommandEncoder(dev, NULL) : NULL;
    if (e) wgpuCommandEncoderCopyBufferToBuffer(e, r->buffer, 0, r->staging, 0, (uint64_t)r->bytes);
    WGPUCommandBuffer cb = e ? wgpuCommandEncoderFinish(e, NULL) : NULL;
    if (e) wgpuCommandEncoderRelease(e);
    int bad = scope_end() || !cb;
    if (cb && !bad) {
        hand_over(cb);
        r->read_state = 1;
        reads_pending++;
        __atomic_store_n(&read_note[r - res], 0, __ATOMIC_RELEASE);
        uintptr_t tag = ((uintptr_t)r->gen << 16) | (uintptr_t)(r - res);
        WGPUBufferMapCallbackInfo mi = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_read, .userdata1 = (void *)tag };
        wgpuBufferMapAsync(r->staging, WGPUMapMode_Read, 0, (size_t)r->bytes, mi);
    }
    if (cb) wgpuCommandBufferRelease(cb);
    return bad ? CB_E_GPU : 0;
}

/* collects copies that have arrived */
static void finish_reads(void) {
    if (!reads_pending) return;
    reads_pending = 0;
    for (uint32_t i = 1; i < res_top; i++) {
        Res *r = &res[i];
        if (r->kind != R_BUFFER || r->read_state != 1) continue;
        uint32_t note = __atomic_load_n(&read_note[i], __ATOMIC_ACQUIRE);
        if ((note >> 2) != r->gen || !(note & 3)) { reads_pending++; continue; }
        if ((note & 3) == 1) {
            const void *src = wgpuBufferGetConstMappedRange(r->staging, 0, (size_t)r->bytes);
            if (!r->cpu) r->cpu = malloc((size_t)r->bytes);
            if (src && r->cpu) { memcpy(r->cpu, src, (size_t)r->bytes); r->have_cpu = 1; }
            wgpuBufferUnmap(r->staging);
        }
        r->read_state = 0;
    }
}

/* copies 4-byte elements from the last copy that arrived; returns how many */
static int32_t g_read(CbCtx *c, int32_t buffer, int32_t offset, CbSlice dst) {
    Res *r = state == 1 ? get(buffer, R_BUFFER) : NULL;
    if (!r || !r->have_cpu || offset < 0 || (offset & 3) || offset >= r->bytes) return 0;
    int64_t n = (r->bytes - offset) / 4;
    if (n > dst.n) n = dst.n;
    c->budget -= n / 16 + 1;
    memcpy(dst.p, r->cpu + offset, (size_t)n * 4);
    return (int32_t)n;
}

static int g_free(CbCtx *c, int32_t h) {
    (void)c;
    uint32_t idx = (uint32_t)h & 0xFFFF;
    if (h <= 0 || idx == 0 || res[idx].kind == R_FREE || res[idx].gen != (uint32_t)h >> 16) return fail(CB_E_BADHANDLE, "not a live GPU object");
    if (in_pass) return fail(CB_E_BUSY, "GPU objects cannot be freed while a pass is open");
    drop(&res[idx]);
    return 0;
}

/* The frame drawn on the screen this tick is finished: it is set aside for the window. */
static void frame_over(void) {
    if (!tick_drew) return;
    tick_drew = 0;
    if (surface_ok && front && canvas) {
        pthread_mutex_lock(&canvas_mu);     /* the presenter is not in the middle of drawing either of them */
        WGPUTexture t = canvas;
        WGPUTextureView v = canvas_view;
        canvas = front;
        canvas_view = front_view;
        front = t;
        front_view = v;
        front_ready = 1;
        pthread_mutex_unlock(&canvas_mu);
        carry = !canvas_aa;     /* antialiased passes write every pixel of the canvas from their own picture */
    }
    frames_sent++;
    WGPUQueueWorkDoneCallbackInfo wi = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_frame_done };
    wgpuQueueOnSubmittedWorkDone(queue, wi);
}

static uint64_t compat_gpu_frame_count(void) { return frames_sent; }

/* gpu_show(): the tick's frame goes to the window now, not at the tick's end,
 * so that what the tick still has to do cannot make it late. Only where the
 * GPU draws onto the window itself; elsewhere, and with nothing drawn, it
 * does nothing and the frame is shown at the tick's end as ever. */
static int32_t g_show(CbCtx *c) {
    (void)c;
    if (state != 1 || in_pass || !tick_drew || !surface_ok) return 0;
    frame_over();
    floor_publish();
    return 1;
}

/* After every tick: a pass left open (an Error on the way, usually) is thrown
 * away, a finished frame is set aside for the window, and whatever the GPU
 * has finished is noticed. `patient` waits for the GPU to catch up, which is
 * what stepping by hand wants: the same steps then always give the same
 * result. A running game never waits. */
static void compat_gpu_tick_end(int patient) {
    if (state != 1) return;
    if (in_pass) end_pass(0);
    frame_over();
    pump();
    finish_reads();
    double deadline = ms_now() + 500;
    while (patient && (frames_in_flight() || reads_pending) && ms_now() < deadline) {
        struct timespec nap = { 0, 200000 };
        nanosleep(&nap, NULL);
        pump();
        finish_reads();
    }
}

/* ---- copying the canvas back, when someone asks ----
 * `cbang shot`, and showing GPU frames where the window cannot take them
 * directly. Waits up to wait_ms; returns RGBA pixels or NULL. */
static WGPUBuffer readback;
static uint8_t *frame_px;
static int readback_w, readback_h, capture_state;   /* 0 idle, 1 waiting, 2 mapped, -1 failed */

static void on_capture(WGPUMapAsyncStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u1; (void)u2;
    __atomic_store_n(&capture_state, st == WGPUMapAsyncStatus_Success ? 2 : -1, __ATOMIC_RELEASE);
}
static int capture_now(void) { return __atomic_load_n(&capture_state, __ATOMIC_ACQUIRE); }

static const uint8_t *compat_gpu_capture(int *w, int *h, int wait_ms) {
    if (state != 1 || in_pass || !frames_sent) return NULL;
    uint32_t row = ((uint32_t)canvas_w * 4 + 255u) & ~255u;
    if (capture_now() == 0) {
        if (!readback || readback_w != canvas_w || readback_h != canvas_h) {
            if (readback) wgpuBufferRelease(readback);
            WGPUBufferDescriptor bd = { .usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst, .size = (uint64_t)row * (uint32_t)canvas_h };
            readback = wgpuDeviceCreateBuffer(dev, &bd);
            uint8_t *px = realloc(frame_px, (size_t)canvas_w * (size_t)canvas_h * 4);
            if (!readback || !px) return NULL;
            frame_px = px;
            readback_w = canvas_w;
            readback_h = canvas_h;
        }
        WGPUTexture latest = front_ready ? front : canvas;      /* the last finished frame */
        if (!latest) return NULL;
        scope_push();
        WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev, NULL);
        WGPUTexelCopyTextureInfo src = { .texture = latest, .aspect = WGPUTextureAspect_All };
        WGPUTexelCopyBufferInfo dst = { .layout = { .bytesPerRow = row, .rowsPerImage = (uint32_t)canvas_h }, .buffer = readback };
        WGPUExtent3D size = { (uint32_t)canvas_w, (uint32_t)canvas_h, 1 };
        WGPUCommandBuffer cb = NULL;
        if (e) {
            wgpuCommandEncoderCopyTextureToBuffer(e, &src, &dst, &size);
            cb = wgpuCommandEncoderFinish(e, NULL);
            wgpuCommandEncoderRelease(e);
        }
        if (quiet_end() || !cb) {
            if (cb) wgpuCommandBufferRelease(cb);
            return NULL;
        }
        hand_over(cb);
        wgpuCommandBufferRelease(cb);
        __atomic_store_n(&capture_state, 1, __ATOMIC_RELEASE);
        WGPUBufferMapCallbackInfo mi = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_capture };
        wgpuBufferMapAsync(readback, WGPUMapMode_Read, 0, (size_t)row * (size_t)canvas_h, mi);
    }
    double deadline = ms_now() + wait_ms;
    while (capture_now() == 1) {
        pump();
        if (capture_now() != 1 || ms_now() >= deadline) break;
        struct timespec nap = { 0, 200000 };
        nanosleep(&nap, NULL);
    }
    if (capture_now() == 1) return NULL;                /* still on its way; the next call picks it up */
    int ok = 0;
    if (capture_now() == 2) {
        if (readback_w == canvas_w && readback_h == canvas_h) {
            const uint8_t *src = wgpuBufferGetConstMappedRange(readback, 0, (size_t)row * (size_t)canvas_h);
            for (int y = 0; src && y < canvas_h; y++) memcpy(frame_px + (size_t)y * (size_t)canvas_w * 4, src + (size_t)y * row, (size_t)canvas_w * 4);
            ok = src != NULL;
        }
        wgpuBufferUnmap(readback);
    }
    __atomic_store_n(&capture_state, 0, __ATOMIC_RELEASE);
    if (!ok) return NULL;
    *w = canvas_w;
    *h = canvas_h;
    return frame_px;
}

/* ---- the window ----
 * The floor's presenter thread calls gpu_window_present for each frame. It
 * draws the last finished frame, or the pixel buffer, onto the window's
 * surface as one textured triangle, keeping the picture's shape. Nothing
 * comes back to the CPU. Only this thread ever waits for the display. */
static WGPUTextureFormat surface_format;
static int surface_w, surface_h;
static void gpu_shutdown_objects(void);
static WGPURenderPipeline blit_pipe;
static WGPUSampler blit_nearest, blit_linear;
static WGPUTexture fb_tex;
static WGPUTextureView fb_view;
static int fb_tex_w, fb_tex_h;
static WGPUBindGroup blit_fb_bind;
static struct { WGPUTextureView view; uint32_t serial; int smooth; WGPUBindGroup bind; } blit_front[2];    /* one for each canvas */
static uint64_t presents, present_skips;
static void *metal_layer;

static const char *blit_wgsl =
    "@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;"
    "struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f };"
    "@vertex fn vs_main(@builtin(vertex_index) i: u32) -> V {"
    "  var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));"
    "  var o: V; o.pos = vec4f(p[i], 0.0, 1.0); o.uv = vec2f((p[i].x + 1.0) * 0.5, 1.0 - (p[i].y + 1.0) * 0.5); return o; }"
    "@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(textureSample(t, s, v.uv).rgb, 1.0); }";

/* kind: 1 a Metal layer (a), 2 an X11 window (a display, b window id), 3 a Wayland surface (a display, b surface).
 * Called once, on the main thread, before anything else uses the GPU. Returns 1 if frames will be shown by the GPU. */
static int compat_gpu_window_attach(int kind, void *a, void *b) {
    if (state) return 0;
    wgpuSetLogCallback(on_log, NULL);
    wgpuSetLogLevel(WGPULogLevel_Off);
    inst = wgpuCreateInstance(NULL);
    if (!inst) return 0;
    WGPUSurfaceSourceMetalLayer metal = { .chain = { .sType = WGPUSType_SurfaceSourceMetalLayer }, .layer = a };
    WGPUSurfaceSourceXlibWindow xlib = { .chain = { .sType = WGPUSType_SurfaceSourceXlibWindow }, .display = a, .window = (uint64_t)(uintptr_t)b };
    WGPUSurfaceSourceWaylandSurface wl = { .chain = { .sType = WGPUSType_SurfaceSourceWaylandSurface }, .display = a, .surface = b };
    WGPUSurfaceDescriptor sd = { .nextInChain = kind == 1 ? &metal.chain : kind == 2 ? &xlib.chain : &wl.chain };
    surface = wgpuInstanceCreateSurface(inst, &sd);
    if (!surface) return 0;
    if (kind == 1) metal_layer = a;
    int ok = gpu_start();
    WGPUSurfaceCapabilities caps = { 0 };
    ok = ok && wgpuSurfaceGetCapabilities(surface, adapter, &caps) == WGPUStatus_Success && caps.formatCount > 0;
    if (ok) {
        surface_format = caps.formats[0];
        for (size_t i = 0; i < caps.formatCount; i++)       /* take the pixels as they are: no sRGB re-encoding */
            if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm || caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) { surface_format = caps.formats[i]; break; }
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        WGPUShaderSourceWGSL src = { .chain = { .sType = WGPUSType_ShaderSourceWGSL }, .code = sv(blit_wgsl) };
        WGPUShaderModuleDescriptor md = { .nextInChain = &src.chain };
        scope_begin();
        WGPUShaderModule m = wgpuDeviceCreateShaderModule(dev, &md);
        WGPUColorTargetState target = { .format = surface_format, .writeMask = WGPUColorWriteMask_All };
        WGPUFragmentState frag = { .module = m, .entryPoint = sv("fs_main"), .targetCount = 1, .targets = &target };
        WGPURenderPipelineDescriptor pd = { 0 };
        pd.vertex.module = m;
        pd.vertex.entryPoint = sv("vs_main");
        pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        pd.multisample.count = 1;
        pd.multisample.mask = 0xFFFFFFFFu;
        pd.fragment = &frag;
        blit_pipe = wgpuDeviceCreateRenderPipeline(dev, &pd);
        WGPUSamplerDescriptor sn = { .addressModeU = WGPUAddressMode_ClampToEdge, .addressModeV = WGPUAddressMode_ClampToEdge, .addressModeW = WGPUAddressMode_ClampToEdge,
                                     .magFilter = WGPUFilterMode_Nearest, .minFilter = WGPUFilterMode_Nearest, .mipmapFilter = WGPUMipmapFilterMode_Nearest,
                                     .lodMaxClamp = 32, .maxAnisotropy = 1 };
        blit_nearest = wgpuDeviceCreateSampler(dev, &sn);
        sn.magFilter = sn.minFilter = WGPUFilterMode_Linear;
        blit_linear = wgpuDeviceCreateSampler(dev, &sn);
        if (m) wgpuShaderModuleRelease(m);
        ok = !scope_end() && blit_pipe && blit_nearest && blit_linear;
    }
    if (!ok) {
        /* This window cannot be drawn to directly. Start over without it: the
         * GPU then comes up on first use, and frames are copied to the window. */
        gpu_shutdown_objects();
        state = 0;
        gpu_msg[0] = 0;
        return 0;
    }
    surface_ok = 1;
    return 1;
}

static int compat_gpu_window_shown(void) { return surface_ok; }

/* the size of the picture being shown, for placing the pointer */
static void compat_gpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h) {
    pthread_mutex_lock(&canvas_mu);
    *w = show_canvas && surface_ok ? canvas_w : fbw;
    *h = show_canvas && surface_ok ? canvas_h : fbh;
    pthread_mutex_unlock(&canvas_mu);
}

static WGPUBindGroup blit_bind(WGPUTextureView view, WGPUSampler sampler) {
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(blit_pipe, 0);
    WGPUBindGroupEntry en[2] = { { .binding = 0, .textureView = view }, { .binding = 1, .sampler = sampler } };
    WGPUBindGroupDescriptor d = { .layout = layout, .entryCount = 2, .entries = en };
    WGPUBindGroup g = wgpuDeviceCreateBindGroup(dev, &d);
    wgpuBindGroupLayoutRelease(layout);
    return g;
}

#ifdef __APPLE__
/* Asking wgpu for the next image of a window that is not being shown can wait
 * for as long as it stays hidden, and wgpu waits holding a lock the game's own
 * GPU work needs: the game would stop with it. So the wait is done here first,
 * with nothing held. The image this takes goes straight back, and wgpu's own
 * request then finds one free. Returns 0 if the display took none in a second. */
static int display_ready(void) {
    void *pool = objc_autoreleasePoolPush();
    void *drawable = ((void *(*)(id, SEL))objc_msgSend)((id)metal_layer, sel_registerName("nextDrawable"));
    objc_autoreleasePoolPop(pool);
    return drawable != NULL;
}
#endif

static void on_present_scope(WGPUPopErrorScopeStatus st, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)st; (void)msg; (void)u2;
    *(int *)u1 = type != WGPUErrorType_NoError;
}

/* Shows one frame: the last finished GPU frame if show_canvas, else the
 * fbw x fbh pixel buffer `fb` (0xAARRGGBB). Runs on the presenter thread and
 * may wait for the display. Returns 1 if a frame was shown. */
static int compat_gpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas) {
    if (!surface_ok || lost) return 0;
    if (!have_presenter) { presenter = pthread_self(); __atomic_store_n(&have_presenter, 1, __ATOMIC_RELEASE); }
    int ww = __atomic_load_n(&window_w, __ATOMIC_RELAXED), wh = __atomic_load_n(&window_h, __ATOMIC_RELAXED);
    if (ww < 1 || wh < 1) { __atomic_add_fetch(&present_skips, 1, __ATOMIC_RELAXED); return 0; }
    /* a window larger than the GPU's largest texture is drawn at that size and stretched; asking for more would be fatal */
    if (ww > MAX_CANVAS) ww = MAX_CANVAS;
    if (wh > MAX_CANVAS) wh = MAX_CANVAS;
    if (ww != surface_w || wh != surface_h) {
        WGPUSurfaceConfiguration cfg = { .device = dev, .format = surface_format, .usage = WGPUTextureUsage_RenderAttachment, .width = (uint32_t)ww,
                                         .height = (uint32_t)wh, .alphaMode = WGPUCompositeAlphaMode_Auto, .presentMode = WGPUPresentMode_Fifo };
        wgpuSurfaceConfigure(surface, &cfg);
        surface_w = ww;
        surface_h = wh;
#ifdef __APPLE__
        /* wgpu asks for a wait without end; one second is long enough to know the display is not taking frames */
        if (metal_layer) ((void (*)(id, SEL, BOOL))objc_msgSend)((id)metal_layer, sel_registerName("setAllowsNextDrawableTimeout:"), YES);
#endif
    }
    if (show_canvas) {
        /* the canvas was just remade and no frame is finished in it yet: leave the last picture up */
        pthread_mutex_lock(&canvas_mu);
        int nothing = !front_ready;
        pthread_mutex_unlock(&canvas_mu);
        if (nothing) { __atomic_add_fetch(&present_skips, 1, __ATOMIC_RELAXED); return 0; }
    }
#ifdef __APPLE__
    if (metal_layer && !display_ready()) { __atomic_add_fetch(&present_skips, 1, __ATOMIC_RELAXED); return 0; }
#endif
    WGPUSurfaceTexture st = { 0 };
    wgpuSurfaceGetCurrentTexture(surface, &st);
    if (st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal && st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
        if (st.texture) wgpuTextureRelease(st.texture);
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_Outdated || st.status == WGPUSurfaceGetCurrentTextureStatus_Lost) surface_w = surface_h = 0;   /* set it up again */
        __atomic_add_fetch(&present_skips, 1, __ATOMIC_RELAXED);
        return 0;
    }
    WGPUBindGroup bind;
    int pw, ph;
    /* everything from here to the hand-over is put together inside one scope, with the lock that goes with it */
    pthread_mutex_lock(&scope_mu);
    wgpuDevicePushErrorScope(dev, WGPUErrorFilter_Validation);
    WGPUTextureView out = wgpuTextureCreateView(st.texture, NULL);
    pthread_mutex_lock(&canvas_mu);
    int from_gpu = show_canvas && front_view && front_ready;
    if (from_gpu) {
        pw = canvas_w;
        ph = canvas_h;
    } else {
        pw = fbw;
        ph = fbh;
    }
    /* the largest rectangle of the picture's shape that fits the window */
    float scale = (float)ww / (float)pw < (float)wh / (float)ph ? (float)ww / (float)pw : (float)wh / (float)ph;
    float vw = (float)pw * scale, vh = (float)ph * scale;
    if (from_gpu) {
        /* whole multiples keep their hard pixel edges; anything else is smoothed */
        int smooth = fabsf(scale - roundf(scale)) > 0.001f, at = -1;
        for (int k = 0; k < 2; k++)
            if (blit_front[k].bind && blit_front[k].view == front_view && blit_front[k].serial == canvas_serial && blit_front[k].smooth == smooth) at = k;
        if (at < 0) {
            /* take the place of one made for a canvas that is gone, else of the one for this canvas */
            at = blit_front[0].bind && blit_front[0].serial == canvas_serial && blit_front[0].view != front_view ? 1 : 0;
            if (blit_front[at].bind) wgpuBindGroupRelease(blit_front[at].bind);
            blit_front[at].bind = blit_bind(front_view, smooth ? blit_linear : blit_nearest);
            blit_front[at].view = front_view;
            blit_front[at].serial = canvas_serial;
            blit_front[at].smooth = smooth;
        }
        bind = blit_front[at].bind;
    } else {
        if (!fb_tex || fb_tex_w != fbw || fb_tex_h != fbh) {
            if (blit_fb_bind) wgpuBindGroupRelease(blit_fb_bind);
            if (fb_view) wgpuTextureViewRelease(fb_view);
            if (fb_tex) wgpuTextureRelease(fb_tex);
            fb_tex = make_texture(fbw, fbh, WGPUTextureFormat_BGRA8Unorm, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst, 1);
            fb_view = fb_tex ? wgpuTextureCreateView(fb_tex, NULL) : NULL;
            blit_fb_bind = fb_view ? blit_bind(fb_view, blit_nearest) : NULL;
            fb_tex_w = fbw;
            fb_tex_h = fbh;
        }
        if (fb_tex && fb) {
            WGPUTexelCopyTextureInfo dst = { .texture = fb_tex, .aspect = WGPUTextureAspect_All };
            WGPUTexelCopyBufferLayout layout = { .bytesPerRow = (uint32_t)fbw * 4, .rowsPerImage = (uint32_t)fbh };
            WGPUExtent3D size = { (uint32_t)fbw, (uint32_t)fbh, 1 };
            wgpuQueueWriteTexture(queue, &dst, fb, (size_t)fbw * (size_t)fbh * 4, &layout, &size);
        }
        bind = blit_fb_bind;
    }
    WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev, NULL);
    WGPURenderPassColorAttachment att = { .view = out, .depthSlice = WGPU_DEPTH_SLICE_UNDEFINED, .loadOp = WGPULoadOp_Clear, .storeOp = WGPUStoreOp_Store,
                                          .clearValue = { 0, 0, 0, 1 } };
    WGPURenderPassDescriptor rd = { .colorAttachmentCount = 1, .colorAttachments = &att };
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(e, &rd);
    if (bind) {
        wgpuRenderPassEncoderSetViewport(rp, floorf(((float)ww - vw) * 0.5f), floorf(((float)wh - vh) * 0.5f), vw, vh, 0, 1);
        wgpuRenderPassEncoderSetPipeline(rp, blit_pipe);
        wgpuRenderPassEncoderSetBindGroup(rp, 0, bind, 0, NULL);
        wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
    }
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(e, NULL);
    wgpuCommandEncoderRelease(e);
    int refused = 1;
    WGPUPopErrorScopeCallbackInfo info = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_present_scope, .userdata1 = &refused };
    wgpuDevicePopErrorScope(dev, info);     /* answers before it returns */
    int shown = cb && !refused && !lost;
    if (shown) hand_over(cb);
    if (cb) wgpuCommandBufferRelease(cb);
    pthread_mutex_unlock(&canvas_mu);       /* held this long so the picture cannot be replaced under the drawing */
    pthread_mutex_unlock(&scope_mu);
    if (shown) wgpuSurfacePresent(surface);
    else __atomic_add_fetch(&present_errors, 1, __ATOMIC_RELAXED);      /* the window's image goes back unused */
    if (out) wgpuTextureViewRelease(out);
    wgpuTextureRelease(st.texture);
    if (shown) __atomic_add_fetch(&presents, 1, __ATOMIC_RELAXED);
    return shown;
}

/* Leave the old objects on the old device. Seed every slot with its last
 * generation, including previously freed slots and those from earlier upgrades. */
static int compat_gpu_resume_devices(DeviceState *d, int load) {
    if (load && d->gpu) {
        if (!gpu_start()) return -1;
        if ((canvas_w != (int)d->width || canvas_h != (int)d->height) && g_resize(NULL, d->width, d->height)) return -1;
        if (d->aa && g_antialias(NULL, 1)) return -1;
    } else if (!load) {
        d->gpu = state == 1;
        d->width = canvas_w;
        d->height = canvas_h;
        d->aa = canvas_aa;
    }
    int live = 0;
    for (int i = 1; i < MAX_RES; i++) {
        if (load) {
            if (d->resources[i] >= (1u << 15)) return -1;
            res[i].gen = d->resources[i];
        } else {
            d->resources[i] = res[i].gen;
            live += res[i].kind != R_FREE;
        }
    }
    return live;
}

static void compat_gpu_stats(Buf *b) {
    if (state != 1) { buf_printf(b, "GPU: %s\n", state ? (gpu_msg[0] ? gpu_msg : "unavailable") : "not used yet"); return; }
    int live = 0;
    for (uint32_t i = 1; i < res_top; i++) live += res[i].kind != R_FREE;
    buf_printf(b, "GPU: canvas %dx%d, %llu frames drawn, %llu refused as busy, %llu draws, %llu compute steps, %d objects, %lld KB%s\n", canvas_w, canvas_h,
               (unsigned long long)frames_sent, (unsigned long long)frames_refused, (unsigned long long)draws, (unsigned long long)computes, live,
               (long long)(total_bytes / 1024), lost ? ", DEVICE LOST" : "");
    if (surface_ok) {
        uint64_t shown = __atomic_load_n(&presents, __ATOMIC_RELAXED), skipped = __atomic_load_n(&present_skips, __ATOMIC_RELAXED),
                 errors = __atomic_load_n(&present_errors, __ATOMIC_RELAXED);
        buf_printf(b, "  shown straight from the GPU: %llu frames, %llu skipped, window %dx%d pixels%s\n", (unsigned long long)shown, (unsigned long long)skipped,
                   __atomic_load_n(&window_w, __ATOMIC_RELAXED), __atomic_load_n(&window_h, __ATOMIC_RELAXED),
                   errors ? xfmt(", %llu display errors", (unsigned long long)errors) : "");
    }
    pthread_mutex_lock(&recipe_mu);
    uint64_t ahead = warmed;
    double ahead_ms = warm_ms;
    pthread_mutex_unlock(&recipe_mu);
    if (ahead) buf_printf(b, "  %llu changed shader files were compiled ahead of their swap, in the background (%.0f ms in all)\n", (unsigned long long)ahead, ahead_ms);
    static const char *names[3] = { "shaders", "pipelines", "binding sets" };
    for (int k = 0; k < 3; k++)
        if (build_n[k])
            buf_printf(b, "  %-12s built %llu times inside a tick: %.1f ms on average, %.1f ms at worst, %.1f ms the last time\n", names[k],
                       (unsigned long long)build_n[k], build_sum[k] / (double)build_n[k], build_max[k], build_last[k]);
}

/* releases everything made on the device, and the device */
static void gpu_shutdown_objects(void) {
    if (in_pass) end_pass(0);
    for (uint32_t i = 1; i < res_top; i++)
        if (res[i].kind != R_FREE) drop(&res[i]);
    if (surface && surface_w) wgpuSurfaceUnconfigure(surface);
    for (int k = 0; k < 2; k++) if (blit_front[k].bind) wgpuBindGroupRelease(blit_front[k].bind);
    memset(blit_front, 0, sizeof blit_front);
    if (blit_fb_bind) wgpuBindGroupRelease(blit_fb_bind);
    if (fb_view) wgpuTextureViewRelease(fb_view);
    if (fb_tex) wgpuTextureRelease(fb_tex);
    if (blit_pipe) wgpuRenderPipelineRelease(blit_pipe);
    if (blit_nearest) wgpuSamplerRelease(blit_nearest);
    if (blit_linear) wgpuSamplerRelease(blit_linear);
    if (canvas_view) wgpuTextureViewRelease(canvas_view);
    if (canvas) wgpuTextureRelease(canvas);
    if (canvas_depth_view) wgpuTextureViewRelease(canvas_depth_view);
    if (canvas_depth) wgpuTextureRelease(canvas_depth);
    if (front_view) wgpuTextureViewRelease(front_view);
    if (front) wgpuTextureRelease(front);
    if (canvas_smooth_view) wgpuTextureViewRelease(canvas_smooth_view);
    if (canvas_smooth) wgpuTextureRelease(canvas_smooth);
    canvas_smooth_view = NULL;
    canvas_smooth = NULL;
    if (readback) wgpuBufferRelease(readback);
    if (surface) wgpuSurfaceRelease(surface);
    if (queue) wgpuQueueRelease(queue);
    if (scratch) wgpuDeviceRelease(scratch);
    if (dev) wgpuDeviceRelease(dev);
    if (adapter) wgpuAdapterRelease(adapter);
    if (inst) wgpuInstanceRelease(inst);
    blit_fb_bind = NULL;
    fb_view = canvas_view = canvas_depth_view = front_view = NULL;
    fb_tex = canvas = canvas_depth = front = NULL;
    blit_pipe = NULL;
    blit_nearest = blit_linear = NULL;
    readback = NULL;
    surface = NULL;
    queue = NULL;
    scratch = NULL;
    dev = NULL;
    adapter = NULL;
    inst = NULL;
    surface_ok = surface_w = surface_h = 0;
    free(frame_px);
    frame_px = NULL;
}

/* The program starts again (restart()): every object it made is let go, as
 * gpu_free would, and the canvas is as a fresh start finds it. The finished
 * frame stays on the window until the program draws a new one. */
static void compat_gpu_restart(void) {
    if (state != 1) return;
    if (in_pass) end_pass(0);
    for (uint32_t i = 1; i < res_top; i++)
        if (res[i].kind != R_FREE) drop(&res[i]);
    reads_pending = 0;
    if (canvas_w != default_w || canvas_h != default_h || canvas_aa) {
        canvas_aa = 0;
        if (make_canvas(default_w, default_h)) { canvas_w = default_w; canvas_h = default_h; }   /* made again when next drawn into */
    }
}

static void compat_gpu_shutdown(void) {
    if (state != 1) return;
    state = -1;
    gpu_shutdown_objects();
}

#endif

static int32_t g_window_width(CbCtx *c) {
    (void)c;
    int w = __atomic_load_n(&window_w, __ATOMIC_RELAXED);
    return w > 0 ? w : g_width(c);
}

static int32_t g_window_height(CbCtx *c) {
    (void)c;
    int h = __atomic_load_n(&window_h, __ATOMIC_RELAXED);
    return h > 0 ? h : g_height(c);
}

static void compat_gpu_fill_host(CbHost *h) {
    h->gpu_ok = g_ok;
    h->gpu_width = g_width;
    h->gpu_height = g_height;
    h->gpu_message = g_message;
    h->gpu_resize = g_resize;
    h->gpu_shader = g_shader;
    h->gpu_buffer = g_buffer;
    h->gpu_write_floats = g_write;
    h->gpu_write_ints = g_write;
    h->gpu_texture = g_texture;
    h->gpu_texture_write = g_texture_write;
    h->gpu_pipeline = g_pipeline;
    h->gpu_bind = g_bind;
    h->gpu_begin = g_begin;
    h->gpu_resume = g_resume;
    h->gpu_draw = g_draw;
    h->gpu_draw_indexed = g_draw_indexed;
    h->gpu_end = g_end;
    h->gpu_free = g_free;
    h->gpu_pipeline_with = g_pipeline_with;
    h->gpu_texture_with = g_texture_with;
    h->gpu_texture_write_rect = g_texture_write_rect;
    h->gpu_texture_write_bytes = g_texture_write_bytes;
    h->gpu_texture_write_floats = g_texture_write_floats;
    h->gpu_begin_depth = g_begin_depth;
    h->gpu_resume_depth = g_resume_depth;
    h->gpu_begin_targets = g_begin_targets;
    h->gpu_draw_instanced = g_draw_instanced;
    h->gpu_draw_indexed_instanced = g_draw_indexed_instanced;
    h->gpu_scissor = g_scissor;
    h->gpu_viewport = g_viewport;
    h->gpu_antialias = g_antialias;
    h->gpu_draw_from = g_draw_from;
    h->gpu_draw_indexed_from = g_draw_indexed_from;
    h->gpu_draw_list = g_draw_list;
    h->gpu_draw_indexed_list = g_draw_indexed_list;
    h->gpu_texture_array = g_texture_array;
    h->gpu_texture_3d = g_texture_3d;
    h->gpu_busy = g_busy;
    h->gpu_show = g_show;
    h->gpu_texture_write_layer = g_texture_write_layer;
    h->gpu_compute = g_compute;
    h->gpu_run = g_run;
    h->gpu_read_request = g_read_request;
    h->gpu_read_floats = g_read;
    h->gpu_read_ints = g_read;
    h->window_width = g_window_width;
    h->window_height = g_window_height;
}

#include "gpu_dispatch.h"
