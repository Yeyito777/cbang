/* facts.c: what the emitter wants to know of a checked program to write less C. */
#include "cbang.h"
#include <string.h>

static int in_stmt(Stmt *s);
static int spends(Func *f);
static int loops_too;           /* a loop counts as well */

static int in_expr(Expr *e) {
    if (!e) return 0;
    if (e->kind == EX_NEW) return 1;
    if (e->kind == EX_CALL) {
        if (e->is_print || e->special == SP_PUSH || e->special == SP_RESIZE || e->special == SP_COPY || e->special == SP_FILL) return 1;
        if (e->bi && (e->bi->cfmt ? strstr(e->bi->cfmt, "c->") != NULL : strncmp(e->bi->host, "cb_", 3) != 0)) return 1;
        if (e->fn && spends(e->fn)) return 1;
    }
    for (int i = 0; i < e->nargs; i++) if (in_expr(e->args[i])) return 1;
    return in_expr(e->a) || in_expr(e->b) || in_expr(e->c);
}

static int in_stmt(Stmt *s) {
    if (!s) return 0;
    if (s->is_parallel || s->kind == ST_FREE || s->phase_pct) return 1;
    if (loops_too && (s->kind == ST_WHILE || s->kind == ST_FOR || s->kind == ST_FOREACH) && !s->is_unsafe) return 1;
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
