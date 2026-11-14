/* rt.h: the ABI between the cbang holder and compiled C! code.
 * Included by the holder and by every generated C file. */
#ifndef CBANG_RT_H
#define CBANG_RT_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#define CB_ABI 5

/* Built-in Error codes. User errors are >= CB_E_USER (stable hash of the name). */
enum {
    CB_E_OK = 0,
    CB_E_BOUNDS = 1,
    CB_E_DIVZERO = 2,
    CB_E_STALE = 3,
    CB_E_NOMEM = 4,
    CB_E_DEPTH = 5,
    CB_E_BUDGET = 6,
    CB_E_NOTFOUND = 7,
    CB_E_TOOBIG = 8,
    CB_E_BADNAME = 9,
    CB_E_IO = 10,
    CB_E_NOGPU = 11,
    CB_E_GPU = 12,
    CB_E_BADHANDLE = 13,
    CB_E_BUSY = 14,
    CB_E_TOOMANY = 15,
    CB_E_USER = 16
};

/* A checked reference to a pooled object. {0,0} is null. */
typedef struct { uint32_t idx, gen; } CbHandle;

/* A view of n elements of an array, passed to a function. It exists only for
 * the duration of a call and is never stored in memory. */
typedef struct { void *p; uint32_t n; } CbSlice;

/* One pool per struct type. Slots live in fixed chunks that never move
 * (1 << shift slots each). gens[i] is odd while slot i is alive; a handle is
 * valid iff its gen matches. */
typedef struct CbPool {
    uint32_t slot_size;
    uint32_t shift;
    uint32_t cap;       /* slots backed by chunks */
    uint32_t hi;        /* slots ever handed out */
    uint32_t live;
    uint32_t *gens;
    uint8_t **chunks;
    uint32_t *free_list;
    uint32_t nfree, free_cap;
} CbPool;

typedef struct CbCtx CbCtx;

/* Everything compiled code may ask of the fixed layer. Every call validates
 * its arguments; none can crash. */
typedef struct CbHost {
    int (*alloc)(CbCtx *, int pool, CbHandle *out);
    int (*free_)(CbCtx *, int pool, CbHandle h);
    void (*print)(CbCtx *, const char *fmt, ...);
    const char *(*errname)(CbCtx *, int32_t code);
    /* floor: pixel buffer, input, time */
    int32_t (*width)(CbCtx *);
    int32_t (*height)(CbCtx *);
    void (*clear)(CbCtx *, int32_t color);
    void (*pixel)(CbCtx *, int32_t x, int32_t y, int32_t color);
    void (*rect)(CbCtx *, int32_t x, int32_t y, int32_t w, int32_t h, int32_t color);
    int32_t (*key)(CbCtx *, int32_t code);
    int32_t (*mouse_x)(CbCtx *);
    int32_t (*mouse_y)(CbCtx *);
    int32_t (*mouse_down)(CbCtx *);
    int32_t (*time_ms)(CbCtx *);
    int32_t (*rand)(CbCtx *);
    /* the fallible ones return an Error code and write their result through the last argument */
    int (*blit)(CbCtx *, CbSlice pixels, int32_t w, int32_t h, int32_t x, int32_t y);
    int (*file_read)(CbCtx *, CbSlice name, CbSlice dst, int32_t *out);
    int (*file_write)(CbCtx *, CbSlice name, CbSlice src, int32_t n);
    int (*file_size)(CbCtx *, CbSlice name, int32_t *out);
    int (*asset_read)(CbCtx *, CbSlice name, CbSlice dst, int32_t *out);
    int (*asset_size)(CbCtx *, CbSlice name, int32_t *out);
    int32_t (*asset_version)(CbCtx *, CbSlice name);
    int32_t (*assets_version)(CbCtx *);
    int32_t (*audio_rate)(CbCtx *);
    int32_t (*audio_queued)(CbCtx *);
    int32_t (*audio_push)(CbCtx *, CbSlice samples);
    /* GPU: objects are integer handles, checked on every use */
    int32_t (*gpu_ok)(CbCtx *);
    int32_t (*gpu_width)(CbCtx *);
    int32_t (*gpu_height)(CbCtx *);
    int32_t (*gpu_message)(CbCtx *, CbSlice dst);
    int (*gpu_resize)(CbCtx *, int32_t w, int32_t h);
    int (*gpu_shader)(CbCtx *, CbSlice wgsl, int32_t *out);
    int (*gpu_buffer)(CbCtx *, int32_t bytes, int32_t kind, int32_t *out);
    int (*gpu_write_floats)(CbCtx *, int32_t buffer, int32_t offset, CbSlice data);
    int (*gpu_write_ints)(CbCtx *, int32_t buffer, int32_t offset, CbSlice data);
    int (*gpu_texture)(CbCtx *, int32_t w, int32_t h, int32_t filter, int32_t *out);
    int (*gpu_texture_write)(CbCtx *, int32_t texture, CbSlice pixels);
    int (*gpu_pipeline)(CbCtx *, int32_t shader, CbSlice attrs, int32_t flags, int32_t *out);
    int (*gpu_bind)(CbCtx *, int32_t pipeline, CbSlice resources, int32_t *out);
    int (*gpu_begin)(CbCtx *, int32_t target, int32_t color);
    int (*gpu_resume)(CbCtx *, int32_t target);
    int (*gpu_draw)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t first, int32_t count);
    int (*gpu_draw_indexed)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t indices, int32_t first, int32_t count);
    int (*gpu_end)(CbCtx *);
    int (*gpu_free)(CbCtx *, int32_t handle);
    /* the whole keyboard and mouse; `pos` variants name a key by where it sits on a US keyboard */
    int32_t (*key_pressed)(CbCtx *, int32_t code);
    int32_t (*key_released)(CbCtx *, int32_t code);
    int32_t (*key_typed)(CbCtx *, int32_t code);
    int32_t (*key_pos)(CbCtx *, int32_t code);
    int32_t (*key_pos_pressed)(CbCtx *, int32_t code);
    int32_t (*key_pos_released)(CbCtx *, int32_t code);
    int32_t (*text_input)(CbCtx *, CbSlice dst);
    int32_t (*mouse_button)(CbCtx *, int32_t button);
    int32_t (*mouse_pressed)(CbCtx *, int32_t button);
    int32_t (*mouse_released)(CbCtx *, int32_t button);
    float (*mouse_u)(CbCtx *);
    float (*mouse_v)(CbCtx *);
    int32_t (*mouse_inside)(CbCtx *);
    float (*mouse_dx)(CbCtx *);
    float (*mouse_dy)(CbCtx *);
    float (*wheel_x)(CbCtx *);
    float (*wheel_y)(CbCtx *);
    void (*mouse_capture)(CbCtx *, int32_t on);
    void (*mouse_show)(CbCtx *, int32_t on);
    int32_t (*window_focused)(CbCtx *);
    /* runs body over [begin, end) in chunks, on every core; the compiler has
     * already proved the chunks cannot interfere */
    int (*par_run)(CbCtx *, int64_t begin, int64_t end, int64_t grain, int (*body)(CbCtx *, void *env, int64_t begin, int64_t end), void *env);
} CbHost;

struct CbCtx {
    int64_t budget;         /* spent on loop iterations and recursive calls */
    void *state;            /* the program's globals, laid out as struct S_state */
    CbPool *pools;
    const CbHost *host;
    uint32_t *depth;        /* one counter per recursive function */
    int32_t err_code;       /* where the last Error was raised */
    int32_t err_line;
    const char *err_fn;
    int32_t in_parallel;    /* set in the private context each parallel job runs with */
};

/* Schema tables: the layout of every type, readable by the holder. */
enum { CB_K_INT = 1, CB_K_FLOAT, CB_K_BOOL, CB_K_ERR, CB_K_ENUM, CB_K_STRUCT, CB_K_HANDLE, CB_K_BYTE };

typedef struct CbField {
    const char *name;
    uint8_t kind;
    int16_t ref;            /* type index (struct, handle) or enum index */
    uint32_t offset;
    uint32_t count;         /* 0 = not an array */
    uint32_t elem_size;
    uint8_t has_default;
    union { int32_t i; float f; } def;
} CbField;

typedef struct CbEnum {
    const char *name;
    int n;
    const char *const *members;
} CbEnum;

typedef struct CbType {
    const char *name;
    uint32_t size;
    int nfields;
    const CbField *fields;
} CbType;

typedef struct CbMigrate {
    const char *type;
    int (*fn)(CbCtx *, const void *old_, void *new_);
} CbMigrate;

typedef struct CbOldSize { const char *type; uint32_t size; } CbOldSize;
typedef struct CbErrName { int32_t code; const char *name; } CbErrName;

typedef struct CbModule {
    int abi;
    const char *code_hash;          /* this binary */
    const char *source_hash;        /* the source it was built from */
    const char *schema_hash;
    const char *from_schema_hash;   /* schema this build can migrate from, or "" */
    int ntypes;                     /* pool index == type index */
    const CbType *types;
    int state_type;
    int nenums;
    const CbEnum *enums;
    int ndepth;
    int nerrors;
    const CbErrName *errors;
    int (*init)(CbCtx *);
    int (*tick)(CbCtx *);
    int nmigrate;
    const CbMigrate *migrate;
    int nold;
    const CbOldSize *old_sizes;
} CbModule;

/* ---- helpers used by generated code; all have defined behaviour ---- */

static inline void cb_raise(CbCtx *c, int32_t code, const char *fn, int32_t line) {
    c->err_code = code; c->err_fn = fn; c->err_line = line;
}

static inline void *cb_deref(CbCtx *c, int pool, CbHandle h) {
    CbPool *p = &c->pools[pool];
    if (h.idx >= p->hi || !(h.gen & 1u) || p->gens[h.idx] != h.gen) return 0;
    return p->chunks[h.idx >> p->shift] + (size_t)(h.idx & ((1u << p->shift) - 1u)) * p->slot_size;
}

static inline int32_t cb_alive(CbCtx *c, int pool, CbHandle h) {
    return cb_deref(c, pool, h) != 0;
}

static inline int32_t cb_add(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }
static inline int32_t cb_sub(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)b); }
static inline int32_t cb_mul(int32_t a, int32_t b) { return (int32_t)((uint32_t)a * (uint32_t)b); }
static inline int32_t cb_neg(int32_t a) { return (int32_t)(0u - (uint32_t)a); }
/* callers have already checked b != 0 */
static inline int32_t cb_div(int32_t a, int32_t b) { return b == -1 ? cb_neg(a) : a / b; }
static inline int32_t cb_mod(int32_t a, int32_t b) { return b == -1 ? 0 : a % b; }
static inline int32_t cb_shl(int32_t a, int32_t b) { return (int32_t)((uint32_t)a << ((uint32_t)b & 31u)); }
static inline int32_t cb_shr(int32_t a, int32_t b) {
    uint32_t s = (uint32_t)b & 31u, u = (uint32_t)a >> s;
    if (a < 0 && s) u |= ~(0xFFFFFFFFu >> s);
    return (int32_t)u;
}
static inline int32_t cb_f2i(float f) {
    if (!(f == f)) return 0;
    if (f >= 2147483648.0f) return 2147483647;
    if (f <= -2147483648.0f) return (int32_t)(-2147483647 - 1);
    return (int32_t)f;
}
/* copies as many elements as fit; the views may overlap */
static inline int32_t cb_copy(CbCtx *c, CbSlice dst, CbSlice src, size_t elem) {
    uint32_t n = dst.n < src.n ? dst.n : src.n;
    c->budget -= (int64_t)(n * elem / 64) + 1;
    memmove(dst.p, src.p, (size_t)n * elem);
    return (int32_t)n;
}
/* length of the text in a byte view: up to the first zero byte */
static inline int cb_textlen(CbSlice s) {
    const uint8_t *p = (const uint8_t *)s.p;
    uint32_t n = 0;
    while (n < s.n && p[n]) n++;
    return (int)n;
}
static inline int32_t cb_heq(CbHandle a, CbHandle b) { return a.idx == b.idx && a.gen == b.gen; }
static inline int32_t cb_iabs(int32_t a) { return a < 0 ? cb_neg(a) : a; }

#endif
