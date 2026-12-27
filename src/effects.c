/* effects.c: what every function reads and writes, and the rule that makes
 * `parallel` safe: two jobs may touch the same memory only if both just read.
 *
 * Memory is divided into regions: each global, each field of each pooled
 * struct, each pool's bookkeeping (changed by new and free), and each floor
 * device. Because C! has no pointers and no function values, the regions a
 * function can touch are known exactly from its text and its callees. Unsafe
 * code is the exception: what it does through a pointer, or in C, is not seen
 * here, and its author answers for it.
 *
 * A function's effects through a handle or view parameter are kept apart from
 * the rest, so that a call can be judged by what was passed: move(z) inside
 * `parallel for (Zombie@ z in Zombie)` writes only the job's own zombie. */
#include "cbang.h"

enum { DEV_SCREEN, DEV_RNG, DEV_AUDIO, DEV_GPU, DEV_FILES, DEV_WINDOW, DEV_NET, DEV_SOURCE, DEV_ISLAND, DEV_RESIZE, DEV_PTY, DEV_INPUT, DEV_CLIP, DEV_TERM, DEV_DECODER, DEV_OPUS, DEV_MIC, NDEV };
static const char *dev_names[NDEV] = { "the screen", "the random number generator", "the sound queue", "the GPU", "the data files", "the window", "the network", "the program's source", "an island queue", "a growable array's length", "a pty", "the input queue", "the clipboard", "the terminal", "a decoder", "an Opus coder", "the microphone" };

typedef struct { uint64_t *w; } Set;
struct Effects { Set r, w; Set *pr, *pw; int has_parallel; Func *next_in_scc; };

static Program *P;
static Func *F;
static int nreg, nwords, reg_view, reg_dev0;
static int *struct_base;        /* first region of each struct's fields; its pool bookkeeping follows them */
static int changed, report;

static Set set_new(void) { Set s; s.w = xalloc(sizeof(uint64_t) * (size_t)nwords); return s; }
static int set_has(Set s, int r) { return (s.w[r >> 6] >> (r & 63)) & 1; }
static void set_add(Set s, int r) {
    uint64_t bit = 1ULL << (r & 63);
    if (!(s.w[r >> 6] & bit)) { s.w[r >> 6] |= bit; changed = 1; }
}

/* a field's slot is set as the regions are laid out; the scans are for a field
 * that is not where its slot says */
static int global_region(Field *g) {
    if (g->slot >= 0 && g->slot < P->state->nfields && P->state->fields[g->slot] == g) return g->slot;
    for (int i = 0; i < P->state->nfields; i++)
        if (P->state->fields[i] == g) return i;
    return 0;
}
static int field_region(StructDecl *sd, Field *f) {
    if (f->slot >= 0 && f->slot < sd->nfields && sd->fields[f->slot] == f) return struct_base[sd->index] + f->slot;
    for (int i = 0; i < sd->nfields; i++)
        if (sd->fields[i] == f) return struct_base[sd->index] + i;
    return struct_base[sd->index];
}
static int pool_region(StructDecl *sd) { return struct_base[sd->index] + sd->nfields; }

static const char *region_name(int r) {
    if (r < P->state->nfields) return xfmt("the global '%s'", P->state->fields[r]->name);
    if (r == reg_view) return "an array passed in as a view";
    if (r >= reg_dev0) return dev_names[r - reg_dev0];
    for (int i = 0; i < P->nstructs; i++) {
        StructDecl *sd = P->structs[i];
        int base = struct_base[i];
        if (r < base || r > base + sd->nfields) continue;
        if (r == base + sd->nfields) return xfmt("the set of live %s objects (changed by new and free)", sd->name);
        return xfmt("%s.%s", sd->name, sd->fields[r - base]->name);
    }
    return "shared memory";
}

/* ---------- parallel bodies being walked ---------- */
enum { PAR_POOL = 1, PAR_RANGE, PAR_BLOCK };
enum { O_ABS, O_PARAM, O_OWN };
typedef struct { int kind; int param; Var *var; } Origin;

/* An index is stride * i + offset, with C!'s wrapping arithmetic. */
typedef struct { uint32_t stride, offset; int known; } Affine;
typedef struct { Var *var; Affine index; } Binding;
typedef struct { int32_t stride, lo, hi; } Span;

typedef struct {
    int kind;
    Stmt *s;
    Var *own;                   /* the loop variable */
    Set own_r, own_w, foreign_r, foreign_w;
    Loc *fr_loc, *fw_loc;       /* where each region was first touched from outside the job's own data */
    uint64_t distance;          /* maximum distance between two range jobs */
    Span *reads, *writes;       /* offsets used in each global */
    Binding *bindings;
    int nbindings, in_helper;
    int njobs, job;             /* PAR_BLOCK */
    Set *job_r, *job_w;
} ParCtx;
static ParCtx *pars[16];
static int npars;

/* Work modulo 2^32 throughout, including intermediate expressions that
 * overflow. Unknown input, narrowing conversions and nonlinear terms stay
 * unknown. The checker has already replaced named constants by literals. */
static Affine affine(ParCtx *c, Expr *e) {
    const Affine unknown = { 0 };
    if (!e || e->type->kind != TY_INT) return unknown;
    if (e->kind == EX_INT) return (Affine){ 0, (uint32_t)e->ival, 1 };
    if (e->kind == EX_IDENT && e->ident_kind == ID_VAR) {
        if (e->var == c->own) return (Affine){ 1, 0, 1 };
        for (int i = c->nbindings - 1; i >= 0; i--)
            if (c->bindings[i].var == e->var) return c->bindings[i].index;
    }
    if (e->kind == EX_CAST || e->kind == EX_TRY) return affine(c, e->a);
    if (e->kind == EX_UNARY && !strcmp(e->op, "-")) {
        Affine a = affine(c, e->a);
        return (Affine){ -a.stride, -a.offset, a.known };
    }
    if (e->kind != EX_BINARY) return unknown;
    Affine a = affine(c, e->a), b = affine(c, e->b);
    if (!a.known || !b.known) return unknown;
    if (!strcmp(e->op, "+")) return (Affine){ a.stride + b.stride, a.offset + b.offset, 1 };
    if (!strcmp(e->op, "-")) return (Affine){ a.stride - b.stride, a.offset - b.offset, 1 };
    if (!strcmp(e->op, "*") && !(a.stride && b.stride))
        return (Affine){ a.stride * b.offset + b.stride * a.offset, a.offset * b.offset, 1 };
    if (!strcmp(e->op, "<<") && !b.stride)
        return (Affine){ a.stride << (b.offset & 31), a.offset << (b.offset & 31), 1 };
    return unknown;
}

/* A job owns a band of offsets narrower than the stride. Two different
 * jobs' indexes then differ by at least |stride| - width, and by at most
 * distance * |stride| + width. Keep the latter below 2^32 so even wrapping
 * can't make the indexes equal. All products fit in uint64_t. */
static int include_span(ParCtx *c, Span *s, Span add) {
    if (s->stride && s->stride != add.stride) return 0;
    if (s->stride && s->lo < add.lo) add.lo = s->lo;
    if (s->stride && s->hi > add.hi) add.hi = s->hi;
    uint64_t stride = add.stride < 0 ? -(int64_t)add.stride : add.stride;
    uint64_t width = (int64_t)add.hi - add.lo;
    if (width >= stride || c->distance * stride + width > UINT32_MAX) return 0;
    *s = add;
    return 1;
}

static int own_index(ParCtx *c, int region, int write, Expr *index, Loc loc) {
    if (!report || !index) return 0;
    Affine a = affine(c, index);
    if (!a.known || !a.stride) return 0;
    if (!write && !set_has(c->foreign_r, region)) c->fr_loc[region] = loc;
    Span add = { (int32_t)a.stride, (int32_t)a.offset, (int32_t)a.offset };
    return include_span(c, &(write ? c->writes : c->reads)[region], add);
}

static void record(int region, int write, Origin o, Expr *index, Loc loc) {
    if (region < 0) return;
    if (report && npars && region == reg_dev0 + DEV_ISLAND)
        diag(loc, "island operations cannot run in parallel jobs");
    if (o.kind == O_PARAM) set_add(write ? F->fx->pw[o.param] : F->fx->pr[o.param], region);
    else set_add(write ? F->fx->w : F->fx->r, region);
    for (int i = 0; i < npars; i++) {
        ParCtx *c = pars[i];
        if (c->kind == PAR_BLOCK) {
            Set s = write ? c->job_w[c->job] : c->job_r[c->job];
            s.w[region >> 6] |= 1ULL << (region & 63);
            continue;
        }
        int own = c->kind == PAR_POOL ? (o.kind == O_OWN && o.var == c->own) : own_index(c, region, write, index, loc);
        Set s = own ? (write ? c->own_w : c->own_r) : (write ? c->foreign_w : c->foreign_r);
        if (!own && !set_has(s, region)) (write ? c->fw_loc : c->fr_loc)[region] = loc;
        s.w[region >> 6] |= 1ULL << (region & 63);
    }
}

static const Origin ABS = { O_ABS, 0, NULL };

static int set_any(Set s) {
    for (int i = 0; i < nwords; i++)
        if (s.w[i]) return 1;
    return 0;
}

/* record() for every region in a callee's set: word by word when no parallel
 * body is being walked (then a region only lands in this function's own sets),
 * else region by region, visiting only the regions present */
static void record_set(Set src, int write, Origin o, Loc loc) {
    if (!npars) {
        Set dst = o.kind == O_PARAM ? (write ? F->fx->pw[o.param] : F->fx->pr[o.param]) : (write ? F->fx->w : F->fx->r);
        for (int i = 0; i < nwords; i++) {
            uint64_t add = src.w[i] & ~dst.w[i];
            if (add) { dst.w[i] |= add; changed = 1; }
        }
        return;
    }
    for (int i = 0; i < nwords; i++)
        for (uint64_t bits = src.w[i]; bits; bits &= bits - 1)
            record(i * 64 + __builtin_ctzll(bits), write, o, NULL, loc);
}

/* how the object behind a handle expression is known to this function */
static Origin origin_of(Expr *b) {
    if (b->kind == EX_IDENT && b->ident_kind == ID_VAR) {
        Var *v = b->var;
        for (int i = 0; i < npars; i++)
            if (pars[i]->kind == PAR_POOL && pars[i]->own == v) return (Origin){ O_OWN, 0, v };
        if (v->is_param && !v->assigned && v->is_param <= F->nparams && F->params[v->is_param - 1] == v)
            return (Origin){ O_PARAM, v->is_param - 1, NULL };
    }
    return ABS;
}

static void fx_expr(Expr *e);
static void fx_stmt(Stmt *s);

enum { FX_READ = 1, FX_WRITE = 2 };

/* A view chosen by ?: or catch can name more than one place. Carry the
 * access down to each root. The innermost index we pass on the way is
 * the first index into the global. An index into a part is relative
 * to its start, so keep it only when the part starts at zero. */
static void fx_path(Expr *e, int access, Expr *index, Loc loc) {
    int region = -1;
    Origin o = ABS;
    switch (e->kind) {
    case EX_IDENT:
        if (e->ident_kind == ID_GLOBAL) region = global_region(e->field);
        else if (e->ident_kind == ID_VAR && e->type && e->type->kind == TY_SLICE) {
            Var *v = e->var;
            region = reg_view;
            index = NULL;
            if (v->is_param && v->is_param <= F->nparams && F->params[v->is_param - 1] == v) o = (Origin){ O_PARAM, v->is_param - 1, NULL };
        } else if (report && npars && (access & FX_WRITE) && e->ident_kind == ID_VAR) {
            /* A view of a captured struct's array is a view of the copy.
             * All jobs in a chunk would see changes made by earlier jobs. */
            Stmt *s = pars[npars - 1]->s;
            for (int i = 0; i < s->ncaps; i++)
                if (s->caps[i] == e->var)
                    diag(loc, "a parallel body cannot write to '%s' through a view: it is declared outside the job", e->var->name);
        }
        break;
    case EX_FIELD:
        if (e->via_ptr) { fx_expr(e->a); return; }        /* where a pointer goes is the author's word */
        if (!e->via_handle) { fx_path(e->a, access, index, loc); return; }
        fx_expr(e->a);
        record(pool_region(e->sd), 0, ABS, NULL, e->loc);      /* the liveness check */
        region = field_region(e->sd, e->field);
        index = NULL;
        o = origin_of(e->a);
        break;
    case EX_INDEX:
        if (e->a->type && e->a->type->kind == TY_PTR) fx_expr(e->a);
        else fx_path(e->a, access, e->b, loc);
        fx_expr(e->b);
        return;
    case EX_PART:
        if (e->b && (e->b->kind != EX_INT || e->b->ival != 0)) index = NULL;
        fx_path(e->a, access, index, loc);
        fx_expr(e->b);
        fx_expr(e->c);
        return;
    case EX_VIEW:
        fx_path(e->a, access, index, loc);
        return;
    case EX_TRY: case EX_CATCH: case EX_COND:
        if (e->type->kind == TY_SLICE) {
            if (e->kind == EX_COND) fx_expr(e->a);
            else fx_path(e->a, access, index, loc);
            if (e->b) fx_path(e->b, access, index, loc);
            if (e->c) fx_path(e->c, access, index, loc);
            return;
        }
        /* fall through */
    default:
        fx_expr(e);
        return;
    }
    if (access & FX_READ) record(region, 0, o, index, loc);
    if (access & FX_WRITE) record(region, 1, o, index, loc);
}

static void touch(Expr *e, int write) {
    fx_path(e, write ? FX_WRITE : FX_READ, NULL, e->loc);
}

static int device_of(const char *name, int *write) {
    *write = 1;
    if (!strcmp(name, "clear") || !strcmp(name, "pixel") || !strcmp(name, "rect") || !strcmp(name, "blit")) return DEV_SCREEN;
    if (!strcmp(name, "rand")) return DEV_RNG;
    if (!strcmp(name, "window_is_fullscreen")) { *write = 0; return DEV_WINDOW; }
    if (!strcmp(name, "window_fullscreen") || !strcmp(name, "mouse_capture") || !strcmp(name, "mouse_show") || !strcmp(name, "window_title") || !strcmp(name, "mouse_shape") || !strcmp(name, "window_attention") ||
        !strcmp(name, "window_show") || !strcmp(name, "window_opacity") || !strcmp(name, "window_steps") || !strcmp(name, "window_resize") || !strcmp(name, "window_move") || !strcmp(name, "window_resizable") || !strcmp(name, "window_min_size") ||
        !strcmp(name, "window_class") || !strcmp(name, "window_text_area") || !strcmp(name, "option_is_alt") || !strcmp(name, "exit_status") ||
        !strncmp(name, "prop_", 5) || !strncmp(name, "tick_wait", 9)) return DEV_WINDOW;
    if (!strncmp(name, "pty_", 4)) return DEV_PTY;
    if (!strcmp(name, "term_read") || !strcmp(name, "term_write") || !strcmp(name, "term_queued") || !strcmp(name, "term_at_end") || !strcmp(name, "term_suspend")) return DEV_TERM;
    if (!strncmp(name, "decoder_", 8)) return DEV_DECODER;
    if (!strncmp(name, "opus_", 5)) return DEV_OPUS;
    if (!strncmp(name, "mic_", 4)) return DEV_MIC;
    if (!strcmp(name, "input_next")) return DEV_INPUT;
    if (!strncmp(name, "clip_", 5)) return DEV_CLIP;
    if (!strcmp(name, "audio_push") || !strcmp(name, "audio_unqueue") || !strcmp(name, "audio_name")) return DEV_AUDIO;
    if (!strcmp(name, "audio_queued") || !strcmp(name, "audio_delay_us")) { *write = 0; return DEV_AUDIO; }
    if (!strncmp(name, "file_write", 10) || !strcmp(name, "file_save_later") || !strcmp(name, "file_remove") ||
        !strcmp(name, "file_lock") || !strcmp(name, "file_unlock") ||
        !strcmp(name, "file_lock_at") || !strcmp(name, "file_unlock_at")) return DEV_FILES;
    if (!strcmp(name, "file_read") || !strcmp(name, "file_size") || !strcmp(name, "file_space") || !strcmp(name, "file_names") || !strncmp(name, "disk_", 5)) { *write = 0; return DEV_FILES; }
    if (!strncmp(name, "net_", 4) || !strncmp(name, "udp_", 4) || !strncmp(name, "tcp_", 4) || !strcmp(name, "local_connect") || !strcmp(name, "local_listen")) return DEV_NET;
    if (!strncmp(name, "island_", 7)) return DEV_ISLAND;
    if (!strncmp(name, "source_", 7)) return DEV_SOURCE;
    if (!strncmp(name, "cuda_", 5)) return DEV_GPU;
    if (!strncmp(name, "gpu_", 4) && strcmp(name, "gpu_ok") && strcmp(name, "gpu_width") && strcmp(name, "gpu_height")) return DEV_GPU;
    return -1;
}

/* Check one level of ordinary helper calls with the job's integer
 * arguments bound. Deeper calls use the usual conservative effects, as do
 * functions with their own parallel statements or reference parameters. */
static int check_range_call(Expr *e) {
    Func *g = e->fn;
    if (!report || npars != 1 || pars[0]->kind != PAR_RANGE || pars[0]->in_helper ||
        g->fx->has_parallel || g->recursive) return 0;
    ParCtx *c = pars[0];
    for (int i = 0; i < g->nparams; i++) {
        int kind = g->params[i]->type->kind;
        if (kind == TY_HANDLE || kind == TY_SLICE) return 0;
    }
    int mark = c->nbindings;
    for (int i = 0; i < g->nparams; i++) {
        Var *v = g->params[i];
        if (v->type->kind != TY_INT || v->assigned) continue;
        Binding b = { v, affine(c, e->args[i]) };
        if (b.index.known && b.index.stride) PUSH(c->bindings, c->nbindings, b);
    }
    if (mark == c->nbindings) return 0;
    Func *caller = F;
    F = g;
    c->in_helper = 1;
    fx_stmt(g->body);
    c->in_helper = 0;
    c->nbindings = mark;
    F = caller;
    return 1;
}

static void fx_call(Expr *e) {
    if (e->is_print) {
        for (int i = 0; i < e->nargs; i++)
            if (e->args[i]->kind != EX_STR) {
                if (e->args[i]->type && e->args[i]->type->kind == TY_SLICE) touch(e->args[i], 0);
                else fx_expr(e->args[i]);
            }
        return;
    }
    if (e->is_alive) {
        fx_expr(e->args[0]);
        if (e->args[0]->type && e->args[0]->type->kind == TY_HANDLE) record(pool_region(e->args[0]->type->sd), 0, ABS, NULL, e->loc);
        return;
    }
    if (e->special == SP_PUSH || e->special == SP_RESIZE) {
        fx_expr(e->args[1]);
        touch(e->args[0], 1);
        record(reg_dev0 + DEV_RESIZE, 1, ABS, NULL, e->loc);
        return;
    }
    if (e->special == SP_LEN) {
        /* The length is shared, but writing an element never changes it. */
        if (e->args[0]->type->kind == TY_VECTOR) record(reg_dev0 + DEV_RESIZE, 0, ABS, NULL, e->loc);
        else fx_path(e->args[0], 0, NULL, e->loc);
        return;
    }
    if (e->special == SP_COPY || e->special == SP_FILL) {
        for (int i = 2; i < e->nargs; i++) fx_expr(e->args[i]);
        if (e->special == SP_COPY) touch(e->args[1], 0); else fx_expr(e->args[1]);
        touch(e->args[0], 1);
        return;
    }
    if (e->sd && !e->fn && !e->bi) { record(pool_region(e->sd), 0, ABS, NULL, e->loc); return; }       /* count(T) */
    if (e->bi) {
        const char *sig = e->bi->sig;
        for (int i = 0; i < e->nargs && sig[i + 1]; i++) {
            char k = sig[i + 1];
            if (k == 'S' || k == 'G' || k == 'J') touch(e->args[i], 1);
            else if (k == 's' || k == 'F' || k == 'I') touch(e->args[i], 0);
            else if (k != 'W') fx_expr(e->args[i]);
        }
        int write, dev = device_of(e->bi->name, &write);
        if (dev >= 0) record(reg_dev0 + dev, write, ABS, NULL, e->loc);
        return;
    }
    Func *g = e->fn;
    if (!g || !g->fx) {             /* or C's own */
        for (int i = 0; i < e->nargs; i++) fx_expr(e->args[i]);
        return;
    }
    for (int i = 0; i < e->nargs && i < g->nparams; i++) {
        Type *pt = g->params[i]->type;
        Expr *a = e->args[i];
        if (pt->kind == TY_SLICE) {
            int access = set_any(g->fx->pr[i]) ? FX_READ : 0;
            if (set_any(g->fx->pw[i])) access |= FX_WRITE;
            fx_path(a, access, NULL, a->loc);
        } else if (pt->kind == TY_HANDLE) {
            fx_expr(a);
            Origin o = origin_of(a);
            record_set(g->fx->pr[i], 0, o, a->loc);
            record_set(g->fx->pw[i], 1, o, a->loc);
        } else fx_expr(a);
    }
    for (int i = g->nparams; i < e->nargs; i++) fx_expr(e->args[i]);
    if (check_range_call(e)) return;
    record_set(g->fx->r, 0, ABS, e->loc);
    record_set(g->fx->w, 1, ABS, e->loc);
}

static void fx_expr(Expr *e) {
    if (!e) return;
    switch (e->kind) {
    case EX_IDENT: case EX_FIELD: case EX_INDEX: touch(e, 0); break;
    case EX_VIEW: case EX_ADDR: fx_path(e->a, 0, NULL, e->loc); break;
    case EX_PART: fx_path(e, 0, NULL, e->loc); break;
    case EX_DEREF: case EX_NEWMEM: fx_expr(e->a); break;
    case EX_RESIZE: for (int i = 0; i < 3; i++) fx_expr(e->args[i]); break;
    case EX_CALL: fx_call(e); break;
    case EX_CALLP: fx_expr(e->a); for (int i = 0; i < e->nargs; i++) fx_expr(e->args[i]); break;
    case EX_UNARY: case EX_CAST: case EX_TRY: fx_expr(e->a); break;
    case EX_BINARY: case EX_CATCH: fx_expr(e->a); fx_expr(e->b); break;
    case EX_COND: fx_expr(e->a); fx_expr(e->b); fx_expr(e->c); break;
    case EX_NEW: record(pool_region(e->sd), 1, ABS, NULL, e->loc); break;
    default: break;
    }
}

static ParCtx *push_par(int kind, Stmt *s, Var *own) {
    ParCtx *c = xalloc(sizeof *c);
    c->kind = kind;
    c->s = s;
    c->own = own;
    c->own_r = set_new(); c->own_w = set_new(); c->foreign_r = set_new(); c->foreign_w = set_new();
    c->fr_loc = xalloc(sizeof(Loc) * (size_t)nreg);
    c->fw_loc = xalloc(sizeof(Loc) * (size_t)nreg);
    if (report && kind == PAR_RANGE) {
        c->reads = xalloc(sizeof(Span) * (size_t)P->state->nfields);
        c->writes = xalloc(sizeof(Span) * (size_t)P->state->nfields);
        Affine start = affine(c, s->init->e), end = affine(c, s->range_end);
        int64_t lo = start.known && !start.stride ? (int32_t)start.offset : INT32_MIN;
        int64_t hi = end.known && !end.stride ? (int32_t)end.offset : INT32_MAX;
        c->distance = hi > lo ? hi - lo - 1 : 0;
    }
    pars[npars++] = c;
    return c;
}

static void finish_loop(ParCtx *c) {
    npars--;
    if (!report) return;
    const char *mine = c->kind == PAR_POOL ? xfmt("its own object (through '%s')", c->own->name)
                                           : xfmt("disjoint elements of a global array indexed by '%s'", c->own->name);
    for (int r = 0; r < nreg; r++) {
        if (c->kind == PAR_RANGE && set_has(c->own_r, r) && set_has(c->own_w, r) &&
            !include_span(c, &c->writes[r], c->reads[r])) set_add(c->foreign_r, r);
        if (set_has(c->foreign_w, r))
            diag(c->fw_loc[r], "in a parallel for, a job may write only %s and its own locals; this writes %s, which every job shares", mine, region_name(r));
        else if (set_has(c->foreign_r, r) && set_has(c->own_w, r))
            diag(c->fr_loc[r], "this reads %s outside the job's own data while the other jobs are writing theirs", region_name(r));
    }
}

static void fx_stmt(Stmt *s) {
    if (!s) return;
    if (s->is_parallel) F->fx->has_parallel = 1;
    switch (s->kind) {
    case ST_BLOCK:
        if (s->is_parallel && npars < 16) {
            ParCtx *c = push_par(PAR_BLOCK, s, NULL);
            c->njobs = s->nbody;
            c->job_r = xalloc(sizeof(Set) * (size_t)s->nbody);
            c->job_w = xalloc(sizeof(Set) * (size_t)s->nbody);
            for (int i = 0; i < s->nbody; i++) {
                c->job_r[i] = set_new();
                c->job_w[i] = set_new();
                c->job = i;
                fx_stmt(s->body[i]);
                if (report && set_has(c->job_w[i], reg_dev0 + DEV_RESIZE))
                    diag(s->body[i]->loc, "a parallel job cannot push or resize a growable array");
            }
            npars--;
            for (int i = 0; report && i < s->nbody; i++)
                for (int j = i + 1; j < s->nbody; j++)
                    for (int r = 0; r < nreg; r++) {
                        int wi = set_has(c->job_w[i], r), wj = set_has(c->job_w[j], r);
                        if ((wi && (wj || set_has(c->job_r[j], r))) || (wj && set_has(c->job_r[i], r))) {
                            diag(s->body[j]->loc, "jobs %d and %d of this parallel block both use %s and at least one writes it, so they cannot run at the same time",
                                 i + 1, j + 1, region_name(r));
                            break;
                        }
                    }
            break;
        }
        for (int i = 0; i < s->nbody; i++) fx_stmt(s->body[i]);
        break;
    case ST_DECL:
        fx_expr(s->e);
        if (report && s->e && !s->var->assigned && !s->var->readonly && s->var->type->kind == TY_INT) {
            for (int i = 0; i < npars; i++) {
                ParCtx *c = pars[i];
                if (c->kind != PAR_RANGE) continue;
                Binding b = { s->var, affine(c, s->e) };
                if (b.index.known) PUSH(c->bindings, c->nbindings, b);
            }
        }
        for (int i = 0; i < s->ninits; i++) fx_expr(s->inits[i]);
        break;
    case ST_ASSIGN:
        fx_expr(s->e);
        if (strcmp(s->op, "=")) touch(s->lhs, 0);
        touch(s->lhs, 1);
        break;
    case ST_EXPR: case ST_RETURN: case ST_FAIL: fx_expr(s->e); break;
    case ST_IF: fx_expr(s->e); fx_stmt(s->then); fx_stmt(s->els); break;
    case ST_WHILE: fx_expr(s->e); fx_stmt(s->then); break;
    case ST_FOR:
        fx_stmt(s->init);
        fx_expr(s->e);
        if (s->is_parallel && npars < 16 && s->init) {
            ParCtx *c = push_par(PAR_RANGE, s, s->init->var);
            fx_stmt(s->then);
            finish_loop(c);
        } else {
            fx_stmt(s->step);
            fx_stmt(s->then);
        }
        break;
    case ST_FOREACH:
        if (!s->pool_sd) break;
        record(pool_region(s->pool_sd), 0, ABS, NULL, s->loc);
        if (s->is_parallel && npars < 16) {
            ParCtx *c = push_par(PAR_POOL, s, s->var);
            fx_stmt(s->then);
            finish_loop(c);
        } else fx_stmt(s->then);
        break;
    case ST_FREE:
        fx_expr(s->e);
        if (s->e->type && s->e->type->kind == TY_HANDLE) record(pool_region(s->e->type->sd), 1, ABS, NULL, s->loc);
        break;
    case ST_SWITCH:
        fx_expr(s->e);
        for (int i = 0; i < s->ncases; i++)
            for (int k = 0; k < s->cases[i]->nbody; k++) fx_stmt(s->cases[i]->body[k]);
        break;
    default: break;
    }
    for (int i = 0; i < s->nprotected; i++) {
        touch(s->protected_globals[i], 0);
        touch(s->protected_globals[i], 1);
    }
    if (s->catch_block) fx_stmt(s->catch_block);
}

/* A function that C may call on any thread, at any time, has only what it is
 * given: nothing of the program's memory and none of the floor's devices, for
 * the program's own thread may be at them. */
static Func *does(Func *f, int r, int depth) {          /* the one it is in, for the person */
    for (int i = 0; i < f->ncallees && depth < 32; i++)
        if (f->callees[i] != f && f->callees[i]->fx && (set_has(f->callees[i]->fx->r, r) || set_has(f->callees[i]->fx->w, r))) return does(f->callees[i], r, depth + 1);
    return f;
}
static void any_thread(Func *f) {
    if (f->fx->has_parallel) diag(f->loc, "%s is a job of its own already, on any thread: it cannot use parallel", f->name);
    for (int r = 0; r < nreg; r++) {
        if (r == reg_view || (!set_has(f->fx->r, r) && !set_has(f->fx->w, r))) continue;
        Func *g = does(f, r, 0);
        diag(f->loc, "C may call %s on any thread, so it cannot use %s%s; say `main export` if only the program's own thread calls it", f->name, region_name(r), g == f ? "" : xfmt(" (in %s)", g->name));
        return;
    }
}

int cb_writes_global(Func *f, const void *global) { return !f->fx || set_has(f->fx->w, global_region((Field *)global)); }
int cb_writes(Func *f) {
    if (!f->fx || set_any(f->fx->w)) return 1;
    for (int i = 0; i < f->nparams; i++) if (f->fx->pw[i].w && set_any(f->fx->pw[i])) return 1;     /* only handles and views have one */
    return 0;
}

void cb_effects(Program *p) {
    P = p;
    struct_base = xalloc(sizeof(int) * (size_t)(p->nstructs + 1));
    nreg = p->state->nfields;
    for (int i = 0; i < p->state->nfields; i++) p->state->fields[i]->slot = i;
    for (int i = 0; i < p->nstructs; i++) {
        for (int k = 0; k < p->structs[i]->nfields; k++) p->structs[i]->fields[k]->slot = k;
        struct_base[i] = nreg;
        nreg += p->structs[i]->nfields + 1;
    }
    reg_view = nreg++;
    reg_dev0 = nreg;
    nreg += NDEV;
    nwords = (nreg + 63) / 64;
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        f->fx = xalloc(sizeof *f->fx);
        f->fx->r = set_new();
        f->fx->w = set_new();
        f->fx->pr = xalloc(sizeof(Set) * (size_t)(f->nparams + 1));
        f->fx->pw = xalloc(sizeof(Set) * (size_t)(f->nparams + 1));
        /* Only handles and views can carry effects through a parameter. */
        for (int k = 0; k < f->nparams; k++) {
            int kind = f->params[k]->type->kind;
            if (kind != TY_HANDLE && kind != TY_SLICE) continue;
            f->fx->pr[k] = set_new();
            f->fx->pw[k] = set_new();
        }
    }
    /* Tarjan numbers callees before their callers (check.c). Only calls
     * within a recursive component can therefore see unfinished effects.
     * These sets only grow, so repeat just that component until stable. */
    Func **heads = xalloc(sizeof *heads * (size_t)p->nscc);
    for (int i = p->nfuncs - 1; i >= 0; i--) {
        Func *f = p->funcs[i];
        f->fx->next_in_scc = heads[f->scc];
        heads[f->scc] = f;
    }
    report = 0;
    for (int i = 0; i < p->nscc; i++) {
        do {
            changed = 0;
            for (F = heads[i]; F; F = F->fx->next_in_scc) {
                npars = 0;
                fx_stmt(F->body);
            }
        } while (changed && heads[i]->recursive);
    }
    free(heads);
    report = 1;
    for (int i = 0; i < p->nfuncs; i++) {
        F = p->funcs[i];
        if (!F->fx->has_parallel) continue;
        npars = 0;
        fx_stmt(F->body);
    }
    F = NULL;
    for (int i = 0; i < p->nfuncs; i++) if (p->funcs[i]->is_export && !p->funcs[i]->is_main) any_thread(p->funcs[i]);
}
