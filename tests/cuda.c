/* Run this exact contract against the mock and, when installed, the driver. */
#include "gpu_cuda.h"
#include <assert.h>
#include <dlfcn.h>
#include <sched.h>
#include <time.h>

static CbHost h;
static CbCtx ctx = { .budget = INT64_MAX };
void buf_printf(Buf *b, const char *fmt, ...) { (void)b; (void)fmt; }

#define SLICE(x) (CbSlice){ (x), sizeof(x) / sizeof((x)[0]) }
static void complete(void) {
    time_t start = time(NULL);
    while (h.cuda_busy(&ctx)) {
        assert(time(NULL) - start < 15);
        sched_yield();
    }
    assert(h.cuda_ok(&ctx));
}

static int buffer(int n) {
    int handle;
    assert(!h.cuda_buffer(&ctx, n * 4, &handle));
    return handle;
}

static int order(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void operation_tests(void) {
    enum { N = 65539 };
    static uint32_t a[N], b[N], out[N + 1], expected[N + 1];
    int x = buffer(N), y = buffer(N), dst = buffer(N + 1);
    for (unsigned i = 0; i < N; i++) {
        a[i] = UINT32_MAX - (i * 7919u % 65537u);
        b[i] = i % 3 ? 0 : i + 2;
    }
    assert(!h.cuda_write_ints(&ctx, x, 0, SLICE(a)));
    assert(!h.cuda_write_ints(&ctx, y, 0, SLICE(b)));
    const int ops[] = { 1, 2, 5, 6, 7 };
    for (unsigned t = 0; t < sizeof ops / sizeof *ops; t++) {
        int op = ops[t], n = N;
        if (op == 1 || op == 2) {
            for (int i = 0; i < N; i++) expected[i] = op == 1 ? a[i] + b[i] : a[i] * b[i];
        } else if (op == 5) {
            uint32_t sum = 0;
            for (int i = 0; i < N; i++) { expected[i] = sum; sum += a[i]; }
        } else if (op == 6) {
            memcpy(expected, a, sizeof a);
            qsort(expected, N, 4, order);
        } else {
            n = 1;
            for (int i = 0; i < N; i++) if (b[i]) expected[n++] = a[i];
            expected[0] = n - 1;
        }
        assert(!h.cuda_run(&ctx, op, dst, x, op == 5 || op == 6 ? 0 : y, N));
        assert(!h.cuda_read_request(&ctx, dst));
        complete();
        assert(h.cuda_read_ints(&ctx, dst, 0, SLICE(out)) == N + 1);
        assert(!memcmp(out, expected, 4 * n));
    }
    float f[] = { 2, -3, 0.5f }, g[3];
    assert(!h.cuda_write_floats(&ctx, x, 0, SLICE(f)));
    for (int op = 3; op <= 4; op++) {
        assert(!h.cuda_run(&ctx, op, dst, x, x, 3));
        assert(!h.cuda_read_request(&ctx, dst));
        complete();
        assert(h.cuda_read_floats(&ctx, dst, 0, SLICE(g)) == 3);
        for (int i = 0; i < 3; i++) assert(g[i] == (op == 3 ? f[i] + f[i] : f[i] * f[i]));
    }
    /* Run culling on the physical device too, including a tangent. */
    float planes[24] = { 1,0,0,1, -1,0,0,1, 0,1,0,1, 0,-1,0,1, 0,0,1,1, 0,0,-1,1 };
    float spheres[12] = { 0,0,0,0, 1.25f,0,0,0.25f, 0,0,-2,0.5f };
    assert(!h.cuda_write_floats(&ctx, x, 0, SLICE(spheres)));
    assert(!h.cuda_write_floats(&ctx, y, 0, SLICE(planes)));
    assert(!h.cuda_run(&ctx, 8, dst, x, y, 3));
    assert(!h.cuda_read_request(&ctx, dst));
    complete();
    assert(h.cuda_read_ints(&ctx, dst, 0, SLICE(out)) == N + 1);
    assert(out[0] == 1 && out[1] == 1 && !out[2]);
    assert(h.cuda_buffer(&ctx, 5, &x) == CB_E_BOUNDS);
    assert(h.cuda_buffer(&ctx, INT32_MAX, &x) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 9, dst, x, y, 1) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 1, x, x, y, 1) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 1, dst, x, y, INT32_MAX) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 8, dst, x, y, N) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 8, dst, x, buffer(23), 1) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 7, buffer(N), x, y, N) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 5, dst, x, y, 1) == CB_E_BOUNDS);
    assert(h.cuda_run(&ctx, 1, dst, x, 1, 1) == CB_E_BADHANDLE);
    assert(h.cuda_write_ints(&ctx, x, 2, SLICE(a)) == CB_E_BOUNDS);
    assert(h.cuda_write_ints(&ctx, x, 4, SLICE(a)) == CB_E_BOUNDS);
    assert(h.cuda_write_ints(&ctx, x, 0, (CbSlice){ a, UINT32_MAX }) == CB_E_BOUNDS);
    assert(h.cuda_read_ints(&ctx, x, -4, SLICE(out)) == 0);
    DeviceState checkpoint = { .aa = 1 };
    assert(cuda_resume_devices(&checkpoint, 0) == 5);
    cuda_restart();
    assert(!cuda_resume_devices(&checkpoint, 1) && checkpoint.aa == 1);
    assert(buffer(1) != x);
    assert(h.cuda_free(&ctx, x) == CB_E_BADHANDLE);
    complete();
}

static void queue_tests(void *lib) {
    void (*hold)(int) = dlsym(lib, "mock_hold");
    void (*fault)(void) = dlsym(lib, "mock_fault");
    assert(hold && fault);
    hold(1);
    int a = buffer(2), b = buffer(2), data[] = { 15 }, result[2];
    assert(!h.cuda_write_ints(&ctx, a, 4, SLICE(data)));
    data[0] = 99;
    assert(!h.cuda_read_request(&ctx, a));
    assert(!h.cuda_read_request(&ctx, b));
    assert(h.cuda_read_request(&ctx, a) == CB_E_BUSY);
    assert(!h.cuda_read_ints(&ctx, a, 0, SLICE(result)));
    assert(!h.cuda_free(&ctx, b));
    int fresh = buffer(2);
    assert(fresh != b && h.cuda_busy(&ctx));
    int e = 0;
    for (int i = 0; i < 300 && !e; i++) e = h.cuda_run(&ctx, 1, fresh, a, a, 2);
    assert(e == CB_E_BUSY);
    hold(0);
    complete();
    assert(h.cuda_read_ints(&ctx, a, 0, SLICE(result)) == 2 && result[0] == 0 && result[1] == 15);
    assert(!h.cuda_read_ints(&ctx, fresh, 0, SLICE(result)));
    assert(!h.cuda_read_request(&ctx, fresh));
    complete();
    assert(h.cuda_read_ints(&ctx, fresh, 4, SLICE(result)) == 1 && result[0] == 30);
    fault();
    assert(!h.cuda_read_request(&ctx, fresh));
    time_t start = time(NULL);
    while (h.cuda_busy(&ctx)) { assert(time(NULL) - start < 5); sched_yield(); }
    assert(!h.cuda_ok(&ctx) && h.cuda_read_request(&ctx, fresh) == CB_E_GPU);
}

int main(int argc, char **argv) {
    cuda_fill_host(&h);
    int mock = argc > 1 && !strcmp(argv[1], "mock");
    void *lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    int (*init)(unsigned) = lib ? dlsym(lib, "cuInit") : NULL;
    int (*get)(int *, int) = lib ? dlsym(lib, "cuDeviceGet") : NULL;
    int device;
    int present = init && get && !init(0) && !get(&device, 0);
    if (!h.cuda_ok(&ctx)) {
        char why[256];
        assert(h.cuda_message(&ctx, SLICE(why)));
        printf("CUDA unavailable (%s)\n", why);
        assert(!present && !mock && !h.cuda_busy(&ctx));
        assert(h.cuda_buffer(&ctx, 4, &device) == CB_E_NOGPU);
    } else {
        assert(present);
        operation_tests();
        if (mock) queue_tests(lib);
        puts(mock ? "CUDA mock passed" : "CUDA hardware passed");
    }
    cuda_shutdown();
    if (lib) dlclose(lib);
}
