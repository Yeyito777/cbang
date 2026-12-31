/* emit.c: lowers a checked C! program to C with every check written out.
 * The generated C must never rely on undefined behaviour. */
#include "cbang.h"
#include "cinc.h"
#include <ctype.h>
#ifdef _WIN32
#include "rt_win.h"
#else
#include "rt.h"
#endif
#include <math.h>

static Buf *out;
static Program *P;
static Func *F;
static int label, nvars;     /* numbers within one function, so that its C stays the same when another function changes */
static int light;           /* pieces that name only what they use (cb_emit_light) */
static int tgt[256];        /* where a failure jumps: 0 = leave the function, n = catch n */
static int ntgt;
static int loops[256];
static int nloops;

#define O(...) buf_printf(out, __VA_ARGS__)

/* calls between functions, seen as they are emitted: pairs of indexes into the
 * program's functions, from the one being emitted (calls_from) to its callee */
static int calls_from = -1;
static int *call_edges, ncall_edges;
static int call_unknown;    /* a call to a function not found by its index: everything is kept external */

static void note_call(Func *fn) {
    if (calls_from < 0) return;
    if (fn->index < 0 || fn->index >= P->nfuncs || P->funcs[fn->index] != fn) { call_unknown = 1; return; }
    PUSH(call_edges, ncall_edges, calls_from);
    PUSH(call_edges, ncall_edges, fn->index);
}

/* What a separately compiled piece may need at file scope, by the name its C has
 * for it: a piece gets those whose names occur in it, and what they name. */
typedef struct { const char *name, *text; int *needs, nneeds, scanned, piece; } Decl;
static Decl *decls;
static int ndecls, type_end, local_headers;
static char *uses_line;
static NameMap decl_at;     /* name -> its index + 1 */
static unsigned char decl_prefix[256][256];     /* most names in a body are locals, temporaries or C's own */

static void begin_decls(void) {
    ndecls = 0;
    nmap_clear(&decl_at);
    memset(decl_prefix, 0, sizeof decl_prefix);
}

static void decl(const char *name, const char *text) {
    if (!light && !local_headers) return;
    Decl d = { .name = name, .text = xstrdup(text), .piece = -1 };
    PUSH(decls, ndecls, d);
    nmap_put(&decl_at, name, (void *)(intptr_t)ndecls);
    decl_prefix[(unsigned char)name[0]][(unsigned char)name[1]] = 1;
}

/* the declarations that C names, each once, added to list */
static void named_in(const char *s, int **list, int *n) {
    char name[256];
    while (*s) {
        if (!isalpha((unsigned char)*s) && *s != '_') {
            if (isdigit((unsigned char)*s)) while (isalnum((unsigned char)*s) || *s == '_') s++;
            else s++;
            continue;
        }
        const char *b = s;
        while (isalnum((unsigned char)*s) || *s == '_') s++;
        size_t len = (size_t)(s - b);
        if (!decl_prefix[(unsigned char)b[0]][len > 1 ? (unsigned char)b[1] : 0]) continue;
        char *key = len < sizeof name ? name : xalloc(len + 1);
        memcpy(key, b, len);
        key[len] = 0;
        int d = (int)(intptr_t)nmap_get(&decl_at, key) - 1;
        if (key != name) free(key);
        if (d >= 0) PUSH(*list, *n, d);
    }
}

static int cmp_decl(const void *a, const void *b) {
    return *(const int *)a - *(const int *)b;
}

/* Follow every name, then keep the order in which emit_types defined
 * the structs. A child can point back to an owner that embeds it by
 * value. Walking the names depth first can put either one first. */
static void put_decls(Buf *b, const char *body, int piece) {
    int *list = NULL, n = 0, used = 0, *types = NULL, ntypes = 0;
    named_in(body, &list, &n);
    for (int i = 0; i < n; i++) {
        Decl *d = &decls[list[i]];
        if (d->piece == piece) continue;
        d->piece = piece;
        /* Keep independent tables and prototypes in order of use, so
         * moving one in the source does not recompile its callers. */
        if (list[i] < type_end) PUSH(types, ntypes, list[i]);
        else list[used++] = list[i];
        if (!d->scanned) {
            d->scanned = 1;
            named_in(d->text, &d->needs, &d->nneeds);
        }
        for (int k = 0; k < d->nneeds; k++)
            if (decls[d->needs[k]].piece != piece) PUSH(list, n, d->needs[k]);
    }
    if (ntypes > 1) qsort(types, (size_t)ntypes, sizeof *types, cmp_decl);
    for (int i = 0; i < ntypes; i++) buf_puts(b, decls[types[i]].text);
    free(types);
    for (int i = 0; i < used; i++) buf_puts(b, decls[list[i]].text);
    free(list);
}
static int abroad = 1;        /* what is written now is read where C's headers are not: pointers to what is C's are void * */
static CInc *border;        /* the file of the function being written, if it knows C's names */
static int names_c;         /* what was written since this was 0 has something of C's in it, which only that file knows */

static const char *sname(StructDecl *sd) {
    if (sd->c_key) { const char *n = cinc_spell(sd); names_c = 1; return n ? n : "__auto_type"; }
    return xfmt("struct %s_%s", sd->is_old ? "O" : "S", cb_cname(sd->name));
}

static const char *cdecl(Type *t, const char *name);

/* does it point to what only C's headers know? */
static int to_c(Type *t) {
    if (t->kind != TY_CFUNC && t->kind != TY_PTR) return 0;
    while (t->kind == TY_PTR || t->kind == TY_ARRAY) t = t->elem;
    int is = t->kind == TY_CFUNC || t->kind == TY_COTHER || (t->kind == TY_STRUCT && t->sd->c_key);
    names_c |= is;
    return is;
}
static int row_to_c(Type *t) { while (t->kind == TY_ARRAY) t = t->elem; return to_c(t); }

/* the C type of a non-array C! type */
static const char *ctype(Type *t) {
    if (to_c(t) && abroad) return "void *";
    switch (t->kind) {
    case TY_LONG: return "int64_t";
    case TY_UINT: return "uint32_t";
    case TY_ULONG: return "uint64_t";
    case TY_SHORT: return "int16_t";
    case TY_USHORT: return "uint16_t";
    case TY_SBYTE: return "int8_t";
    case TY_DOUBLE: return "double";
    case TY_INT: case TY_ERR: case TY_ENUM: return "int32_t";
    case TY_FLOAT: return "float";
    case TY_BOOL: case TY_BYTE: return "uint8_t";
    /* T& is a view of one element in check.c. Passing its constant length too
     * can push arguments onto the stack in every call of a hot loop. */
    case TY_SLICE: return t->one ? "void *" : "CbSlice";
    case TY_HANDLE: case TY_NULL: return "CbHandle";
    case TY_STRUCT: return sname(t->sd);
    case TY_PTR: {
        if (t->elem->kind == TY_STRUCT && t->elem->sd->c_key && !cinc_spell(t->elem->sd)) return "__auto_type";
        /* A stepped grid points to a row. Keep the dimensions in the type so
         * its temporary's name can follow it, just like any other pointer. */
        if (t->elem->kind == TY_ARRAY) return xfmt("%s__typeof__(%s) *", t->readonly ? "const " : "", cdecl(t->elem, ""));
        return xfmt("%s%s%s*", t->readonly && t->elem->kind != TY_PTR ? "const " : "", ctype(t->elem), t->readonly && t->elem->kind == TY_PTR ? "const " : " ");
    }
    case TY_CFUNC: return t->name && !t->bare ? t->name : "void *";
    case TY_COTHER: names_c = 1; return "__auto_type";
    case TY_VOID: return "void";
    default: return "int32_t";
    }
}

static const char *cdecl(Type *t, const char *name) {
    if (t->kind == TY_ARRAY) return cdecl(t->elem, xfmt("%s[%d]", name, t->count));
    return xfmt("%s %s", ctype(t), name);
}

/* a variable's number in its function: its parameters come first, then as they are met */
static int vnum(Var *v) {
    if (F && v->fn != F) { v->fn = F; v->num = ++nvars; }
    return v->num;
}

static const char *vname(Var *v) {
    if (v->is_ref || v->borrowed) return xfmt("(*l_%s_%d)", v->name, vnum(v));
    return xfmt("l_%s_%d", v->name, vnum(v));
}

static const char *fname(void) { return F->name; }

static int in_parallel;         /* in the body of a parallel statement, a function of its own */
static int64_t in_frame;        /* bytes of the arrays and structs in scope in the C that is being written; Func.locals: the most there were */
static void takes_frame(Type *t) {
    int64_t align, bytes = t->kind == TY_ARRAY || t->kind == TY_STRUCT ? cb_type_layout(t, &align) : 0;
    if (in_parallel || bytes <= 0) return;      /* a parallel body is a function of its own, which only the host calls */
    in_frame += bytes;
    if (in_frame > F->locals) F->locals = in_frame;
}

/* A loop in which only rounds spend the budget (its own and those of loops in it) holds it in a local, __left:
 * counting a round is then not a load and a store. It is given back wherever the loop is left. */
static int held;                /* 1 + how many failure targets there were where that loop began, or 0 */
/* What a function's C says about the rest of the program. In a light build
 * places, numbers and lines are names that the linker fills in, so that the C
 * of a function that did not change does not change either. */
static const char *own_name(Func *f) { return f->is_migrate ? xfmt("mig_%s", cb_cname(f->mig_type)) : cb_cname(f->name); }
/* A function named mig_T can coexist with a migration of T. cb_cname
 * reserves cbm_ followed by a non-digit for names generated here. */
static const char *line_name(Func *f) { return f->is_migrate ? xfmt("cbm_mig_%s", cb_cname(f->mig_type)) : cb_cname(f->name); }
static const char *pool_of(StructDecl *sd) { return light ? xfmt("%s_%s", sd->is_old ? "po" : "pi", cb_cname(sd->name)) : xfmt("%d", sd->index); }
static const char *vec_of(Type *t) {
    int i = t->storage - P->nstructs - 1;
    if (!light || t->kind != TY_VECTOR) return xfmt("%d", t->storage);
    return xfmt("%s_%s", i >= 0 && i < P->nstorage && P->storage[i] == t ? "pv" : "pw", cb_cname(t->storage_name + strlen("!vec_")));
}
static const char *depth_of(Func *f) { return light ? xfmt("dp_%s", cb_cname(f->name)) : xfmt("%d", f->depth_slot); }
static const char *global_at(Field *f) {
    if (!light) return xfmt("st->f_%s", cb_cname(f->name));
    return xfmt("(*(%s)(st + go_%s))", cdecl(f->type, f->type->kind == TY_ARRAY ? "(*)" : "*"), cb_cname(f->name));
}
static const char *state_decl(void) {
    return light ? "char *st = (char *)c->state; (void)st;\n" : "struct S_state *st = (struct S_state *)c->state; (void)st;\n";
}
/* the statement that says where an Error was raised */
static const char *raised(const char *code, int line) {
    if (light) return xfmt("cb_raise_at(c, %s, &ln_%s, %d);", code, line_name(F), line - F->loc.line);
    if (local_headers && calls_from >= 0) {
        uses_line[calls_from] = 1;
        return xfmt("cb_raise(c, %s, \"%s\", cb_line_%s + %d);", code, fname(), line_name(F), line - F->loc.line);
    }
    return xfmt("cb_raise(c, %s, \"%s\", %d);", code, fname(), line);
}
/* A counted loop has no test of the budget in it. If there is not enough for all its rounds, its bound is moved to
 * where the budget ends. Where it is left, its rounds so far are taken off: `var` has come `by` further in each. */
static Stmt *paid;              /* the loop */
static int paid_past;           /* after the statement that adds: the round is not over, but var has come further */
static void unproven(Loc loc, const char *what);
static const char *settle(void) {
    if (!paid) return "";
    int64_t by = paid->counted.by;
    const char *sum = by > 0 ? xfmt("(int64_t)%s - __from", vname(paid->counted.var)) : xfmt("__from - (int64_t)%s", vname(paid->counted.var));
    if (by < 0) by = -by;
    const char *n = xfmt("%s%s", by == 1 ? sum : xfmt("(%s) / %lld", sum, (long long)by), paid_past ? " - 1" : "");
    if (cb_prove_test) {
        Buf *was = out, b = { 0 };
        out = &b;
        O("if (%s != __rounds || (%d && __rounds > %d)) ", n, paid->counted.rounds, paid->counted.rounds);
        unproven(paid->loc, "rounds");
        out = was;
        return xfmt("%s __left -= %s; ", b.p, n);
    }
    return xfmt("__left -= %s; ", n);
}
static const char *give_back(void) { return held ? xfmt("%sc->budget = __left; ", settle()) : ""; }

static Loc paid_for;            /* CBANG_PROVE=test: the loop whose end is evaluated again, which cannot fail */
static void jump(const char *code) {
    int t = tgt[ntgt - 1], leaves = 0;
    if (t < 0) { unproven(paid_for, "end of the loop"); return; }
    for (int i = 0; i < held - 1; i++) if (tgt[i] == t) leaves = 1;
    if (t == 0) O("{ __e = %s; %sgoto __out; }", code, leaves ? give_back() : "");
    else O("{ __e%d = %s; %sgoto __catch%d; }", t, code, leaves ? give_back() : "", t);
}

static void raise(const char *code, int line) {
    O("{ %s ", raised(code, line));
    jump(code);
    O(" }");
}

/* CBANG_PROVE=test: a check that prove.c leaves out is made all the same, and must not fail */
static void unproven(Loc loc, const char *what) {
    char at[400];
    snprintf(at, sizeof at, "%s", loc.file ? loc.file : "");
    for (char *p = at; *p; p++) if (*p == '\\' || *p == '"' || *p == '%' || *p == '\n') *p = '_';
    if (cb_target_windows()) {
        const char *said = xfmt("unproven: %s:%d:%d: %s\\n", at, loc.line, loc.col, what);
        O("{ extern int _write(int, const void *, unsigned); extern void _exit(int); _write(2, \"%s\", sizeof \"%s\" - 1); _exit(134); }", said, said);
        return;
    }
    O("{ extern __attribute__((visibility(\"default\"))) int dprintf(int, const char *, ...); extern __attribute__((visibility(\"default\"))) void _exit(int); dprintf(2, \"unproven: %s:%d:%d: %s\\n\"); _exit(134); }", at, loc.line, loc.col, what);
}
static void raise_or(int proven, const char *code, Loc loc, const char *what) {
    if (proven) unproven(loc, what); else raise(code, loc.line);
}
static void emit_float(double f) {
    if (isnan(f)) { O("((float)NAN)"); return; }
    if (isinf(f)) { O(f > 0 ? "((float)INFINITY)" : "(-(float)INFINITY)"); return; }
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%.9g", f);
    if (!strpbrk(tmp, ".e")) strcat(tmp, ".0");
    O("(%sf)", tmp);
}

static void emit_double(double d) {
    if (isnan(d)) O("((double)NAN)");
    else if (isinf(d)) O(d > 0 ? "((double)INFINITY)" : "(-(double)INFINITY)");
    else O("(%a)", d);
}

static void emit_long(int64_t v) {
    if (v == INT64_MIN) O("INT64_MIN");
    else O("(%lldLL)", (long long)v);
}

static void emit_int(int64_t v) {
    if ((int32_t)v == INT32_MIN) O("(-2147483647 - 1)");
    else O("(%d)", (int32_t)v);
}

static void emit_const(Type *t, int64_t i, double f) {
    if (t->kind == TY_DOUBLE) emit_double(f);
    else if (t->kind == TY_LONG) emit_long(i);
    else if (t->kind == TY_UINT || t->kind == TY_ULONG) O("%lluULL", (unsigned long long)i);
    else if (t->kind == TY_FLOAT) emit_float(f);
    else emit_int(i);
}

static void emit_cstring(const char *s, size_t n) {
    O("\"");
    for (const char *end = s + n; s < end; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') O("\\%c", ch);
        else if (ch == '\n') O("\\n");
        else if (ch == '\t') O("\\t");
        else if (ch < 32 || ch > 126) O("\\%03o", ch);
        else O("%c", ch);
    }
    O("\"");
}

static void ee(Expr *e);
static void ee_place(Expr *e);

/* A place of C's as what it is here: `before` it is written and after. The
 * bytes are the same; the C type can be another (char, an enum, a pointer that
 * is a void * where the headers are not known). */
static void as_ours(Expr *e, int how, int is_place, int before) {
    if (how == CH_SAME) return;
    int through = how == CH_CAST && is_place;
    if (before) O(through ? "(*(%s)&" : "((%s)", through ? cdecl(e->type, "(*)") : ctype(e->type));
    else O(")");
}

static int has_place(Expr *e) {
    for (;; e = e->a) switch (e->kind) {
    case EX_IDENT: return 1;
    case EX_DEREF: return 1;
    case EX_FIELD: if (e->via_ptr || e->via_handle) return 1; break;
    case EX_INDEX: if (e->a->type->kind != TY_ARRAY) return 1; break;
    default: return 0;
    }
}

/* a member or a variable of C's, by C's name */
static void c_place(Expr *e) {
    if (e->kind == EX_IDENT) { O("%s", e->name); return; }
    O("(");
    ee(e->a);
    O(")%s%s", e->via_ptr ? "->" : ".", e->name);
}
static int how(Expr *e) { return e->kind == EX_IDENT ? e->cn->how : e->field->how; }
/* one that is written to only as C does it */
static int is_raw(Expr *e) { return ((e->kind == EX_IDENT && e->ident_kind == ID_C) || (e->kind == EX_FIELD && e->sd->c_key)) && how(e) == CH_RAW; }

/* A C function goes by another name here, so that its declaration cannot
 * clash with a header's; the ones compilers know are called as such, to be
 * compiled into the place that calls them. */
static const char *extern_name(Func *f) {
    static const char *const known[] = {
        "memcpy", "memmove", "memset", "memcmp", "memchr", "strlen", "strcmp", "strncmp", "strchr", "abs", "labs",
        "fabs", "fabsf", "sqrt", "sqrtf", "floor", "floorf", "ceil", "ceilf", "trunc", "truncf", "round", "roundf",
        "rint", "rintf", "nearbyint", "lrint", "copysign", "fmin", "fmax", "fma", "fmod", "sin", "cos", "tan", "exp", "log", "pow", NULL };
    const char *sep = strrchr(f->name, ':'), *name = f->c_name ? f->c_name : sep ? sep + 1 : f->name;
    if (!strncmp(name, "__builtin_", 10)) return name;
    for (int i = 0; known[i]; i++)
        if (!strcmp(name, known[i])) return xfmt("__builtin_%s", name);
    return xfmt("cx_%s", name);
}

int cb_extern_known(Func *f) { return !strncmp(extern_name(f), "__builtin_", 10); }

/* The value of a function that can fail comes back beside its Error, in two registers; a struct through a pointer. */
static int by_pair(Func *f) { return f->ret->kind != TY_VOID && f->ret->kind != TY_STRUCT && !f->is_unsafe && !f->is_migrate; }
static const char *pair_type(Type *t) {
    switch (t->kind) {
    case TY_HANDLE: case TY_NULL: return "CbR_h";
    case TY_FLOAT: return "CbR_f";
    case TY_DOUBLE: return "CbR_d";
    case TY_LONG: return "CbR_l";
    case TY_ULONG: return "CbR_ul";
    case TY_UINT: return "CbR_u";
    case TY_BOOL: case TY_BYTE: return "CbR_b";
    case TY_SHORT: return "CbR_s";
    case TY_USHORT: return "CbR_us";
    case TY_SBYTE: return "CbR_sb";
    case TY_PTR: case TY_CFUNC: return "CbR_p";
    default: return "CbR_i";
    }
}

/* The set of find_any and skip as a bit for each byte, when it is text or a constant table: not made at every
 * call. Up to 4 are compared one by one instead (cb_scan_in in rt.h). */
static int known_set(Expr *e, uint64_t has[4]) {
    if (e->kind == EX_VIEW) e = e->a;
    memset(has, 0, 4 * sizeof *has);
    int n = 0;
    if (e->kind == EX_IDENT && e->ident_kind == ID_TABLE && e->table->type->kind == TY_ARRAY && e->table->type->elem->kind == TY_BYTE) {
        Init *in = e->table->table;
        n = e->table->type->count;
        if (in->e) e = in->e;
        else for (int i = 0; i < in->n; i++) has[(in->items[i]->i & 255) >> 6] |= 1ull << (in->items[i]->i & 63);
        if (n > (in->e ? in->e->ival : in->n)) has[0] |= 1;     /* those not written are 0 */
    }
    if (e->kind == EX_STR) {
        const unsigned char *s = (const unsigned char *)e->name;
        if (!n) n = (int)e->ival;
        for (int64_t i = 0; i < e->ival; i++) has[s[i] >> 6] |= 1ull << (s[i] & 63);
    }
    return n > 4;
}

static void emit_call(Expr *e) {
    int id = ++label;
    if (e->is_print) {
        O("({ ");
        Buf fmt = { 0 };
        buf_puts(&fmt, "");
        Buf *save = out;
        int k = 0;
        Buf args = { 0 };
        buf_puts(&args, "");
        for (int i = 0; i < e->nargs; i++) {
            Expr *a = e->args[i];
            if (i) buf_puts(&fmt, " ");
            if (a->kind == EX_STR) {
                out = &fmt;
                const char *s = a->name;
                for (; *s; s++) {
                    unsigned char ch = (unsigned char)*s;
                    if (ch == '"' || ch == '\\') O("\\%c", ch);
                    else if (ch == '\n') O("\\n");
                    else if (ch == '\t') O("\\t");
                    else if (ch == '%') O("%%%%");
                    else if (ch < 32 || ch > 126) O("\\%03o", ch);
                    else O("%c", ch);
                }
                out = save;
                continue;
            }
            O("%s __a%d_%d = ", ctype(a->type), id, k);
            ee(a);
            O("; ");
            switch (a->type->kind) {
            case TY_SLICE:
                buf_puts(&fmt, "%.*s");
                buf_printf(&args, ", cb_textlen(__a%d_%d), (const char *)__a%d_%d.p", id, k, id, k);
                break;
            case TY_UINT: buf_puts(&fmt, "%u"); buf_printf(&args, ", __a%d_%d", id, k); break;
            case TY_ULONG: buf_puts(&fmt, "%llu"); buf_printf(&args, ", (unsigned long long)__a%d_%d", id, k); break;
            case TY_PTR: case TY_CFUNC: buf_puts(&fmt, "%lld"); buf_printf(&args, ", (long long)(intptr_t)__a%d_%d", id, k); break;
            case TY_LONG: buf_puts(&fmt, "%lld"); buf_printf(&args, ", (long long)__a%d_%d", id, k); break;
            case TY_DOUBLE: buf_puts(&fmt, "%.17g"); buf_printf(&args, ", __a%d_%d", id, k); break;
            case TY_FLOAT: buf_puts(&fmt, "%g"); buf_printf(&args, ", (double)__a%d_%d", id, k); break;
            case TY_BOOL: buf_puts(&fmt, "%s"); buf_printf(&args, ", __a%d_%d ? \"true\" : \"false\"", id, k); break;
            case TY_ERR: buf_puts(&fmt, "%s"); buf_printf(&args, ", c->host->errname(c, __a%d_%d)", id, k); break;
            case TY_HANDLE:
                buf_printf(&fmt, "%s#%%u", a->type->sd->name);
                buf_printf(&args, ", __a%d_%d.idx", id, k);
                break;
            case TY_ENUM: {
                /* print the member name */
                buf_puts(&fmt, "%s");
                buf_printf(&args, ", ((uint32_t)__a%d_%d < %du ? cb_enum_%s[__a%d_%d] : \"?\")", id, k,
                           a->type->ed->n, cb_cname(a->type->ed->name), id, k);
                break;
            }
            default: buf_puts(&fmt, "%d"); buf_printf(&args, ", (int)__a%d_%d", id, k); break;
            }
            k++;
        }
        O("c->host->print(c, \"%s\\n\"%s); })", fmt.p, args.p);
        return;
    }
    if (e->is_alive) {
        O("(cb_object(c, %s, ", pool_of(e->args[0]->type->sd));
        ee(e->args[0]);
        O(", sizeof(%s)) != 0)", sname(e->args[0]->type->sd));
        return;
    }
    if (e->sd && !e->fn && !e->bi) {    /* count(Type) */
        O("((int32_t)c->pools[%s].live)", pool_of(e->sd));
        return;
    }
    if (e->special == SP_PUSH || e->special == SP_RESIZE) {
        Type *t = e->args[0]->type;
        const char *pool = vec_of(t);
        const char *et = ctype(e->args[1]->type);
        O("({ %s __v%d = ", et, id);
        ee(e->args[1]);
        O("; int __c%d = cb_vec_resize(c, %s, ", id, pool);
        if (e->special == SP_PUSH) O("(int64_t)c->pools[%s].hi + 1", pool);
        else O("__v%d", id);
        O("); if (__c%d) { %s ", id, raised(xfmt("__c%d", id), e->loc.line));
        jump(xfmt("__c%d", id));
        O(" } ");
        if (e->special == SP_PUSH)
            O("*(%s *)cb_vec_at(&c->pools[%s], c->pools[%s].hi - 1) = __v%d; ", et, pool, pool, id);
        O("(void)0; })");
        return;
    }
    if (e->special == SP_MIN || e->special == SP_MAX) {
        const char *t = ctype(e->type);
        O("({ %s __a%d_0 = ", t, id);
        ee(e->args[0]);
        O("; %s __a%d_1 = ", t, id);
        ee(e->args[1]);
        O("; __a%d_0 %c __a%d_1 ? __a%d_0 : __a%d_1; })", id, e->special == SP_MIN ? '<' : '>', id, id, id);
        return;
    }
    if (e->special == SP_BITS) {
        int wide = e->args[0]->type->kind == TY_LONG || e->args[0]->type->kind == TY_ULONG;
        O("((%s)cb_%s%d(", ctype(e->type), e->name, wide ? 64 : 32);
        ee(e->args[0]);
        O("))");
        return;
    }
    if (e->special == SP_VIEW) {
        O("((CbSlice){ (void *)(");
        ee(e->args[0]);
        O("), (uint32_t)(");
        ee(e->args[1]);
        O(") })");
        return;
    }
    if (e->special == SP_MACRO) {
        names_c = 1;    /* the same macro in a caller's header may mean something else */
        O("%s(", e->name);
        for (int i = 0; i < e->nargs; i++) {
            if (i) O(", ");
            if (e->args[i]->kind == EX_STR) emit_cstring(e->args[i]->name, (size_t)e->args[i]->ival);
            else { O("("); ee(e->args[i]); O(")"); }
        }
        O(")");
        return;
    }
    if (e->special == SP_LEN) {
        Type *t = e->args[0]->type;
        if (t->kind == TY_VECTOR) { O("((int32_t)c->pools[%s].hi)", vec_of(t)); return; }
        if (t->kind == TY_ARRAY) { O("((void)("); ee(e->args[0]); O("), %d)", t->count); return; }
        O("((int32_t)(");
        ee(e->args[0]);
        O(").n)");
        return;
    }
    if (e->special == SP_COPY) {
        O("({ CbSlice __d%d = ", id);
        ee(e->args[0]);
        /* The checker groups the views together. Evaluate in source order,
         * so the destination offset runs before the source view. */
        if (e->nargs == 5) {
            O("; int32_t __at%d = ", id);
            ee(e->args[2]);
        }
        O("; CbSlice __s%d = ", id);
        ee(e->args[1]);
        if (e->nargs == 5) {
            O("; int32_t __from%d = ", id);
            ee(e->args[3]);
            O("; int32_t __n%d = ", id);
            ee(e->args[4]);
            O("; cb_copy(c, cb_part(__d%d, __at%d, __n%d, sizeof(%s)), cb_part(__s%d, __from%d, __n%d, sizeof(%s)), sizeof(%s)); })",
              id, id, id, ctype(e->args[0]->type->elem), id, id, id, ctype(e->args[0]->type->elem), ctype(e->args[0]->type->elem));
            return;
        }
        O("; cb_copy(c, __d%d, __s%d, sizeof(%s)); })", id, id, ctype(e->args[0]->type->elem));
        return;
    }
    if (e->special == SP_FILL) {
        const char *et = ctype(e->args[0]->type->elem);
        O("({ CbSlice __d%d = ", id);
        ee(e->args[0]);
        O("; %s __v%d = ", et, id);
        ee(e->args[1]);
        if (e->nargs == 4) {
            O("; int32_t __at%d = ", id);
            ee(e->args[2]);
            O("; int32_t __n%d = ", id);
            ee(e->args[3]);
            O("; __d%d = cb_part(__d%d, __at%d, __n%d, sizeof(%s))", id, id, id, id, et);
        }
        O("; c->budget -= __d%d.n / 16 + 1; for (uint32_t __k = 0; __k < __d%d.n; __k++) ((%s *)__d%d.p)[__k] = __v%d; (void)0; })", id, id, et, id, id);
        return;
    }
    O("({ ");
    Buf args = { 0 };
    buf_puts(&args, "");
    uint64_t has[4];
    int map = e->bi && e->bi->cfmt && (!strcmp(e->bi->name, "find_any") || !strcmp(e->bi->name, "skip")) && known_set(e->args[1], has);
    for (int i = 0; i < e->nargs; i++) {
        if (map && i == 1) {
            O("static const uint64_t __a%d_1[4] = { 0x%llxu, 0x%llxu, 0x%llxu, 0x%llxu }; ", id, (unsigned long long)has[0], (unsigned long long)has[1], (unsigned long long)has[2], (unsigned long long)has[3]);
            buf_printf(&args, ", __a%d_1", id);
            continue;
        }
        if (e->bi && e->bi->sig[i + 1] == 'W') {
            buf_printf(&args, ", fn_%s", cb_cname(e->args[i]->fn->name));
            note_call(e->args[i]->fn);
            continue;
        }
        if (e->fn && e->fn->c && e->args[i]->kind == EX_INT) {      /* some want a constant: _mm_slli_epi16(x, 3) */
            buf_printf(&args, ", (%lld)", (long long)e->args[i]->ival);
            continue;
        }
        int borrow = e->fn && i < e->fn->nparams && e->fn->params[i]->borrowed;
        Expr *a = e->args[i];
        if (borrow && F && !F->wild && !F->is_migrate && a->kind == EX_IDENT && a->ident_kind == ID_VAR && !a->var->no_borrow) {
            buf_printf(&args, ", &%s", vname(a->var));
            continue;
        }
        O("%s __a%d_%d = ", ctype(a->type), id, i);
        ee(a);
        O("; ");
        if (borrow) takes_frame(a->type);
        int other = e->fn && e->fn->c && e->fn->is_extern && i < e->fn->nparams && e->fn->params[i]->type->kind == TY_PTR && (!border || !cinc_param_same(e->fn, i));
        buf_printf(&args, "%s%s__a%d_%d", (i || e->fn) ? ", " : "", other ? "(void *)" : borrow ? "&" : "", id, i);
    }
    if (e->bi && e->bi->cfmt) {
        char call[512];
        const char *fmt = e->type->kind == TY_DOUBLE || e->type->kind == TY_LONG ? (e->bi->wide_cfmt ? e->bi->wide_cfmt : e->bi->cfmt) : e->bi->cfmt;
        if (map) fmt = xfmt("cb_%s_map%s", e->bi->name, strchr(fmt, '('));
        if (strstr(fmt, "%s")) snprintf(call, sizeof call, fmt, args.p);
        else snprintf(call, sizeof call, "%s", fmt);
        O("%s; })", call);
        return;
    }
    if (e->bi) {
        /* a floor call; the fallible ones return an Error code */
        const Builtin *b = e->bi;
        if (e->safe) {          /* get_int and its like, from a place inside */
            int put = b->name[0] == 'p', real = !strcmp(b->name + 4, "float");
            if (cb_prove_test) {
                O("if (__a%d_1 < 0 || (int64_t)__a%d_1 + %d > (int64_t)__a%d_0.n) ", id, id, strcmp(b->name + 4, "short") ? 4 : 2, id);
                unproven(e->loc, b->name);
                O(" ");
            }
            O("%scb_%s_%s(__a%d_0, __a%d_1", real && !put ? "cb_bits_float(" : "", strcmp(b->name + 4, "short") ? "int" : "short", put ? "to" : "at", id, id);
            if (put) O(real ? ", cb_float_bits(__a%d_2)" : ", __a%d_2", id);
            O("%s); })", real && !put ? ")" : "");
            return;
        }
        int has_ret = b->sig[0] != 'v';
        const char *comma = e->nargs ? ", " : "";
        /* most are entries in the holder's table; a few are helpers compiled into the program itself */
        const char *callee = !strncmp(b->host, "cb_", 3) ? b->host : xfmt("c->host->%s", b->host);
        if (!b->fallible) {
            O("%s(c%s%s); })", callee, comma, args.p);
            return;
        }
        if (has_ret) O("%s __r%d = 0; ", b->sig[0] == 'f' ? "float" : b->sig[0] == 'l' ? "int64_t" : "int32_t", id);
        O("int __c%d = %s(c%s%s%s); if (__c%d) { %s ", id, callee, comma, args.p,
          has_ret ? xfmt(", &__r%d", id) : "", id, raised(xfmt("__c%d", id), e->loc.line));
        jump(xfmt("__c%d", id));
        O(" } %s; })", has_ret ? xfmt("__r%d", id) : "(void)0");
        return;
    }
    Func *fn = e->fn;
    if (fn->is_extern && (fn->c || e->kind == EX_CALLP)) {        /* C's, by its header */
        const char *known = e->kind == EX_CALLP ? "" : extern_name(fn);
        if (strncmp(known, "__builtin_", 10)) names_c = 1;
        else if (!border) { O("(%s)%s(%s); })", ctype(fn->ret), known, e->nargs ? args.p + 2 : ""); return; }
        int same = cinc_result_same(fn);
        if (!same) O("(%s)", ctype(fn->ret));
        if (e->kind == EX_CALLP) { O("("); ee(e->a); O(")"); }
        else O("%s", e->name);
        O("(%s); })", e->nargs ? args.p + 2 : "");
        return;
    }
    if (fn->is_extern) {
        O("%s(%s); })", extern_name(fn), e->nargs ? args.p + 2 : "");
        return;
    }
    note_call(fn);
    if (nloops && calls_from >= 0) fn->in_loop = 1;
    if (fn->is_unsafe) {
        if (to_c(fn->ret)) O("(%s)", ctype(fn->ret));
        O("fn_%s(c%s); })", cb_cname(fn->name), args.p);
        return;
    }
    if (by_pair(fn)) {
        O("%s __r%d = fn_%s(c%s); if (__r%d.e) ", pair_type(fn->ret), id, cb_cname(fn->name), args.p, id);
        jump(xfmt("__r%d.e", id));
        O(" %s__r%d.v; })", fn->ret->kind == TY_PTR || fn->ret->kind == TY_CFUNC ? xfmt("(%s)", ctype(fn->ret)) : "", id);
        return;
    }
    if (fn->ret->kind != TY_VOID) O("%s __r%d; ", ctype(fn->ret), id);
    takes_frame(fn->ret);
    O("int __c%d = fn_%s(c%s%s); ", id, cb_cname(fn->name), args.p, fn->ret->kind != TY_VOID ? xfmt(", &__r%d", id) : "");
    /* When a record is returned through a pointer, its caller normally
     * goes straight on to use it. Keep the error jump off that path. */
    O(fn->ret->kind == TY_VOID ? "if (__c%d) " : "if (CB_RARE(__c%d)) ", id);
    jump(xfmt("__c%d", id));
    if (fn->ret->kind != TY_VOID) O(" __r%d; })", id);
    else O(" (void)0; })");
}

/* Integer operations share the same helpers in expressions and compound
 * assignments. Even a constant divisor is checked before evaluating C / or
 * % in case a floating-point intermediate rounds differently. */
static void emit_integer(Type *t, char op, const char *x, const char *y, int line, int unchecked) {
    const char *name;
    if (t->kind == TY_UINT || t->kind == TY_ULONG) {        /* C's own arithmetic, and the shifts' low bits */
        if ((op == '/' || op == '%') && !unchecked) {
            O("if (CB_RARE(%s == 0)) ", y);
            raise("CB_E_DIVZERO", line);
            O(" ");
        }
        if (op == '<' || op == '>') O("(%s %c%c (%s & %d))", x, op, op, y, t->kind == TY_UINT ? 31 : 63);
        else O("(%s %c %s)", x, op, y);
        return;
    }
    switch (op) {
    case '+': name = "add"; break;
    case '-': name = "sub"; break;
    case '*': name = "mul"; break;
    case '<': name = "shl"; break;
    case '>': name = "shr"; break;
    case '/': case '%':
        if (unchecked) { O("(%s %c %s)", x, op, y); return; }
        {
            O("if (CB_RARE(%s == 0)) ", y);
            raise("CB_E_DIVZERO", line);
            O(" ");
        }
        name = op == '/' ? "div" : "mod";
        break;
    default: O("(%s %c %s)", x, op, y); return;
    }
    O("cb_%s%s(%s, %s)", t->kind == TY_LONG ? "l" : "", name, x, y);
}

static void emit_binary(Expr *e) {
    const char *op = e->op;
    Type *ta = e->a->type, *tb = e->b->type;
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        O("((");
        ee(e->a);
        O(") %s (", op);
        ee(e->b);
        O("))");
        return;
    }
    if ((e->b->kind == EX_INT || e->b->kind == EX_LONG) && (*op == '=' || *op == '!' || ((*op == '<' || *op == '>') && op[1] != *op))) {
        /* with nothing to keep in order; gcc makes one test of `c >= '0' && c <= '9'` only if it is written so */
        O("((");
        ee(e->a);
        O(") %s (", op);
        ee(e->b);
        O("))");
        return;
    }
    int id = ++label;
    O("({ %s __x%d = ", ctype(ta), id);
    ee(e->a);
    O("; %s __y%d = ", ctype(tb), id);
    ee(e->b);
    O("; ");
    char x[32], y[32];
    snprintf(x, sizeof x, "__x%d", id);
    snprintf(y, sizeof y, "__y%d", id);
    int is_int = ta->kind == TY_INT || ta->kind == TY_LONG || ta->kind == TY_UINT || ta->kind == TY_ULONG;
    if (!strcmp(op, "==") || !strcmp(op, "!=")) {
        if (ta->kind == TY_HANDLE || ta->kind == TY_NULL) O("(%scb_heq(%s, %s))", op[0] == '!' ? "!" : "", x, y);
        else O("(%s %s %s)", x, op, y);
    } else if (!strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") || !strcmp(op, ">=")) {
        O("(%s %s %s)", x, op, y);
    } else if (e->type->kind == TY_LONG && ta->kind == TY_PTR) {
        O("((int64_t)(%s - %s))", x, y);
    } else if (!is_int) {
        O("(%s %s %s)", x, op, y);     /* float + - * / */
    } else {
        if (e->safe && cb_prove_test) { O("if (%s < 1) ", y); unproven(e->loc, "divisor"); O(" "); }
        emit_integer(ta, op[0], x, y, e->loc.line, e->unchecked || e->safe);
    }
    O("; })");
}

static void ee(Expr *e) {
    if (paid && e == paid->counted.to && !paid->counted.rounds) { O("__to"); return; }
    if (!cb_prove_test || !e->said || e->kind == EX_INT || e->kind == EX_LONG || e->kind == EX_BOOL || !F || !F->walked) { ee_place(e); return; }
    int id = ++label, big = e->type->kind == TY_ULONG;
    O("({ %s __is%d = ", ctype(e->type), id);
    ee_place(e);
    if (big) O("; if (__is%d < %lluULL || __is%d > %lluULL) ", id, (unsigned long long)e->said->lo, id, (unsigned long long)e->said->hi);
    else {
        O("; if ((int64_t)__is%d > %lldLL", id, (long long)e->said->hi);
        if (e->said->lo > INT64_MIN) O(" || (int64_t)__is%d < %lldLL", id, (long long)e->said->lo);
        O(") ");
    }
    unproven(e->loc, xfmt("a value not from %lld to %lld", (long long)e->said->lo, (long long)e->said->hi));
    O(" __is%d; })", id);
}

/* as a place, whose address is taken */
static void ee_place(Expr *e) {
    switch (e->kind) {
    case EX_LONG:
        if (e->type && (e->type->kind == TY_UINT || e->type->kind == TY_ULONG)) O("((%s)%lluULL)", ctype(e->type), (unsigned long long)e->ival);
        else emit_long(e->ival);
        break;
    case EX_DOUBLE: emit_double(e->fval); break;
    case EX_INT: emit_int(e->ival); break;
    case EX_FLOAT: emit_float(e->fval); break;
    case EX_BOOL: O("(%d)", e->ival ? 1 : 0); break;
    case EX_NULL: O(e->type && (e->type->kind == TY_PTR || e->type->kind == TY_CFUNC) ? "((%s)0)" : "((CbHandle){ 0, 0 })", e->type ? ctype(e->type) : ""); break;
    case EX_STR: {
        O("((CbSlice){ (void *)");
        emit_cstring(e->name, (size_t)e->ival);
        O(", %uu })", (unsigned)e->ival);
        break;
    }
    case EX_VIEW:
        if (e->type->one) {
            O("((void *)&(");
            ee_place(e->a);
            O("))");
            break;
        }
        O("((CbSlice){ (void *)(");
        ee(e->a);
        O("), %uu })", (unsigned)e->a->type->count);
        break;
    case EX_PART: {     /* from <= to <= how many there are, else OutOfBounds */
        int id = ++label;
        O("({ CbSlice __v%d = ", id);
        if (e->a->type->kind == TY_SLICE) ee(e->a);
        else { O("{ (void *)("); ee(e->a); O("), %uu }", (unsigned)e->a->type->count); }
        O("; int32_t __f%d = ", id);
        if (e->b) ee(e->b); else O("0");
        O("; int32_t __t%d = ", id);
        if (e->c) ee(e->c); else O("(int32_t)__v%d.n", id);
        O("; ");
        if (!e->unchecked && (!e->safe || cb_prove_test)) {
            O("if ((uint32_t)__f%d > (uint32_t)__t%d || (uint32_t)__t%d > __v%d.n) ", id, id, id, id);
            raise_or(e->safe, "CB_E_BOUNDS", e->loc, "part");
        }
        /* An outer slice advances by whole rows, including all trailing dimensions. */
        O(" (CbSlice){ (%s)__v%d.p + __f%d, (uint32_t)(__t%d - __f%d) }; })", cdecl(e->a->type->elem, "(*)"), id, id, id, id);
        break;
    }
    case EX_IDENT:
        switch (e->ident_kind) {
        case ID_VAR: O("%s", vname(e->var)); break;
        case ID_GLOBAL:
            as_ours(e, row_to_c(e->type) ? CH_CAST : CH_SAME, 1, 1);
            O("%s", global_at(e->field));
            as_ours(e, row_to_c(e->type) ? CH_CAST : CH_SAME, 1, 0);
            break;
        case ID_C:
            names_c = 1;
            if (e->cn->kind == CN_BRACES) { O("(%s)%s", ctype(e->type), e->name); break; }
            as_ours(e, e->cn->how, e->cn->lvalue, 1);
            c_place(e);
            as_ours(e, e->cn->how, e->cn->lvalue, 0);
            break;
        case ID_FUNC: names_c = 1; O("((void *)%s)", e->fn->is_export ? cinc_short(e->fn->name) : e->name); break;
        case ID_TABLE: O("cbk_%s", cb_cname(e->table->name)); break;
        default: emit_int(e->ival); break;
        }
        break;
    case EX_FIELD: {
        if (e->sd->c_key) {
            int place = has_place(e);
            names_c = 1;
            as_ours(e, e->field->how, place, 1);
            c_place(e);
            as_ours(e, e->field->how, place, 0);
            break;
        }
        int own = row_to_c(e->type) ? CH_CAST : CH_SAME;
        as_ours(e, own, 1, 1);
        if (!e->via_handle) {
            O("(");
            ee(e->a);
            O(")%sf_%s", e->via_ptr ? "->" : ".", cb_cname(e->name));
        } else if (e->safe) {
            if (cb_prove_test) {
                O("(*({ if (!__o_%s || cb_object(c, %s, %s, sizeof(%s)) != __o_%s) ", vname(e->a->var), pool_of(e->sd), vname(e->a->var), sname(e->sd), vname(e->a->var));
                unproven(e->loc, "handle");
                O(" __o_%s; })).f_%s", vname(e->a->var), cb_cname(e->name));
            } else O("__o_%s->f_%s", vname(e->a->var), cb_cname(e->name));
        } else if (e->unchecked) {
            O("((%s *)cb_at(c, %s, ", sname(e->sd), pool_of(e->sd));
            ee(e->a);
            O(", sizeof(%s)))->f_%s", sname(e->sd), cb_cname(e->name));
        } else {
            int id = ++label;
            O("(*({ CbHandle __h%d = ", id);
            ee(e->a);
            O("; %s *__p%d = (%s *)cb_object(c, %s, __h%d, sizeof(%s)); if (CB_STALE(__p%d)) ", sname(e->sd), id, sname(e->sd), pool_of(e->sd), id, sname(e->sd), id);
            raise("CB_E_STALE", e->loc.line);
            if (e->a->kind == EX_IDENT && e->a->ident_kind == ID_VAR && e->a->var->reused && !in_parallel) O(" __o_%s = __p%d;", vname(e->a->var), id);
            O(" __p%d; })).f_%s", id, cb_cname(e->name));
        }
        as_ours(e, own, 1, 0);
        break;
    }
    case EX_ADDR: O("(&("); ee_place(e->a); O("))"); break;
    case EX_DEREF: O("(*("); ee(e->a); O("))"); break;
    case EX_SIZEOF: O("((int32_t)sizeof(%s))", cdecl(e->cast_to, "")); break;
    case EX_NEWMEM: {
        int id = ++label;
        const char *t = ctype(e->cast_to);
        if (!cb_has_default(e->cast_to)) {
            O("((%s *)__builtin_calloc((size_t)(", t);
            ee(e->a);
            O("), sizeof(%s)))", t);
            break;
        }
        O("({ size_t __n%d = (size_t)(", id);
        ee(e->a);
        O("); %s *__m%d = __builtin_calloc(__n%d, sizeof(%s)); if (__m%d) for (size_t __i%d = 0; __i%d < __n%d; __i%d++) init_S_%s(&__m%d[__i%d]); __m%d; })",
          t, id, id, t, id, id, id, id, id, cb_cname(e->cast_to->sd->name), id, id, id);
        break;
    }
    case EX_RESIZE: {
        int id = ++label;
        Type *elem = e->type->elem;
        O("({ size_t __o%d = (size_t)(", id);
        ee(e->args[1]);
        O("), __n%d = (size_t)(", id);
        ee(e->args[2]);
        O("); %s *__m%d = cb_resize(", ctype(elem), id);
        ee(e->args[0]);
        O(", __o%d, __n%d, sizeof(%s)); ", id, id, ctype(elem));
        if (cb_has_default(elem)) O("if (__m%d) for (size_t __i%d = __o%d; __i%d < __n%d; __i%d++) init_S_%s(&__m%d[__i%d]); ", id, id, id, id, id, id, cb_cname(elem->sd->name), id, id);
        O("__m%d; })", id);
        break;
    }
    case EX_INDEX:
        if (cb_in_order(e) && e->a->type->kind != TY_SLICE) {
            int id = ++label;
            const char *to = cdecl(e->type, "(*)");
            O("(*({ %s = (%s)(", cdecl(e->type, xfmt("(*__v%d)", id)), to);
            ee(e->a);
            O("); %s __i%d = ", ctype(e->b->type), id);
            ee(e->b);
            O("; ");
            if (e->a->type->kind == TY_ARRAY && !e->unchecked && (!e->safe || cb_prove_test)) {
                O("if ((uint32_t)__i%d >= %uu) ", id, (unsigned)e->a->type->count);
                raise_or(e->safe, "CB_E_BOUNDS", e->loc, "index");
            }
            O(" __v%d + __i%d; }))", id, id);
            break;
        }
        if (e->a->type->kind == TY_SLICE && e->a->kind != EX_IDENT && e->a->kind != EX_STR) {
            int id = ++label;
            /* A computed view can select a different row on each evaluation.
             * Check the length of the very view whose element we take. */
            O("(*({ CbSlice __v%d = ", id);
            ee(e->a);
            O("; int32_t __i%d = ", id);
            ee(e->b);
            O("; ");
            if (!e->unchecked && (!e->safe || cb_prove_test)) {
                O("if ((uint32_t)__i%d >= __v%d.n) ", id, id);
                raise_or(e->safe, "CB_E_BOUNDS", e->loc, "index");
            }
            O(" ((%s)__v%d.p) + __i%d; }))", cdecl(e->type, "(*)"), id, id);
            break;
        }
        if (e->a->type->kind == TY_PTR) {
            O("(");
            ee(e->a);
            O(")[");
            ee(e->b);
            O("]");
            break;
        }
        if (e->unchecked || (e->safe && !cb_prove_test)) {
            if (e->a->type->kind == TY_VECTOR) {
                O("(*(%s)cb_vec_raw(&c->pools[%s], (uint32_t)", cdecl(e->type, "(*)"), vec_of(e->a->type));
                ee(e->b);
                O(", sizeof(%s)))", cdecl(e->type, ""));
                break;
            }
            if (e->a->type->kind == TY_SLICE) {
                O("((%s *)(", ctype(e->type));
                ee(e->a);
                O(e->a->type->one ? "))[" : ").p)[");
            } else { O("("); ee(e->a); O(")["); }
            ee(e->b);
            O("]");
            break;
        }
        if (e->a->type->kind == TY_VECTOR) {
            int id = ++label;
            O("(*({ int32_t __i%d = ", id);
            ee(e->b);
            O("; void *__p%d = cb_vec_item(&c->pools[%s], (uint32_t)__i%d, sizeof(%s)); if (CB_RARE(!__p%d)) ", id, vec_of(e->a->type), id, cdecl(e->type, ""), id);
            raise_or(e->safe, "CB_E_BOUNDS", e->loc, "index");
            O(" (%s)__p%d; }))", cdecl(e->type, "(*)"), id);
            break;
        }
        if (e->a->type->kind == TY_SLICE) {
            int id = ++label;
            O("((%s *)(", ctype(e->type));
            ee(e->a);
            O(").p)[({ int32_t __i%d = ", id);
            ee(e->b);
            O("; if ((uint32_t)__i%d >= (", id);
            ee(e->a);
            O(").n) ");
            raise_or(e->safe, "CB_E_BOUNDS", e->loc, "index");
            O(" __i%d; })]", id);
            break;
        }
        O("(");
        ee(e->a);
        O(")[");
        if (e->static_ok) emit_int(e->ival);
        else {
            int id = ++label;
            O("({ int32_t __i%d = ", id);
            ee(e->b);
            O("; if ((uint32_t)__i%d >= %uu) ", id, (unsigned)e->a->type->count);
            raise_or(e->safe, "CB_E_BOUNDS", e->loc, "index");
            O(" __i%d; })", id);
        }
        O("]");
        break;
    case EX_CALL: case EX_CALLP: emit_call(e); break;
    case EX_UNARY:
        if (e->op[0] == '-' && e->type->kind == TY_LONG) { O("cb_lneg("); ee(e->a); O(")"); }
        else if (e->op[0] == '-' && e->type->kind == TY_INT) { O("cb_neg("); ee(e->a); O(")"); }
        else if (e->op[0] == '!') { O("(!("); ee(e->a); O("))"); }
        else { O("(%s(", e->op); ee(e->a); O("))"); }
        break;
    case EX_BINARY: emit_binary(e); break;
    case EX_CAST:
        if (e->cast_to->kind == TY_PTR) {
            Type *ta = e->a->type;
            O("((%s)", ctype(e->cast_to));
            if (ta->kind == TY_HANDLE) { O("cb_at(c, %s, ", pool_of(ta->sd)); ee(e->a); O(", sizeof(%s))", sname(ta->sd)); }
            else if (e->a->kind == EX_NULL) O("0");
            else if (ta->kind == TY_SLICE) { O("("); ee(e->a); O(").p"); }
            else if (ta->kind == TY_LONG || ta->kind == TY_INT || ta->kind == TY_UINT || ta->kind == TY_ULONG) { O("(intptr_t)("); ee(e->a); O(")"); }
            else { O("("); ee(e->a); O(")"); }
            O(")");
        }
        else if (e->a->type->kind == TY_PTR) { O("((int64_t)(intptr_t)("); ee(e->a); O("))"); }
        else if (e->unchecked) { O("((%s)(", ctype(e->cast_to)); ee(e->a); O("))"); }
        else if ((e->cast_to->kind == TY_UINT || e->cast_to->kind == TY_ULONG) && (e->a->type->kind == TY_FLOAT || e->a->type->kind == TY_DOUBLE)) {
            O(e->cast_to->kind == TY_ULONG ? "cb_d2ul(" : "cb_d2u("); ee(e->a); O(")");
        }
        else if ((e->cast_to->kind == TY_INT || e->cast_to->kind == TY_LONG) &&
            (e->a->type->kind == TY_FLOAT || e->a->type->kind == TY_DOUBLE)) {
            O(e->cast_to->kind == TY_LONG ? "cb_d2l(" : "cb_f2i("); ee(e->a); O(")");
        }
        else if (e->cast_to->kind == TY_FLOAT && e->a->type->kind == TY_DOUBLE) { O("cb_d2f("); ee(e->a); O(")"); }
        else if (e->cast_to->kind == TY_BOOL) { O("(("); ee(e->a); O(") != 0)"); }
        else { O("((%s)(", ctype(e->cast_to)); ee(e->a); O("))"); }
        break;
    case EX_NEW: {
        int id = ++label;
        O("({ CbHandle __h%d; int __c%d = c->host->alloc(c, %s, &__h%d); if (__c%d) { %s ",
          id, id, pool_of(e->sd), id, id, raised(xfmt("__c%d", id), e->loc.line));
        jump(xfmt("__c%d", id));
        O(" } __h%d; })", id);
        break;
    }
    case EX_TRY:
        tgt[ntgt++] = tgt[0];    /* propagate to the function or enclosing phase */
        ee(e->a);
        ntgt--;
        break;
    case EX_CATCH: {
        int id = ++label;
        O("({ %s __v%d; int __e%d = 0; (void)__e%d; __v%d = ", ctype(e->type), id, id, id, id);
        tgt[ntgt++] = id;
        ee(e->a);
        ntgt--;
        O("; goto __done%d; __catch%d: __v%d = ", id, id, id);
        ee(e->b);
        O("; __done%d: ; __v%d; })", id, id);
        break;
    }
    case EX_COND:
        O("((");
        ee(e->a);
        O(") ? (");
        ee(e->b);
        O(") : (");
        ee(e->c);
        O("))");
        break;
    }
}

/* ---------- statements ---------- */
static void es(Stmt *s);

static int has_init(Type *t) {
    while (t->kind == TY_ARRAY) t = t->elem;
    return t->kind == TY_STRUCT && !t->sd->c_key;
}

static void emit_default_init(Type *t, const char *lv) {
    if (t->kind == TY_ARRAY) {
        int id = ++label;
        O("for (int __row%d = 0; __row%d < %d; __row%d++) ", id, id, t->count, id);
        emit_default_init(t->elem, xfmt("%s[__row%d]", lv, id));
    } else if (t->kind == TY_STRUCT) {
        O("init_%s_%s(&%s); ", t->sd->is_old ? "O" : "S", cb_cname(t->sd->name), lv);
    }
}

static void out_of_budget(int line, const char *give) {
    O("{ %s __e = CB_E_BUDGET; %sgoto __out; }\n", raised("CB_E_BUDGET", line), give);
}
static void budget_check(int line) {
    O("if (--%s < 0) ", held ? "__left" : "c->budget");
    out_of_budget(line, give_back());
}

static int crowded;             /* in a loop as large as an interpreter's: what it keeps in registers matters more */
static int hold(Stmt *loop) {
    if (held || crowded || loop->is_unsafe || !cb_smaller(loop->then, 300) || !cb_spends_only_rounds(loop)) return 0;
    if (!loop->counted.var && (!loop->e || (loop->e->kind == EX_BOOL && loop->e->ival)) && loop->kind != ST_FOREACH && cb_plain_loop(loop)) return 0;       /* a search, mostly over soon */
    O("int64_t __left = c->budget;\n");
    held = ntgt + 1;
    return 1;
}
static void let_go(int holds) { if (holds) { O("%s\n", give_back()); held = 0; } }

static void emit_core(Stmt *s) {
    switch (s->kind) {
    case ST_DECL:
        if (s->e) {
            O("%s = ", vname(s->var));
            ee(s->e);
            O(";");
        }
        for (int i = 0; i < s->ninits && i < s->var->type->count; i++) {
            O("%s[%d] = ", vname(s->var), i);
            ee(s->inits[i]);
            O("; ");
        }
        break;
    case ST_ASSIGN: {
        int id = ++label;
        Type *tl = s->lhs->type;
        O("{ %s __t%d = ", ctype(s->e->type), id);
        ee(s->e);
        O("; ");
        if (is_raw(s->lhs)) {
            if (!strcmp(s->op, "=")) { c_place(s->lhs); O(" = __t%d; }", id); break; }
            O("%s __q%d = ", ctype(tl), id);        /* read, changed and written, as C's `x.bits += 1` is */
            ee_place(s->lhs);
            O("; ");
            c_place(s->lhs);
            O(" = ({ ");
            if (tl->kind == TY_FLOAT || tl->kind == TY_DOUBLE) O("__q%d %c __t%d", id, s->op[0], id);
            else emit_integer(tl, s->op[0], xfmt("__q%d", id), xfmt("__t%d", id), s->loc.line, s->is_unsafe);
            O("; }); }");
            break;
        }
        if (!strcmp(s->op, "=")) {
            ee_place(s->lhs);
            O(" = __t%d; }", id);
            break;
        }
        O("%s *__q%d = &(", ctype(tl), id);
        ee_place(s->lhs);
        O("); ");
        char op = s->op[0];
        char cur[32], rhs[32];
        snprintf(cur, sizeof cur, "(*__q%d)", id);
        snprintf(rhs, sizeof rhs, "__t%d", id);
        O("%s = ({ ", cur);
        if (s->safe && cb_prove_test) { O("if (%s < 1) ", rhs); unproven(s->loc, "divisor"); O(" "); }
        if (tl->kind == TY_FLOAT || tl->kind == TY_DOUBLE) O("%s %c %s", cur, op, rhs);
        else if (tl->kind == TY_PTR) O("%s %c %s", cur, op, rhs);
        else emit_integer(tl, op, cur, rhs, s->loc.line, s->is_unsafe || s->safe);
        O("; }); }");
        break;
    }
    case ST_EXPR:
        if (s->e->special == SP_MACRO) { ee(s->e); O(";"); break; }
        O("(void)(");
        ee(s->e);
        O(");");
        break;
    case ST_RETURN:
        if (F->is_unsafe) {
            O("return");
            if (s->e) { O(" "); ee(s->e); }
            O(";");
        } else if (s->e && F->ret->kind != TY_VOID) {
            O("{ %s = ", by_pair(F) ? "__rv" : "*__ret");
            ee(s->e);
            O("; %sgoto __out; }", give_back());
        } else O("{ %sgoto __out; }", give_back());
        break;
    case ST_FAIL: {
        int id = ++label;
        O("{ int32_t __f%d = ", id);
        ee(s->e);
        O("; if (__f%d == 0) __f%d = CB_E_USER; %s __e = __f%d; %sgoto __out; }", id, id, raised(xfmt("__f%d", id), s->loc.line), id, give_back());
        break;
    }
    case ST_FREE: {
        if (s->e->type->kind == TY_PTR) { O("__builtin_free((void *)("); ee(s->e); O("));"); break; }
        int id = ++label;
        O("{ CbHandle __h%d = ", id);
        ee(s->e);
        O("; int __c%d = c->host->free_(c, %s, __h%d); if (__c%d) { %s ", id,
          pool_of(s->e->type->sd), id, id, raised(xfmt("__c%d", id), s->loc.line));
        jump(xfmt("__c%d", id));
        O(" } }");
        break;
    }
    default:
        break;
    }
}

static Buf outlined;        /* bodies of parallel statements, emitted ahead of the function that runs them */

/* A parallel statement becomes a function that runs a range of its jobs, and a
 * call that hands that function to the host. The body reads the enclosing
 * function's locals from a copy, under the same names. */
static void emit_parallel(Stmt *s) {
    int id = ++label;
    const char *own = xfmt("%s_%d", own_name(F), id);      /* names outside of the function */
    Buf fn = { 0 };
    Buf *save_out = out;
    int save_tgt[256], save_ntgt = ntgt, save_loops[256], save_nloops = nloops;
    memcpy(save_tgt, tgt, sizeof tgt);
    memcpy(save_loops, loops, sizeof loops);

    out = &fn;
    ntgt = 0;
    tgt[ntgt++] = 0;
    nloops = 0;
    int was_parallel = in_parallel;
    in_parallel = 1;
    O("struct Env_%s {\n", own);
    for (int i = 0; i < s->ncaps; i++) O("    %s;\n", cdecl(s->caps[i]->type, xfmt("l_%s_%d", s->caps[i]->name, vnum(s->caps[i]))));
    if (!s->ncaps) O("    char _empty;\n");
    O("};\nstatic int par_%s(CbCtx *c, void *__envp, int64_t __b, int64_t __n) {\n", own);
    O("    int __e = 0;\n    %s", state_decl());
    O("    struct Env_%s *__env = (struct Env_%s *)__envp; (void)__env;\n", own, own);
    for (int i = 0; i < s->ncaps; i++) {
        const char *n = xfmt("l_%s_%d", s->caps[i]->name, vnum(s->caps[i]));
        O("    %s = __env->%s; (void)%s;\n", cdecl(s->caps[i]->type, n), n, n);
    }
    O("    for (int64_t __s = __b; __s < __n; __s++) {\n");
    if (s->kind == ST_FOREACH) {
        O("        CbPool *__pool = &c->pools[%s];\n", pool_of(s->pool_sd));
        O("        if (!(__pool->gens[__s] & 1u)) continue;\n");
        O("        CbHandle %s = { (uint32_t)__s, __pool->gens[__s] };\n", vname(s->var));
    } else if (s->kind == ST_FOR) {
        O("        int32_t %s = (int32_t)__s;\n", vname(s->init->var));
    }
    if (s->kind == ST_BLOCK) {
        O("        switch (__s) {\n");
        for (int i = 0; i < s->nbody; i++) {
            O("        case %d: {\n", i);
            es(s->body[i]);
            O("        } break;\n");
        }
        O("        default: break;\n        }\n");
    } else {
        loops[nloops++] = id;
        O("        {\n");
        es(s->then);
        O("        }\n");
        nloops--;
        O("        __cont%d: ;\n        ", id);
        budget_check(s->loc.line);
    }
    O("    }\n__out: ;\n    return __e;\n}\n\n");
    buf_puts(&outlined, fn.p);
    free(fn.p);

    out = save_out;
    ntgt = save_ntgt;
    nloops = save_nloops;
    in_parallel = was_parallel;
    memcpy(tgt, save_tgt, sizeof tgt);
    memcpy(loops, save_loops, sizeof loops);

    O("{\nstruct Env_%s __env%d;\n", own, id);
    for (int i = 0; i < s->ncaps; i++) takes_frame(s->caps[i]->type);
    for (int i = 0; i < s->ncaps; i++) O("__env%d.l_%s_%d = %s;\n", id, s->caps[i]->name, vnum(s->caps[i]), vname(s->caps[i]));
    if (s->kind == ST_FOREACH) {
        O("int __c%d = c->host->par_run(c, 0, (int64_t)c->pools[%s].hi, 0, par_%s, &__env%d);\n", id, pool_of(s->pool_sd), own, id);
    } else if (s->kind == ST_FOR) {
        O("int64_t __lo%d = ", id);
        ee(s->init->e);
        O(";\nint64_t __hi%d = ", id);
        ee(s->range_end);
        O(";\nint __c%d = c->host->par_run(c, __lo%d, __hi%d, 0, par_%s, &__env%d);\n", id, id, id, own, id);
    } else {
        O("int __c%d = c->host->par_run(c, 0, %d, 1, par_%s, &__env%d);\n", id, s->nbody, own, id);
    }
    O("if (__c%d) { __e = __c%d; goto __out; }\n}\n", id, id);
}

/* A phase is a single call, including evaluation of its arguments. There
 * can be no user control flow out of this scope before the join. */
static void emit_phase(Stmt *s) {
    int id = ++label;
    O("{ int __e%d = 0; int64_t __share = cb_phase_share(c->budget, %d);\n", id, s->phase_pct);
    O("if (__share <= %d) { %s __e%d = CB_E_BUDGET; } else {\n",
      s->protect_cost, raised("CB_E_BUDGET", s->loc.line), id);
    O("int64_t __reserve = c->budget - __share; c->budget = __share - %d; c->err_code = 0;\n", s->protect_cost);
    for (int i = 0; i < s->nprotected; i++) {
        const char *name = global_at(s->protected_globals[i]->field);
        O("unsigned char __backup%d[sizeof %s]; memcpy(__backup%d, &%s, sizeof __backup%d);\n",
          i, name, i, name, i);
    }
    /* Even an explicit try inside an argument must rejoin this boundary. */
    tgt[0] = id;
    emit_core(s);
    tgt[0] = 0;
    O("\n__catch%d: ;\n", id);
    /* The last operation can cross the limit without another loop check,
     * or the callee can catch its child's exhaustion and return normally. */
    O("if (!__e%d && c->budget < 0) { if (c->err_code != CB_E_BUDGET) %s __e%d = CB_E_BUDGET; }\n",
      id, raised("CB_E_BUDGET", s->loc.line), id);
    O("c->budget = __reserve + (c->budget > 0 ? c->budget : 0);\n");
    for (int i = 0; i < s->nprotected; i++)
        O("if (__e%d) memcpy(&%s, __backup%d, sizeof __backup%d);\n",
          id, global_at(s->protected_globals[i]->field), i, i);
    O("}\nif (__e%d) { c->host->phase_error(__e%d, \"%s\");\n", id, id, s->e->fn->name);
    if (s->catch_var) O("int32_t %s = __e%d; (void)%s;\n", vname(s->catch_var), id, vname(s->catch_var));
    if (s->catch_block) es(s->catch_block);
    O("}\n}\n");
}

static void emit_loop(Stmt *s) {
    int id = ++label;
    O("for (;;) {\n");
    if (s->e) {
        if (paid && cb_prove_test && !paid->counted.rounds) {
            Stmt *was = paid;
            int all = tgt[0], last = tgt[ntgt - 1];
            paid = NULL;
            paid_for = s->loc;
            tgt[0] = tgt[ntgt - 1] = -1;
            O("if (!__short && __to != ("); ee(was->counted.to); O(")) ");
            tgt[0] = all;
            tgt[ntgt - 1] = last;
            paid = was;
            unproven(s->loc, "end of the loop");
            O("\n");
        }
        O("if (!("); ee(s->e); O(")) { %s", settle());
        if (paid && !paid->counted.rounds) { O("if (__builtin_expect(__short && __left < 0, 0)) "); out_of_budget(s->loc.line, "c->budget = __left; "); }
        O("goto __brk%d; }\n", id);
    }
    loops[nloops++] = id;
    O("{\n");
    int was = crowded;
    if (!crowded) crowded = !cb_smaller(s->then, 900);
    es(s->then);
    crowded = was;
    O("}\n");
    nloops--;
    O("__cont%d: ;\n", id);
    if (s->kind == ST_FOR && s->step) es(s->step);
    if (!s->is_unsafe && !paid) budget_check(s->loc.line);
    if (paid && cb_prove_test) O("__rounds++;\n");
    O("}\n__brk%d: ;\n", id);
}

/* a round more than the budget pays for is run, as ever, before the Error */
static void emit_counted(Stmt *s) {
    if (s->counted.rounds) {       /* the C compiler sees how many, and unrolls it */
        int holds = hold(s);
        O("if (__builtin_expect(__left >= %d, 1)) {\nint64_t __from = %s;\n", s->counted.rounds, vname(s->counted.var));
        if (cb_prove_test) O("int64_t __rounds = 0;\n");
        paid = s;
        paid_past = 0;
        emit_loop(s);
        paid = NULL;
        O("} else {\n");
        emit_loop(s);
        O("}\n");
        let_go(holds);
        return;
    }
    Expr *to = s->counted.to;
    int up = s->counted.by > 0, strict = s->counted.strict;
    long long by = up ? s->counted.by : -s->counted.by;
    O("int64_t __from = %s;\n%s __to = ", vname(s->counted.var), ctype(to->type));
    ee(to);
    O(";\nint64_t __span = %s - %d;\nif (__span >= 0) {\n", up ? "(int64_t)__to - __from" : "__from - (int64_t)__to", strict);
    int holds = hold(s);
    O("int __short = __builtin_expect(__span / %lld >= __left, 0);\n", by);
    O("if (__short) __to = (%s)(__from %c ((__left < 0 ? 0 : __left) * %lld + %d));\n", ctype(to->type), up ? '+' : '-', by, strict);
    if (cb_prove_test) O("int64_t __rounds = 0;\n");
    paid = s;
    paid_past = 0;
    emit_loop(s);
    paid = NULL;
    let_go(holds);
    O("}\n");
}

static void es_in(Stmt *s);
static void es(Stmt *s) {
    int64_t was = in_frame;
    es_in(s);
    in_frame = was;                             /* out of scope: the C compiler uses the place again */
    if (s->kind == ST_DECL) takes_frame(s->var->type);
}
static void es_in(Stmt *s) {
    if (cb_prove_test && F->walked && s->walked != F->walked && s->kind != ST_BLOCK) { unproven(s->loc, "this is never reached"); O("\n"); }
    if (border && s->kind != ST_BLOCK) O("\n# %d \"%s\"\n", s->loc.line, border->path);
    if (s->phase_pct) { emit_phase(s); return; }
    if (s->is_parallel) { emit_parallel(s); return; }
    switch (s->kind) {
    case ST_BLOCK:
        O("{\n");
        for (int i = 0; i < s->nbody; i++) es(s->body[i]);
        O("}\n");
        return;
    case ST_IF:
        O("if (");
        ee(s->e);
        O(") {\n");
        es(s->then);
        O("}");
        if (s->els) { O(" else {\n"); es(s->els); O("}"); }
        O("\n");
        return;
    case ST_WHILE:
    case ST_FOR: {
        O("{\n");
        if (s->kind == ST_FOR && s->init) es(s->init);
        if (!s->is_unsafe && s->counted.var && !crowded && cb_smaller(s->then, CB_SHORT_LOOP) && cb_plain_loop(s)) emit_counted(s);
        else {
            int holds = hold(s);
            emit_loop(s);
            let_go(holds);
        }
        O("}\n");
        return;
    }
    case ST_FOREACH: {
        int id = ++label;
        O("{\nCbPool *__pool%d = &c->pools[%s];\n", id, pool_of(s->pool_sd));
        int holds = hold(s);
        O("for (uint32_t __n%d = 0; __n%d < __pool%d->hi; __n%d++) {\n", id, id, id, id);
        O("if (!(__pool%d->gens[__n%d] & 1u)) continue;\n", id, id);
        O("CbHandle %s = { __n%d, __pool%d->gens[__n%d] };\n", vname(s->var), id, id, id);
        loops[nloops++] = id;
        O("{\n");
        es(s->then);
        O("}\n");
        nloops--;
        O("__cont%d: ;\n", id);
        if (!s->is_unsafe) budget_check(s->loc.line);
        O("}\n__brk%d: ;\n", id);
        if (holds) { O("%s\n", give_back()); held = 0; }
        O("}\n");
        return;
    }
    case ST_BREAK: O("{ %sgoto __brk%d; }\n", settle(), loops[nloops - 1]); return;
    case ST_CONTINUE: O("goto __cont%d;\n", loops[nloops - 1]); return;
    case ST_SWITCH:
        O("switch ((%s)(", ctype(s->e->type));
        ee(s->e);
        O(")) {\n");
        {
            int has_default = 0;
            for (int i = 0; i < s->ncases; i++) {
                Case *c = s->cases[i];
                if (c->is_default) { O("default:"); has_default = 1; }
                for (int k = 0; k < c->nlabels; k++) { O("case "); ee(c->labels[k]); O(": "); }
                O(" {\n");
                for (int k = 0; k < c->nbody; k++) es(c->body[k]);
                O("} break;\n");
            }
            if (!has_default) O("default: break;\n");
            O("}\n");
        }
        return;
    default:
        break;
    }
    /* simple statements, which may carry a handler */
    if (s->kind == ST_DECL) {
        Type *t = s->var->type;
        const char *n = vname(s->var);
        takes_frame(t);
        if (s->is_unsafe) { O("%s;\n", cdecl(t, n)); return; }
        if (t->kind == TY_ARRAY || t->kind == TY_STRUCT || t->kind == TY_HANDLE) O("%s = { 0 }; ", cdecl(t, n));
        else O("%s = 0; ", cdecl(t, n));
        if (!s->e && has_init(t)) emit_default_init(t, n);
    }
    if (!s->catch_block) {
        emit_core(s);
        O("\n");
        if (paid && s == paid->counted.at) paid_past = 1;
        return;
    }
    int id = ++label;
    O("{ int __e%d = 0; (void)__e%d; ", id, id);
    tgt[ntgt++] = id;
    emit_core(s);
    ntgt--;
    O(" goto __done%d; __catch%d: ;\n{\n", id, id);
    /* A failed initializer leaves the local visible to its handler and
     * subsequent statements. Give it the defaults of a bare declaration. */
    if (s->kind == ST_DECL && s->e && cb_has_default(s->var->type))
        emit_default_init(s->var->type, vname(s->var));
    if (s->catch_var) O("int32_t %s = __e%d; (void)%s;\n", vname(s->catch_var), id, vname(s->catch_var));
    es(s->catch_block);
    O("}\n__done%d: ; }\n", id);
}

/* ---------- declarations ---------- */
static int cmp_place(const void *a, const void *b) {
    int64_t x = (*(Field *const *)a)->at, y = (*(Field *const *)b)->at;
    return x < y ? -1 : x > y;
}

/* the fields of a struct with places of their own (layout.c), and what is between them */
static void emit_laid(StructDecl *sd) {
    Field **f = xalloc(sizeof *f * (size_t)(sd->nfields + 1));
    if (sd->nfields) memcpy(f, sd->fields, sizeof *f * (size_t)sd->nfields);
    qsort(f, (size_t)sd->nfields, sizeof *f, cmp_place);
    int64_t at = 0;
    int gap = 0;
    for (int i = 0; i <= sd->nfields; i++) {
        int64_t to = i < sd->nfields ? f[i]->at : sd->size, a;
        if (to > at) O("    uint8_t _gap%d[%lld];\n", gap++, (long long)(to - at));
        if (i == sd->nfields) break;
        O("    %s;\n", cdecl(f[i]->type, xfmt("f_%s", cb_cname(f[i]->name))));
        at = to + cb_type_layout(f[i]->type, &a);
    }
    O("} __attribute__((aligned(%d)));\n", sd->align);
    O("_Static_assert(sizeof(%s) == %lld, \"%s: size\");\n", sname(sd), (long long)sd->size, sd->name);
    for (int i = 0; i < sd->nfields; i++)
        O("_Static_assert(offsetof(%s, f_%s) == %lld, \"%s.%s: place\");\n", sname(sd), cb_cname(f[i]->name), (long long)f[i]->at, sd->name, f[i]->name);
    free(f);
}

typedef struct { const char *name; size_t at, end, len; int want, next; } Told;      /* where a declaration is in the text */
static Told *told;
static int ntold;
/* These names all end in identifiers, and even the shortest starts with
 * a prefix like cx_. Group them by their last two bytes so a large piece
 * needs only one scan to find the declarations it uses. */
static int endings[64][64];
static int *ending(const char *end) { return &endings[end[-2] & 63][end[-1] & 63]; }

static void tell(const char *name, size_t at) {
    size_t len = strlen(name);
    int *head = ending(name + len);
    Told t = { name, at, out->n, len, 0, *head };
    PUSH(told, ntold, t);
    *head = ntold;
}

static void emit_struct(StructDecl *sd) {
    if (sd->emitted) return;
    sd->emitted = 1;
    for (int i = 0; i < sd->nfields; i++) {
        Type *t = sd->fields[i]->type;
        while (t->kind == TY_ARRAY) t = t->elem;
        if (t->kind == TY_STRUCT) emit_struct(t->sd);
    }
    Buf *all = out, one = { 0 };
    out = &one;
    O("%s {\n", sname(sd));
    if (sd->laid) emit_laid(sd);
    else {
        for (int i = 0; i < sd->nfields; i++)
            O("    %s;\n", cdecl(sd->fields[i]->type, xfmt("f_%s", cb_cname(sd->fields[i]->name))));
        if (!sd->nfields) O("    char _empty;\n");
        O("};\n");
    }
    O("_Static_assert(sizeof(%s) <= %lldu, \"%s is larger than the checker counted\");\n", sname(sd), (long long)CB_MAX_TYPE_BYTES, sd->name);
    const char *pre = sd->is_old ? "O" : "S";
    decl(sname(sd) + strlen("struct "), one.p);
    /* Struct initializers have separate scopes. A fresh build forked
     * after a swap must not inherit the last function's label numbers. */
    label = 0;
    size_t init_at = one.n;
    O("static void init_%s_%s(%s *p) {\n    memset(p, 0, sizeof *p);\n", pre, cb_cname(sd->name), sname(sd));
    for (int i = 0; i < sd->nfields; i++) {
        Field *f = sd->fields[i];
        if (f->has_default) {
            O("    p->f_%s = ", cb_cname(f->name));
            emit_const(f->type, f->def_i, f->def_f);
            O(";\n");
        } else if (has_init(f->type)) {
            O("    ");
            emit_default_init(f->type, xfmt("p->f_%s", cb_cname(f->name)));
            O("\n");
        }
    }
    O("}\n");
    decl(xfmt("init_%s_%s", pre, cb_cname(sd->name)), one.p + init_at);
    out = all;
    size_t at = out->n;
    buf_putn(out, one.p, one.n);
    free(one.p);
    if (P->nincs) tell(sname(sd), at);
}

static void field_kind(Type *t, const char **kind, int *ref) {
    *ref = -1;
    switch (t->kind) {
    case TY_ARRAY: *kind = "CB_K_STRUCT"; *ref = t->storage; break;
    case TY_INT: *kind = "CB_K_INT"; break;
    case TY_LONG: *kind = "CB_K_LONG"; break;
    case TY_DOUBLE: *kind = "CB_K_DOUBLE"; break;
    case TY_FLOAT: *kind = "CB_K_FLOAT"; break;
    case TY_BOOL: *kind = "CB_K_BOOL"; break;
    case TY_ERR: *kind = "CB_K_ERR"; break;
    case TY_ENUM: *kind = "CB_K_ENUM"; *ref = t->ed->index; break;
    case TY_STRUCT: *kind = "CB_K_STRUCT"; *ref = t->sd->index; break;
    case TY_HANDLE: *kind = "CB_K_HANDLE"; *ref = t->sd->index; break;
    case TY_BYTE: *kind = "CB_K_BYTE"; break;
    case TY_SBYTE: *kind = "CB_K_SBYTE"; break;
    case TY_SHORT: *kind = "CB_K_SHORT"; break;
    case TY_USHORT: *kind = "CB_K_USHORT"; break;
    case TY_UINT: *kind = "CB_K_UINT"; break;
    case TY_ULONG: *kind = "CB_K_ULONG"; break;
    case TY_PTR: *kind = "CB_K_PTR"; break;
    default: *kind = "CB_K_INT"; break;
    }
}

/* a value of type t that nothing is said about: zero, or what its struct says */
static void emit_unsaid(Type *t) {
    if (t->kind == TY_ARRAY) {
        if (!cb_has_default(t)) { O("{ 0 }"); return; }
        O("{ [0 ... %d] = ", t->count - 1);
        emit_unsaid(t->elem);
        O(" }");
    } else if (t->kind == TY_STRUCT) {
        O("{ 0");
        for (int i = 0; i < t->sd->nfields; i++) {
            Field *f = t->sd->fields[i];
            if (!f->has_default && !cb_has_default(f->type)) continue;
            O(", .f_%s = ", cb_cname(f->name));
            if (!f->has_default) emit_unsaid(f->type);
            else emit_const(f->type, f->def_i, f->def_f);
        }
        O(" }");
    } else O("0");
}

static void emit_init(Type *t, Init *in) {
    if (in->e && t->kind == TY_ARRAY) { emit_cstring(in->e->name, (size_t)in->e->ival); return; }
    if (in->e) { emit_const(t, in->i, in->f); return; }
    O("{ ");
    if (!in->n) O("0");
    if (t->kind == TY_STRUCT) {
        int said = 0;
        for (int i = 0; i < t->sd->nfields; i++) {
            Field *f = t->sd->fields[i];
            Init *it = NULL;
            for (int k = 0; k < in->n; k++)
                if (!strcmp(in->items[k]->field, f->name)) it = in->items[k];
            if (!it && !f->has_default && !cb_has_default(f->type)) continue;
            O("%s.f_%s = ", said++ || !in->n ? ", " : "", cb_cname(f->name));
            if (it) emit_init(f->type, it);
            else if (f->has_default) emit_const(f->type, f->def_i, f->def_f);
            else emit_unsaid(f->type);
        }
        O(" }");
        return;
    }
    int next = 0, each = cb_has_default(t->elem);
    for (int i = 0; i < in->n; i++) {
        Init *it = in->items[i];
        if (it->place > next) {
            if (each) { O("[%d ... %d] = ", next, it->place - 1); emit_unsaid(t->elem); O(", "); }
            O("[%d] = ", it->place);
        }
        emit_init(t->elem, it);
        O(i + 1 == in->n ? "" : i % 16 == 15 ? ",\n  " : ", ");
        next = it->place + 1;
    }
    if (each && next < t->count) { O(", [%d ... %d] = ", next, t->count - 1); emit_unsaid(t->elem); }
    O(" }");
}

/* A small table is in every piece, so that what is known of it is folded; a
 * large one is in the last, and the others know its name. */
#define TABLE_EACH 1024
static int is_large(ConstDecl *cd) {
    int64_t align;
    return cb_type_layout(cd->type, &align) > TABLE_EACH;
}
static void emit_table(ConstDecl *cd, int whole) {
    int large = is_large(cd);
    const char *name = xfmt("cbk_%s", cb_cname(cd->name)), *decl = cdecl(cd->type, name);
    size_t at = out->n;
    if (!whole) { O("CB_FN extern const %s;\n", decl); if (P->nincs) tell(name, at); return; }
    O("%sconst %s = ", large ? "CB_FN " : "__attribute__((unused)) static ", decl);
    emit_init(cd->type, cd->table);
    O(";\n");
    if (P->nincs && !large) tell(name, at);
}
static void emit_consts(int last) {
    for (int i = 0; i < P->nconsts; i++) {
        ConstDecl *cd = P->consts[i];
        if (cd->table && (is_large(cd) || !last)) {
            size_t at = out->n;
            emit_table(cd, last || !is_large(cd));
            if (local_headers && !last) decl(xfmt("cbk_%s", cb_cname(cd->name)), out->p + at);
        }
    }
}

static void emit_schema(void) {
    for (int i = 0; i < P->nenums; i++) {
        EnumDecl *ed = P->enums[i];
        Buf one = { 0 }, *all = out;
        out = &one;
        O("static const char *const cb_enum_%s[] = {", cb_cname(ed->name));
        for (int k = 0; k < ed->n; k++) O(" \"%s\",", ed->members[k]);
        O(" 0 };\n");
        out = all;
        decl(xfmt("cb_enum_%s", cb_cname(ed->name)), one.p);
        size_t at = out->n;
        buf_putn(out, one.p, one.n);
        if (P->nincs) tell(xfmt("cb_enum_%s", cb_cname(ed->name)), at);
        free(one.p);
    }
    size_t enums_at = out->n;
    O("static const CbEnum cb_enums[] = {\n");
    for (int i = 0; i < P->nenums; i++) O("    { \"%s\", %d, cb_enum_%s },\n", P->enums[i]->name, P->enums[i]->n, cb_cname(P->enums[i]->name));
    O("    { 0, 0, 0 }\n};\n");
    if (local_headers) decl("cb_enums", out->p + enums_at);
}

static void emit_tables(void) {
    int nwide = 0;
    Buf defaults = { 0 };
    for (int i = 0; i <= P->nstructs; i++) {
        StructDecl *sd = i < P->nstructs ? P->structs[i] : P->state;
        O("static const CbField cb_fields_%d[] = {\n", i);
        for (int k = 0; k < sd->nfields; k++) {
            Field *f = sd->fields[k];
            Type *t = f->type, *base = t->kind == TY_ARRAY ? t->elem : t;
            const char *kind;
            int ref;
            field_kind(base, &kind, &ref);
            O("    { \"%s\", %s, %d, offsetof(%s, f_%s), %d, sizeof(%s), %d, ", f->name, kind, ref, sname(sd), cb_cname(f->name),
              t->kind == TY_ARRAY ? t->count : 0, cdecl(base, ""), f->has_default);
            if (f->has_default && f->type->kind == TY_FLOAT) { O("{ .f = "); emit_float(f->def_f); O(" } },\n"); }
            else if (f->has_default && (base->kind == TY_LONG || base->kind == TY_ULONG || base->kind == TY_DOUBLE)) {
                O("{ .i = %d } },\n", nwide++);
                Buf *save = out;
                out = &defaults;
                if (base->kind != TY_DOUBLE) { O("    { .l = "); emit_long(f->def_i); }
                else { O("    { .d = "); emit_double(f->def_f); }
                O(" },\n");
                out = save;
            } else O("{ .i = %d } },\n", f->has_default ? (int)f->def_i : 0);
        }
        O("    { 0 }\n};\n");
    }
    /* The holder sees a row as a value containing one array at offset
     * zero, and a vector as a pool of values containing one element. */
    for (int i = 0; i < P->nstorage; i++) {
        Type *t = P->storage[i];
        const char *kind;
        int ref;
        field_kind(t->elem, &kind, &ref);
        O("static const CbField cb_fields_%d[] = { { \"value\", %s, %d, 0, %d, sizeof(%s), 0, { 0 } } };\n",
          t->storage, kind, ref, t->count, cdecl(t->elem, ""));
    }
    O("static const CbWideDefault cb_wide_defaults[] = {\n%s    { 0 }\n};\n", defaults.p ? defaults.p : "");
    free(defaults.p);
    O("static const CbType cb_types[] = {\n");
    for (int i = 0; i <= P->nstructs; i++) {
        StructDecl *sd = i < P->nstructs ? P->structs[i] : P->state;
        O("    { \"%s\", sizeof(%s), %d, cb_fields_%d },\n", sd->name, sname(sd), sd->nfields, i);
    }
    for (int i = 0; i < P->nstorage; i++) {
        Type *t = P->storage[i];
        O("    { \"%s\", sizeof(%s), 1, cb_fields_%d },\n", t->storage_name,
          cdecl(t->kind == TY_VECTOR ? t->elem : t, ""), t->storage);
    }
    O("};\n");
}

/* a function's C signature, without linkage */
static void emit_sig(Func *f) {
    if (f->is_migrate) {
        O("int mig_%s(CbCtx *c, const void *__old, void *__new)", cb_cname(f->mig_type));
        return;
    }
    int was = abroad;
    abroad = 1;
    O("%s fn_%s(CbCtx *c", f->is_unsafe ? ctype(f->ret) : by_pair(f) ? pair_type(f->ret) : "int", cb_cname(f->name));
    for (int i = 0; i < f->nparams; i++) {
        Var *v = f->params[i];
        O(", %s%s", v->borrowed ? "const " : "", cdecl(v->type, to_c(v->type) ? xfmt("p%s", vname(v)) : vname(v)));
    }
    if (f->ret->kind != TY_VOID && !f->is_unsafe && !by_pair(f)) O(", %s *__ret", ctype(f->ret));
    O(")");
    abroad = was;
}

/* what came as a void * */
static void emit_received(Func *f) {
    for (int i = 0; i < f->nparams; i++)
        if (to_c(f->params[i]->type)) O("    %s = p%s;\n", cdecl(f->params[i]->type, vname(f->params[i])), vname(f->params[i]));
}

/* ---------- functions that C calls ---------- */
static int reaches(Func *f, int (*what)(Func *), char *seen) {
    if (f->index >= 0) { if (seen[f->index]) return 0; seen[f->index] = 1; }
    if (what(f)) return 1;
    for (int i = 0; i < f->ncallees; i++) if (reaches(f->callees[i], what, seen)) return 1;
    return 0;
}
static int wants_context(Func *f) { return !f->is_unsafe || f->ctx & 2; }
static int never(Func *f) { (void)f; return 0; }
static int any_reaches(Func *f, int (*what)(Func *)) {
    char *seen = xalloc((size_t)P->nfuncs + 1);
    int r = reaches(f, what, seen);
    free(seen);
    return r;
}

static void emit_export_sig(Func *f, int *nc) {
    static const char *names[256];
    if (!names[0]) for (int i = 0; i < 256; i++) names[i] = xfmt("a%d", i);
    const char *ret, *params;
    int n = 0;
    for (int i = 0; i < f->nparams; i++) n += f->params[i]->type->kind == TY_SLICE && !f->params[i]->type->one && !f->params[i]->is_text ? 2 : 1;
    *nc = n;
    if (f->c) params = cinc_params(P, f, names, &ret);
    else {
        Buf b = { 0 };
        buf_puts(&b, "");
        for (int i = 0, k = 0; i < f->nparams; i++) {
            Type *t = f->params[i]->type;
            if (t->kind == TY_SLICE && t->one) { buf_printf(&b, "%s%s%s *a%d", k ? ", " : "", t->readonly ? "const " : "", ctype(t->elem), k); k++; }
            else if (t->kind == TY_SLICE) { buf_printf(&b, "%s%s%s *a%d, size_t a%d", k ? ", " : "", t->readonly ? "const " : "", ctype(t->elem), k, k + 1); k += 2; }
            else { buf_printf(&b, "%s%s", k ? ", " : "", cdecl(t, names[k])); k++; }
        }
        params = n ? b.p : "void";
        ret = ctype(f->ret);
    }
    O("%s%s %s(%s)", f->c ? "" : "static ", ret, cinc_short(f->name), params);
}

/* C's side of an export: C's own types, a context for the call, and what stands in for an Error. */
/* The call did not do its work: C gets what stands in for an Error. Away from the way
 * that is mostly taken, and with a context of its own: the call's need not be in memory then. */
static void emit_no(Func *f, const char *code, const char *fn, const char *line) {
    O("cb_export_failed(%s, %s, %s, \"%s\"); ", code, fn, line, cinc_short(f->name));
    if (f->ret->kind == TY_VOID) O("return; }\n");
    else if (f->otherwise) { O("return %s", f->ret->kind == TY_PTR || f->ret->kind == TY_CFUNC ? "(void *)" : ""); ee(f->otherwise); O("; }\n"); }
    else O("memset(&__r, 0, sizeof __r); return __r; }\n");
}
static void emit_export(Func *f) {
    int nc, ret = f->ret->kind != TY_VOID, pointer = f->ret->kind == TY_PTR || f->ret->kind == TY_CFUNC;
    const char *here = xfmt("\"%s\"", cinc_short(f->name)), *line = xfmt("%d", f->loc.line);
    O("\n# %d \"%s\"\n", f->loc.line, border->path);
    emit_export_sig(f, &nc);
    O(" {\n");
    if (!f->is_unsafe && ret) O("    %s __r;\n", to_c(f->ret) ? "void *" : ctype(f->ret));
    if (!f->is_unsafe && f->is_main) { O("    if (CB_RARE(cb_export_env.thread != cb_self())) { "); emit_no(f, "CB_E_NOTALLOWED", here, line); }
    Buf args = { 0 };
    for (int i = 0, k = 0; i < f->nparams; i++) {
        Type *t = f->params[i]->type;
        if (t->kind == TY_SLICE && t->one) {
            if (!f->is_unsafe) { O("    if (CB_RARE(!a%d)) { ", k); emit_no(f, "CB_E_BOUNDS", here, line); }
            buf_printf(&args, ", (void *)a%d", k++);
        } else if (f->params[i]->is_text) {
            if (!f->is_unsafe) {
                O("    if (CB_RARE(!a%d)) { ", k);
                emit_no(f, "CB_E_BOUNDS", here, line);
                O("    size_t __n%d = strlen(a%d);\n    if (CB_RARE(__n%d > %lld)) { ", k, k, k, (long long)CB_VIEW_MAX);
                emit_no(f, "CB_E_TOOBIG", here, line);
                buf_printf(&args, ", (CbSlice){ (void *)a%d, (uint32_t)__n%d }", k, k);
            } else buf_printf(&args, ", cb_cstr(a%d)", k);
            k++;
        } else if (t->kind == TY_SLICE) {
            if (!f->is_unsafe) {
                O("    if (CB_RARE((uint64_t)a%d > %lld)) { ", k + 1, (long long)CB_VIEW_MAX);
                emit_no(f, "CB_E_TOOBIG", here, line);
                O("    if (CB_RARE(!a%d && a%d)) { ", k, k + 1);
                emit_no(f, "CB_E_BOUNDS", here, line);
            }
            buf_printf(&args, ", (CbSlice){ (void *)a%d, (uint32_t)a%d }", k, k + 1);
            k += 2;
        } else buf_printf(&args, ", %sa%d", t->kind == TY_PTR || t->kind == TY_CFUNC ? "(void *)" : "", k++);
    }
    const char *ctx = "cb_export_env.c";
    if (any_reaches(f, wants_context)) {
        ctx = "&__x";
        O("    CbCtx __x;\n");         /* field by field: the rest is only read after an Error, which sets it */
        if (f->is_main) O("    __x.state = cb_export_env.c->state;\n    __x.pools = cb_export_env.c->pools;\n    __x.depth = cb_export_env.c->depth;\n    __x.in_parallel = 0;\n");
        else {
            /* a counter for each recursive function it can come to, which mostly lie side by side */
            char *seen = xalloc((size_t)P->nfuncs + 1);
            int lo = P->ndepth, hi = -1;
            reaches(f, never, seen);
            for (int i = 0; i < P->nfuncs; i++) {
                int slot = P->funcs[i]->depth_slot;
                if (!P->funcs[i]->recursive || (P->funcs[i] != f && !seen[i])) continue;
                if (slot < lo) lo = slot;
                if (slot > hi) hi = slot;
            }
            free(seen);
            if (hi >= 0) O("    uint32_t __depth[%d] = { 0 };\n    __x.depth = (uint32_t *)((uintptr_t)__depth - %uu * sizeof(uint32_t));\n", hi - lo + 1, (unsigned)lo);
            else O("    __x.depth = 0;\n");
            O("    __x.state = 0;\n    __x.pools = 0;\n    __x.in_parallel = 1;\n");
        }
        O("    __x.host = cb_export_env.c->host;\n");
        if (f->budget) O("    __x.budget = %lldLL;\n", (long long)f->budget);
        else O("    __x.budget = cb_export_env.budget;\n");
    }
    const char *more = args.p ? args.p : "";
    if (f->is_unsafe) O("    %s%sfn_%s(%s%s);\n}\n", ret ? "return " : "", pointer ? "(void *)" : "", cb_cname(f->name), ctx, more);
    else {
        if (by_pair(f)) O("    %s __p = fn_%s(%s%s);\n    int __e = __p.e;\n    __r = __p.v;\n", pair_type(f->ret), cb_cname(f->name), ctx, more);
        else O("    int __e = fn_%s(%s%s%s);\n", cb_cname(f->name), ctx, more, ret ? ", &__r" : "");
        O("    if (CB_RARE(__e != 0)) { ");
        emit_no(f, "__e", "__x.err_fn", "__x.err_line");
        if (ret) O("    return %s__r;\n", pointer ? "(void *)" : "");
        O("}\n");
    }
    free(args.p);
}

static void emit_extern(Func *f) {
    const char *name = extern_name(f);
    if (!strncmp(name, "__builtin_", 10)) return;
    O("%s %s(", ctype(f->ret), name);
    for (int i = 0; i < f->nparams; i++) O("%s%s", i ? ", " : "", ctype(f->params[i]->type));
    O("%s) __asm__(CB_C_NAME(\"%s\"));\n", f->variadic ? ", ..." : f->nparams ? "" : "void", name + 3);
}

static void emit_body(Func *f);
static CInc *border_of(Func *f) { return P->nincs && !f->is_migrate ? cinc_at(P, f->loc) : NULL; }
static void emit_func(Func *f, CInc *in) {
    if (f->is_extern) return;
    border = in;
    abroad = !border;
    emit_body(f);
    if (f->is_export) emit_export(f);
    border = NULL;
    abroad = 1;
}
static void emit_body(Func *f) {
    F = f;
    label = nvars = 0;
    in_frame = f->locals = 0;
    ntgt = 0;
    tgt[ntgt++] = 0;
    nloops = 0;
    emit_sig(f);
    if (f->is_unsafe) {
        O(" {\n");
        if (!border || f->ctx & 1) O("    %s", state_decl());
        emit_received(f);
        es(f->body);
        O("}\n\n");
        F = NULL;
        return;
    }
    if (f->is_migrate) {
        O(" {\n    int __e = 0; (void)c;\n");
        Var *vo = f->params[0], *vn = f->params[1];
        O("    const %s *l_%s_%d = __old; %s *l_%s_%d = __new;\n", sname(f->mig_old_sd), vo->name, vnum(vo), sname(f->mig_sd), vn->name, vnum(vn));
        O("    (void)l_%s_%d; (void)l_%s_%d;\n", vo->name, vnum(vo), vn->name, vnum(vn));
    } else {
        O(" {\n    int __e = 0;\n");
        if (!border || f->ctx & 1) O("    %s", state_decl());
        for (int i = 0; i < f->nkept; i++) O("    %s *__o_%s = 0;\n", sname(f->kept[i]->type->sd), vname(f->kept[i]));
        if (by_pair(f)) O("    %s = %s;\n", cdecl(f->ret, "__rv"), f->ret->kind == TY_HANDLE ? "{ 0, 0 }" : "0");
        emit_received(f);
        if (f->recursive) {
            O("    if (c->depth[%s] >= %du) { %s return %sCB_E_DEPTH%s; }\n", depth_of(f), (unsigned)f->depth_limit,
              raised("CB_E_DEPTH", f->loc.line), by_pair(f) ? xfmt("(%s){ .e = ", pair_type(f->ret)) : "", by_pair(f) ? " }" : "");
            O("    c->depth[%s]++;\n    ", depth_of(f));
            budget_check(f->loc.line);
        }
    }
    es(f->body);
    O("__out: ;\n");
    if (f->recursive && !f->is_migrate) O("    c->depth[%s]--;\n", depth_of(f));
    if (by_pair(f)) O("    return (%s){ .e = __e, .v = __rv };\n}\n\n", pair_type(f->ret));
    else O("    return __e;\n}\n\n");
    F = NULL;
}

/* Pieces of the program compiled apart (compile.c cuts the C at CB_UNIT_MARK):
 * a source file's functions stay in one piece, so that they can be inlined
 * into each other, unless the file is larger than a piece; the largest go
 * first, each into the smallest piece so far. */
typedef struct { int from, to; size_t size; } Run;
static Loc loc_of(int i) { return i < P->nfuncs ? P->funcs[i]->loc : P->migrates[i - P->nfuncs]->loc; }
/* Functions up to this many bytes of C are copied into each piece that calls
 * them. On AnyCraft (Nov 2026, 18k functions, 12 pieces, gcc, instructions a
 * tick against one piece): no copies +8-10%, 2 KB +1-3%, 6 KB -0.5..+0.6%,
 * 12 KB +0.6..+1.5% and a third more compile work. That C had longer names
 * for its variables: the same functions are 0.87 of the size since. */
#define DUP_MAX 5400
/* A function called in a loop, of up to this many bytes of C, is `inline`: gcc then weighs copying one into its
 * callers against a limit made for C, not for C with its checks written out. More is not faster (3000 was slower on
 * an interpreter) and costs compile time: st 1000 +6%, 3000 +15%. */
#define INLINE_MAX 1000
static int cmp_run_size(const void *a, const void *b) {
    const Run *x = a, *y = b;
    if (x->size != y->size) return x->size < y->size ? 1 : -1;
    return x->from - y->from;
}
static Run *assign_units(Program *p, Buf *texts, int n, int units, int *unit_of, int *count) {
    size_t total = 0;
    for (int i = 0; i < n; i++) if (unit_of[i] < units) total += texts[i].n;
    size_t target = total / (size_t)units + 1;
    Run *runs = NULL;
    int nruns = 0;
    for (int i = 0; i < n;) {
        Func *f = i < p->nfuncs ? p->funcs[i] : p->migrates[i - p->nfuncs];
        int j = i;
        size_t size = 0;
        if (unit_of[i] >= units) { i++; continue; }
        while (j < n && unit_of[j] < units) {
            Func *g = j < p->nfuncs ? p->funcs[j] : p->migrates[j - p->nfuncs];
            if (j > i && (!f->loc.file || !g->loc.file || strcmp(f->loc.file, g->loc.file))) break;
            if (j > i && size + texts[j].n > target) break;
            size += texts[j].n;
            j++;
        }
        Run r = { i, j, size };
        PUSH(runs, nruns, r);
        i = j;
    }
    *count = nruns;
    /* With many files, assigning by size makes a small edit reshuffle
     * every piece. Hash the relative path, independent of checkout and
     * order. A file larger than a piece still gets several pieces. */
    if (local_headers && nruns >= 4 * units) {
        int *used = xalloc((size_t)units * sizeof *used);
        int part = 0;
        for (int r = 0; r < nruns; r++) {
            const char *file = loc_of(runs[r].from).file;
            if (!file) file = "";
            const char *rel = file, *next;
            while ((next = strstr(rel, "/changeable/"))) rel = next + strlen("/changeable/");
            const char *prev = r ? loc_of(runs[r - 1].from).file : NULL;
            part = prev && !strcmp(prev, file) ? part + 1 : 0;
            int k = (int)((fnv1a(rel, strlen(rel), FNV_SEED) + part) % (uint64_t)units);
            if (runs[r].size) used[k] = 1;
            for (int i = runs[r].from; i < runs[r].to; i++) unit_of[i] = k;
        }
        int filled = 0;
        for (int k = 0; k < units; k++) if (used[k]) filled++;
        free(used);
        if (filled == units) return runs;
    }
    if (nruns > 1) qsort(runs, (size_t)nruns, sizeof *runs, cmp_run_size);
    size_t *fill = xalloc(sizeof *fill * (size_t)units);
    for (int r = 0; r < nruns; r++) {
        int best = 0;
        for (int k = 1; k < units; k++)
            if (fill[k] < fill[best]) best = k;
        for (int i = runs[r].from; i < runs[r].to; i++) unit_of[i] = best;
        fill[best] += runs[r].size;
    }
    free(fill);
    return runs;
}

/* The C of a file that knows C's names, whole: what it needs of the program,
 * then the headers as the file includes them, then its functions. */
#define ABROAD "\n# 1 \"<cbang>\" 3\n"
static void want(const char *text, size_t n) {
    for (size_t i = 2; i <= n; i++) {
        if (i != n && (isalnum((unsigned char)text[i]) || text[i] == '_')) continue;
        for (int k = *ending(text + i); k; k = told[k - 1].next) {
            Told *d = &told[k - 1];
            if (d->want || d->len > i || memcmp(text + i - d->len, d->name, d->len)) continue;
            d->want = 1;
            want(out->p + d->at, d->end - d->at);
        }
    }
}
static void finish_border(Program *p, CInc *c, Buf *all, Buf *piece) {
    c->text.n = 0;
    if (!piece->n || piece->p[strspn(piece->p, "\n")] == 0) { buf_puts(&c->text, ""); free(piece->p); return; }
    out = all;
    for (int i = 0; i < ntold; i++) told[i].want = 0;
    want(piece->p, piece->n);
    out = &c->text;
    O("/* generated by %s: do not edit */" ABROAD "#define CB_EXPORTS\n#include <cbang_rt.h>" ABROAD, CB_VERSION);
    O("#define CB_FN __attribute__((visibility(\"hidden\")))\nextern CbExportEnv cb_export_env CB_FN;\n"
      "static __attribute__((noinline, cold, unused)) void cb_export_failed(int32_t code, const char *fn, int32_t line, const char *name) {\n"
      "    CbCtx x = { .host = cb_export_env.c->host, .err_code = code, .err_fn = fn, .err_line = line, .in_parallel = 1 };\n    x.host->export_error(&x, code, name);\n}\n");
    for (int i = 0; i < ntold; i++) if (told[i].want) buf_putn(out, all->p + told[i].at, told[i].end - told[i].at);
    for (int i = 0; i < c->nheaders; i++) O("# %d \"%s\"\n#include \"%s\"\n", c->lines[i], c->path, c->headers[i]);
    O("# 1 \"%s\"\n", c->path);
    border = c;
    abroad = 0;
    for (int i = 0; i < p->nfuncs; i++) {
        int nc;
        if (!p->funcs[i]->is_export || cinc_at(p, p->funcs[i]->loc) != c) continue;
        emit_export_sig(p->funcs[i], &nc);
        O(";\n");
    }
    border = NULL;
    abroad = 1;
    buf_putn(out, piece->p, piece->n);
    free(piece->p);
    out = all;
}

char *cb_emit(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash) {
    return cb_emit_units(p, code_hash, source_hash, schema_hash, from_hash, 1, 0);
}

/* A function called from another piece is CB_FN, hidden inside the
 * library. On Windows only the explicit exports are visible outside. */
static const char *piece_head(void) {
    return cb_target_windows() ? "#include \"rt_win.h\"\n\n#define CB_FN\n\n"
                               : "#include \"rt.h\"\n\n#define CB_FN __attribute__((visibility(\"hidden\")))\n\n";
}
static const char *dll_export(void) { return cb_target_windows() ? "__declspec(dllexport) " : ""; }

static void emit_types(Program *p) {
    O("/* generated by %s: do not edit */\n%s", CB_VERSION, piece_head());
    /* a program may be emitted again (compile.c, a build in one piece after one in pieces) */
    for (int i = 0; i < p->nstructs; i++) p->structs[i]->emitted = 0;
    p->state->emitted = 0;
    if (p->old) {
        for (int i = 0; i < p->old->nstructs; i++) p->old->structs[i]->emitted = 0;
        if (p->old->state) p->old->state->emitted = 0;
    }
    ntold = 0;
    if (p->nincs) memset(endings, 0, sizeof endings);
    for (int i = 0; i < p->nstructs; i++) emit_struct(p->structs[i]);
    emit_struct(p->state);
    if (p->old && (p->nmigrates || p->nrenames)) {
        for (int i = 0; i < p->old->nstructs; i++) emit_struct(p->old->structs[i]);
        emit_struct(p->old->state);
    }
    O("\n");
    emit_schema();
    type_end = ndecls;
    O("\n");
}

static void emit_text(Func *f, CInc *in, Buf *text, size_t *sig_at) {
    Buf body = { 0 };
    buf_puts(&body, "");
    outlined.n = 0;
    if (outlined.p) outlined.p[0] = 0;
    out = &body;
    emit_func(f, in);
    buf_puts(text, "");
    if (outlined.n) buf_putn(text, outlined.p, outlined.n);
    *sig_at = text->n;      /* the definition's linkage goes here, once it is known */
    buf_putn(text, body.p, body.n);
    free(body.p);
}

/* Every function's C on its own (parallel bodies found inside one come before
 * it), and which functions each one names. sig_at: where the definition's
 * linkage goes, once it is known. */
static Buf *emit_texts(Program *p, size_t *sig_at, Buf *plain, size_t *plain_at) {
    int n = p->nfuncs + p->nmigrates;
    Buf *all = out, *texts = xalloc(sizeof *texts * (size_t)(n + 1));
    free(call_edges);
    call_edges = NULL;
    ncall_edges = 0;
    call_unknown = 0;
    for (int i = 0; i < n; i++) {
        Func *f = i < p->nfuncs ? p->funcs[i] : p->migrates[i - p->nfuncs];
        CInc *in = border_of(f);
        calls_from = i;
        names_c = 0;
        emit_text(f, in, &texts[i], &sig_at[i]);
        calls_from = -1;
        /* Nothing of C's in it: as the other files write theirs, it can be copied into them. */
        if (in && !names_c && !f->is_export && texts[i].n) emit_text(f, NULL, &plain[i], &plain_at[i]);
    }
    out = all;
    return texts;
}

/* called by the holder or by C, not by the program's own functions */
static int is_root(Program *p, int i) {
    if (i >= p->nfuncs || p->funcs[i]->is_export) return 1;
    const char *name = p->funcs[i]->name;
    return !strcmp(name, "init") || !strcmp(name, "tick") || !strcmp(name, "cbang_restore") || !strcmp(name, "cbang_prewarm");
}

static Func *func_at(Program *p, int i) { return i < p->nfuncs ? p->funcs[i] : p->migrates[i - p->nfuncs]; }

/* callees[i][..ncallees[i]]: the functions that function i names */
static int **list_callees(int n, int **ncallees_out) {
    int *ncallees = xalloc(sizeof(int) * (size_t)(n + 1)), **callees = xalloc(sizeof(int *) * (size_t)(n + 1));
    for (int e = 0; e + 1 < ncall_edges; e += 2) PUSH(callees[call_edges[e]], ncallees[call_edges[e]], call_edges[e + 1]);
    *ncallees_out = ncallees;
    return callees;
}

/* A function inlined into a recursive one has its locals in every level of the recursion, and the stack is
 * bounded by the frames times the limits: 16 KB of scratch space under depth(1000) are 16 MB, or nothing, as
 * the C compiler's mind changes with the code around it (AnyCraft, Dec 2026: 12 MB and 53 MB a commit apart).
 * So one that would add more than this to the bound is not inlined where it can end up in a recursion. */
#define APART_MIN (CB_THREAD_STACK / 64)
static char *list_apart(Program *p, int **callees, int *ncallees) {
    int n = p->nfuncs, *next = xalloc(sizeof(int) * (size_t)(n + 1)), *first = xalloc(sizeof(int) * (size_t)(p->nscc + 1));
    int64_t *size = xalloc(sizeof *size * (size_t)(n + 1)), *deep = xalloc(sizeof *deep * (size_t)(n + 1));
    char *apart = xalloc((size_t)(n + p->nmigrates + 1));
    for (int g = 0; g < p->nscc; g++) first[g] = -1;
    for (int i = n - 1; i >= 0; i--) { next[i] = first[p->funcs[i]->scc]; first[p->funcs[i]->scc] = i; }
    /* What is written `inline` is copied, locals and all, into its callers (a group's number is above those of the groups it calls, check.c). */
    for (int g = 0; g < p->nscc; g++)
        for (int i = first[g]; i >= 0; i = next[i]) {
            size[i] = p->funcs[i]->locals;
            for (int k = 0; k < ncallees[i]; k++) {
                int c = callees[i][k];
                if (p->funcs[c]->is_inline && p->funcs[i]->locals + size[c] > size[i]) size[i] = p->funcs[i]->locals + size[c];
            }
        }
    /* Then the callers first; deep[i]: the largest limit of a recursion that a copy of i could be in. */
    for (int g = p->nscc - 1; g >= 0; g--) {
        int64_t most = 0;
        for (int i = first[g]; i >= 0; i = next[i]) {
            if (deep[i] > most) most = deep[i];
            if (p->funcs[i]->recursive && p->funcs[i]->depth_limit > most) most = p->funcs[i]->depth_limit;
        }
        for (int i = first[g]; i >= 0; i = next[i]) {
            int64_t own = p->funcs[i]->recursive ? p->funcs[i]->depth_limit : 0;
            apart[i] = !p->funcs[i]->is_inline && most > own && size[i] > APART_MIN / most;
            for (int k = 0; k < ncallees[i]; k++) {
                int64_t under = apart[i] ? own : most;
                if (under > deep[callees[i][k]]) deep[callees[i][k]] = under;
            }
        }
    }
    free(next);
    free(first);
    free(size);
    free(deep);
    return apart;
}
#define APART "__attribute__((noinline)) "

/* Hidden definitions still bind references from this program's own files.
 * Do not give a table symbol external linkage under a name in use by C. */
static int can_split_id(Program *p) {
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (!f->is_extern && !f->is_export) continue;
        const char *name = f->c_name ? f->c_name : cinc_short(f->name);
        if (!strncmp(name, "cb_line_", 8) || !strcmp(name, "cb_module") || !strcmp(name, "cb_code_hash") ||
            !strcmp(name, "cb_source_hash") || !strcmp(name, "cb_from_hash") || !strcmp(name, "cb_init_entry")) return 0;
    }
    return 1;
}

/* A C file may also have private declarations that C! never sees.
 * Use linker names outside C's identifiers for the pieces to share. */
static const char *private_name(const char *name) {
    return P->has_c ? xfmt(" __asm__(\"cb.%s\")", name) : "";
}

static void build_decls(void) {
    O("CB_FN extern const CbModule cb_module%s;\n", private_name("module"));
    O("CB_FN extern const char cb_code_hash[]%s, cb_source_hash[]%s, cb_from_hash[]%s;\n",
      private_name("code_hash"), private_name("source_hash"), private_name("from_hash"));
}

/* Version strings, including the layout a live edit migrates from. In a large program
 * they can be compiled separately, leaving the library's tables alone.
 * Keep a function in each piece (the module getter here, the init wrapper
 * with the line numbers): clang can omit .su for a file of data alone. */
static void emit_build_id(const char *code_hash, const char *source_hash, const char *from_hash) {
    build_decls();
    O("%sconst CbModule *cbang_module(void) { return &cb_module; }\n", dll_export());
    O("CB_FN const char cb_code_hash[] = \"%s\";\n", code_hash);
    O("CB_FN const char cb_source_hash[] = \"%s\";\n", source_hash);
    O("CB_FN const char cb_from_hash[] = \"%s%s\";\n", P->migration_v2 ? CB_MIG_V2 : "", from_hash ? from_hash : "");
}

/* the library's tables, and what the holder finds it by */
static void emit_module(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash, int split_id) {
    emit_tables();
    O("static const CbErrName cb_errors[] = {\n");
    O("    { CB_E_BOUNDS, \"OutOfBounds\" }, { CB_E_DIVZERO, \"DivByZero\" }, { CB_E_STALE, \"StaleHandle\" },\n");
    O("    { CB_E_NOMEM, \"OutOfMemory\" }, { CB_E_DEPTH, \"DepthExceeded\" }, { CB_E_BUDGET, \"OutOfBudget\" },\n");
    O("    { CB_E_NOTFOUND, \"NotFound\" }, { CB_E_TOOBIG, \"TooBig\" }, { CB_E_BADNAME, \"BadName\" }, { CB_E_IO, \"IoError\" },\n");
    O("    { CB_E_NOGPU, \"NoGpu\" }, { CB_E_GPU, \"GpuError\" }, { CB_E_BADHANDLE, \"BadHandle\" }, { CB_E_BUSY, \"Busy\" }, { CB_E_TOOMANY, \"TooMany\" },\n");
    O("    { CB_E_NOTALLOWED, \"NotAllowed\" },\n");
    for (int i = 0; i < p->nerrors; i++) O("    { %d, \"%s\" },\n", p->errors[i]->code, p->errors[i]->name);
    O("};\n");
    O("static const CbMigrate cb_migrates[] = {\n");
    for (int i = 0; i < p->nmigrates; i++) O("    { \"%s\", mig_%s },\n", p->migrates[i]->mig_type, cb_cname(p->migrates[i]->mig_type));
    O("    { 0, 0 }\n};\n");
    O("static const CbOldSize cb_old_sizes[] = {\n");
    /* Traversal can read types without a migrate body, by old pool index. */
    int nold = p->migration_v2 ? p->old->nstructs + 1 : p->nmigrates;
    for (int i = 0; i < nold; i++) {
        StructDecl *sd = !p->migration_v2 ? p->migrates[i]->mig_old_sd :
                         i < p->old->nstructs ? p->old->structs[i] : p->old->state;
        O("    { \"%s\", sizeof(%s) },\n", sd->name, sname(sd));
    }
    O("    { 0, 0 }\n};\n");
    O("static const CbRename cb_renames[] = {\n");
    for (int i = 0; i < p->nrenames; i++) {
        Rename *r = p->renames[i];
        O("    { %d, %d, \"%s\" },\n", r->type_index, r->field_index, r->from);
    }
    O("    { 0, 0, NULL }\n};\n");
    if (p->pointers) {
        O("static const uint8_t cb_stays[] = {");
        for (int i = 0; i < p->nstructs; i++) O(" %d,", p->structs[i]->laid);
        O(" 0 };\nstatic const uint8_t cb_pinned[] = {");
        for (int k = 0; k < p->state->nfields; k++) O(" %d,", p->state->fields[k]->pinned);
        O(" 0 };\nstatic const char cb_text[] =");
        char *text = cb_schema_text(p), *line = text;
        while (line && *line) {
            size_t len = strcspn(line, "\n");
            O("\n    \"%.*s\\n\"", (int)len, line);
            line += len + (line[len] == '\n');
        }
        O(";\n%sconst CbPlaces cbang_places_v1 = { cb_text, cb_stays, cb_pinned };\n", dll_export());
        free(text);
    }
    if (light && split_id) O("CB_FN int cb_init_entry(CbCtx *c)%s;\n", private_name("init_entry"));
    else O("static int cb_init_entry(CbCtx *c) { return fn_init(c); }\n");
    O("static int cb_tick_entry(CbCtx *c) { return fn_tick(c); }\n");
    /* Optional, outside CbModule so code still loads into older holders. */
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (!strcmp(f->name, "cbang_prewarm") && !f->nparams && f->ret->kind == TY_VOID)
            O("%sint cbang_prewarm_v1(CbCtx *c) { return fn_cbang_prewarm(c); }\n", dll_export());
        if (!strcmp(f->name, "cbang_restore") && !f->nparams && f->ret->kind == TY_BOOL)
            O(by_pair(f) ? "%sint cbang_restore_v1(CbCtx *c, uint8_t *done) { CbR_b r = fn_cbang_restore(c); *done = r.v; return r.e; }\n"
                         : "%sint cbang_restore_v1(CbCtx *c, uint8_t *done) { return fn_cbang_restore(c, done); }\n", dll_export());
    }
    if (split_id) build_decls();
    O("%s const CbModule cb_module = {\n", split_id ? "CB_FN" : "static");
    if (p->migration_v2) from_hash = xfmt(CB_MIG_V2 "%s", from_hash);
    O("    %s%s%s%s, ", p->wide_schema ? "CB_ABI_WIDE" : "CB_ABI", p->uses_unsafe ? " | CB_ABI_UNSAFE" : "", p->more_kinds ? " | CB_ABI_KINDS" : "", p->pointers ? " | CB_ABI_POINTERS" : "");
    if (split_id) O("cb_code_hash, cb_source_hash, ");
    else O("\"%s\", \"%s\", ", code_hash, source_hash);
    if (split_id) O("\"%s\", cb_from_hash,\n", schema_hash);
    else O("\"%s\", \"%s\",\n", schema_hash, from_hash ? from_hash : "");
    O("    %d, cb_types, %d,\n", p->nstructs + 1 + p->nstorage, p->nstructs);
    O("    %d, cb_enums,\n", p->nenums);
    O("    %d,\n", p->ndepth);
    O("    %d, cb_errors,\n", 16 + p->nerrors);
    O("    cb_init_entry, cb_tick_entry,\n");
    O("    %d, cb_migrates,\n", p->nmigrates);
    O("    %d, cb_old_sizes, cb_renames, cb_wide_defaults\n};\n", nold);
    if (!split_id) O("%sconst CbModule *cbang_module(void) { return &cb_module; }\n", dll_export());
}

/* Work list for finding all the copies a set of functions needs. */
typedef struct {
    Buf *texts;
    char *small;
    int **callees, *ncallees, *todo;
} Copies;

/* Add todo[0..count) and all their small callees. The initial functions
 * must not be in the piece yet. With a limit, just measure how much C
 * that would add, stopping there and undoing the marks afterwards. */
static size_t include_calls(Copies *c, char *in, int count, size_t limit) {
    size_t size = 0;
    for (int i = 0; i < count; i++) in[c->todo[i]] = 1;
    for (int i = 0; i < count; i++) {
        int f = c->todo[i];
        size += c->texts[f].n;
        if (limit && size >= limit) break;
        for (int j = 0; j < c->ncallees[f]; j++) {
            int g = c->callees[f][j];
            if (c->small[g] && !in[g]) { in[g] = 1; c->todo[count++] = g; }
        }
    }
    if (limit) for (int i = 0; i < count; i++) in[c->todo[i]] = 0;
    return size;
}

/* Find a run to move out of the heaviest piece. The functions that
 * aren't copies will certainly leave it. Charge the receiving piece
 * for every new copy too. Maximize the guaranteed drop in the larger
 * of these two loads, or leave the assignment alone. */
static Run *move_run(Copies *c, Run *runs, int n, const int *unit_of, int from, char *dest, size_t gap) {
    Run *best = NULL;
    size_t gain = 0;
    for (int r = 0; r < n; r++) {
        Run *run = &runs[r];
        if (unit_of[run->from] != from) continue;
        size_t out = 0;
        int count = 0;
        for (int i = run->from; i < run->to; i++) if (!c->small[i] && c->texts[i].n) {
            out += c->texts[i].n;
            c->todo[count++] = i;
        }
        if (out <= gain || out >= gap) continue;
        size_t add = include_calls(c, dest, count, gap);
        if (add >= gap - gain) continue;
        gain = gap - add < out ? gap - add : out;
        best = run;
    }
    return best;
}

char *cb_emit_units(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash,
                    int max_units, size_t unit_min) {
    Buf b = { 0 };
    out = &b;
    P = p;
    light = 0;
    /* Even a few hundred functions can produce many copies of the
     * same helpers on a machine with enough cores for a wide split. */
    local_headers = max_units > 1 && !p->nincs &&
                    (p->nfuncs >= 1024 || (max_units >= 16 && p->nfuncs >= 256)) && can_split_id(p);
    if (local_headers) begin_decls();
    emit_types(p);
    int n = p->nfuncs + p->nmigrates;
    size_t *sig_at = xalloc(sizeof *sig_at * (size_t)(n + 1)), *plain_at = xalloc(sizeof *plain_at * (size_t)(n + 1)), total = 0;
    if (local_headers) uses_line = xalloc((size_t)(n + 1));
    Buf *plain = xalloc(sizeof *plain * (size_t)(n + 1)), *texts = emit_texts(p, sig_at, plain, plain_at);
    int *ncallees, **callees = list_callees(n, &ncallees);
    char *apart = list_apart(p, callees, ncallees);

    /* A function that nothing calls is left out. */
    char *used = xalloc((size_t)(n + 1));
    int *todo = xalloc(sizeof(int) * (size_t)(n + 1)), ntodo = 0;
    for (int i = 0; i < n; i++)
        if (is_root(p, i) || call_unknown) { used[i] = 1; todo[ntodo++] = i; }
    while (ntodo) {
        int f = todo[--ntodo];
        for (int c = 0; c < ncallees[f]; c++)
            if (!used[callees[f][c]]) { used[callees[f][c]] = 1; todo[ntodo++] = callees[f][c]; }
    }
    for (int i = 0; i < n; i++) {
        if (!used[i]) { texts[i].n = 0; ncallees[i] = 0; }
        total += texts[i].n;
    }

    int units = max_units < 1 ? 1 : max_units;
    if (unit_min) {
        size_t fit = total / unit_min;
        /* At a megabyte or more, starting a few more compilers pays off
         * if at least half the cores would otherwise sit idle. */
        if (!p->nincs && fit >= 4 && 2 * fit <= (size_t)units) fit *= 2;
        if ((size_t)units > fit) units = (int)fit;
    }
    if (units > n) units = n;
    if (units < 1) units = 1;
    /* One piece per core can leave a small edit compiling megabytes on
     * one core. Even 1 MiB of bodies can grow to nearly 2 MiB with
     * headers and helper copies. Split those groups further without
     * changing the number of compilers running at once.
     * An explicit CBANG_JOBS chooses the piece count too (unit_min is 0). */
    int finer = local_headers && unit_min && units <= 32 && total / (size_t)units >= 4 * unit_min;
    if (finer) units *= units <= 64 / 3 ? 3 : 2;
    int *unit_of = xalloc(sizeof(int) * (size_t)(n + 1));
    /* a file that knows C's names is a piece of its own, after the others, for the C files' part of the build */
    int own = units;
    units += p->nincs;
    for (int i = 0; i < p->nfuncs && p->nincs; i++) {
        CInc *c = cinc_at(p, loc_of(i));
        for (int k = 0; k < p->nincs && c; k++) if (p->incs[k] == c) unit_of[i] = own + k;
    }
    int nruns = 0;
    Run *runs = own > 1 ? assign_units(p, texts, n, own, unit_of, &nruns) : NULL;

    /* A small function is copied, static, into every piece that calls it, so
     * that it is inlined as it would be in one piece; the rest live in one
     * piece, and are CB_FN if a function in another piece calls them. */
    char *small = xalloc((size_t)(n + 1));
    for (int i = 0; i < p->nfuncs && units > 1 && !call_unknown; i++)
        small[i] = (unit_of[i] < own || plain[i].n) && !p->funcs[i]->island_entry && (plain[i].n ? plain[i].n : texts[i].n) <= (p->funcs[i]->is_inline ? (size_t)-1 : DUP_MAX) && !is_root(p, i);
    char *in = xalloc((size_t)units * (size_t)(n + 1));     /* in[k * n + i]: function i is in piece k */
    Copies copies = { texts, small, callees, ncallees, todo };
    /* A small helper that brings a whole tree of other helpers with it
     * is expensive to copy. With more pieces, lower the size limit for
     * helpers with several call sites. Keeping the usual limit for one
     * or two preserves inlining in AnyCraft's world generator. Leave
     * explicit inlining and loop calls alone. */
    int many = finer || (local_headers && units >= 8);
    int *calls = many ? xalloc(sizeof *calls * (size_t)n) : NULL;
    if (many) for (int i = 0; i < n; i++)
        for (int k = 0; k < ncallees[i]; k++) calls[callees[i][k]]++;
    const size_t tree_limit = 32 * 1024;
    for (int i = 0; local_headers && i < p->nfuncs; i++) {
        if (!small[i] || !used[i] || p->funcs[i]->is_inline || p->funcs[i]->in_loop) continue;
        if (many && calls[i] > 2 && texts[i].n > 2304) { small[i] = 0; continue; }
        todo[0] = i;
        if (include_calls(&copies, in, 1, tree_limit) >= tree_limit) small[i] = 0;
    }
    free(calls);
    size_t *load = xalloc(sizeof *load * (size_t)units);
    int hi = -1, lo = -1;
    for (int round = 0;; round++) {
        for (int k = 0; k < units; k++) {
            if (round && k != hi && k != lo) continue;
            char *ink = in + (size_t)k * (size_t)n;
            memset(ink, 0, (size_t)n);
            ntodo = 0;
            /* With local headers, leave copies out of their home piece
             * too unless a caller there actually needs them. */
            for (int i = 0; i < n; i++)
                if (used[i] && unit_of[i] == k && (!local_headers || !small[i])) todo[ntodo++] = i;
            load[k] = include_calls(&copies, ink, ntodo, 0);
        }

        /* A path hash can give one compiler far more work than the rest.
         * Keep cache locality by moving only a few runs and leave small
         * differences alone: bytes of C are only an estimate. */
        if (!local_headers || round >= 8 * units) break;
        hi = lo = 0;
        for (int k = 1; k < units; k++) {
            if (load[k] > load[hi]) hi = k;
            if (load[k] < load[lo]) lo = k;
        }
        size_t gap = load[hi] - load[lo];
        if (gap <= load[hi] / 10) break;
        Run *run = move_run(&copies, runs, nruns, unit_of, hi, in + (size_t)lo * (size_t)n, gap);
        if (!run) break;
        for (int i = run->from; i < run->to; i++) unit_of[i] = lo;
    }
    free(runs);
    char *external = xalloc((size_t)(n + 1));
    for (int i = 0; i < n; i++)
        external[i] = used[i] && (is_root(p, i) || p->funcs[i]->island_entry || call_unknown);
    for (int k = 0; k < units; k++)
        for (int e = 0; e + 1 < ncall_edges; e += 2)
            if (used[call_edges[e]] && in[(size_t)k * (size_t)n + (size_t)call_edges[e]] && !small[call_edges[e + 1]] && unit_of[call_edges[e + 1]] != k)
                external[call_edges[e + 1]] = 1;

    /* A helper copied into many files must keep the same text when lines
     * move above it. Only the error path needs the function's first line. */
    if (local_headers) for (int i = 0; i < n; i++) {
        if (!used[i]) uses_line[i] = 0;
        if (!uses_line[i]) continue;
        const char *name = xfmt("cb_line_%s", line_name(func_at(p, i)));
        size_t at = b.n;
        O("CB_FN extern const int32_t %s%s;\n", name, private_name(name));
        decl(name, b.p + at);
    }
    emit_consts(0);
    for (int i = 0; i < p->nfuncs; i++)
        if (p->funcs[i]->is_extern) {
            size_t at = b.n;
            emit_extern(p->funcs[i]);
            if (local_headers && b.n > at) decl(extern_name(p->funcs[i]), b.p + at);
            if (p->nincs && b.n > at) tell(extern_name(p->funcs[i]), at);
        }
    for (int i = 0; i < n; i++)
        if (external[i] && !func_at(p, i)->is_extern) {
            Func *f = func_at(p, i);
            size_t at = b.n;
            O("CB_FN "); emit_sig(f); O(";\n");
            if (local_headers) decl(f->is_migrate ? own_name(f) : xfmt("fn_%s", own_name(f)), b.p + at);
        }
    int split_module = 0;
    for (int k = 0; k < units; k++) {
        char *ink = in + (size_t)k * (size_t)n;
        if (local_headers && !load[k]) continue;
        Buf piece = { 0 };
        if (k >= own) {
            buf_puts(&piece, "");
            out = &piece;
            for (int i = 0; i < n; i++) todo[i] = 0;
            for (int e = 0; e + 1 < ncall_edges; e += 2) if (used[call_edges[e]] && ink[call_edges[e]]) todo[call_edges[e + 1]] = 1;
            for (int i = 0; i < p->nfuncs; i++) if ((ink[i] || todo[i]) && external[i] && !p->funcs[i]->is_extern) { O("CB_FN "); emit_sig(p->funcs[i]); O(";\n"); }
        } else O("%s", CB_UNIT_MARK);
        for (int i = 0; i < n; i++)
            if (ink[i] && !external[i] && !p->funcs[i]->is_extern) { O("static "); emit_sig(p->funcs[i]); O(";\n"); }
        O("\n");
        for (int i = 0; i < n; i++) {
            if (!ink[i] || (i < p->nfuncs && p->funcs[i]->is_extern)) continue;
            /* Leave a function in the last piece for clang's stack report. */
            if (k == own - 1 && external[i]) split_module = 1;
            const Buf *t = k != unit_of[i] && plain[i].n ? &plain[i] : &texts[i];
            size_t at = t == &texts[i] ? sig_at[i] : plain_at[i];
            buf_putn(out, t->p, at);
            O("%s%s", external[i] ? "CB_FN " : apart[i] ? "static " : i < p->nfuncs && p->funcs[i]->is_inline ? "static inline __attribute__((always_inline)) " : p->funcs[i]->in_loop && (plain[i].n ? plain[i].n : texts[i].n) <= INLINE_MAX ? "static inline " : "static ", apart[i] ? APART : "");
            buf_putn(out, t->p + at, t->n - at);
        }
        out = &b;
        if (k >= own) finish_border(p, p->incs[k - own], &b, &piece);
    }
    for (int i = 0; i < n; i++) { free(texts[i].p); free(plain[i].p); }
    free(texts);
    free(plain);
    free(sig_at);
    free(plain_at);
    free(unit_of);
    free(load);
    free(external);
    free(apart);
    free(small);
    for (int i = 0; i < n; i++) free(callees[i]);
    free(callees);
    free(ncallees);
    free(in);
    free(todo);
    free(used);

    emit_consts(1);
    /* Keep all the same functions together. Only the build id needs another
     * piece, so that an edit elsewhere leaves the last piece cached too. */
    int split_id = own > 1 && !p->nincs && total >= 1024 * 1024 && can_split_id(p);
    /* With headers the program's C may already have names like cb_module.
     * Keep the module private, but compile it apart from the last group
     * of functions. A change in C then need not recompile that group. */
    if (split_module && own > 1 && p->nincs && total >= 1024 * 1024) O("%s", CB_UNIT_MARK);
    emit_module(p, code_hash, source_hash, schema_hash, from_hash, split_id);
    if (split_id) {
        O("%s", CB_UNIT_MARK);
        emit_build_id(code_hash, source_hash, from_hash);
    }
    if (local_headers) {
        for (int i = 0; i < n; i++) if (uses_line[i]) {
            Func *f = func_at(p, i);
            O("CB_FN const int32_t cb_line_%s = %d;\n", line_name(f), f->loc.line);
        }
        free(uses_line);
    }
    return b.p;
}

/* ---------- light builds ----------
 * For a program that is changed and built over and over (CBANG_LIGHT, compile.c):
 * many small pieces, each a file of its own that is the same text as long as
 * its functions and what they use are, in whatever program they are, so that
 * compile.c finds most of them compiled already. */

static void light_pools(Program *p) {
    for (int i = 0; i < p->nstructs; i++) {
        const char *name = pool_of(p->structs[i]);
        decl(name, xfmt("CB_FN extern const int %s;\n", name));
        O("CB_FN const int %s = %d;\n", name, p->structs[i]->index);
    }
    for (int i = 0; i < p->nstorage; i++) {
        if (p->storage[i]->kind != TY_VECTOR) continue;
        const char *name = vec_of(p->storage[i]);
        decl(name, xfmt("CB_FN extern const int %s;\n", name));
        O("CB_FN const int %s = %d;\n", name, p->storage[i]->storage);
    }
}

/* what a piece may need, by name; the tables of the library then hold the values */
static void light_decls(Program *p, const char *small, int *line_at) {
    for (int k = 0; k < p->state->nfields; k++) {
        const char *name = xfmt("go_%s", cb_cname(p->state->fields[k]->name));
        decl(name, xfmt("CB_FN extern const size_t %s;\n", name));
        O("CB_FN const size_t %s = offsetof(struct S_state, f_%s);\n", name, name + 3);
    }
    light_pools(p);
    if (p->old && p->nmigrates) light_pools(p->old);
    for (int i = 0; i < p->nconsts; i++) {
        if (!p->consts[i]->table) continue;
        Buf *all = out, one = { 0 };
        out = &one;
        emit_table(p->consts[i], !is_large(p->consts[i]));
        out = all;
        decl(xfmt("cbk_%s", cb_cname(p->consts[i]->name)), one.p);
        free(one.p);
    }
    for (int i = 0; i < p->nfuncs + p->nmigrates; i++) {
        Func *f = func_at(p, i);
        Buf *all = out, one = { 0 };
        out = &one;
        if (f->is_extern) {
            emit_extern(f);
            out = all;
            if (one.n) decl(extern_name(f), one.p);
            free(one.p);
            continue;
        }
        const char *name = xfmt("ln_%s", line_name(f));
        line_at[i] = ndecls;
        decl(name, xfmt("CB_FN extern const CbAt %s;\n", name));
        if (f->recursive && !f->is_migrate) {
            decl(depth_of(f), xfmt("CB_FN extern const int %s;\n", depth_of(f)));
            buf_printf(all, "CB_FN const int %s = %d;\n", depth_of(f), f->depth_slot);
        }
        if (!small[i]) {
            O("CB_FN ");
            emit_sig(f);
            O(";\n");
            decl(f->is_migrate ? own_name(f) : xfmt("fn_%s", own_name(f)), one.p);
            if (is_root(p, i)) buf_putn(all, one.p, one.n);
        }
        free(one.p);
        out = all;
    }
}

/* Only a function that can raise an error in a piece needs a location. */
static void light_lines(Program *p, const int *line_at) {
    for (int i = 0; i < p->nfuncs + p->nmigrates; i++) {
        Func *f = func_at(p, i);
        if (f->is_extern || decls[line_at[i]].piece < 0) continue;
        const char *name = decls[line_at[i]].name;
        O("CB_FN const struct { int32_t line; char fn[%zu]; } %s = { %d, \"%s\" };\n", strlen(f->name) + 1, name, f->loc.line, f->name);
    }
}

static Program *sorted_in;
static int cmp_func_place(const void *a, const void *b) {
    int i = *(const int *)a, j = *(const int *)b;
    Func *f = func_at(sorted_in, i), *g = func_at(sorted_in, j);
    if (f->is_migrate != g->is_migrate) return f->is_migrate - g->is_migrate;
    int c = strcmp(f->loc.file ? f->loc.file : "", g->loc.file ? g->loc.file : "");
    if (c) return c;
    if (f->loc.line != g->loc.line) return f->loc.line - g->loc.line;
    c = f->name && g->name ? strcmp(f->name, g->name) : 0;
    return c ? c : i - j;
}

/* Up to this many bytes of C a function is copied into the pieces that call it, to be inlined there. */
#define LIGHT_DUP 600
/* In a large program, share a compiler invocation among neighbouring small
 * pieces. Count copies in the limit on code rebuilt after a small edit.
 * Keep directories separate so shared sources still share the cache. */
#define LIGHT_TINY (32 * 1024)
#define LIGHT_BATCH (48 * 1024)
/* A piece ends with its source file, or past LIGHT_MIN bytes at a function
 * whose name says so, so that a function added or removed moves no other
 * boundary; and past LIGHT_MAX at any. */
#define LIGHT_MIN (64 * 1024)
#define LIGHT_MAX (256 * 1024)

static int same_directory(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *x = strrchr(a, '/'), *y = strrchr(b, '/');
    return x && y && x - a == y - b && !memcmp(a, b, (size_t)(x - a));
}

/* C as a file of its own, with the declarations it needs */
static char *piece_file(Buf *body, int piece) {
    Buf t = { 0 };
    buf_puts(&t, piece_head());
    put_decls(&t, body->p, piece);
    buf_putn(&t, body->p, body->n);
    free(body->p);
    return t.p;
}

/* Keep the whole C on disk for inspection. When compiling it apart, use
 * only the declarations the piece names. A new external function in one
 * file then leaves the object files of unrelated callers alone. */
char *cb_piece_file(const char *src, size_t n, int piece) {
    if (!local_headers) return NULL;
    Buf body = { 0 };
    buf_putn(&body, src, n);
    return piece_file(&body, piece);
}

/* The program's pieces, each a file of its own; the last has the library's tables. */
char **cb_emit_light(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash, int *npieces) {
    Buf b = { 0 };
    out = &b;
    P = p;
    light = 1;
    local_headers = 0;
    begin_decls();
    emit_types(p);
    int n = p->nfuncs + p->nmigrates;
    size_t *sig_at = xalloc(sizeof *sig_at * (size_t)(n + 1));
    Buf *texts = emit_texts(p, sig_at, NULL, NULL);      /* no file has C's headers here */
    int *ncallees, **callees = list_callees(n, &ncallees);

    char *small = xalloc((size_t)(n + 1));
    int *order = xalloc(sizeof(int) * (size_t)(n + 1)), nhome = 0;
    for (int i = 0; i < n; i++) {
        Func *f = func_at(p, i);
        small[i] = !is_root(p, i) && !f->island_entry && texts[i].n <= LIGHT_DUP && !call_unknown;
        if (!small[i] && !f->is_extern) order[nhome++] = i;
    }
    sorted_in = p;
    qsort(order, (size_t)nhome, sizeof *order, cmp_func_place);
    int *line_at = xalloc(sizeof *line_at * (size_t)(n + 1));
    light_decls(p, small, line_at);

    /* which piece each function is in, and where each piece begins in `order` */
    int *piece_of = xalloc(sizeof(int) * (size_t)(n + 1)), *from = NULL, np = 0;
    size_t size = 0;
    for (int k = 0; k < nhome; k++) {
        Func *f = func_at(p, order[k]), *g = k ? func_at(p, order[k - 1]) : NULL;
        if (!g || f->is_migrate != g->is_migrate || strcmp(f->loc.file ? f->loc.file : "", g->loc.file ? g->loc.file : "") || size >= LIGHT_MAX ||
            (size >= LIGHT_MIN && fnv1a(own_name(f), strlen(own_name(f)), FNV_SEED) % 4 == 0)) {
            PUSH(from, np, k);
            size = 0;
        }
        piece_of[order[k]] = np - 1;
        size += texts[order[k]].n;
    }
    PUSH(from, np, nhome);
    np--;

    /* The pieces with what the holder calls, and those they call: whole, as a
     * piece is the same in every program only if all of it is there. */
    char *wanted = xalloc((size_t)(np + 1)), **pieces = xalloc(sizeof *pieces * (size_t)(np + p->nconsts + 3));
    int *todo = xalloc(sizeof(int) * (size_t)(np + 1)), ntodo = 0, nout = 0;
    int *in = xalloc(sizeof(int) * (size_t)(n + 1)), *list = xalloc(sizeof(int) * (size_t)(n + 1));     /* in[i]: the last piece, + 1, that function i was put in */
    for (int k = 0; k < nhome; k++)
        if ((is_root(p, order[k]) || call_unknown) && !wanted[piece_of[order[k]]]) { wanted[piece_of[order[k]]] = 1; todo[ntodo++] = piece_of[order[k]]; }
    /* Find reachable pieces before joining any. A neighbour must never
     * bring in an unused piece or the external calls it makes. */
    Run *copies = xalloc(sizeof *copies * (size_t)(np + 1));
    int *extra = NULL, nextra = 0;
    while (ntodo) {
        int k = todo[--ntodo], nl = 0;
        for (int j = from[k]; j < from[k + 1]; j++) { in[order[j]] = k + 1; list[nl++] = order[j]; }
        int nown = nl;
        for (int j = 0; j < nl; j++)
            for (int c = 0; c < ncallees[list[j]]; c++) {
                int g = callees[list[j]][c];
                if (small[g]) { if (in[g] != k + 1) { in[g] = k + 1; list[nl++] = g; } }
                else if (!func_at(p, g)->is_extern && !wanted[piece_of[g]]) { wanted[piece_of[g]] = 1; todo[ntodo++] = piece_of[g]; }
            }
        copies[k].from = nextra;
        for (int j = 0; j < nl; j++) copies[k].size += texts[list[j]].n;
        for (int j = nown; j < nl; j++) PUSH(extra, nextra, list[j]);
        copies[k].to = nextra;
    }

    /* Neighbouring pieces can use the same helper. Keep just one copy in
     * their C file, including when it is reached through other helpers. */
    memset(in, 0, sizeof(int) * (size_t)n);
    for (int k = 0; k < np; k++) {
        if (!wanted[k]) continue;
        int end = k + 1;
        size_t bytes = copies[k].size;
        if (np >= 64 && bytes <= LIGHT_TINY) {
            while (end < np && wanted[end] && copies[end].size <= LIGHT_TINY && bytes + copies[end].size <= LIGHT_BATCH) {
                Func *f = func_at(p, order[from[end]]);
                if (f->is_migrate || !same_directory(f->loc.file, loc_of(order[from[k]]).file)) break;
                /* A boundary by name, as within large files, keeps an insertion local. */
                if (fnv1a(own_name(f), strlen(own_name(f)), FNV_SEED) % 8 == 0) break;
                bytes += copies[end++].size;
            }
        }
        int nown = from[end] - from[k], nl = nown;
        memcpy(list, order + from[k], sizeof(int) * (size_t)nown);
        for (int i = k; i < end; i++)
            for (int j = copies[i].from; j < copies[i].to; j++) {
                int g = extra[j];
                if (in[g] != k + 1) { in[g] = k + 1; list[nl++] = g; }
            }
        qsort(list + nown, (size_t)(nl - nown), sizeof *list, cmp_func_place);
        Buf body = { 0 };
        out = &body;
        for (int j = nown; j < nl; j++) { O("static "); emit_sig(func_at(p, list[j])); O(";\n"); }
        O("\n");
        for (int j = nown; j < nl + nown; j++) {        /* the copies first */
            int i = list[j < nl ? j : j - nl];
            buf_putn(&body, texts[i].p, sig_at[i]);
            /* a piece does not know who calls its functions (that is not its text): any that would be too much in the usual recursion */
            O("%s", !small[i] ? "CB_FN " : func_at(p, i)->locals > APART_MIN / 1000 ? "static " APART : "static ");
            buf_putn(&body, texts[i].p + sig_at[i], texts[i].n - sig_at[i]);
        }
        pieces[nout++] = piece_file(&body, k);
        k = end - 1;
    }
    out = &b;
    free(copies);
    free(extra);
    /* a large constant table is a piece by itself, if one names it */
    for (int i = 0; i < p->nconsts; i++) {
        if (!p->consts[i]->table || !is_large(p->consts[i])) continue;
        int d = (int)(intptr_t)nmap_get(&decl_at, xfmt("cbk_%s", cb_cname(p->consts[i]->name))) - 1;
        if (d < 0 || decls[d].piece < 0) continue;
        Buf body = { 0 };
        out = &body;
        emit_table(p->consts[i], 1);
        out = &b;
        pieces[nout++] = piece_file(&body, np + i);
    }
    /* In a large program the layout, line numbers and build id change
     * independently. A small one saves more by starting just one compiler. */
    int split = (b.n >= LIGHT_MIN || n >= 1024) && can_split_id(p);
    if (split) {
        Buf id = { 0 }, lines = { 0 };
        out = &id;
        O("%s", piece_head());
        emit_build_id(code_hash, source_hash, from_hash);
        pieces[nout++] = id.p;
        out = &lines;
        O("%s", piece_head());
        O("CB_FN int fn_init(CbCtx *c);\n");
        if (p->has_c) O("CB_FN int cb_init_entry(CbCtx *c)%s;\n", private_name("init_entry"));
        O("CB_FN int cb_init_entry(CbCtx *c) { return fn_init(c); }\n");
        light_lines(p, line_at);
        pieces[nout++] = lines.p;
        out = &b;
    } else light_lines(p, line_at);
    free(line_at);
    emit_module(p, code_hash, source_hash, schema_hash, from_hash, split);
    pieces[nout++] = b.p;
    for (int i = 0; i < n; i++) { free(texts[i].p); free(callees[i]); }
    free(texts);
    free(callees);
    free(ncallees);
    free(sig_at);
    free(small);
    free(order);
    free(piece_of);
    free(from);
    free(wanted);
    free(todo);
    free(in);
    free(list);
    light = 0;
    *npieces = nout;
    return pieces;
}
