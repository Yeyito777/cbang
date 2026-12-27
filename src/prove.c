/* prove.c: which checks can never fail, so that the emitter leaves them out.
 * Only for a program that says `use proofs;`.
 *
 * Each function is walked once more, as it would run, with what is known of its
 * integers in place of their values. An integer is a sum of symbols and a
 * constant, exact, never wrapped; a symbol stands for one value that does not
 * change, and has a least and a greatest value. What a passed test or a passed
 * check says of the symbols is a fact, `sum <= 0`, and stays true for as long
 * as the walk is on the path it was learnt on. An index is proven if
 * `-index <= 0` and `index - length + 1 <= 0` follow from the facts.
 *
 * At the head of a loop everything the loop writes gets a new symbol. What is
 * assumed of it there (its range, that it does not pass a bound, that it has
 * grown by the same amount in every round) is checked where the round ends, and
 * the loop walked again with less assumed until it holds. The marks of the
 * last walk stand.
 *
 * Whatever is not understood is a fresh symbol that can be anything of its
 * type. Memory that others can write (globals, what a reference refers to) is
 * forgotten wherever they might. */
#include "cbang.h"
#include <setjmp.h>
#include <string.h>

typedef __int128 I;
#define BIG ((I)1 << 90)
enum { TERMS = 5 };
typedef struct { int n, s[TERMS]; int64_t k[TERMS]; I c; } Lin;       /* n < 0: nothing is known */
typedef Span128 Range;

/* ---------- memory for one function's walk ---------- */
typedef struct Chunk { struct Chunk *next; size_t used, size, total; } Chunk;
static Chunk *chunks;                       /* the newest first; the oldest is kept for the next function */
static jmp_buf give_up;
enum { HEAD = 48, CHUNK = 1 << 18, MOST = 1 << 26 };
static void *mem(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!chunks || chunks->used + n > chunks->size) {
        size_t size = n > CHUNK ? n : CHUNK, total = chunks ? chunks->total + size : 0;
        if (total > MOST) longjmp(give_up, 1);
        Chunk *c = malloc(HEAD + size);
        if (!c) abort();
        *c = (Chunk){ chunks, 0, size, total };
        chunks = c;
    }
    void *p = (char *)chunks + HEAD + chunks->used;
    chunks->used += n;
    return p;
}
static void mem_reset(void) {
    while (chunks && chunks->next) { Chunk *c = chunks; chunks = c->next; free(c); }
    if (chunks) chunks->used = 0;
}

/* ---------- state ---------- */
enum { P_LOCAL, P_GLOBAL, P_REF, P_VECLEN, P_LEN, P_ALIVE };
enum { DEEP = 4 };
typedef struct { int cls, depth; const void *root; Field *path[DEEP]; Type *type; } Place;
typedef struct { Var *v; I lo, hi; } Row;                             /* a local array and what its elements can be */
typedef struct { int dead, nd; Lin *env, val, *d; } State;
typedef struct { State *s; int n, cap; } States;
typedef struct { int mark; States brk, cont; } Loop;
typedef struct { Stmt *s; signed char *mode; Range *r; int seen; } Hint;
typedef struct { int s; Range was; } Trail;

static Func *F;
static Range given;                                                 /* what F gives back as far as it has been walked: nothing to rely on in it */
static long work, work_max;

static Range *sym; static int nsym, csym;
static Lin *fact; static int nfact, cfact;
static Trail *trail; static int ntrail, ctrail;
static int *mark_trail, cmark;                                       /* the trail's length when each fact came */
static Place *place; static int nplace, cplace;
static Row *row; static int nrow, crow, rows_grew, row_round;
static Var **known; static int nknown, cknown;                       /* locals whose address is taken: not tracked */
static I *limit; static int nlimit, climit;                          /* constants of the function */
static Hint *hint; static int nhint, chint;
static Lin *env;
static int dead, in_parallel, nloop;
static Loop loop[128];
static Expr **marked; static int nmarked, cmarked;
static Stmt **smarked; static int nsmarked, csmarked;

#define ADD(a, n, c, v) do { if ((n) == (c)) { (c) = (c) ? (c) * 2 : 64; (a) = realloc((a), sizeof *(a) * (size_t)(c)); if (!(a)) abort(); } (a)[(n)++] = (v); } while (0)

static void step(void) { if (++work > work_max) longjmp(give_up, 1); }

static const Lin NONE = { .n = -1 };
static Lin num(I c) { Lin l = { .c = c }; return l; }
static Lin of_sym(int s) { Lin l = { .n = 1, .s = { s }, .k = { 1 } }; return l; }
static Lin fresh(I lo, I hi) {
    if (lo == hi) return num(lo);
    const I most = (I)1 << 64;                      /* it stands for a number of some type; a sum of ranges can be wider */
    Range r = { lo < -most ? -most : lo, hi > most ? most : hi };
    ADD(sym, nsym, csym, r);
    return of_sym(nsym - 1);
}

/* a + k * b */
static Lin plus(Lin a, Lin b, I k) {
    if (a.n < 0 || b.n < 0) return NONE;
    for (int i = 0; i < b.n; i++) {
        I add = (I)b.k[i] * k;
        int j = 0;
        while (j < a.n && a.s[j] != b.s[i]) j++;
        if (j == a.n) {
            if (a.n == TERMS) return NONE;
            a.s[a.n] = b.s[i];
            a.k[a.n++] = 0;
        }
        add += a.k[j];
        if (add > (I)1 << 40 || add < -((I)1 << 40)) return NONE;
        a.k[j] = (int64_t)add;
        if (!add) { a.n--; a.s[j] = a.s[a.n]; a.k[j] = a.k[a.n]; }
    }
    a.c += b.c * k;
    if (a.c > BIG || a.c < -BIG) return NONE;
    return a;
}
static Lin times(Lin a, I k) { return plus(num(0), a, k); }
static Lin more(Lin a, I c) { a.c += c; return a; }
static int same(Lin a, Lin b) {
    if (a.n < 0 || b.n < 0) return a.n < 0 && b.n < 0;
    Lin d = plus(a, b, -1);
    return d.n == 0 && d.c == 0;
}

static Range range(Lin l) {
    Range r = { l.c, l.c };
    if (l.n < 0) return (Range){ -BIG * 1024, BIG * 1024 };
    for (int i = 0; i < l.n; i++) {
        Range s = sym[l.s[i]];
        r.lo += s.lo * l.k[i] < s.hi * l.k[i] ? s.lo * l.k[i] : s.hi * l.k[i];
        r.hi += s.lo * l.k[i] > s.hi * l.k[i] ? s.lo * l.k[i] : s.hi * l.k[i];
    }
    return r;
}

static I floor_div(I a, I b) { I q = a / b; return a % b && (a < 0) != (b < 0) ? q - 1 : q; }

static void narrow(int s, I lo, I hi) {
    Range r = sym[s];
    if (lo <= r.lo && hi >= r.hi) return;
    Trail t = { s, r };
    ADD(trail, ntrail, ctrail, t);
    if (lo > r.lo) sym[s].lo = lo;
    if (hi < r.hi) sym[s].hi = hi;
    if (sym[s].lo > sym[s].hi) dead = 1;
}

/* from here on, l <= 0 */
static void assume(Lin l) {
    if (l.n < 0 || dead) return;
    Range r = range(l);
    if (r.hi <= 0) return;
    if (r.lo > 0) { dead = 1; return; }
    if (nfact >= cmark) { cmark = cmark ? cmark * 2 : 256; mark_trail = realloc(mark_trail, sizeof(int) * (size_t)cmark); if (!mark_trail) abort(); }
    mark_trail[nfact] = ntrail;
    ADD(fact, nfact, cfact, l);
    for (int i = 0; i < l.n && !dead; i++) {
        I k = l.k[i], own = k > 0 ? sym[l.s[i]].lo * k : sym[l.s[i]].hi * k;
        I room = own - r.lo;                            /* k * s <= room */
        if (k > 0) narrow(l.s[i], sym[l.s[i]].lo, floor_div(room, k));
        else narrow(l.s[i], -floor_div(room, -k), sym[l.s[i]].hi);
    }
}
static void assume_le(Lin a, Lin b) { assume(plus(a, b, -1)); }

static void undo(int mark) {
    if (nfact <= mark) return;
    for (int to = mark_trail[mark]; ntrail > to;) { ntrail--; sym[trail[ntrail].s] = trail[ntrail].was; }
    nfact = mark;
}

static int looked;
static int search(Lin l, int depth) {
    if (l.n < 0) return 0;
    if (range(l).hi <= 0) return 1;
    if (!depth || !l.n) return 0;
    for (int f = nfact - 1; f >= 0; f--) {
        if (++looked > 600) return 0;
        const Lin *g = &fact[f];
        for (int i = 0; i < l.n; i++)
            for (int j = 0; j < g->n; j++) {
                if (l.s[i] != g->s[j] || (l.k[i] > 0) != (g->k[j] > 0) || l.k[i] % g->k[j]) continue;
                Lin rest = plus(l, *g, -(I)(l.k[i] / g->k[j]));
                if (rest.n >= 0 && rest.n <= l.n + 1 && search(rest, depth - 1)) return 1;
            }
    }
    return 0;
}
/* does l <= 0 follow? */
static int prove(Lin l) { work += 1; looked = 0; return search(l, 3); }
static int prove_le(Lin a, Lin b) { return a.n >= 0 && b.n >= 0 && prove(plus(a, b, -1)); }

/* ---------- types ---------- */
static int whole(Type *t) {
    if (!t) return 0;
    switch (t->kind) {
    case TY_INT: case TY_LONG: case TY_UINT: case TY_ULONG: case TY_BYTE: case TY_SBYTE: case TY_SHORT: case TY_USHORT:
    case TY_BOOL: case TY_ERR: case TY_ENUM: return 1;
    }
    return 0;
}
static Range kind_range(Type *t) {
    switch (t ? t->kind : TY_LONG) {
    case TY_BYTE: case TY_BOOL: return (Range){ 0, 255 };
    case TY_SBYTE: return (Range){ -128, 127 };
    case TY_SHORT: return (Range){ -32768, 32767 };
    case TY_USHORT: return (Range){ 0, 65535 };
    case TY_UINT: return (Range){ 0, UINT32_MAX };
    case TY_ULONG: return (Range){ 0, UINT64_MAX };
    case TY_LONG: return (Range){ INT64_MIN, INT64_MAX };
    default: return (Range){ INT32_MIN, INT32_MAX };
    }
}
static Lin any(Type *t) { Range r = kind_range(t); return whole(t) ? fresh(r.lo, r.hi) : NONE; }

/* the value l as a t: itself, if it fits */
static Lin fit(Type *t, Lin l) {
    if (l.n < 0) return any(t);
    Range want = kind_range(t), have = range(l);
    if (have.lo >= want.lo && have.hi <= want.hi) return l;
    if (!l.n) {
        I span = want.hi - want.lo + 1, c = (l.c - want.lo) % span;
        return num(want.lo + (c < 0 ? c + span : c));
    }
    if ((have.lo >= want.lo || prove(plus(num(want.lo), l, -1))) && (have.hi <= want.hi || prove(more(l, -want.hi)))) return l;
    return any(t);
}

/* ---------- places ---------- */
static int tracked(Var *v) {
    for (int i = 0; i < nknown; i++) if (known[i] == v) return 0;
    return 1;
}
/* names what e is, if that is a variable or a field in one */
static int resolve(Expr *e, Place *p) {
    Field *path[DEEP];
    int n = 0;
    memset(p, 0, sizeof *p);
    p->type = e->type;
    for (; e->kind == EX_FIELD && !e->via_handle && !e->via_ptr; e = e->a) {
        if (n == DEEP || !e->field || !e->sd || e->sd->c_key) return 0;
        path[n++] = e->field;
    }
    if (e->kind == EX_IDENT && e->ident_kind == ID_VAR) {
        if (!e->var || e->var->is_ref || !tracked(e->var)) return 0;
        p->cls = P_LOCAL;
        p->root = e->var;
    } else if (e->kind == EX_IDENT && e->ident_kind == ID_GLOBAL) {
        p->cls = P_GLOBAL;
        p->root = e->field;
    } else if (e->kind == EX_INDEX && e->a->kind == EX_IDENT && e->a->ident_kind == ID_VAR && e->a->type && e->a->type->kind == TY_SLICE && e->a->type->one) {
        p->cls = P_REF;
        p->root = e->a->var;
    } else return 0;
    p->depth = n;
    for (int i = 0; i < n; i++) p->path[i] = path[n - 1 - i];
    return 1;
}
static int find_place(const Place *p, int create) {
    for (int i = 0; i < nplace; i++)
        if (place[i].cls == p->cls && place[i].root == p->root && place[i].depth == p->depth && !memcmp(place[i].path, p->path, sizeof(Field *) * (size_t)p->depth)) return i;
    if (!create) return -1;
    ADD(place, nplace, cplace, *p);
    return nplace - 1;
}
static int place_of(Expr *e) {
    Place p;
    return whole(e->type) && resolve(e, &p) ? find_place(&p, 0) : -1;
}
static int place_at(int cls, const void *root) {
    Place p = { .cls = cls, .root = root };
    return find_place(&p, 0);
}
static int memory(int p) { return place[p].cls == P_GLOBAL || place[p].cls == P_REF || place[p].cls == P_VECLEN; }

static Lin get(int p) {
    if (env[p].n < 0) {
        if (place[p].cls == P_ALIVE) return NONE;
        env[p] = place[p].cls == P_VECLEN ? fresh(0, INT32_MAX) : any(place[p].type);
    }
    return env[p];
}

/* ---------- what is forgotten: into w if the walk only looks ahead, else at once ---------- */
static int raw_views;                                               /* some view of the program is made of an address: it can be of anything */
static char *wrote;                                                 /* the places the walk itself has written */
static void forget(int p, char *w) { if (w) w[p] = 1; else { env[p] = NONE; wrote[p] = 1; } }
static void put(int p, Lin l) { env[p] = l; wrote[p] = 1; }
static void forget_all(const char *w) { for (int i = 0; i < nplace; i++) if (w[i]) forget(i, NULL); }

/* everything under p, and what else may be the same memory */
static void forget_path(const Place *p, char *w) {
    for (int i = 0; i < nplace; i++) {
        if (place[i].cls == p->cls && place[i].root == p->root) {
            int n = place[i].depth < p->depth ? place[i].depth : p->depth;
            if (!memcmp(place[i].path, p->path, sizeof(Field *) * (size_t)n)) { forget(i, w); continue; }
        }
        if (p->cls != P_LOCAL && (place[i].cls == P_REF || (p->cls == P_REF && place[i].cls == P_GLOBAL))) forget(i, w);
        if (p->cls == P_LOCAL && place[i].cls == P_ALIVE && place[i].root == p->root) forget(i, w);
    }
}
static void forget_refs(char *w) { for (int i = 0; i < nplace; i++) if (place[i].cls == P_REF) forget(i, w); }
static void forget_memory(char *w) { for (int i = 0; i < nplace; i++) if (memory(i) || place[i].cls == P_ALIVE) forget(i, w); }

/* the array that x[i][j] is in, if it is a local of its own */
static Row *row_of(Expr *e) {
    while (e->kind == EX_INDEX) e = e->a;
    if (e->kind != EX_IDENT || e->ident_kind != ID_VAR) return NULL;
    for (int i = 0; i < nrow; i++) if (row[i].v == e->var) return &row[i];
    return NULL;
}
static void row_takes(Row *r, Range v) {
    if (v.lo >= r->lo && v.hi <= r->hi) return;
    Type *t = r->v->type;
    while (t->kind == TY_ARRAY) t = t->elem;
    Range all = kind_range(t);
    if (row_round > 1) v = all;
    if (v.lo < r->lo) r->lo = v.lo < all.lo ? all.lo : v.lo;
    if (v.hi > r->hi) r->hi = v.hi > all.hi ? all.hi : v.hi;
    rows_grew = 1;
}

static void stored(Expr *lhs, char *w) {            /* something is written there, not known what */
    Place p;
    if (resolve(lhs, &p)) { forget_path(&p, w); return; }
    if (lhs->kind == EX_DEREF) { forget_memory(w); return; }
    for (Expr *e = lhs; e; e = e->a) {
        if ((e->kind == EX_INDEX && e->a->type && e->a->type->kind == TY_PTR) || e->via_ptr || e->kind == EX_DEREF) { forget_memory(w); return; }
        if (e->kind != EX_FIELD && e->kind != EX_INDEX) break;
        if (e->via_handle) break;
        if (raw_views && e->kind == EX_INDEX && e->a->type->kind == TY_SLICE) { forget_memory(w); return; }
        /* an element of an array in a struct or a global: no place of ours, and only a reference can be the same memory */
    }
    forget_refs(w);
}

static void written(Expr *a, char *w) {             /* a view that may be written through */
    while (a->kind == EX_PART && a->a->type && a->a->type->kind == TY_SLICE) a = a->a;
    Place p = { .cls = P_REF, .root = a->var };
    if (a->kind == EX_VIEW || a->kind == EX_PART) stored(a->a, w);
    else if (a->kind != EX_IDENT) forget_memory(w);                     /* made of a pointer, or one of two */
    else if (a->type->one) forget_path(&p, w);
    else if (raw_views) forget_memory(w);
    else forget_refs(w);
}

static int may_free(Func *f, StructDecl *sd) { return !f->frees || (f->frees[sd->index >> 6] >> (sd->index & 63) & 1); }

/* what a call or a `new` may have written. What is not known to leave a place alone has written it. */
static void called(Expr *e, char *w) {
    int wild = e->kind == EX_CALLP || e->special == SP_MACRO || (e->fn && (e->fn->is_extern || e->fn->wild));
    if (wild) forget_memory(w);
    if (e->kind == EX_NEW) { forget_refs(w); return; }                  /* an object that a reference is to may be gone, and this one in its place */
    if (e->special == SP_PUSH || e->special == SP_RESIZE) {
        int p = place_at(P_VECLEN, e->args[0]->field);
        if (p >= 0) forget(p, w);
        forget_refs(w);                                                 /* the same for an element */
        return;
    }
    if (e->special == SP_COPY || e->special == SP_FILL) { written(e->args[0], w); return; }
    if (e->fn && !wild) for (int i = 0; i < nplace; i++) {
        if (place[i].cls == P_GLOBAL || place[i].cls == P_VECLEN) { if (cb_writes_global(e->fn, place[i].root)) forget(i, w); }
        else if (place[i].cls == P_REF) { if (cb_writes(e->fn)) forget(i, w); }
        else if (place[i].cls == P_ALIVE) { if (may_free(e->fn, place[i].type->sd)) forget(i, w); }
    }
    if (e->bi || e->fn || wild) for (int i = 0; i < e->nargs; i++) {
        Type *t = e->args[i]->type;
        if (t && t->kind == TY_SLICE && !t->readonly) written(e->args[i], w);
    }
}

/* what e and s may write, looking ahead */
static void ahead_e(Expr *e, char *w) {
    if (!e) return;
    ahead_e(e->a, w); ahead_e(e->b, w); ahead_e(e->c, w);
    for (int i = 0; i < e->nargs; i++) ahead_e(e->args[i], w);
    if (e->kind == EX_CALL || e->kind == EX_CALLP || e->kind == EX_NEW) called(e, w);
}
static void freed(Stmt *s, char *w) {
    for (int i = 0; i < nplace; i++)
        if (place[i].cls == P_REF || (place[i].cls == P_ALIVE && (!s->e->type || s->e->type->kind != TY_HANDLE || s->e->type->sd == place[i].type->sd))) forget(i, w);
}
static void ahead_s(Stmt *s, char *w) {
    if (!s) return;
    step();
    ahead_e(s->e, w); ahead_e(s->lhs, w);
    ahead_s(s->init, w); ahead_s(s->step, w); ahead_s(s->then, w); ahead_s(s->els, w); ahead_s(s->catch_block, w);
    for (int i = 0; i < s->nbody; i++) ahead_s(s->body[i], w);
    for (int i = 0; i < s->ninits; i++) ahead_e(s->inits[i], w);
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) ahead_s(s->cases[i]->body[k], w);
    for (int i = 0; i < s->nprotected; i++) stored(s->protected_globals[i], w);
    if (s->kind == ST_ASSIGN) stored(s->lhs, w);
    if (s->kind == ST_DECL || s->kind == ST_FOREACH) { Place p = { .cls = P_LOCAL, .root = s->var }; forget_path(&p, w); }
    if (s->catch_var) { Place p = { .cls = P_LOCAL, .root = s->catch_var }; forget_path(&p, w); }
    if (s->kind == ST_FREE) freed(s, w);
    if (s->is_parallel || s->phase_pct) forget_memory(w);
}

/* What was looked for ahead (w) must be all that the walk then writes: a write that it does not see would be taken for
 * none. The two are not one, so this is asked wherever w is used. */
static char *watch(void) { char *was = wrote; wrote = mem((size_t)nplace + 1); memset(wrote, 0, (size_t)nplace + 1); return was; }
static void seen(const char *w) { for (int i = 0; i < nplace; i++) if (wrote[i] && !w[i]) longjmp(give_up, 1); }
static void unwatch(char *was) { for (int i = 0; i < nplace; i++) was[i] |= wrote[i]; wrote = was; }

/* ---------- paths that meet ---------- */
static State save(int mark, Lin val) {
    State s = { .dead = dead, .val = val };
    if (dead) return s;
    s.env = mem(sizeof *env * (size_t)(nplace + 1));
    memcpy(s.env, env, sizeof *env * (size_t)nplace);
    int from = nfact - mark > 160 ? nfact - 160 : mark;
    s.nd = nfact - from;
    s.d = mem(sizeof *fact * (size_t)(s.nd + 1));
    if (s.nd) memcpy(s.d, fact + from, sizeof *fact * (size_t)s.nd);
    work += 1 + (s.nd + nplace) / 8;
    return s;
}
static Lin load(const State *s) {
    dead = s->dead;
    if (dead) return NONE;
    memcpy(env, s->env, sizeof *env * (size_t)nplace);
    for (int i = 0; i < s->nd; i++) assume(s->d[i]);
    return s->val;
}

/* The state where n paths meet, all of them saved since `mark`, where the walk
 * is again. What differs becomes a new symbol, as wide as all of them, and no
 * greater or less than one of them if that holds on the others. */
static Lin join(State *s, int n, int mark) {
    int live = 0;
    undo(mark);
    for (int i = 0; i < n; i++) if (!s[i].dead) s[live++] = s[i];
    if (!live) { dead = 1; return NONE; }
    if (live == 1) return load(&s[0]);
    n = live;
    dead = 0;
    typedef struct { int p, nt, le[2], ge[2]; Lin t[2]; Range r; } Meet;
    Meet *m = mem(sizeof *m * (size_t)(nplace + 1));
    int nm = 0, few = n <= 10;
    Lin val = s[0].val;
    for (int p = 0; p <= nplace; p++) {
        int differ = 0, none = 0;
        #define AT(i) (p == nplace ? s[i].val : s[i].env[p])
        for (int i = 0; i < n; i++) { Lin l = AT(i); if (l.n < 0) none = 1; else if (!same(l, AT(0))) differ = 1; }
        if (p < nplace) env[p] = none ? NONE : s[0].env[p];
        else if (none) val = NONE;
        if (none || !differ) continue;
        Meet *q = &m[nm++];
        q->p = p; q->nt = 0; q->r = (Range){ BIG, -BIG };
        for (int i = 0; i < n && q->nt < 2 && few; i++) {
            Lin l = AT(i);
            if (l.n > 0 && l.n < 3 && (!q->nt || !same(l, q->t[0]))) { q->t[q->nt] = l; q->le[q->nt] = q->ge[q->nt] = 1; q->nt++; }
        }
    }
    int least = 0;
    for (int i = 1; i < n; i++) if (s[i].nd < s[least].nd) least = i;
    int nk = few ? s[least].nd > 24 ? 24 : s[least].nd : 0;
    Lin *keep = s[least].d + (s[least].nd - nk);
    char *held = mem((size_t)nk + 1);
    memset(held, 1, (size_t)nk + 1);
    for (int i = 0; i < n && (nm || nk); i++) {
        for (int k = 0; k < s[i].nd; k++) assume(s[i].d[k]);
        if (dead) { dead = 0; undo(mark); continue; }
        for (int k = 0; k < nm; k++) {
            int p = m[k].p;
            Lin l = AT(i);
            Range r = range(l);
            if (r.lo < m[k].r.lo) m[k].r.lo = r.lo;
            if (r.hi > m[k].r.hi) m[k].r.hi = r.hi;
            for (int t = 0; t < m[k].nt; t++) {
                if (m[k].le[t]) m[k].le[t] = prove_le(l, m[k].t[t]);
                if (m[k].ge[t]) m[k].ge[t] = prove_le(m[k].t[t], l);
            }
        }
        if (i != least) for (int k = 0; k < nk; k++) if (held[k]) held[k] = (char)prove(keep[k]);
        undo(mark);
        #undef AT
    }
    for (int k = 0; k < nm; k++) {
        Range r = m[k].r;
        if (r.lo > r.hi) { dead = 1; return NONE; }
        Lin j = fresh(r.lo, r.hi);
        if (m[k].p == nplace) val = j; else env[m[k].p] = j;
        for (int t = 0; t < m[k].nt; t++) {
            if (m[k].le[t]) assume_le(j, m[k].t[t]);
            if (m[k].ge[t]) assume_le(m[k].t[t], j);
        }
    }
    for (int k = 0; k < nk; k++) if (held[k]) assume(keep[k]);
    return val;
}
static void push_state(States *l, State s) {
    if (s.dead) return;
    if (l->n >= 400) longjmp(give_up, 1);
    if (l->n == l->cap) {
        State *to = mem(sizeof *to * (size_t)(l->cap * 2 + 8));
        if (l->n) memcpy(to, l->s, sizeof *to * (size_t)l->n);
        l->s = to;
        l->cap = l->cap * 2 + 8;
    }
    l->s[l->n++] = s;
}

/* ---------- expressions ---------- */
static Lin ev(Expr *e);

static void mark(Expr *e, int safe) {
    if (safe && !e->safe) ADD(marked, nmarked, cmarked, e);
    e->safe = safe;
}

static int const_of(Lin l, I *c) { if (l.n) return 0; *c = l.c; return 1; }

static int bits_of(I v) { int n = 0; while (v > 0) { v >>= 1; n++; } return n; }

/* a op b, of type t */
static Lin operate(Type *t, char op, Lin a, Lin b) {
    if (a.n < 0) a = any(t);
    if (b.n < 0) b = any(t);
    Range x = range(a), y = range(b), all = kind_range(t);
    I k;
    int width = t->kind == TY_LONG || t->kind == TY_ULONG ? 63 : 31;
    switch (op) {
    case '+': return fit(t, plus(a, b, 1));
    case '-': return fit(t, plus(a, b, -1));
    case '*':
        if (const_of(b, &k) && k < (I)1 << 62 && k > -((I)1 << 62)) return fit(t, times(a, k));
        if (const_of(a, &k) && k < (I)1 << 62 && k > -((I)1 << 62)) return fit(t, times(b, k));
        if (x.lo >= INT64_MIN && x.hi <= INT64_MAX && y.lo >= INT64_MIN && y.hi <= INT64_MAX) {
            /* below 2^126, so exact */
            I p[4] = { x.lo * y.lo, x.lo * y.hi, x.hi * y.lo, x.hi * y.hi }, lo = p[0], hi = p[0];
            for (int i = 1; i < 4; i++) { if (p[i] < lo) lo = p[i]; if (p[i] > hi) hi = p[i]; }
            if (lo >= all.lo && hi <= all.hi) return fresh(lo, hi);
        }
        return any(t);
    case '/':
        if (y.lo < 1) { if (x.lo >= 0 && y.lo >= 0) { Lin r = fresh(0, x.hi); assume_le(r, a); return r; } return any(t); }
        {
            I lo = x.lo < 0 ? x.lo / y.lo : x.lo / y.hi, hi = x.hi < 0 ? x.hi / y.hi : x.hi / y.lo;
            Lin r = fresh(lo, hi);
            if (x.lo >= 0) assume_le(const_of(b, &k) ? times(r, k) : r, a);
            return r;
        }
    case '%':
        if (x.lo >= 0) {
            if (y.lo < 0) { Lin r = fresh(0, x.hi); assume_le(r, a); return r; }
            Lin r = fresh(0, y.lo >= 1 && y.hi - 1 < x.hi ? y.hi - 1 : x.hi);
            assume_le(r, a);
            assume_le(more(r, 1), b);           /* the remainder of 0 is an Error */
            return r;
        }
        if (y.lo >= 1) return fresh(-(y.hi - 1), y.hi - 1);
        return any(t);
    case '&': {
        if (x.lo < 0 && y.lo < 0) return any(t);
        Lin r = fresh(0, x.lo < 0 ? y.hi : y.lo < 0 ? x.hi : x.hi < y.hi ? x.hi : y.hi);
        if (x.lo >= 0) assume_le(r, a);
        if (y.lo >= 0) assume_le(r, b);
        return r;
    }
    case '|': case '^':
        if (x.lo < 0 || y.lo < 0) return any(t);
        {
            int n = bits_of(x.hi > y.hi ? x.hi : y.hi);
            I hi = ((I)1 << n) - 1, lo = op == '|' ? (x.lo > y.lo ? x.lo : y.lo) : 0;
            return fit(t, fresh(lo, hi));
        }
    case '<':
        if (y.lo < 0 || y.hi > width) return any(t);
        if (const_of(b, &k) && k < 62) return fit(t, times(a, (I)1 << k));
        if (x.lo < 0) return any(t);
        if (bits_of(x.hi) + y.hi < 100 && x.hi << y.hi <= all.hi) return fresh(x.lo << y.lo, x.hi << y.hi);
        return any(t);
    case '>': {
        if (y.lo < 0 || y.hi > width) return x.lo >= 0 ? fresh(0, x.hi) : any(t);
        I lo = x.lo < 0 ? x.lo >> y.lo : x.lo >> y.hi, hi = x.hi < 0 ? x.hi >> y.hi : x.hi >> y.lo;
        Lin r = fresh(lo, hi);
        if (x.lo >= 0) assume_le(const_of(b, &k) && k < 40 ? times(r, (I)1 << k) : r, a);
        return r;
    }
    }
    return any(t);
}

static int is_cmp(const char *op) { return op[0] == '<' ? op[1] != '<' : op[0] == '>' ? op[1] != '>' : !strcmp(op, "==") || !strcmp(op, "!="); }

/* e as a condition: the states after it where it holds and where it does not, both since `mark`, where the walk is again */
static void cond(Expr *e, int mark, State *yes, State *no) {
    step();
    if (dead) { *yes = *no = (State){ .dead = 1 }; return; }
    e->walked = 1;
    if (e->kind == EX_UNARY && e->op[0] == '!') { cond(e->a, mark, no, yes); return; }
    if (e->kind == EX_BOOL) {
        *yes = *no = save(mark, NONE);
        if (e->ival) no->dead = 1; else yes->dead = 1;
        undo(mark);
        return;
    }
    if (e->kind == EX_BINARY && (!strcmp(e->op, "&&") || !strcmp(e->op, "||"))) {
        int and = e->op[0] == '&';
        State go, skip, y, n;
        cond(e->a, mark, and ? &go : &skip, and ? &skip : &go);
        load(&go);
        cond(e->b, mark, &y, &n);
        State both[2] = { skip, and ? n : y };
        undo(mark);
        join(both, 2, mark);
        State j = save(mark, NONE);
        undo(mark);
        *yes = and ? y : j;
        *no = and ? j : n;
        return;
    }
    if (e->kind == EX_BINARY && is_cmp(e->op) && whole(e->a->type) && whole(e->b->type)) {
        Lin a = ev(e->a), b = ev(e->b), d = plus(a, b, -1);           /* d = a - b */
        State base = save(mark, NONE);
        undo(mark);
        for (int side = 0; side < 2; side++) {
            load(&base);
            const char *op = e->op;
            int eq = !strcmp(op, "==") ? side == 0 : !strcmp(op, "!=") ? side == 1 : -1;
            if (d.n >= 0) {
                if (eq == 1) { assume(d); assume(times(d, -1)); }
                else if (eq == 0) {
                    Range r = range(d);
                    if (!r.lo && !r.hi) dead = 1;
                    else if (prove(times(d, -1))) assume(plus(num(1), d, -1));
                    else if (prove(d)) assume(more(d, 1));
                } else {
                    int less = op[0] == '<', or_equal = op[1] == '=';
                    if (side) { less = !less; or_equal = !or_equal; }
                    assume(more(less ? d : times(d, -1), or_equal ? 0 : 1));
                }
            }
            *(side ? no : yes) = save(mark, NONE);
            undo(mark);
        }
        dead = 0;
        return;
    }
    ev(e);
    *yes = *no = save(mark, NONE);
    undo(mark);
}

static Lin length_of(Expr *a) {          /* of an array or a view that has been evaluated */
    if (a->type && a->type->kind == TY_ARRAY) return num(a->type->count);
    if (a->kind == EX_IDENT && a->ident_kind == ID_VAR) {
        int p = place_at(P_LEN, a->var);
        if (p >= 0) return env[p];
    }
    if (a->kind == EX_IDENT && a->ident_kind == ID_GLOBAL && a->type && a->type->kind == TY_VECTOR) {
        int p = place_at(P_VECLEN, a->field);
        if (p >= 0) return get(p);
    }
    if (a->kind == EX_VIEW) return a->type->one ? num(1) : num(a->a->type->count);
    if (a->kind == EX_STR) return num(a->ival);
    return fresh(0, CB_VIEW_MAX);
}

/* the least and the greatest number in a constant table */
static void table_range(Type *t, Init *in, Range *r) {
    if (in->e && t->kind != TY_ARRAY) { if (in->i < r->lo) r->lo = in->i; if (in->i > r->hi) r->hi = in->i; return; }
    if (in->e || t->kind != TY_ARRAY) { *r = (Range){ -BIG, BIG }; return; }
    if (in->n < t->count) { if (r->lo > 0) r->lo = 0; if (r->hi < 0) r->hi = 0; }
    for (int i = 0; i < in->n; i++) table_range(t->elem, in->items[i], r);
}
static Lin element(Expr *e) {
    if (!whole(e->type)) return NONE;
    Range r = kind_range(e->type);
    Row *own = row_of(e);
    if (own) return fresh(own->lo, own->hi);
    Expr *b = e;
    while (b->kind == EX_INDEX) b = b->a;
    if (b->kind == EX_IDENT && b->ident_kind == ID_TABLE && e->type->kind != TY_ULONG) {
        ConstDecl *cd = b->table;
        if (!cd->ranged) {
            Range q = { BIG, -BIG };
            table_range(cd->type, cd->table, &q);
            cd->ranged = q.lo < r.lo || q.hi > r.hi ? 2 : 1;
            cd->least = (int64_t)(cd->ranged == 1 ? q.lo : 0);
            cd->most = (int64_t)(cd->ranged == 1 ? q.hi : 0);
        }
        if (cd->ranged == 1) return fresh(cd->least, cd->most);
    }
    return fresh(r.lo, r.hi);
}

/* a and b of an index. Unless the emitter puts them in order (cb_in_order), nothing in them has an effect and
 * C may do b first: neither relies on what the other finds. */
static Lin apart(Expr *e) {
    Expr *a = e->a, *b = e->b;
    if (cb_in_order(e) || b->kind == EX_INT || b->kind == EX_IDENT) { ev(a); return ev(b); }
    int from = nfact, na = 0;
    char *was = mem((size_t)nplace + 1);
    for (int i = 0; i < nplace; i++) was[i] = env[i].n >= 0;
    ev(a);
    if (dead) return NONE;
    State after = save(from, NONE);
    undo(from);
    char *now = mem((size_t)nplace + 1);
    for (int i = 0; i < nplace; i++) if (place[i].cls == P_ALIVE) { now[i] = env[i].n >= 0; if (!was[i] && now[i]) { env[i] = NONE; na++; } }
    Lin l = ev(b);
    for (int i = 0; i < after.nd; i++) assume(after.d[i]);
    if (na) for (int i = 0; i < nplace; i++) if (place[i].cls == P_ALIVE && !was[i] && now[i]) env[i] = num(1);
    return l;
}

static Lin index_of(Expr *e) {                          /* EX_INDEX: its checks; what the element is, is for the caller */
    Type *ta = e->a->type;
    if (e->static_ok) { ev(e->a); return num(e->ival); }
    Lin i = apart(e);
    if (dead || !ta || ta->kind == TY_PTR || e->unchecked) return i;
    Lin n = length_of(e->a);
    if (i.n < 0) i = any(e->b->type);
    mark(e, prove(times(i, -1)) && prove_le(more(i, 1), n));
    assume(times(i, -1));
    assume_le(more(i, 1), n);
    return i;
}

/* the object of e->a: its check, or the address found by an earlier one */
static void object_of(Expr *e) {
    ev(e->a);
    if (dead) return;
    int p = e->a->kind == EX_IDENT && e->a->ident_kind == ID_VAR ? place_at(P_ALIVE, e->a->var) : -1;
    if (p < 0 || in_parallel) return;
    if (!e->unchecked) mark(e, env[p].n >= 0);
    if (e->safe) e->a->var->reused = 1;
    if (!e->unchecked) env[p] = num(1);
}

static void put_range(Range *to, Range r) {
    if (r.lo < to->lo) to->lo = r.lo;
    if (r.hi > to->hi) to->hi = r.hi;
}

/* what the floor's functions give back */
static Lin builtin(Expr *e, Lin *v, Lin *len) {
    const char *n = e->bi->name;
    int width = 0;
    if (!strncmp(n, "get_", 4) || !strncmp(n, "put_", 4)) {
        const char *k = n + 4;
        width = !strcmp(k, "short") ? 2 : !strcmp(k, "int") || !strcmp(k, "float") ? 4 : 0;
    }
    if (width && e->nargs >= 2 && v[1].n >= 0) {
        mark(e, prove(times(v[1], -1)) && prove_le(more(v[1], width), len[0]));
        assume(times(v[1], -1));
        assume_le(more(v[1], width), len[0]);
        if (!strcmp(n, "get_short")) return fresh(0, 65535);
    }
    if (!strcmp(n, "abs") && whole(e->type) && v[0].n >= 0) {
        Range r = range(v[0]);
        if (r.lo >= 0) return v[0];
        if (r.lo > kind_range(e->type).lo) return fresh(0, -r.lo > r.hi ? -r.lo : r.hi);
    }
    int skip = !strcmp(n, "skip"), any_of = !strcmp(n, "find_any");
    if (skip || any_of || !strcmp(n, "find")) {          /* a place in the first argument, `from` or after it; -1: not found */
        Expr *what = e->args[1];
        int text = !any_of && what->type->kind == TY_SLICE, ahead = e->nargs == 3 && v[2].n >= 0 && prove(times(v[2], -1));
        Lin r = fresh(skip ? 0 : -1, CB_VIEW_MAX);
        if (skip && ahead && prove_le(v[2], len[0])) assume_le(v[2], r);
        if (skip || text) assume_le(more(r, !skip && what->kind == EX_STR && what->ival > 0), len[0]);
        else assume_le(more(r, 1), len[0]);
        return r;
    }
    if (!strcmp(n, "count")) {
        Lin r = fresh(0, CB_VIEW_MAX);
        assume_le(r, len[0]);
        return r;
    }
    if (!strcmp(n, "compare")) return fresh(-1, 1);
    return any(e->type);
}

static Lin min_max(Expr *e, Lin a, Lin b) {
    if (!whole(e->type)) return NONE;
    if (a.n < 0) a = any(e->type);
    if (b.n < 0) b = any(e->type);
    int least = e->special == SP_MIN;
    if (prove_le(a, b)) return least ? a : b;
    if (prove_le(b, a)) return least ? b : a;
    Range x = range(a), y = range(b);
    Lin r = least ? fresh(x.lo < y.lo ? x.lo : y.lo, x.hi < y.hi ? x.hi : y.hi) : fresh(x.lo > y.lo ? x.lo : y.lo, x.hi > y.hi ? x.hi : y.hi);
    if (least) { assume_le(r, a); assume_le(r, b); } else { assume_le(a, r); assume_le(b, r); }
    return r;
}

static Lin call(Expr *e) {
    step();
    if (e->special == SP_LEN) {
        Expr *a = e->args[0];
        Lin l = ev(a);                                  /* its indexes and its bounds */
        return dead ? NONE : a->kind == EX_PART ? l : length_of(a);
    }
    if (e->special == SP_MACRO || e->special == SP_VIEW || e->kind == EX_CALLP) {
        int from = nfact;
        char *w = mem((size_t)nplace + 1);
        memset(w, 0, (size_t)nplace + 1);
        for (int i = 0; i < nplace; i++) w[i] = place[i].cls == P_ALIVE;
        ahead_e(e, w);
        forget_all(w);
        if (e->a) { ev(e->a); if (!dead) undo(from); }
        for (int i = 0; i < e->nargs && !dead; i++) {
            ev(e->args[i]);
            if (dead) break;
            if (e->kind != EX_CALLP) undo(from);
            forget_all(w);
        }
        if (!dead) called(e, NULL);
        return any(e->type);
    }
    Lin few[8], few_len[8], *v = e->nargs > 8 ? mem(sizeof *v * (size_t)e->nargs) : few, *len = e->nargs > 8 ? mem(sizeof *v * (size_t)e->nargs) : few_len;
    static const int part_copy[] = { 0, 2, 1, 3, 4 };                     /* as it is written: dst, at, src, from, n */
    for (int k = 0; k < e->nargs; k++) {
        int i = e->special == SP_COPY && e->nargs == 5 ? part_copy[k] : k;
        Expr *a = e->args[i];
        v[i] = len[i] = NONE;
        if (e->bi && e->bi->sig[i + 1] == 'W') continue;
        if ((e->special == SP_PUSH || e->special == SP_RESIZE) && !i) continue;
        v[i] = ev(a);
        if (dead) return NONE;
        if (a->type && a->type->kind == TY_SLICE) len[i] = a->kind == EX_PART ? v[i] : length_of(a);
    }
    if (e->special == SP_PUSH || e->special == SP_RESIZE) {
        called(e, NULL);
        int p = place_at(P_VECLEN, e->args[0]->field);
        if (p >= 0 && e->special == SP_RESIZE && v[1].n >= 0) { put(p, v[1]); assume(times(v[1], -1)); }
        return NONE;
    }
    if (e->special == SP_COPY) {
        called(e, NULL);
        Lin r = fresh(0, CB_VIEW_MAX);
        assume_le(r, len[0]);
        assume_le(r, len[1]);
        if (e->nargs == 5 && v[4].n >= 0 && prove(times(v[4], -1))) assume_le(r, v[4]);
        return r;
    }
    if (e->special == SP_MIN || e->special == SP_MAX) return min_max(e, v[0], v[1]);
    if (e->special == SP_BITS) {
        if (strcmp(e->name, "clz") && strcmp(e->name, "ctz") && strcmp(e->name, "popcount")) return any(e->type);
        return fresh(0, e->args[0]->type->kind == TY_LONG || e->args[0]->type->kind == TY_ULONG ? 64 : 32);
    }
    if (e->special == SP_FILL) {
        Expr *a = e->args[0];
        Row *r = a->kind == EX_VIEW ? row_of(a->a) : NULL;
        if (r && whole(e->args[1]->type)) row_takes(r, range(fit(a->type->elem, v[1])));
        called(e, NULL);
        return NONE;
    }
    if (e->bi) {
        Lin r = builtin(e, v, len);
        called(e, NULL);
        return r;
    }
    if (!e->fn) return any(e->type);                     /* print, alive, count */
    Func *g = e->fn;
    if (!g->is_extern && g->takes) {
        for (int i = 0; i < g->nparams && i < e->nargs; i++) {
            Type *t = g->params[i]->type;
            Range all = t->kind == TY_SLICE ? (Range){ 0, CB_VIEW_MAX } : kind_range(t), r = range(t->kind == TY_SLICE ? len[i] : v[i]);
            if (r.lo < all.lo) r.lo = all.lo;
            if (r.hi > all.hi) r.hi = all.hi;
            put_range(&g->takes[i], r);
        }
    }
    called(e, NULL);
    if (whole(g->ret) && !g->is_extern && g->gives.lo <= g->gives.hi) return fresh(g->gives.lo, g->gives.hi);
    return any(e->type);
}

int cb_prove_test;
static int walks;                                       /* numbers them */
static Lin value(Expr *e);
static Lin ev(Expr *e) {
    if (!e || dead) return NONE;
    step();
    e->walked = 1;
    Lin l = value(e);
    if (dead) e->walked = 2;
    if (cb_prove_test && whole(e->type) && !dead) {
        Range all = kind_range(e->type), r = l.n < 0 ? all : range(l);
        if (r.lo < all.lo) r.lo = all.lo;               /* a sum of ranges can be wider than its type; a value cannot */
        if (r.hi > all.hi) r.hi = all.hi;
        if (!e->said) e->said = xalloc(sizeof *e->said);
        *e->said = r;
    }
    return l;
}
static Lin value(Expr *e) {
    switch (e->kind) {
    case EX_INT: return fit(e->type && whole(e->type) ? e->type : NULL, num((int32_t)e->ival));
    case EX_LONG: return num(e->type && e->type->kind == TY_ULONG ? (I)(uint64_t)e->ival : (I)e->ival);
    case EX_BOOL: return num(e->ival != 0);
    case EX_IDENT: {
        if (e->ident_kind == ID_ENUM || e->ident_kind == ID_ERR || e->ident_kind == ID_CONST) return num((int32_t)e->ival);
        int p = place_of(e);
        return p >= 0 ? get(p) : any(e->type);
    }
    case EX_FIELD: {
        int p = place_of(e);
        if (p >= 0) return get(p);
        if (e->via_handle) object_of(e); else ev(e->a);
        return any(e->type);
    }
    case EX_INDEX: {
        int p = place_of(e);
        if (p >= 0) return get(p);
        index_of(e);
        return dead ? NONE : element(e);
    }
    case EX_CALL: case EX_CALLP: return call(e);
    case EX_UNARY: {
        if (e->op[0] == '!') { State s[2]; int m = nfact; cond(e->a, m, &s[0], &s[1]); join(s, 2, m); return fresh(0, 1); }
        Lin a = ev(e->a);
        if (dead || !whole(e->type)) return NONE;
        if (e->op[0] == '-') return fit(e->type, times(a, -1));
        if (e->op[0] == '~') return fit(e->type, plus(num(e->type->kind == TY_UINT || e->type->kind == TY_ULONG ? kind_range(e->type).hi : -1), a, -1));
        return any(e->type);
    }
    case EX_BINARY: {
        const char *op = e->op;
        if (!strcmp(op, "&&") || !strcmp(op, "||")) { State s[2]; int m = nfact; cond(e, m, &s[0], &s[1]); join(s, 2, m); return dead ? NONE : fresh(0, 1); }
        Lin a = ev(e->a), b = ev(e->b);
        if (dead) return NONE;
        if (is_cmp(op)) return fresh(0, 1);
        if (!whole(e->type) || !whole(e->a->type) || !whole(e->b->type)) return any(e->type);
        if ((op[0] == '/' || op[0] == '%') && !e->unchecked) mark(e, range(b).lo >= 1);
        return operate(e->type, op[0], a, b);
    }
    case EX_CAST: {
        Lin a = ev(e->a);
        if (dead || !whole(e->type)) return NONE;
        if (!whole(e->a->type)) return any(e->type);
        if (e->type->kind == TY_BOOL) return fresh(0, 1);
        return fit(e->type, a);
    }
    case EX_TRY: return ev(e->a);
    case EX_CATCH: {
        int m = nfact;
        State s[2];
        char *w = mem((size_t)nplace + 1);
        memset(w, 0, (size_t)nplace + 1);
        ahead_e(e->a, w);
        State before = save(m, NONE);
        char *was = watch();
        Lin v = ev(e->a);
        s[0] = save(m, v);
        undo(m);
        load(&before);
        seen(w);
        unwatch(was);
        forget_all(w);
        v = ev(e->b);
        s[1] = save(m, v);
        return join(s, 2, m);
    }
    case EX_COND: {
        int m = nfact;
        State s[2], y, n;
        cond(e->a, m, &y, &n);
        load(&y);
        Lin v = ev(e->b);
        s[0] = save(m, v);
        undo(m);
        load(&n);
        v = ev(e->c);
        s[1] = save(m, v);
        return join(s, 2, m);
    }
    case EX_VIEW: ev(e->a); return NONE;
    case EX_PART: {                                      /* its length */
        ev(e->a);
        if (dead) return NONE;
        Lin n = length_of(e->a), from = e->b ? ev(e->b) : num(0), to = e->c ? ev(e->c) : n;
        if (dead) return NONE;
        if (from.n < 0 || to.n < 0 || n.n < 0) return fresh(0, CB_VIEW_MAX);
        if (!e->unchecked) {
            mark(e, prove(times(from, -1)) && prove_le(from, to) && prove_le(to, n));
            assume(times(from, -1));
            assume_le(from, to);
            assume_le(to, n);
        }
        return fit(NULL, plus(to, from, -1));
    }
    case EX_NEW: called(e, NULL); return any(e->type);
    case EX_SIZEOF: return any(e->type);
    case EX_ADDR: case EX_DEREF: case EX_NEWMEM: ev(e->a); return any(e->type);
    case EX_RESIZE: for (int i = 0; i < e->nargs; i++) ev(e->args[i]); return NONE;
    default: return any(e->type);
    }
}

/* ---------- statements ---------- */
static void st(Stmt *s);

/* the value l goes where lhs says */
static void store(Expr *lhs, Lin l) {
    int p = place_of(lhs);
    if (p < 0) {
        if (lhs->kind == EX_INDEX && whole(lhs->type)) {
            Row *r = row_of(lhs);
            if (r) { row_takes(r, range(l.n < 0 ? any(lhs->type) : l)); return; }
        }
        stored(lhs, NULL);
        if (lhs->kind == EX_IDENT && lhs->ident_kind == ID_VAR && lhs->type && lhs->type->kind == TY_HANDLE) {
            int q = place_at(P_ALIVE, lhs->var);
            if (q >= 0) forget(q, NULL);
        }
        return;
    }
    Place at;
    resolve(lhs, &at);
    forget_path(&at, NULL);
    put(p, l.n < 0 ? NONE : l);
}

/* lhs is evaluated for what its indexes and handles check */
static void walk_target(Expr *e) {
    if (place_of(e) >= 0) return;
    Place p;
    if (resolve(e, &p)) return;
    if (e->kind == EX_INDEX) index_of(e);
    else if (e->kind == EX_FIELD) { if (e->via_handle) object_of(e); else if (e->via_ptr) ev(e->a); else walk_target(e->a); }
    else ev(e);
}

static void core(Stmt *s) {
    switch (s->kind) {
    case ST_DECL: {
        Place p = { .cls = P_LOCAL, .root = s->var };
        if (s->e) {
            Lin l = ev(s->e);
            if (dead) return;
            forget_path(&p, NULL);
            int at = find_place(&p, 0);
            if (at >= 0) put(at, l);
            return;
        }
        forget_path(&p, NULL);
        int at = find_place(&p, 0);
        if (at >= 0 && !s->is_unsafe) put(at, num(0));
        Row *r = NULL;
        for (int i = 0; i < nrow; i++) if (row[i].v == s->var) r = &row[i];
        for (int i = 0; i < s->ninits && !dead; i++) {
            Lin l = ev(s->inits[i]);
            if (r && !dead) row_takes(r, range(l.n < 0 ? any(s->inits[i]->type) : l));
        }
        return;
    }
    case ST_ASSIGN: {
        Lin v = ev(s->e);
        if (dead) return;
        walk_target(s->lhs);
        if (dead) return;
        if (strcmp(s->op, "=")) {
            Type *t = s->lhs->type;
            if (!whole(t) || !whole(s->e->type)) { store(s->lhs, NONE); return; }
            int p = place_of(s->lhs);
            Lin was = p >= 0 ? get(p) : s->lhs->kind == EX_INDEX ? element(s->lhs) : any(t);
            char op = s->op[0];
            if ((op == '/' || op == '%') && !s->is_unsafe) {
                int ok = range(v).lo >= 1;
                if (ok && !s->safe) ADD(smarked, nsmarked, csmarked, s);
                s->safe = ok;
            }
            Type *in = t->kind == TY_UINT || t->kind == TY_ULONG || t->kind == TY_LONG ? t : NULL;       /* the small ones compute as int */
            Type as_int = { .kind = TY_INT };
            v = fit(t, operate(in ? in : &as_int, op, was, v));
        } else if (whole(s->lhs->type) && whole(s->e->type)) v = fit(s->lhs->type, v);
        store(s->lhs, v);
        return;
    }
    case ST_EXPR: ev(s->e); return;
    case ST_RETURN: {
        Lin v = ev(s->e);
        if (!dead && whole(F->ret)) {
            put_range(&given, range(v.n < 0 ? any(F->ret) : v));
        }
        dead = 1;
        return;
    }
    case ST_FAIL: ev(s->e); dead = 1; return;
    case ST_FREE: {
        ev(s->e);
        if (!dead) freed(s, NULL);
        return;
    }
    default: return;
    }
}

static void body_of(Stmt **b, int n) { for (int i = 0; i < n && !dead; i++) st(b[i]); }

/* ---------- loops ---------- */
typedef struct { int p, up; Lin y; } Bound;             /* place p stays <= y (up) or >= y */

/* a value that the loop does not change, computed without checks or marks */
static int still(Expr *e, const char *w, Lin *out) {
    switch (e->kind) {
    case EX_INT: case EX_LONG: *out = ev(e); return 1;
    case EX_IDENT: case EX_FIELD: case EX_INDEX: {
        if (e->kind == EX_IDENT && e->ident_kind != ID_VAR && e->ident_kind != ID_GLOBAL) { *out = num((int32_t)e->ival); return e->ident_kind != ID_TABLE && whole(e->type); }
        int p = place_of(e);
        if (p < 0 || w[p]) return 0;
        *out = get(p);
        return 1;
    }
    case EX_CALL:
        if (e->special == SP_MIN || e->special == SP_MAX) {
            Lin a, b;
            if (!whole(e->type) || !still(e->args[0], w, &a) || !still(e->args[1], w, &b)) return 0;
            *out = min_max(e, a, b);
            return out->n >= 0 && !dead;
        }
        if (e->special != SP_LEN) return 0;
        for (const Expr *a = e->args[0]; a->kind != EX_IDENT; a = a->a)      /* nothing in it is evaluated */
            if (!(a->kind == EX_FIELD && !a->via_handle && !a->via_ptr) && !(a->kind == EX_INDEX && a->static_ok && a->a->type->kind == TY_ARRAY)) return 0;
        if (e->args[0]->type->kind == TY_VECTOR) { int p = place_at(P_VECLEN, e->args[0]->field); if (p < 0 || w[p]) return 0; }
        *out = length_of(e->args[0]);
        return 1;
    case EX_CAST: {
        Lin a;
        if (!whole(e->type) || !whole(e->a->type) || e->type->kind == TY_BOOL || !still(e->a, w, &a)) return 0;
        *out = fit(e->type, a);
        return same(*out, a);
    }
    case EX_BINARY: {
        Lin a, b;
        if (!strchr("+-*", e->op[0]) || !whole(e->type) || !still(e->a, w, &a) || !still(e->b, w, &b)) return 0;
        *out = operate(e->type, e->op[0], a, b);
        return out->n >= 0;
    }
    }
    return 0;
}
/* e as a place the loop writes and a constant */
static int moving(Expr *e, const char *w, I *c) {
    *c = 0;
    while (e->kind == EX_CAST && whole(e->type) && whole(e->a->type)) e = e->a;
    if (e->kind == EX_BINARY && (e->op[0] == '+' || e->op[0] == '-') && !e->op[1] && e->b->kind == EX_INT) {
        *c = e->op[0] == '+' ? e->b->ival : -e->b->ival;
        e = e->a;
        while (e->kind == EX_CAST && whole(e->type) && whole(e->a->type)) e = e->a;
    }
    int p = place_of(e);
    return p >= 0 && w[p] ? p : -1;
}
typedef struct { Bound b[24]; int n; const char *w; } Bounds;
static void add_bound(Bounds *to, int p, int up, Lin y) {
    if (to->n == 24 || y.n < 0 || y.n > 3) return;
    int have = 0;
    for (int i = 0; i < to->n; i++) if (to->b[i].p == p && to->b[i].up == up) { have++; if (same(to->b[i].y, y)) return; }
    if (have < 3) to->b[to->n++] = (Bound){ p, up, y };
}
static void bounds_e(Expr *e, Bounds *to) {
    if (!e || to->n == 24) return;
    bounds_e(e->a, to); bounds_e(e->b, to); bounds_e(e->c, to);
    for (int i = 0; i < e->nargs; i++) bounds_e(e->args[i], to);
    if (e->kind == EX_BINARY && is_cmp(e->op) && whole(e->a->type) && whole(e->b->type)) {
        for (int side = 0; side < 2; side++) {
            Expr *x = side ? e->b : e->a, *y = side ? e->a : e->b;
            int less = e->op[0] == '<', more_ = e->op[0] == '>';
            if (side) { int t = less; less = more_; more_ = t; }
            I c;
            Lin l;
            int p = moving(x, to->w, &c);
            if (p < 0 || !still(y, to->w, &l)) continue;
            if (!more_) add_bound(to, p, 1, more(l, -c));
            if (!less) add_bound(to, p, 0, more(l, -c));
        }
    }
    if (e->kind == EX_INDEX && !e->unchecked && e->b) {
        I c;
        int p = moving(e->b, to->w, &c);
        if (p >= 0 && e->a->type && e->a->type->kind == TY_SLICE && e->a->kind == EX_IDENT) add_bound(to, p, 1, length_of(e->a));
    }
}
static void bounds_s(Stmt *s, Bounds *to) {
    if (!s) return;
    bounds_e(s->e, to); bounds_e(s->lhs, to);
    bounds_s(s->step, to); bounds_s(s->init, to); bounds_s(s->then, to); bounds_s(s->els, to);
    for (int i = 0; i < s->nbody; i++) bounds_s(s->body[i], to);
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) bounds_s(s->cases[i]->body[k], to);
}

static int has_continue(Stmt *s) {
    if (!s) return 0;
    if (s->kind == ST_CONTINUE) return 1;
    if (s->kind == ST_WHILE || s->kind == ST_FOR || s->kind == ST_FOREACH) return 0;
    for (int i = 0; i < s->nbody; i++) if (has_continue(s->body[i])) return 1;
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) if (has_continue(s->cases[i]->body[k])) return 1;
    return has_continue(s->then) || has_continue(s->els) || has_continue(s->catch_block);
}

/* the statements of a loop that every round comes to in turn, and what each writes */
typedef struct { Stmt *s; char *w; int skipped; } Part;       /* skipped: a `continue` before it may leave it out */
static Part *parts_of(Stmt *s, int *n) {
    Stmt *list[2] = { s->then, s->step };
    Part *part = NULL;
    for (int pass = 0; pass < 2; pass++) {
        *n = 0;
        for (int k = 0; k < 2; k++) {
            Stmt *b = list[k];
            if (!b) continue;
            int block = b->kind == ST_BLOCK && !b->is_parallel && !b->catch_block, skipped = 0;
            Stmt **each = block ? b->body : &b;
            for (int i = 0; i < (block ? b->nbody : 1); i++) {
                if (pass) {
                    char *w = mem((size_t)nplace + 1);
                    memset(w, 0, (size_t)nplace + 1);
                    ahead_s(each[i], w);
                    part[*n] = (Part){ each[i], w, skipped };
                    if (!k && has_continue(each[i])) skipped = 1;
                }
                ++*n;
            }
        }
        if (!pass) part = mem(sizeof *part * (size_t)(*n + 1));
    }
    return part;
}
/* does the loop change p only by adding the same to it once in every round? by how much? */
static int steady(const Part *part, int n, int p, const char *w, const char *in_cond, I *by) {
    Stmt *a = NULL;
    if (in_cond[p]) return 0;
    for (int i = 0; i < n; i++) {
        if (!part[i].w[p]) continue;
        if (a || part[i].skipped) return 0;
        a = part[i].s;
    }
    Lin l;
    if (!a || a->kind != ST_ASSIGN || a->catch_block || place_of(a->lhs) != p || (a->op[0] != '+' && a->op[0] != '-') || !a->op[1] || !still(a->e, w, &l) || l.n) return 0;
    *by = a->op[0] == '+' ? l.c : -l.c;
    return 1;
}

static I next_limit(I v, int up, Range all) {
    I best = up ? all.hi : all.lo;
    for (int i = 0; i < nlimit; i++) {
        if (up && limit[i] >= v && limit[i] < best) best = limit[i];
        if (!up && limit[i] <= v && limit[i] > best) best = limit[i];
    }
    return best;
}

/* what p must not pass for the condition e to hold, if that is the first thing it tests */
static Expr *end_of(Expr *e, int p, int up, const char *w, int *strict) {
    while (e->kind == EX_BINARY && !strcmp(e->op, "&&")) e = e->a;
    if (e->kind != EX_BINARY) return NULL;
    if (!is_cmp(e->op) || e->op[0] == '=' || e->op[0] == '!') return NULL;
    int less = e->op[0] == '<';
    Expr *x = less == up ? e->a : e->b, *y = less == up ? e->b : e->a;
    Lin l;
    if (x->kind != EX_IDENT || place_of(x) != p || !whole(y->type) || y->type->kind == TY_LONG || y->type->kind == TY_ULONG) return NULL;
    *strict = !e->op[1];
    return still(y, w, &l) ? y : NULL;
}

static void a_loop(Stmt *s) {
    if (s->kind == ST_FOR && s->init) st(s->init);
    if (dead) return;
    if (nloop == 128) longjmp(give_up, 1);
    int from = nfact, np = nplace;
    char *w = mem((size_t)np + 1);
    memset(w, 0, (size_t)np + 1);
    char *in_cond = mem((size_t)np + 1);
    memset(in_cond, 0, (size_t)np + 1);
    ahead_e(s->e, in_cond);
    int nparts;
    Part *part = parts_of(s, &nparts);
    for (int p = 0; p < np; p++) {
        w[p] = in_cond[p];
        for (int i = 0; i < nparts; i++) w[p] |= part[i].w[p];
    }
    if (s->kind == ST_FOREACH) { Place p = { .cls = P_LOCAL, .root = s->var }; forget_path(&p, w); }

    Hint *h = NULL;
    for (int i = 0; i < nhint; i++) if (hint[i].s == s) h = &hint[i];
    if (!h) {
        Hint n = { .s = s, .mode = mem((size_t)np + 1), .r = mem(sizeof(Range) * (size_t)(np + 1)) };
        memset(n.mode, 0, (size_t)np + 1);
        ADD(hint, nhint, chint, n);
        h = &hint[nhint - 1];
    }
    int hi_at = (int)(h - hint);
    enum { OPEN, STEADY, FREE, GONE };
    I *by = mem(sizeof(I) * (size_t)(np + 1));
    char *grew = mem((size_t)np + 1);
    memset(grew, 0, (size_t)np + 1);
    Bounds bs = { .w = w };
    bounds_e(s->e, &bs); bounds_s(s->step, &bs); bounds_s(s->then, &bs);
    int nb = 0;
    for (int i = 0; i < bs.n; i++) {
        Bound b = bs.b[i];
        if (env[b.p].n < 0) continue;
        if (b.up ? prove_le(env[b.p], b.y) : prove_le(b.y, env[b.p])) bs.b[nb++] = b;
    }
    /* what grows does not get smaller, and the other way round: found out in the first round */
    Lin *start = mem(sizeof *start * (size_t)(np + 1));
    memcpy(start, env, sizeof *start * (size_t)np);
    for (int p = 0; p < np; p++) {
        if (!w[p]) continue;
        h = &hint[hi_at];
        Range r = range(start[p]);
        if (start[p].n < 0) { h->mode[p] = GONE; continue; }
        if (h->mode[p] == GONE) continue;
        if (place[p].cls == P_ALIVE) { if (h->mode[p] != GONE) h->mode[p] = FREE; continue; }
        if (h->mode[p] == OPEN) {
            by[p] = 0;
            h->mode[p] = steady(part, nparts, p, w, in_cond, &by[p]) ? STEADY : FREE;
            h->r[p] = r;
        } else {
            if (h->mode[p] == STEADY) { if (!steady(part, nparts, p, w, in_cond, &by[p])) h->mode[p] = FREE; }
            put_range(&h->r[p], r);
        }
        if (h->mode[p] == FREE) {
            for (int up = 0; up < 2; up++) if (bs.n < 24 && nb < 24 && start[p].n > 0) { bs.b[nb++] = (Bound){ p, up, start[p] }; }
        }
    }
    State before = save(from, NONE);
    char *was_wrote = watch();
    for (int round = 0;; round++) {
        step();
        undo(from);
        load(&before);
        h = &hint[hi_at];
        Lin t = fresh(0, (I)1 << 62);
        Lin *head = mem(sizeof *head * (size_t)(np + 1));
        for (int p = 0; p < np; p++) {
            if (!w[p]) continue;
            Range all = place[p].cls == P_VECLEN ? (Range){ 0, INT32_MAX } : kind_range(place[p].type);
            if (h->mode[p] == GONE) env[p] = NONE;
            else if (place[p].cls == P_ALIVE) env[p] = num(1);
            else if (h->mode[p] == STEADY) {
                env[p] = plus(start[p], t, by[p]);
                if (env[p].n < 0) { h->mode[p] = FREE; env[p] = fresh(h->r[p].lo, h->r[p].hi); }
                else { assume(more(env[p], -all.hi)); assume(plus(num(all.lo), env[p], -1)); }
            } else env[p] = h->r[p].lo == h->r[p].hi ? num(h->r[p].lo) : fresh(h->r[p].lo, h->r[p].hi);
            head[p] = env[p];
        }
        for (int i = 0; i < nb; i++) {
            Lin v = head[bs.b[i].p];
            if (hint[hi_at].mode[bs.b[i].p] == GONE) continue;
            if (bs.b[i].up) assume_le(v, bs.b[i].y); else assume_le(bs.b[i].y, v);
        }
        Loop *l = &loop[nloop];
        memset(l, 0, sizeof *l);
        l->mark = from;
        State leave = { .dead = 1 };
        if (s->kind == ST_FOREACH) leave = save(from, NONE);
        else if (s->e) {
            State yes;
            /* `from` is where the walk goes back to, so the head's facts are saved along */
            cond(s->e, from, &yes, &leave);
            load(&yes);
        }
        nloop++;
        st(s->then);
        nloop--;
        l = &loop[nloop];
        push_state(&l->cont, save(from, NONE));
        join(l->cont.s, l->cont.n, from);
        /* the facts of the head are among those of every path; join keeps some of them, the bounds are needed again */
        if (!dead && s->step) st(s->step);
        seen(w);
        int again = 0;
        h = &hint[hi_at];
        if (!dead) {
            for (int i = 0; i < nb; i++) {
                Bound b = bs.b[i];
                if (h->mode[b.p] == GONE) continue;
                if (env[b.p].n >= 0 && (b.up ? prove_le(env[b.p], b.y) : prove_le(b.y, env[b.p]))) continue;
                bs.b[i--] = bs.b[--nb];
                again = 1;
            }
            for (int p = 0; p < np; p++) {
                if (!w[p] || h->mode[p] == GONE) continue;
                if (env[p].n < 0) { h->mode[p] = GONE; again = 1; continue; }
                if (place[p].cls == P_ALIVE) continue;
                Range all = place[p].cls == P_VECLEN ? (Range){ 0, INT32_MAX } : kind_range(place[p].type), r = range(env[p]), *have = &h->r[p];
                if (r.lo < all.lo) r.lo = all.lo;       /* a sum of ranges can be wider than its type; a value cannot */
                if (r.hi > all.hi) r.hi = all.hi;
                if (h->mode[p] == STEADY) {
                    if (same(env[p], plus(head[p], num(by[p]), 1))) continue;
                    h->mode[p] = FREE;
                    again = 1;
                }
                if (r.lo < have->lo) { have->lo = grew[p] > 3 ? all.lo : next_limit(r.lo, 0, all); grew[p]++; again = 1; }
                if (r.hi > have->hi) { have->hi = grew[p] > 3 ? all.hi : next_limit(r.hi, 1, all); grew[p]++; again = 1; }
            }
        }
        if (!again) {
            unwatch(was_wrote);
            memset(&s->counted, 0, sizeof s->counted);
            /* a `for` with nothing else in its condition: others are mostly over before what it takes to begin is worth it */
            for (int p = 0; p < np && s->kind == ST_FOR && s->e && s->e->kind == EX_BINARY && is_cmp(s->e->op); p++)
                if (w[p] && h->mode[p] == STEADY && !dead && place[p].cls == P_LOCAL && !place[p].depth && place[p].type->kind != TY_LONG && place[p].type->kind != TY_ULONG) {
                    Expr *to = end_of(s->e, p, by[p] > 0, w, &s->counted.strict);
                    if (!to || !by[p] || by[p] > INT32_MAX || by[p] < -INT32_MAX) continue;
                    s->counted.var = (Var *)place[p].root;
                    s->counted.by = (int64_t)by[p];
                    s->counted.to = to;
                    for (int i = 0; i < nparts; i++) if (part[i].w[p]) s->counted.at = part[i].s;
                    Lin n;
                    s->counted.rounds = 0;
                    if (still(to, w, &n) && !n.n && !start[p].n && cb_smaller(s->then, CB_SHORT_LOOP)) {
                        I span = by[p] > 0 ? n.c - start[p].c - s->counted.strict : start[p].c - n.c - s->counted.strict, k = span / (by[p] > 0 ? by[p] : -by[p]) + 1;
                        if (span >= 0 && k <= 64) s->counted.rounds = (int)k;
                    }
                    ADD(smarked, nsmarked, csmarked, s);
                    break;
                }
            push_state(&l->brk, leave);
            l = &loop[nloop];
            if (l->brk.n) join(l->brk.s, l->brk.n, from); else { undo(from); dead = 1; }
            return;
        }
        if (round > 40) longjmp(give_up, 1);
    }
}

static void st(Stmt *s) {
    if (!s || dead) return;
    step();
    s->walked = walks;
    if (s->is_parallel) {
        int m = nfact;
        Lin hi = NONE;
        if (s->kind == ST_FOR) { st(s->init); hi = ev(s->range_end); }
        if (dead) return;
        char *w = mem((size_t)nplace + 1);
        memset(w, 0, (size_t)nplace + 1);
        for (int i = 0; i < nplace; i++) w[i] = memory(i) || place[i].cls == P_ALIVE;
        ahead_s(s->then, w);
        for (int i = 0; i < s->nbody; i++) ahead_s(s->body[i], w);
        if (s->var) { Place p = { .cls = P_LOCAL, .root = s->var }; forget_path(&p, w); }
        Lin lo = NONE;
        int own = -1;
        if (s->kind == ST_FOR) {
            Place p = { .cls = P_LOCAL, .root = s->init->var };
            own = find_place(&p, 0);
            if (own >= 0) lo = env[own];
        }
        forget_all(w);
        State before = save(m, NONE);
        char *was_wrote = watch();
        int was = in_parallel, had = nloop;
        in_parallel = 1;
        if (nloop == 128) longjmp(give_up, 1);
        memset(&loop[nloop], 0, sizeof loop[0]);
        loop[nloop++].mark = m;
        if (s->kind == ST_BLOCK) {
            for (int i = 0; i < s->nbody; i++) { st(s->body[i]); undo(m); load(&before); }
        } else {
            if (own >= 0) {
                env[own] = fresh(INT32_MIN, INT32_MAX);
                if (lo.n >= 0) assume_le(lo, env[own]);
                if (hi.n >= 0) assume_le(more(env[own], 1), hi);
            }
            st(s->then);
        }
        nloop = had;
        in_parallel = was;
        undo(m);
        load(&before);
        seen(w);
        unwatch(was_wrote);
        return;
    }
    if (s->phase_pct) {
        int m = nfact;
        core(s);
        dead = 0;
        undo(m);
        char *w = mem((size_t)nplace + 1);
        memset(w, 0, (size_t)nplace + 1);
        ahead_s(s, w);
        forget_all(w);
        if (s->catch_block) {
            State before = save(m, NONE);
            st(s->catch_block);
            dead = 0;
            undo(m);
            load(&before);
        }
        return;
    }
    switch (s->kind) {
    case ST_BLOCK: body_of(s->body, s->nbody); return;
    case ST_IF: {
        int m = nfact;
        State yes, no, end[2];
        cond(s->e, m, &yes, &no);
        load(&yes);
        st(s->then);
        end[0] = save(m, NONE);
        undo(m);
        load(&no);
        if (s->els) st(s->els);
        end[1] = save(m, NONE);
        join(end, 2, m);
        return;
    }
    case ST_WHILE: case ST_FOR: case ST_FOREACH: a_loop(s); return;
    case ST_BREAK: case ST_CONTINUE:
        if (!nloop) longjmp(give_up, 1);
        push_state(s->kind == ST_BREAK ? &loop[nloop - 1].brk : &loop[nloop - 1].cont, save(loop[nloop - 1].mark, NONE));
        dead = 1;
        return;
    case ST_SWITCH: {
        Lin v = ev(s->e);
        if (dead) return;
        int m = nfact, has_default = 0;
        States end = { 0 };
        State before = save(m, NONE);
        for (int i = 0; i < s->ncases; i++) {
            Case *c = s->cases[i];
            undo(m);
            load(&before);
            if (c->is_default) has_default = 1;
            else if (v.n >= 0 && c->nlabels) {
                I lo = BIG, hi = -BIG;
                for (int k = 0; k < c->nlabels; k++) {
                    I x = c->labels[k]->ival;
                    if (whole(s->e->type) && s->e->type->kind != TY_LONG) x = fit(s->e->type, num(x)).c;
                    if (x < lo) lo = x;
                    if (x > hi) hi = x;
                }
                if (whole(s->e->type)) { assume(more(v, -hi)); assume(plus(num(lo), v, -1)); }
            }
            body_of(c->body, c->nbody);
            push_state(&end, save(m, NONE));
        }
        undo(m);
        if (!has_default) push_state(&end, before);
        if (end.n) join(end.s, end.n, m); else dead = 1;
        return;
    }
    }
    if (!s->catch_block) { core(s); return; }
    int m = nfact;
    char *w = mem((size_t)nplace + 1);
    memset(w, 0, (size_t)nplace + 1);
    Stmt plain = *s;
    plain.catch_block = NULL;
    ahead_s(&plain, w);
    State before = save(m, NONE), end[2];
    char *was = watch();
    core(s);
    end[0] = save(m, NONE);
    undo(m);
    load(&before);
    seen(w);
    unwatch(was);
    forget_all(w);
    st(s->catch_block);
    end[1] = save(m, NONE);
    join(end, 2, m);
}

/* ---------- a function ---------- */
static long size;
static void add_limit(I v) {
    if (nlimit > 60) return;
    for (int i = 0; i < nlimit; i++) if (limit[i] == v) return;
    ADD(limit, nlimit, climit, v);
}
static void drop_row(Expr *e) {
    Row *r = row_of(e);
    if (!r) return;
    Type *t = r->v->type;
    while (t->kind == TY_ARRAY) t = t->elem;
    Range all = kind_range(t);
    r->lo = all.lo; r->hi = all.hi;
}
static void untrack(Expr *e) {
    while (e->kind == EX_FIELD || (e->kind == EX_INDEX && e->a->type && e->a->type->kind == TY_ARRAY)) { if (e->via_handle || e->via_ptr) return; e = e->a; }
    if (e->kind == EX_IDENT && e->ident_kind == ID_VAR && tracked(e->var)) ADD(known, nknown, cknown, e->var);
}
/* Is there a call or a `new` that runs and has not been judged? What it does would be unknown to all that follows. */
static int missed(Expr *e) {
    if (!e || e->walked == 2) return 0;
    if (!e->walked && (e->kind == EX_NEW || e->kind == EX_CALL || e->kind == EX_CALLP)) return 1;
    for (int i = 0; i < e->nargs; i++) if (missed(e->args[i])) return 1;
    if (missed(e->a)) return 1;
    if (e->a && e->a->walked == 2) return 0;
    int may_not = e->walked && (e->kind == EX_COND || e->kind == EX_CATCH || (e->kind == EX_BINARY && (!strcmp(e->op, "&&") || !strcmp(e->op, "||"))));
    return (!(may_not && e->b && !e->b->walked) && missed(e->b)) || (!(may_not && e->c && !e->c->walked) && missed(e->c));
}
static int missed_s(Stmt *s) {
    if (!s || s->walked != walks) return 0;
    if (missed(s->e) || missed(s->range_end) || (!(s->e && s->e->walked == 2) && missed(s->lhs))) return 1;
    if (missed_s(s->init) || missed_s(s->step) || missed_s(s->then) || missed_s(s->els) || missed_s(s->catch_block)) return 1;
    for (int i = 0; i < s->nbody; i++) if (missed_s(s->body[i])) return 1;
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) if (missed_s(s->cases[i]->body[k])) return 1;
    return 0;
}
static void look_s(Stmt *s, int pass);
static void look_e(Expr *e, int pass) {
    if (!e) return;
    size++;
    if (!pass) e->safe = e->walked = 0;                              /* of an earlier walk */
    look_e(e->a, pass); look_e(e->b, pass); look_e(e->c, pass);
    int fills = e->kind == EX_CALL && e->special == SP_FILL && e->args[0]->kind == EX_VIEW;      /* the row takes that value */
    for (int i = 0; i < e->nargs; i++) look_e(fills && !i ? e->args[0]->a : e->args[i], pass);
    if (e->ident_kind == ID_FUNC && e->fn && e->kind == EX_IDENT) e->fn->entry = 1;
    if (!pass) {
        if (e->special == SP_VIEW) raw_views = 1;
        /* unsafe code may keep the address of what it is given */
        if (e->kind == EX_CALL && e->fn && e->fn->wild) for (int i = 0; i < e->nargs; i++) if (e->args[i]->kind == EX_VIEW && !e->args[i]->type->readonly) untrack(e->args[i]->a);
        if (e->kind == EX_ADDR) { drop_row(e->a); untrack(e->a); }
        if (e->kind == EX_CAST && e->cast_to && e->cast_to->kind == TY_PTR && e->a->type && e->a->type->kind == TY_ARRAY) { drop_row(e->a); untrack(e->a); }
        if ((e->kind == EX_VIEW || e->kind == EX_PART) && e->type && !e->type->readonly) drop_row(e->a);
        if ((e->kind == EX_INT || e->kind == EX_LONG) && whole(e->type)) { add_limit(e->ival); add_limit((I)e->ival - 1); }
        return;
    }
    Place p;
    if (whole(e->type) && resolve(e, &p)) find_place(&p, 1);
    if (e->type && e->type->kind == TY_VECTOR && e->kind == EX_IDENT && e->ident_kind == ID_GLOBAL) { Place q = { .cls = P_VECLEN, .root = e->field }; find_place(&q, 1); }
    if (e->kind == EX_FIELD && e->via_handle && e->a->kind == EX_IDENT && e->a->ident_kind == ID_VAR && !e->a->var->is_ref && tracked(e->a->var)) {
        Place q = { .cls = P_ALIVE, .root = e->a->var, .type = e->a->type };
        find_place(&q, 1);
    }
}
static void look_s(Stmt *s, int pass) {
    if (!s) return;
    size++;
    if (!pass) {
        s->safe = 0;
        s->counted.var = NULL;
        if (s->var) s->var->reused = 0;
    }
    if (!pass && s->kind == ST_DECL && s->var->type && s->var->type->kind == TY_ARRAY) {
        Type *t = s->var->type;
        while (t->kind == TY_ARRAY) t = t->elem;
        if (whole(t)) {
            Range all = kind_range(t);
            Row r = { s->var, s->is_unsafe ? all.lo : 0, s->is_unsafe ? all.hi : 0 };
            ADD(row, nrow, crow, r);
        }
    }
    if (pass && s->kind == ST_DECL && whole(s->var->type) && tracked(s->var)) { Place p = { .cls = P_LOCAL, .root = s->var, .type = s->var->type }; find_place(&p, 1); }
    look_e(s->e, pass); look_e(s->lhs, pass); look_e(s->range_end, pass);
    look_s(s->init, pass); look_s(s->step, pass); look_s(s->then, pass); look_s(s->els, pass); look_s(s->catch_block, pass);
    for (int i = 0; i < s->nbody; i++) look_s(s->body[i], pass);
    for (int i = 0; i < s->ninits; i++) look_e(s->inits[i], pass);
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) look_s(s->cases[i]->body[k], pass);
}

static void unmark(void) {
    for (int i = 0; i < nmarked; i++) marked[i]->safe = 0;
    for (int i = 0; i < nplace; i++) if (place[i].cls == P_ALIVE) ((Var *)place[i].root)->reused = 0;
    for (int i = 0; i < nsmarked; i++) { smarked[i]->safe = 0; smarked[i]->counted.var = NULL; }
}

/* 1: walked to the end; 0: too large or too strange, and nothing is marked */
static int walk(Func *f) {
    F = f;
    f->kept = NULL;
    f->nkept = 0;
    for (int i = 0; i < f->nparams; i++) f->params[i]->reused = 0;
    nplace = nrow = nknown = nlimit = nmarked = nsmarked = 0;
    size = 0;
    look_s(f->body, 0);
    look_s(f->body, 1);
    add_limit(CB_VIEW_MAX);
    add_limit(0);
    for (int i = 0; i < f->nparams; i++) {
        if (f->params[i]->type->kind != TY_SLICE) continue;
        Place p = { .cls = P_LEN, .root = f->params[i] };
        find_place(&p, 1);
    }
    work = 0;
    work_max = 4000 + 60 * size;
    int whole_ret = whole(f->ret);
    Range all = kind_range(f->ret);
    env = NULL;
    if (setjmp(give_up)) {
        unmark();
        F->walked = 0;
        if (whole_ret) F->gives = all;
        mem_reset();
        return 0;
    }
    env = mem(sizeof *env * (size_t)(nplace + 1));
    char *base = wrote = mem((size_t)nplace + 1);
    memset(base, 0, (size_t)nplace + 1);
    for (row_round = 0;; row_round++) {
        work = 0;
        wrote = base;
        f->walked = ++walks;
        nsym = nfact = ntrail = nhint = nloop = in_parallel = dead = rows_grew = 0;
        given = (Range){ BIG, -BIG };
        for (int i = 0; i < nplace; i++) env[i] = NONE;
        for (int i = 0; i < f->nparams; i++) {
            Var *v = f->params[i];
            int slice = v->type->kind == TY_SLICE;
            if (!slice && !whole(v->type)) continue;
            int p = place_at(slice ? P_LEN : P_LOCAL, v);
            if (p < 0) continue;
            Range r = slice ? (Range){ 0, CB_VIEW_MAX } : kind_range(v->type);
            if (f->takes && !f->entry && f->takes[i].lo <= f->takes[i].hi) r = f->takes[i];
            if (slice && v->type->one) r = (Range){ 1, 1 };
            env[p] = fresh(r.lo, r.hi);
        }
        st(f->body);
        if (!rows_grew) break;
    }
    if (missed_s(f->body)) longjmp(give_up, 1);
    if (whole_ret) f->gives = given.lo > given.hi ? all : given;
    for (int i = 0; i < nplace; i++)
        if (place[i].cls == P_ALIVE && ((Var *)place[i].root)->reused) PUSH(f->kept, f->nkept, (Var *)place[i].root);
    mem_reset();
    return 1;
}

/* CBANG_PROVE=say: which checks stay */
static int nsafe, nleft;
static void say_e(Expr *e) {
    if (!e) return;
    say_e(e->a); say_e(e->b); say_e(e->c);
    for (int i = 0; i < e->nargs; i++) say_e(e->args[i]);
    int check = (e->kind == EX_INDEX && !e->static_ok && !e->unchecked && e->a->type && e->a->type->kind != TY_PTR) || (e->kind == EX_FIELD && e->via_handle && !e->unchecked) || (e->kind == EX_PART && !e->unchecked);
    if (!check) return;
    if (e->safe) nsafe++;
    else { nleft++; fprintf(stderr, "%s:%d:%d: %s\n", e->loc.file ? e->loc.file : "", e->loc.line, e->loc.col, e->kind == EX_FIELD ? "handle" : "bounds"); }
}
static void say_s(Stmt *s) {
    if (!s) return;
    say_e(s->e); say_e(s->lhs); say_e(s->range_end);
    say_s(s->init); say_s(s->step); say_s(s->then); say_s(s->els); say_s(s->catch_block);
    for (int i = 0; i < s->nbody; i++) say_s(s->body[i]);
    for (int i = 0; i < s->ninits; i++) say_e(s->inits[i]);
    for (int i = 0; i < s->ncases; i++) for (int k = 0; k < s->cases[i]->nbody; k++) say_s(s->cases[i]->body[k]);
}

static int by_order(const void *a, const void *b) {      /* callers first */
    const Func *x = *(Func *const *)a, *y = *(Func *const *)b;
    return x->scc != y->scc ? (x->scc < y->scc ? 1 : -1) : x->index - y->index;
}

void cb_prove(Program *p) {
    cb_facts(p);
    const char *how = getenv("CBANG_PROVE");             /* before what the program says: 0, 1, test or say */
    if (!how) how = "";
    cb_prove_test = !strcmp(how, "test");
    if (*how ? !strcmp(how, "0") : !p->use_proofs) return;
    int n = p->nfuncs;
    Func **order = xalloc(sizeof *order * (size_t)(n + 1));
    memcpy(order, p->funcs, sizeof *order * (size_t)n);
    qsort(order, (size_t)n, sizeof *order, by_order);
    for (int i = 0; i < p->nmigrates; i++)
        for (int k = 0; k < p->migrates[i]->ncallees; k++) p->migrates[i]->callees[k]->entry = 1;
    for (int i = 0; i < n; i++) {
        Func *f = p->funcs[i];
        const char *s = f->name;
        if (f->is_export || f->island_entry || f->recursive || f->is_unsafe || !strcmp(s, "init") || !strcmp(s, "tick") || !strcmp(s, "cbang_restore") || !strcmp(s, "cbang_prewarm")) f->entry = 1;
        f->gives = kind_range(f->ret);
        if (f->is_export) for (int k = 0; k < f->nparams; k++) if (f->params[k]->type->kind == TY_SLICE) raw_views = 1;
        if (f->is_extern || !f->body) continue;
        size = 0;
        nplace = nrow = nknown = nlimit = 0;
        look_s(f->body, 0);                              /* functions whose address is taken */
    }
    for (int i = n - 1; i >= 0; i--) {                   /* what each gives back, callees first */
        Func *f = order[i];
        if (f->is_extern || f->is_unsafe || !f->body || !whole(f->ret)) continue;
        if (f->recursive) continue;
        walk(f);
    }
    for (int i = 0; i < n; i++) {
        Func *f = order[i];
        f->takes = f->nparams ? xalloc(sizeof *f->takes * (size_t)f->nparams) : NULL;
        for (int k = 0; k < f->nparams; k++) { f->takes[k].lo = BIG; f->takes[k].hi = -BIG; }
    }
    for (int i = 0; i < n; i++) {
        Func *f = order[i];
        if (f->is_extern || !f->body) continue;
        Range was = f->gives;
        int ok = !f->is_unsafe && walk(f);
        f->gives = was;                                  /* callers have used that */
        if (!strcmp(how, "say")) {
            nsafe = nleft = 0;
            say_s(f->body);
            fprintf(stderr, "%s: %d proven, %d left%s, work %ld of %ld\n", f->name, nsafe, nleft, ok ? "" : ", given up", work, work_max);
        }
        if (!ok) for (int k = 0; k < f->ncallees; k++) f->callees[k]->entry = 1;
    }
    free(order);
}
