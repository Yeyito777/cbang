typedef struct { Res *p, *vb, *nb, *ib; } DrawSet;

static int draw_buffers(int32_t pipeline, int32_t vertices, int32_t instances, int32_t indices, int indexed, DrawSet *d) {
    if (!in_pass) return fail(CB_E_BUSY, "no pass is open; call gpu_begin first");
    Res *p = get(pipeline, R_PIPELINE);
    if (!p) return fail(CB_E_BADHANDLE, "not a live render pipeline");
    memset(d, 0, sizeof *d);
    d->p = p;
    if (p->vstride) {
        d->vb = get(vertices, R_BUFFER);
        if (!d->vb || (d->vb->usage != 1 && d->vb->usage != 4)) return fail(CB_E_BADHANDLE, "this pipeline needs a GPU_VERTEX (or GPU_STORAGE) buffer of vertices");
    }
    if (p->istride) {
        d->nb = get(instances, R_BUFFER);
        if (!d->nb || (d->nb->usage != 1 && d->nb->usage != 4)) return fail(CB_E_BADHANDLE, "this pipeline needs a GPU_VERTEX (or GPU_STORAGE) buffer of instances");
    }
    if (indexed) {
        d->ib = get(indices, R_BUFFER);
        if (!d->ib || d->ib->usage != 2) return fail(CB_E_BADHANDLE, "an indexed draw needs a GPU_INDEX buffer");
    }
    return 0;
}

static int bind_draw(int32_t pipeline, int32_t bindings, const DrawSet *d);

static int draw_setup(int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t indices, int indexed, DrawSet *d) {
    int e = draw_buffers(pipeline, vertices, instances, indices, indexed, d);
    return e ? e : bind_draw(pipeline, bindings, d);
}

/* one range: `count` vertices (or indices) from `first`, drawn `n` times starting at instance `first_instance`.
 * base: added to every index, so one index buffer can serve many meshes. */
static int check_range(const DrawSet *d, int32_t first, int32_t count, int32_t base, int32_t first_instance, int32_t n) {
    if (first < 0 || count < 0 || count > MAX_DRAW_COUNT || n < 1 || n > MAX_DRAW_COUNT || first_instance < 0 || base < 0)
        return fail(CB_E_BOUNDS, "the draw range is out of bounds");
    if (d->nb && ((int64_t)first_instance + n) * d->p->istride > d->nb->bytes) return fail(CB_E_BOUNDS, "the draw reads past the end of the instance buffer");
    if (d->ib) {
        if (((int64_t)first + count) * 4 > d->ib->bytes) return fail(CB_E_BOUNDS, "the draw reads past the end of the index buffer");
        if (d->vb && (int64_t)base * d->p->vstride >= d->vb->bytes && count) return fail(CB_E_BOUNDS, "the draw starts past the end of the vertex buffer");
    } else if (d->vb && ((int64_t)first + count) * d->p->vstride > d->vb->bytes) {
        return fail(CB_E_BOUNDS, "the draw reads past the end of the vertex buffer");
    }
    return 0;
}

/* Only the instance count can come from the device. The floor validates
 * and charges the entire possible draw. Source objects cannot be freed
 * in an open pass, and their handles are never looked up after gpu_end. */
enum { COUNT_LIMIT = 128 };
typedef struct {
    uint32_t first, vertices, limit, word, slot;
} CountRequest;

static struct { Res *src; CountRequest request; } pending_counts[COUNT_LIMIT];
static unsigned ncounts;

static int prepare_counts(void);
static void record_counted(const DrawSet *d, unsigned slot);

static int g_draw_counted(CbCtx *c, int32_t p, int32_t b, int32_t v, int32_t inst, int32_t first,
                          int32_t count, int32_t limit, int32_t storage, int32_t offset) {
    c->budget -= 100;
    DrawSet d;
    /* Reject bad count requests before binding. In particular a rejected
     * draw must not mark a Vulkan storage buffer as used for vertex input. */
    int e = draw_buffers(p, v, inst, 0, 0, &d);
    if (e) return e;
    Res *src = get(storage, R_BUFFER);
    if (!src || src->usage != 4) return fail(CB_E_BADHANDLE,"the instance count needs a live GPU_STORAGE buffer");
    if (offset < 0 || (offset & 3) || (int64_t)offset + 4 > src->bytes)
        return fail(CB_E_BOUNDS,"the instance count needs an aligned word inside the buffer");
    e = check_range(&d, first, count, 0, 0, limit);
    if (e) return e;
    int64_t cost = (int64_t)count * limit / 4096 + 20;
    if (c->budget < cost) return CB_E_BUDGET;
    c->budget -= cost;
    if (ncounts == COUNT_LIMIT && !pass_bad && !clipped && count)
        return fail(CB_E_TOOMANY,"too many counted draws in one pass");
    e = bind_draw(p, b, &d);
    if (e || pass_bad || clipped || !count) return e;
    if (!ncounts && (e = prepare_counts())) return e;
    unsigned slot = ncounts++;
    pending_counts[slot].src = src;
    pending_counts[slot].request = (CountRequest){first, count, limit, offset / 4, slot};
    record_counted(&d, slot);
    draws++;
    return 0;
}
