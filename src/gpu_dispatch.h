/* Graphics handles belong to one driver throughout the holder's lifetime.
 * The holder calls gpu_configure before either the window or a program can
 * initialize a device. Calls from generated code point straight at the
 * selected implementation through CbHost, with no per-draw dispatch here. */
#include "gpu_cuda.h"
#ifdef CB_NATIVE_GPU
#include "gpu_native.h"
#ifdef __APPLE__
#define NATIVE_API "metal"
#define NATIVE_CODE 2
#else
#define NATIVE_API "vulkan"
#define NATIVE_CODE 3
#endif
static int direct_gpu;
#define DEVICE(fn) (direct_gpu ? ngpu_##fn : compat_gpu_##fn)
#else
#define DEVICE(fn) compat_gpu_##fn
#endif

int gpu_configure(void) {
    const char *s = getenv("CBANG_GPU");
    int automatic = !s || !s[0] || !strcmp(s, "auto");
#ifdef CB_NATIVE_GPU
    direct_gpu = automatic || !strcmp(s, "native") || !strcmp(s, NATIVE_API);
    if (direct_gpu) return 0;
#endif
    if (automatic) return 0;
#ifdef CB_GPU
    if (!strcmp(s, "webgpu") || !strcmp(s, "wgpu")) return 0;
#endif
    fprintf(stderr, "cbang: GPU backend '%s' is unavailable in this build. Options: auto"
#ifdef CB_GPU
                    ", webgpu"
#endif
#ifdef CB_NATIVE_GPU
                    ", native, " NATIVE_API
#endif
                    "\n", s);
    return -1;
}

static int32_t graphics_backend(CbCtx *c) {
    (void)c;
#ifdef CB_NATIVE_GPU
    if (direct_gpu) return NATIVE_CODE;
#endif
#ifdef CB_GPU
    return 1;
#else
    return 0;
#endif
}
static int32_t graphics_vendor(CbCtx *c) {
    (void)c;
#ifdef CB_NATIVE_GPU
    if (direct_gpu) return ngpu_vendor();
#endif
    return 0;
}

static int32_t graphics_frame_us(CbCtx *c) {
    (void)c;
#ifdef CB_NATIVE_GPU
    if (direct_gpu) return ngpu_frame_us();
#endif
    return 0;
}

void gpu_fill_host(CbHost *h) {
    h->gpu_frame_us = graphics_frame_us;
    DEVICE(fill_host)(h);
    h->gpu_backend = graphics_backend;
    h->gpu_vendor = graphics_vendor;
    cuda_fill_host(h);
}

void gpu_set_default_size(int w, int h) { DEVICE(set_default_size)(w, h); }
void gpu_tick_end(int patient) { DEVICE(tick_end)(patient); }
void gpu_warm(const char *old, const char *next, const void *src, size_t bytes) { DEVICE(warm)(old, next, src, bytes); }
const uint8_t *gpu_capture(int *w, int *h, int timeout) { return DEVICE(capture)(w, h, timeout); }
int gpu_window_attach(int kind, void *a, void *b) { return DEVICE(window_attach)(kind, a, b); }
int gpu_window_shown(void) { return DEVICE(window_shown)(); }
uint64_t gpu_frame_count(void) { return DEVICE(frame_count)(); }
void gpu_window_size(int w, int h) { DEVICE(window_size)(w, h); }
int gpu_window_present(const uint32_t *fb, int w, int h, int canvas) { return DEVICE(window_present)(fb, w, h, canvas); }
void gpu_picture_size(int canvas, int fw, int fh, int *w, int *h) { DEVICE(picture_size)(canvas, fw, fh, w, h); }
void gpu_stats(Buf *b) {
    DEVICE(stats)(b);
    const char *name = "none";
    switch (graphics_backend(NULL)) {
        case 1: name = "webgpu"; break;
        case 2: name = "metal"; break;
        case 3: name = "vulkan"; break;
    }
    buf_printf(b, "graphics backend: %s\n", name);
    cuda_stats(b);
}
void gpu_shutdown(void) { cuda_shutdown(); DEVICE(shutdown)(); }
void gpu_restart(void) { cuda_restart(); DEVICE(restart)(); }
int gpu_resume_devices(DeviceState *d, int load) {
    if (load && cuda_resume_devices(d, 1)) return -1;
    int live = DEVICE(resume_devices)(d, load);
    if (load || live < 0) return live;
    return live + cuda_resume_devices(d, 0);
}
#undef DEVICE
