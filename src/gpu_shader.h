#ifndef CB_GPU_SHADER_H
#define CB_GPU_SHADER_H
#include <stdint.h>
#include <stddef.h>
#define CB_GPU_TOTAL_BYTES (INT64_C(3072) * 1024 * 1024)

/* Charge the texels in each level. Each side halves independently down to
 * one. Antialiasing adds a four-sample target at full size only. A depth
 * target has no separate single-sample texture to resolve into. */
static inline int64_t cb_gpu_texture_bytes(int w, int h, int bytes, int layers, int flags, int depth, int *mips) {
    int64_t base = (int64_t)w * h, texels = base;
    *mips = 1;
    if ((flags & 4) && !depth) {
        while (w > 1 || h > 1) {
            if (w > 1) w /= 2;
            if (h > 1) h /= 2;
            texels += (int64_t)w * h;
            (*mips)++;
        }
    }
    if (flags & 8) texels = 4 * base + (depth ? 0 : texels);
    return texels * bytes * layers;
}

/* Shared checked shader translation. Identifiers refer to group 0. */
enum { CB_GPU_BINDINGS = 64 }; /* one bit per binding in the drivers */
enum { CB_SPV = 1, CB_MSL = 2 };
/* CB_STRIP_VERTEX (MSL): vs_main for one indexed draw of many short strips.
 * An index is CB_STRIP_PLACES * instance + place, the vertex that much after
 * the u32 at CB_MSL_VERTICES. The shader's inputs are all instance
 * attributes, packed in order, read from CB_MSL_INSTANCES as words the caller
 * has checked. Fails if no input differs by instance. */
enum { CB_VERTEX = 1, CB_FRAGMENT = 2, CB_COMPUTE = 4, CB_POINT_VERTEX = 8, CB_STRIP_VERTEX = 16 };
enum { CB_STRIP_PLACES = 16 };
enum { CB_UNIFORM = 1, CB_STORAGE, CB_STORAGE_RW, CB_TEXTURE, CB_SAMPLER, CB_COMPARISON };
enum { CB_TEX_2D = 1, CB_TEX_ARRAY, CB_TEX_3D, CB_TEX_CUBE };
enum { CB_MSL_SIZES = 28, CB_MSL_VERTICES = 29, CB_MSL_INSTANCES = 30 };
typedef struct {
    uint32_t binding, kind, min_bytes; /* byte size for buffers, zero otherwise */
    uint32_t dimension, depth; /* textures only, depth=1 for texture_depth */
    uint32_t slot; /* MSL index for the stage, SPIR-V binding */
    int32_t size_index; /* index in MSL sizes table, -1 if absent */
} CbShaderBinding;
typedef struct {
    void *data;       /* owned by translator, SPV words or zero-terminated MSL */
    size_t bytes;     /* bytes, excluding trailing zero for MSL */
    char entry[128];  /* actual translated entry point */
    uint32_t workgroup[3];
    uint32_t nshared, shared[16]; /* bytes of each var<workgroup> used, for Metal, whose kernels take them as arguments */
    uint32_t nbindings, nsizes;
    CbShaderBinding bindings[CB_GPU_BINDINGS]; /* statically used by this entry only */
    uint32_t inputs[16];  /* vertex attr code by location (0 absent, 1..4 f32, 11 u32, 12 i32) */
    uint32_t outputs;     /* mask of fragment color output locations */
    uint32_t writes_depth;
} CbShader;
int cb_shader_validate(const void *wgsl, size_t bytes, char *err, size_t cap);
int cb_shader_translate(const void *wgsl, size_t bytes, int target, int stage, CbShader *out, char *err, size_t cap);
/* Checked CUDA subset. Same ownership and status as cb_shader_translate.
 * PTX entry cs_main takes eight u64 device addresses (zero for unused slots)
 * followed by u32 N. Each used buffer must contain >= N words. Launch
 * ceil(N/256) blocks of 256 threads in X, Y = Z = 1. */
#define CB_PTX_MAX_COUNT 16777216u
int cb_shader_ptx(const void *wgsl, size_t bytes, CbShader *out, char *err, size_t cap);
void cb_shader_free(CbShader *out);
/* validate and translate return 1 on success, 0 on error. */
#endif
