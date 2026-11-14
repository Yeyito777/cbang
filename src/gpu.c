/* gpu.c: the GPU as a floor device.
 *
 * A program gets shaders (WGSL text), buffers, textures, pipelines and draw
 * calls. Everything is named by integer handles that are checked on every use.
 * wgpu-native does the real validation: a bad shader or a mismatched draw
 * becomes an Error with a message, never a crash.
 *
 * A frame is drawn into an offscreen canvas and copied back to the CPU, where
 * the ordinary present path shows it. That costs a copy per frame and makes
 * the output identical with and without a window. The program never waits on
 * the GPU: while a frame is still being produced, starting another returns
 * Busy and the previous picture stays up. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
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

#ifndef CB_GPU

/* built without wgpu: the device is simply absent */
static int32_t g_ok(CbCtx *c) { (void)c; return 0; }
static int32_t g_zero(CbCtx *c) { (void)c; return 0; }
static int no_gpu(void) { return fail(CB_E_NOGPU, "this cbang was built without GPU support"); }
static int g_resize(CbCtx *c, int32_t w, int32_t h) { (void)c; (void)w; (void)h; return no_gpu(); }
static int g_shader(CbCtx *c, CbSlice s, int32_t *o) { (void)c; (void)s; (void)o; return no_gpu(); }
static int g_buffer(CbCtx *c, int32_t n, int32_t k, int32_t *o) { (void)c; (void)n; (void)k; (void)o; return no_gpu(); }
static int g_write(CbCtx *c, int32_t b, int32_t off, CbSlice d) { (void)c; (void)b; (void)off; (void)d; return no_gpu(); }
static int g_texture(CbCtx *c, int32_t w, int32_t h, int32_t f, int32_t *o) { (void)c; (void)w; (void)h; (void)f; (void)o; return no_gpu(); }
static int g_texture_write(CbCtx *c, int32_t t, CbSlice d) { (void)c; (void)t; (void)d; return no_gpu(); }
static int g_pipeline(CbCtx *c, int32_t s, CbSlice a, int32_t f, int32_t *o) { (void)c; (void)s; (void)a; (void)f; (void)o; return no_gpu(); }
static int g_bind(CbCtx *c, int32_t p, CbSlice r, int32_t *o) { (void)c; (void)p; (void)r; (void)o; return no_gpu(); }
static int g_begin(CbCtx *c, int32_t t, int32_t col) { (void)c; (void)t; (void)col; return no_gpu(); }
static int g_resume(CbCtx *c, int32_t t) { (void)c; (void)t; return no_gpu(); }
static int g_draw(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t f, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)f; (void)n; return no_gpu(); }
static int g_draw_indexed(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t f, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)f; (void)n; return no_gpu(); }
static int g_end(CbCtx *c) { (void)c; return no_gpu(); }
static int g_free(CbCtx *c, int32_t h) { (void)c; (void)h; return no_gpu(); }
void gpu_tick_end(void) { }
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) { (void)old_hash; (void)new_hash; (void)text; (void)n; }
void gpu_set_default_size(int w, int h) { (void)w; (void)h; }
const uint8_t *gpu_frame(int *w, int *h, int wait_ms) { (void)w; (void)h; (void)wait_ms; return NULL; }
void gpu_shutdown(void) { }
void gpu_stats(Buf *b) { buf_puts(b, "no GPU support in this build\n"); }

#else

#include "webgpu/webgpu.h"
#include "webgpu/wgpu.h"

#define MAX_RES 4096
#define MAX_CANVAS 4096
#define MAX_TEXTURE 4096
#define MAX_BUFFER_BYTES (256 * 1024 * 1024)
#define MAX_TOTAL_BYTES ((int64_t)1024 * 1024 * 1024)
#define MAX_DRAW_COUNT (8 * 1024 * 1024)
#define MAX_ATTRS 8

enum { R_FREE, R_SHADER, R_BUFFER, R_TEXTURE, R_PIPELINE, R_BIND };

typedef struct {
    int kind;
    uint32_t gen;
    int64_t bytes;
    WGPUShaderModule shader;
    char text_hash[33];     /* which text a shader was made from */
    WGPUBuffer buffer;
    int usage;              /* 1 vertex, 2 index, 3 uniform */
    WGPUTexture texture;
    WGPUTextureView view;
    WGPUSampler sampler;
    int w, h;
    WGPURenderPipeline pipeline;
    int stride;             /* bytes per vertex; 0 if the shader takes no vertex buffer */
    int has_layout;
    WGPUBindGroup bind;
    int bind_pipeline;      /* the pipeline handle a binding set was made for */
} Res;

static Res res[MAX_RES];
static int state;           /* 0 not tried, 1 working, -1 unavailable */
static WGPUInstance inst;
static WGPUAdapter adapter;
static WGPUDevice dev;
static WGPUQueue queue;
static int64_t total_bytes;
static int uncaptured;      /* an error arrived outside any scope */
static int lost;

/* the canvas: what a pass on target 0 draws into */
static WGPUTexture canvas;
static WGPUTextureView canvas_view;
static WGPUBuffer readback;
static int canvas_w = 960, canvas_h = 720, canvas_made_w, canvas_made_h;

void gpu_set_default_size(int w, int h) {
    if (state || w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return;
    canvas_w = w;
    canvas_h = h;
}
static uint32_t row_bytes;
static uint8_t *frame_px;   /* the latest finished frame, RGBA */
static int frame_ready;     /* frame_px holds a picture */
static int in_flight;       /* a frame was submitted and has not come back */
static int map_state;       /* 0 waiting, 1 mapped, -1 failed */

static WGPUCommandEncoder enc;
static WGPURenderPassEncoder pass;
static int in_pass, pass_target;
static uint64_t frames_done, frames_dropped, draws;
/* how long building objects has held up a tick: shaders, pipelines */
static double build_last[3], build_max[3], build_sum[3];
static uint64_t build_n[3];
enum { B_SHADER, B_PIPELINE, B_BIND };
static double ms_now(void);

static void built(int kind, double t0) {
    double took = ms_now() - t0;
    build_last[kind] = took;
    build_sum[kind] += took;
    build_n[kind]++;
    if (took > build_max[kind]) build_max[kind] = took;
}

static WGPUStringView sv(const char *s) { return (WGPUStringView){ s, strlen(s) }; }

static void on_uncaptured(WGPUDevice const *d, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)type; (void)u1; (void)u2;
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

static void scope_begin(void) {
    uncaptured = 0;
    wgpuDevicePushErrorScope(dev, WGPUErrorFilter_Validation);
}

/* returns 1 if anything inside the scope was refused; gpu_msg then says why */
static int scope_end(void) {
    scope_done = scope_failed = 0;
    WGPUPopErrorScopeCallbackInfo info = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_scope };
    wgpuDevicePopErrorScope(dev, info);
    for (int i = 0; !scope_done && i < 200; i++) pump();
    return scope_failed || uncaptured || !scope_done;
}

static int make_canvas(void) {
    if (canvas && canvas_made_w == canvas_w && canvas_made_h == canvas_h) return 0;
    if (canvas_view) wgpuTextureViewRelease(canvas_view);
    if (canvas) { wgpuTextureDestroy(canvas); wgpuTextureRelease(canvas); }
    if (readback) { wgpuBufferDestroy(readback); wgpuBufferRelease(readback); }
    canvas = NULL;
    canvas_view = NULL;
    readback = NULL;
    row_bytes = ((uint32_t)canvas_w * 4 + 255u) & ~255u;
    scope_begin();
    WGPUTextureDescriptor td = { .usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc | WGPUTextureUsage_TextureBinding,
                                 .dimension = WGPUTextureDimension_2D, .size = { (uint32_t)canvas_w, (uint32_t)canvas_h, 1 },
                                 .format = WGPUTextureFormat_RGBA8Unorm, .mipLevelCount = 1, .sampleCount = 1 };
    canvas = wgpuDeviceCreateTexture(dev, &td);
    if (canvas) canvas_view = wgpuTextureCreateView(canvas, NULL);
    WGPUBufferDescriptor bd = { .usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst, .size = (uint64_t)row_bytes * (uint32_t)canvas_h };
    readback = wgpuDeviceCreateBuffer(dev, &bd);
    if (scope_end() || !canvas || !canvas_view || !readback) return -1;
    uint8_t *px = realloc(frame_px, (size_t)canvas_w * (size_t)canvas_h * 4);
    if (!px) return -1;
    frame_px = px;
    memset(frame_px, 0, (size_t)canvas_w * (size_t)canvas_h * 4);
    frame_ready = 0;
    canvas_made_w = canvas_w;
    canvas_made_h = canvas_h;
    return 0;
}

static int gpu_up(void) {
    if (lost) return 0;
    if (state) return state == 1;
    state = -1;
    wgpuSetLogCallback(on_log, NULL);
    wgpuSetLogLevel(WGPULogLevel_Off);
    inst = wgpuCreateInstance(NULL);
    if (!inst) { fail(0, "cannot start wgpu"); return 0; }
    WGPURequestAdapterOptions opts = { .powerPreference = WGPUPowerPreference_HighPerformance };
    WGPURequestAdapterCallbackInfo ai = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_adapter };
    wgpuInstanceRequestAdapter(inst, &opts, ai);
    for (int i = 0; !adapter && i < 200; i++) wgpuInstanceProcessEvents(inst);
    if (!adapter) return 0;
    WGPUDeviceDescriptor dd = { 0 };
    dd.uncapturedErrorCallbackInfo.callback = on_uncaptured;
    dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    dd.deviceLostCallbackInfo.callback = on_lost;
    WGPURequestDeviceCallbackInfo di = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_device };
    wgpuAdapterRequestDevice(adapter, &dd, di);
    for (int i = 0; !dev && i < 200; i++) wgpuInstanceProcessEvents(inst);
    if (!dev) return 0;
    queue = wgpuDeviceGetQueue(dev);
    if (make_canvas()) return 0;
    state = 1;
    return 1;
}

/* ---- compiling ahead ----
 * Turning a shader into something the GPU can run takes the driver tens of
 * milliseconds, and it happens inside gpu_pipeline, inside a tick. But the
 * driver remembers: the same shader built a second time costs a fraction of a
 * millisecond, even on another device. So when `cbang apply` brings a changed
 * shader file, the swap's background thread builds it once on a scratch device,
 * the way the program last built the old version. By the time the program
 * builds it for real, the slow part is already done. */
#include <pthread.h>
typedef struct { char hash[33]; int n; int32_t counts[MAX_ATTRS]; int flags; } Recipe;
#define MAX_RECIPES 256
static Recipe recipes[MAX_RECIPES];
static int nrecipes;
static pthread_mutex_t recipe_mu = PTHREAD_MUTEX_INITIALIZER;
static WGPUDevice scratch;
static uint64_t warmed;
static double warm_ms;

static void remember(const char *hash, const int32_t *counts, int n, int flags) {
    if (!hash[0]) return;
    pthread_mutex_lock(&recipe_mu);
    int have = 0;
    for (int i = 0; i < nrecipes && !have; i++)
        have = !strcmp(recipes[i].hash, hash) && recipes[i].n == n && recipes[i].flags == flags && !memcmp(recipes[i].counts, counts, sizeof(int32_t) * (size_t)n);
    if (!have) {
        Recipe *r = &recipes[nrecipes < MAX_RECIPES ? nrecipes++ : (int)(warmed % MAX_RECIPES)];
        memset(r, 0, sizeof *r);
        snprintf(r->hash, sizeof r->hash, "%s", hash);
        r->n = n;
        r->flags = flags;
        memcpy(r->counts, counts, sizeof(int32_t) * (size_t)n);
    }
    pthread_mutex_unlock(&recipe_mu);
}

static WGPURenderPipeline make_pipeline(WGPUDevice d, WGPUShaderModule module, const int32_t *counts, int n, int flags, int *stride_out) {
    static const WGPUVertexFormat fmt[5] = { 0, WGPUVertexFormat_Float32, WGPUVertexFormat_Float32x2, WGPUVertexFormat_Float32x3, WGPUVertexFormat_Float32x4 };
    WGPUVertexAttribute at[MAX_ATTRS];
    memset(at, 0, sizeof at);
    int stride = 0;
    for (int i = 0; i < n; i++) {
        at[i].format = fmt[counts[i]];
        at[i].offset = (uint64_t)stride;
        at[i].shaderLocation = (uint32_t)i;
        stride += counts[i] * 4;
    }
    int blend_mode = flags & 15, topo = (flags >> 4) & 15;
    WGPUBlendState blend;
    blend.color.operation = blend.alpha.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
    blend.color.dstFactor = blend_mode == 2 ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
    blend.alpha.srcFactor = WGPUBlendFactor_One;
    blend.alpha.dstFactor = blend_mode == 2 ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
    WGPUColorTargetState target = { .format = WGPUTextureFormat_RGBA8Unorm, .blend = blend_mode ? &blend : NULL, .writeMask = WGPUColorWriteMask_All };
    WGPUFragmentState frag = { .module = module, .entryPoint = sv("fs_main"), .targetCount = 1, .targets = &target };
    WGPUVertexBufferLayout vb = { .stepMode = WGPUVertexStepMode_Vertex, .arrayStride = (uint64_t)stride, .attributeCount = (size_t)n, .attributes = at };
    WGPURenderPipelineDescriptor d2 = { 0 };
    d2.vertex.module = module;
    d2.vertex.entryPoint = sv("vs_main");
    d2.vertex.bufferCount = n ? 1 : 0;
    d2.vertex.buffers = n ? &vb : NULL;
    d2.primitive.topology = topo == 1 ? WGPUPrimitiveTopology_LineList : topo == 2 ? WGPUPrimitiveTopology_PointList : WGPUPrimitiveTopology_TriangleList;
    d2.primitive.frontFace = WGPUFrontFace_CCW;
    d2.primitive.cullMode = WGPUCullMode_None;
    d2.multisample.count = 1;
    d2.multisample.mask = 0xFFFFFFFFu;
    d2.fragment = &frag;
    if (stride_out) *stride_out = stride;
    return wgpuDeviceCreateRenderPipeline(d, &d2);
}

/* ---- reading a shader's vertex inputs ----
 * For a shader file the program has never built, nobody has said how its
 * vertices are laid out. The shader says so itself: the @location inputs of
 * vs_main. This reads just enough WGSL to find them. A wrong guess costs
 * nothing: the scratch build is refused and the program builds as it would
 * have anyway. */
static int floats_in(const char *t, size_t n) {
    static const struct { const char *name; int floats; } types[] = {
        { "f32", 1 }, { "vec2f", 2 }, { "vec3f", 3 }, { "vec4f", 4 }, { "vec2<f32>", 2 }, { "vec3<f32>", 3 }, { "vec4<f32>", 4 }, { NULL, 0 }
    };
    for (int i = 0; types[i].name; i++)
        if (strlen(types[i].name) == n && !memcmp(types[i].name, t, n)) return types[i].floats;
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

/* notes every `@location(k) name: type` in [p, end); 0 if one is not made of floats */
static int scan_locations(const char *p, const char *end, int32_t counts[MAX_ATTRS]) {
    for (;;) {
        const char *at = NULL;
        for (const char *q = p; q + 10 <= end; q++)
            if (!memcmp(q, "@location(", 10)) { at = q; break; }
        if (!at) return 1;
        long k = strtol(at + 10, NULL, 10);
        char type[48];
        p = read_type(at + 10, end, type);
        int f = floats_in(type, strlen(type));
        if (k < 0 || k >= MAX_ATTRS || !f) return 0;
        counts[k] = f;
    }
}

/* the vertex layout vs_main asks for: the number of attributes, or -1 if it cannot be told */
static int guess_attrs(const char *raw, size_t len, int32_t counts[MAX_ATTRS]) {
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
    memset(counts, 0, sizeof(int32_t) * MAX_ATTRS);
    const char *fn = strstr(text, "fn vs_main");
    const char *open = fn ? strchr(fn, '(') : NULL;
    if (open && strstr(text, "fn fs_main")) {
        const char *close = open;
        for (int depth = 0; *close; close++) {
            if (*close == '(') depth++;
            if (*close == ')' && --depth == 0) break;
        }
        int ok = *close && scan_locations(open, close, counts);
        /* inputs may also arrive bundled in a struct */
        for (const char *p = open; ok && p < close; ) {
            char type[48];
            p = read_type(p, close, type);
            if (p < close) p++;
            if (!type[0] || floats_in(type, strlen(type)) || !strcmp(type, "u32") || !strcmp(type, "i32") || !strcmp(type, "bool")) continue;
            const char *def = text;
            size_t tn = strlen(type);
            while ((def = strstr(def, "struct")) != NULL) {
                const char *name = def + 6;
                while (*name == ' ' || *name == '\n' || *name == '\t') name++;
                if (!strncmp(name, type, tn) && !is_word(name[tn])) break;
                def += 6;
            }
            const char *body = def ? strchr(def, '{') : NULL, *stop = body ? strchr(body, '}') : NULL;
            if (body && stop) ok = scan_locations(body, stop, counts);
        }
        if (ok) {
            int n = 0;
            while (n < MAX_ATTRS && counts[n]) n++;
            int gap = 0;
            for (int i = n; i < MAX_ATTRS; i++) gap |= counts[i] != 0;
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

/* Runs on the swap's background thread. old_hash is the content the file had,
 * new_hash and text what it has now. Touches only the scratch device. */
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) {
    if (state != 1 || lost || n == 0 || n > 1024 * 1024) return;
    size_t len = strnlen(text, n);
    Recipe todo[16];
    int ntodo = 0;
    pthread_mutex_lock(&recipe_mu);
    for (int i = 0; old_hash && i < nrecipes && ntodo < 16; i++)
        if (!strcmp(recipes[i].hash, old_hash)) todo[ntodo++] = recipes[i];
    pthread_mutex_unlock(&recipe_mu);
    int known = ntodo > 0;
    if (!known) {
        /* never built: read the layout off the shader, and cover every way it could be drawn */
        int32_t counts[MAX_ATTRS];
        int na = guess_attrs(text, len, counts);
        if (na < 0) return;
        for (int blend = 0; blend < 3; blend++)
            for (int topo = 0; topo < 3; topo++) {
                Recipe *r = &todo[ntodo++];
                memset(r, 0, sizeof *r);
                r->n = na;
                r->flags = blend + topo * 16;
                memcpy(r->counts, counts, sizeof(int32_t) * (size_t)na);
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
    for (int i = 0; i < ntodo && !scratch_refused; i++) {
        WGPURenderPipeline p = make_pipeline(scratch, module, todo[i].counts, todo[i].n, todo[i].flags, NULL);
        if (p) wgpuRenderPipelineRelease(p);
        if (known && !scratch_refused) remember(new_hash, todo[i].counts, todo[i].n, todo[i].flags);  /* so the next edit of the file is covered too */
    }
    wgpuShaderModuleRelease(module);
    if (scratch_refused) return;
    pthread_mutex_lock(&recipe_mu);
    warmed++;
    warm_ms += ms_now() - t0;
    pthread_mutex_unlock(&recipe_mu);
}

#define NEED_GPU() do { if (!gpu_up()) return gpu_msg[0] ? CB_E_NOGPU : fail(CB_E_NOGPU, "no GPU is available"); } while (0)

/* ---- handles ---- */
static Res *get(int32_t h, int kind) {
    uint32_t idx = (uint32_t)h & 0xFFF, gen = (uint32_t)h >> 12;
    if (h <= 0 || idx == 0 || res[idx].kind != kind || res[idx].gen != gen) return NULL;
    return &res[idx];
}

static int take_slot(int kind, Res **out, int32_t *handle) {
    for (uint32_t i = 1; i < MAX_RES; i++) {
        if (res[i].kind != R_FREE) continue;
        uint32_t gen = res[i].gen + 1;
        if (gen >= (1u << 19)) gen = 1;
        memset(&res[i], 0, sizeof res[i]);
        res[i].kind = kind;
        res[i].gen = gen;
        *out = &res[i];
        *handle = (int32_t)((gen << 12) | i);
        return 0;
    }
    return fail(CB_E_TOOMANY, "too many GPU objects are alive; free some with gpu_free");
}

static void drop(Res *r) {
    if (r->shader) wgpuShaderModuleRelease(r->shader);
    if (r->buffer) { wgpuBufferDestroy(r->buffer); wgpuBufferRelease(r->buffer); }
    if (r->view) wgpuTextureViewRelease(r->view);
    if (r->sampler) wgpuSamplerRelease(r->sampler);
    if (r->texture) { wgpuTextureDestroy(r->texture); wgpuTextureRelease(r->texture); }
    if (r->pipeline) wgpuRenderPipelineRelease(r->pipeline);
    if (r->bind) wgpuBindGroupRelease(r->bind);
    total_bytes -= r->bytes;
    uint32_t gen = r->gen;
    memset(r, 0, sizeof *r);
    r->gen = gen;
}

static int32_t g_ok(CbCtx *c) { (void)c; return gpu_up(); }
static int32_t g_width(CbCtx *c) { (void)c; return canvas_w; }
static int32_t g_height(CbCtx *c) { (void)c; return canvas_h; }

static int g_resize(CbCtx *c, int32_t w, int32_t h) {
    (void)c;
    NEED_GPU();
    if (w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return fail(CB_E_BOUNDS, "the canvas must be between 1 and 4096 pixels on each side");
    if (in_pass || in_flight) return fail(CB_E_BUSY, "a frame is still being drawn");
    canvas_w = w;
    canvas_h = h;
    if (make_canvas()) return CB_E_GPU;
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
    if (usage < 1 || usage > 3) return fail(CB_E_BOUNDS, "the buffer kind must be GPU_VERTEX, GPU_INDEX or GPU_UNIFORM");
    int64_t size = ((int64_t)bytes + 3) & ~(int64_t)3;
    if (total_bytes + size > MAX_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_BUFFER, &r, out);
    if (e) return e;
    scope_begin();
    WGPUBufferDescriptor d = { .size = (uint64_t)size, .usage = WGPUBufferUsage_CopyDst | (usage == 1 ? WGPUBufferUsage_Vertex : usage == 2 ? WGPUBufferUsage_Index : WGPUBufferUsage_Uniform) };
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

static int g_texture(CbCtx *c, int32_t w, int32_t h, int32_t filter, int32_t *out) {
    NEED_GPU();
    if (w < 1 || h < 1 || w > MAX_TEXTURE || h > MAX_TEXTURE) return fail(CB_E_BOUNDS, "a texture must be between 1 and 4096 pixels on each side");
    int64_t size = (int64_t)w * h * 4;
    if (total_bytes + size > MAX_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_TEXTURE, &r, out);
    if (e) return e;
    scope_begin();
    WGPUTextureDescriptor td = { .usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                                 .dimension = WGPUTextureDimension_2D, .size = { (uint32_t)w, (uint32_t)h, 1 },
                                 .format = WGPUTextureFormat_RGBA8Unorm, .mipLevelCount = 1, .sampleCount = 1 };
    r->texture = wgpuDeviceCreateTexture(dev, &td);
    if (r->texture) r->view = wgpuTextureCreateView(r->texture, NULL);
    WGPUFilterMode f = filter ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    WGPUSamplerDescriptor sd = { .addressModeU = WGPUAddressMode_ClampToEdge, .addressModeV = WGPUAddressMode_ClampToEdge,
                                 .addressModeW = WGPUAddressMode_ClampToEdge, .magFilter = f, .minFilter = f,
                                 .mipmapFilter = WGPUMipmapFilterMode_Nearest, .lodMinClamp = 0, .lodMaxClamp = 32, .maxAnisotropy = 1 };
    r->sampler = wgpuDeviceCreateSampler(dev, &sd);
    r->w = w;
    r->h = h;
    if (scope_end() || !r->texture || !r->view || !r->sampler) { drop(r); return CB_E_GPU; }
    r->bytes = size;
    total_bytes += size;
    return 0;
}

/* pixels are 0xAARRGGBB, one int each, row by row from the top */
static int g_texture_write(CbCtx *c, int32_t texture, CbSlice px) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    size_t count = (size_t)r->w * (size_t)r->h;
    if (px.n < count) return fail(CB_E_BOUNDS, "the array holds fewer pixels than the texture");
    c->budget -= (int64_t)count / 16 + 10;
    uint8_t *rgba = malloc(count * 4);
    if (!rgba) return fail(CB_E_NOMEM, "out of memory");
    const uint32_t *src = px.p;
    for (size_t i = 0; i < count; i++) {
        uint32_t v = src[i];
        rgba[i * 4] = (uint8_t)(v >> 16);
        rgba[i * 4 + 1] = (uint8_t)(v >> 8);
        rgba[i * 4 + 2] = (uint8_t)v;
        rgba[i * 4 + 3] = (uint8_t)(v >> 24);
    }
    WGPUTexelCopyTextureInfo dst = { .texture = r->texture, .aspect = WGPUTextureAspect_All };
    WGPUTexelCopyBufferLayout layout = { .bytesPerRow = (uint32_t)r->w * 4, .rowsPerImage = (uint32_t)r->h };
    WGPUExtent3D size = { (uint32_t)r->w, (uint32_t)r->h, 1 };
    scope_begin();
    wgpuQueueWriteTexture(queue, &dst, rgba, count * 4, &layout, &size);
    int bad = scope_end();
    free(rgba);
    return bad ? CB_E_GPU : 0;
}

/* attrs: how many floats each vertex attribute has, in location order (0 ends the list).
 * flags: a blend mode plus a topology. Entry points are vs_main and fs_main. */
static int g_pipeline(CbCtx *c, int32_t shader, CbSlice attrs, int32_t flags, int32_t *out) {
    NEED_GPU();
    Res *s = get(shader, R_SHADER);
    if (!s) return fail(CB_E_BADHANDLE, "not a live GPU shader");
    const int32_t *counts = attrs.p;
    int n = 0, stride = 0;
    int32_t clean[MAX_ATTRS];
    for (uint32_t i = 0; i < attrs.n && counts[i] != 0; i++) {
        if (n == MAX_ATTRS) return fail(CB_E_BOUNDS, "a pipeline takes at most 8 vertex attributes");
        if (counts[i] < 1 || counts[i] > 4) return fail(CB_E_BOUNDS, "each vertex attribute has 1 to 4 floats");
        clean[n++] = counts[i];
    }
    int blend_mode = flags & 15, topo = (flags >> 4) & 15;
    if (blend_mode > 2 || topo > 2 || (flags & ~0xFF)) return fail(CB_E_BOUNDS, "unknown pipeline flags");
    c->budget -= 20000;
    Res *r;
    int e = take_slot(R_PIPELINE, &r, out);
    if (e) return e;
    double t0 = ms_now();
    scope_begin();
    r->pipeline = make_pipeline(dev, s->shader, clean, n, flags, &stride);
    r->stride = stride;
    int bad = scope_end() || !r->pipeline;
    built(B_PIPELINE, t0);
    if (bad) { drop(r); return CB_E_GPU; }
    remember(s->text_hash, clean, n, flags);
    return 0;
}

/* resources: what the shader's @group(0) reads, in binding order. A buffer
 * takes one binding; a texture takes two, the texture and then its sampler. */
static int g_bind(CbCtx *c, int32_t pipeline, CbSlice resources, int32_t *out) {
    NEED_GPU();
    Res *p = get(pipeline, R_PIPELINE);
    if (!p) return fail(CB_E_BADHANDLE, "not a live GPU pipeline");
    WGPUBindGroupEntry en[32];
    memset(en, 0, sizeof en);
    const int32_t *hs = resources.p;
    int n = 0;
    for (uint32_t i = 0; i < resources.n && hs[i] != 0; i++) {
        if (n + 2 > 32) return fail(CB_E_BOUNDS, "too many resources in one binding set");
        Res *b = get(hs[i], R_BUFFER), *t = get(hs[i], R_TEXTURE);
        if (b && b->usage == 3) {
            en[n].binding = (uint32_t)n;
            en[n].buffer = b->buffer;
            en[n].size = (uint64_t)b->bytes;
            n++;
        } else if (t) {
            en[n].binding = (uint32_t)n;
            en[n].textureView = t->view;
            n++;
            en[n].binding = (uint32_t)n;
            en[n].sampler = t->sampler;
            n++;
        } else return fail(CB_E_BADHANDLE, "a binding set takes uniform buffers and textures");
    }
    c->budget -= 500;
    Res *r;
    int e = take_slot(R_BIND, &r, out);
    if (e) return e;
    double t0 = ms_now();
    scope_begin();
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(p->pipeline, 0);
    if (layout) {
        WGPUBindGroupDescriptor d = { .layout = layout, .entryCount = (size_t)n, .entries = en };
        r->bind = wgpuDeviceCreateBindGroup(dev, &d);
        wgpuBindGroupLayoutRelease(layout);
    }
    r->bind_pipeline = pipeline;
    int bad = scope_end() || !r->bind;
    built(B_BIND, t0);
    if (bad) { drop(r); return CB_E_GPU; }
    return 0;
}

static int begin_pass(int32_t target, int clear, int32_t color) {
    NEED_GPU();
    if (in_pass) return fail(CB_E_BUSY, "a pass is already open; call gpu_end first");
    WGPUTextureView view = canvas_view;
    if (target) {
        Res *t = get(target, R_TEXTURE);
        if (!t) return fail(CB_E_BADHANDLE, "the target must be 0 for the screen or a live texture");
        view = t->view;
    } else if (in_flight) return fail(CB_E_BUSY, "the previous frame is still being drawn");
    scope_begin();
    enc = wgpuDeviceCreateCommandEncoder(dev, NULL);
    uint32_t v = (uint32_t)color;
    WGPURenderPassColorAttachment att = { .view = view, .depthSlice = WGPU_DEPTH_SLICE_UNDEFINED, .loadOp = clear ? WGPULoadOp_Clear : WGPULoadOp_Load,
                                          .storeOp = WGPUStoreOp_Store,
                                          .clearValue = { ((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0, (v & 255) / 255.0, target ? (v >> 24) / 255.0 : 1.0 } };
    WGPURenderPassDescriptor d = { .colorAttachmentCount = 1, .colorAttachments = &att };
    pass = enc ? wgpuCommandEncoderBeginRenderPass(enc, &d) : NULL;
    if (!enc || !pass) {
        scope_end();
        if (pass) wgpuRenderPassEncoderRelease(pass);
        if (enc) wgpuCommandEncoderRelease(enc);
        enc = NULL;
        pass = NULL;
        return CB_E_GPU;
    }
    in_pass = 1;
    pass_target = target;
    return 0;
}

static int g_begin(CbCtx *c, int32_t target, int32_t color) { c->budget -= 200; return begin_pass(target, 1, color); }
static int g_resume(CbCtx *c, int32_t target) { c->budget -= 200; return begin_pass(target, 0, 0); }

static int draw(CbCtx *c, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t indices, int indexed, int32_t first, int32_t count) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    Res *p = get(pipeline, R_PIPELINE);
    if (!p) return fail(CB_E_BADHANDLE, "not a live GPU pipeline");
    if (first < 0 || count < 0 || count > MAX_DRAW_COUNT) return fail(CB_E_BOUNDS, "the draw range is out of bounds");
    Res *vb = NULL, *ib = NULL, *bg = NULL;
    if (p->stride) {
        vb = get(vertices, R_BUFFER);
        if (!vb || vb->usage != 1) return fail(CB_E_BADHANDLE, "this pipeline needs a GPU_VERTEX buffer");
    }
    if (indexed) {
        ib = get(indices, R_BUFFER);
        if (!ib || ib->usage != 2) return fail(CB_E_BADHANDLE, "an indexed draw needs a GPU_INDEX buffer");
        if (((int64_t)first + count) * 4 > ib->bytes) return fail(CB_E_BOUNDS, "the draw reads past the end of the index buffer");
    } else if (vb && ((int64_t)first + count) * p->stride > vb->bytes) {
        return fail(CB_E_BOUNDS, "the draw reads past the end of the vertex buffer");
    }
    if (bindings) {
        bg = get(bindings, R_BIND);
        if (!bg) return fail(CB_E_BADHANDLE, "not a live binding set");
        if (bg->bind_pipeline != pipeline) return fail(CB_E_BADHANDLE, "this binding set was made for a different pipeline");
    }
    c->budget -= count / 4 + 100;
    draws++;
    wgpuRenderPassEncoderSetPipeline(pass, p->pipeline);
    if (bg) wgpuRenderPassEncoderSetBindGroup(pass, 0, bg->bind, 0, NULL);
    if (vb) wgpuRenderPassEncoderSetVertexBuffer(pass, 0, vb->buffer, 0, (uint64_t)vb->bytes);
    if (indexed) {
        wgpuRenderPassEncoderSetIndexBuffer(pass, ib->buffer, WGPUIndexFormat_Uint32, 0, (uint64_t)ib->bytes);
        wgpuRenderPassEncoderDrawIndexed(pass, (uint32_t)count, 1, (uint32_t)first, 0, 0);
    } else {
        wgpuRenderPassEncoderDraw(pass, (uint32_t)count, 1, (uint32_t)first, 0);
    }
    return 0;
}

static int g_draw(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t first, int32_t count) { return draw(c, p, b, v, 0, 0, first, count); }
static int g_draw_indexed(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t first, int32_t count) { return draw(c, p, b, v, i, 1, first, count); }

static void on_map(WGPUMapAsyncStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u1; (void)u2;
    map_state = st == WGPUMapAsyncStatus_Success ? 1 : -1;
}

/* closes the pass; `submit` 0 throws the work away */
static int end_pass(int submit) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open");
    in_pass = 0;
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    pass = NULL;
    int to_screen = pass_target == 0;
    if (submit && to_screen) {
        WGPUTexelCopyTextureInfo src = { .texture = canvas, .aspect = WGPUTextureAspect_All };
        WGPUTexelCopyBufferInfo dst = { .layout = { .bytesPerRow = row_bytes, .rowsPerImage = (uint32_t)canvas_h }, .buffer = readback };
        WGPUExtent3D size = { (uint32_t)canvas_w, (uint32_t)canvas_h, 1 };
        wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &size);
    }
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    enc = NULL;
    int bad = scope_end();
    if (cb && submit && !bad) {
        wgpuQueueSubmit(queue, 1, &cb);
        if (to_screen) {
            map_state = 0;
            in_flight = 1;
            floor_show_gpu(1);
            WGPUBufferMapCallbackInfo mi = { .mode = WGPUCallbackMode_AllowSpontaneous, .callback = on_map };
            wgpuBufferMapAsync(readback, WGPUMapMode_Read, 0, (size_t)row_bytes * (size_t)canvas_h, mi);
        }
    }
    if (cb) wgpuCommandBufferRelease(cb);
    return bad ? CB_E_GPU : 0;
}

static int g_end(CbCtx *c) { c->budget -= 200; return end_pass(1); }

static int g_free(CbCtx *c, int32_t h) {
    (void)c;
    uint32_t idx = (uint32_t)h & 0xFFF;
    if (h <= 0 || idx == 0 || res[idx].kind == R_FREE || res[idx].gen != (uint32_t)h >> 12) return fail(CB_E_BADHANDLE, "not a live GPU object");
    if (in_pass) return fail(CB_E_BUSY, "GPU objects cannot be freed while a pass is open");
    drop(&res[idx]);
    return 0;
}

/* a pass left open when a tick ends (an Error on the way, usually) is thrown away */
void gpu_tick_end(void) {
    if (in_pass) end_pass(0);
}

static double ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

/* The latest finished frame, or NULL if the program has not drawn one. Waits
 * at most wait_ms for a frame that is on its way. */
const uint8_t *gpu_frame(int *w, int *h, int wait_ms) {
    if (state != 1) return NULL;
    if (in_flight) {
        double deadline = ms_now() + wait_ms;
        for (;;) {
            pump();
            if (map_state || ms_now() >= deadline) break;
            struct timespec nap = { 0, 200000 };
            nanosleep(&nap, NULL);
        }
        if (map_state == 1) {
            const uint8_t *src = wgpuBufferGetConstMappedRange(readback, 0, (size_t)row_bytes * (size_t)canvas_h);
            if (src) {
                for (int y = 0; y < canvas_h; y++) memcpy(frame_px + (size_t)y * (size_t)canvas_w * 4, src + (size_t)y * row_bytes, (size_t)canvas_w * 4);
                frame_ready = 1;
                frames_done++;
            }
            wgpuBufferUnmap(readback);
            in_flight = 0;
        } else if (map_state == -1) {
            in_flight = 0;
            frames_dropped++;
        }
    }
    if (!frame_ready) return NULL;
    *w = canvas_w;
    *h = canvas_h;
    return frame_px;
}

void gpu_stats(Buf *b) {
    if (state != 1) { buf_printf(b, "GPU: %s\n", state ? (gpu_msg[0] ? gpu_msg : "unavailable") : "not used yet"); return; }
    int live = 0;
    for (int i = 1; i < MAX_RES; i++) live += res[i].kind != R_FREE;
    buf_printf(b, "GPU: canvas %dx%d, %llu frames shown, %llu dropped, %llu draws, %d objects, %lld KB%s%s\n", canvas_w, canvas_h,
               (unsigned long long)frames_done, (unsigned long long)frames_dropped, (unsigned long long)draws, live, (long long)(total_bytes / 1024),
               in_flight ? ", a frame is in flight" : "", lost ? ", DEVICE LOST" : "");
    static const char *names[3] = { "shaders", "pipelines", "binding sets" };
    pthread_mutex_lock(&recipe_mu);
    uint64_t ahead = warmed;
    double ahead_ms = warm_ms;
    pthread_mutex_unlock(&recipe_mu);
    if (ahead) buf_printf(b, "  %llu changed shader files were compiled ahead of their swap, in the background (%.0f ms in all)\n", (unsigned long long)ahead, ahead_ms);
    for (int k = 0; k < 3; k++)
        if (build_n[k])
            buf_printf(b, "  %-12s built %llu times inside a tick: %.1f ms on average, %.1f ms at worst, %.1f ms the last time\n", names[k],
                       (unsigned long long)build_n[k], build_sum[k] / (double)build_n[k], build_max[k], build_last[k]);
}

void gpu_shutdown(void) {
    if (state != 1) return;
    state = -1;
    if (in_pass) end_pass(0);
    for (int i = 1; i < MAX_RES; i++)
        if (res[i].kind != R_FREE) drop(&res[i]);
    if (canvas_view) wgpuTextureViewRelease(canvas_view);
    if (canvas) wgpuTextureRelease(canvas);
    if (readback) wgpuBufferRelease(readback);
    if (queue) wgpuQueueRelease(queue);
    if (scratch) wgpuDeviceRelease(scratch);
    if (dev) wgpuDeviceRelease(dev);
    if (adapter) wgpuAdapterRelease(adapter);
    if (inst) wgpuInstanceRelease(inst);
    free(frame_px);
    frame_px = NULL;
}

#endif

#ifndef CB_GPU
#define g_width g_zero
#define g_height g_zero
#endif

void gpu_fill_host(CbHost *h) {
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
}
