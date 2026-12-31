/* Metal floor. Game and presenter share a serial queue. Only the presenter
 * acquires drawables. Each open render pass owns a separate command buffer,
 * so abandoning it leaves completed passes and ordered writes intact. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include "queue.h"
#ifdef CB_METAL_STAGE_CACHE
#include "stage_cache.h"
#else
#include "gpu_shader.h"
#define cb_stage_validate cb_shader_validate
#define cb_stage_translate cb_shader_translate
#endif
#import <Metal/Metal.h>
#import <dispatch/dispatch.h>
#import <QuartzCore/CABase.h>
#import <QuartzCore/CAMetalLayer.h>
#include <math.h>
#include <pthread.h>
#include <time.h>

static _Thread_local char gpu_msg[1024] = "";

static void set_msg(const char *text, size_t n) {
    if (n >= sizeof gpu_msg) n = sizeof gpu_msg - 1;
    memcpy(gpu_msg, text, n);
    gpu_msg[n] = 0;
}

static int fail(int code, const char *why) {
    set_msg(why, strlen(why));
    return code;
}

static int window_w, window_h;      /* the window in physical pixels, told to us by the floor */

#define MAX_RES 65536
#define MAX_CANVAS 8192
#define MAX_TEXTURE 8192
#define MAX_BUFFER_BYTES (256 * 1024 * 1024)
#define MAX_DRAW_COUNT (64 * 1024 * 1024)
#define MAX_ATTRS 8
#define MAX_TARGETS 4

/* texture formats a program can ask for; the codes are part of the floor */
enum { F_RGBA8 = 1, F_R8, F_RGBA16F, F_RGBA32F, F_R32F, F_DEPTH, F_COUNT };
static const struct { MTLPixelFormat fmt; int bytes; int target; } formats[F_COUNT] = {
    { 0, 0, 0 },
    { MTLPixelFormatRGBA8Unorm, 4, 1 },
    { MTLPixelFormatR8Unorm, 1, 1 },
    { MTLPixelFormatRGBA16Float, 8, 1 },
    { MTLPixelFormatRGBA32Float, 16, 1 },
    { MTLPixelFormatR32Float, 4, 1 },
    { MTLPixelFormatDepth32Float, 4, 0 },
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

/* Compiled stages belong to the pipeline. Its WGSL source handle can go
 * away before another depth or multisample variant is needed. */
typedef struct {
    id<MTLFunction> function;
    CbShader info;
} Stage;

/* Only the CPU writes uniforms. A binding set retains the current name,
 * while Metal retains the exact buffer version recorded by each encoder. */
typedef struct {
    id<MTLBuffer> buffer;
    uint64_t bound;             /* pass at last bind, zero while CPU-writable */
    unsigned size, refs;
    uint8_t bytes[];
} Uniform;

typedef struct {
    id object;
    uint32_t size;
    Uniform *uniform;
} Entry;

typedef struct {
    int kind;
    uint32_t gen;
    int64_t bytes;
    char *source;
    size_t len;
    Stage *stages[3];       /* vertex, fragment, and a strip pipeline's plain vertex stage once a draw needs it */
    int strip;              /* stages[0] takes one indexed draw for all instances (CB_STRIP_VERTEX) */
    int required;
    char text_hash[33];     /* which text a shader was made from */
    id<MTLBuffer> buffer, staging, cpu;
    Uniform *uniform;
    id<MTLCommandBuffer> read;
    int usage, pending;
    uint32_t *indices, index_max;
    id<MTLTexture> texture, smooth;
    id<MTLSamplerState> sampler;
    int w, h, format, mips, samples, cube, layers, vol;
    id<MTLRenderPipelineState> variant[8];  /* bits: a depth buffer it ignores, antialiased, plain instances */
    id<MTLComputePipelineState> compute;
    PipeDesc *desc;
    int vstride, istride;
    Entry *entries;
    int nentries;
    uint64_t writable;
    int bind_pipeline;      /* the pipeline handle a binding set was made for */
    int32_t made_of[CB_GPU_BINDINGS];    /* ... and the buffers and textures it holds: it is only usable while all are alive */
    int nmade;
} Res;

static Res res[MAX_RES];
static _Atomic int state;           /* 0 not tried, 1 working, -1 unavailable */
static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLDepthStencilState> depths[5];
static int64_t total_bytes;
static const int max_layers = 2048;
static _Atomic int lost;
static uint64_t presents, present_skips, present_errors, present_us;     /* us: the GPU's time for them */
static CAMetalLayer *layer;
static id<MTLTexture> canvas, canvas_depth, front, canvas_smooth;
/* the canvas: what a pass on the screen draws into */
static pthread_mutex_t canvas_mu = PTHREAD_MUTEX_INITIALIZER;   /* the presenter reads it while the game may replace it */
/* With a window there are two canvases taking turns. `canvas` is the one being
 * drawn into; `front` is the last finished frame, the one the window shows.
 * They change places when a tick that drew ends, so the window never shows a
 * frame the program is halfway through, and nothing is copied. */
static int front_ready;     /* front holds a finished frame */
static double front_begun;  /* when its tick was due to begin (CACurrentMediaTime) */
/* the pictures on their way to the display, and from how long each waited there when the ticks should begin (queue.h) */
static pthread_mutex_t queue_mu = PTHREAD_MUTEX_INITIALIZER;
static Queue shown_queue;
static Line line;              /* the same of a program that sleeps between its ticks */
static double ready_at[64];     /* by the number of the picture: when the GPU was done with it */
static unsigned pictures_sent;
static int carry;           /* the canvas does not hold the last frame's picture: a pass that keeps what is there must fetch it first */
static int canvas_aa, canvas_made_aa;   /* antialiased: passes on the screen draw four samples a pixel, averaged into the canvas */
static int surface_ok;
static int canvas_w = 960, canvas_h = 720, canvas_made_w, canvas_made_h;
static int default_w = 960, default_h = 720;    /* the canvas a program starts with */

void gpu_set_default_size(int w, int h) {
    if (state || w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return;
    canvas_w = default_w = w;
    canvas_h = default_h = h;
}

/* frames: how many were handed to the GPU, and how many it has finished.
 * The GPU reports from whichever thread happens to be talking to it, so
 * frames_finished is only touched atomically. */
static uint64_t frames_sent, frames_finished, frames_refused, draws, computes;
static int tick_drew;       /* a pass on the screen was handed over during this tick */

static id<MTLCommandBuffer> render, batch;
static id<MTLBlitCommandEncoder> blit;
static id<MTLRenderCommandEncoder> pass;
static int pass_count, pass_bad, clipped;
static unsigned pass_forgets;             /* one bit per target, the depth after the last colour */
static int32_t pass_formats[MAX_TARGETS], pass_targets[MAX_TARGETS+1];
static Res *set_pipe, *set_bind, *set_vb, *set_nb;
static int set_form;
static int64_t set_first;            /* a strip's first vertex as last bound, -1 for none */
static int in_pass, pass_screen, pass_w, pass_h, pass_depth, pass_smooth;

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

static int metal_error(NSError *error, const char *fallback) {
    return fail(CB_E_GPU, error.localizedDescription.UTF8String ?: fallback);
}

static id<MTLTexture> new_texture(int w, int h, MTLPixelFormat format, int levels, int samples,
                                  MTLTextureType type, int layers, int depth) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = samples == 4 ? MTLTextureType2DMultisample : type;
    d.width = w;
    d.height = h;
    d.depth = depth;
    d.arrayLength = layers;
    d.pixelFormat = format;
    d.mipmapLevelCount = levels;
    d.sampleCount = samples;
    d.storageMode = MTLStorageModePrivate;
    d.usage = samples == 4 ? MTLTextureUsageRenderTarget : MTLTextureUsageShaderRead |
              (type == MTLTextureType2D ? MTLTextureUsageRenderTarget : 0);
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    [d release];
    return t;
}

static id<MTLTexture> target(int w, int h, int fmt, int aa) {
    return new_texture(w, h, formats[fmt].fmt, 1, aa ? 4 : 1, MTLTextureType2D, 1, 1);
}

static int make_canvas(int w, int h) {
    if (canvas && canvas_made_w == w && canvas_made_h == h && canvas_made_aa == canvas_aa) return 0;
    id<MTLTexture> a = target(w,h,F_RGBA8,0);
    id<MTLTexture> b = layer ? target(w,h,F_RGBA8,0) : nil;
    id<MTLTexture> aa = canvas_aa ? target(w,h,F_RGBA8,1) : nil;
    if (!a || (layer && !b) || (canvas_aa && !aa)) {
        [a release]; [b release]; [aa release];
        return fail(CB_E_GPU, "Metal could not allocate the canvas");
    }
    pthread_mutex_lock(&canvas_mu);
    [canvas release]; [front release]; [canvas_smooth release]; [canvas_depth release];
    canvas = a; front = b; canvas_smooth = aa; canvas_depth = nil;
    canvas_made_w = canvas_w = w;
    canvas_made_h = canvas_h = h;
    canvas_made_aa = canvas_aa;
    front_ready = carry = 0;
    pthread_mutex_unlock(&canvas_mu);
    return 0;
}

#ifdef CB_METAL_STAGE_CACHE
/* Device drivers ship with macOS. Include its build, the device and
 * its thread limits, and the same math policy as compile_stage. */
static void open_stage_cache(void) {
    if (@available(macOS 10.13,*)) {
        const char *os = [NSProcessInfo processInfo].operatingSystemVersionString.UTF8String;
        const char *math = getenv("CBANG_METAL_MATH");
        MTLSize max = dev.maxThreadsPerThreadgroup;
        char key[512];
        if (!os || !dev.registryID) return;
        int n = snprintf(key,sizeof key,"%s/%llu/%zu/%zu/%zu/%d",os,(unsigned long long)dev.registryID,
                         (size_t)max.width,(size_t)max.height,(size_t)max.depth,math && !strcmp(math,"precise"));
        if (n > 0 && (size_t)n < sizeof key) cb_stage_open(cb_program_dir(),CB_MSL,key,(size_t)n);
    }
}
#endif

static int gpu_start(void) {
    if (state) return state == 1 && !lost;
    @autoreleasepool {
        state = -1;
        dev = MTLCreateSystemDefaultDevice();
        queue = [dev newCommandQueueWithMaxCommandBufferCount:128];
        if (!queue || ![dev supportsTextureSampleCount:4]) {
            fail(CB_E_NOGPU, "no suitable Metal device");
            return 0;
        }
        MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
        for (int i = 0; i < 5; i++) {
            d.depthCompareFunction = i == 0 ? MTLCompareFunctionAlways : i == 3 ? MTLCompareFunctionLessEqual :
                                     i == 4 ? MTLCompareFunctionEqual : MTLCompareFunctionLess;
            d.depthWriteEnabled = i == 1 || i == 3;
            depths[i] = [dev newDepthStencilStateWithDescriptor:d];
            if (!depths[i]) { [d release]; return 0; }
        }
        [d release];
        if (make_canvas(canvas_w,canvas_h)) return 0;
#ifdef CB_METAL_STAGE_CACHE
        open_stage_cache();
#endif
        state = 1;
        return 1;
    }
}

#define NEED_GPU() do { if (!gpu_start()) return gpu_msg[0] ? CB_E_NOGPU : fail(CB_E_NOGPU, "no GPU is available"); } while (0)

/* Metal's queue blocks once its command buffer pool fills. Keep headroom
 * for the presenter and return Busy before the game can reach that limit. */
enum { COMMAND_LIMIT = 120, UPLOAD_PAGE = 1024 * 1024 };
static unsigned submitted, command_errors;
static uint64_t gpu_time_us, gpu_samples;
static int frame_us;

/* One screen frame can span a dozen command buffers (including a scaled
 * world and a separate composite). Retain the counter through every callback.
 * A tick with no screen submission must not charge its work to a later one. */
typedef struct {
    unsigned refs;
    int screen;
    uint64_t first, last;
} FrameTime;
static FrameTime *timing;

static int32_t g_frame_us(CbCtx *c) { (void)c; return __atomic_load_n(&frame_us, __ATOMIC_ACQUIRE); }

static void release_timing(FrameTime *t) {
    if (!t || __atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL)) return;
    uint64_t us = t->last - t->first;
    if (t->screen && t->first && us && us < 60000000) {
        __atomic_store_n(&frame_us, (int)us, __ATOMIC_RELEASE);
        __atomic_add_fetch(&gpu_time_us, us, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gpu_samples, 1, __ATOMIC_RELEASE);
    }
    free(t);
}

static void close_timing(int screen) {
    if (timing) {
        timing->screen = screen;
        release_timing(timing);
        timing = NULL;
    }
}
static id<MTLBuffer> arena;
static size_t used;

/* The memory that writes go through (the arena, and the versions of a uniform) is used again once the GPU is done with it:
 * asking the system for a new buffer, touching its memory for the first time and giving it back took a tenth of a
 * millisecond a frame, and now and then several. A buffer let go of waits here under the number of the command buffer being
 * recorded, the last that may read it. Command buffers finish in order as a rule; done_marks holds for any order. */
enum { SPARE_LIMIT = 256, SPARE_BYTES = 64 * 1024 * 1024 };
static struct { id<MTLBuffer> buffer; uint64_t last; } spare[SPARE_LIMIT];     /* the one let go of longest ago first */
static unsigned nspare;
static size_t spare_bytes;
static uint64_t batch_no = 1, batches_done;     /* the one being recorded; all up to batches_done have finished */
static uint64_t done_marks[256];                /* COMMAND_LIMIT is well below this */

static void batch_done(uint64_t no) { __atomic_store_n(&done_marks[no & 255], no, __ATOMIC_RELEASE); }

static id<MTLBuffer> take_shared(size_t size) {
    while (batches_done + 1 < batch_no && __atomic_load_n(&done_marks[(batches_done + 1) & 255], __ATOMIC_ACQUIRE) == batches_done + 1) batches_done++;
    for (unsigned i = 0; i < nspare && spare[i].last <= batches_done; i++) {
        if (spare[i].buffer.length != size) continue;
        id<MTLBuffer> b = spare[i].buffer;
        spare_bytes -= size;
        nspare--;
        memmove(&spare[i], &spare[i + 1], (nspare - i) * sizeof spare[0]);
        return b;
    }
    return [dev newBufferWithLength:size options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
}

static void drop_spares(unsigned n) {
    for (unsigned i = 0; i < n; i++) { spare_bytes -= spare[i].buffer.length; [spare[i].buffer release]; }
    nspare -= n;
    memmove(spare, spare + n, nspare * sizeof spare[0]);
}

/* Takes over the caller's reference. */
static void give_shared(id<MTLBuffer> b) {
    if (!b) return;
    if (b.length > UPLOAD_PAGE) { [b release]; return; }        /* a one-shot upload: Metal keeps it until it is read */
    while (nspare == SPARE_LIMIT || (nspare && spare_bytes + b.length > SPARE_BYTES)) drop_spares(1);
    spare[nspare].buffer = b;
    spare[nspare++].last = batch_no;
    spare_bytes += b.length;
}

static id<MTLCommandBuffer> new_command(void) {
    if (__atomic_load_n(&submitted, __ATOMIC_RELAXED) >= COMMAND_LIMIT) return nil;
    @autoreleasepool { return [[queue commandBuffer] retain]; }
}

static void end_blit(void) {
    [blit endEncoding];
    [blit release];
    blit = nil;
}

/* Storage uploads often wait on earlier vertex and compute reads,
 * while textures are still live in fragments. Avoid giving both types
 * the union of these dependencies. Group consecutive copies, preserving
 * their order, and bound the cost of an alternating upload stream. */
static unsigned blit_splits;
static int begin_blit(int storage) {
    static int previous;
    if (blit) {
        if (storage == previous || blit_splits >= 32) return 0;
        end_blit();
        blit_splits++;
    }
    previous = storage;
    if (!batch) batch = new_command();
    if (!batch) return fail(CB_E_BUSY, "Metal command queue is full");
    @autoreleasepool { blit = [[batch blitCommandEncoder] retain]; }
    return blit ? 0 : fail(CB_E_GPU, "could not begin a Metal copy");
}

/* Normal command buffers retain everything they use through completion.
 * Callbacks never dereference a resource slot, which may have been reused. */
static void flush(int frame) {
    if (!batch) return;
    end_blit();
    __atomic_add_fetch(&submitted, 1, __ATOMIC_RELAXED);
    if (!timing) {
        timing = calloc(1, sizeof *timing);
        if (timing) timing->refs = 1;
    }
    uint64_t no = batch_no++;
    FrameTime *t = timing;
    if (t) __atomic_add_fetch(&t->refs, 1, __ATOMIC_RELAXED);
    [batch addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        if (cb.status == MTLCommandBufferStatusError) {
            if (cb.error.code == MTLCommandBufferErrorDeviceRemoved) lost = 1;
            __atomic_add_fetch(&command_errors, 1, __ATOMIC_RELAXED);
        }
        if (t) {
            // GPU execution of adjacent passes overlaps. Measure the span once.
            double begin = cb.GPUStartTime, end = cb.GPUEndTime;
            if (begin > 0.0 && end > begin && end < 1e12) {
                uint64_t a = (uint64_t)(begin * 1000000.0), b = (uint64_t)(end * 1000000.0);
                uint64_t first = __atomic_load_n(&t->first, __ATOMIC_RELAXED);
                while ((!first || a < first) && !__atomic_compare_exchange_n(&t->first,
                    &first, a, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
                uint64_t last = __atomic_load_n(&t->last, __ATOMIC_RELAXED);
                while (b > last && !__atomic_compare_exchange_n(&t->last,
                    &last, b, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
            }
            release_timing(t);
        }
        batch_done(no);
        if (frame) __atomic_add_fetch(&frames_finished, 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&submitted, 1, __ATOMIC_RELAXED);
    }];
    [batch commit];
    [batch release]; batch = nil;
    /* A large one-shot upload has consumed its whole buffer. Metal now
     * owns the in-flight reference, so the floor need not keep it around. */
    if (used >= UPLOAD_PAGE) { give_shared(arena); arena = nil; used = 0; }
}

/* Suballocate consecutive writes from shared memory. Never touch the same
 * bytes twice, even when the destination is rewritten several times a tick. */
static int stage(size_t n, size_t alignment, size_t *offset, int storage) {
    used = (used + alignment - 1) & ~(alignment - 1);
    int e = begin_blit(storage);
    if (e) return e;
    if (!arena || used + n > arena.length) {
        if (n > dev.maxBufferLength) return fail(CB_E_NOMEM, "upload exceeds the Metal buffer limit");
        give_shared(arena);
        arena = take_shared(MAX(n, (size_t)UPLOAD_PAGE));
        used = 0;
        if (!arena) return fail(CB_E_NOMEM, "out of Metal upload memory");
    }
    *offset = used;
    used += n;
    return 0;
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

static uint16_t pending[MAX_RES];
static int reads_pending;

/* Cap CPU mirrors and the new buffers created between two screen frames.
 * Allow at least one 16 KiB page per allocation, even for tiny uniforms. */
enum { UNIFORM_LIMIT = 16 * 1024 * 1024 };
static unsigned uniform_bytes, uniform_upload;
static uint64_t uniform_pass = 1;

static void release_uniform(Uniform *u) {
    if (!u || --u->refs) return;
    uniform_bytes -= u->size;
    [u->buffer release];
    free(u);
}

static void release_stages(Res *r) {
    for (int i = 0; i < 3; i++) if (r->stages[i]) {
        [r->stages[i]->function release];
        free(r->stages[i]);
        r->stages[i] = NULL;
    }
    for (int i = 0; i < 8; i++) { [r->variant[i] release]; r->variant[i] = nil; }
}

static void drop(Res *r) {
    free(r->source);
    free(r->indices);
    release_stages(r);
    if (r->pending) {
        int i = r->pending - 1;
        pending[i] = pending[--reads_pending];
        res[pending[i]].pending = i + 1;
    }
    if (r->uniform) release_uniform(r->uniform);
    else [r->buffer release];
    [r->staging release]; [r->cpu release]; [r->read release];
    [r->texture release]; [r->smooth release]; [r->sampler release];
    [r->compute release];
    free(r->desc);
    for (int i = 0; i < r->nentries; i++) {
        [r->entries[i].object release];
        release_uniform(r->entries[i].uniform);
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

static int g_buffer(CbCtx *c, int32_t bytes, int32_t usage, int32_t *out) {
    NEED_GPU();
    if (bytes < 4 || bytes > MAX_BUFFER_BYTES) return fail(CB_E_BOUNDS, "a buffer must be between 4 bytes and 256 MB");
    if (usage < 1 || usage > 4) return fail(CB_E_BOUNDS, "the buffer kind must be GPU_VERTEX, GPU_INDEX, GPU_UNIFORM or GPU_STORAGE");
    int64_t size = ((int64_t)bytes + 3) & ~(int64_t)3;
    if (total_bytes + size > CB_GPU_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_BUFFER, &r, out);
    if (e) return e;
    r->usage = usage;
    if (usage == 2 && !(r->indices = calloc(1,size))) {
        drop(r);
        return fail(CB_E_NOMEM, "could not allocate index validation data");
    }
    /* A small uniform starts with its first CPU-writable version. Do
     * not create a private buffer only to replace it on the first write. */
    if (usage == 3 && size <= 65536 && uniform_bytes + size <= UNIFORM_LIMIT) {
        Uniform *u = NULL;
        if (@available(macOS 10.15,*)) {
            if (dev.hasUnifiedMemory) u = calloc(1, sizeof *u + size);
        }
        if (u) {
            r->buffer = [dev newBufferWithLength:size options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
            if (r->buffer) {
                u->refs = 1;
                u->size = size;
                u->buffer = r->buffer;
                r->uniform = u;
                uniform_bytes += size;
            } else free(u);
        }
    }
    if (!r->buffer) r->buffer = [dev newBufferWithLength:size options:MTLResourceStorageModePrivate];
    if (!r->buffer) { drop(r); return fail(CB_E_NOMEM, "could not allocate Metal buffer"); }
    r->bytes = size;
    total_bytes += size;
    return 0;
}

/* Only the CPU can write GPU_INDEX. Keep a mirror to check vertex fetches.
 * Most meshes fit even at their largest index. For submeshes check just the
 * requested span. A strip reserves UINT32_MAX for primitive restart. */
typedef struct { Res *ib; int first, count; uint32_t limit; int strip; } IndexRange;
static IndexRange *ranges;
static size_t nranges, capacity;
static int indices_changed;

static int valid_indices(IndexRange range) {
    if (range.ib->index_max < range.limit) return 1;
    const uint32_t *src = range.ib->indices + range.first;
    for (int i = 0; i < range.count; i++)
        if (src[i] >= range.limit && !(range.strip && src[i] == UINT32_MAX)) return 0;
    return 1;
}

/* Until the first bind a fresh version can accept multiple partial writes.
 * Keep ordered blits for the rest of an open pass once the uniform was
 * bound. A late write must still reach its already recorded draws. Once
 * that pass ends, Metal owns the old buffer through command completion. */
static int write_uniform(Res *r, int offset, const void *data, size_t n) {
    Uniform *u = r->uniform;
    if (u->bound) {
        unsigned charge = (u->size + 16383u) & ~16383u;
        if ((in_pass && u->bound == uniform_pass) || uniform_upload + charge > UNIFORM_LIMIT) return 0;
        id<MTLBuffer> fresh = take_shared(u->size);
        if (!fresh) return 0;
        uniform_upload += charge;
        give_shared(u->buffer);
        u->buffer = r->buffer = fresh;
        u->bound = 0;
        memcpy(u->bytes + offset, data, n);
        memcpy(fresh.contents, u->bytes, u->size);
    } else {
        memcpy(u->bytes + offset, data, n);
        memcpy((uint8_t *)u->buffer.contents + offset, data, n);
    }
    return 1;
}

/* data is 4-byte elements: float or int */
static int g_write(CbCtx *c, int32_t buffer, int32_t offset, CbSlice data) {
    NEED_GPU();
    Res *r = get(buffer, R_BUFFER);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU buffer");
    int64_t n = (int64_t)data.n * 4;
    if (offset < 0 || (offset & 3) || offset + n > r->bytes) return fail(CB_E_BOUNDS, "the write does not fit in the buffer (offsets are in bytes and multiples of 4)");
    c->budget -= n / 64 + 10;
    if (!n) return 0;
    size_t start;
    if (r->uniform && write_uniform(r,offset,data.p,n)) return 0;
    int e = stage(n, 4, &start, r->usage == 4);
    if (e) return e;
    if (r->indices) {
        uint32_t *dst = r->indices + offset/4;
        uint32_t largest = offset == 0 && n == r->bytes ? 0 : r->index_max;
        for (uint32_t i = 0; i < data.n; i++) {
            uint32_t value;
            memcpy(&value,(const uint8_t *)data.p + (size_t)i*4,4);
            dst[i] = value;
            if (value > largest) largest = value;
        }
        r->index_max = largest;
        if (in_pass && nranges) indices_changed = 1;
    }
    if (r->uniform) {
        r->uniform->bound = uniform_pass;
        memcpy(r->uniform->bytes + offset, data.p, n);
    }
    memcpy((uint8_t *)arena.contents + start, data.p, n);
    [blit copyFromBuffer:arena sourceOffset:start toBuffer:r->buffer destinationOffset:offset size:n];
    return 0;
}

static id<MTLSamplerState> new_sampler(int flags, int format, int mips) {
    /* a float texture with 32 bits per channel cannot be filtered; a depth texture is compared against */
    int filterable = format != F_RGBA32F && format != F_R32F;
    int sharp = (flags & 32) && filterable && format != F_DEPTH;       /* stays sharp seen at a slant; needs smooth filtering throughout */
    int linear = ((flags & 1) || sharp) && filterable;
    MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
    d.minFilter = d.magFilter = linear || format == F_DEPTH ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.sAddressMode = d.tAddressMode = d.rAddressMode = (flags & 2) ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
    d.mipFilter = (mips > 1 && linear) || sharp ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
    d.maxAnisotropy = sharp ? 16 : 1;
    if (format == F_DEPTH) d.compareFunction = MTLCompareFunctionLessEqual;
    id<MTLSamplerState> s = [dev newSamplerStateWithDescriptor:d];
    [d release];
    return s;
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
    if (total_bytes + size > CB_GPU_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_TEXTURE, &r, out);
    if (e) return e;
    MTLTextureType type = cube ? MTLTextureTypeCube : layers ? MTLTextureType2DArray : MTLTextureType2D;
    r->texture = new_texture(w,h,formats[format].fmt,mips,format == F_DEPTH && smooth ? 4 : 1,type,layers ?: 1,1);
    if (smooth && format != F_DEPTH) r->smooth = target(w,h,format,1);
    r->sampler = new_sampler(flags,format,mips);
    if (!r->texture || !r->sampler || (smooth && format != F_DEPTH && !r->smooth)) {
        drop(r);
        return fail(CB_E_NOMEM, "could not allocate Metal texture");
    }
    r->w = w;
    r->h = h;
    r->format = format;
    r->mips = mips;
    r->samples = smooth ? 4 : 1;
    r->cube = cube || layers;       /* filled a layer at a time, and never drawn into */
    r->layers = nl;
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
    if (total_bytes + size > CB_GPU_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_TEXTURE, &r, out);
    if (e) return e;
    r->texture = new_texture(w,h,formats[format].fmt,1,1,MTLTextureType3D,1,d);
    r->sampler = new_sampler(flags,format,1);
    if (!r->texture || !r->sampler) { drop(r); return fail(CB_E_NOMEM, "could not allocate Metal volume texture"); }
    r->w = w;
    r->h = h;
    r->vol = d;
    r->layers = d;      /* gpu_texture_write_layer fills one slice */
    r->cube = 1;        /* never drawn into, never written as one flat picture */
    r->format = format;
    r->mips = 1;
    r->samples = 1;
    r->bytes = size;
    total_bytes += size;
    return 0;
}

static int g_texture(CbCtx *c, int32_t w, int32_t h, int32_t filter, int32_t *out) {
    return g_texture_with(c, w, h, F_RGBA8, filter ? 1 : 0, out);
}

/* The source is tightly packed. A padded pitch also works on discrete Macs. */
static int upload(Res *r, int layer, int depth, int level, int x, int y, int w, int h, const void *data, int bpp) {
    size_t row = (size_t)w*bpp, pitch = (row + 255) & ~(size_t)255;
    size_t rows = (size_t)h*depth, start;
    int e = stage(pitch*rows, 256, &start, 0);
    if (e) return e;
    uint8_t *dst = (uint8_t *)arena.contents + start;
    if (row == pitch) memcpy(dst,data,row*rows);
    else for (size_t i = 0; i < rows; i++) memcpy(dst+i*pitch,(const uint8_t *)data+i*row,row);
    [blit copyFromBuffer:arena sourceOffset:start sourceBytesPerRow:pitch sourceBytesPerImage:r->vol ? pitch*h : 0
              sourceSize:MTLSizeMake(w,h,depth) toTexture:r->texture destinationSlice:r->vol ? 0 : layer
        destinationLevel:level destinationOrigin:MTLOriginMake(x,y,r->vol ? layer : 0)];
    return 0;
}

/* uploads a whole RGBA8 image and, if the texture has them, its smaller copies */
static int upload_rgba(Res *r, int layer, uint8_t *rgba) {
    int e = upload(r, layer, 1, 0, 0, 0, r->w, r->h, rgba, 4);
    int w = r->w, h = r->h;
    for (int level = 1; !e && level < r->mips; level++) {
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
        e = upload(r, layer, 1, level, 0, 0, w, h, rgba, 4);
    }
    return e;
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
    int e = upload_rgba(r, layer, rgba);
    free(rgba);
    return e;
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
    int e = upload(r, 0, 1, 0, x, y, w, h, rgba, 4);
    free(rgba);
    return e;
}

/* raw bytes: one per pixel for GPU_R8, four (red, green, blue, alpha) for GPU_RGBA8 */
static int g_texture_write_bytes(CbCtx *c, int32_t texture, CbSlice data) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    if ((r->format != F_R8 && r->format != F_RGBA8) || (r->cube && !r->vol)) return fail(CB_E_BADHANDLE, "gpu_texture_write_bytes fills GPU_R8 and GPU_RGBA8 textures that are not cubes or arrays");
    size_t need = (size_t)r->w * (size_t)r->h * (size_t)formats[r->format].bytes * (size_t)(r->vol ? r->vol : 1);
    int depth = r->vol ? r->vol : 1;     /* a 3D texture is filled whole, slice after slice */
    if (data.n < need) return fail(CB_E_BOUNDS, "the array holds fewer bytes than the texture");
    c->budget -= (int64_t)need / 64 + 10;
    int e;
    if (r->format == F_RGBA8 && r->mips > 1) {
        uint8_t *copy = malloc(need);
        if (!copy) { return fail(CB_E_NOMEM, "out of memory"); }
        memcpy(copy, data.p, need);
        e = upload_rgba(r, 0, copy);
        free(copy);
    } else e = upload(r, 0, depth, 0, 0, 0, r->w, r->h, data.p, formats[r->format].bytes);
    return e;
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
    int depth = r->vol ? r->vol : 1;
    if (data.n < need) return fail(CB_E_BOUNDS, "the array holds fewer floats than the texture");
    c->budget -= (int64_t)need / 16 + 10;
    int e;
    if (r->format == F_RGBA16F) {
        uint16_t *half = malloc(need * 2);
        if (!half) { return fail(CB_E_NOMEM, "out of memory"); }
        const float *src = data.p;
        for (size_t i = 0; i < need; i++) half[i] = to_half(src[i]);
        e = upload(r, 0, depth, 0, 0, 0, r->w, r->h, half, 8);
        free(half);
    } else e = upload(r, 0, depth, 0, 0, 0, r->w, r->h, data.p, formats[r->format].bytes);
    return e;
}

static int prepared_shader(const void *text, size_t len);
static int g_shader(CbCtx *c, CbSlice text, int32_t *out) {
    NEED_GPU();
    if (text.n == 0 || text.n > 1024 * 1024) return fail(CB_E_BOUNDS, "shader text must be between 1 byte and 1 MB");
    c->budget -= text.n / 4 + 1000;
    Res *r;
    int e = take_slot(R_SHADER, &r, out);
    if (e) return e;
    double t0 = ms_now();
    r->len = (size_t)cb_textlen(text);
    char error[sizeof gpu_msg];
    int bad = !prepared_shader(text.p, r->len) && !cb_stage_validate(text.p,r->len,error,sizeof error);
    built(B_SHADER, t0);
    if (bad) { drop(r); return fail(CB_E_GPU,error); }
    r->source = malloc(r->len + 1);
    if (!r->source) { drop(r); return fail(CB_E_NOMEM,"out of shader memory"); }
    memcpy(r->source,text.p,r->len);
    r->source[r->len] = 0;
    cb_content_hash(text.p, (size_t)cb_textlen(text), r->text_hash);
    return 0;
}

static int attr_bytes(int code) { return code >= 1 && code <= 4 ? code * 4 : (code == 11 || code == 12) ? 4 : 0; }

static MTLVertexFormat attr_format(int code) {
    static const MTLVertexFormat f[5] = { 0, MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3, MTLVertexFormatFloat4 };
    return code == 11 ? MTLVertexFormatUInt : code == 12 ? MTLVertexFormatInt : f[code];
}

/* checks a description; NULL if it is fine, else what is wrong */
static const char *desc_problem(const PipeDesc *d) {
    if (d->nv + d->ni > MAX_ATTRS) return "a pipeline takes at most 8 vertex attributes in all";
    for (int i = 0; i < d->nv; i++) if (!attr_bytes(d->v[i])) return "a vertex attribute is 1 to 4 floats, GPU_U32 or GPU_I32";
    for (int i = 0; i < d->ni; i++) if (!attr_bytes(d->i[i])) return "an instance attribute is 1 to 4 floats, GPU_U32 or GPU_I32";
    if (d->blend < 0 || d->blend > 4) return "unknown blend mode";
    if (d->topo < 0 || d->topo > 4) return "unknown topology";
    if (d->depth < 0 || d->depth > 4) return "unknown depth mode";
    if (d->cull < 0 || d->cull > 2) return "unknown cull mode";
    if (d->bias < -1000 || d->bias > 1000) return "the depth bias must be between -1000 and 1000";
    if (d->ntargets < 0 || d->ntargets > MAX_TARGETS) return "a pipeline draws to at most 4 targets";
    if (d->ntargets == 0 && !d->depth) return "a pipeline with no colour target (GPU_NONE) needs a depth test";
    for (int i = 0; i < d->ntargets; i++)
        if (d->targets[i] < 1 || d->targets[i] >= F_COUNT || !formats[d->targets[i]].target) return "a target format must be GPU_RGBA8, GPU_R8, GPU_RGBA16F, GPU_RGBA32F or GPU_R32F";
    return NULL;
}

typedef struct { char hash[33]; PipeDesc d; } Recipe;
#define MAX_RECIPES 256
static Recipe recipes[MAX_RECIPES];
static int nrecipes;
static pthread_mutex_t recipe_mu = PTHREAD_MUTEX_INITIALIZER;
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

static int compile_stage(Res *r, int place, const void *text, size_t len, int kind) {
    Stage *s = r->stages[place] = calloc(1,sizeof *s);
    if (!s) return fail(CB_E_NOMEM,"out of shader memory");
    CbShader t = {0};
    char error[sizeof gpu_msg];
    if (!cb_stage_translate(text,len,CB_MSL,kind,&t,error,sizeof error)) return fail(CB_E_GPU,error);
    s->info = t;
    s->info.data = NULL;
    @autoreleasepool {
        NSString *source = [[NSString alloc] initWithBytes:t.data length:t.bytes encoding:NSUTF8StringEncoding];
        cb_shader_free(&t);
        if (!source) return fail(CB_E_GPU,"could not decode generated Metal shader");
        NSError *err = nil;
        MTLCompileOptions *opts = [MTLCompileOptions new];
        /* Use the same device math policy as the Metal compiler's
         * default. Precise functions can be requested for comparisons. */
        const char *math = getenv("CBANG_METAL_MATH");
        if (math && strcmp(math, "precise") == 0) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
            if (@available(macOS 15.0,*)) {
                opts.mathMode = MTLMathModeSafe;
                opts.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
            } else
#endif
            {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                opts.fastMathEnabled = NO;
#pragma clang diagnostic pop
            }
        }
        id<MTLLibrary> lib = [dev newLibraryWithSource:source options:opts error:&err];
        [source release]; [opts release];
        if (!lib) return metal_error(err,"Metal shader compilation failed");
        s->function = [lib newFunctionWithName:[NSString stringWithUTF8String:s->info.entry]];
        [lib release];
        if (!s->function) return fail(CB_E_GPU,"missing Metal entry point");
    }
    if (s->info.nsizes > 64 || s->info.nbindings > CB_GPU_BINDINGS) return fail(CB_E_GPU,"too many Metal bindings");
    for (uint32_t j = 0; j < s->info.nbindings; j++) {
        CbShaderBinding *b = &s->info.bindings[j];
        uint32_t limit = b->kind == CB_TEXTURE ? 128 : b->kind >= CB_SAMPLER ? 16 : CB_MSL_SIZES;
        if (b->binding >= CB_GPU_BINDINGS || b->slot >= limit || b->size_index >= (int)s->info.nsizes)
            return fail(CB_E_GPU,"shader exceeds the Metal binding limits");
        r->required = MAX(r->required,(int)b->binding + 1);
    }
    return 0;
}

static int make_compute(Res *r) {
    @autoreleasepool {
        NSError *err = nil;
        r->compute = [dev newComputePipelineStateWithFunction:r->stages[0]->function error:&err];
        if (!r->compute) return metal_error(err,"could not create Metal compute pipeline");
        const uint32_t *g = r->stages[0]->info.workgroup;
        MTLSize max = dev.maxThreadsPerThreadgroup;
        if (!g[0] || !g[1] || !g[2] || g[0] > max.width || g[1] > max.height || g[2] > max.depth ||
            (uint64_t)g[0]*g[1]*g[2] > r->compute.maxTotalThreadsPerThreadgroup)
            return fail(CB_E_GPU,"workgroup size exceeds this pipeline's thread limit");
        return 0;
    }
}

/* Instance attributes of a strip are read by the shader itself, which
 * needs them exactly as it declares them. */
static int packed_instances(const uint32_t *inputs, const PipeDesc *p) {
    for (int i = 0; i < 16; i++) if (inputs[i] != (i < p->ni ? (uint32_t)p->i[i] : 0)) return 0;
    return 1;
}

static int compile_vertex(Res *r, const void *text, size_t len, const PipeDesc *p) {
    if (p->topo == 3 && !p->nv && !compile_stage(r,0,text,len,CB_STRIP_VERTEX) && packed_instances(r->stages[0]->info.inputs,p)) {
        r->strip = 1;
        return 0;
    }
    release_stages(r);
    r->required = 0;
    set_msg("",0);
    return compile_stage(r,0,text,len,p->topo == 2 ? CB_POINT_VERTEX : CB_VERTEX);
}

static int make_pipeline(Res *r, const PipeDesc *p, int variant) {
    @autoreleasepool {
        int strip = r->strip && !(variant & 4);
        Stage *vertex = r->stages[r->strip && !strip ? 2 : 0];
        MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
        int loc = 0;
        for (int stream = 0; stream < 2; stream++) {
            int n = stream ? p->ni : p->nv, slot = stream ? CB_MSL_INSTANCES : CB_MSL_VERTICES;
            int stride = 0;
            for (int j = 0; j < n; j++, loc++) {
                int code = stream ? p->i[j] : p->v[j];
                uint32_t want = vertex->info.inputs[loc];
                if (want && want != (uint32_t)code && (want > 4 || code > 4))
                    return fail(CB_E_GPU,"the shader and vertex attribute types do not match");
                if (!strip) {
                    vd.attributes[loc].format = attr_format(code);
                    vd.attributes[loc].bufferIndex = slot;
                    vd.attributes[loc].offset = stride;
                }
                stride += attr_bytes(code);
            }
            if (stream) r->istride = stride; else r->vstride = stride;
            if (!stride || strip) continue;
            vd.layouts[slot].stride = stride;
            vd.layouts[slot].stepFunction = stream ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
        }
        for (; loc < 16; loc++) if (vertex->info.inputs[loc]) return fail(CB_E_GPU,"missing vertex attributes");
        if (p->ntargets) {
            CbShader *fs = &r->stages[1]->info;
            if ((fs->outputs >> p->ntargets) || (fs->writes_depth && !p->depth))
                return fail(CB_E_GPU,"fragment shader outputs do not fit the pipeline targets");
        }
        MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor new] autorelease];
        d.vertexDescriptor = vd;
        d.vertexFunction = vertex->function;
        if (p->ntargets) d.fragmentFunction = r->stages[1]->function;
        d.rasterSampleCount = variant & 2 ? 4 : 1;
        if (p->depth || (variant & 1)) d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        for (int i = 0; i < p->ntargets; i++) {
            MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[i];
            a.pixelFormat = formats[p->targets[i]].fmt;
            int b = p->blend;
            if (!b) continue;
            a.blendingEnabled = YES;
            a.sourceRGBBlendFactor = b == 3 ? MTLBlendFactorOne : b == 4 ? MTLBlendFactorZero : MTLBlendFactorSourceAlpha;
            a.destinationRGBBlendFactor = b == 2 ? MTLBlendFactorOne : b == 4 ? MTLBlendFactorSourceColor : MTLBlendFactorOneMinusSourceAlpha;
            a.sourceAlphaBlendFactor = b == 4 ? MTLBlendFactorZero : MTLBlendFactorOne;
            a.destinationAlphaBlendFactor = b == 2 || b == 4 ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
        }
        NSError *err = nil;
        r->variant[variant] = [dev newRenderPipelineStateWithDescriptor:d error:&err];
        return r->variant[variant] ? 0 : metal_error(err,"could not create Metal draw pipeline");
    }
}

/* Only the loader produces entries. A tick takes ownership of an exact
 * match, preserving the generation of its newly allocated slot. No driver
 * calls, frees or allocations under the lock. */
typedef struct Prepared {
    struct Prepared *next;
    Res r;
} Prepared;
static pthread_mutex_t prepared_mu = PTHREAD_MUTEX_INITIALIZER;
static Prepared *prepared;
static uint64_t reused;

static void free_prepared(Prepared *p) {
    Res *r = &p->r;
    [r->compute release];
    release_stages(r);
    free(r->desc);
    free(r->source);
    free(p);
}

void gpu_prepare_begin(void) {
    pthread_mutex_lock(&prepared_mu);
    Prepared *p = prepared;
    prepared = NULL;
    pthread_mutex_unlock(&prepared_mu);
    while (p) {
        Prepared *next = p->next;
        free_prepared(p);
        p = next;
    }
}

static int prepared_shader(const void *text, size_t len) {
    pthread_mutex_lock(&prepared_mu);
    Prepared *p = prepared;
    while (p && (p->r.len != len || memcmp(p->r.source, text, len))) p = p->next;
    int found = p != NULL;
    pthread_mutex_unlock(&prepared_mu);
    return found;
}

static int take_prepared(Res *r, const Res *s, const PipeDesc *pd) {
    pthread_mutex_lock(&prepared_mu);
    Prepared **link = &prepared;
    while (*link) {
        Res *x = &(*link)->r;
        if (x->len == s->len && (!!pd == !!x->desc) && (!pd || !memcmp(pd,x->desc,sizeof *pd))
            && !memcmp(x->source,s->source,s->len)) break;
        link = &(*link)->next;
    }
    Prepared *p = *link;
    if (p) *link = p->next;
    pthread_mutex_unlock(&prepared_mu);
    if (!p) return 0;
    p->r.gen = r->gen;
    p->r.kind = r->kind;
    *r = p->r;
    if (!r->strip) { free(r->source); r->source = NULL; }
    free(p);
    reused++;
    return 1;
}

static int compile_draw(Res *r, const void *text, size_t len, const PipeDesc *pd) {
    int e = compile_vertex(r,text,len,pd);
    if (!e && pd->ntargets) e = compile_stage(r,1,text,len,CB_FRAGMENT);
    if (!e) e = make_pipeline(r,pd,0);
    if (!e && r->strip) {
        /* A longer strip still has to be drawn the plain way. */
        char *copy = malloc(len + 1);
        if (!copy) return fail(CB_E_NOMEM,"out of shader memory");
        memcpy(copy,text,len);
        copy[len] = 0;
        free(r->source);
        r->source = copy;
        r->len = len;
    }
    return e;
}

static int build_pipeline(CbCtx *c, int32_t shader, const PipeDesc *pd, int32_t *out) {
    Res *s = get(shader, R_SHADER);
    if (!s) return fail(CB_E_BADHANDLE, "not a live GPU shader");
    const char *problem = desc_problem(pd);
    if (problem) return fail(CB_E_BOUNDS, problem);
    c->budget -= 20000;
    Res *r;
    int e = take_slot(R_PIPELINE, &r, out);
    if (e) return e;
    if (take_prepared(r,s,pd)) { remember(s->text_hash,pd); return 0; }
    double t0 = ms_now();
    e = compile_draw(r,s->source,s->len,pd);
    built(B_PIPELINE,t0);
    if (e) { drop(r); return e; }
    r->desc = malloc(sizeof *pd);
    if (!r->desc) { drop(r); return fail(CB_E_NOMEM,"out of pipeline memory"); }
    *r->desc = *pd;
    remember(s->text_hash,pd);
    return 0;
}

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
static int parse_options(CbSlice options, PipeDesc *out) {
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
    *out = pd;
    return 0;
}

static int g_pipeline_with(CbCtx *c, int32_t shader, CbSlice options, int32_t *out) {
    NEED_GPU();
    PipeDesc pd;
    int e = parse_options(options, &pd);
    return e ? e : build_pipeline(c, shader, &pd, out);
}

int gpu_prepare_pipeline(const char *text, size_t len, const CbSlice *options) {
    if (state != 1 || lost) return CB_E_NOGPU;
    char why[sizeof gpu_msg];
    if (!cb_stage_validate(text,len,why,sizeof why)) return fail(CB_E_GPU,why);
    Prepared *p = calloc(1,sizeof *p);
    if (!p) return CB_E_NOMEM;
    Res *r = &p->r;
    r->len = len;
    r->source = strdup(text);
    if (!r->source) { free_prepared(p); return CB_E_NOMEM; }
    int e;
    if (options) {
        r->desc = malloc(sizeof *r->desc);
        e = r->desc ? parse_options(*options,r->desc) : CB_E_NOMEM;
        if (!e && desc_problem(r->desc)) e = CB_E_BOUNDS;
        if (!e) e = compile_draw(r,text,len,r->desc);
    } else {
        e = compile_stage(r,0,text,len,CB_COMPUTE);
        if (!e) e = make_compute(r);
    }
    if (e) { free_prepared(p); return e; }
    pthread_mutex_lock(&prepared_mu);
    p->next = prepared;
    prepared = p;
    pthread_mutex_unlock(&prepared_mu);
    return 0;
}

static int g_compute(CbCtx *c, int32_t shader, int32_t *out) {
    NEED_GPU();
    Res *s = get(shader, R_SHADER);
    if (!s) return fail(CB_E_BADHANDLE, "not a live GPU shader");
    c->budget -= 20000;
    Res *r;
    int e = take_slot(R_COMPUTE, &r, out);
    if (e) return e;
    if (take_prepared(r,s,NULL)) return 0;
    double t0 = ms_now();
    e = compile_stage(r,0,s->source,s->len,CB_COMPUTE);
    if (!e) e = make_compute(r);
    built(B_PIPELINE,t0);
    if (e) drop(r);
    return e;
}

/* On the swap worker compile the previous layout, or infer a layout from
 * reflection on the first edit. The worker owns its temporary pipelines. */
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) {
    if (state != 1 || !n || n > 1024*1024) return;
    double t0 = ms_now();
    Recipe todo[16];
    int count = 0;
    pthread_mutex_lock(&recipe_mu);
    for (int i = 0; old_hash && i < nrecipes && count < 16; i++)
        if (!strcmp(recipes[i].hash,old_hash)) todo[count++] = recipes[i];
    pthread_mutex_unlock(&recipe_mu);
    size_t len = strnlen(text,n);
    int ok = 0;
    for (int j = 0; j < (count ?: 1); j++) {
        Res r = {0};
        PipeDesc p = count ? todo[j].d : (PipeDesc){0};
        int e = compile_vertex(&r,text,len,&p);
        if (e && !count) {
            release_stages(&r);
            if (!compile_stage(&r,0,text,len,CB_COMPUTE) && !make_compute(&r)) ok = 1;
        } else if (!e) {
            if (!count) {
                for (int i = 0; i < MAX_ATTRS && r.stages[0]->info.inputs[i]; i++)
                    p.v[p.nv++] = r.stages[0]->info.inputs[i];
                p.ntargets = 1;
                p.targets[0] = F_RGBA8;
            }
            if (p.ntargets) e = compile_stage(&r,1,text,len,CB_FRAGMENT);
            if (!e && !make_pipeline(&r,&p,0)) {
                if (count) remember(new_hash,&p);
                ok = 1;
            }
        }
        [r.compute release];
        release_stages(&r);
    }
    if (ok) {
        pthread_mutex_lock(&recipe_mu);
        warmed++; warm_ms += ms_now() - t0;
        pthread_mutex_unlock(&recipe_mu);
    }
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
    if (!p) p = cp;
    Res *objects[CB_GPU_BINDINGS];
    uint32_t kinds[CB_GPU_BINDINGS];
    const int32_t *hs = resources.p;
    int32_t made_of[CB_GPU_BINDINGS];
    int n = 0, bare = 0, nmade = 0;
    for (uint32_t i = 0; i < resources.n && hs[i] != 0; i++) {
        if (hs[i] == -1) { bare = 1; continue; }
        if (n >= CB_GPU_BINDINGS) return fail(CB_E_BOUNDS, "too many resources in one binding set");
        made_of[nmade++] = hs[i];
        Res *b = get(hs[i], R_BUFFER), *t = get(hs[i], R_TEXTURE);
        if (b && (b->usage == 3 || b->usage == 4)) {
            objects[n] = b;
            kinds[n++] = b->usage == 3 ? CB_UNIFORM : CB_STORAGE;
        } else if (t) {
            if (t->format == F_DEPTH && t->samples > 1) return fail(CB_E_BADHANDLE, "an antialiased depth texture can only be a pass's depth; a shader cannot read it");
            objects[n] = t;
            kinds[n++] = CB_TEXTURE;
            if (!bare) {
                if (n >= CB_GPU_BINDINGS) return fail(CB_E_BOUNDS, "too many resources in one binding set");
                objects[n] = t;
                kinds[n++] = t->format == F_DEPTH ? CB_COMPARISON : CB_SAMPLER;
            }
        } else return fail(CB_E_BADHANDLE,"a binding set takes GPU_UNIFORM and GPU_STORAGE buffers and textures");
        bare = 0;
    }
    c->budget -= 500;
    double t0 = ms_now();
    if (p->required != n) return fail(CB_E_GPU,"resource count does not match the shader");
    uint64_t seen = 0, writable = 0;
    for (int i = 0; i < 2 && p->stages[i]; i++) {
        CbShader *s = &p->stages[i]->info;
        for (uint32_t j = 0; j < s->nbindings; j++) {
            CbShaderBinding *b = &s->bindings[j];
            uint32_t k = b->binding;
            Res *r = objects[k];
            if (kinds[k] != (b->kind == CB_STORAGE_RW ? CB_STORAGE : b->kind))
                return fail(CB_E_GPU,"a resource has the wrong kind for this shader binding");
            if (b->kind <= CB_STORAGE_RW && r->bytes < b->min_bytes)
                return fail(CB_E_GPU,"a buffer is too small for this shader binding");
            if (b->kind == CB_TEXTURE) {
                uint32_t dim = r->vol ? CB_TEX_3D : !r->cube ? CB_TEX_2D :
                               r->texture.textureType == MTLTextureTypeCube ? CB_TEX_CUBE : CB_TEX_ARRAY;
                if (dim != b->dimension || (r->format == F_DEPTH) != b->depth)
                    return fail(CB_E_GPU,"the shader expects a different texture type");
            }
            seen |= UINT64_C(1) << k;
            if (b->kind == CB_STORAGE_RW) writable |= UINT64_C(1) << k;
        }
    }
    for (int i = 0; i < n; i++) {
        if (!(seen & (UINT64_C(1) << i))) return fail(CB_E_GPU,"unused binding in this pipeline");
        if (writable & (UINT64_C(1) << i)) for (int j = 0; j < n; j++)
            if (i != j && objects[i] == objects[j]) return fail(CB_E_GPU,"writable storage bindings overlap");
    }
    Res *r;
    int e = take_slot(R_BIND,&r,out);
    if (e) return e;
    r->entries = calloc(n ?: 1,sizeof *r->entries);
    if (!r->entries) { drop(r); return fail(CB_E_NOMEM,"could not allocate bindings"); }
    r->bind_pipeline = pipeline;
    r->writable = writable;
    r->nmade = nmade;
    memcpy(r->made_of,made_of,sizeof(int32_t)*nmade);
    r->nentries = n;
    for (int i = 0; i < n; i++) {
        Res *obj = objects[i];
        id value = kinds[i] <= CB_STORAGE_RW ? (id)obj->buffer : kinds[i] == CB_TEXTURE ? (id)obj->texture : (id)obj->sampler;
        if (obj->uniform) {
            obj->uniform->refs++;
            r->entries[i] = (Entry){ nil, (uint32_t)obj->bytes, obj->uniform };
        } else r->entries[i] = (Entry){ [value retain], (uint32_t)obj->bytes, NULL };
    }
    built(B_BIND,t0);
    return 0;
}

/* Metal has separate index spaces for each stage and resource class.
 * Naga also supplies the order of runtime-array byte counts per stage. */
static void bind_stage(Stage *stage, Res *bg, int frag, id<MTLComputeCommandEncoder> cp) {
    CbShader *s = &stage->info;
    uint32_t sizes[64] = {0};
    for (uint32_t j = 0; j < s->nbindings; j++) {
        CbShaderBinding *b = &s->bindings[j];
        Entry en = bg->entries[b->binding];
        if (b->size_index >= 0) sizes[b->size_index] = en.size;
        if (b->kind <= CB_STORAGE_RW) {
            if (en.uniform) {
                en.uniform->bound = uniform_pass;
                en.object = en.uniform->buffer;
            }
            if (cp) [cp setBuffer:en.object offset:0 atIndex:b->slot];
            else if (frag) [pass setFragmentBuffer:en.object offset:0 atIndex:b->slot];
            else [pass setVertexBuffer:en.object offset:0 atIndex:b->slot];
        } else if (b->kind == CB_TEXTURE) {
            if (cp) [cp setTexture:en.object atIndex:b->slot];
            else if (frag) [pass setFragmentTexture:en.object atIndex:b->slot];
            else [pass setVertexTexture:en.object atIndex:b->slot];
        } else {
            if (cp) [cp setSamplerState:en.object atIndex:b->slot];
            else if (frag) [pass setFragmentSamplerState:en.object atIndex:b->slot];
            else [pass setVertexSamplerState:en.object atIndex:b->slot];
        }
    }
    if (s->nsizes) {
        size_t len = sizeof(uint32_t)*s->nsizes;
        if (cp) [cp setBytes:sizes length:len atIndex:CB_MSL_SIZES];
        else if (frag) [pass setFragmentBytes:sizes length:len atIndex:CB_MSL_SIZES];
        else [pass setVertexBytes:sizes length:len atIndex:CB_MSL_SIZES];
    }
}

static uint64_t frames_in_flight(void) { return frames_sent - __atomic_load_n(&frames_finished, __ATOMIC_RELAXED); }

static int screen_busy(void) {
    return (!tick_drew && frames_in_flight() >= 2) || __atomic_load_n(&submitted, __ATOMIC_RELAXED) >= COMMAND_LIMIT;
}

/* targets: 0 for the screen (then alone) or textures; none at all for a pass
 * that only fills a depth texture. depth: 0 none, -1 the screen's own, or a GPU_DEPTH texture. */
/* What a pass starts from: its colours clear, its depth clear, or both. */
enum { CLEAR_COLOR = 1, CLEAR_DEPTH = 2, CLEAR_ALL = 3 };
static int begin_pass(const int32_t *targets, int ntargets, int32_t depth, int clear, int32_t color) {
    NEED_GPU();
    if (in_pass) return fail(CB_E_BUSY, "a pass is already open; call gpu_end first");
    if (ntargets == 1 && targets[0] == -2) ntargets = 0;        /* GPU_NONE */
    if (ntargets < 0 || ntargets > MAX_TARGETS) return fail(CB_E_BOUNDS, "a pass draws to at most 4 targets");
    if (ntargets == 0 && depth <= 0) return fail(CB_E_BADHANDLE, "a pass with no colour target (GPU_NONE) needs a GPU_DEPTH texture");
    id<MTLTexture> views[MAX_TARGETS], resolves[MAX_TARGETS], depth_view = NULL;
    int w = 0, h = 0, screen = 0, smooth = 0;
    for (int i = 0; i < ntargets; i++) {
        if (targets[i] == 0) {
            if (ntargets != 1) return fail(CB_E_BADHANDLE, "the screen cannot be one of several targets");
            if (screen_busy()) { frames_refused++; return fail(CB_E_BUSY, "the GPU has not finished the last two frames"); }
            pass_formats[i] = F_RGBA8;
            views[i] = canvas_aa ? canvas_smooth : canvas;
            resolves[i] = canvas_aa ? canvas : NULL;
            smooth = canvas_aa;
            screen = 1;
            w = canvas_w;
            h = canvas_h;
        } else {
            Res *t = get(targets[i], R_TEXTURE);
            if (!t || !formats[t->format].target || t->cube) return fail(CB_E_BADHANDLE, "a target must be 0 for the screen or a live colour texture that is not a cube, an array or 3D");
            if (i && (t->w != w || t->h != h)) return fail(CB_E_BOUNDS, "all targets of a pass must be the same size");
            if (i && (t->samples > 1) != smooth) return fail(CB_E_BOUNDS, "the targets of a pass must all be antialiased, or none");
            for (int j = 0; j < i; j++) if (targets[i] == targets[j]) return fail(CB_E_GPU,"duplicate color attachment");
            pass_formats[i] = t->format;
            smooth = t->samples > 1;
            views[i] = smooth ? t->smooth : t->texture;
            resolves[i] = smooth ? t->texture : NULL;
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
        depth_view = d->texture;
    }
    if (depth == -1) {
        if (!canvas_depth) canvas_depth = target(w,h,F_DEPTH,smooth);
        if (!canvas_depth) return fail(CB_E_GPU,"could not allocate screen depth");
        depth_view = canvas_depth;
    }
    if (!clear && screen && carry) {
        int e = begin_blit(0);
        if (e) return e;
        [blit copyFromTexture:front sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                   sourceSize:MTLSizeMake(w,h,1) toTexture:canvas destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0,0,0)];
    }
    render = new_command();
    if (!render) return fail(CB_E_BUSY,"Metal command queue is full");
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        uint32_t v = (uint32_t)color;
        for (int i = 0; i < ntargets; i++) {
            pass_targets[i] = targets[i];
            MTLRenderPassColorAttachmentDescriptor *a = d.colorAttachments[i];
            a.texture = views[i];
            a.resolveTexture = resolves[i];
            a.loadAction = (clear & CLEAR_COLOR) ? MTLLoadActionClear : MTLLoadActionLoad;
            /* Decided when the pass ends, after any gpu_forget. */
            a.storeAction = smooth ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionUnknown;
            a.clearColor = MTLClearColorMake(((v>>16)&255)/255.,((v>>8)&255)/255.,(v&255)/255.,screen ? 1. : (v>>24)/255.);
        }
        pass_targets[ntargets] = depth;
        if (depth_view) {
            d.depthAttachment.texture = depth_view;
            d.depthAttachment.loadAction = (clear & CLEAR_DEPTH) ? MTLLoadActionClear : MTLLoadActionLoad;
            d.depthAttachment.storeAction = MTLStoreActionUnknown;
            d.depthAttachment.clearDepth = 1;
        }
        pass = [[render renderCommandEncoderWithDescriptor:d] retain];
    }
    if (!pass) { [render release]; render = nil; return fail(CB_E_GPU,"could not open a Metal render pass"); }
    [pass setFrontFacingWinding:MTLWindingCounterClockwise];
    uniform_pass++;
    in_pass = 1;
    pass_count = ntargets;
    pass_bad = clipped = indices_changed = 0;
    pass_forgets = 0;
    nranges = 0;
    set_pipe = set_bind = set_vb = set_nb = NULL;
    set_first = -1;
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

static int g_begin(CbCtx *c, int32_t target, int32_t color) { c->budget -= 200; return begin_pass(&target, 1, 0, CLEAR_ALL, color); }
static int g_resume(CbCtx *c, int32_t target) { c->budget -= 200; return begin_pass(&target, 1, 0, 0, 0); }
static int g_begin_depth(CbCtx *c, int32_t target, int32_t depth, int32_t color) { c->budget -= 200; return begin_pass(&target, 1, depth, CLEAR_ALL, color); }
static int g_resume_depth(CbCtx *c, int32_t target, int32_t depth) { c->budget -= 200; return begin_pass(&target, 1, depth, 0, 0); }

static int begin_targets(CbCtx *c, CbSlice targets, int32_t depth, int clear, int32_t color) {
    c->budget -= 200;
    const int32_t *t = targets.p;
    int n = 0;
    while (n <= MAX_TARGETS && (uint32_t)n < targets.n && t[n] != 0) n++;
    if (n > MAX_TARGETS) return fail(CB_E_BOUNDS, "a pass draws to at most 4 targets");
    /* { GPU_SCREEN }: only here over an old depth, as the rest have a form that takes the screen. */
    if (n == 0 && targets.n == 1 && clear == CLEAR_COLOR) n = 1;
    if (n == 0) return fail(CB_E_BOUNDS, "this takes textures; use gpu_begin for the screen");
    return begin_pass(t, n, depth, clear, color);
}

static int g_begin_targets(CbCtx *c, CbSlice t, int32_t depth, int32_t color) { return begin_targets(c, t, depth, CLEAR_ALL, color); }
/* The colours start clear, over the depth of an earlier pass. */
static int g_begin_over(CbCtx *c, CbSlice t, int32_t depth, int32_t color) { return begin_targets(c, t, depth, CLEAR_COLOR, color); }

/* what a draw uses, checked once; the ranges drawn with it are checked one by one */
#include "gpu_draw.h"

static int use_form(Res *p, int form) {
    if (!p->variant[form]) {
        if ((form & 4) && !p->stages[2]) {
            int e = compile_stage(p,2,p->source,p->len,CB_VERTEX);
            if (e) return e;
        }
        int e = make_pipeline(p,p->desc,form);
        if (e) return e;
    }
    [pass setRenderPipelineState:p->variant[form]];
    set_form = form;
    return 0;
}

static int bind_draw(int32_t pipeline, int32_t bindings, const DrawSet *d) {
    Res *p = d->p, *bg = NULL;
    if (bindings) {
        bg = get(bindings, R_BIND);
        if (!bg) return fail(CB_E_BADHANDLE, "not a live binding set");
        if (bg->bind_pipeline != pipeline) return fail(CB_E_BADHANDLE, "this binding set was made for a different pipeline");
        if (!bind_whole(bg)) return fail(CB_E_BADHANDLE, STALE_SET);
    }
    if (p->desc->depth && !pass_depth) return fail(CB_E_BADHANDLE, "this pipeline tests depth, but the pass has none: begin the pass with gpu_begin_depth");
    int form = (!p->desc->depth && pass_depth ? 1 : 0) | (pass_smooth ? 2 : 0);
    if (p->desc->ntargets != pass_count || memcmp(pass_formats,p->desc->targets,sizeof(int32_t)*pass_count))
        return fail(CB_E_BADHANDLE,"pipeline targets do not match this pass");
    if (!bg && p->required) {
        pass_bad = 1;
        return fail(CB_E_GPU,"this pipeline requires a binding set");
    }
    if (bg && bg->writable) {
        for (int i = 0; i < bg->nentries; i++) if (bg->writable & (UINT64_C(1) << i)) {
            id resource = bg->entries[i].object;
            if ((d->vb && d->vb->buffer == resource) || (d->nb && d->nb->buffer == resource))
                return fail(CB_E_GPU,"vertex data cannot also be a writable storage binding");
        }
    }
    if (bg && bg != set_bind) for (int j = 0; j < bg->nmade; j++)
        for (int i = 0; i <= pass_count; i++) if (pass_targets[i] == bg->made_of[j])
            return fail(CB_E_GPU,"a texture cannot be sampled while drawing into it");
    if (p != set_pipe) {
        int e = use_form(p,form);
        if (e) return e;
        [pass setDepthStencilState:depths[p->desc->depth]];
        [pass setCullMode:p->desc->cull == 1 ? MTLCullModeBack : p->desc->cull == 2 ? MTLCullModeFront : MTLCullModeNone];
        float bias = p->desc->depth ? (float)p->desc->bias : 0;
        [pass setDepthBias:bias slopeScale:bias clamp:0];
        set_pipe = p;
        set_bind = NULL;
    }
    if (bg && bg != set_bind) {
        bind_stage(p->stages[0],bg,0,nil);
        if (p->stages[1]) bind_stage(p->stages[1],bg,1,nil);
        set_bind = bg;
    }
    if (d->vb && d->vb != set_vb) {
        [pass setVertexBuffer:d->vb->buffer offset:0 atIndex:CB_MSL_VERTICES];
        set_first = -1;
        set_vb = d->vb;
    }
    if (d->nb && d->nb != set_nb) {
        [pass setVertexBuffer:d->nb->buffer offset:0 atIndex:CB_MSL_INSTANCES];
        set_nb = d->nb;
    }
    return 0;
}

static const MTLPrimitiveType draw_types[] = { MTLPrimitiveTypeTriangle, MTLPrimitiveTypeLine, MTLPrimitiveTypePoint,
                                                MTLPrimitiveTypeTriangleStrip, MTLPrimitiveTypeLineStrip };

/* Instances of a short strip as one indexed list of triangles: the device
 * shades them in full batches instead of one instance at a time. The same
 * triangles in the same order, with the same winding and first corners. */
#define STRIP_CHUNK 262144              /* instances one index buffer covers */
#define TEXT_OF(x) #x
#define NUMBER_TEXT(x) TEXT_OF(x)
typedef struct { int count, corners; id<MTLBuffer> indices; } StripShape;
static StripShape shapes[4];

static const StripShape *strip_shape(int count) {
    if (count < 3 || count > CB_STRIP_PLACES) return NULL;
    int k = 0;
    for (; k < 4 && shapes[k].indices; k++) if (shapes[k].count == count) return &shapes[k];
    if (k == 4) return NULL;
    int corners = (count - 2) * 3;
    size_t bytes = (size_t)STRIP_CHUNK * corners * 4;
    id<MTLBuffer> b = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
    if (!b) return NULL;
    uint32_t *at = b.contents;
    for (uint32_t i = 0; i < STRIP_CHUNK; i++) for (int t = 0; t < count - 2; t++) {
        uint32_t v = i * CB_STRIP_PLACES + t;
        *at++ = v;
        *at++ = v + 1 + (t & 1);
        *at++ = v + 2 - (t & 1);
    }
    shapes[k] = (StripShape){count,corners,b};
    return &shapes[k];
}

/* The shape to draw this range with, or none for the plain way. Sets the
 * pipeline's matching form. */
static int pick_strip(const DrawSet *d, int first, int count, int64_t instances, const StripShape **shape) {
    *shape = d->p->strip && !d->ib && instances <= INT32_MAX / CB_STRIP_PLACES ? strip_shape(count) : NULL;
    int form = d->p->strip && !*shape ? set_form | 4 : set_form & ~4;
    if (form != set_form) {
        int e = use_form(d->p,form);
        if (e) return e;
    }
    if (*shape && set_first != first) {
        uint32_t word = (uint32_t)first;
        [pass setVertexBytes:&word length:sizeof word atIndex:CB_MSL_VERTICES];
        set_first = first;
        set_vb = NULL;
    }
    return 0;
}

/* Only the count is GPU-controlled. The render encoder refers to fresh,
 * floor-owned records that no game handle can access. Clamping runs after
 * all pass uploads and before rendering, including for late count writes. */
typedef struct {
    uint32_t first, vertices, limit, word, record;
    uint32_t corners;           /* a strip's indices per instance, first is its first instance then */
} CountItem;
enum { COUNT_ITEMS = 128, COUNT_RECORDS = 1024, COUNT_RECORD = 20 };
_Static_assert(sizeof(CountItem) == 24, "MSL request layout");
_Static_assert(sizeof(CountItem) * COUNT_ITEMS < 4096, "Metal setBytes limit");
_Static_assert(sizeof(MTLDrawPrimitivesIndirectArguments) == 16, "Metal indirect layout");
_Static_assert(sizeof(MTLDrawIndexedPrimitivesIndirectArguments) == COUNT_RECORD, "Metal indexed indirect layout");

static id<MTLComputePipelineState> count_pipe;
static id<MTLBuffer> count_args;
static struct { int record, corners; } count_places[COUNT_LIMIT];
static int count_records;

static int prepare_counts(void) {
    @autoreleasepool {
        if (!count_pipe) {
            NSString *text = @"#include <metal_stdlib>\nusing namespace metal;\n"
                "struct Item { uint first, vertices, limit, word, record, corners; };\n"
                "kernel void cb_counts(device const uint *src [[buffer(0)]],"
                " device packed_uint4 *args [[buffer(1)]], constant Item *items [[buffer(2)]],"
                " uint i [[thread_position_in_grid]]) {"
                " Item r = items[i];"
                " uint n = min(src[r.word], r.limit);"
                " device uint *a = (device uint *)args + r.record * 5u;"
                " if (r.corners == 0u) { a[0] = r.vertices; a[1] = n; a[2] = r.first; a[3] = 0u; return; }"
                " uint m = n > r.first ? min(n - r.first, " NUMBER_TEXT(STRIP_CHUNK) "u) : 0u;"
                " a[0] = m * r.corners; a[1] = m > 0u ? 1u : 0u; a[2] = 0u; a[3] = r.first * 16u; a[4] = 0u; }";
            NSError *err = nil;
            id<MTLLibrary> lib = [dev newLibraryWithSource:text options:nil error:&err];
            if (!lib) return metal_error(err,"could not compile counted draw shader");
            id<MTLFunction> fn = [lib newFunctionWithName:@"cb_counts"];
            [lib release];
            if (!fn) return fail(CB_E_GPU,"missing counted draw shader");
            count_pipe = [dev newComputePipelineStateWithFunction:fn error:&err];
            [fn release];
            if (!count_pipe) return metal_error(err,"could not build counted draw pipeline");
        }
        if (count_pipe.maxTotalThreadsPerThreadgroup < COUNT_ITEMS)
            return fail(CB_E_GPU,"counted draw workgroup exceeds device limit");
        /* A failed earlier command must leave a zero draw, never stale
         * arguments. The CPU touches only this new allocation, once. */
        count_args = [dev newBufferWithLength:COUNT_RECORDS * COUNT_RECORD options:MTLResourceStorageModeShared];
        if (!count_args) return fail(CB_E_NOMEM,"out of counted draw memory");
        memset(count_args.contents, 0, COUNT_RECORDS * COUNT_RECORD);
        count_records = 0;
        return 0;
    }
}

/* Source handles stay live until the pass ends (g_free). Both command
 * buffers retain their resources after encoding. One dispatch covers all
 * offsets of the same source, even for interleaved draws. */
static int strip_chunks(uint32_t limit) { return (int)((limit + STRIP_CHUNK - 1) / STRIP_CHUNK); }

static void count_now(id<MTLComputeCommandEncoder> cp, const CountItem *items, unsigned n) {
    [cp setBytes:items length:n * sizeof *items atIndex:2];
    [cp dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(n,1,1)];
}

static int encode_counts(void) {
    end_blit();
    if (!batch) batch = new_command();
    if (!batch) return fail(CB_E_BUSY,"Metal command queue is full");
    @autoreleasepool {
        id<MTLComputeCommandEncoder> cp = [batch computeCommandEncoder];
        if (!cp) return fail(CB_E_GPU,"could not encode counted draws");
        [cp setComputePipelineState:count_pipe];
        [cp setBuffer:count_args offset:0 atIndex:1];
        CountItem items[COUNT_ITEMS];
        for (unsigned i = 0; i < ncounts; i++) {
            Res *src = pending_counts[i].src;
            if (!src) continue;
            unsigned n = 0;
            [cp setBuffer:src->buffer offset:0 atIndex:0];
            for (unsigned j = i; j < ncounts; j++) if (pending_counts[j].src == src) {
                CountRequest q = pending_counts[j].request;
                int corners = count_places[j].corners, chunks = corners ? strip_chunks(q.limit) : 1;
                for (int k = 0; k < chunks; k++) {
                    if (n == COUNT_ITEMS) { count_now(cp,items,n); n = 0; }
                    items[n++] = (CountItem){ corners ? (uint32_t)k * STRIP_CHUNK : q.first, q.vertices, q.limit, q.word,
                                              count_places[j].record + k, corners };
                }
                pending_counts[j].src = NULL;
            }
            count_now(cp,items,n);
        }
        [cp endEncoding];
        return 0;
    }
}

static int record_counted(const DrawSet *d, unsigned slot) {
    const CountRequest *q = &pending_counts[slot].request;
    const StripShape *shape;
    int e = pick_strip(d,q->first,q->vertices,q->limit,&shape);
    if (e) { pending_counts[slot].src = NULL; return e; }
    int chunks = shape ? strip_chunks(q->limit) : 1;
    /* room for the plain form of every draw still to come */
    if (shape && count_records + chunks > COUNT_RECORDS - COUNT_LIMIT) {
        shape = NULL;
        chunks = 1;
        if ((e = use_form(d->p,set_form | 4))) { pending_counts[slot].src = NULL; return e; }
    }
    count_places[slot].record = count_records;
    count_places[slot].corners = shape ? shape->corners : 0;
    for (int k = 0; k < chunks; k++, count_records++) {
        size_t at = (size_t)count_records * COUNT_RECORD;
        if (shape) [pass drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt32 indexBuffer:shape->indices
                             indexBufferOffset:0 indirectBuffer:count_args indirectBufferOffset:at];
        else [pass drawPrimitives:draw_types[d->p->desc->topo] indirectBuffer:count_args indirectBufferOffset:at];
    }
    return 0;
}

static int draw_range(CbCtx *c, const DrawSet *d, int32_t first, int32_t count, int32_t base, int32_t first_instance, int32_t n) {
    int e = check_range(d, first, count, base, first_instance, n);
    if (e) return e;
    c->budget -= (int64_t)count * n / 4096 + 20;
    draws++;
    if (clipped || !count) return 0;
    if (d->ib && d->vb) {
        uint32_t limit = (uint32_t)(d->vb->bytes/d->p->vstride) - base;
        IndexRange range = {d->ib,first,count,limit,d->p->desc->topo >= 3};
        if (d->ib->index_max >= limit) c->budget -= count / 16;
        if (!valid_indices(range)) return fail(CB_E_BOUNDS,"an index points outside the vertex buffer");
        if (nranges == capacity) {
            size_t next = capacity ? capacity*2 : 128;
            IndexRange *more = realloc(ranges,next*sizeof *ranges);
            if (!more) return fail(CB_E_NOMEM,"could not allocate draw validation data");
            capacity = next; ranges = more;
        }
        ranges[nranges++] = range;
    }
    MTLPrimitiveType type = draw_types[d->p->desc->topo];
    if (d->p->strip) {
        const StripShape *shape;
        e = pick_strip(d,first,count,(int64_t)first_instance + n,&shape);
        if (e) return e;
        for (int k = 0; shape && k < n; k += STRIP_CHUNK)
            [pass drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:(size_t)MIN(n - k,STRIP_CHUNK) * shape->corners
                              indexType:MTLIndexTypeUInt32 indexBuffer:shape->indices indexBufferOffset:0 instanceCount:1
                             baseVertex:((NSInteger)first_instance + k) * CB_STRIP_PLACES baseInstance:0];
        if (shape) return 0;
    }
    if (d->ib) [pass drawIndexedPrimitives:type indexCount:count indexType:MTLIndexTypeUInt32
                               indexBuffer:d->ib->buffer indexBufferOffset:(size_t)first*4
                             instanceCount:n baseVertex:base baseInstance:first_instance];
    else [pass drawPrimitives:type vertexStart:first vertexCount:count instanceCount:n baseInstance:first_instance];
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
    clipped = x1 <= x0 || y1 <= y0;
    if (!clipped) [pass setScissorRect:(MTLScissorRect){x0,y0,x1-x0,y1-y0}];
    return 0;
}

/* later draws of this pass are squeezed into this rectangle of the target */
static int g_viewport(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c;
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    if (x < 0 || y < 0 || w < 1 || h < 1 || (int64_t)x + w > pass_w || (int64_t)y + h > pass_h) return fail(CB_E_BOUNDS, "the viewport must lie inside the target");
    [pass setViewport:(MTLViewport){x,y,w,h,0,1}];
    return 0;
}

/* closes the pass; `submit` 0 throws the work away */
static int end_pass(int submit) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open");
    in_pass = 0;
    if (!pass_smooth) for (int i = 0; i < pass_count; i++)
        [pass setColorStoreAction:((pass_forgets >> i) & 1) ? MTLStoreActionDontCare : MTLStoreActionStore atIndex:i];
    if (pass_depth) [pass setDepthStoreAction:((pass_forgets >> pass_count) & 1) ? MTLStoreActionDontCare : MTLStoreActionStore];
    [pass endEncoding];
    [pass release]; pass = nil;
    /* An upload made after a draw in the same pass still precedes it. */
    int e = 0;
    if (submit && indices_changed) for (size_t i = 0; i < nranges; i++) if (!valid_indices(ranges[i])) {
        e = fail(CB_E_BOUNDS,"an updated index points outside the vertex buffer");
        break;
    }
    if (ncounts) {
        if (!e && submit && !pass_bad) e = encode_counts();
        [count_args release]; count_args = nil; ncounts = 0;
    }
    if (e) { [render release]; render = nil; return e; }
    if (submit && !pass_bad) {
        /* Writes, including those made while recording, precede the pass.
         * Keep this command open for subsequent copies or compute encoders. */
        flush(0);
        batch = render;
        if (pass_screen) {
            tick_drew = 1;
            carry = 0;
            floor_show_gpu(1);
        }
    } else [render release];
    render = nil;
    return pass_bad ? fail(CB_E_GPU,"render pass is missing required bindings") : 0;
}

static int g_end(CbCtx *c) { c->budget -= 200; return end_pass(1); }

/* A picture that only this pass needs stays in the GPU's tiles. */
static int g_forget(CbCtx *c, int32_t texture) {
    c->budget -= 20;
    if (!in_pass) return fail(CB_E_BUSY, "gpu_forget names a target of the open pass, and none is open");
    for (int i = 0; i <= pass_count; i++) if (texture > 0 && pass_targets[i] == texture) { pass_forgets |= 1u << i; return 0; }
    return fail(CB_E_BADHANDLE, "gpu_forget names a texture the open pass draws to");
}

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
    if (!bg && p->required) return fail(CB_E_GPU,"this compute pipeline requires a binding set");
    end_blit();
    if (!batch) batch = new_command();
    if (!batch) return fail(CB_E_BUSY,"Metal command queue is full");
    @autoreleasepool {
        id<MTLComputeCommandEncoder> cp = [batch computeCommandEncoder];
        if (!cp) return fail(CB_E_GPU,"could not create Metal compute encoder");
        [cp setComputePipelineState:p->compute];
        if (bg) bind_stage(p->stages[0],bg,0,cp);
        CbShader *sh = &p->stages[0]->info;
        for (uint32_t i = 0; i < sh->nshared; i++) [cp setThreadgroupMemoryLength:sh->shared[i] atIndex:i];
        const uint32_t *g = p->stages[0]->info.workgroup;
        [cp dispatchThreadgroups:MTLSizeMake(x,y,z) threadsPerThreadgroup:MTLSizeMake(g[0],g[1],g[2])];
        [cp endEncoding];
    }
    return 0;
}

/* Each request keeps its command and destination. A second shared buffer
 * holds the last completed result while the next copy is in flight. */
static int g_read_request(CbCtx *c, int32_t buffer) {
    NEED_GPU();
    Res *r = get(buffer, R_BUFFER);
    if (!r || r->usage != 4) return fail(CB_E_BADHANDLE, "only a GPU_STORAGE buffer can be read back");
    if (r->read) return fail(CB_E_BUSY, "the last request for this buffer has not arrived yet");
    c->budget -= r->bytes / 64 + 100;
    if (!r->staging) r->staging = [dev newBufferWithLength:r->bytes options:MTLResourceStorageModeShared];
    if (!r->staging) return fail(CB_E_NOMEM,"could not allocate Metal readback buffer");
    int e = begin_blit(0);
    if (e) return e;
    [blit copyFromBuffer:r->buffer sourceOffset:0 toBuffer:r->staging destinationOffset:0 size:r->bytes];
    r->read = [batch retain];
    pending[reads_pending++] = (uint16_t)(r-res);
    r->pending = reads_pending;
    return 0;
}

static void finish_reads(void) {
    for (int i = reads_pending-1; i >= 0; i--) {
        Res *r = &res[pending[i]];
        MTLCommandBufferStatus status = r->read.status;
        if (status < MTLCommandBufferStatusCompleted) continue;
        if (status == MTLCommandBufferStatusCompleted) {
            id<MTLBuffer> t = r->cpu; r->cpu = r->staging; r->staging = t;
        } else metal_error(r->read.error,"Metal readback failed");
        [r->read release]; r->read = nil;
        pending[i] = pending[--reads_pending];
        res[pending[i]].pending = i+1;
        r->pending = 0;
    }
}

static int32_t g_read(CbCtx *c, int32_t buffer, int32_t offset, CbSlice dst) {
    Res *r = state == 1 ? get(buffer, R_BUFFER) : NULL;
    if (!r || !r->cpu || offset < 0 || (offset & 3) || offset >= r->bytes) return 0;
    int64_t n = (r->bytes - offset) / 4;
    if (n > dst.n) n = dst.n;
    c->budget -= n / 16 + 1;
    memcpy(dst.p, (uint8_t *)r->cpu.contents + offset, (size_t)n * 4);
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
    /* An earlier presentation request may still be waiting for a drawable.
     * Commit first so it can never sample the new front ahead of its draw. */
    frames_sent++;
    uniform_upload = 0;
    blit_splits = 0;
    flush(1);
    close_timing(1);
    if (surface_ok && front && canvas) {
        pthread_mutex_lock(&canvas_mu);     /* the presenter is not in the middle of drawing either of them */
        id<MTLTexture> t = canvas;
        canvas = front;
        front = t;
        front_ready = 1;
        front_begun = CACurrentMediaTime() - (ms_now() - floor_refresh_at()) / 1000;
        pthread_mutex_unlock(&canvas_mu);
        carry = !canvas_aa;     /* antialiased passes write every pixel of the canvas from their own picture */
    }
}

uint64_t gpu_frame_count(void) { return frames_sent; }

/* gpu_show(): the tick's frame goes to the window now, not at the tick's end,
 * so that what the tick still has to do cannot make it late. Only where the
 * GPU draws onto the window itself; elsewhere, and with nothing drawn, it
 * does nothing and the frame is shown at the tick's end as ever. With no
 * window the GPU gets it now as well, so that a measurement of a program that
 * runs headless is one of what a player's window would do. */
static int32_t g_show(CbCtx *c) {
    (void)c;
    if (state != 1 || in_pass || !tick_drew || !(surface_ok || floor_headless())) return 0;
    frame_over();
    floor_publish();
    return 1;
}

/* After every tick: a pass left open (an Error on the way, usually) is thrown
 * away, a finished frame is set aside for the window, and whatever the GPU
 * has finished is noticed. `patient` waits for the GPU to catch up, which is
 * what stepping by hand wants: the same steps then always give the same
 * result. A running game never waits. */
void gpu_tick_end(int patient) {
    if (state != 1) return;
    if (in_pass) end_pass(0);
    frame_over();
    flush(0);
    close_timing(0);
    finish_reads();
    double deadline = ms_now() + 500;
    while (patient && (frames_in_flight() || reads_pending) && ms_now() < deadline) {
        struct timespec nap = { 0, 200000 };
        nanosleep(&nap,NULL);
        finish_reads();
    }
    if (__atomic_exchange_n(&command_errors,0,__ATOMIC_RELAXED))
        fail(CB_E_GPU,"a Metal command failed during execution");
}

static int copy_canvas(id<MTLBuffer> pixels, size_t row) {
    if (begin_blit(0)) return 0;
    [blit copyFromTexture:front_ready ? front : canvas sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
               sourceSize:MTLSizeMake(canvas_w,canvas_h,1) toBuffer:pixels destinationOffset:0
   destinationBytesPerRow:row destinationBytesPerImage:0];
    return 1;
}

/* Queue the snapshot between frames, before the game can reuse the front
 * texture. The blocks retain their own buffer and dimensions across resizes
 * and restarts. Never do file I/O on Metal's completion thread. */
int gpu_capture_async(void (^done)(const uint8_t *, int, int, size_t)) {
    if (state != 1 || in_pass || !frames_sent) return 0;
    int w = canvas_w, h = canvas_h;
    size_t row = (w*4 + 255) & ~255;
    id<MTLBuffer> pixels = [dev newBufferWithLength:row*h options:MTLResourceStorageModeShared];
    if (!pixels) return 0;
    if (!copy_canvas(pixels, row)) { [pixels release]; return 0; }
    [batch addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        int ok = cb.status == MTLCommandBufferStatusCompleted;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            done(ok ? pixels.contents : NULL, w, h, row);
        });
    }];
    [pixels release];
    flush(0);
    close_timing(0);   /* exclude the shot and idle gap from the next frame's GPU time */
    return 1;
}

static id<MTLBuffer> readback;
static id<MTLCommandBuffer> capture;
static uint8_t *frame_px;
static int readback_w, readback_h;
static uint64_t capture_frame;

const uint8_t *gpu_capture(int *w, int *h, int wait_ms, int *again) {
    if (state != 1 || in_pass || !frames_sent) return NULL;
    if (!capture) {
        size_t row = (canvas_w*4 + 255) & ~255;
        if (!readback || readback_w != canvas_w || readback_h != canvas_h) {
            uint8_t *px = realloc(frame_px,(size_t)canvas_w*canvas_h*4);
            if (!px) return NULL;
            frame_px = px;
            [readback release];
            readback = [dev newBufferWithLength:row*canvas_h options:MTLResourceStorageModeShared];
            if (!readback) return NULL;
            readback_w = canvas_w; readback_h = canvas_h;
        }
        if (!copy_canvas(readback, row)) return NULL;
        capture = [batch retain];
        capture_frame = frames_sent;
        flush(0);
    }
    double deadline = ms_now()+wait_ms;
    while (capture.status < MTLCommandBufferStatusCompleted) {
        if (ms_now() >= deadline) { if (again) *again = 1; return NULL; }
        struct timespec nap = { 0, 200000 };
        nanosleep(&nap,NULL);
    }
    if (again) *again = capture_frame != frames_sent;
    int ok = capture.status == MTLCommandBufferStatusCompleted;
    [capture release]; capture = nil;
    if (!ok || canvas_w != readback_w || canvas_h != readback_h) return NULL;
    const uint8_t *src = readback.contents;
    size_t row = (canvas_w*4 + 255) & ~255;
    for (int y = 0; y < canvas_h; y++) memcpy(frame_px+(size_t)y*canvas_w*4,src+y*row,(size_t)canvas_w*4);
    *w = canvas_w; *h = canvas_h;
    return frame_px;
}

/* Fullscreen triangle, Metal's upper-left texture origin, opaque output. */
static NSString *const presenter_source =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct V { float4 pos [[position]]; float2 uv; };"
     "vertex V show_vertex(uint i [[vertex_id]]) {"
     "  float2 p = float2(i==1?3.0:-1.0,i==2?3.0:-1.0);"
     "  return {float4(p,0,1),float2(p.x,-p.y)*0.5+0.5}; }"
     "struct Badge { float4 box; uint2 rows[7]; };"
     "fragment float4 show_fragment(V v [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant Badge &b [[buffer(0)]]) {"
     "  if (b.box.z > 0) {"
     "    int2 p = int2(floor((v.pos.xy - b.box.xy) / b.box.z));"
     "    if (all(p >= 0) && p.x < 62 && p.y < 15) {"
     "      int2 edge = min(p, int2(61,14) - p);"
     "      if (edge.x + edge.y >= 2) {"
     "        if (p.y >= 4 && p.y < 11 && ((b.rows[p.y-4][p.x/32] >> (p.x%32)) & 1u))"
     "          return float4(1,.975,.92,1);"
     "        int2 d = abs(p - int2(6,7));"
     "        if (max(d.x,d.y) <= 3 && d.x + d.y <= 4) return float4(b.box.w,.16,.13,1);"
     "        return min(edge.x,edge.y) == 0 ? float4(.09,.05,.06,1) : float4(.19,.105,.12,1);"
     "      }"
     "    }"
     "  }"
     "  return float4(t.sample(s,v.uv).rgb,1); }";

static id<MTLRenderPipelineState> presenter_pipe;
static id<MTLSamplerState> nearest, linear;
static id<MTLTexture> framebuffer;

int gpu_window_attach(int kind, void *a, void *b, int hidden) {
    (void)hidden;
    (void)b;
    if (state || kind != 1 || !a) return 0;
    @autoreleasepool {
        layer = [(CAMetalLayer *)a retain];
        if (!gpu_start()) return 0;
        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:presenter_source options:nil error:&err];
        if (!lib) { metal_error(err,"Metal presentation shader failed"); return 0; }
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [[lib newFunctionWithName:@"show_vertex"] autorelease];
        d.fragmentFunction = [[lib newFunctionWithName:@"show_fragment"] autorelease];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        presenter_pipe = [dev newRenderPipelineStateWithDescriptor:d error:&err];
        [d release]; [lib release];
        nearest = new_sampler(0,F_RGBA8,1);
        linear = new_sampler(1,F_RGBA8,1);
        if (!presenter_pipe || !nearest || !linear) { metal_error(err,"Metal presentation pipeline failed"); return 0; }
        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = YES;
        layer.allowsNextDrawableTimeout = YES;
        surface_ok = 1;
        return 1;
    }
}

int gpu_window_shown(void) { return surface_ok; }

/* One that goes by the refreshes makes one picture for each, and they go as they come. */
double gpu_window_early(void) {
    if (!surface_ok || cb_waiting() != 1) return 0;
    pthread_mutex_lock(&queue_mu);
    double wait = line_wait(&line, CACurrentMediaTime());
    pthread_mutex_unlock(&queue_mu);
    return wait * 1000;
}

/* the size of the picture being shown, for placing the pointer */
void gpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h) {
    pthread_mutex_lock(&canvas_mu);
    *w = show_canvas ? canvas_w : fbw;
    *h = show_canvas ? canvas_h : fbh;
    pthread_mutex_unlock(&canvas_mu);
}

#include "movie.h"

static int present(const uint32_t *fb, int fbw, int fbh, int show_canvas) {
    int ww = MIN(MAX_CANVAS,__atomic_load_n(&window_w,__ATOMIC_RELAXED));
    int wh = MIN(MAX_CANVAS,__atomic_load_n(&window_h,__ATOMIC_RELAXED));
    if (!surface_ok || ww < 1 || wh < 1) return 0;
    CGSize size = CGSizeMake(ww,wh);
    if (!CGSizeEqualToSize(layer.drawableSize,size)) {
        layer.drawableSize = size;
        pthread_mutex_lock(&queue_mu);
        queue_anew(&shown_queue);
        pthread_mutex_unlock(&queue_mu);
    }
    /* The only display wait. No lock, no outstanding encoder or command. */
    id<CAMetalDrawable> drawable = [layer nextDrawable];
    if (!drawable) return 0;
    ww = (int)drawable.texture.width;
    wh = (int)drawable.texture.height;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    if (!cb) return 0;
    id<MTLTexture> src;
    double begun = 0;
    if (show_canvas) {
        pthread_mutex_lock(&canvas_mu);
        begun = front_begun;
        src = front_ready ? [[front retain] autorelease] : nil;
        pthread_mutex_unlock(&canvas_mu);
        if (!src) return 0;
    } else {
        if (!fb || fbw < 1 || fbh < 1 || fbw > MAX_TEXTURE || fbh > MAX_TEXTURE) return 0;
        if (!framebuffer || framebuffer.width != (NSUInteger)fbw || framebuffer.height != (NSUInteger)fbh) {
            [framebuffer release];
            framebuffer = new_texture(fbw,fbh,MTLPixelFormatBGRA8Unorm,1,1,MTLTextureType2D,1,1);
        }
        if (!framebuffer) return 0;
        size_t pitch = (fbw*4+255) & ~255;
        id<MTLBuffer> pixels = [dev newBufferWithLength:pitch*fbh options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
        if (!pixels) return 0;
        uint8_t *dst = pixels.contents;
        for (int i = 0; i < fbh; i++) memcpy(dst+i*pitch,fb+i*fbw,(size_t)fbw*4);
        id<MTLBlitCommandEncoder> copy = [cb blitCommandEncoder];
        [copy copyFromBuffer:pixels sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:0
                  sourceSize:MTLSizeMake(fbw,fbh,1) toTexture:framebuffer destinationSlice:0 destinationLevel:0
           destinationOrigin:MTLOriginMake(0,0,0)];
        [copy endEncoding];
        [pixels release];
        if (!copy) return 0;
        src = framebuffer;
    }
    double scale = fmin((double)ww/src.width,(double)wh/src.height);
    double vw = src.width*scale, vh = src.height*scale;
    MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
    d.colorAttachments[0].texture = drawable.texture;
    d.colorAttachments[0].loadAction = MTLLoadActionClear;
    d.colorAttachments[0].storeAction = MTLStoreActionStore;
    d.colorAttachments[0].clearColor = MTLClearColorMake(0,0,0,1);
    id<MTLRenderCommandEncoder> rp = [cb renderCommandEncoderWithDescriptor:d];
    if (!rp) return 0;
    [rp setViewport:(MTLViewport){floor((ww-vw)*0.5),floor((wh-vh)*0.5),vw,vh,0,1}];
    [rp setRenderPipelineState:presenter_pipe];
    MovieBadge badge = movie_badge(ww,wh,vw,vh);
    [rp setFragmentBytes:&badge length:sizeof badge atIndex:0];
    [rp setFragmentTexture:src atIndex:0];
    [rp setFragmentSamplerState:show_canvas && fabs(scale-round(scale)) > 0.001 ? linear : nearest atIndex:0];
    [rp drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [rp endEncoding];
    unsigned number = show_canvas ? pictures_sent++ % 64 : 0;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        if (show_canvas) {
            pthread_mutex_lock(&queue_mu);
            ready_at[number] = done.GPUEndTime;
            pthread_mutex_unlock(&queue_mu);
        }
        if (done.status == MTLCommandBufferStatusError) __atomic_add_fetch(&present_errors,1,__ATOMIC_RELAXED);
        else __atomic_add_fetch(&present_us,(uint64_t)((done.GPUEndTime-done.GPUStartTime)*1e6),__ATOMIC_RELAXED);
    }];
    /* Establish queue order before the game may recycle this front texture.
     * Schedule presentation only after letting go of the canvas lock. */
    if (show_canvas) {
        pthread_mutex_lock(&canvas_mu);
        int current = front == src && front_ready;
        if (current) [cb enqueue];
        pthread_mutex_unlock(&canvas_mu);
        if (!current) return 0;
    }
    int sleeps = show_canvas && cb_waiting();
    unsigned in_line = 0;
    if (sleeps) {
        pthread_mutex_lock(&queue_mu);
        in_line = line_sent(&line, floor_refresh_ms() > 0 ? floor_refresh_ms() / 1000 : 1 / 60.0, CACurrentMediaTime());
        pthread_mutex_unlock(&queue_mu);
    }
    if (show_canvas) [drawable addPresentedHandler:^(id<MTLDrawable> d) {
        double at = d.presentedTime;
        floor_displayed(begun, at);
        int steady;
        pthread_mutex_lock(&queue_mu);
        double later = queue_shown(&shown_queue,cb_waiting() ? 0 : floor_refresh_ms()/1000,begun,ready_at[number],at,&steady);
        if (sleeps) line_shown(&line, in_line, ready_at[number], at);
        pthread_mutex_unlock(&queue_mu);
        floor_slide(later,steady);
    }];
    [cb presentDrawable:drawable];
    [cb commit];
    return 1;
}

int gpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas) {
    @autoreleasepool {
        int ok = present(fb,fbw,fbh,show_canvas);
        __atomic_add_fetch(ok ? &presents : &present_skips,1,__ATOMIC_RELAXED);
        return ok;
    }
}

static int g_resume_devices(DeviceState *d, int load) {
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

static void g_stats(Buf *b) {
    if (state != 1) { buf_printf(b, "GPU: %s\n", state ? (gpu_msg[0] ? gpu_msg : "unavailable") : "not used yet"); return; }
    int live = 0;
    for (uint32_t i = 1; i < res_top; i++) live += res[i].kind != R_FREE;
    buf_printf(b, "GPU: canvas %dx%d, %llu frames drawn, %llu refused as busy, %llu draws, %llu compute steps, %d objects, %lld KB%s\n", canvas_w, canvas_h,
               (unsigned long long)frames_sent, (unsigned long long)frames_refused, (unsigned long long)draws, (unsigned long long)computes, live,
               (long long)(total_bytes / 1024), lost ? ", DEVICE LOST" : "");
#ifdef CB_METAL_STAGE_CACHE
    if (cb_stage_problem()) buf_printf(b, "  shaders are compiled again at every start, for want of a cache directory: %s\n", cb_stage_problem());
#endif
    if (surface_ok) {
        uint64_t shown = __atomic_load_n(&presents, __ATOMIC_RELAXED), skipped = __atomic_load_n(&present_skips, __ATOMIC_RELAXED),
                 errors = __atomic_load_n(&present_errors, __ATOMIC_RELAXED);
        buf_printf(b, "  shown straight from the GPU: %llu frames, %.3f ms of its time each, %llu skipped, window %dx%d pixels%s\n", (unsigned long long)shown,
                   shown ? __atomic_load_n(&present_us, __ATOMIC_RELAXED) / (1000.0 * shown) : 0.0, (unsigned long long)skipped,
                   __atomic_load_n(&window_w, __ATOMIC_RELAXED), __atomic_load_n(&window_h, __ATOMIC_RELAXED),
                   errors ? xfmt(", %llu display errors", (unsigned long long)errors) : "");
    }
    pthread_mutex_lock(&recipe_mu);
    uint64_t ahead = warmed;
    double ahead_ms = warm_ms;
    pthread_mutex_unlock(&recipe_mu);
    uint64_t samples = __atomic_load_n(&gpu_samples,__ATOMIC_ACQUIRE);
    if (samples) {
        uint64_t us = __atomic_load_n(&gpu_time_us,__ATOMIC_RELAXED);
        buf_printf(b, "  Metal time: %llu us in %llu frames (%.3f ms average)\n",
                   (unsigned long long)us,(unsigned long long)samples,us / (1000.0 * samples));
    }
    if (reused) buf_printf(b, "  %llu prepared pipelines reused in ticks\n", (unsigned long long)reused);
    if (ahead) buf_printf(b, "  %llu changed shader files were compiled ahead of their swap, in the background (%.0f ms in all)\n", (unsigned long long)ahead, ahead_ms);
    static const char *names[3] = { "shaders", "pipelines", "binding sets" };
    for (int k = 0; k < 3; k++)
        if (build_n[k])
            buf_printf(b, "  %-12s built %llu times inside a tick: %.1f ms on average, %.1f ms at worst, %.1f ms the last time\n", names[k],
                       (unsigned long long)build_n[k], build_sum[k] / (double)build_n[k], build_max[k], build_last[k]);
}

static int32_t g_vendor(CbCtx *c) {
    (void)c;
#if defined(__arm64__)
    return 0x106b;
#else
    @autoreleasepool {
        id<MTLDevice> device = dev ?: [MTLCreateSystemDefaultDevice() autorelease];
        NSString *name = device.name;
        if ([name containsString:@"Intel"]) return 0x8086;
        if ([name containsString:@"AMD"]) return 0x1002;
        if ([name containsString:@"NVIDIA"]) return 0x10de;
        return 0;
    }
#endif
}

static void reset(void) {
    if (in_pass) end_pass(0);
    flush(0);
    close_timing(0);
    tick_drew = 0;
    free(ranges); ranges = NULL; capacity = nranges = 0;
    [arena release]; arena = nil; used = 0;
    drop_spares(nspare);
    [capture release]; capture = nil;
    [readback release]; readback = nil;
    free(frame_px); frame_px = NULL;
    for (uint32_t i = 1; i < res_top; i++) if (res[i].kind != R_FREE) drop(&res[i]);
}

static void g_restart(void) {
    if (state != 1) return;
    reset();
    canvas_aa = 0;
    make_canvas(default_w,default_h);
}

static void g_shutdown(void) {
    if (state == -2) return;
    state = -2;
#ifdef CB_METAL_STAGE_CACHE
    cb_stage_close();
#endif
    gpu_prepare_begin();
    reset();
    surface_ok = 0;
    [framebuffer release]; [presenter_pipe release]; [nearest release]; [linear release]; [layer release];
    [canvas release]; [front release]; [canvas_depth release]; [canvas_smooth release];
    for (int i = 0; i < 4; i++) [depths[i] release];
    [count_pipe release]; count_pipe = nil;
    for (int i = 0; i < 4; i++) { [shapes[i].indices release]; shapes[i].indices = nil; }
    [queue release]; [dev release];
}

#define GPU_NAME "metal"
#define GPU_CODE 2
#include "gpu_host.h"
