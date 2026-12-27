/* facts.c: what the emitter wants to know of a checked program to write less C. */
#include "cbang.h"
#include <string.h>

static int in_stmt(Stmt *s);
static int spends(Func *f);
static int loops_too;           /* a loop counts as well; 2: also one in unsafe code */

static int in_expr(Expr *e) {
    if (!e) return 0;
    if (e->kind == EX_NEW) return 1;
    if (e->kind == EX_CALL) {
        if (e->is_print || e->special == SP_PUSH || e->special == SP_RESIZE || e->special == SP_COPY || e->special == SP_FILL) return 1;
        if (e->bi && (e->bi->cfmt ? strstr(e->bi->cfmt, "c->") || strstr(e->bi->cfmt, "(c,") : strncmp(e->bi->host, "cb_", 3) != 0)) return 1;
        if (e->fn && spends(e->fn)) return 1;
    }
    for (int i = 0; i < e->nargs; i++) if (in_expr(e->args[i])) return 1;
    return in_expr(e->a) || in_expr(e->b) || in_expr(e->c);
}

static int in_stmt(Stmt *s) {
    if (!s) return 0;
    if (s->is_parallel || s->kind == ST_FREE || s->phase_pct) return 1;
    if (loops_too && (s->kind == ST_WHILE || s->kind == ST_FOR || s->kind == ST_FOREACH) && (!s->is_unsafe || loops_too == 2)) return 1;
    for (int i = 0; i < s->nbody; i++) if (in_stmt(s->body[i])) return 1;
    for (int i = 0; i < s->ninits; i++) if (in_expr(s->inits[i])) return 1;
    for (int i = 0; i < s->ncases; i++)
        for (int k = 0; k < s->cases[i]->nbody; k++) if (in_stmt(s->cases[i]->body[k])) return 1;
    return in_expr(s->e) || in_expr(s->lhs) || in_stmt(s->init) || in_stmt(s->step) || in_stmt(s->then) || in_stmt(s->els) || in_stmt(s->catch_block);
}

/* can a call of it change or read the budget? (one that calls itself does) */
static int spends(Func *f) {
    if (f->is_extern) return 0;
    if (!f->spends) {
        int was = loops_too;
        loops_too = 1;
        f->spends = f->recursive || in_stmt(f->body) ? 2 : 1;
        loops_too = was;
    }
    return f->spends == 2;
}

int cb_spends_only_rounds(Stmt *loop) { return !in_expr(loop->e) && !in_stmt(loop->step) && !in_stmt(loop->then); }

/* ---------- order ---------- */
/* can it have an effect, or see one that comes from outside of it? */
static int acts(const Expr *e) {
    if (!e) return 0;
    if (e->kind == EX_NEW || e->kind == EX_NEWMEM || e->kind == EX_RESIZE || e->kind == EX_CALLP) return 1;
    if (e->kind == EX_CALL && e->special != SP_LEN && e->special != SP_MIN && e->special != SP_MAX && e->special != SP_BITS && !(e->bi && e->bi->pure)) return 1;
    for (int i = 0; i < e->nargs; i++) if (acts(e->args[i])) return 1;
    return acts(e->a) || acts(e->b) || acts(e->c);
}
/* an array that is where it is whatever happens */
static int stays(const Expr *e) {
    while ((e->kind == EX_FIELD && !e->via_handle && !e->via_ptr) || (e->kind == EX_INDEX && e->static_ok)) e = e->a;
    return e->kind == EX_STR || (e->kind == EX_IDENT && e->ident_kind != ID_C && e->type && e->type->kind != TY_PTR);
}
/* C does not say which of a and b in a[b] comes first. Where it can matter the emitter writes a first, then b;
 * elsewhere it leaves C the choice, and the proofs do too. */
int cb_in_order(const Expr *e) { return !e->static_ok && ((acts(e->b) && !stays(e->a)) || (acts(e->a) && e->b->kind != EX_INT)); }

/* how many expressions and statements, not counting past `most` */
static int count_e(Expr *e, int most) {
    if (!e || most <= 0) return 0;
    int n = 1 + count_e(e->a, most) + count_e(e->b, most) + count_e(e->c, most);
    for (int i = 0; i < e->nargs; i++) n += count_e(e->args[i], most - n);
    return n;
}
static int count_s(Stmt *s, int most) {
    if (!s || most <= 0) return 0;
    int n = 1 + count_e(s->e, most) + count_e(s->lhs, most);
    n += count_s(s->init, most - n) + count_s(s->step, most - n) + count_s(s->then, most - n) + count_s(s->els, most - n) + count_s(s->catch_block, most - n);
    for (int i = 0; i < s->nbody; i++) n += count_s(s->body[i], most - n);
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) n += count_s(s->cases[i]->body[k], most - n);
    return n;
}
int cb_smaller(Stmt *s, int most) { return count_s(s, most) < most; }

/* is its round all that uses the budget in it? */
int cb_plain_loop(Stmt *loop) {
    int was = loops_too;
    loops_too = 2;
    int other = in_expr(loop->e) || in_stmt(loop->step) || in_stmt(loop->then);
    loops_too = was;
    return !other;
}

/* ---------- what a call may free, and whether anything may happen in it ---------- */
static Func *G;
static uint64_t *own;

/* A by-value struct argument must already have its value when the next
 * argument is evaluated. We can give the callee a local's address only
 * if no view or pointer to any part of it can change it, and the callee
 * only reads its own parameter. Assignments are statements, so a direct
 * assignment in the caller cannot intervene. */
static void no_borrow(Expr *e, int write) {
    while (e && (e->kind == EX_INDEX || e->kind == EX_FIELD)) e = e->a;
    if (e && e->kind == EX_IDENT && e->ident_kind == ID_VAR && (!write || e->var->is_param)) e->var->no_borrow = 1;
}

static void see_expr(Expr *e) {
    if (!e) return;
    if (e->kind == EX_VIEW || e->kind == EX_PART || e->kind == EX_ADDR) no_borrow(e->a, 0);
    see_expr(e->a); see_expr(e->b); see_expr(e->c);
    for (int i = 0; i < e->nargs; i++) see_expr(e->args[i]);
    if (e->kind == EX_CALLP || e->kind == EX_DEREF || e->via_ptr || (e->kind == EX_CALL && (e->special == SP_MACRO || (e->fn && e->fn->is_extern)))) G->wild = 1;
}
static void see_stmt(Stmt *s) {
    if (!s) return;
    if (s->kind == ST_BLOCK && s->is_unsafe) G->wild = 1;
    if (s->kind == ST_FREE && s->e->type && s->e->type->kind == TY_HANDLE) own[s->e->type->sd->index >> 6] |= 1ull << (s->e->type->sd->index & 63);
    if (s->lhs) no_borrow(s->lhs, 1);
    /* A parallel body already takes a copy under the same name. */
    for (int i = 0; i < s->ncaps; i++) s->caps[i]->no_borrow = 1;
    see_expr(s->e); see_expr(s->lhs); see_expr(s->range_end);
    see_stmt(s->init); see_stmt(s->step); see_stmt(s->then); see_stmt(s->els); see_stmt(s->catch_block);
    for (int i = 0; i < s->nbody; i++) see_stmt(s->body[i]);
    for (int i = 0; i < s->ninits; i++) see_expr(s->inits[i]);
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) see_stmt(s->cases[i]->body[k]);
}
void cb_facts(Program *p) {
    int words = p->nstructs / 64 + 1;
    for (int i = 0; i < p->nfuncs; i++) {
        G = p->funcs[i];
        G->frees = own = xalloc(sizeof *own * (size_t)words);
        if (G->is_extern || G->is_unsafe) G->wild = 1;
        see_stmt(G->body);
    }
    for (int changed = 1; changed;) {
        changed = 0;
        for (int i = 0; i < p->nfuncs; i++) {
            Func *f = p->funcs[i];
            for (int k = 0; k < f->ncallees; k++) {
                Func *g = f->callees[k];
                if (g->wild && !f->wild) f->wild = changed = 1;
                for (int w = 0; w < words && g->frees; w++)
                    if (g->frees[w] & ~f->frees[w]) { f->frees[w] |= g->frees[w]; changed = 1; }
            }
        }
    }
    /* Small structs can travel in registers. Leave C and unsafe code alone. */
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (f->is_export || f->wild) continue;
        for (int j = 0; j < f->nparams; j++) {
            Var *v = f->params[j];
            int64_t align;
            if (v->type->kind == TY_STRUCT && !v->no_borrow && !v->type->sd->c_key && cb_type_layout(v->type, &align) > 16) v->borrowed = 1;
        }
    }
}
