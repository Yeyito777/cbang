/* CUDA is an independent compute device. Only the fixed kernels and the
 * bounded WGSL subset validated by Naga can run. Programs cannot supply
 * PTX, native addresses or launch geometry.
 * After setup and compilation, a single worker owns all stream operations.
 * Game calls enqueue copies of arguments and collect results without waiting. */
#include "gpu_cuda.h"
#include <limits.h>

enum { ADD_I32 = 1, MUL_I32, ADD_F32, MUL_F32, SCAN_U32, SORT_U32, COMPACT_U32, FRUSTUM_F32 };
enum { ZERO = 0, UPLOAD = -1, DOWNLOAD = -2, DISPATCH = -3, UNLOAD = -4 };
enum { MiB = 1024 * 1024, MAX_BUFFER = 16 * MiB, ARENA = 128 * MiB, MAX_LIVE = 256 };

typedef struct {
    int handle, offset, bytes, pending;
    void *snapshot;
} Buffer;

/* Sorted by offset. Handles never wrap or overlap graphics object IDs. */
static Buffer buffers[MAX_LIVE];
static int live, used, issued, state, nprograms;
static uint64_t runs;
static char message[256];

static int fail(int error, const char *why) {
    snprintf(message, sizeof message, "%s", why);
    return error;
}

static Buffer *lookup(int handle) {
    for (int i = 0; i < live; i++)
        if (buffers[i].handle == handle) return &buffers[i];
    return NULL;
}

typedef uint64_t DevicePtr;
typedef struct CUctx_st *Context;
typedef struct CUstream_st *Stream;
typedef struct CUmod_st *CudaModule;
typedef struct CUfunc_st *Kernel;

#if defined(__linux__) && defined(CB_NATIVE_GPU)
#include "gpu_shader.h"
_Static_assert(MAX_BUFFER / 4 <= CB_PTX_MAX_COUNT, "dispatch count exceeds CUDA shader limit");
enum { MAX_PROGRAMS = 64 };
typedef struct {
    int handle;
    unsigned width, mask, writable;
    CudaModule module;
    Kernel fn;
} CudaProgram;
static CudaProgram programs[MAX_PROGRAMS];
static int unloading;
#endif

typedef struct {
    int op, dst, src, aux, count; /* byte offsets, element count */
    int handle, bytes;          /* for host transfers */
    void *data;                 /* owned by this command until collected */
#if defined(__linux__) && defined(CB_NATIVE_GPU)
    Kernel fn;
    CudaModule module;
    DevicePtr pointers[8];
#endif
} Command;

#ifdef __linux__
#include <dlfcn.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <errno.h>

/* Driver ABI, independent of the CUDA toolkit. */
#define DRIVER(X) \
    X(Init, unsigned) \
    X(DeviceGet, int *, int) \
    X(CtxCreate_v2, Context *, unsigned, int) \
    X(CtxDestroy_v2, Context) \
    X(CtxPopCurrent_v2, Context *) \
    X(CtxPushCurrent_v2, Context) \
    X(StreamCreate, Stream *, unsigned) \
    X(StreamSynchronize, Stream) \
    X(ModuleLoadData, CudaModule *, const void *) \
    X(ModuleUnload, CudaModule) \
    X(ModuleGetFunction, Kernel *, CudaModule, const char *) \
    X(MemAlloc_v2, DevicePtr *, size_t) \
    X(MemAllocHost_v2, void **, size_t) \
    X(MemFreeHost, void *) \
    X(MemsetD32Async, DevicePtr, unsigned, size_t, Stream) \
    X(MemcpyHtoDAsync_v2, DevicePtr, const void *, size_t, Stream) \
    X(MemcpyDtoHAsync_v2, void *, DevicePtr, size_t, Stream) \
    X(MemcpyDtoDAsync_v2, DevicePtr, DevicePtr, size_t, Stream) \
    X(LaunchKernel, Kernel, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, Stream, void **, void **)

static struct {
#define DECLARE(name, ...) int (*name)(__VA_ARGS__);
    DRIVER(DECLARE)
#undef DECLARE
} cu;

/* Each entry takes the same six arguments. x is the global word index
 * converted to a byte displacement. The scan's partial final block must
 * participate in every barrier, so it predicates loads and stores instead
 * of returning early. */
#define ENTRY(name) \
    ".visible .entry " #name "(.param .u64 D, .param .u64 A, .param .u64 B," \
    " .param .u32 N, .param .u32 K, .param .u32 J) {\n" \
    ".reg .pred p<5>; .reg .b32 i,n,t,k,j,r<12>; .reg .b64 d,a,b,x,y,z;\n" \
    "ld.param.u64 d,[D]; ld.param.u64 a,[A]; ld.param.u64 b,[B];\n" \
    "ld.param.u32 n,[N]; ld.param.u32 k,[K]; ld.param.u32 j,[J];\n" \
    "mov.u32 t,%tid.x; mov.u32 i,%ctaid.x; mad.lo.u32 i,i,256,t;\n" \
    "mul.wide.u32 x,i,4; setp.lt.u32 p0,i,n;\n"
#define END "ret; }\n"
static const char ptx[] =
    ".version 6.0\n.target sm_52\n.address_size 64\n"
    ENTRY(binary)
    "@!p0 ret; add.u64 d,d,x; add.u64 a,a,x; add.u64 b,b,x;\n"
    "ld.global.u32 r0,[a]; ld.global.u32 r1,[b];\n"
    "setp.eq.u32 p1,k,1; @p1 add.u32 r2,r0,r1;\n"
    "setp.eq.u32 p1,k,2; @p1 mul.lo.u32 r2,r0,r1;\n"
    "setp.eq.u32 p1,k,3; @p1 add.rn.f32 r2,r0,r1;\n"
    "setp.eq.u32 p1,k,4; @p1 mul.rn.f32 r2,r0,r1;\n"
    "st.global.u32 [d],r2;\n"
    END

    /* A block's exclusive scan and total. k selects nonzero -> 1 for flags. */
    ENTRY(scan)
    ".shared .align 4 .b32 tmp[256];\n"
    "add.u64 a,a,x; add.u64 d,d,x; mov.u32 r0,0; @p0 ld.global.u32 r0,[a];\n"
    "setp.ne.u32 p1,k,0; setp.ne.u32 p2,r0,0; @p1 selp.u32 r0,1,0,p2;\n"
    "mul.wide.u32 y,t,4; mov.u64 z,tmp; add.u64 z,z,y;\n"
    "mov.u32 r1,r0; mov.u32 r2,1;\n"
    "next: st.shared.u32 [z],r1; bar.sync 0;\n"
    "setp.ge.u32 p1,t,r2; mul.wide.u32 y,r2,4; sub.u64 y,z,y;\n"
    "@p1 ld.shared.u32 r3,[y]; @p1 add.u32 r1,r1,r3; bar.sync 0;\n"
    "shl.b32 r2,r2,1; setp.lt.u32 p1,r2,256; @p1 bra next;\n"
    "sub.u32 r4,r1,r0; @p0 st.global.u32 [d],r4;\n"
    "setp.eq.u32 p1,t,255; mov.u32 r5,%ctaid.x; mul.wide.u32 y,r5,4;\n"
    "add.u64 b,b,y; @p1 st.global.u32 [b],r1;\n"
    END

    ENTRY(prefix)
    "@!p0 ret; add.u64 d,d,x; mov.u32 r0,%ctaid.x; mul.wide.u32 y,r0,4;\n"
    "add.u64 a,a,y; ld.global.u32 r1,[a]; ld.global.u32 r2,[d];\n"
    "add.u32 r2,r1,r2; st.global.u32 [d],r2;\n"
    END

    /* B holds the prefix, J is the byte distance from B to the flags. */
    ENTRY(scatter)
    "@!p0 ret; add.u64 a,a,x; add.u64 b,b,x; cvt.u64.u32 y,j; add.u64 y,b,y;\n"
    "ld.global.u32 r0,[b]; ld.global.u32 r1,[y]; setp.ne.u32 p1,r1,0;\n"
    "@p1 ld.global.u32 r2,[a]; @p1 add.u32 r0,r0,1;\n"
    "mul.wide.u32 y,r0,4; add.u64 y,d,y; @p1 st.global.u32 [y],r2;\n"
    "add.u32 i,i,1; setp.eq.u32 p2,i,n; @p2 st.global.u32 [d],r0;\n"
    END

    /* One stage of a bitonic network. Exactly one thread owns each pair. */
    ENTRY(sort_pair)
    "@!p0 ret; xor.b32 r0,i,j; setp.le.u32 p1,r0,i; @p1 ret;\n"
    "mul.wide.u32 y,r0,4; add.u64 y,d,y; add.u64 d,d,x;\n"
    "ld.global.u32 r1,[d]; ld.global.u32 r2,[y];\n"
    "min.u32 r3,r1,r2; max.u32 r4,r1,r2; and.b32 r5,i,k; setp.eq.u32 p2,r5,0;\n"
    "selp.u32 r6,r3,r4,p2; selp.u32 r7,r4,r3,p2;\n"
    "st.global.u32 [d],r6; st.global.u32 [y],r7;\n"
    END

    /* Inward unit normals, sphere visible iff dot(normal, center) + w
     * is at least -radius for all six planes. */
    ENTRY(frustum)
    "@!p0 ret; add.u64 d,d,x; mul.wide.u32 y,i,16; add.u64 a,a,y;\n"
    "ld.global.f32 r0,[a]; ld.global.f32 r1,[a+4]; ld.global.f32 r2,[a+8]; ld.global.f32 r3,[a+12];\n"
    "neg.f32 r3,r3; mov.u32 r4,6; mov.u32 r5,1;\n"
    "plane: ld.global.f32 r6,[b]; ld.global.f32 r7,[b+4]; ld.global.f32 r8,[b+8]; ld.global.f32 r9,[b+12];\n"
    "fma.rn.f32 r9,r0,r6,r9; fma.rn.f32 r9,r1,r7,r9; fma.rn.f32 r9,r2,r8,r9;\n"
    "setp.ge.f32 p1,r9,r3; @!p1 mov.u32 r5,0; add.u64 b,b,16;\n"
    "sub.u32 r4,r4,1; setp.ne.u32 p2,r4,0; @p2 bra plane;\n"
    "st.global.u32 [d],r5;\n"
    END;
#undef ENTRY
#undef END

static void *driver, *staging;
static Context context;
static Stream stream;
static DevicePtr scratch, arena;
static Kernel binary, scan, prefix, scatter, sort_pair, frustum;

static int launch(Kernel f, DevicePtr d, DevicePtr a, DevicePtr b, unsigned n, unsigned k, unsigned j) {
    void *args[] = { &d, &a, &b, &n, &k, &j };
    return cu.LaunchKernel(f, (n + 255) / 256, 1, 1, 256, 1, 1, 0, stream, args, NULL);
}

#define CHECK(call) do { int err = (call); if (err) return err; } while (0)

/* At most 2^22 elements. Recursing on the block totals takes at most
 * 16384 + 64 + 1 extra words. The second pass is safe in place because
 * each block reads all its input before writing any output. */
static int exclusive(DevicePtr dst, DevicePtr src, unsigned n, DevicePtr totals, int flags) {
    CHECK(launch(scan, dst, src, totals, n, flags, 0));
    unsigned blocks = (n + 255) / 256;
    if (blocks == 1) return 0;
    CHECK(exclusive(totals, totals, blocks, totals + blocks * 4, 0));
    return launch(prefix, dst, totals, 0, n, 0, 0);
}

static int execute(const Command *job) {
    DevicePtr d = arena + job->dst, a = arena + job->src, b = arena + job->aux;
    unsigned n = job->count;
    switch (job->op) {
#ifdef CB_NATIVE_GPU
    case UNLOAD: return cu.ModuleUnload(job->module);
    case DISPATCH: {
        DevicePtr ptr[8];
        void *args[9];
        memcpy(ptr, job->pointers, sizeof ptr);
        for (int i = 0; i < 8; i++) args[i] = &ptr[i];
        args[8] = &n;
        return cu.LaunchKernel(job->fn, (n + 255) / 256, 1, 1, 256, 1, 1, 0, stream, args, NULL);
    }
#endif
    case ZERO: return cu.MemsetD32Async(d, 0, n, stream);
    case UPLOAD:
        memcpy(staging, job->data, job->bytes);
        return cu.MemcpyHtoDAsync_v2(d, staging, job->bytes, stream);
    case DOWNLOAD:
        return cu.MemcpyDtoHAsync_v2(staging, a, job->bytes, stream);
    case SCAN_U32: return exclusive(d, a, n, scratch, 0);
    case COMPACT_U32:
        CHECK(exclusive(scratch, b, n, scratch + MAX_BUFFER, 1));
        return launch(scatter, d, a, scratch, n, 0, (unsigned)(b - scratch));
    case SORT_U32: {
        unsigned size = 1;
        while (size < n) size *= 2;
        CHECK(cu.MemcpyDtoDAsync_v2(scratch, a, 4 * n, stream));
        if (size > n) CHECK(cu.MemsetD32Async(scratch + 4 * n, UINT32_MAX, size - n, stream));
        for (unsigned k = 2; k <= size; k *= 2)
            for (unsigned j = k / 2; j; j /= 2)
                CHECK(launch(sort_pair, scratch, 0, 0, size, k, j));
        return cu.MemcpyDtoDAsync_v2(d, scratch, 4 * n, stream);
    }
    case FRUSTUM_F32: return launch(frustum, d, a, b, n, 0, 0);
    default: return launch(binary, d, a, b, n, job->op, 0);
    }
}
#undef CHECK

/* Single producer (game) and consumer (CUDA). Only the game sees buffer
 * records or frees command data. Freeing and reusing an arena range while
 * jobs are in flight is safe: the new zero-fill follows the last old job.
 * No game code waits on a lock, an event or the worker. */
enum { QUEUE = 256, MAX_STAGED = 64 * MiB };
static Command queue[QUEUE];
static unsigned head, tail;
static int staged;
static _Atomic unsigned done;
static _Atomic int stop, fault;
static sem_t ready;
static pthread_t thread;
static int running;

static void *work(void *arg) {
    (void)arg;
    int e = cu.CtxPushCurrent_v2(context);
    if (e) { atomic_store(&fault, e); return NULL; }
    unsigned i = 0;
    for (;;) {
        while (sem_wait(&ready)) {
            if (errno == EINTR) continue;
            atomic_store(&fault, -1);
            return NULL;
        }
        if (atomic_load(&stop)) break;
        Command *job = &queue[i % QUEUE];
        e = execute(job);
        /* Finish all DMA before reusing the pinned staging area, also on
         * partial submission failure. Never publish a failed download. */
        int sync = cu.StreamSynchronize(stream);
        if (e || sync) { atomic_store(&fault, e ? e : sync); break; }
        if (job->op == DOWNLOAD) memcpy(job->data, staging, job->bytes);
        atomic_store(&done, ++i);
    }
    Context popped;
    cu.CtxPopCurrent_v2(&popped);
    return NULL;
}

static void collect(void) {
    if (!running) return;
    unsigned end = atomic_load(&done);
    while (head != end) {
        Command *job = &queue[head++ % QUEUE];
        staged -= job->bytes;
#ifdef CB_NATIVE_GPU
        if (job->op == UNLOAD) unloading--;
#endif
        Buffer *r = job->op == DOWNLOAD ? lookup(job->handle) : NULL;
        if (r) {
            free(r->snapshot);
            r->snapshot = job->data;
            r->pending = 0;
        } else free(job->data);
    }
    int e = atomic_load(&fault);
    if (e) {
        state = -2;
        snprintf(message, sizeof message, "CUDA stream failed (driver error %d)", e);
    }
}

static int submit(Command job, const void *upload) {
    if ((job.op != UNLOAD && tail - head + nprograms >= QUEUE) || job.bytes > MAX_STAGED - staged)
        return fail(CB_E_BUSY, "CUDA queue is full");
    if (job.bytes) {
        job.data = malloc(job.bytes);
        if (!job.data) return fail(CB_E_NOMEM, "cannot allocate a CUDA transfer");
        if (upload) memcpy(job.data, upload, job.bytes);
    }
    queue[tail++ % QUEUE] = job;
    staged += job.bytes;
    sem_post(&ready);
    return 0;
}

static void release(void) {
    if (running) {
        atomic_store(&stop, 1);
        sem_post(&ready);
        pthread_join(thread, NULL);
        sem_destroy(&ready);
        running = 0;
        while (head != tail) free(queue[head++ % QUEUE].data);
        staged = head = tail = done = fault = stop = 0;
    }
    /* Context destruction releases the stream, module and device arena.
     * The caller may have its own context current. */
    if (context) {
        if (staging && !cu.CtxPushCurrent_v2(context)) {
            Context popped;
            cu.MemFreeHost(staging);
            cu.CtxPopCurrent_v2(&popped);
        }
        cu.CtxDestroy_v2(context);
    }
    staging = NULL;
    context = NULL;
    if (driver) dlclose(driver);
    driver = NULL;
}

static int start(void) {
    driver = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!driver) return fail(0, "NVIDIA CUDA driver not installed");
#define LOAD(name, ...) \
    cu.name = dlsym(driver, "cu" #name); \
    if (!cu.name) return fail(0, "CUDA driver lacks cu" #name);
    DRIVER(LOAD)
#undef LOAD
    int device, error;
    CudaModule module;
    Context popped;
#define TRY(name, ...) do { \
    error = cu.name(__VA_ARGS__); \
    if (error) { snprintf(message, sizeof message, "CUDA cu%s failed (driver error %d)", #name, error); return 0; } \
} while (0)
    TRY(Init, 0);
    TRY(DeviceGet, &device, 0);
    TRY(CtxCreate_v2, &context, 0, device);
    TRY(StreamCreate, &stream, 1); /* CU_STREAM_NON_BLOCKING */
    TRY(ModuleLoadData, &module, ptx);
#define GET(f) TRY(ModuleGetFunction, &f, module, #f)
    GET(binary);
    GET(scan);
    GET(prefix);
    GET(scatter);
    GET(sort_pair);
    GET(frustum);
#undef GET
    /* One checked allocation. The private scratch and block totals precede
     * the arena, so a flags displacement from scratch always fits u32. */
    TRY(MemAlloc_v2, &scratch, MAX_BUFFER + MiB + ARENA);
    arena = scratch + MAX_BUFFER + MiB;
    TRY(MemAllocHost_v2, &staging, MAX_BUFFER);
    TRY(CtxPopCurrent_v2, &popped);
#undef TRY
    if (sem_init(&ready, 0, 0)) return fail(0, "cannot initialize the CUDA queue");
    if (pthread_create(&thread, NULL, work, NULL)) {
        sem_destroy(&ready);
        return fail(0, "cannot start the CUDA worker");
    }
    running = 1;
    return 1;
}

#else
static unsigned head, tail;
static void collect(void) {}
static void release(void) {}
static int start(void) { return fail(0, "CUDA requires Linux and an NVIDIA driver"); }
static int submit(Command job, const void *data) { (void)job; (void)data; return CB_E_NOGPU; }
#endif

int cuda_available(void) {
    if (!state) {
        state = start() ? 1 : -1;
        if (state < 0) release();
    }
    collect();
    return state == 1;
}

#define NEED_CUDA() do { if (!cuda_available()) return state == -2 ? CB_E_GPU : CB_E_NOGPU; } while (0)

static int32_t c_ok(CbCtx *c) { (void)c; return cuda_available(); }

static int32_t c_busy(CbCtx *c) {
    (void)c;
    collect();
    return state == 1 && head != tail;
}

static int32_t c_message(CbCtx *c, CbSlice dst) {
    collect();
    size_t n = strlen(message);
    if (n > dst.n) n = dst.n;
    c->budget -= dst.n / 64 + 1;
    if (n) memcpy(dst.p, message, n);
    if (n < dst.n) memset((char *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}

static int c_buffer(CbCtx *c, int32_t bytes, int32_t *out) {
    NEED_CUDA();
    if (bytes < 4 || bytes > MAX_BUFFER || (bytes & 3))
        return fail(CB_E_BOUNDS, "CUDA buffers need a multiple of 4 bytes from 4 to 16 MiB");
    if (live == MAX_LIVE || issued >= INT_MAX - 2) return fail(CB_E_TOOMANY, "no CUDA handles left");
    c->budget -= bytes / 256 + 100;
    int at = 0, offset = 0;
    while (at < live && buffers[at].offset - offset < bytes) {
        offset = buffers[at].offset + buffers[at].bytes;
        at++;
    }
    if (bytes > ARENA - offset) return fail(CB_E_NOMEM, "no free range in the 128 MiB CUDA arena");
    int e = submit((Command){ .op = ZERO, .dst = offset, .count = bytes / 4 }, NULL);
    if (e) return e;
    memmove(buffers + at + 1, buffers + at, (live - at) * sizeof(Buffer));
    *out = -2 - ++issued;
    buffers[at] = (Buffer){ .handle = *out, .offset = offset, .bytes = bytes };
    live++;
    used += bytes;
    return 0;
}

#if defined(__linux__) && defined(CB_NATIVE_GPU)
static CudaProgram *find_program(int handle) {
    for (int i = 0; i < nprograms; i++)
        if (programs[i].handle == handle) return &programs[i];
    return NULL;
}

/* Reserve one queue slot per live program. Even a full queue can then
 * retire all programs on restart without waiting or invalidating a queued
 * launch. Destruction runs on the stream worker after earlier commands. */
static void retire(CudaProgram *p) {
    if (state == 1) {
        submit((Command){ .op = UNLOAD, .module = p->module }, NULL);
        unloading++;
    }
    *p = programs[--nprograms];
}

static int c_kernel(CbCtx *c, CbSlice wgsl, int32_t *out) {
    NEED_CUDA();
    if (!wgsl.n || wgsl.n > 65536) return fail(CB_E_BOUNDS, "CUDA WGSL must be 1 to 65536 bytes");
    if (nprograms == MAX_PROGRAMS || issued >= INT_MAX - 2) return fail(CB_E_TOOMANY, "no CUDA kernel handles left");
    if (nprograms + unloading == MAX_PROGRAMS || tail - head + nprograms >= QUEUE)
        return fail(CB_E_BUSY, "CUDA queue is full");
    int64_t cost = 10000 + 4 * wgsl.n;
    if (c->budget < cost) return fail(CB_E_BUDGET, "CUDA kernel creation exceeds the tick budget");
    c->budget -= cost;
    CbShader s = {0};
    if (!cb_shader_ptx(wgsl.p, wgsl.n, &s, message, sizeof message)) return CB_E_GPU;
    CudaProgram p = {0};
    int valid = s.data && s.bytes && s.nbindings && s.nbindings <= 8 &&
                s.workgroup[0] == 256 && s.workgroup[1] == 1 && s.workgroup[2] == 1;
    for (unsigned i = 0; valid && i < s.nbindings; i++) {
        CbShaderBinding b = s.bindings[i];
        if (b.binding >= 8 || (p.mask & (1u << b.binding)) ||
            (b.kind != CB_STORAGE && b.kind != CB_STORAGE_RW)) { valid = 0; break; }
        p.mask |= 1u << b.binding;
        if (b.kind == CB_STORAGE_RW) p.writable |= 1u << b.binding;
        if (p.width <= b.binding) p.width = b.binding + 1;
    }
    if (!valid || !p.writable) {
        cb_shader_free(&s);
        return fail(CB_E_GPU, "invalid CUDA kernel layout");
    }
    /* The driver only sees Naga's generated, NUL-terminated PTX. Use a
     * temporary context binding for creation; launches remain worker-only. */
    int e = cu.CtxPushCurrent_v2(context);
    if (!e) {
        e = cu.ModuleLoadData(&p.module, s.data);
        if (!e) {
            e = cu.ModuleGetFunction(&p.fn, p.module, "cs_main");
            if (e) cu.ModuleUnload(p.module);
        }
        Context popped;
        if (cu.CtxPopCurrent_v2(&popped)) {
            state = -2;
            e = -1;
        }
    }
    cb_shader_free(&s);
    if (e) {
        snprintf(message, sizeof message, "CUDA kernel creation failed (driver error %d)", e);
        return e == 2 ? CB_E_NOMEM : CB_E_GPU;
    }
    p.handle = *out = -2 - ++issued;
    programs[nprograms++] = p;
    return 0;
}

static int c_dispatch(CbCtx *c, int32_t kernel, CbSlice bindings, int32_t count) {
    NEED_CUDA();
    CudaProgram *p = find_program(kernel);
    if (!p) return fail(CB_E_BADHANDLE, "not a live CUDA kernel");
    if (count < 1 || count > MAX_BUFFER / 4 || bindings.n != p->width)
        return fail(CB_E_BOUNDS, "wrong CUDA binding or element count");
    Command job = { .op = DISPATCH, .fn = p->fn, .count = count };
    const int32_t *h = bindings.p;
    for (unsigned i = 0; i < p->width; i++) {
        if (!(p->mask & (1u << i))) {
            if (h[i]) return fail(CB_E_BOUNDS, "unused CUDA bindings must be zero");
            continue;
        }
        Buffer *r = lookup(h[i]);
        if (!r) return fail(CB_E_BADHANDLE, "not a live CUDA buffer");
        if (r->bytes / 4 < count) return fail(CB_E_BOUNDS, "CUDA binding smaller than dispatch count");
        for (unsigned j = 0; j < i; j++)
            if (h[i] == h[j] && (p->writable & ((1u << i) | (1u << j))))
                return fail(CB_E_BOUNDS, "writable CUDA bindings must not alias");
        job.pointers[i] = arena + r->offset;
    }
    int64_t cost = 100 + count / 8;
    if (c->budget < cost) return fail(CB_E_BUDGET, "CUDA dispatch exceeds the tick budget");
    c->budget -= cost;
    int e = submit(job, NULL);
    if (!e) runs++;
    return e;
}
#else
static int c_kernel(CbCtx *c, CbSlice wgsl, int32_t *out) {
    (void)c; (void)wgsl; (void)out;
    return fail(CB_E_NOGPU, "CUDA WGSL requires native GPU support on Linux");
}
static int c_dispatch(CbCtx *c, int32_t kernel, CbSlice bindings, int32_t count) {
    (void)c; (void)kernel; (void)bindings; (void)count;
    return fail(CB_E_NOGPU, "CUDA WGSL requires native GPU support on Linux");
}
#endif

static int c_free(CbCtx *c, int32_t handle) {
    NEED_CUDA();
#if defined(__linux__) && defined(CB_NATIVE_GPU)
    CudaProgram *p = find_program(handle);
    if (p) {
        c->budget -= 10;
        retire(p);
        return 0;
    }
#endif
    Buffer *r = lookup(handle);
    if (!r) return fail(CB_E_BADHANDLE, "not a live CUDA buffer");
    c->budget -= 10;
    used -= r->bytes;
    free(r->snapshot);
    live--;
    memmove(r, r + 1, (buffers + live - r) * sizeof(Buffer));
    return 0;
}

static int c_write(CbCtx *c, int32_t handle, int32_t offset, CbSlice data) {
    NEED_CUDA();
    Buffer *r = lookup(handle);
    if (!r) return fail(CB_E_BADHANDLE, "not a live CUDA buffer");
    if (offset < 0 || (offset & 3) || offset > r->bytes || data.n > (unsigned)(r->bytes - offset) / 4)
        return fail(CB_E_BOUNDS, "CUDA write needs an aligned byte range inside the buffer");
    c->budget -= data.n / 16 + 10;
    if (!data.n) return 0;
    return submit((Command){ .op = UPLOAD, .dst = r->offset + offset, .bytes = data.n * 4 }, data.p);
}

static int c_run(CbCtx *c, int32_t op, int32_t dst, int32_t src, int32_t aux, int32_t count) {
    NEED_CUDA();
    if (op < ADD_I32 || op > FRUSTUM_F32 || count < 1 || count > MAX_BUFFER / 4)
        return fail(CB_E_BOUNDS, "unknown CUDA operation or invalid element count");
    int unary = op == SCAN_U32 || op == SORT_U32;
    if (unary && aux) return fail(CB_E_BOUNDS, "scan and sort require aux = 0");
    Buffer *d = lookup(dst), *a = lookup(src), *b = lookup(aux);
    if (!d || !a || (!unary && !b)) return fail(CB_E_BADHANDLE, "not a live CUDA buffer");
    if (d == a || d == b) return fail(CB_E_BOUNDS, "CUDA destination must differ from inputs");
    int input = count * (op == FRUSTUM_F32 ? 16 : 4);
    int other = op == FRUSTUM_F32 ? 6 * 16 : count * 4;
    int output = (count + (op == COMPACT_U32)) * 4;
    if (a->bytes < input || (b && b->bytes < other) || d->bytes < output)
        return fail(CB_E_BOUNDS, "CUDA operation does not fit in the supplied buffers");
    c->budget -= 100 + count / (op == SORT_U32 ? 2 : 16);
    int e = submit((Command){ .op = op, .dst = d->offset, .src = a->offset, .aux = b ? b->offset : 0, .count = count }, NULL);
    if (!e) runs++;
    return e;
}

static int c_request(CbCtx *c, int32_t handle) {
    NEED_CUDA();
    Buffer *r = lookup(handle);
    if (!r) return fail(CB_E_BADHANDLE, "not a live CUDA buffer");
    if (r->pending) return fail(CB_E_BUSY, "CUDA readback already pending");
    c->budget -= r->bytes / 64 + 100;
    int e = submit((Command){ .op = DOWNLOAD, .src = r->offset, .bytes = r->bytes, .handle = handle }, NULL);
    if (!e) r->pending = 1;
    return e;
}

static int32_t c_read(CbCtx *c, int32_t handle, int32_t offset, CbSlice dst) {
    collect();
    Buffer *r = lookup(handle);
    if (!r || !r->snapshot || offset < 0 || (offset & 3) || offset >= r->bytes) return 0;
    unsigned n = (r->bytes - offset) / 4;
    if (n > dst.n) n = dst.n;
    c->budget -= n / 16 + 1;
    if (n) memcpy(dst.p, (char *)r->snapshot + offset, n * 4);
    return (int32_t)n;
}

void cuda_fill_host(CbHost *h) {
    h->cuda_ok = c_ok;
    h->cuda_busy = c_busy;
    h->cuda_message = c_message;
    h->cuda_buffer = c_buffer;
    h->cuda_kernel = c_kernel;
    h->cuda_dispatch = c_dispatch;
    h->cuda_free = c_free;
    h->cuda_write_ints = c_write;
    h->cuda_write_floats = c_write;
    h->cuda_run = c_run;
    h->cuda_read_request = c_request;
    h->cuda_read_ints = c_read;
    h->cuda_read_floats = c_read;
}

void cuda_stats(Buf *b) {
    collect();
    if (state < 0) buf_printf(b, "CUDA: %s\n", message);
    if (state == 1)
        buf_printf(b, "CUDA: %llu compute steps, %d buffers, %d kernels, %d KB, %u queued\n",
                   (unsigned long long)runs, live, nprograms, used / 1024, tail - head);
}

int cuda_resume_devices(DeviceState *d, int load) {
    /* The existing checkpoint reserves a whole word for the AA boolean.
     * Carry the handle high water mark in its unused bits. */
    if (!load) {
        d->aa = (d->aa & 1u) | ((uint32_t)issued << 1);
        return live + nprograms;
    }
    if (d->aa >> 1 > INT_MAX - 2u) return -1;
    issued = (int)(d->aa >> 1);
    d->aa &= 1;
    return 0;
}

void cuda_restart(void) {
#if defined(__linux__) && defined(CB_NATIVE_GPU)
    while (nprograms) retire(&programs[nprograms - 1]);
#endif
    for (int i = 0; i < live; i++) free(buffers[i].snapshot);
    live = used = 0;
}

void cuda_shutdown(void) {
    cuda_restart();
    release();
#if defined(__linux__) && defined(CB_NATIVE_GPU)
    unloading = 0;
#endif
    state = 0;
    message[0] = 0;
}
