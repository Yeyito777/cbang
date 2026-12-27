/* Graphics floor for builds without a native driver. Window dimensions
 * remain available to programs using the pixel buffer. */
#include "floor.h"

static const char *gpu_msg = "";

static int no_gpu(void) {
    gpu_msg = "this cbang was built without GPU support";
    return CB_E_NOGPU;
}

static int window_w, window_h;      /* the window in physical pixels, told to us by the floor */

static int32_t g_vendor(CbCtx *c) { (void)c; return 0; }
static int32_t g_frame_us(CbCtx *c) { (void)c; return 0; }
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
static int g_begin_over(CbCtx *c, CbSlice t, int32_t d, int32_t col) { (void)c; (void)t; (void)d; (void)col; return no_gpu(); }
static int g_forget(CbCtx *c, int32_t t) { (void)c; (void)t; return no_gpu(); }
static int g_draw_counted(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t first,
                          int32_t count, int32_t limit, int32_t storage, int32_t offset) {
    (void)c; (void)p; (void)b; (void)v; (void)i; (void)first; (void)count; (void)limit; (void)storage; (void)offset;
    return no_gpu();
}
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
static int g_draw_from(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t f, int32_t n, int32_t fi, int32_t k) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)f; (void)n; (void)fi; (void)k; return no_gpu(); }
static int g_draw_indexed_from(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t x, int32_t f, int32_t n, int32_t bv, int32_t fi, int32_t k) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)x; (void)f; (void)n; (void)bv; (void)fi; (void)k; return no_gpu(); }
static int g_draw_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, CbSlice l, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)l; (void)n; return no_gpu(); }
static int g_draw_indexed_list(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t i, int32_t x, CbSlice l, int32_t n) { (void)c; (void)p; (void)b; (void)v; (void)i; (void)x; (void)l; (void)n; return no_gpu(); }
static int g_texture_array(CbCtx *c, int32_t w, int32_t h, int32_t l, int32_t f, int32_t *o) { (void)c; (void)w; (void)h; (void)l; (void)f; (void)o; return no_gpu(); }
static int g_texture_3d(CbCtx *c, int32_t w, int32_t h, int32_t d, int32_t f, int32_t fl, int32_t *o) { (void)c; (void)w; (void)h; (void)d; (void)f; (void)fl; (void)o; return no_gpu(); }
static int g_texture_write_layer(CbCtx *c, int32_t t, int32_t l, CbSlice d) { (void)c; (void)t; (void)l; (void)d; return no_gpu(); }

uint64_t gpu_frame_count(void) { return 0; }
void gpu_tick_end(int patient) { (void)patient; }
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) { (void)old_hash; (void)new_hash; (void)text; (void)n; }
void gpu_set_default_size(int w, int h) { (void)w; (void)h; }
const uint8_t *gpu_capture(int *w, int *h, int wait_ms, int *again) { (void)w; (void)h; (void)wait_ms; (void)again; return NULL; }
int gpu_window_attach(int kind, void *a, void *b, int hidden) { (void)kind; (void)a; (void)b; (void)hidden; return 0; }
int gpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas) { (void)fb; (void)fbw; (void)fbh; (void)show_canvas; return 0; }
int gpu_window_shown(void) { return 0; }
double gpu_window_early(void) { return 0; }
void gpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h) { (void)show_canvas; *w = fbw; *h = fbh; }

static void g_restart(void) { }
static void g_shutdown(void) { }
static int g_resume_devices(DeviceState *d, int load) {
    if (load && d->gpu) return -1;
    for (int i = 1; i < 65536; i++) if (d->resources[i]) return -1;
    return 0;
}
static void g_stats(Buf *b) { buf_puts(b, "no GPU support in this build\n"); }

#define GPU_NAME "none"
#define GPU_CODE 0
#include "gpu_host.h"
