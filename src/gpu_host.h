/* Included at the end of the one graphics driver linked into the holder.
 * CUDA is a separate device with its own handles and queue. */
#include "gpu_cuda.h"

int gpu_configure(void) {
    const char *s = getenv("CBANG_GPU");
    if (!s || !*s || !strcmp(s, "auto")) return 0;
#ifdef CB_NATIVE_GPU
    if (!strcmp(s, "native") || !strcmp(s, GPU_NAME)) return 0;
#endif
    fprintf(stderr, "cbang: GPU backend '%s' is unavailable in this build. Options: auto"
#ifdef CB_NATIVE_GPU
                    ", native, " GPU_NAME
#endif
                    "\n", s);
    return -1;
}

int32_t gpu_backend_code(CbCtx *c) { (void)c; return GPU_CODE; }
#if !defined(CB_NATIVE_GPU) || defined(__APPLE__)
static int32_t g_preparing(CbCtx *c) { (void)c; return 0; }
#endif

/* copies the text of the last GPU error into dst; returns its length */
static int32_t g_message(CbCtx *c, CbSlice dst) {
    (void)c;
    size_t n = strlen(gpu_msg);
    if (n > dst.n) n = dst.n;
    memcpy(dst.p, gpu_msg, n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}

void gpu_window_size(int w, int h) {
    __atomic_store_n(&window_w, w, __ATOMIC_RELAXED);
    __atomic_store_n(&window_h, h, __ATOMIC_RELAXED);
}

static int32_t g_window_width(CbCtx *c) {
    int w = __atomic_load_n(&window_w, __ATOMIC_RELAXED);
    return w > 0 ? w : g_width(c);
}

static int32_t g_window_height(CbCtx *c) {
    int h = __atomic_load_n(&window_h, __ATOMIC_RELAXED);
    return h > 0 ? h : g_height(c);
}

void gpu_fill_host(CbHost *h) {
    h->gpu_backend = gpu_backend_code;
    h->gpu_preparing = g_preparing;
    h->gpu_vendor = g_vendor;
    h->gpu_frame_us = g_frame_us;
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
    h->gpu_draw_counted = g_draw_counted;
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
    h->gpu_begin_over = g_begin_over;
    h->gpu_forget = g_forget;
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
    cuda_fill_host(h);
}

void gpu_stats(Buf *b) {
    g_stats(b);
    buf_puts(b, "graphics backend: " GPU_NAME "\n");
    cuda_stats(b);
}

void gpu_shutdown(void) { cuda_shutdown(); g_shutdown(); }
void gpu_restart(void) { cuda_restart(); g_restart(); }

int gpu_resume_devices(DeviceState *d, int load) {
    if (load && cuda_resume_devices(d, 1)) return -1;
    int live = g_resume_devices(d, load);
    if (load || live < 0) return live;
    return live + cuda_resume_devices(d, 0);
}
