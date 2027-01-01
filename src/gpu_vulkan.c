/* Native Vulkan floor. One game queue. Frames submit at tick end or gpu_show.
 * Uploads and compute go into the primary command buffer. Draws go into a
 * secondary buffer so writes during a pass precede the entire pass, and a
 * pass abandoned by the program can simply be left out of the submission.
 * All shared images stay in GENERAL after initialization. */
#ifdef __linux__
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sched.h>
#endif
#include <unistd.h>
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#ifdef _WIN32
/* No private POSIX cache directory. Always check and translate the source. */
#include "stage_cache.h"
#define cb_stage_validate cb_shader_validate
#define cb_stage_translate cb_shader_translate
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#else
#include "stage_cache.h"
#if __has_include(<X11/Xlib.h>)
#define VK_USE_PLATFORM_XLIB_KHR
#endif
#define VK_USE_PLATFORM_WAYLAND_KHR
#endif
#include <vulkan/vulkan.h>
#ifdef _WIN32
#include "gpu_win32.h"
#endif
#include <stdatomic.h>
#include <math.h>
#include <pthread.h>
#ifdef __linux__
#include <dirent.h>
#endif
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
static const struct { VkFormat fmt; int bytes; int target; } formats[F_COUNT] = {
    { 0, 0, 0 },
    { VK_FORMAT_R8G8B8A8_UNORM, 4, 1 },
    { VK_FORMAT_R8_UNORM, 1, 1 },
    { VK_FORMAT_R16G16B16A16_SFLOAT, 8, 1 },
    { VK_FORMAT_R32G32B32A32_SFLOAT, 16, 1 },
    { VK_FORMAT_R32_SFLOAT, 4, 1 },
    { VK_FORMAT_D32_SFLOAT, 4, 0 },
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

static VkInstance inst;
static VkDevice dev;
static VkPipelineCache pipeline_cache;
static VkPhysicalDevice phys;
static VkPhysicalDeviceProperties props;
static VkPhysicalDeviceMemoryProperties memory;
static VkPhysicalDeviceFeatures features;
static VkQueue queue, present_queue;
static uint32_t family, present_family;
static int swapchain_ok, surface_ok;
static _Atomic int state, lost;
static int64_t total_bytes;
static int max_layers;
static pthread_mutex_t queue_mu = PTHREAD_MUTEX_INITIALIZER, canvas_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t presents, present_skips, present_errors;
static int picture_ready, carry, canvas_aa, made_aa;
static int canvas_w = 960, canvas_h = 720, default_w = 960, default_h = 720;
void gpu_set_default_size(int w, int h) {
    if (state || w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return;
    canvas_w = default_w = w;
    canvas_h = default_h = h;
}

static uint64_t frames_sent, frames_finished, frames_refused, draws, computes;
static int tick_drew;       /* a pass on the screen was handed over during this tick */
static VkCommandBuffer pass;
static int in_pass, pass_screen, pass_w, pass_h, pass_depth, pass_smooth;
static VkPipeline set_pipe;
static VkDescriptorSet set_bind;
static VkBuffer set_vb, set_nb, set_ib;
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

typedef struct { VkDeviceMemory handle; VkDeviceSize size; uint32_t heap; } Allocation;
typedef struct { VkBuffer buffer; Allocation mem; void *map; } Buffer;
typedef struct { VkImage image; Allocation mem; VkImageView view, target; } Image;
static Image canvas, front, canvas_depth, canvas_smooth;

/* Count actual allocations until retirement, including the canvas and the
 * presenter's and recorder's buffers. Host-visible memory can have its own
 * heap on a discrete GPU or share the game's heap on an integrated one. */
static _Atomic VkDeviceSize heap_used[VK_MAX_MEMORY_HEAPS];
static int has_budget;
static _Atomic uint32_t allocations;
static uint32_t samplers, sampler_kinds;
static int allocate(Allocation *mem, VkMemoryRequirements req, int host) {
    VkMemoryPropertyFlags need = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0;
    VkMemoryPropertyFlags prefer = host ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = memory.memoryTypes[i].propertyFlags;
        if ((req.memoryTypeBits & (1u << i)) && (f & need) == need && !(f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) {
            if (type == UINT32_MAX) type = i;
            if (f & prefer) { type = i; break; }
        }
    }
    if (type == UINT32_MAX) return 0;
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type };
    if (atomic_fetch_add(&allocations, 1) < props.limits.maxMemoryAllocationCount && !vkAllocateMemory(dev, &ai, NULL, &mem->handle)) {
        mem->heap = memory.memoryTypes[type].heapIndex;
        mem->size = req.size;
        heap_used[mem->heap] += req.size;
        return 1;
    }
    mem->handle = VK_NULL_HANDLE;
    allocations--;
    return 0;
}

static void free_allocation(Allocation mem) {
    if (!mem.handle) return;
    vkFreeMemory(dev, mem.handle, NULL);
    heap_used[mem.heap] -= mem.size;
    allocations--;
}

static int make_buffer(Buffer *b, VkDeviceSize size, VkBufferUsageFlags usage, int host) {
    VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    if (vkCreateBuffer(dev, &ci, NULL, &b->buffer)) { b->buffer = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, b->buffer, &req);
    if (!allocate(&b->mem, req, host) || vkBindBufferMemory(dev, b->buffer, b->mem.handle, 0)) return 0;
    if (host && vkMapMemory(dev, b->mem.handle, 0, VK_WHOLE_SIZE, 0, &b->map)) { b->map = NULL; return 0; }
    return 1;
}

static int alloc_image(Image *im, const VkImageCreateInfo *ci) {
    VkImageFormatProperties p;
    if (vkGetPhysicalDeviceImageFormatProperties(phys, ci->format, ci->imageType, ci->tiling, ci->usage, ci->flags, &p)
        || !(p.sampleCounts & ci->samples) || ci->mipLevels > p.maxMipLevels || ci->arrayLayers > p.maxArrayLayers
        || ci->extent.width > p.maxExtent.width || ci->extent.height > p.maxExtent.height || ci->extent.depth > p.maxExtent.depth) return 0;
    if (vkCreateImage(dev, ci, NULL, &im->image)) { im->image = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, im->image, &req);
    return allocate(&im->mem, req, 0) && !vkBindImageMemory(dev, im->image, im->mem.handle, 0);
}

static void free_image(Image *im) {
    if (!dev) return;
    if (im->target != im->view) vkDestroyImageView(dev, im->target, NULL);
    vkDestroyImageView(dev, im->view, NULL);
    vkDestroyImage(dev, im->image, NULL);
    free_allocation(im->mem);
    *im = (Image){0};
}

static void free_buffer(Buffer *b) {
    if (!dev) return;
    if (b->map) vkUnmapMemory(dev, b->mem.handle);
    vkDestroyBuffer(dev, b->buffer, NULL);
    free_allocation(b->mem);
    *b = (Buffer){0};
}

typedef struct {
    PipeDesc desc;
    VkShaderModule module[2];
    char entry[2][128];
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline variant[4];    /* +1 ignore depth, +2 four samples */
    unsigned count;
    CbShaderBinding bindings[CB_GPU_BINDINGS];
    VkDescriptorSetLayoutBinding slots[CB_GPU_BINDINGS];
} Pipeline;

typedef struct Res Res;
struct Res {
    uint32_t slot, refs;
    Res *next;
    int64_t bytes;
    char *text;
    char text_hash[33];
    Buffer buffer, staging;
    int usage, read_state, have_cpu;
    uint8_t *cpu;
    Res *next_read;
    Image texture, smooth;
    VkSampler sampler;
    int w, h, format, mips, samples, cube, layers, vol, dimension;
    Pipeline *pipe;
    int vstride, istride;
    VkDescriptorPool pool;
    VkDescriptorSet bind;
    int32_t bind_pipeline, made_of[CB_GPU_BINDINGS];
    Res *owner, *held[CB_GPU_BINDINGS];
    int nmade;
    uint64_t writable;          /* bit i marks a writable object in held[] */
    uint64_t last_pass;
    int last_write;
};
static struct { uint32_t gen; int kind; Res *obj; } res[MAX_RES];
static Res *retired;
static uint32_t res_top = 1;            /* slots below this have been used at some time */
static uint16_t free_ring[MAX_RES];     /* freed slots, reused oldest first so generations last */
static uint32_t free_head, free_count;

static Res *get(int32_t h, int kind) {
    uint32_t idx = (uint32_t)h & 0xFFFF, gen = (uint32_t)h >> 16;
    if (h <= 0 || idx == 0 || res[idx].kind != kind || res[idx].gen != gen) return NULL;
    return res[idx].obj;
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
    Res *r = calloc(1, sizeof *r);
    if (!r) {
        free_ring[(free_head + free_count++) % MAX_RES] = i;
        return fail(CB_E_NOMEM, "out of memory");
    }
    r->refs = 1;
    r->slot = i;
    res[i].kind = kind;
    res[i].gen = gen;
    *out = res[i].obj = r;
    *handle = (int32_t)((gen << 16) | i);
    return 0;
}

static void free_pipeline(Pipeline *p) {
    for (int i = 0; i < 4; i++) vkDestroyPipeline(dev, p->variant[i], NULL);
    for (int i = 0; i < 2; i++) vkDestroyShaderModule(dev, p->module[i], NULL);
    vkDestroyPipelineLayout(dev, p->layout, NULL);
    vkDestroyDescriptorSetLayout(dev, p->set_layout, NULL);
}

static void release(Res *r) {
    if (--r->refs) return;
    vkDestroyDescriptorPool(dev, r->pool, NULL);
    if (r->owner) release(r->owner);
    for (int i = 0; i < r->nmade; i++) release(r->held[i]);
    if (r->pipe) { free_pipeline(r->pipe); free(r->pipe); }
    if (r->sampler) samplers--;
    vkDestroySampler(dev, r->sampler, NULL);
    free_image(&r->texture);
    free_image(&r->smooth);
    free_buffer(&r->buffer);
    free_buffer(&r->staging);
    free(r->cpu);
    free(r->text);
    free(r);
}

/* Invalidate handles immediately. The queue and descriptor sets keep their
 * own references until they are finished with the underlying objects. */
static void retire(Res *r) {
    r->next = retired;
    retired = r;
}

static void drop(Res *r) {
    total_bytes -= r->bytes;
    res[r->slot].kind = R_FREE;
    res[r->slot].obj = NULL;
    free_ring[(free_head + free_count++) % MAX_RES] = r->slot;
    retire(r);
}

typedef struct Chunk Chunk;
struct Chunk {
    Buffer staging;
    VkDeviceSize used, size;
    unsigned rested;    /* how many batches it has not been used for */
    Chunk *next;
};

/* A batch's pool, command buffers, fence and first chunk are made once and used again after the GPU is done with
 * them: making them takes a driver longer than recording a small frame. */
#define CHUNK 262144
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer cmd, *passes;
    int npasses, passes_used;
    VkFence fence;
    Chunk *kept;
    Chunk *chunks;
    VkDeviceSize stage_bytes;
    unsigned joined_ticks;
    Res *retired, *reads;
    int frame, capture, timed_out;
} Batch;
#define MAX_BATCHES 8
/* Count all chunks in use, including the open command buffer. Spare
 * chunks are bounded separately (32 MiB plus one CHUNK per slot). */
#define UPLOAD_BUDGET (320 * 1024 * 1024)
static VkDeviceSize staged;
static Batch batches[MAX_BATCHES], *active;
static VkQueryPool timestamps;
static uint64_t timestamp_mask;
static int frame_us;

static int32_t g_frame_us(CbCtx *c) { (void)c; return frame_us; }
static uint32_t head, pending;
static Buffer readback;
static int readback_w, readback_h, capture_state;
static uint64_t capture_frame;

static void free_chunk(Chunk *k) {
    free_buffer(&k->staging);
    free(k);
}

/* Further chunks wait here for any batch: a program that writes the same textures each frame, as with a video, needs
 * as many each time, and mapping memory now and then keeps a driver busy for several milliseconds (NVIDIA's). */
#define SPARE_BYTES (32 * 1024 * 1024)
#define SPARE_RESTS 120
static Chunk *spares;
static VkDeviceSize spare_bytes;

static Chunk *take_spare(size_t n) {
    Chunk **best = NULL;
    for (Chunk **at = &spares; *at; at = &(*at)->next)
        if ((*at)->size >= n && ((*at)->size == CHUNK || (*at)->size / 2 <= n) && (!best || (*at)->size < (*best)->size)) best = at;
    if (!best) return NULL;
    Chunk *k = *best;
    *best = k->next;
    spare_bytes -= k->size;
    return k;
}

static void leave_spare(Chunk *k) {
    if (spare_bytes + k->size > SPARE_BYTES) { free_chunk(k); return; }
    k->used = k->rested = 0;
    k->next = spares;
    spares = k;
    spare_bytes += k->size;
}

/* once a batch; those that were not needed for `rests` of them go */
static void rest_spares(unsigned rests) {
    for (Chunk **at = &spares; *at; ) {
        Chunk *k = *at;
        if (++k->rested <= rests) { at = &k->next; continue; }
        *at = k->next;
        spare_bytes -= k->size;
        free_chunk(k);
    }
}

/* what a batch keeps for its next use */
static void free_batch(Batch *b) {
    if (b->pool) vkDestroyCommandPool(dev, b->pool, NULL);      /* and its command buffers with it */
    if (b->fence) vkDestroyFence(dev, b->fence, NULL);
    if (b->kept) free_chunk(b->kept);
    free(b->passes);
    *b = (Batch){0};
}

static void recycle(Batch *b) {
    /* Only read results behind an already signalled fence. Each slot owns
     * its two timestamps until the batch retires, including on wraparound. */
    if (b->frame && timestamps && !lost) {
        uint64_t t[2];
        if (vkGetQueryPoolResults(dev, timestamps, 2 * (b - batches), 2, sizeof t, t,
                                  sizeof *t, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            double us = (double)((t[1] - t[0]) & timestamp_mask) * props.limits.timestampPeriod / 1000.0;
            if (us > 0 && us < 60000000) frame_us = (int)(us + 0.5);
        }
    }
    while (b->reads) {
        Res *r = b->reads;
        b->reads = r->next_read;
        if (!lost) {
            memcpy(r->cpu, r->staging.map, r->bytes);
            r->have_cpu = 1;
        }
        r->read_state = 0;
    }
    while (b->retired) {
        Res *r = b->retired;
        b->retired = r->next;
        release(r);
    }
    staged -= b->stage_bytes;
    while (b->chunks) {
        Chunk *k = b->chunks;
        b->chunks = k->next;
        if (!b->kept && k->size == CHUNK) {
            k->used = 0;
            k->next = NULL;
            b->kept = k;
        } else leave_spare(k);
    }
    rest_spares(SPARE_RESTS);
    if (b->capture) capture_state = 2;
    if (b->frame) frames_finished++;
    *b = (Batch){ .pool = b->pool, .cmd = b->cmd, .passes = b->passes, .npasses = b->npasses, .fence = b->fence, .kept = b->kept };
}

static void pump(void) {
    while (pending && !lost) {
        Batch *b = &batches[head];
        VkResult result = vkGetFenceStatus(dev, b->fence);
        if (result == VK_NOT_READY) break;
        if (result) { lost = 1; break; }
        recycle(b);
        head = (head + 1) % MAX_BATCHES;
        pending--;
    }
}

/* Normally the queue stays below 16 MiB and needs no budget queries.
 * Beyond that, let uploads use up to half the room left by other resources
 * on the heap they actually use. The driver may also see other processes.
 * This limits joining ticks and starting batches, never an individual write. */
static uint32_t upload_heap;
static int uploads_full(void) {
    if (staged < 16 * 1024 * 1024) return 0;
    if (staged >= UPLOAD_BUDGET) return 1;
    VkDeviceSize size = memory.memoryHeaps[upload_heap].size;
    VkDeviceSize used = heap_used[upload_heap];
    if (has_budget) {
        static VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
        static double next;
        double now = ms_now();
        if (now >= next) {
            VkPhysicalDeviceMemoryProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, .pNext = &budget };
            vkGetPhysicalDeviceMemoryProperties2(phys, &info);
            next = now + 250;
        }
        VkDeviceSize limit = budget.heapBudget[upload_heap];
        if (limit && limit < size) size = limit;
        if (budget.heapUsage[upload_heap] > used) used = budget.heapUsage[upload_heap];
    }
    /* used already includes staged. Stop when the free space is no
     * larger than the queued uploads, leaving room for the next tick. */
    return used >= size || staged >= size - used;
}

static int full(void) {
    return pending == MAX_BATCHES || uploads_full();
}

/* How long to wait for work in flight before a write or a frame fails, in
 * ms. A driver reports a GPU that hangs long before a minute is over. In
 * software one frame can take minutes: it compiles its shaders when they
 * are first drawn. */
static double patience(void) { return props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 300000 : 60000; }

static int wait_oldest(double until) {
    if (lost || !pending) return 0;
    Batch *first = &batches[head];
    if (first->timed_out) return 0;   /* not another minute for every write */
    double left = until - ms_now();
    VkResult result = left > 0 ? vkWaitForFences(dev, 1, &first->fence, VK_TRUE, (uint64_t)(left * 1e6)) : VK_TIMEOUT;
    if (result == VK_TIMEOUT) { first->timed_out = 1; return 0; }
    if (result) { lost = 1; return 0; }
    pump();
    return !lost;
}

/* Even combined uploads can fill the queue on a very slow device. A
 * single tick may need more than the budget (e.g. a large texture).
 * Finish submitting that tick, then retire enough work to make room
 * before starting another batch. Never hold a presentation lock here. */
static void make_room(void) {
    pump();
    double until = ms_now() + patience();
    while (full() && wait_oldest(until)) { }
}

static int start_batch(void) {
    if (active) return !lost;
    if (full()) make_room();
    if (lost || full()) return 0;
    Batch *b = &batches[(head + pending) % MAX_BATCHES];
    VkCommandPoolCreateInfo pc = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = family };
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandBufferCount = 1 };
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (!b->pool) {
        if (vkCreateCommandPool(dev, &pc, NULL, &b->pool)) { b->pool = VK_NULL_HANDLE; return 0; }
        ai.commandPool = b->pool;
        if (vkCreateFence(dev, &fi, NULL, &b->fence)) { b->fence = VK_NULL_HANDLE; free_batch(b); return 0; }
        if (vkAllocateCommandBuffers(dev, &ai, &b->cmd)) { free_batch(b); return 0; }
    } else if (vkResetCommandPool(dev, b->pool, 0) || vkResetFences(dev, 1, &b->fence)) { free_batch(b); return 0; }
    if (vkBeginCommandBuffer(b->cmd, &bi)) { free_batch(b); return 0; }
    if (timestamps) {
        uint32_t i = 2 * (b - batches);
        vkCmdResetQueryPool(b->cmd, timestamps, i, 2);
        vkCmdWriteTimestamp(b->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, i);
    }
    active = b;
    return 1;
}

static int submit_batch(int frame) {
    if (!active && (!retired || !start_batch())) return 0;
    Batch *b = active;
    b->retired = retired;
    retired = NULL;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &b->cmd };
    if (frame && timestamps)
        vkCmdWriteTimestamp(b->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 2 * (b - batches) + 1);
    VkResult err = vkEndCommandBuffer(b->cmd);
    if (!err) {
        pthread_mutex_lock(&queue_mu);
        err = vkQueueSubmit(queue, 1, &si, b->fence);
        pthread_mutex_unlock(&queue_mu);
    }
    if (err) { lost = 1; fail(CB_E_GPU, "Vulkan queue submission failed"); return 0; }
    active = NULL;
    pending++;
    b->frame = frame;
    return 1;
}

/* a command buffer for a pass of the active batch */
static int batch_pass(VkCommandBuffer *out) {
    Batch *b = active;
    if (b->passes_used == b->npasses) {
        VkCommandBuffer *more = realloc(b->passes, (size_t)(b->npasses + 1) * sizeof *more);
        if (!more) return -1;
        b->passes = more;
        VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = b->pool,
            .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1 };
        if (vkAllocateCommandBuffers(dev, &ai, &b->passes[b->npasses])) return -1;
        b->npasses++;
    }
    *out = b->passes[b->passes_used++];
    return 0;
}

/* Match the order of floor operations, also across submissions. */
static void barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}

/* Only detached chunks are cached. Even the per-slot reserves can
 * otherwise strand the last few MiB behind an allocation failure. */
static int trim_uploads(void) {
    int freed = spares != NULL;
    rest_spares(0);
    for (int i = 0; i < MAX_BATCHES; i++) {
        if (!batches[i].kept) continue;
        free_chunk(batches[i].kept);
        batches[i].kept = NULL;
        freed = 1;
    }
    return freed;
}

static int stage(const void *src, size_t n, VkBuffer *buffer, VkDeviceSize *offset) {
    if (!start_batch()) {
        if (lost) return fail(CB_E_GPU, "Vulkan device lost during upload");
        if (full()) {
            char text[96];
            snprintf(text, sizeof text, "Vulkan upload queue full after waiting %.0f seconds for the GPU", patience() / 1000);
            return fail(CB_E_GPU, text);
        }
        return fail(CB_E_GPU, "could not begin a Vulkan upload command buffer");
    }
    Chunk *k = active->chunks;
    if (!k || k->size - k->used < n) {
        if (active->kept && n <= CHUNK) {
            k = active->kept;
            active->kept = NULL;
        } else if (!(k = take_spare(n))) {
            k = calloc(1, sizeof *k);
            if (!k) return fail(CB_E_GPU, "out of host memory for Vulkan upload metadata");
            /* A long run of uploads can otherwise exhaust Vulkan's limit
             * on simultaneous memory allocations before it runs out of bytes. */
            size_t minimum = active->stage_bytes >= 16 * 1024 * 1024 ? 4 * CHUNK : CHUNK;
            k->size = n < minimum ? minimum : (n + 15) & ~(size_t)15;
            double until = 0;
            while (!make_buffer(&k->staging, k->size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1)) {
                free_buffer(&k->staging);
                /* A heap can fill before its estimate says so. Give back
                 * cached memory, then retire older work and retry without
                 * submitting the open pass or reordering this write. */
                if (!until) until = ms_now() + patience();
                if (trim_uploads()) continue;
                if (n <= CHUNK && k->size > CHUNK) { k->size = CHUNK; continue; }
                if (!wait_oldest(until)) {
                    free(k);
                    return fail(CB_E_GPU, "could not allocate or map a Vulkan staging buffer");
                }
                trim_uploads();
            }
        }
        k->next = active->chunks;
        active->chunks = k;
        upload_heap = k->staging.mem.heap;
        active->stage_bytes += k->size;
        staged += k->size;
    }
    *buffer = k->staging.buffer;
    *offset = k->used;
    memcpy((char *)k->staging.map + k->used, src, n);
    k->used += (n + 15) & ~(size_t)15;
    return 0;
}

static int new_image(Image *im, int w, int h, int format, int samples, int levels, int dimension, int layers) {
    int depth = format == F_DEPTH, volume = dimension == CB_TEX_3D;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = dimension == CB_TEX_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
        .imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = formats[format].fmt, .extent = { w, h, volume ? layers : 1 },
        .mipLevels = levels, .arrayLayers = volume ? 1 : layers, .samples = samples, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (dimension == CB_TEX_2D) ci.usage |= depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (samples == 1) ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!start_batch()) return 0;
    /* On a resize the old targets can be gone from the game but still
     * held by earlier submissions. Only this thread owns the batches,
     * so keep the retry out of the presenter's and recorder's alloc_image. */
    double until = 0;
    while (!alloc_image(im, &ci)) {
        if (!im->image || im->mem.handle) return 0;  /* creation or binding failed */
        free_image(im);
        if (!until) until = ms_now() + patience();
        if (trim_uploads()) continue;
        /* A tick can itself replace several targets. Once older batches
         * are gone, send completed offscreen work to retire those it
         * dropped. Never split a pass or publish a partial frame. */
        if (!pending && retired && !in_pass && !tick_drew && !submit_batch(0)) return 0;
        if (!wait_oldest(until) || !start_batch()) return 0;
        trim_uploads();
    }
    static const VkImageViewType types[] = { 0, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE };
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->image, .viewType = types[dimension],
        .format = ci.format, .subresourceRange = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, ci.arrayLayers } };
    if (vkCreateImageView(dev, &vi, NULL, &im->view)) { im->view = VK_NULL_HANDLE; return 0; }
    VkImageSubresourceRange range = vi.subresourceRange;
    if (levels > 1 && dimension == CB_TEX_2D) {
        vi.subresourceRange.levelCount = 1;
        if (vkCreateImageView(dev, &vi, NULL, &im->target)) { im->target = VK_NULL_HANDLE; return 0; }
    } else im->target = im->view;
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .image = im->image, .subresourceRange = range };
    vkCmdPipelineBarrier(active->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    if (depth) vkCmdClearDepthStencilImage(active->cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, &(VkClearDepthStencilValue){0}, 1, &range);
    else vkCmdClearColorImage(active->cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, &(VkClearColorValue){0}, 1, &range);
    return 1;
}

/* Retire both old canvases behind a new queue fence. This also covers a
 * blit already handed over by the presenter before it let go of canvas_mu. */
static int make_canvas(int w, int h) {
    if (canvas.image && w == canvas_w && h == canvas_h && canvas_aa == made_aa && !!front.image == !!surface_ok) return 0;
    Res *a = calloc(1, sizeof *a), *b = calloc(1, sizeof *b);
    if (!a || !b) { free(a); free(b); return fail(CB_E_NOMEM, "out of memory"); }
    a->refs = b->refs = 1;
    int ok = new_image(&a->texture, w, h, F_RGBA8, 1, 1, CB_TEX_2D, 1)
             && (!surface_ok || new_image(&b->texture, w, h, F_RGBA8, 1, 1, CB_TEX_2D, 1))
             && (!canvas_aa || new_image(&a->smooth, w, h, F_RGBA8, 4, 1, CB_TEX_2D, 1));
    if (ok) {
        pthread_mutex_lock(&canvas_mu);
        Image tmp = canvas; canvas = a->texture; a->texture = tmp;
        tmp = front; front = b->texture; b->texture = tmp;
        tmp = canvas_smooth; canvas_smooth = a->smooth; a->smooth = tmp;
        b->smooth = canvas_depth;
        canvas_depth = (Image){0};
        canvas_w = w;
        canvas_h = h;
        picture_ready = carry = tick_drew = 0;
        made_aa = canvas_aa;
        pthread_mutex_unlock(&canvas_mu);
    }
    retire(a);
    retire(b);
    return ok ? 0 : fail(CB_E_GPU, "Vulkan could not allocate the canvas");
}

static int has_ext(const VkExtensionProperties *list, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(list[i].extensionName, name)) return 1;
    return 0;
}

#ifdef _WIN32
static int unavailable(const char *reason) {
    const char *help = " Vulkan 1.3 is required. Install the latest graphics driver from your PC or GPU manufacturer.";
#ifdef CB_APP
    if (cb_bundle()) help = "";     /* The launch dialog already gives driver instructions. */
#endif
    snprintf(gpu_msg, sizeof gpu_msg, "%s%s%s", reason, help, rejected);
    return 0;
}

/* An adapter is usable only after its first canvas has been allocated.
 * At this point no commands have been submitted and no caches are open. */
static void discard_adapter(void) {
    if (active) { free_batch(active); active = NULL; }
    while (retired) {
        Res *r = retired;
        retired = retired->next;
        release(r);
    }
    if (timestamps) vkDestroyQueryPool(dev, timestamps, NULL);
    timestamps = VK_NULL_HANDLE;
    vkDestroyDevice(dev, NULL);
    dev = VK_NULL_HANDLE;
}
#define REJECT(why) reject_adapter(&p, why)
#else
#define REJECT(why) 0
#endif

static int open_device(VkPhysicalDevice candidate, int rank) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(candidate, &p);
    int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 2;
#ifdef _WIN32
    if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) score = 3;
#endif
    if (score != rank) return 0;
    if (p.apiVersion < VK_API_VERSION_1_3) return REJECT("The reported Vulkan version is too old.");
    if (p.limits.maxImageDimension2D < MAX_CANVAS || p.limits.maxFramebufferWidth < MAX_CANVAS ||
        p.limits.maxFramebufferHeight < MAX_CANVAS) return REJECT("The canvas limit is below 8192 pixels.");
    VkPhysicalDeviceDynamicRenderingFeatures dynamic = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
    VkPhysicalDeviceFeatures2 f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &dynamic };
    vkGetPhysicalDeviceFeatures2(candidate, &f);
    if (!dynamic.dynamicRendering || !f.features.robustBufferAccess)
        return REJECT(!dynamic.dynamicRendering ? "Missing dynamic rendering." : "Missing robust buffer access.");
    VkQueueFamilyProperties qp[64];
    uint32_t n = 64;
    vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, qp);
    VkQueueFlags both = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    for (family = 0; family < n; family++) if ((qp[family].queueFlags & both) == both) break;
    if (family == n) return REJECT("No combined graphics and compute queue.");
    present_family = family;
#ifdef _WIN32
    /* Presentation support can be queried before there is a window. A
     * compute queue need not be able to present, even on a desktop GPU. */
    int second = swapchain_ok && qp[family].queueCount > 1 && vkGetPhysicalDeviceWin32PresentationSupportKHR(candidate, family);
    if (swapchain_ok && !second) {
        for (uint32_t i = 0; i < n; i++)
            if (i != family && vkGetPhysicalDeviceWin32PresentationSupportKHR(candidate, i)) { present_family = i; break; }
    }
#else
    if (qp[family].queueCount == 1) {
        for (uint32_t i = 0; i < n; i++) if (i != family && (qp[i].queueFlags & both)) { present_family = i; break; }
    }
    int second = family == present_family && qp[family].queueCount > 1;
#endif
    float priorities[] = { 1, 1 };
    int same = family == present_family;
    VkDeviceQueueCreateInfo q[] = {
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1 + second, .pQueuePriorities = priorities },
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = present_family, .queueCount = 1, .pQueuePriorities = priorities }
    };
    VkExtensionProperties ext[512];
    n = 512;
    VkResult err = vkEnumerateDeviceExtensionProperties(candidate, NULL, &n, ext);
    has_budget = !err && has_ext(ext, n, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    int sw = swapchain_ok && !err && has_ext(ext, n, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    const char *name = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dynamic,
        .pEnabledFeatures = &f.features, .queueCreateInfoCount = same ? 1 : 2, .pQueueCreateInfos = q,
        .enabledExtensionCount = sw, .ppEnabledExtensionNames = &name };
    err = vkCreateDevice(candidate, &di, NULL, &dev);
    if (err) { dev = VK_NULL_HANDLE; return REJECT(driver_error(err)); }
    if (qp[family].timestampValidBits) {
        timestamp_mask = UINT64_MAX >> (64 - qp[family].timestampValidBits);
        VkQueryPoolCreateInfo info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * MAX_BATCHES };
        if (vkCreateQueryPool(dev, &info, NULL, &timestamps)) timestamps = VK_NULL_HANDLE;
    }
    phys = candidate;
    props = p;
    features = f.features;
    swapchain_ok = sw;
    max_layers = props.limits.maxImageArrayLayers > 65535 ? 65535 : (int)props.limits.maxImageArrayLayers;
    vkGetPhysicalDeviceMemoryProperties(phys, &memory);
    vkGetDeviceQueue(dev, family, 0, &queue);
    vkGetDeviceQueue(dev, present_family, second, &present_queue);
    return 1;
}
#undef REJECT

#ifdef _WIN32
static int select_adapter(void) {
    VkPhysicalDevice gpus[32];
    uint32_t n = 32;
    VkResult result = vkEnumeratePhysicalDevices(inst, &n, gpus);
    /* Even a partial list contains valid handles. */
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) return unavailable(driver_error(result));
    if (!n) return unavailable("The Vulkan driver reported no graphics devices.");

    /* Preserve the loader's order within each class. Try software last. */
    int can_present = swapchain_ok;
    for (int rank = 0; rank < 4; rank++) {
        for (uint32_t i = 0; i < n; i++) {
            if (!open_device(gpus[i], rank)) continue;
            if (!make_canvas(canvas_w, canvas_h)) { gpu_msg[0] = 0; return 1; }
            reject_adapter(&props, "Canvas allocation failed. Close other games and try again.");
            discard_adapter();
            swapchain_ok = can_present;
        }
    }
    return unavailable("No usable graphics device was found.");
}
#endif

/* The outer checksum also covers the exact device and driver. Check
 * Vulkan's own header before handing opaque data back to the driver.
 * A missing, rejected or unavailable cache must never prevent startup. */
static int pipeline_header(const void *data, size_t bytes) {
    if (bytes < sizeof(VkPipelineCacheHeaderVersionOne)) return 0;
    VkPipelineCacheHeaderVersionOne h;
    memcpy(&h,data,sizeof h);
    return h.headerSize == sizeof h && h.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           h.vendorID == props.vendorID && h.deviceID == props.deviceID &&
           !memcmp(h.pipelineCacheUUID,props.pipelineCacheUUID,VK_UUID_SIZE);
}

static void open_pipeline_cache(void) {
    size_t n;
    void *data = cb_pipe_cache_read(&n);
    VkPipelineCacheCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    if (pipeline_header(data,n)) { ci.initialDataSize = n; ci.pInitialData = data; }
    if (vkCreatePipelineCache(dev,&ci,NULL,&pipeline_cache)) {
        pipeline_cache = VK_NULL_HANDLE;
        if (ci.initialDataSize) {
            ci.initialDataSize = 0;
            ci.pInitialData = NULL;
            if (vkCreatePipelineCache(dev,&ci,NULL,&pipeline_cache)) pipeline_cache = VK_NULL_HANDLE;
        }
    }
    free(data);
}

/* No EXTERNALLY_SYNCHRONIZED flag. Vulkan serializes access even when
 * a live creation overlaps our snapshot. Ignore VK_INCOMPLETE if it grew. */
static void save_pipeline_cache(void) {
    if (!pipeline_cache || !cb_pipe_cache_enabled()) return;
    size_t n = 0;
    if (!lost && !vkGetPipelineCacheData(dev,pipeline_cache,&n,NULL) &&
        n > sizeof(VkPipelineCacheHeaderVersionOne) && n <= CB_PIPE_CACHE_LIMIT) {
        void *data = malloc(n);
        if (data && !vkGetPipelineCacheData(dev,pipeline_cache,&n,data) && pipeline_header(data,n))
            cb_pipe_cache_write(data,n);
        free(data);
    }
}

static void close_pipeline_cache(void) {
    if (!pipeline_cache) return;
    save_pipeline_cache();
    vkDestroyPipelineCache(dev,pipeline_cache,NULL);
    pipeline_cache = VK_NULL_HANDLE;
}

/* Use only fixed-width properties. In particular, the pNext chains
 * and their padding are never part of the on-disk identity. */
static void open_stage_cache(void) {
    VkPhysicalDeviceIDProperties uuid = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
    VkPhysicalDeviceProperties2 p = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &uuid };
    vkGetPhysicalDeviceProperties2(phys, &p);
    uint32_t ids[] = { props.vendorID, props.deviceID, props.driverVersion, props.apiVersion };
    unsigned char key[sizeof ids + 3 * VK_UUID_SIZE + sizeof features];
    memcpy(key, ids, sizeof ids);
    memcpy(key + sizeof ids, uuid.deviceUUID, VK_UUID_SIZE);
    memcpy(key + sizeof ids + VK_UUID_SIZE, uuid.driverUUID, VK_UUID_SIZE);
    memcpy(key + sizeof ids + 2 * VK_UUID_SIZE, props.pipelineCacheUUID, VK_UUID_SIZE);
    memcpy(key + sizeof ids + 3 * VK_UUID_SIZE, &features, sizeof features);
    cb_stage_open(cb_program_dir(), CB_SPV, key, sizeof key);
}

#ifdef __linux__
/*
 * Radeon RX 5000 cards (Navi 1x) can hang for good in the geometry engine
 * when Mesa's RADV runs vertex work through NGG: the ring times out, its
 * reset fails, and the whole machine can go down with it (GPU.md). These
 * cards still have the older geometry path, so use that. RADV reads the
 * option only while it creates the instance, so nothing started from here
 * inherits it.
 */
static int navi1x_present(void) {
    DIR *d = opendir("/sys/bus/pci/drivers/amdgpu");
    if (!d) return 0;
    int found = 0;
    for (struct dirent *e; !found && (e = readdir(d));) {
        char path[320], id[16] = "";
        snprintf(path, sizeof path, "/sys/bus/pci/drivers/amdgpu/%s/device", e->d_name);
        FILE *f = strchr(e->d_name, ':') ? fopen(path, "r") : NULL;
        if (!f) continue;
        if (fgets(id, sizeof id, f)) {
            unsigned long dev = strtoul(id, NULL, 16);
            found = (dev >= 0x7310 && dev <= 0x731f) || (dev >= 0x7340 && dev <= 0x734f) || (dev >= 0x7360 && dev <= 0x7362);
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

static VkResult create_instance(const VkInstanceCreateInfo *ci) {
    const char *own = getenv("RADV_DEBUG");
    if ((own && strstr(own, "ngg")) || getenv("CBANG_NGG") || !navi1x_present()) return vkCreateInstance(ci, NULL, &inst);
    char *before = own ? strdup(own) : NULL, with[512];
    snprintf(with, sizeof with, "%s%snongg", before ? before : "", before && *before ? "," : "");
    setenv("RADV_DEBUG", with, 1);
    VkResult result = vkCreateInstance(ci, NULL, &inst);
    if (before) setenv("RADV_DEBUG", before, 1);
    else unsetenv("RADV_DEBUG");
    free(before);
    return result;
}
#else
static VkResult create_instance(const VkInstanceCreateInfo *ci) { return vkCreateInstance(ci, NULL, &inst); }
#endif

static int gpu_start(void) {
    if (state) return state == 1 && !lost;
    state = -1;
#ifdef _WIN32
    const char *problem = load_vulkan();
    if (problem) return unavailable(problem);
#endif
    VkExtensionProperties list[128];
    uint32_t n = 128, count = 0;
    const char *extensions[4];
    if (!vkEnumerateInstanceExtensionProperties(NULL, &n, list) && has_ext(list, n, "VK_KHR_surface")) {
        swapchain_ok = 1;
        extensions[count++] = "VK_KHR_surface";
#ifdef _WIN32
        swapchain_ok = has_ext(list, n, VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
        if (swapchain_ok) extensions[count++] = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#else
        if (has_ext(list, n, "VK_KHR_xlib_surface")) extensions[count++] = "VK_KHR_xlib_surface";
        if (has_ext(list, n, "VK_KHR_xcb_surface")) extensions[count++] = "VK_KHR_xcb_surface";
        if (has_ext(list, n, "VK_KHR_wayland_surface")) extensions[count++] = "VK_KHR_wayland_surface";
#endif
    }
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "cbang", .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
        .enabledExtensionCount = count, .ppEnabledExtensionNames = extensions };
#ifdef _WIN32
    VkResult result = vkCreateInstance(&ci, NULL, &inst);
    if (result) { inst = VK_NULL_HANDLE; return unavailable(driver_error(result)); }
    if (!select_adapter()) return 0;
    open_stage_cache();
    open_pipeline_cache();
    state = 1;
    gpu_prepare_begin();
    return 1;
#else
    if (!create_instance(&ci)) {
        VkPhysicalDevice gpus[32];
        n = 32;
        if (!vkEnumeratePhysicalDevices(inst, &n, gpus))
            for (int rank = 0; rank < 3; rank++)
                for (uint32_t i = 0; i < n; i++) if (open_device(gpus[i], rank)) {
                    if (make_canvas(canvas_w, canvas_h)) return 0;
                    open_stage_cache();
                    open_pipeline_cache();
                    state = 1;
                    gpu_prepare_begin();
                    return 1;
                }
    }
    else inst = VK_NULL_HANDLE;
    fail(CB_E_NOGPU, "Vulkan 1.3 with dynamic rendering and robust buffer access is unavailable");
    return 0;
#endif
}

static int32_t g_vendor(CbCtx *c) { (void)c; return gpu_start() ? (int)props.vendorID : 0; }

#define NEED_GPU() do { if (!gpu_start()) return gpu_msg[0] ? CB_E_NOGPU : fail(CB_E_NOGPU, "no GPU is available"); } while (0)

/* ---- pipelines ---- */
static int attr_bytes(int code) { return code >= 1 && code <= 4 ? code * 4 : (code == 11 || code == 12) ? 4 : 0; }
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

static int g_shader(CbCtx *c, CbSlice text, int32_t *out) {
    NEED_GPU();
    if (text.n == 0 || text.n > 1024 * 1024) return fail(CB_E_BOUNDS, "shader text must be between 1 byte and 1 MB");
    c->budget -= text.n / 4 + 1000;
    Res *r;
    int e = take_slot(R_SHADER, &r, out);
    if (e) return e;
    double t0 = ms_now();
    size_t n = cb_textlen(text);
    if (!cb_stage_validate(text.p, n, gpu_msg, sizeof gpu_msg)) { drop(r); return CB_E_GPU; }
    r->text = malloc(n + 1);
    if (!r->text) { drop(r); return fail(CB_E_NOMEM, "out of memory"); }
    memcpy(r->text, text.p, n);
    r->text[n] = 0;
    cb_content_hash(text.p, n, r->text_hash);
    built(B_SHADER, t0);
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
    static const VkBufferUsageFlags kinds[] = { 0, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT };
    if (!start_batch() || !make_buffer(&r->buffer, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | kinds[usage], 0)) {
        drop(r);
        return fail(CB_E_GPU, "Vulkan could not allocate this buffer");
    }
    r->usage = usage;
    vkCmdFillBuffer(active->cmd, r->buffer.buffer, 0, size, 0);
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
    if (!n) return 0;
    VkBuffer src;
    VkBufferCopy region = { .dstOffset = offset, .size = n };
    if (stage(data.p, n, &src, &region.srcOffset)) return CB_E_GPU;
    barrier(active->cmd);
    vkCmdCopyBuffer(active->cmd, src, r->buffer.buffer, 1, &region);
    return 0;
}

static int texture_init(Res *r, int w, int h, int format, int flags, int levels, int dimension, int layers, int64_t size) {
    int depth = format == F_DEPTH, smooth = !!(flags & 8);
    int filterable = format != F_RGBA32F && format != F_R32F;
    // Mesa's software renderer reads every texel under a pixel however many there are, which can
    // take minutes for one picture. A graphics card stops at maxAnisotropy.
    int sharp = (flags & 32) && filterable && !depth && features.samplerAnisotropy
        && props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU;
    int linear = ((flags & 1) || sharp || depth) && filterable;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(phys, formats[format].fmt, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) && !depth) linear = sharp = 0;
    VkFilter filter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    VkSamplerAddressMode wrap = (flags & 2) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSamplerCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = filter, .minFilter = filter,
        .mipmapMode = linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = wrap, .addressModeV = wrap, .addressModeW = wrap, .anisotropyEnable = sharp,
        .maxAnisotropy = fminf(16, props.limits.maxSamplerAnisotropy), .compareEnable = depth, .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL, .maxLod = 32 };
    // Mesa's software renderer before 25 moves its table of sampler functions when a new kind of
    // sampler is made, though pictures being drawn still read the old one.
    uint32_t kind = 1u << (linear + 2 * !!(flags & 2) + 4 * depth + 8 * sharp);
    if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !(sampler_kinds & kind)) vkDeviceWaitIdle(dev);
    sampler_kinds |= kind;
    if (!new_image(&r->texture, w, h, format, depth && smooth ? 4 : 1, levels, dimension, layers)
        || (smooth && !depth && !new_image(&r->smooth, w, h, format, 4, 1, dimension, layers))
        || samplers >= props.limits.maxSamplerAllocationCount || vkCreateSampler(dev, &si, NULL, &r->sampler)) {
        r->sampler = VK_NULL_HANDLE;
        drop(r);
        return fail(CB_E_GPU, "Vulkan could not create the texture or sampler");
    }
    samplers++;
    r->w = w;
    r->h = h;
    r->format = format;
    r->samples = smooth ? 4 : 1;
    r->mips = levels;
    r->dimension = dimension;
    r->layers = layers;
    r->cube = dimension != CB_TEX_2D;
    r->vol = dimension == CB_TEX_3D ? layers : 0;
    r->bytes = size;
    total_bytes += size;
    return 0;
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
    int mips;
    int64_t size = cb_gpu_texture_bytes(w, h, formats[format].bytes, nl, flags, format == F_DEPTH, &mips);
    if (total_bytes + size > CB_GPU_TOTAL_BYTES) return fail(CB_E_NOMEM, "GPU memory limit reached");
    c->budget -= size / 256 + 100;
    Res *r;
    int e = take_slot(R_TEXTURE, &r, out);
    if (e) return e;
    return texture_init(r, w, h, format, flags, mips, cube ? CB_TEX_CUBE : layers ? CB_TEX_ARRAY : CB_TEX_2D, nl, size);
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
    return texture_init(r, w, h, format, flags, 1, CB_TEX_3D, d, size);
}

static int upload_error;
static int g_texture(CbCtx *c, int32_t w, int32_t h, int32_t filter, int32_t *out) {
    return g_texture_with(c, w, h, F_RGBA8, filter ? 1 : 0, out);
}

/* uploads one level; rows are tightly packed */
static int upload_layer;     /* which face of a cube, layer of an array or slice of a 3D texture the next uploads go to */
static int upload_depth = 1; /* how many slices of a 3D texture the next upload fills */
static void upload(Res *r, int level, int x, int y, int w, int h, const void *data, int bytes_per_pixel) {
    VkBuffer src;
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, r->vol ? 0 : upload_layer, 1 },
        .imageOffset = { x, y, r->vol ? upload_layer : 0 }, .imageExtent = { w, h, upload_depth } };
    if (upload_error) return;
    upload_error = stage(data, (size_t)w * h * bytes_per_pixel * upload_depth, &src, &copy.bufferOffset);
    if (upload_error) return;
    barrier(active->cmd);
    vkCmdCopyBufferToImage(active->cmd, src, r->texture.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

/* uploads a whole RGBA8 image and, if the texture has them, its smaller copies */
static void upload_rgba(Res *r, uint8_t *rgba) {
    upload(r, 0, 0, 0, r->w, r->h, rgba, 4);
    int w = r->w, h = r->h;
    for (int level = 1; level < r->mips; level++) {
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
        upload(r, level, 0, 0, w, h, rgba, 4);
    }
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
    upload_error = 0;
    upload_layer = layer;
    upload_rgba(r, rgba);
    upload_layer = 0;
    int bad = upload_error;
    free(rgba);
    return bad ? CB_E_GPU : 0;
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
    upload_error = 0;
    upload(r, 0, x, y, w, h, rgba, 4);
    int bad = upload_error;
    free(rgba);
    return bad ? CB_E_GPU : 0;
}

/* raw bytes: one per pixel for GPU_R8, four (red, green, blue, alpha) for GPU_RGBA8 */
static int g_texture_write_bytes(CbCtx *c, int32_t texture, CbSlice data) {
    NEED_GPU();
    Res *r = get(texture, R_TEXTURE);
    if (!r) return fail(CB_E_BADHANDLE, "not a live GPU texture");
    if ((r->format != F_R8 && r->format != F_RGBA8) || (r->cube && !r->vol)) return fail(CB_E_BADHANDLE, "gpu_texture_write_bytes fills GPU_R8 and GPU_RGBA8 textures that are not cubes or arrays");
    size_t need = (size_t)r->w * (size_t)r->h * (size_t)formats[r->format].bytes * (size_t)(r->vol ? r->vol : 1);
    if (data.n < need) return fail(CB_E_BOUNDS, "the array holds fewer bytes than the texture");
    upload_depth = r->vol ? r->vol : 1;
    c->budget -= (int64_t)need / 64 + 10;
    upload_error = 0;
    if (r->format == F_RGBA8 && r->mips > 1) {
        uint8_t *copy = malloc(need);
        if (!copy) { upload_depth = 1; return fail(CB_E_NOMEM, "out of memory"); }
        memcpy(copy, data.p, need);
        upload_rgba(r, copy);
        free(copy);
    } else upload(r, 0, 0, 0, r->w, r->h, data.p, formats[r->format].bytes);
    upload_depth = 1;
    return upload_error ? CB_E_GPU : 0;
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
    if (data.n < need) return fail(CB_E_BOUNDS, "the array holds fewer floats than the texture");
    upload_depth = r->vol ? r->vol : 1;
    c->budget -= (int64_t)need / 16 + 10;
    upload_error = 0;
    if (r->format == F_RGBA16F) {
        uint16_t *half = malloc(need * 2);
        if (!half) { upload_depth = 1; return fail(CB_E_NOMEM, "out of memory"); }
        const float *src = data.p;
        for (size_t i = 0; i < need; i++) half[i] = to_half(src[i]);
        upload(r, 0, 0, 0, r->w, r->h, half, 8);
        free(half);
    } else upload(r, 0, 0, 0, r->w, r->h, data.p, formats[r->format].bytes);
    upload_depth = 1;
    return upload_error ? CB_E_GPU : 0;
}

/* ---- pipelines ---- */

static VkFormat attr_format(int code) {
    static const VkFormat f[] = { VK_FORMAT_UNDEFINED, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT,
        VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT };
    return code == 11 ? VK_FORMAT_R32_UINT : code == 12 ? VK_FORMAT_R32_SINT : f[code];
}

/* Merge reflection for just the entry points in this pipeline. The floor
 * accepts one dense group of buffers, textures and separate samplers. */
static const char *stage_info(Pipeline *p, CbShader *s, VkShaderStageFlagBits stage, int guess) {
    PipeDesc *d = &p->desc;
    VkPhysicalDeviceLimits l = props.limits;
    if (stage == VK_SHADER_STAGE_VERTEX_BIT) {
        for (int i = 0; i < 16; i++) if (s->inputs[i]) {
            if (guess && i < MAX_ATTRS) {
                while (d->nv <= i) d->v[d->nv++] = 1;
                d->v[i] = s->inputs[i];
            }
            if (i >= d->nv + d->ni || s->inputs[i] != (uint32_t)(i < d->nv ? d->v[i] : d->i[i - d->nv]))
                return "vertex attributes do not match vs_main inputs";
        }
    } else if (stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
        if (s->outputs >> d->ntargets) return "fragment output has no matching target";
        if (s->writes_depth && !d->depth) return "fs_main writes depth but the pipeline has no depth test";
    } else {
        uint64_t n = 1;
        for (int i = 0; i < 3; i++) {
            if (!s->workgroup[i] || s->workgroup[i] > l.maxComputeWorkGroupSize[i]) return "invalid compute workgroup size";
            n *= s->workgroup[i];
        }
        if (n > l.maxComputeWorkGroupInvocations) return "compute workgroup too large";
    }
    static const VkDescriptorType types[] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLER };
    uint32_t counts[8] = {0};
    for (unsigned i = 0; i < s->nbindings; i++) {
        CbShaderBinding b = s->bindings[i];
        if (b.binding >= CB_GPU_BINDINGS || b.kind < CB_UNIFORM || b.kind > CB_COMPARISON) return "unsupported shader resource";
        if (b.kind == CB_STORAGE_RW && stage == VK_SHADER_STAGE_FRAGMENT_BIT && !features.fragmentStoresAndAtomics)
            return "this device does not support writable storage in a fragment shader";
        CbShaderBinding *old = &p->bindings[b.binding];
        if (old->kind && (old->kind != b.kind || old->dimension != b.dimension || old->depth != b.depth)) return "incompatible shader bindings";
        if (old->min_bytes > b.min_bytes) b.min_bytes = old->min_bytes;
        *old = b;
        if (p->count <= b.binding) p->count = b.binding + 1;
        VkDescriptorSetLayoutBinding *slot = &p->slots[b.binding];
        slot->binding = b.binding;
        slot->descriptorType = types[b.kind];
        slot->descriptorCount = 1;
        slot->stageFlags |= stage;
        counts[slot->descriptorType]++;
    }
    if (counts[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] > l.maxPerStageDescriptorUniformBuffers ||
        counts[VK_DESCRIPTOR_TYPE_STORAGE_BUFFER] > l.maxPerStageDescriptorStorageBuffers ||
        counts[VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE] > l.maxPerStageDescriptorSampledImages ||
        counts[VK_DESCRIPTOR_TYPE_SAMPLER] > l.maxPerStageDescriptorSamplers || s->nbindings > l.maxPerStageResources)
        return "too many resources in one shader stage";
    return NULL;
}

static VkPipelineShaderStageCreateInfo shader_stage(Pipeline *p, int i, VkShaderStageFlagBits stage) {
    return (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = stage, .module = p->module[i], .pName = p->entry[i] };
}

static int graphics(Pipeline *p, int form) {
    PipeDesc *d = &p->desc;
    VkPipelineShaderStageCreateInfo stages[] = { shader_stage(p, 0, VK_SHADER_STAGE_VERTEX_BIT), shader_stage(p, 1, VK_SHADER_STAGE_FRAGMENT_BIT) };
    VkVertexInputBindingDescription vb[2];
    VkVertexInputAttributeDescription va[MAX_ATTRS];
    unsigned nb = 0, na = 0;
    for (int i = 0; i < 2; i++) {
        int n = i ? d->ni : d->nv;
        unsigned stride = 0;
        for (int j = 0; j < n; j++) {
            int code = i ? d->i[j] : d->v[j];
            va[na] = (VkVertexInputAttributeDescription){ na, i, attr_format(code), stride };
            na++;
            stride += attr_bytes(code);
        }
        if (n) vb[nb++] = (VkVertexInputBindingDescription){ i, stride, i ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX };
    }
    VkPipelineVertexInputStateCreateInfo vertices = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = nb, .pVertexBindingDescriptions = vb, .vertexAttributeDescriptionCount = na, .pVertexAttributeDescriptions = va };
    static const VkPrimitiveTopology topo[] = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP };
    VkPipelineInputAssemblyStateCreateInfo input = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = topo[d->topo], .primitiveRestartEnable = d->topo >= 3 };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo raster = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .cullMode = d->cull == 1 ? VK_CULL_MODE_BACK_BIT : d->cull == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE,
        .depthBiasEnable = d->bias != 0, .depthBiasConstantFactor = d->bias, .depthBiasSlopeFactor = d->bias };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = form & 2 ? 4 : 1 };
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = !!d->depth,
        .depthWriteEnable = d->depth == 1 || d->depth == 3,
        .depthCompareOp = d->depth == 3 ? VK_COMPARE_OP_LESS_OR_EQUAL : d->depth == 4 ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS };
    VkFormat colors[MAX_TARGETS];
    VkPipelineColorBlendAttachmentState blend[MAX_TARGETS];
    for (int i = 0; i < d->ntargets; i++) {
        colors[i] = formats[d->targets[i]].fmt;
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(phys, colors[i], &fp);
        if (d->blend && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) return 0;
        blend[i] = (VkPipelineColorBlendAttachmentState){ .blendEnable = !!d->blend, .colorWriteMask = 15,
            .srcColorBlendFactor = d->blend == 3 ? VK_BLEND_FACTOR_ONE : d->blend == 4 ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_SRC_ALPHA,
            .dstColorBlendFactor = d->blend == 2 ? VK_BLEND_FACTOR_ONE : d->blend == 4 ? VK_BLEND_FACTOR_SRC_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .srcAlphaBlendFactor = d->blend == 4 ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = d->blend == 2 || d->blend == 4 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA };
    }
    VkPipelineColorBlendStateCreateInfo bs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = d->ntargets, .pAttachments = blend };
    VkDynamicState dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dynamic };
    VkPipelineRenderingCreateInfo render = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = d->ntargets,
        .pColorAttachmentFormats = colors, .depthAttachmentFormat = d->depth || (form & 1) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &render,
        .stageCount = d->ntargets ? 2 : 1, .pStages = stages, .layout = p->layout, .pVertexInputState = &vertices, .pInputAssemblyState = &input,
        .pViewportState = &viewport, .pRasterizationState = &raster, .pMultisampleState = &ms,
        .pDepthStencilState = &ds, .pColorBlendState = &bs, .pDynamicState = &dyn };
    return !vkCreateGraphicsPipelines(dev, pipeline_cache, 1, &ci, NULL, &p->variant[form]);
}

static int compile_pipeline(Pipeline *p, const char *text, size_t size, int compute, int guess, char err[1024]) {
    for (int i = 0; i < (compute || !p->desc.ntargets ? 1 : 2); i++) {
        int kind = compute ? CB_COMPUTE : i ? CB_FRAGMENT : p->desc.topo == 2 ? CB_POINT_VERTEX : CB_VERTEX;
        VkShaderStageFlagBits stage = compute ? VK_SHADER_STAGE_COMPUTE_BIT : i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        CbShader s = {0};
        if (!cb_stage_translate(text, size, CB_SPV, kind, &s, err, 1024)) return 0;
        const char *problem = stage_info(p, &s, stage, guess);
        VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = s.bytes, .pCode = s.data };
        if (!problem && vkCreateShaderModule(dev, &ci, NULL, &p->module[i])) {
            p->module[i] = VK_NULL_HANDLE;
            problem = "Vulkan rejected a shader module";
        }
        memcpy(p->entry[i], s.entry, sizeof s.entry);
        cb_shader_free(&s);
        if (problem) { snprintf(err, 1024, "%s", problem); return 0; }
    }
    /* The merged set can exceed a device limit even when each stage fits. */
    uint32_t counts[8] = {0};
    for (unsigned i = 0; i < p->count; i++) {
        if (!p->bindings[i].kind) {
            snprintf(err, 1024, "shader bindings must be consecutive starting at zero");
            return 0;
        }
        counts[p->slots[i].descriptorType]++;
    }
    VkPhysicalDeviceLimits l = props.limits;
    if (counts[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] > l.maxDescriptorSetUniformBuffers ||
        counts[VK_DESCRIPTOR_TYPE_STORAGE_BUFFER] > l.maxDescriptorSetStorageBuffers ||
        counts[VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE] > l.maxDescriptorSetSampledImages ||
        counts[VK_DESCRIPTOR_TYPE_SAMPLER] > l.maxDescriptorSetSamplers) {
        snprintf(err, 1024, "too many resources in one shader binding set");
        return 0;
    }
    VkDescriptorSetLayoutCreateInfo si = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = p->count, .pBindings = p->slots };
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &p->set_layout };
    if (vkCreateDescriptorSetLayout(dev, &si, NULL, &p->set_layout)) p->set_layout = VK_NULL_HANDLE;
    else if (vkCreatePipelineLayout(dev, &li, NULL, &p->layout)) p->layout = VK_NULL_HANDLE;
    else {
        if (compute) {
            VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage = shader_stage(p, 0, VK_SHADER_STAGE_COMPUTE_BIT), .layout = p->layout };
            if (!vkCreateComputePipelines(dev, pipeline_cache, 1, &ci, NULL, &p->variant[0])) return 1;
        } else if (graphics(p, 0)) return 1;
    }
    snprintf(err, 1024, "Vulkan could not create this pipeline");
    return 0;
}

typedef struct { char hash[33]; PipeDesc d; } Recipe;
#define MAX_RECIPES 256
static Recipe recipes[MAX_RECIPES];
static int nrecipes;
static pthread_mutex_t recipe_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t warmed;
static double warm_ms;

static void remember(const char *hash, const PipeDesc *d) {
    if (!hash || !hash[0]) return;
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

/* The swap thread only needs the device, which Vulkan allows it to use
 * concurrently. No game objects or command pools cross this boundary. */
static pthread_mutex_t warm_mu = PTHREAD_MUTEX_INITIALIZER;
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n) {
    if (state != 1 || lost || !n || n > 1024 * 1024) return;
    pthread_mutex_lock(&warm_mu);
    if (state != 1) { pthread_mutex_unlock(&warm_mu); return; }
    Recipe todo[16];
    int count = 0;
    pthread_mutex_lock(&recipe_mu);
    for (int i = 0; old_hash && i < nrecipes && count < 16; i++) if (!strcmp(recipes[i].hash, old_hash)) todo[count++] = recipes[i];
    pthread_mutex_unlock(&recipe_mu);
    int guess = !count, ok = 0;
    if (guess) {
        todo[count++].d = (PipeDesc){ .ntargets = 1, .targets = { F_RGBA8 } };
        todo[count++].d = (PipeDesc){ .ntargets = -1 };
    }
    double t0 = ms_now();
    for (int i = 0; i < count; i++) {
        Pipeline p = { .desc = todo[i].d };
        char err[1024];
        if (compile_pipeline(&p, text, strnlen(text, n), p.desc.ntargets < 0, guess, err)) {
            ok = 1;
            remember(new_hash, &p.desc);
        }
        free_pipeline(&p);
        if (guess && ok) break;
    }
    if (ok) {
        pthread_mutex_lock(&recipe_mu);
        warmed++;
        warm_ms += ms_now() - t0;
        pthread_mutex_unlock(&recipe_mu);
    }
    pthread_mutex_unlock(&warm_mu);
}

static const char *read_options(CbSlice options, PipeDesc *desc);
#include "gpu_prepare_vk.h"

static int build_pipeline(CbCtx *c, int32_t shader, const PipeDesc *pd, int32_t *out) {
    Res *s = get(shader, R_SHADER);
    if (!s) return fail(CB_E_BADHANDLE, "not a live GPU shader");
    if (pd) {
        const char *problem = desc_problem(pd);
        if (problem) return fail(CB_E_BOUNDS, problem);
    }
    c->budget -= 20000;
    Res *r;
    int e = take_slot(pd ? R_PIPELINE : R_COMPUTE, &r, out);
    if (e) return e;
    double t0 = ms_now();
    r->pipe = calloc(1, sizeof *r->pipe);
    if (!r->pipe) { drop(r); return fail(CB_E_NOMEM, "out of memory"); }
    r->pipe->desc = pd ? *pd : (PipeDesc){ .ntargets = -1 };
    if (!take_prepared(r->pipe, s->text)) {
        if (!compile_pipeline(r->pipe, s->text, strlen(s->text), !pd, 0, gpu_msg)) { drop(r); return CB_E_GPU; }
        built(B_PIPELINE, t0);
    }
    if (pd) {
        for (int i = 0; i < pd->nv; i++) r->vstride += attr_bytes(pd->v[i]);
        for (int i = 0; i < pd->ni; i++) r->istride += attr_bytes(pd->i[i]);
    }
    remember(s->text_hash, &r->pipe->desc);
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
static const char *read_options(CbSlice options, PipeDesc *desc) {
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
                if (*count == max) return key == K_TARGETS ? "a pipeline draws to at most 4 targets" : "a pipeline takes at most 8 attributes of each kind";
                list[(*count)++] = o[i++];
            }
        } else if (key == K_BLEND || key == K_TOPOLOGY || key == K_DEPTH || key == K_CULL || key == K_DEPTH_BIAS) {
            if (i >= options.n) return "a pipeline option is missing its value";
            int32_t v = o[i++];
            if (key == K_BLEND) pd.blend = v;
            else if (key == K_TOPOLOGY) { if (v < 0 || (v & 15)) return "unknown topology"; pd.topo = v >> 4; }
            else if (key == K_DEPTH) pd.depth = v;
            else if (key == K_DEPTH_BIAS) pd.bias = v;
            else pd.cull = v;
        } else return "pipeline options are GPU_ATTRS, GPU_INSTANCE_ATTRS, GPU_BLEND, GPU_TOPOLOGY, GPU_DEPTH_TEST, GPU_DEPTH_BIAS, GPU_CULL and GPU_TARGETS, each followed by its value";
    }
    if (!pd.ntargets) { pd.ntargets = 1; pd.targets[0] = F_RGBA8; }
    if (pd.ntargets == 1 && pd.targets[0] == -2) pd.ntargets = 0;      /* GPU_NONE */
    *desc = pd;
    return NULL;
}

static int g_pipeline_with(CbCtx *c, int32_t shader, CbSlice options, int32_t *out) {
    NEED_GPU();
    PipeDesc pd;
    const char *why = read_options(options, &pd);
    if (why) return fail(CB_E_BOUNDS, why);
    return build_pipeline(c, shader, &pd, out);
}

static int g_compute(CbCtx *c, int32_t shader, int32_t *out) {
    NEED_GPU();
    return build_pipeline(c, shader, NULL, out);
}

/* whether everything a binding set was made from is still alive */
static int bind_whole(const Res *bg) {
    static int unchecked = -1;      /* test hook: skip the check, to show that a stale set is then harmless, not fatal */
    if (unchecked < 0) unchecked = getenv("CBANG_TEST_STALE_SETS") != NULL;
    if (unchecked) return 1;
    for (int i = 0; i < bg->nmade; i++) {
        uint32_t idx = (uint32_t)bg->made_of[i] & 0xFFFF, gen = (uint32_t)bg->made_of[i] >> 16;
        if (res[idx].obj != bg->held[i] || res[idx].gen != gen) return 0;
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
    Pipeline *layout = (p ? p : cp)->pipe;
    Res *objects[CB_GPU_BINDINGS];
    int kinds[CB_GPU_BINDINGS];
    const int32_t *hs = resources.p;
    int32_t made_of[CB_GPU_BINDINGS];
    int n = 0, bare = 0, nmade = 0;
    uint64_t writable = 0;
    for (uint32_t i = 0; i < resources.n && hs[i] != 0; i++) {
        if (hs[i] == -1) { bare = 1; continue; }
        if (n >= CB_GPU_BINDINGS) return fail(CB_E_BOUNDS, "too many resources in one binding set");
        if (layout->bindings[n].kind == CB_STORAGE_RW) writable |= UINT64_C(1) << nmade;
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
        } else return fail(CB_E_BADHANDLE, "a binding set takes GPU_UNIFORM and GPU_STORAGE buffers and textures");
        bare = 0;
    }
    c->budget -= 500;
    if ((unsigned)n != layout->count) return fail(CB_E_GPU, "binding count does not match the shader");
    VkWriteDescriptorSet write[CB_GPU_BINDINGS];
    VkDescriptorBufferInfo bi[CB_GPU_BINDINGS];
    VkDescriptorImageInfo ii[CB_GPU_BINDINGS];
    VkDescriptorPoolSize sizes[CB_GPU_BINDINGS];
    for (int i = 0; i < n; i++) {
        Res *obj = objects[i];
        CbShaderBinding b = layout->bindings[i];
        if ((uint32_t)kinds[i] != (b.kind == CB_STORAGE_RW ? CB_STORAGE : b.kind)) return fail(CB_E_GPU, "binding kind does not match the shader");
        sizes[i] = (VkDescriptorPoolSize){ layout->slots[i].descriptorType, 1 };
        write[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1,
            .descriptorType = sizes[i].type };
        if (kinds[i] == CB_UNIFORM || kinds[i] == CB_STORAGE) {
            uint32_t max = kinds[i] == CB_UNIFORM ? props.limits.maxUniformBufferRange : props.limits.maxStorageBufferRange;
            if (obj->bytes < b.min_bytes || obj->bytes > max) return fail(CB_E_GPU, "buffer size does not fit the shader binding");
            for (int j = 0; j < i; j++) if (objects[j] == obj && (b.kind == CB_STORAGE_RW || layout->bindings[j].kind == CB_STORAGE_RW))
                return fail(CB_E_GPU, "writable buffer aliases another binding");
            bi[i] = (VkDescriptorBufferInfo){ obj->buffer.buffer, 0, obj->bytes };
            write[i].pBufferInfo = &bi[i];
        } else {
            if (b.kind == CB_TEXTURE && ((int)b.dimension != obj->dimension || b.depth != (obj->format == F_DEPTH)))
                return fail(CB_E_GPU, "texture dimension or depth does not match the shader");
            ii[i] = (VkDescriptorImageInfo){ .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .imageView = obj->texture.view, .sampler = obj->sampler };
            write[i].pImageInfo = &ii[i];
        }
    }
    Res *r;
    int e = take_slot(R_BIND, &r, out);
    if (e) return e;
    double t0 = ms_now();
    VkDescriptorPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = n, .pPoolSizes = sizes };
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &layout->set_layout };
    if (vkCreateDescriptorPool(dev, &pi, NULL, &r->pool)) { r->pool = VK_NULL_HANDLE; goto bad; }
    ai.descriptorPool = r->pool;
    if (vkAllocateDescriptorSets(dev, &ai, &r->bind)) goto bad;
    for (int i = 0; i < n; i++) write[i].dstSet = r->bind;
    vkUpdateDescriptorSets(dev, n, write, 0, NULL);
    r->bind_pipeline = pipeline;
    r->owner = p ? p : cp;
    r->owner->refs++;
    for (int i = 0; i < nmade; i++) {
        r->made_of[i] = made_of[i];
        r->held[i] = res[made_of[i] & 65535].obj;
        r->held[i]->refs++;
    }
    r->nmade = nmade;
    r->writable = writable;
    built(B_BIND, t0);
    return 0;
bad:
    drop(r);
    return fail(CB_E_GPU, "Vulkan could not allocate a binding set");
}


static VkRenderingInfo rendering;
static VkRenderingAttachmentInfo attachments[MAX_TARGETS + 1];
static VkFormat pass_formats[MAX_TARGETS];
static Res *pass_objects[MAX_TARGETS + 1];
static int pass_bad, pass_copy, clipped;
static uint64_t pass_id;

/* Vertex input and read-only bindings can alias, but the same buffer may
 * not also be a writable shader resource anywhere in this render pass. */
static void pass_buffer(Res *r, int writing) {
    if (r->last_pass == pass_id && r->last_write != writing) pass_bad = 1;
    r->last_pass = pass_id;
    r->last_write = writing;
}

static int screen_busy(void) {
    if (tick_drew) return 0;
    if (frames_sent - frames_finished >= 2 || pending == MAX_BATCHES) pump();
    return frames_sent - frames_finished >= 2 || pending == MAX_BATCHES;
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
    VkImageView views[MAX_TARGETS], resolves[MAX_TARGETS] = {0}, depth_view = NULL;
    memset(pass_objects, 0, sizeof pass_objects);
    int w = 0, h = 0, screen = 0, smooth = 0;
    for (int i = 0; i < ntargets; i++) {
        if (targets[i] == 0) {
            if (ntargets != 1) return fail(CB_E_BADHANDLE, "the screen cannot be one of several targets");
            if (screen_busy()) { frames_refused++; return fail(CB_E_BUSY, "the GPU has not finished the last two frames"); }
            if (make_canvas(canvas_w, canvas_h)) return CB_E_GPU;
            views[i] = canvas_aa ? canvas_smooth.view : canvas.view;
            resolves[i] = canvas_aa ? canvas.view : VK_NULL_HANDLE;
            pass_formats[i] = formats[F_RGBA8].fmt;
            smooth = canvas_aa;
            screen = 1;
            w = canvas_w;
            h = canvas_h;
        } else {
            Res *t = get(targets[i], R_TEXTURE);
            if (!t || !formats[t->format].target || t->cube) return fail(CB_E_BADHANDLE, "a target must be 0 for the screen or a live colour texture that is not a cube, an array or 3D");
            if (i && (t->w != w || t->h != h)) return fail(CB_E_BOUNDS, "all targets of a pass must be the same size");
            if (i && (t->samples > 1) != smooth) return fail(CB_E_BOUNDS, "the targets of a pass must all be antialiased, or none");
            smooth = t->samples > 1;
            for (int j = 0; j < i; j++) if (targets[i] == targets[j]) return fail(CB_E_GPU, "a pass cannot draw to the same texture twice");
            views[i] = smooth ? t->smooth.target : t->texture.target;
            resolves[i] = smooth ? t->texture.target : VK_NULL_HANDLE;
            pass_formats[i] = formats[t->format].fmt;
            pass_objects[i] = t;
            w = t->w;
            h = t->h;
        }
    }
    if (depth == -1) {
        if (!screen) return fail(CB_E_BADHANDLE, "GPU_SCREEN_DEPTH goes with the screen; give a texture target its own GPU_DEPTH texture");
        if (!canvas_depth.view && !new_image(&canvas_depth, w, h, F_DEPTH, smooth ? 4 : 1, 1, CB_TEX_2D, 1)) {
            free_image(&canvas_depth);
            return fail(CB_E_GPU, "could not allocate screen depth");
        }
        depth_view = canvas_depth.view;
    } else if (depth != 0) {
        Res *d = get(depth, R_TEXTURE);
        if (!d || d->format != F_DEPTH) return fail(CB_E_BADHANDLE, "the depth of a pass must be 0, GPU_SCREEN_DEPTH or a live GPU_DEPTH texture");
        if (ntargets == 0) { w = d->w; h = d->h; smooth = d->samples > 1; }
        if (d->w != w || d->h != h) return fail(CB_E_BOUNDS, "the depth texture must be the size of the targets");
        if ((d->samples > 1) != smooth) return fail(CB_E_BOUNDS, "the depth texture must be made with GPU_ANTIALIAS exactly when the targets are");
        pass_objects[MAX_TARGETS] = d;
        depth_view = d->texture.target;
    }
    if (!start_batch()) return fail(CB_E_BUSY, "GPU queue full");
    uint32_t v = color;
    VkRenderingAttachmentInfo att = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = (clear & CLEAR_COLOR) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    for (int i = 0; i < ntargets; i++) {
        attachments[i] = att;
        attachments[i].imageView = views[i];
        if (smooth) {
            attachments[i].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            attachments[i].resolveImageView = resolves[i];
            attachments[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        attachments[i].clearValue.color = (VkClearColorValue){ .float32 =
            { ((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f, screen ? 1 : (v >> 24) / 255.f } };
    }
    att.imageView = depth_view;
    att.loadOp = (clear & CLEAR_DEPTH) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    att.clearValue.depthStencil.depth = 1;
    attachments[MAX_TARGETS] = att;
    rendering = (VkRenderingInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
        .renderArea.extent = { w, h }, .layerCount = 1, .colorAttachmentCount = ntargets, .pColorAttachments = attachments,
        .pDepthAttachment = depth_view ? &attachments[MAX_TARGETS] : NULL };
    VkCommandBufferInheritanceRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
        .colorAttachmentCount = ntargets, .pColorAttachmentFormats = pass_formats, .rasterizationSamples = smooth ? 4 : 1,
        .depthAttachmentFormat = depth_view ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED };
    VkCommandBufferInheritanceInfo inherit = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &ri };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .pInheritanceInfo = &inherit,
        .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (batch_pass(&pass) || vkBeginCommandBuffer(pass, &begin)) return fail(CB_E_GPU, "could not open a Vulkan render pass");
    vkCmdSetViewport(pass, 0, 1, &(VkViewport){0, 0, w, h, 0, 1});
    vkCmdSetScissor(pass, 0, 1, &rendering.renderArea);
    pass_id++;
    pass_bad = clipped = 0;
    pass_copy = screen && !clear && carry;
    in_pass = 1;
    set_pipe = NULL;
    set_bind = NULL;
    set_vb = set_nb = set_ib = NULL;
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
    while ((uint32_t)n < targets.n && t[n] != 0) n++;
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

static int bind_draw(int32_t pipeline, int32_t bindings, const DrawSet *d) {
    Res *p = d->p, *bg = NULL;
    if (bindings) {
        bg = get(bindings, R_BIND);
        if (!bg) return fail(CB_E_BADHANDLE, "not a live binding set");
        if (bg->bind_pipeline != pipeline || bg->owner != p) return fail(CB_E_BADHANDLE, "this binding set was made for a different pipeline");
        if (!bind_whole(bg)) return fail(CB_E_BADHANDLE, STALE_SET);
    }
    Pipeline *pipe = p->pipe;
    PipeDesc *desc = &pipe->desc;
    if (desc->depth && !pass_depth) return fail(CB_E_BADHANDLE, "this pipeline tests depth, but the pass has none: begin the pass with gpu_begin_depth");
    if (desc->ntargets != (int)rendering.colorAttachmentCount) pass_bad = 1;
    for (int i = 0; i < desc->ntargets; i++) if (formats[desc->targets[i]].fmt != pass_formats[i]) pass_bad = 1;
    if (!bg && pipe->count) pass_bad = 1;
    if (d->vb) pass_buffer(d->vb, 0);
    if (d->nb) pass_buffer(d->nb, 0);
    if (bg) for (int i = 0; i < bg->nmade; i++) {
        Res *obj = bg->held[i];
        if (obj->buffer.buffer) pass_buffer(obj, (bg->writable >> i) & 1);
        else for (int j = 0; j <= MAX_TARGETS; j++) if (pass_objects[j] == obj) pass_bad = 1;
    }
    /* Match deferred validation at gpu_end. No invalid draw reaches Vulkan. */
    if (pass_bad) return 0;
    int form = (!desc->depth && pass_depth ? 1 : 0) | (pass_smooth ? 2 : 0);
    if (!pipe->variant[form] && !graphics(pipe, form)) return fail(CB_E_GPU, "this pipeline could not be prepared for this kind of pass");
    if (set_pipe != pipe->variant[form]) {
        set_pipe = pipe->variant[form];
        vkCmdBindPipeline(pass, VK_PIPELINE_BIND_POINT_GRAPHICS, set_pipe);
        set_bind = VK_NULL_HANDLE;
    }
    if (bg && set_bind != bg->bind) {
        set_bind = bg->bind;
        vkCmdBindDescriptorSets(pass, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->layout, 0, 1, &set_bind, 0, NULL);
    }
    VkDeviceSize zero = 0;
    if (d->vb && d->vb->buffer.buffer != set_vb) {
        set_vb = d->vb->buffer.buffer;
        vkCmdBindVertexBuffers(pass, 0, 1, &set_vb, &zero);
    }
    if (d->nb && d->nb->buffer.buffer != set_nb) {
        set_nb = d->nb->buffer.buffer;
        vkCmdBindVertexBuffers(pass, 1, 1, &set_nb, &zero);
    }
    if (d->ib && d->ib->buffer.buffer != set_ib) {
        set_ib = d->ib->buffer.buffer;
        vkCmdBindIndexBuffer(pass, set_ib, 0, VK_INDEX_TYPE_UINT32);
    }
    return 0;
}

/* One private buffer per device. The primary command buffer fills the
 * inputs and runs the clamp before executing this pass's secondary.
 * Only the shader below writes the VkDrawIndirectCommand records. */
typedef struct {
    uint32_t header[4];
    struct { uint32_t first, vertices, limit; } requests[COUNT_LIMIT];
    uint32_t counts[COUNT_LIMIT];
    VkDrawIndirectCommand args[COUNT_LIMIT];
} CountWork;
_Static_assert(COUNT_LIMIT == 128 && sizeof(VkDrawIndirectCommand) == 16 &&
    offsetof(CountWork, counts) == 16 + 128 * 12 && offsetof(CountWork, args) == 16 + 128 * 16, "count shader layout");

static Pipeline count_pipe;
static Buffer count_work;
static VkDescriptorPool count_pool;
static VkDescriptorSet count_set;

static void free_counts(void) {
    vkDestroyDescriptorPool(dev, count_pool, NULL);
    count_pool = VK_NULL_HANDLE;
    count_set = VK_NULL_HANDLE;
    free_buffer(&count_work);
    free_pipeline(&count_pipe);
    count_pipe = (Pipeline){0};
}

static int prepare_counts(void) {
    if (count_set) return 0;
    static const char shader[] =
        "struct Request { first: u32, vertices: u32, limit: u32 }"
        "struct Work { header: vec4u, requests: array<Request,128>, counts: array<u32,128>, args: array<vec4u,128> }"
        "@group(0) @binding(0) var<storage,read_write> work: Work;"
        "@compute @workgroup_size(64) fn cs_main(@builtin(global_invocation_id) id: vec3u) {"
        " let i = id.x; if (i >= work.header.x) { return; }"
        " let r = work.requests[i]; work.args[i] = vec4u(r.vertices, min(work.counts[i], r.limit), r.first, 0u); }";
    char err[1024] = {0};
    if (!compile_pipeline(&count_pipe, shader, sizeof shader - 1, 1, 0, err)) {
        free_counts();
        return fail(CB_E_GPU, err);
    }
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorSetCount = 1, .pSetLayouts = &count_pipe.set_layout };
    if (!make_buffer(&count_work, sizeof(CountWork), VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, 0)) goto bad;
    if (vkCreateDescriptorPool(dev, &pi, NULL, &count_pool)) { count_pool = VK_NULL_HANDLE; goto bad; }
    ai.descriptorPool = count_pool;
    if (vkAllocateDescriptorSets(dev, &ai, &count_set)) goto bad;
    VkDescriptorBufferInfo bi = { count_work.buffer, 0, sizeof(CountWork) };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = count_set,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
    vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);
    return 0;
bad:
    free_counts();
    return fail(CB_E_GPU, "Vulkan could not allocate counted draw resources");
}

static int record_counted(const DrawSet *d, unsigned slot) {
    (void)d;
    VkDeviceSize offset = offsetof(CountWork, args) + slot * sizeof(VkDrawIndirectCommand);
    vkCmdDrawIndirect(pass, count_work.buffer, offset, 1, sizeof(VkDrawIndirectCommand));
    return 0;
}

static void encode_counts(VkCommandBuffer cmd, unsigned n) {
    CountWork input;
    memset(input.header, 0, sizeof input.header);
    input.header[0] = n;
    for (unsigned i = 0; i < n; i++) {
        CountRequest r = pending_counts[i].request;
        input.requests[i].first = r.first;
        input.requests[i].vertices = r.vertices;
        input.requests[i].limit = r.limit;
    }
    vkCmdUpdateBuffer(cmd, count_work.buffer, 0, sizeof input.header + n * sizeof input.requests[0], &input);
    /* Gather only the requested words, once per source. Even a source
     * larger than maxStorageBufferRange works without rebinding. */
    VkBufferCopy regions[COUNT_LIMIT];
    for (unsigned i = 0; i < n; i++) {
        Res *src = pending_counts[i].src;
        if (!src) continue;
        unsigned nr = 0;
        for (unsigned j = i; j < n; j++) if (pending_counts[j].src == src) {
            regions[nr++] = (VkBufferCopy){ 4 * pending_counts[j].request.word, offsetof(CountWork, counts) + 4 * j, 4 };
            pending_counts[j].src = NULL;
        }
        vkCmdCopyBuffer(cmd, src->buffer.buffer, count_work.buffer, nr, regions);
    }
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, count_pipe.variant[0]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, count_pipe.layout, 0, 1, &count_set, 0, NULL);
    vkCmdDispatch(cmd, (n + 63) / 64, 1, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}

static int draw_range(CbCtx *c, const DrawSet *d, int32_t first, int32_t count, int32_t base, int32_t first_instance, int32_t n) {
    int e = check_range(d, first, count, base, first_instance, n);
    if (e) return e;
    c->budget -= (int64_t)count * n / 4096 + 20;
    draws++;
    if (pass_bad) return 0;
    if (d->ib) vkCmdDrawIndexed(pass, (uint32_t)count, (uint32_t)n, (uint32_t)first, base, (uint32_t)first_instance);
    else vkCmdDraw(pass, (uint32_t)count, (uint32_t)n, (uint32_t)first, (uint32_t)first_instance);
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
    clipped = x1 == x0 || y1 == y0;
    vkCmdSetScissor(pass, 0, 1, &(VkRect2D){ {x0, y0}, {x1 - x0, y1 - y0} });
    return 0;
}

/* later draws of this pass are squeezed into this rectangle of the target */
static int g_viewport(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c;
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    if (x < 0 || y < 0 || w < 1 || h < 1 || (int64_t)x + w > pass_w || (int64_t)y + h > pass_h) return fail(CB_E_BOUNDS, "the viewport must lie inside the target");
    vkCmdSetViewport(pass, 0, 1, &(VkViewport){x, y, w, h, 0, 1});
    return 0;
}

/* closes the pass; `submit` 0 throws the work away */
static int end_pass(int submit) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open");
    in_pass = 0;
    unsigned n = ncounts;
    ncounts = 0;
    if (vkEndCommandBuffer(pass)) return fail(CB_E_GPU, "could not finish a Vulkan render pass");
    if (!submit) return 0;
    if (pass_bad) return fail(CB_E_GPU, "draw missing bindings, sampling its attachment or targeting an incompatible pass");
    VkCommandBuffer cmd = active->cmd;
    barrier(cmd);
    if (pass_copy) {
        VkImageSubresourceLayers layer = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        VkImageCopy copy = { .srcSubresource = layer, .dstSubresource = layer, .extent = { canvas_w, canvas_h, 1 } };
        vkCmdCopyImage(cmd, front.image, VK_IMAGE_LAYOUT_GENERAL, canvas.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        barrier(cmd);
    }
    /* The pass barrier above also orders prior indirect reads of the
     * shared scratch and all count writes, including late uploads. */
    if (n) encode_counts(cmd, n);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdExecuteCommands(cmd, 1, &pass);
    vkCmdEndRendering(cmd);
    if (pass_screen) {
        tick_drew = 1;
        carry = 0;
        floor_show_gpu(1);
    }
    return 0;
}

static int g_end(CbCtx *c) { c->budget -= 200; return end_pass(1); }

/* The attachments are read when the pass is recorded, in end_pass. */
static int g_forget(CbCtx *c, int32_t texture) {
    c->budget -= 20;
    if (!in_pass) return fail(CB_E_BUSY, "gpu_forget names a target of the open pass, and none is open");
    Res *r = get(texture, R_TEXTURE);
    for (int i = 0; r && i <= MAX_TARGETS; i++) if (pass_objects[i] == r) {
        if (!pass_smooth) attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        return 0;
    }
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
        if (bg->bind_pipeline != compute || bg->owner != p) return fail(CB_E_BADHANDLE, "this binding set was made for a different pipeline");
        if (!bind_whole(bg)) return fail(CB_E_BADHANDLE, STALE_SET);
    }
    c->budget -= (int64_t)x * y * z / 16 + 500;
    if (!bg && p->pipe->count) return fail(CB_E_GPU, "compute shader requires a binding set");
    if (!start_batch()) return fail(CB_E_BUSY, "GPU queue full");
    VkCommandBuffer cmd = active->cmd;
    barrier(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe->variant[0]);
    if (bg) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe->layout, 0, 1, &bg->bind, 0, NULL);
    vkCmdDispatch(cmd, x, y, z);
    computes++;
    return 0;
}

static int g_read_request(CbCtx *c, int32_t buffer) {
    NEED_GPU();
    Res *r = get(buffer, R_BUFFER);
    if (!r || r->usage != 4) return fail(CB_E_BADHANDLE, "only a GPU_STORAGE buffer can be read back");
    if (r->read_state == 1) return fail(CB_E_BUSY, "the last request for this buffer has not arrived yet");
    c->budget -= r->bytes / 64 + 100;
    if (!start_batch()) return fail(CB_E_BUSY, "GPU queue full");
    if (!r->cpu) r->cpu = malloc(r->bytes);
    if (!r->cpu) return fail(CB_E_NOMEM, "out of memory");
    if (!r->staging.buffer && !make_buffer(&r->staging, r->bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) {
        free_buffer(&r->staging);
        return fail(CB_E_GPU, "could not allocate readback buffer");
    }
    barrier(active->cmd);
    vkCmdCopyBuffer(active->cmd, r->buffer.buffer, r->staging.buffer, 1, &(VkBufferCopy){ .size = r->bytes });
    r->read_state = 1;
    r->next_read = active->reads;
    active->reads = r;
    return 0;
}

/* copies 4-byte elements from the last copy that arrived; returns how many */
static int32_t g_read(CbCtx *c, int32_t buffer, int32_t offset, CbSlice dst) {
    Res *r = state == 1 ? get(buffer, R_BUFFER) : NULL;
    if (!r || !r->have_cpu || offset < 0 || (offset & 3) || offset >= r->bytes) return 0;
    int64_t n = (r->bytes - offset) / 4;
    if (n > dst.n) n = dst.n;
    c->budget -= n / 16 + 1;
    memcpy(dst.p, r->cpu + offset, (size_t)n * 4);
    return (int32_t)n;
}

static int g_free(CbCtx *c, int32_t h) {
    (void)c;
    uint32_t idx = (uint32_t)h & 0xFFFF;
    if (h <= 0 || idx == 0 || res[idx].kind == R_FREE || res[idx].gen != (uint32_t)h >> 16) return fail(CB_E_BADHANDLE, "not a live GPU object");
    if (in_pass) return fail(CB_E_BUSY, "GPU objects cannot be freed while a pass is open");
    drop(res[idx].obj);
    return 0;
}

/* The frame drawn on the screen this tick is finished: it is set aside for the window. */
static void frame_over(void) {
    if (!submit_batch(tick_drew) || !tick_drew) return;
    tick_drew = 0;
    pthread_mutex_lock(&canvas_mu);
    if (surface_ok && front.image) {
        Image tmp = front;
        front = canvas;
        canvas = tmp;
        carry = !canvas_aa;
    }
    picture_ready = 1;
    pthread_mutex_unlock(&canvas_mu);
    frames_sent++;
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

static VkResult wait_last_batch(void) {
    Batch *last = &batches[(head + pending - 1) % MAX_BATCHES];
    return vkWaitForFences(dev, 1, &last->fence, VK_TRUE, 500000000);
}

/* After every tick: a pass left open (an Error on the way, usually) is thrown
 * away, a finished frame is set aside for the window, and whatever the GPU
 * has finished is noticed. `patient` waits for the GPU to catch up, which is
 * what stepping by hand wants: the same steps then always give the same
 * result. A running game only waits if it has filled the upload queue. */
void gpu_tick_end(int patient) {
    if (state != 1 || lost) return;
    if (in_pass) end_pass(0);
    /* A slow pipeline build can be followed by dozens of catch-up ticks.
     * They upload data but draw no frame. Submitting a fence per tick fills
     * the ring before the first frame retires, losing valid uploads. Append
     * them in order to the open command buffer while the queue is backed
     * up. Flush frames immediately. Manual steps first give the GPU
     * half a second to catch up, but can hit the same backlog on a slow
     * driver. A capture also submits the open batch itself. */
    if (!tick_drew && pending >= 2) {
        pump();
        if (lost) return;
        /* A cold driver can hold two frames for thousands of catch-up
         * ticks. Until a frame retires there is no new one to draw. Keep
         * its uploads together by size regardless of the tick rate. */
        int behind = frames_sent - frames_finished >= 2;
        if (pending >= 2 && active && !uploads_full() &&
            (behind || (active->stage_bytes < 16 * 1024 * 1024 && active->joined_ticks < 32)) &&
            (!patient || wait_last_batch() == VK_TIMEOUT)) {
            active->joined_ticks++;
            return;
        }
    }
    frame_over();
    if (patient && pending) wait_last_batch();
    pump();
}

const uint8_t *gpu_capture(int *w, int *h, int wait_ms, int *again) {
    /* A resize replaces the canvas. Older frames count, but none of
     * them is a picture of this image. */
    if (state != 1 || lost || in_pass || !picture_ready) return NULL;
    pump();
    if (!capture_state) {
        if (!start_batch()) return NULL;
        if (readback_w != canvas_w || readback_h != canvas_h) {
            free_buffer(&readback);
            readback_w = readback_h = 0;
            if (!make_buffer(&readback, (VkDeviceSize)canvas_w * canvas_h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return NULL;
            readback_w = canvas_w;
            readback_h = canvas_h;
        }
        VkImage latest = front.image ? front.image : canvas.image;
        VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { canvas_w, canvas_h, 1 } };
        barrier(active->cmd);
        vkCmdCopyImageToBuffer(active->cmd, latest, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1, &region);
        active->capture = capture_state = 1;
        capture_frame = frames_sent;
        if (!submit_batch(0)) return NULL;
    }
    if (wait_ms > 0 && capture_state == 1) {
        for (uint32_t i = 0; i < pending; i++) {
            Batch *b = &batches[(head + i) % MAX_BATCHES];
            if (b->capture) { vkWaitForFences(dev, 1, &b->fence, VK_TRUE, (uint64_t)wait_ms * 1000000); break; }
        }
    }
    pump();
    if (again && !lost) *again = capture_state == 1 || capture_frame != frames_sent;
    if (capture_state != 2) return NULL;
    capture_state = 0;
    if (readback_w != canvas_w || readback_h != canvas_h) return NULL;
    *w = readback_w;
    *h = readback_h;
    return readback.map;
}

#define NSEC_PER_SEC 1000000000ULL
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
static uint64_t movie_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * NSEC_PER_SEC + t.tv_nsec;
}
#include "movie_common.h"
#include "gpu_present_vk.h"
#include "movie_vk.h"

void gpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h) {
    pthread_mutex_lock(&canvas_mu);
    *w = show_canvas ? canvas_w : fbw;
    *h = show_canvas ? canvas_h : fbh;
    pthread_mutex_unlock(&canvas_mu);
}

/* Leave the old objects on the old device. Seed every slot with its last
 * generation, including previously freed slots and those from earlier upgrades. */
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
    if (cb_stage_problem()) buf_printf(b, "  shaders are compiled again at every start, for want of a cache directory: %s\n", cb_stage_problem());
#ifdef _WIN32
    buf_printf(b, "  adapter: %s, Vulkan %u.%u.%u (vendor %04x, device %04x)\n", props.deviceName,
               VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion),
               props.vendorID, props.deviceID);
    if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) buf_puts(b, "  rendering on the CPU\n");
    if (!swapchain_ok) buf_puts(b, "  no Vulkan swapchain support\n");
    else if (queue == present_queue) buf_puts(b, "  no separate Windows presentation queue\n");
    if (*rejected) buf_printf(b, "  skipped adapters:%s\n", rejected);
#endif
    if (surface_ok) {
        uint64_t shown = __atomic_load_n(&presents, __ATOMIC_RELAXED), skipped = __atomic_load_n(&present_skips, __ATOMIC_RELAXED),
                 errors = __atomic_load_n(&present_errors, __ATOMIC_RELAXED);
        buf_printf(b, "  shown straight from the GPU: %llu frames, %llu skipped, window %dx%d pixels%s\n", (unsigned long long)shown, (unsigned long long)skipped,
                   __atomic_load_n(&window_w, __ATOMIC_RELAXED), __atomic_load_n(&window_h, __ATOMIC_RELAXED),
                   errors ? xfmt(", %llu display errors", (unsigned long long)errors) : "");
#ifdef _WIN32
        if (shown) buf_printf(b, "  presentation mode: %s\n", mailbox ? "mailbox" : "FIFO");
#endif
    }
    pthread_mutex_lock(&recipe_mu);
    uint64_t ahead = warmed;
    double ahead_ms = warm_ms;
    pthread_mutex_unlock(&recipe_mu);
    if (ahead) buf_printf(b, "  %llu changed shader files were compiled ahead of their swap, in the background (%.0f ms in all)\n", (unsigned long long)ahead, ahead_ms);
    if (reused) buf_printf(b, "  %d prepared pipelines reused in ticks\n", reused);
    static const char *names[3] = { "shaders", "pipelines", "binding sets" };
    for (int k = 0; k < 3; k++)
        if (build_n[k])
            buf_printf(b, "  %-12s built %llu times inside a tick: %.1f ms on average, %.1f ms at worst, %.1f ms the last time\n", names[k],
                       (unsigned long long)build_n[k], build_sum[k] / (double)build_n[k], build_max[k], build_last[k]);
}

static void g_restart(void) {
    if (state != 1 || lost) return;
    if (in_pass) end_pass(0);
    for (uint32_t i = 1; i < res_top; i++) if (res[i].obj) drop(res[i].obj);
    int aa = canvas_aa;
    canvas_aa = 0;
    if (make_canvas(default_w, default_h)) canvas_aa = aa;
    tick_drew = 0;
    submit_batch(0);
    pump();
}

static void g_shutdown(void) {
    state = -1;
    pthread_mutex_lock(&warm_mu);
    stop_preparing();
    close_pipeline_cache();
    cb_stage_close();
    if (dev) {
        vkDeviceWaitIdle(dev);
        vk_present_shutdown();
        while (pending) {
            recycle(&batches[head]);
            head = (head + 1) % MAX_BATCHES;
            pending--;
        }
        if (active) recycle(active);
        for (int i = 0; i < MAX_BATCHES; i++) free_batch(&batches[i]);
        rest_spares(0);
        for (uint32_t i = 1; i < res_top; i++) if (res[i].obj) release(res[i].obj);
        while (retired) {
            Res *r = retired;
            retired = retired->next;
            release(r);
        }
        free_image(&canvas);
        free_image(&canvas_smooth);
        free_image(&canvas_depth);
        free_image(&front);
        free_buffer(&readback);
        if (count_set) free_counts();
        ncounts = 0;
        if (timestamps) vkDestroyQueryPool(dev, timestamps, NULL);
        timestamps = VK_NULL_HANDLE;
        vkDestroyDevice(dev, NULL);
        dev = VK_NULL_HANDLE;
    }
    if (inst) vkDestroyInstance(inst, NULL);
    inst = VK_NULL_HANDLE;
    pthread_mutex_unlock(&warm_mu);
}

#define GPU_NAME "vulkan"
#define GPU_CODE 3
#include "gpu_host.h"
