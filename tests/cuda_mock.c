/* A test-only libcuda.so.1. Exercise the real loader, worker, launch
 * arguments, host-side algorithms and queue lifetime without a GPU. */
#include <assert.h>
#include <math.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void *arena;
static size_t bytes;
static _Atomic int hold, fault;
typedef struct CUctx_st { int id; } *Context;
typedef struct CUstream_st { int id; } *Stream;
typedef struct CUfunc_st { const char *name; } *Kernel;
typedef struct CUmod_st { _Atomic int live; struct CUfunc_st fn; } *CudaModule;
static _Thread_local Context current;
static struct CUctx_st ctx;
static struct CUstream_st stream;
static struct CUmod_st module, custom[64];
static struct CUfunc_st kernels[] = { {"binary"}, {"scan"}, {"prefix"}, {"scatter"}, {"sort_pair"}, {"frustum"} };

void mock_hold(int value) { hold = value; }
void mock_fault(void) { fault = 1; }

int cuInit(unsigned flags) { assert(flags == 0); return getenv("CB_CUDA_TEST_ABSENT") ? 100 : 0; }
int cuDeviceGet(int *dev, int index) { assert(!index); *dev = 42; return 0; }
int cuCtxCreate_v2(Context *out, unsigned flags, int dev) {
    assert(!current && !flags && dev == 42);
    *out = current = &ctx;
    return 0;
}
int cuCtxPopCurrent_v2(Context *out) { assert(current); *out = current; current = NULL; return 0; }
int cuCtxPushCurrent_v2(Context p) { assert(!current && p == &ctx); current = p; return 0; }
int cuCtxDestroy_v2(Context p) {
    assert(p == &ctx);
    current = NULL;
    for (unsigned i = 0; i < 64; i++) custom[i].live = 0;
    free(arena);
    arena = NULL;
    return 0;
}
int cuStreamCreate(Stream *s, unsigned flags) { assert(current && flags == 1); *s = &stream; return 0; }
int cuStreamSynchronize(Stream s) {
    assert(current && s == &stream);
    while (hold) sched_yield();
    return fault ? 700 : 0;
}
int cuModuleLoadData(CudaModule *m, const void *ptx) {
    assert(current);
    if (strstr(ptx, ".entry cs_main")) {
        if (getenv("CB_CUDA_TEST_JIT_ERROR")) return 218;
        for (unsigned i = 0; i < 64; i++) {
            if (atomic_exchange(&custom[i].live, 1)) continue;
            *m = &custom[i];
            (*m)->fn.name = "cs_main";
            return 0;
        }
        return 2;
    }
    assert(strstr(ptx, ".entry frustum("));
    *m = &module;
    return 0;
}
int cuModuleUnload(CudaModule m) {
    assert(current && m != &module && m->live);
    m->fn.name = NULL;
    m->live = 0;
    return 0;
}
int cuModuleGetFunction(Kernel *f, CudaModule m, const char *name) {
    assert(current);
    if (m != &module) {
        assert(m->live && !strcmp(name, "cs_main"));
        *f = &m->fn;
        return 0;
    }
    for (size_t i = 0; i < sizeof kernels / sizeof *kernels; i++) {
        if (strcmp(name, kernels[i].name)) continue;
        *f = &kernels[i];
        return 0;
    }
    return 500;
}
int cuMemAlloc_v2(uint64_t *p, size_t n) {
    assert(current && !arena);
    arena = malloc(n);
    bytes = n;
    *p = (uintptr_t)arena;
    return arena ? 0 : 2;
}
int cuMemAllocHost_v2(void **p, size_t n) { assert(current); *p = malloc(n); return *p ? 0 : 2; }
int cuMemFreeHost(void *p) { assert(current); free(p); return 0; }
static uint32_t *ptr(uint64_t p, size_t n, Stream s) {
    assert(current && s == &stream && !(p & 3) && n <= bytes && p - (uintptr_t)arena <= bytes - n);
    return (uint32_t *)(uintptr_t)p;
}
int cuMemsetD32Async(uint64_t p, unsigned x, size_t n, Stream s) {
    uint32_t *d = ptr(p, n * 4, s);
    for (size_t i = 0; i < n; i++) d[i] = x;
    return 0;
}
int cuMemcpyHtoDAsync_v2(uint64_t p, const void *a, size_t n, Stream s) { memcpy(ptr(p, n, s), a, n); return 0; }
int cuMemcpyDtoHAsync_v2(void *d, uint64_t p, size_t n, Stream s) { memcpy(d, ptr(p, n, s), n); return 0; }
int cuMemcpyDtoDAsync_v2(uint64_t d, uint64_t a, size_t n, Stream s) {
    memcpy(ptr(d, n, s), ptr(a, n, s), n);
    return 0;
}

int cuLaunchKernel(Kernel f, unsigned x, unsigned y, unsigned z, unsigned tx, unsigned ty, unsigned tz,
                   unsigned shared, Stream s, void **args, void **extra) {
    const char *name = f->name;
    /* The two-output formula in cuda.sh. The real translator must have
     * accepted the WGSL before this driver sees the generated module. */
    if (!strcmp(name, "cs_main")) {
        unsigned n = *(unsigned *)args[8];
        assert(x == (n + 255) / 256 && y == 1 && z == 1 && tx == 256 && ty == 1 && tz == 1 && !shared && !extra);
        float *input = (float *)ptr(*(uint64_t *)args[0], 4 * n, s);
        float *a = (float *)ptr(*(uint64_t *)args[1], 4 * n, s);
        float *b = (float *)ptr(*(uint64_t *)args[2], 4 * n, s);
        for (int i = 3; i < 8; i++) assert(!*(uint64_t *)args[i]);
        for (unsigned i = 0; i < n; i++) {
            a[i] = input[i] * input[i] + 3.0f;
            b[i] = input[i] - 2.0f;
        }
        return 0;
    }
    uint64_t dp = *(uint64_t *)args[0], ap = *(uint64_t *)args[1], bp = *(uint64_t *)args[2];
    unsigned n = *(unsigned *)args[3], k = *(unsigned *)args[4], j = *(unsigned *)args[5];
    assert(x == (n + 255) / 256 && y == 1 && z == 1 && tx == 256 && ty == 1 && tz == 1 && !shared && !extra);
    uint32_t *d = ptr(dp, 4 * n, s);
    if (!strcmp(name, "scan")) {
        uint32_t *a = ptr(ap, 4 * n, s), *b = ptr(bp, 4 * x, s);
        for (unsigned block = 0; block < x; block++) {
            uint32_t sum = 0;
            for (unsigned i = block * 256; i < n && i < (block + 1) * 256; i++) {
                uint32_t value = a[i];
                d[i] = sum;
                sum += k ? !!value : value;
            }
            b[block] = sum;
        }
    } else if (!strcmp(name, "prefix")) {
        uint32_t *a = ptr(ap, 4 * x, s);
        for (unsigned i = 0; i < n; i++) d[i] += a[i / 256];
    } else if (!strcmp(name, "scatter")) {
        uint32_t *a = ptr(ap, 4 * n, s), *b = ptr(bp, 4 * n, s), *flags = ptr(bp + j, 4 * n, s);
        d = ptr(dp, 4 * (n + 1), s);
        for (unsigned i = 0; i < n; i++) if (flags[i]) d[b[i] + 1] = a[i];
        d[0] = b[n - 1] + !!flags[n - 1];
    } else if (!strcmp(name, "sort_pair")) {
        for (unsigned i = 0; i < n; i++) {
            unsigned l = i ^ j;
            assert(l < n);
            if (i < l && ((d[i] > d[l]) != !!(i & k))) {
                uint32_t t = d[i]; d[i] = d[l]; d[l] = t;
            }
        }
    } else if (!strcmp(name, "binary")) {
        uint32_t *a = ptr(ap, 4 * n, s), *b = ptr(bp, 4 * n, s);
        for (unsigned i = 0; i < n; i++) {
            if (k == 1) d[i] = a[i] + b[i];
            else if (k == 2) d[i] = a[i] * b[i];
            else {
                float l, r, v;
                memcpy(&l, a + i, 4); memcpy(&r, b + i, 4);
                v = k == 3 ? l + r : l * r;
                memcpy(d + i, &v, 4);
            }
        }
    } else {
        assert(!strcmp(name, "frustum"));
        float *a = (float *)ptr(ap, 16 * n, s), *b = (float *)ptr(bp, 96, s);
        for (unsigned i = 0; i < n; i++, a += 4) {
            d[i] = 1;
            for (int l = 0; l < 24; l += 4) {
                float dist = b[l + 3];
                for (int m = 0; m < 3; m++) dist = fmaf(a[m], b[l + m], dist);
                if (!(dist >= -a[3])) d[i] = 0;
            }
        }
    }
    return 0;
}
