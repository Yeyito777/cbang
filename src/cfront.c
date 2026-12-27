/* cfront.c: reads one preprocessed C file whole: gnu11 as gcc and clang take
 * it, with the types of every expression and the layout of every struct, and
 * what is done with each variable and function. The tokens are kept, so that
 * cfemit.c can write the file out again with a few edits and nothing else
 * changed. A file is read by a process of its own, and nothing is freed. */
#include "cfront.h"
#include <setjmp.h>
#include <limits.h>
#include <ctype.h>

/* ---------- memory ---------- */
static char *pool;
static size_t pool_left;
void *cf_alloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (n > pool_left) {
        size_t cap = n > (4u << 20) ? n : (4u << 20);
        pool = xalloc(cap);
        pool_left = cap;
    }
    void *p = pool;
    pool += n;
    pool_left -= n;
    return p;
}
#define NEW(T) ((T *)cf_alloc(sizeof(T)))

char *cf_fmt(const char *fmt, ...) {
    va_list ap;
    char tmp[1024];
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    char *p = cf_alloc((size_t)n + 1);
    if (n < (int)sizeof tmp) { memcpy(p, tmp, (size_t)n + 1); return p; }
    va_start(ap, fmt);
    vsnprintf(p, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return p;
}

/* ---------- state ---------- */
static CUnit *u;
static CTok *T;
static int P;                   /* the token being looked at */
static jmp_buf fail;
static CSym *cur_fn;
static CDecl *cur_decl;         /* the declaration of the file being read */
static int depth;
static CTag *cur_outer;
static void (*tag_done)(CUnit *, CTag *);

static void err_at(int t, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void err_at(int t, const char *fmt, ...) {
    va_list ap;
    char msg[400];
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    CTok *k = &T[t < u->nt ? t : u->nt - 1];
    snprintf(u->err, sizeof u->err, "%s:%d: %s (at `%.*s`)", u->nfiles ? u->files[k->file] : u->path, k->line, msg, k->n > 40 ? 40 : k->n, k->p);
    u->nerr++;
    longjmp(fail, 1);
}

/* ---------- names ---------- */
#define IDS 65536
static CId *ids[IDS];

enum { KW_NONE, KW_auto, KW_break, KW_case, KW_char, KW_const, KW_continue, KW_default, KW_do, KW_double, KW_else, KW_enum, KW_extern,
       KW_float, KW_for, KW_goto, KW_if, KW_inline, KW_int, KW_long, KW_register, KW_restrict, KW_return, KW_short, KW_signed, KW_sizeof,
       KW_static, KW_struct, KW_switch, KW_typedef, KW_union, KW_unsigned, KW_void, KW_volatile, KW_while, KW_Bool, KW_Complex, KW_Alignas,
       KW_Alignof, KW_Atomic, KW_Generic, KW_Noreturn, KW_Static_assert, KW_Thread, KW_asm, KW_attribute, KW_typeof, KW_extension,
       KW_autotype, KW_label, KW_int128, KW_uint128, KW_f16, KW_f32, KW_f64, KW_f128, KW_f32x, KW_f64x, KW_valist, KW_offsetof, KW_vaarg, KW_choose, KW_compat, KW_real, KW_bf16, KW_convert, KW_bitcast };
static const struct { const char *s; int kw; } kws[] = {
    {"auto", KW_auto}, {"break", KW_break}, {"case", KW_case}, {"char", KW_char}, {"const", KW_const}, {"__const", KW_const}, {"__const__", KW_const},
    {"continue", KW_continue}, {"default", KW_default}, {"do", KW_do}, {"double", KW_double}, {"else", KW_else}, {"enum", KW_enum},
    {"extern", KW_extern}, {"float", KW_float}, {"for", KW_for}, {"goto", KW_goto}, {"if", KW_if}, {"inline", KW_inline}, {"__inline", KW_inline},
    {"__inline__", KW_inline}, {"int", KW_int}, {"long", KW_long}, {"register", KW_register}, {"restrict", KW_restrict}, {"__restrict", KW_restrict},
    {"__restrict__", KW_restrict}, {"return", KW_return}, {"short", KW_short}, {"signed", KW_signed}, {"__signed", KW_signed}, {"__signed__", KW_signed},
    {"sizeof", KW_sizeof}, {"static", KW_static}, {"struct", KW_struct}, {"switch", KW_switch}, {"typedef", KW_typedef}, {"union", KW_union},
    {"unsigned", KW_unsigned}, {"void", KW_void}, {"volatile", KW_volatile}, {"__volatile", KW_volatile}, {"__volatile__", KW_volatile},
    {"while", KW_while}, {"_Bool", KW_Bool}, {"_Complex", KW_Complex}, {"__complex__", KW_Complex}, {"_Alignas", KW_Alignas},
    {"_Alignof", KW_Alignof}, {"__alignof__", KW_Alignof}, {"__alignof", KW_Alignof}, {"_Atomic", KW_Atomic}, {"_Generic", KW_Generic},
    {"_Noreturn", KW_Noreturn}, {"_Static_assert", KW_Static_assert}, {"_Thread_local", KW_Thread}, {"__thread", KW_Thread}, {"asm", KW_asm},
    {"__asm", KW_asm}, {"__asm__", KW_asm}, {"__attribute__", KW_attribute}, {"__attribute", KW_attribute}, {"typeof", KW_typeof},
    {"__typeof", KW_typeof}, {"__typeof__", KW_typeof}, {"__extension__", KW_extension}, {"__auto_type", KW_autotype}, {"__label__", KW_label},
    {"__int128", KW_int128}, {"__int128_t", KW_int128}, {"__uint128_t", KW_uint128}, {"_Float16", KW_f16}, {"__bf16", KW_bf16}, {"__builtin_convertvector", KW_convert}, {"__builtin_bit_cast", KW_bitcast}, {"_Float32", KW_f32}, {"_Float64", KW_f64}, {"_Float128", KW_f128}, {"__float128", KW_f128},
    {"_Float32x", KW_f32x}, {"_Float64x", KW_f64x}, {"__builtin_va_list", KW_valist}, {"__builtin_offsetof", KW_offsetof},
    {"__builtin_va_arg", KW_vaarg}, {"__builtin_choose_expr", KW_choose}, {"__builtin_types_compatible_p", KW_compat},
    {"__real__", KW_real}, {"__imag__", KW_real},
};

static CId *intern(const char *s, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    CId **at = &ids[h & (IDS - 1)];
    for (CId *i = *at; i; i = i->next)
        if (i->hash == h && i->n == n && !memcmp(i->s, s, (size_t)n)) return i;
    CId *i = NEW(CId);
    char *c = cf_alloc((size_t)n + 1);
    memcpy(c, s, (size_t)n);
    i->s = c;
    i->n = n;
    i->hash = h;
    i->next = *at;
    *at = i;
    return i;
}

/* ---------- lexer ---------- */
#define OP2(a, b) ((a) | (b) << 8)
#define OP3(a, b, c) ((a) | (b) << 8 | (c) << 16)

static int file_index(const char *s, int n) {
    for (int i = u->nfiles - 1; i >= 0; i--)
        if (!strncmp(u->files[i], s, (size_t)n) && !u->files[i][n]) return i;
    char *c = cf_alloc((size_t)n + 1);
    memcpy(c, s, (size_t)n);
    PUSH(u->files, u->nfiles, c);
    return u->nfiles - 1;
}

static void lex(void) {
    const char *s = u->src, *end = s + u->n;
    int line = 1, file = file_index(u->path, (int)strlen(u->path)), sys = 0, cap = 0, n = 0, bol = 1;
    int pack = 0, packs[32], npack = 0;
    CTok *t = NULL;
    for (;;) {
        while (s < end && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v')) {
            if (*s == '\n') { line++; bol = 1; }
            s++;
        }
        if (n + 1 >= cap) {
            int ncap = cap ? cap * 2 : 65536;
            t = realloc(t, sizeof *t * (size_t)ncap);
            if (!t) abort();
            cap = ncap;
        }
        if (s >= end) break;
        if (*s == '#' && bol) {
            const char *e = memchr(s, '\n', (size_t)(end - s));
            if (!e) e = end;
            const char *q = s + 1;
            while (q < e && *q == ' ') q++;
            if (!strncmp(q, "line ", 5)) q += 5;
            if (isdigit((unsigned char)*q)) {
                line = (int)strtol(q, (char **)&q, 10);
                const char *a = memchr(q, '"', (size_t)(e - q));
                if (a) {
                    const char *b = a + 1;
                    while (b < e && *b != '"') b++;
                    file = file_index(a + 1, (int)(b - a - 1));
                    sys = 0;
                    for (const char *f = b + 1; f < e; f++) if (*f == '3') sys = 1;
                }
                s = e < end ? e + 1 : e;        /* the marker names the line after it */
                continue;
            }
            if (!strncmp(q, "pragma", 6)) {
                q += 6;
                while (q < e && *q == ' ') q++;
                if (!strncmp(q, CF_NEON, sizeof CF_NEON - 1)) u->neon = 1;
                else if (!strncmp(q, CF_CHAR, sizeof CF_CHAR - 1)) u->unsigned_char = q[sizeof CF_CHAR - 1] == '1';
                else if (!strncmp(q, "weak ", 5)) {
                    q += 5;
                    while (q < e && *q == ' ') q++;
                    const char *w = q;
                    while (q < e && (isalnum((unsigned char)*q) || *q == '_')) q++;
                    intern(w, (int)(q - w))->weak = 1;
                } else if (!strncmp(q, "pack", 4)) {
                    int num = -1, push = 0, pop = 0;
                    for (const char *f = q + 4; f < e; f++) {
                        if (isdigit((unsigned char)*f)) { num = atoi(f); while (f < e && isdigit((unsigned char)*f)) f++; f--; }
                        else if (!strncmp(f, "push", 4)) push = 1;
                        else if (!strncmp(f, "pop", 3)) pop = 1;
                    }
                    if (push && npack < 32) packs[npack++] = pack;
                    if (pop) pack = npack ? packs[--npack] : 0;
                    else if (num >= 0) pack = num;
                    else if (!push) pack = 0;
                }
            }
            s = e;
            continue;
        }
        bol = 0;
        CTok *k = &t[n++];
        memset(k, 0, sizeof *k);
        k->p = s;
        k->line = line;
        k->file = (uint16_t)file;
        k->sys = (uint8_t)sys;
        k->pack = (uint8_t)pack;
        unsigned char c = (unsigned char)*s;
        if ((isalpha(c) || c == '_' || c == '$' || c >= 128) &&
            !((c == 'L' || c == 'u' || c == 'U') && (s[1] == '"' || s[1] == '\'' || (c == 'u' && s[1] == '8' && s[2] == '"')))) {
            while (s < end && (isalnum((unsigned char)*s) || *s == '_' || *s == '$' || (unsigned char)*s >= 128)) s++;
            k->kind = CT_ID;
            k->id = intern(k->p, (int)(s - k->p));
        } else if (isdigit(c) || (c == '.' && isdigit((unsigned char)s[1]))) {
            while (s < end && (isalnum((unsigned char)*s) || *s == '.' || *s == '_' || ((*s == '+' || *s == '-') && strchr("eEpP", s[-1])))) s++;
            /* 0x1e+2 is three tokens for nobody: a pp-number, as the standard has it */
            k->kind = CT_NUM;
        } else if (c == '"' || c == '\'' || c == 'L' || c == 'u' || c == 'U') {
            while (*s != '"' && *s != '\'') s++;
            char q = *s++;
            while (s < end && *s != q) { if (*s == '\\') s++; s++; }
            s++;
            k->kind = q == '"' ? CT_STR : CT_CHR;
        } else {
            k->kind = CT_P;
            int len = 1;
            char d = s[1], e = s + 2 < end ? s[2] : 0;
            if ((c == '<' && d == '<' && e == '=') || (c == '>' && d == '>' && e == '=') || (c == '.' && d == '.' && e == '.')) len = 3;
            else if ((d == '=' && strchr("+-*/%&|^!<>=", c)) || (c == d && strchr("+-&|<>", c)) || (c == '-' && d == '>') || (c == '#' && d == '#')) len = 2;
            k->op = len == 3 ? OP3(c, d, e) : len == 2 ? OP2(c, d) : c;
            s += len;
        }
        k->n = (int)(s - k->p);
    }
    CTok *k = &t[n++];
    memset(k, 0, sizeof *k);
    k->p = end;
    k->line = line;
    k->file = (uint16_t)file;
    u->t = T = t;
    u->nt = n;
}

/* ---------- looking at tokens ---------- */
static int is(int op) { return T[P].kind == CT_P && T[P].op == op; }
static int is_at(int t, int op) { return T[t].kind == CT_P && T[t].op == op; }
static int kw(int k) { return T[P].kind == CT_ID && T[P].id->kw == k; }
static int accept(int op) { if (is(op)) { P++; return 1; } return 0; }
static void expect(int op) {
    if (is(op)) { P++; return; }
    err_at(P, "expected `%c%c`", op & 255, op >> 8 & 255 ? op >> 8 & 255 : ' ');
}
/* from an opening bracket to behind its closing one */
static int skip_group(int t) {
    int d = 0;
    for (; T[t].kind != CT_EOF; t++) {
        if (T[t].kind != CT_P) continue;
        if (T[t].op == '(' || T[t].op == '[' || T[t].op == '{') d++;
        else if (T[t].op == ')' || T[t].op == ']' || T[t].op == '}') { if (--d == 0) return t + 1; }
    }
    err_at(t, "a bracket is never closed");
}

/* ---------- scopes ---------- */
typedef struct { CId *id; CSym *sym; CTag *tag; int is_tag; } Undo;
static Undo *undo;
static int nundo, undo_cap;
static int marks[4096];
static void scope_in(void) {
    if (++depth >= 4096) err_at(P, "blocks nested too deeply");
    marks[depth] = nundo;
}
static void scope_out(void) {
    while (nundo > marks[depth]) {
        Undo *x = &undo[--nundo];
        if (x->is_tag) x->id->tag = x->tag;
        else x->id->sym = x->sym;
    }
    depth--;
}
static void undo_push(CId *id, int is_tag) {
    if (nundo == undo_cap) { undo_cap = undo_cap ? undo_cap * 2 : 1024; undo = realloc(undo, sizeof *undo * (size_t)undo_cap); if (!undo) abort(); }
    undo[nundo++] = (Undo){ id, id->sym, id->tag, is_tag };
}

/* ---------- types ---------- */
static CTy ty_basic[K_VALIST + 1];
static CTy *B(int k) { return &ty_basic[k]; }
static CTy *mk(int kind, CTy *base) { CTy *t = NEW(CTy); t->kind = (uint8_t)kind; t->base = base; return t; }
static CTy *ptr_to(CTy *t) { return mk(K_PTR, t); }
static CTy *with_qual(CTy *t, int q) {
    if ((t->qual & q) == q) return t;
    if (t->kind == K_ARRAY) {       /* a const array is an array of const */
        CTy *e = with_qual(t->base, q), *a = NEW(CTy);
        *a = *t;
        a->base = e;
        return a;
    }
    CTy *n = NEW(CTy);
    *n = *t;
    n->qual |= (uint8_t)q;
    return n;
}
static CTy *no_qual(CTy *t) {
    if (!t->qual) return t;
    CTy *n = NEW(CTy);
    *n = *t;
    n->qual = 0;
    return n;
}
static int is_int(const CTy *t) { return t->kind >= K_BOOL && t->kind <= K_ENUM; }
static int is_flt(const CTy *t) { return t->kind >= K_FLOAT && t->kind <= K_F128; }
static int is_rec(const CTy *t) { return t->kind == K_STRUCT || t->kind == K_UNION; }
static int is_ptr(const CTy *t) { return t->kind == K_PTR || t->kind == K_ARRAY || t->kind == K_FUNC; }
/* const all through: what an array of arrays of const structs is */
static int ty_const(const CTy *t) { while (t->kind == K_ARRAY) t = t->base; return (t->qual & Q_CONST) != 0; }

static const char *kind_words[] = { "?", "void", "bool", "char", "signed char", "unsigned char", "short", "unsigned short", "int", "unsigned", "long",
    "unsigned long", "long long", "unsigned long long", "__int128", "unsigned __int128", "enum", "float", "double", "long double", "_Float16", "__bf16", "_Float128",
    "__mfp8", "_Complex", "*", "[]", "()", "struct", "union", "vector", "va_list" };
const char *cf_type(const CTy *t) {
    const char *q = t->qual & Q_CONST ? "const " : "";
    if (is_rec(t) || t->kind == K_ENUM) {
        CTag *g = t->tag;
        if (!g) return "?";
        if (g->name) return cf_fmt("%s%s %s", q, kind_words[t->kind], g->name->s);
        return g->tydef ? cf_fmt("%s%s", q, g->tydef->id->s) : cf_fmt("%s%s", q, kind_words[t->kind]);
    }
    if (t->kind == K_PTR) return cf_fmt("%s*%s", cf_type(t->base), t->qual & Q_CONST ? "const" : "");
    if (t->kind == K_ARRAY || t->kind == K_VECTOR) return cf_fmt("%s[%lld]", cf_type(t->base), (long long)t->len);
    if (t->kind == K_FUNC) {
        char *s = cf_fmt("%s(", cf_type(t->base));
        for (int i = 0; i < t->nparams; i++) s = cf_fmt("%s%s%s", s, i ? "," : "", cf_type(t->params[i]));
        return cf_fmt("%s%s)", s, t->vararg ? ",..." : "");
    }
    return cf_fmt("%s%s", q, kind_words[t->kind]);
}

int cf_alignof(CTy *t);
static int nat_align(CTy *t) {
    switch (t->kind) {
    case K_VOID: case K_FUNC: case K_BOOL: case K_CHAR: case K_SCHAR: case K_UCHAR: case K_MFP8: return 1;
    case K_SHORT: case K_USHORT: case K_F16: case K_BF16: return 2;
    case K_INT: case K_UINT: case K_FLOAT: return 4;
    case K_LONG: case K_ULONG: case K_LLONG: case K_ULLONG: case K_DOUBLE: case K_PTR: return 8;
    case K_INT128: case K_UINT128: case K_F128: return 16;
    case K_LDOUBLE: return (int)__alignof__(long double);
    case K_VALIST: return 8;
    case K_ENUM: return t->tag && t->tag->ety ? cf_alignof(t->tag->ety) : 4;
    case K_ARRAY: case K_COMPLEX: return cf_alignof(t->base);
    case K_VECTOR: { int64_t s = cf_sizeof(t); return s > 0 && s < 1024 ? (int)s : 1; }
    case K_STRUCT: case K_UNION: cf_layout(t->tag); return t->tag->align ? t->tag->align : 1;
    }
    return 1;
}
int cf_alignof(CTy *t) { return t->align ? t->align : nat_align(t); }

/* -1: not known */
int64_t cf_sizeof(CTy *t) {
    int64_t n;
    switch (t->kind) {
    case K_VOID: case K_FUNC: return 1;
    case K_BOOL: case K_CHAR: case K_SCHAR: case K_UCHAR: case K_MFP8: return 1;
    case K_SHORT: case K_USHORT: case K_F16: case K_BF16: return 2;
    case K_INT: case K_UINT: case K_FLOAT: return 4;
    case K_LONG: case K_ULONG: case K_LLONG: case K_ULLONG: case K_DOUBLE: case K_PTR: return 8;
    case K_INT128: case K_UINT128: case K_F128: return 16;
    case K_LDOUBLE: return (int)sizeof(long double);
    case K_VALIST: return (int)sizeof(va_list);
    case K_ENUM: return t->tag && t->tag->ety ? cf_sizeof(t->tag->ety) : 4;
    case K_COMPLEX: return 2 * cf_sizeof(t->base);
    case K_ARRAY: case K_VECTOR:
        if (t->len < 0) return -1;
        n = cf_sizeof(t->base);
        return n < 0 ? -1 : n * t->len;
    case K_STRUCT: case K_UNION:
        if (!t->tag->complete) return -1;
        cf_layout(t->tag);
        return t->tag->size;
    }
    return -1;
}

static int64_t up(int64_t v, int64_t a) { return a > 1 ? (v + a - 1) / a * a : v; }

/* where the C compiler puts the members (the System V rules, which gcc and clang share) */
void cf_layout(CTag *g) {
    if (g->laid || !g->complete || g->kind == K_ENUM) return;
    g->laid = 1;
    int64_t pos = 0, max = 0;       /* bits */
    int align = 1;
    for (int i = 0; i < g->nf; i++) {
        CField *f = &g->f[i];
        int packed = g->packed || f->packed;
        int al = packed ? 1 : cf_alignof(f->ty);
        if (f->align > al) al = f->align;
        if (g->pack && al > g->pack) al = g->pack;
        int64_t size = cf_sizeof(f->ty);
        if (size < 0) size = 0;         /* a flexible array */
        if (g->kind == K_UNION) pos = 0;
        if (f->width >= 0) {
            int nat = cf_alignof(f->ty);
            if (g->pack && nat > g->pack) nat = g->pack;
            if (f->width == 0) pos = up(pos, 8 * (int64_t)nat);
            else {
                if (f->align) pos = up(pos, 8 * (int64_t)f->align);
                if (!packed && pos % (8 * nat) + f->width > 8 * size) pos = up(pos, 8 * (int64_t)nat);
            }
            f->bit = pos;
            f->off = pos / 8;
            pos += f->width;
#if defined(__aarch64__) && !defined(__APPLE__)
            if (!packed && nat > align) align = nat;
#else
            if (f->name && !packed && nat > align) align = nat;
#endif
            if (f->align > align) align = f->align;
        } else {
            pos = up(pos, 8 * (int64_t)al);
            f->bit = pos;
            f->off = pos / 8;
            pos += 8 * size;
            if (al > align) align = al;
        }
        if (pos > max) max = pos;
    }
    if (g->align_attr > align) align = g->align_attr;
    g->align = align;
    g->size = up(up(max, 8) / 8, align);
}

static CTy *decay(CTy *t) {
    if (t->kind == K_ARRAY) return ptr_to(t->base);
    if (t->kind == K_FUNC) return ptr_to(t);
    return t;
}
static CTy *promote(CTy *t) {
    if (t->kind == K_ENUM) return t->tag && t->tag->ety ? promote(t->tag->ety) : B(K_UINT);
    if (t->kind >= K_BOOL && t->kind <= K_USHORT) return B(K_INT);
    if (t->kind == K_ARRAY || t->kind == K_FUNC) return decay(t);
    return t->qual ? no_qual(t) : t;
}
static CTy *arith(CTy *a, CTy *b) {
    a = promote(a);
    b = promote(b);
    if (a->kind == K_UNK || b->kind == K_UNK) return B(K_UNK);
    if (a->kind == K_VECTOR) return a;
    if (b->kind == K_VECTOR) return b;
    if (a->kind == K_COMPLEX) return a;
    if (b->kind == K_COMPLEX) return b;
    if (is_flt(a) || is_flt(b)) {
        static const uint8_t rank[] = { [K_BF16] = 1, [K_F16] = 1, [K_FLOAT] = 2, [K_DOUBLE] = 3, [K_LDOUBLE] = 4, [K_F128] = 5 };
        int ra = is_flt(a) ? rank[a->kind] : 0, rb = is_flt(b) ? rank[b->kind] : 0;
        return ra >= rb ? a : b;
    }
    if (!is_int(a)) return a;
    if (!is_int(b)) return b;
    if (a->kind == b->kind) return a;
    /* kinds go up in rank, each unsigned right after its signed one */
    CTy *hi = a->kind > b->kind ? a : b, *lo = hi == a ? b : a;
    int hu = (hi->kind - K_INT) & 1, lu = (lo->kind - K_INT) & 1;
    if (hu || !lu) return hi;
    return cf_sizeof(hi) > cf_sizeof(lo) ? hi : B(hi->kind + 1);
}
static int is_unsigned(CTy *t) {
    if (t->kind == K_ENUM) return t->tag && t->tag->ety ? is_unsigned(t->tag->ety) : 1;
    if (t->kind == K_CHAR) return u->unsigned_char;
    return t->kind == K_BOOL || t->kind == K_UCHAR || t->kind == K_USHORT || t->kind == K_UINT || t->kind == K_ULONG || t->kind == K_ULLONG || t->kind == K_UINT128 || t->kind == K_PTR;
}
static int64_t fit(int64_t v, CTy *t) {
    if (t->kind == K_BOOL) return v != 0;
    int64_t n = cf_sizeof(t);
    if (n >= 8 || n <= 0) return v;
    int sh = 64 - 8 * (int)n;
    return is_unsigned(t) ? (int64_t)((uint64_t)v << sh >> sh) : (int64_t)((uint64_t)v << sh) >> sh;
}

/* the same type, as far as a cast between pointers to it goes */
static int ty_same(const CTy *a, const CTy *b) {
    if (a == b) return 1;
    if (a->kind != b->kind) return 0;
    if (is_rec(a) || a->kind == K_ENUM) return a->tag == b->tag;
    if (a->kind == K_PTR || a->kind == K_COMPLEX) return ty_same(a->base, b->base);
    if (a->kind == K_ARRAY || a->kind == K_VECTOR) return (a->len == b->len || a->len < 0 || b->len < 0) && ty_same(a->base, b->base);
    if (a->kind == K_FUNC) {
        if (!ty_same(a->base, b->base)) return 0;
        if (a->oldstyle || b->oldstyle) return 1;
        if (a->nparams != b->nparams || a->vararg != b->vararg) return 0;
        for (int i = 0; i < a->nparams; i++) if (!ty_same(a->params[i], b->params[i])) return 0;
    }
    return 1;
}

/* ---------- names in scope ---------- */
static void ref_sym(CSym *s) {
    if (!cur_decl || (s->depth && s->kind != S_TYPEDEF && s->kind != S_ENUMC && s->st != ST_STATIC) || (cur_decl->nrefs && cur_decl->refs[cur_decl->nrefs - 1] == s)) return;
    PUSH(cur_decl->refs, cur_decl->nrefs, s);
}
static void ref_tag(CTag *g) {
    if (!cur_decl || (cur_decl->ntrefs && cur_decl->trefs[cur_decl->ntrefs - 1] == g)) return;
    PUSH(cur_decl->trefs, cur_decl->ntrefs, g);
}

static CSym *declare(CId *id, int kind, int st, CTy *ty, int tok) {
    CSym *s = NEW(CSym);
    s->id = id;
    s->kind = kind;
    s->st = st;
    s->ty = ty;
    s->depth = depth;
    s->fn = cur_fn;
    s->tok = tok;
    s->sys = T[tok].sys;
    s->weak = id->weak;
    s->decl = cur_decl;
    if (depth) undo_push(id, 0);
    else PUSH(u->syms, u->nsyms, s);
    id->sym = s;
    return s;
}

/* ---------- attributes ---------- */
typedef struct { int packed, align, vec, lanes, weak, ctor, noreturn, constructor; CId *alias; int seen; CId *mode;     int room;               /* `cb_room(n)`: one more than n */
} Attr;
static CEx *cond_expr(void);
static CEx *expr(void);
static CEx *assign_expr(void);
static CTy *type_name(void);
static int64_t const_int(CEx *e, const char *what);
static void walk(CEx *e, int how, CTy *dest);
static int nlabels;         /* labels' addresses named so far */
static CSym *init_of;       /* the variable whose initialiser is read */
static void flow(CEx *e, CSym *to, int tok);

static int is_id(const char *s) {
    if (T[P].kind != CT_ID) return 0;
    const char *a = T[P].id->s;
    size_t n = strlen(s), m = (size_t)T[P].id->n;
    if (m == n) return !memcmp(a, s, n);
    return m == n + 4 && !strncmp(a, "__", 2) && !strncmp(a + 2, s, n) && !strcmp(a + 2 + n, "__");
}

static void attributes(Attr *at) {
    while (kw(KW_attribute)) {
        P++;
        expect('(');
        expect('(');
        at->seen = 1;
        while (!is(')')) {
            if (accept(',')) continue;
            if (T[P].kind != CT_ID) err_at(P, "expected an attribute");
            int name = P;
            if (is_id("packed")) at->packed = 1;
            else if (is_id("weak")) at->weak = 1;
            else if (is_id("noreturn")) at->noreturn = 1;
            else if (is_id("constructor")) at->ctor = P;
            else if (is_id("destructor")) PUSH(u->dtors, u->ndtors, P);
            else if (is_id("aligned") && is_at(P + 1, '(')) {
                P += 2;
                int64_t v = const_int(cond_expr(), "an alignment");
                if (v > at->align) at->align = (int)v;
                expect(')');
                continue;
            } else if (is_id("aligned")) at->align = 16;
            else if (is_id("cb_room") && is_at(P + 1, '(')) {
                P += 2;
                int64_t v = const_int(cond_expr(), "how many bytes");
                if (v < 0 || v > 16384) err_at(P, "cb_room is from 0 to 16384 bytes");
                at->room = (int)v + 1;
                expect(')');
                continue;
            }
            else if ((is_id("vector_size") || is_id("neon_vector_type") || is_id("neon_polyvector_type")) && is_at(P + 1, '(')) {
                at->lanes = !is_id("vector_size");    /* clang's NEON attributes count elements, not bytes */
                P += 2;
                at->vec = (int)const_int(cond_expr(), "a vector's size");
                expect(')');
                continue;
            } else if (is_id("alias") && is_at(P + 1, '(')) {
                CTok *k = &T[P + 2];
                at->alias = intern(k->p + 1, k->n - 2);
            } else if (is_id("mode") && is_at(P + 1, '(')) at->mode = T[P + 2].id;
            P = name + 1;
            if (is('(')) P = skip_group(P);
        }
        expect(')');
        expect(')');
    }
}
/* asm("name") after a declarator */
static int asm_label(void) {
    if (!kw(KW_asm)) return 0;
    P = skip_group(P + 1);
    return 1;
}
static CTy *apply_attr(CTy *t, const Attr *at) {
    if (at->mode) {
        const char *m = at->mode->s;
        int uns = is_unsigned(t);
        if (strstr(m, "QI")) t = B(uns ? K_UCHAR : K_SCHAR);
        else if (strstr(m, "HI")) t = B(uns ? K_USHORT : K_SHORT);
        else if (strstr(m, "SI")) t = B(uns ? K_UINT : K_INT);
        else if (strstr(m, "DI") || strstr(m, "word") || strstr(m, "pointer")) t = B(uns ? K_ULONG : K_LONG);
        else if (strstr(m, "TI")) t = B(uns ? K_UINT128 : K_INT128);
    }
    if (at->vec) {
        CTy *v = mk(K_VECTOR, no_qual(t));
        int64_t e = cf_sizeof(t);
        v->len = at->lanes ? at->vec : e > 0 ? at->vec / e : -1;
        t = v;
    }
    if (at->align) {
        CTy *n = NEW(CTy);
        *n = *t;
        n->align = at->align;
        t = n;
    }
    return t;
}

/* ---------- declarations: specifiers ---------- */
typedef struct { CTy *ty; int st, thread, inl, st_tok, align, noreturn; Attr at; CTag *tag; int autotype; } Spec;

static int starts_type(int t) {
    CTok *k = &T[t];
    if (k->kind != CT_ID) return 0;
    switch (k->id->kw) {
    case KW_NONE: return k->id->sym && k->id->sym->kind == S_TYPEDEF;
    case KW_char: case KW_const: case KW_double: case KW_enum: case KW_float: case KW_int: case KW_long: case KW_restrict: case KW_short:
    case KW_signed: case KW_struct: case KW_union: case KW_unsigned: case KW_void: case KW_volatile: case KW_Bool: case KW_Complex: case KW_Alignas:
    case KW_Atomic: case KW_typeof: case KW_autotype: case KW_int128: case KW_uint128: case KW_f16: case KW_bf16: case KW_f32: case KW_f64: case KW_f128: case KW_f32x: case KW_f64x: case KW_valist:
        return 1;
    case KW_extension: return starts_type(t + 1);
    case KW_attribute: return starts_type(skip_group(t + 1));
    }
    return 0;
}
static int starts_decl(int t) {
    CTok *k = &T[t];
    if (k->kind != CT_ID) return 0;
    switch (k->id->kw) {
    case KW_NONE: return k->id->sym && k->id->sym->kind == S_TYPEDEF && !is_at(t + 1, ':');
    case KW_auto: case KW_extern: case KW_inline: case KW_register: case KW_static: case KW_typedef: case KW_Noreturn: case KW_Thread: case KW_Static_assert: return 1;
    case KW_extension: return starts_decl(t + 1);
    }
    return starts_type(t);
}

static CSym *cur_member;    /* unused outside; keeps declarators simple */
static CTy *declarator(CTy *base, CId **name, int *name_tok, CSym ***params, int *nparams);

static CTag *new_tag(int kind, CId *name, int tok) {
    CTag *g = NEW(CTag);
    g->kind = kind;
    g->name = name;
    g->depth = depth;
    g->fn = cur_fn;
    g->t0 = tok;
    g->open = g->close = -1;
    g->sys = T[tok].sys;
    g->file = g->named_in = T[tok].file;
    g->line = T[tok].line;
    g->index = -1;
    g->named = cur_decl;
    if (name) { undo_push(name, 1); if (!depth) nundo--; name->tag = g; }
    return g;
}

static void members(CTag *g) {
    CTag *was = cur_outer;
    cur_outer = g;
    while (!is('}')) {
        if (accept(';')) continue;
        while (kw(KW_extension)) P++;
        if (kw(KW_Static_assert)) { P = skip_group(P + 1); expect(';'); continue; }
        int s0 = P;
        extern Spec cf_specs(int member);
        Spec sp = cf_specs(1);
        int s1 = P, first = 1;
        if (is(';')) {          /* an unnamed struct or union: its members are ours */
            if (is_rec(sp.ty)) {
                CField f = { .ty = apply_attr(sp.ty, &sp.at), .width = -1, .s0 = s0, .s1 = s1, .d0 = P, .d1 = P, .first = 1, .align = sp.align };
                PUSH(g->f, g->nf, f);
            }
            P++;
            continue;
        }
        for (;;) {
            CField f = { .width = -1, .s0 = s0, .s1 = s1, .first = first, .d0 = P };
            int nt = -1;
            f.ty = sp.ty;
            if (!is(':')) f.ty = declarator(sp.ty, &f.name, &nt, NULL, NULL);
            if (accept(':')) {
                CEx *w = cond_expr();
                f.width = (int)const_int(w, "a bit-field's width");
            }
            Attr at = sp.at;
            at.align = 0;
            attributes(&at);
            if (at.vec) f.ty = apply_attr(f.ty, &at);
            f.packed = at.packed;
            f.align = at.align > sp.align ? at.align : sp.align;
            f.d1 = P;
            if (f.ty->kind == K_ARRAY && f.ty->len == -1) g->flexible = 1;
            PUSH(g->f, g->nf, f);
            first = 0;
            if (!accept(',')) break;
        }
        expect(';');
    }
    cur_outer = was;
}

static CTy *tag_type(CTag *g) {
    CTy *t = mk(g->kind, NULL);
    t->tag = g;
    return t;
}

static CTy *struct_spec(CTag **out) {
    int kind = kw(KW_struct) ? K_STRUCT : K_UNION, t0 = P++;
    Attr at = { 0 };
    attributes(&at);
    CId *name = NULL;
    if (T[P].kind == CT_ID && !T[P].id->kw) name = T[P++].id;
    CTag *g = NULL;
    if (is('{')) {
        if (name && name->tag && name->tag->depth == depth && !name->tag->complete && name->tag->kind == kind) g = name->tag;
        else g = new_tag(kind, name, t0);
        g->t0 = t0;
        g->sys = T[t0].sys;
        g->file = T[t0].file;
        g->line = T[t0].line;
        g->fn = cur_fn;
        g->outer = cur_outer;
        g->pack = T[P].pack;
        g->open = P++;
        members(g);
        g->close = P;
        expect('}');
        attributes(&at);
        g->packed = at.packed;
        g->align_attr = at.align;
        g->room = at.room;
        g->complete = 1;
        g->index = u->ntags;
        g->decl = cur_decl;
        PUSH(u->tags, u->ntags, g);
        if (cur_decl) PUSH(cur_decl->tags, cur_decl->ntags, g);
        if (out) *out = g;
        if (tag_done && name) tag_done(u, g);
    } else {
        if (!name) err_at(P, "expected a name or `{`");
        g = name->tag;
        /* `struct x;` alone declares a new one in this scope */
        if (!g || g->kind == K_ENUM || (is(';') && g->depth != depth)) g = new_tag(kind, name, t0);
        ref_tag(g);
        attributes(&at);
    }
    return tag_type(g);
}

static CTy *enum_spec(CTag **out) {
    int t0 = P++;
    Attr at = { 0 };
    attributes(&at);
    CId *name = NULL;
    if (T[P].kind == CT_ID && !T[P].id->kw) name = T[P++].id;
    if (!is('{')) {
        if (!name) err_at(P, "expected a name or `{`");
        CTag *g = name->tag;
        if (!g) g = new_tag(K_ENUM, name, t0);
        ref_tag(g);
        return tag_type(g);
    }
    CTag *g = name && name->tag && name->tag->depth == depth && !name->tag->complete ? name->tag : new_tag(K_ENUM, name, t0);
    g->t0 = t0;
    g->outer = cur_outer;
    g->open = P++;
    int64_t v = 0, lo = 0, hi = 0;
    while (!is('}')) {
        if (T[P].kind != CT_ID) err_at(P, "expected an enum member");
        int at_tok = P;
        CId *id = T[P++].id;
        Attr a2 = { 0 };
        attributes(&a2);
        if (accept('=')) v = const_int(cond_expr(), "an enum member's value");
        CSym *s = declare(id, S_ENUMC, ST_NONE, B(v > INT_MAX || v < INT_MIN ? K_LONG : K_INT), at_tok);
        s->val = v;
        PUSH(g->members, g->nmembers, s);
        if (cur_decl) PUSH(cur_decl->syms, cur_decl->nsyms, s);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        v++;
        if (!accept(',')) break;
    }
    g->close = P;
    expect('}');
    attributes(&at);
    g->complete = 1;
    g->ety = at.packed ? (lo < 0 ? (lo >= -128 && hi < 128 ? B(K_SCHAR) : lo >= -32768 && hi < 32768 ? B(K_SHORT) : B(K_INT))
                                 : (hi < 256 ? B(K_UCHAR) : hi < 65536 ? B(K_USHORT) : B(K_UINT)))
             : lo < 0 ? (lo < INT_MIN || hi > INT_MAX ? B(K_LONG) : B(K_INT)) : hi > UINT_MAX ? B(K_ULONG) : B(K_UINT);
    g->index = u->ntags;
    g->decl = cur_decl;
    PUSH(u->tags, u->ntags, g);
    if (cur_decl) PUSH(cur_decl->tags, cur_decl->ntags, g);
    if (out) *out = g;
    return tag_type(g);
}

Spec cf_specs(int member);
Spec cf_specs(int member) {
    Spec sp = { .st_tok = -1 };
    int q = 0, sign = 0, nlong = 0, base = -1, complex = 0, i128 = 0;
    CTy *ty = NULL;
    for (;;) {
        CTok *k = &T[P];
        if (k->kind != CT_ID) break;
        int w = k->id->kw;
        if (w == KW_NONE) {
            CSym *s = k->id->sym;
            if (ty || base >= 0 || sign || nlong || i128 || complex || !s || s->kind != S_TYPEDEF) break;
            ref_sym(s);
            ty = s->ty;
            P++;
            continue;
        }
        switch (w) {
        case KW_extension: P++; continue;
        case KW_typedef: sp.st = ST_TYPEDEF; sp.st_tok = P++; continue;
        case KW_extern: sp.st = ST_EXTERN; sp.st_tok = P++; continue;
        case KW_static: sp.st = ST_STATIC; sp.st_tok = P++; continue;
        case KW_auto: sp.st = ST_AUTO; P++; continue;
        case KW_register: sp.st = ST_REGISTER; P++; continue;
        case KW_Thread: sp.thread = 1; P++; continue;
        case KW_inline: sp.inl = 1; P++; continue;
        case KW_Noreturn: sp.noreturn = 1; P++; continue;
        case KW_const: q |= Q_CONST; P++; continue;
        case KW_volatile: q |= Q_VOLATILE; P++; continue;
        case KW_restrict: P++; continue;
        case KW_attribute: attributes(&sp.at); continue;
        case KW_Alignas: {
            P++;
            expect('(');
            int64_t v = starts_type(P) ? cf_alignof(type_name()) : const_int(cond_expr(), "an alignment");
            expect(')');
            if (v > sp.align) sp.align = (int)v;
            continue;
        }
        case KW_Atomic:
            P++;
            if (is('(')) { P++; ty = type_name(); expect(')'); }
            q |= Q_ATOMIC;
            continue;
        case KW_void: base = K_VOID; P++; continue;
        case KW_Bool: base = K_BOOL; P++; continue;
        case KW_char: base = K_CHAR; P++; continue;
        case KW_short: base = K_SHORT; P++; continue;
        case KW_int: if (base < 0) base = K_INT; P++; continue;
        case KW_long: nlong++; P++; continue;
        case KW_signed: sign = 1; P++; continue;
        case KW_unsigned: sign = 2; P++; continue;
        case KW_float: case KW_f32: base = K_FLOAT; P++; continue;
        case KW_double: case KW_f64: case KW_f32x: base = K_DOUBLE; P++; continue;
        case KW_f64x: base = K_LDOUBLE; P++; continue;
        case KW_f16: base = K_F16; P++; continue;
        case KW_bf16: base = K_BF16; P++; continue;
        case KW_f128: base = K_F128; P++; continue;
        case KW_Complex: complex = 1; P++; continue;
        case KW_int128: i128 = 1; P++; continue;
        case KW_uint128: i128 = 1; sign = 2; P++; continue;
        case KW_valist: ty = B(K_VALIST); P++; continue;
        case KW_autotype: sp.autotype = 1; ty = B(K_UNK); P++; continue;
        case KW_struct: case KW_union: ty = struct_spec(&sp.tag); continue;
        case KW_enum: ty = enum_spec(&sp.tag); continue;
        case KW_typeof:
            P++;
            expect('(');
            if (starts_type(P)) ty = type_name();
            else { CEx *e = expr(); walk(e, 0, NULL); ty = e->ty; }
            expect(')');
            continue;
        }
        break;
    }
    (void)member;
    if (!ty) {
        if (i128) ty = B(sign == 2 ? K_UINT128 : K_INT128);
        else if (base == K_CHAR) ty = B(sign == 2 ? K_UCHAR : sign == 1 ? K_SCHAR : K_CHAR);
        else if (base == K_SHORT) ty = B(sign == 2 ? K_USHORT : K_SHORT);
        else if (base == K_DOUBLE) ty = B(nlong ? K_LDOUBLE : K_DOUBLE);
        else if (nlong > 1) ty = B(sign == 2 ? K_ULLONG : K_LLONG);
        else if (nlong) ty = B(sign == 2 ? K_ULONG : K_LONG);
        else if (base == K_INT || (base < 0 && sign)) ty = B(sign == 2 ? K_UINT : K_INT);
        else if (base >= 0) ty = B(base);
        else if (complex) ty = B(K_DOUBLE);
        else err_at(P, "expected a type");
        if (complex) ty = mk(K_COMPLEX, ty);
    }
    if (q) ty = with_qual(ty, q);
    if (!sp.tag && (sp.at.vec || sp.at.mode || sp.at.align)) {
        /* on a declaration they belong to the declared thing, which is the same for our purposes */
        ty = apply_attr(ty, &sp.at);
    }
    sp.ty = ty;
    return sp;
}

/* ---------- declarations: declarators ---------- */
static CTy *param_list(CTy *ret, CSym ***params, int *nparams) {
    CTy *f = mk(K_FUNC, ret);
    if (accept(')')) { f->oldstyle = 1; return f; }
    scope_in();
    if (kw(KW_void) && is_at(P + 1, ')')) { P += 2; scope_out(); return f; }
    if (params) *nparams = 0;
    for (;;) {
        if (accept(OP3('.', '.', '.'))) { f->vararg = 1; break; }
        Spec sp = cf_specs(0);
        CId *name = NULL;
        int nt = P;
        CTy *t = declarator(sp.ty, &name, &nt, NULL, NULL);
        Attr at = { 0 };
        attributes(&at);
        if (t->kind == K_ARRAY) t = ptr_to(t->base);
        else if (t->kind == K_FUNC) t = ptr_to(t);
        PUSH(f->params, f->nparams, t);
        CSym *s = NULL;
        if (name) {
            s = declare(name, S_VAR, ST_AUTO, t, nt);
            s->is_param = f->nparams;
        }
        if (params) PUSH(*params, *nparams, s);
        if (!accept(',')) break;
    }
    expect(')');
    scope_out();
    return f;
}

static int64_t array_len(void) {        /* behind `[`; leaves behind `]` */
    while (kw(KW_static) || kw(KW_const) || kw(KW_restrict) || kw(KW_volatile)) P++;
    if (accept(']')) return -1;
    if (is('*') && is_at(P + 1, ']')) { P += 2; return -2; }
    CEx *e = assign_expr();
    walk(e, U_READ, NULL);
    expect(']');
    return e->isconst && is_int(e->ty) ? e->iv : -2;
}

static CTy *suffixes(CTy *t, CSym ***params, int *nparams) {
    if (is('(')) {
        P++;
        CTy *f = param_list(t, params, nparams);
        /* a function returning a pointer to a function: the rest applies to the result, which cannot be */
        return f;
    }
    if (is('[')) {
        P++;
        int64_t n = array_len();
        CTy *a = mk(K_ARRAY, suffixes(t, NULL, NULL));
        a->len = n;
        return a;
    }
    return t;
}

static CTy *declarator(CTy *t, CId **name, int *name_tok, CSym ***params, int *nparams) {
    Attr at = { 0 };
    attributes(&at);
    while (is('*')) {
        P++;
        t = ptr_to(t);
        int q = 0;
        for (;;) {
            if (kw(KW_const)) q |= Q_CONST;
            else if (kw(KW_volatile)) q |= Q_VOLATILE;
            else if (kw(KW_Atomic) && !is_at(P + 1, '(')) q |= Q_ATOMIC;
            else if (kw(KW_restrict)) { }
            else if (kw(KW_attribute)) { attributes(&at); continue; }
            else break;
            P++;
        }
        if (q) t = with_qual(t, q);
    }
    if (is('(') && !is_at(P + 1, ')') && !starts_type(P + 1) && !(T[P + 1].kind == CT_ID && T[P + 1].id->kw == KW_void)) {
        /* ( declarator ) suffixes: read what is inside once the outer type is known */
        int open = P++;
        int inner = P;
        P = skip_group(open);
        CTy *outer = suffixes(t, NULL, NULL);
        int end = P;
        P = inner;
        CTy *r = declarator(outer, name, name_tok, params, nparams);
        expect(')');
        P = end;
        return r;
    }
    if (T[P].kind == CT_ID && !T[P].id->kw && name) { *name_tok = P; *name = T[P++].id; }
    t = suffixes(t, params, nparams);
    return at.align || at.vec ? apply_attr(t, &at) : t;
}

static CTy *type_name(void) {
    Spec sp = cf_specs(0);
    CId *none = NULL;
    int nt = 0;
    CTy *t = declarator(sp.ty, &none, &nt, NULL, NULL);
    if (none) err_at(nt, "a type cannot have a name here");
    return t;
}

/* ---------- constants ---------- */
static int64_t char_at(const char **ps) {
    const char *s = *ps;
    if (*s != '\\') {
        unsigned char c = (unsigned char)*s++;
        *ps = s;
        return c;
    }
    s++;
    int64_t v;
    char c = *s++;
    switch (c) {
    case 'n': v = '\n'; break;
    case 't': v = '\t'; break;
    case 'r': v = '\r'; break;
    case 'a': v = 7; break;
    case 'b': v = 8; break;
    case 'f': v = 12; break;
    case 'v': v = 11; break;
    case 'e': case 'E': v = 27; break;
    case 'x': v = 0; while (isxdigit((unsigned char)*s)) { v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10)); s++; } break;
    case 'u': case 'U': { int n = c == 'u' ? 4 : 8; v = 0; while (n-- && isxdigit((unsigned char)*s)) { v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10)); s++; } break; }
    default:
        if (c >= '0' && c <= '7') { v = c - '0'; for (int i = 0; i < 2 && *s >= '0' && *s <= '7'; i++) v = v * 8 + (*s++ - '0'); }
        else v = (unsigned char)c;
    }
    *ps = s;
    return v;
}
static int utf8_next(const char **ps, int64_t *cp) {        /* one character of a wide literal */
    const unsigned char *s = (const unsigned char *)*ps;
    if (*s < 0x80 || *s == '\\') { *cp = char_at(ps); return 1; }
    int n = *s >= 0xF0 ? 4 : *s >= 0xE0 ? 3 : 2;
    int64_t v = *s & (0xFF >> (n + 1));
    for (int i = 1; i < n; i++) v = v << 6 | (s[i] & 0x3F);
    *cp = v;
    *ps += n;
    return n;
}

/* the literals in a row at P: element type and the number of elements, the last a zero */
static CTy *string_type(void) {
    int elem = K_CHAR;
    int64_t n = 0;
    int from = P;
    while (T[P].kind == CT_STR) {
        const char *s = T[P].p;
        if (*s == 'L') elem = K_INT;
        else if (*s == 'u' && s[1] != '8') elem = K_USHORT;
        else if (*s == 'U') elem = K_UINT;
        P++;
    }
    for (int i = from; i < P; i++) {
        const char *s = T[i].p, *e = T[i].p + T[i].n - 1;
        while (*s != '"') s++;
        s++;
        while (s < e) {
            int64_t c;
            if (elem == K_CHAR && *s == '\\' && (s[1] == 'u' || s[1] == 'U')) {
                c = char_at(&s);
                n += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
            } else if (elem == K_CHAR) { char_at(&s); n++; }
            else { utf8_next(&s, &c); n += elem == K_USHORT && c > 0xFFFF ? 2 : 1; }
        }
    }
    CTy *t = mk(K_ARRAY, B(elem));
    t->len = n + 1;
    return t;
}

static CEx *ex(int kind, CTy *ty, int t0) {
    CEx *e = NEW(CEx);
    e->kind = (uint8_t)kind;
    e->ty = ty;
    e->t0 = t0;
    e->t1 = P;
    return e;
}
static CEx *num(int64_t v, CTy *ty, int t0) {
    CEx *e = ex(X_NUM, ty, t0);
    e->isconst = 1;
    e->iv = v;
    return e;
}

static CEx *number(void) {
    int t0 = P;
    CTok *k = &T[P++];
    char tmp[128];
    int n = k->n < 127 ? k->n : 127;
    memcpy(tmp, k->p, (size_t)n);
    tmp[n] = 0;
    int hex = tmp[0] == '0' && (tmp[1] == 'x' || tmp[1] == 'X');
    if (strpbrk(tmp, hex ? ".pP" : ".eE")) {
        char *e;
        double v = strtod(tmp, &e);
        CEx *x = ex(X_FLT, B(K_DOUBLE), t0);
        if (!strcasecmp(e, "f") || !strcasecmp(e, "f32")) { v = (float)v; x->ty = B(K_FLOAT); }
        else if (!strcasecmp(e, "l") || !strcasecmp(e, "f64x") || !strcasecmp(e, "w")) x->ty = B(K_LDOUBLE);
        else if (!strcasecmp(e, "f128") || !strcasecmp(e, "q")) x->ty = B(K_F128);
        else if (!strcasecmp(e, "f16")) x->ty = B(K_F16);
        x->fv = v;
        x->isconst = 1;
        return x;
    }
    char *e;
    uint64_t v = 0;
    if (tmp[0] == '0' && (tmp[1] == 'b' || tmp[1] == 'B')) v = strtoull(tmp + 2, &e, 2);
    else v = strtoull(tmp, &e, 0);
    int uns = 0, lng = 0;
    for (; *e; e++) { if (*e == 'u' || *e == 'U') uns = 1; else if (*e == 'l' || *e == 'L') lng++; else err_at(t0, "a number with an unknown suffix"); }
    int dec = tmp[0] != '0';
    int kind;
    if (!lng && v <= INT_MAX && !uns) kind = K_INT;
    else if (!lng && v <= UINT_MAX && (uns || !dec)) kind = K_UINT;
    else if (v <= LONG_MAX && !uns) kind = lng > 1 ? K_LLONG : K_LONG;
    else kind = lng > 1 ? K_ULLONG : K_ULONG;
    return num((int64_t)v, B(kind), t0);
}

static int64_t const_int(CEx *e, const char *what) {
    walk(e, U_READ, NULL);
    if (!e->isconst || is_flt(e->ty)) err_at(e->t0, "%s must be a constant", what);
    return e->iv;
}

/* ---------- initialisers ---------- */
/* Reads one, and says how many elements an array without a length gets.
 * It goes through the braces as the compiler does: an expression fills the
 * first place it fits, going into structs and arrays that have no braces. */
static CEx *cast_expr(void);
static int init_strfits(CTy *t) { return t->kind == K_ARRAY && t->base->kind >= K_BOOL && t->base->kind <= K_UINT && T[P].kind == CT_STR; }

typedef struct { CTy *ty; int64_t i; int fi; } Lev;     /* a place inside a braced list: element i, or member fi */

static CTy *lev_type(Lev *l) {
    if (l->ty->kind == K_ARRAY || l->ty->kind == K_VECTOR) return (l->ty->len == -1 || l->i < l->ty->len) ? l->ty->base : NULL;
    if (is_rec(l->ty)) {
        CTag *g = l->ty->tag;
        while (l->fi < g->nf && !g->f[l->fi].name && (g->f[l->fi].width >= 0 || !is_rec(g->f[l->fi].ty))) l->fi++;
        if (l->fi >= g->nf || (g->kind == K_UNION && l->i > 0)) return NULL;
        CTy *t = g->f[l->fi].ty;
        return l->ty->qual & Q_CONST ? with_qual(t, Q_CONST) : t;
    }
    return l->i == 0 ? l->ty : NULL;
}
static void lev_next(Lev *l) { l->i++; if (is_rec(l->ty)) l->fi++; }

/* the member called id, through unnamed structs and unions; pushes the levels that lead to it */
static int find_lev(CTy *t, CId *id, Lev *st, int *n) {
    if (!is_rec(t) || *n > 60) return 0;
    CTag *g = t->tag;
    for (int i = 0; i < g->nf; i++) {
        int at = *n;
        st[(*n)++] = (Lev){ t, 0, i };
        if (g->f[i].name == id) return 1;
        if (!g->f[i].name && is_rec(g->f[i].ty) && find_lev(g->f[i].ty, id, st, n)) return 1;
        *n = at;
    }
    return 0;
}

/* the value at token t has no designator; if a struct on the way to it is laid out by hand it needs one */
static void place(const Lev *st, int n, int t) {
    int any = 0;
    for (int i = 0; i < n; i++) any |= is_rec(st[i].ty) && st[i].ty->tag->moved;
    if (!any) return;
    char *s = cf_fmt("");
    for (int i = 0; i < n; i++) {
        if (is_rec(st[i].ty)) { CId *id = st[i].ty->tag->f[st[i].fi].name; if (id) s = cf_fmt("%s.%s", s, id->s); }
        else s = cf_fmt("%s[%lld]", s, (long long)st[i].i);
    }
    CPlace p = { t, cf_fmt("%s = ", s) };
    PUSH(u->places, u->nplaces, p);
}

static int64_t init(CTy *ty);
static void init_value(CTy *ty, CEx *e) {
    walk(e, U_READ, ty);
    if (cur_fn) flow(e, init_of, e->t0);
}

static int64_t braced(CTy *ty) {
    int64_t count = 0;
    expect('{');
    if (!is_rec(ty) && ty->kind != K_ARRAY && ty->kind != K_VECTOR) {        /* { 1 } for a scalar */
        if (!is('}')) init(ty);
        accept(',');
        expect('}');
        return 1;
    }
    if (init_strfits(ty)) {         /* { "abc" } */
        CTy *s = string_type();
        accept(',');
        expect('}');
        return s->len;
    }
    Lev st[64];
    int n = 1;
    st[0] = (Lev){ ty, 0, 0 };
    if (is_rec(ty)) cf_layout(ty->tag);
    while (!is('}')) {
        if (is('.') || is('[') || (T[P].kind == CT_ID && is_at(P + 1, ':'))) {
            n = 1;
            CTy *at = ty;
            int more = 0;
            int64_t to = -1;
            while (is('.') || is('[') || (!more && T[P].kind == CT_ID && is_at(P + 1, ':'))) {
                if (more) st[n++] = (Lev){ at, 0, 0 };
                n--;
                if (is('[')) {
                    P++;
                    int64_t i = const_int(cond_expr(), "an index");
                    to = i;
                    if (accept(OP3('.', '.', '.'))) to = const_int(cond_expr(), "an index");
                    expect(']');
                    st[n++] = (Lev){ at, to, 0 };
                    at = at->base;
                    if (!at) err_at(P, "an index into something that is no array");
                } else {
                    int old = !is('.');
                    if (!old) P++;
                    CId *id = T[P].id;
                    if (!id || !find_lev(at, id, st, &n)) err_at(P, "no such member in %s", cf_type(at));
                    P++;
                    if (old) P++;
                    Lev *l = &st[n - 1];
                    at = l->ty->tag->f[l->fi].ty;
                }
                more = 1;
                if (st[0].ty->kind == K_ARRAY && st[0].i + 1 > count) count = st[0].i + 1;
            }
            accept('=');
            if (is('{')) init(at);
            else if (init_strfits(at)) init(at);
            else {
                CEx *e = assign_expr();
                /* a value for a struct's first member, or for the whole struct */
                int outer = n;
                while ((is_rec(at) || at->kind == K_ARRAY) && !ty_same(at, e->ty) && !(e->ty->kind == K_UNK)) {
                    if (n >= 63) break;
                    st[n++] = (Lev){ at, 0, 0 };
                    CTy *in = lev_type(&st[n - 1]);
                    if (!in) break;
                    at = in;
                }
                for (int i = outer; i < n; i++) if (is_rec(st[i].ty) && st[i].ty->tag->moved) err_at(e->t0, "this value is for a member inside; put braces around it");
                init_value(at, e);
            }
            lev_next(&st[n - 1]);
        } else {
            /* the next place: out of the levels that are full */
            CTy *at;
            while (!(at = lev_type(&st[n - 1]))) {
                if (n == 1) { at = NULL; break; }
                n--;
                lev_next(&st[n - 1]);
            }
            if (!at) {              /* more than fit: the compiler warns, and drops it */
                if (is('{')) P = skip_group(P);
                else walk(assign_expr(), U_READ, NULL);
            } else if (is('{') || init_strfits(at)) {
                place(st, n, P);
                init(at);
                lev_next(&st[n - 1]);
            } else {
                CEx *e = NULL;
                int from = P;
                if (is_rec(at) || at->kind == K_ARRAY) {
                    /* whole, or its first member? the expression's type says; a string may fill an array further in */
                    while (is_rec(at) || (at->kind == K_ARRAY && !init_strfits(at))) {
                        if (!e && T[P].kind != CT_STR) e = assign_expr();
                        if (e && ty_same(at, e->ty)) break;
                        if (n >= 63) err_at(from, "an initialiser nested too deeply");
                        st[n++] = (Lev){ at, 0, 0 };
                        CTy *in = lev_type(&st[n - 1]);
                        if (!in) err_at(from, "an initialiser for nothing");
                        at = in;
                    }
                }
                place(st, n, from);
                if (e) init_value(at, e);
                else init(at);
                lev_next(&st[n - 1]);
            }
        }
        if (st[0].ty->kind == K_ARRAY) {
            int64_t c = n > 1 ? st[0].i + 1 : st[0].i;
            if (c > count) count = c;
        }
        if (!accept(',')) break;
    }
    expect('}');
    return count;
}

static int64_t init(CTy *ty) {
    if (is('{')) return braced(ty);
    if (init_strfits(ty)) {
        int from = P;
        CTy *s = string_type();
        if (!is(',') && !is('}') && !is(';') && !is(')')) { P = from; init_value(ty, assign_expr()); return 1; }
        return s->len;
    }
    CEx *e = assign_expr();
    init_value(ty, e);
    return 1;
}

/* ---------- expressions ---------- */
static CField *find_member(CTag *g, CId *id, CTag **in) {
    for (int i = 0; i < g->nf; i++) {
        CField *f = &g->f[i];
        if (f->name == id && id) { *in = g; return f; }
        if (!f->name && is_rec(f->ty)) {
            CField *r = find_member(f->ty->tag, id, in);
            if (r) return r;
        }
    }
    return NULL;
}

static CTy *builtin_ret(CId *id, CEx **args, int n) {
    const char *s = id->s;
    if (!strncmp(s, "__builtin_", 10)) s += 10;
    CTy *a0 = n ? args[0]->ty : B(K_INT);
    if (!strncmp(id->s, "__atomic_", 9) || !strncmp(id->s, "__sync_", 7)) {
        const char *t = id->s + (id->s[2] == 'a' ? 9 : 7);
        if (!strncmp(t, "store", 5) || !strcmp(t, "load") || !strcmp(t, "exchange") || !strcmp(t, "clear") || !strncmp(t, "thread_fence", 12) || !strncmp(t, "synchronize", 11)
            || !strncmp(t, "signal_fence", 12) || !strncmp(t, "lock_release", 12)) return B(K_VOID);
        if (!strncmp(t, "compare_exchange", 16) || !strcmp(t, "test_and_set") || !strncmp(t, "bool", 4) || strstr(t, "lock_free")) return B(K_BOOL);
        CTy *p = decay(a0);
        return p->kind == K_PTR ? no_qual(p->base) : B(K_UNK);
    }
    static const struct { const char *s; int k; } r[] = {
        {"expect", K_LONG}, {"expect_with_probability", K_LONG}, {"bswap16", K_USHORT}, {"bswap32", K_UINT}, {"bswap64", K_ULONG}, {"bswap128", K_UINT128},
        {"object_size", K_ULONG}, {"dynamic_object_size", K_ULONG}, {"strlen", K_ULONG}, {"strcspn", K_ULONG}, {"strspn", K_ULONG}, {"unreachable", K_VOID}, {"trap", K_VOID}, {"abort", K_VOID},
        {"prefetch", K_VOID}, {"va_start", K_VOID}, {"va_end", K_VOID}, {"va_copy", K_VOID}, {"unwind_init", K_VOID}, {"free", K_VOID}, {"exit", K_VOID},
        {"cpu_init", K_VOID}, {"cpu_supports", K_INT}, {"constant_p", K_INT}, {"llabs", K_LLONG}, {"labs", K_LONG}, {"lrint", K_LONG}, {"lround", K_LONG}, {"llround", K_LLONG}, {"llrint", K_LLONG},
        {"signbit", K_INT}, {"signbitf", K_INT}, {"signbitl", K_INT}, {"signbitf128", K_INT}, {"huge_valf128", K_F128}, {"inff128", K_F128}, {"fabsf128", K_F128}, {"nanf128", K_F128}, {"nansf128", K_F128}, {"copysignf128", K_F128},
        {"ia32_rdtsc", K_ULLONG}, {"add_overflow", K_BOOL}, {"sub_overflow", K_BOOL}, {"mul_overflow", K_BOOL}, {"add_overflow_p", K_BOOL}, {"mul_overflow_p", K_BOOL}, {"longjmp", K_VOID},
    };
    for (size_t i = 0; i < sizeof r / sizeof *r; i++) if (!strcmp(s, r[i].s)) return B(r[i].k);
    if (!strcmp(s, "shufflevector") && a0->kind == K_VECTOR && n > 2) { CTy *v = mk(K_VECTOR, a0->base); v->len = n - 2; return v; }
    if (!strcmp(s, "shuffle") || !strcmp(s, "shufflevector") || !strncmp(s, "elementwise_", 12) || !strcmp(s, "nondeterministic_value")) return a0;
    if (!strncmp(s, "reduce_", 7)) return a0->kind == K_VECTOR ? a0->base : B(K_UNK);
    if (!strcmp(s, "nontemporal_load")) return is_ptr(a0) ? no_qual(a0->base) : B(K_UNK);
    if (!strcmp(s, "nontemporal_store")) return B(K_VOID);
    static const char *ptrs[] = { "alloca", "alloca_with_align", "malloc", "calloc", "realloc", "memcpy", "memmove", "memset", "mempcpy", "memchr", "frame_address", "return_address",
        "extract_return_addr", "assume_aligned", "apply_args", "thread_pointer", "__memcpy_chk", "__memmove_chk", "__memset_chk", "__mempcpy_chk" };
    for (size_t i = 0; i < sizeof ptrs / sizeof *ptrs; i++) if (!strcmp(s, ptrs[i])) return ptr_to(B(K_VOID));
    static const char *cptrs[] = { "strchr", "strrchr", "strstr", "strcpy", "strncpy", "strcat", "strncat", "stpcpy", "stpncpy", "strpbrk", "strdup", "strndup", "index", "rindex",
        "__strcpy_chk", "__strncpy_chk", "__strcat_chk", "__strncat_chk", "__stpcpy_chk", "__stpncpy_chk", "FILE", "FUNCTION" };
    for (size_t i = 0; i < sizeof cptrs / sizeof *cptrs; i++) if (!strcmp(s, cptrs[i])) return ptr_to(B(K_CHAR));
    if (!strncmp(s, "clz", 3) || !strncmp(s, "ctz", 3) || !strncmp(s, "popcount", 8) || !strncmp(s, "ffs", 3) || !strncmp(s, "parity", 6) || !strncmp(s, "clrsb", 5)
        || !strncmp(s, "is", 2) || strstr(s, "printf") || strstr(s, "cmp") || !strcmp(s, "abs") || !strcmp(s, "setjmp") || !strcmp(s, "puts") || !strcmp(s, "putchar") || !strncmp(s, "fpclassify", 10) || !strcmp(s, "LINE"))
        return B(K_INT);
    if (!strncmp(s, "ia32_", 5) || !strncmp(s, "aarch64_", 8) || !strncmp(s, "neon_", 5)) return B(K_UNK);
    /* the mathematical ones: by their last letter */
    size_t l = strlen(s);
    static const char *math[] = { "nan", "nans", "inf", "huge_val", "fabs", "sqrt", "floor", "ceil", "trunc", "round", "rint", "nearbyint", "fmod", "remainder", "copysign", "fmin", "fmax", "fma",
        "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sinh", "cosh", "tanh", "exp", "exp2", "expm1", "log", "log2", "log10", "log1p", "pow", "cbrt", "hypot", "ldexp", "scalbn", "scalbln", "frexp", "modf", "roundeven", "logb" };
    for (size_t i = 0; i < sizeof math / sizeof *math; i++) {
        size_t m = strlen(math[i]);
        if (strncmp(s, math[i], m)) continue;
        if (l == m) return B(K_DOUBLE);
        if (l == m + 1 && s[m] == 'f') return B(K_FLOAT);
        if (l == m + 1 && s[m] == 'l') return B(K_LDOUBLE);
    }
    return B(K_UNK);
}

static CEx *stmt_expr(int t0);
static void block_items(void);

static CEx *primary(void) {
    CTok *k = &T[P];
    int t0 = P;
    if (k->kind == CT_NUM) return number();
    if (k->kind == CT_CHR) {
        const char *s = k->p;
        CTy *t = B(K_INT);
        if (*s == 'L') s++;
        else if (*s == 'u') { t = B(K_USHORT); s++; }
        else if (*s == 'U') { t = B(K_UINT); s++; }
        s++;
        int64_t v = 0;
        if (k->p[0] == '\'') {
            int n = 0;
            while (s < k->p + k->n - 1) { v = v << 8 | (char_at(&s) & 255); n++; }
            v = n == 1 ? fit(v, B(K_CHAR)) : (int64_t)(int)v;
        } else utf8_next(&s, &v);
        P++;
        return num(v, t, t0);
    }
    if (k->kind == CT_STR) {
        CTy *t = string_type();
        return ex(X_STR, t, t0);
    }
    if (is('(')) {
        if (is_at(P + 1, '{')) return stmt_expr(t0);
        P++;
        CEx *e = expr();
        expect(')');
        CEx *c = NEW(CEx);
        *c = *e;
        c->paren = 1;
        c->t0 = t0;
        c->t1 = P;
        return c;
    }
    if (k->kind != CT_ID) err_at(P, "expected an expression");
    switch (k->id->kw) {
    case KW_NONE: break;
    case KW_extension: P++; return cast_expr();
    case KW_Generic: {
        P++;
        expect('(');
        CEx *c = assign_expr();
        walk(c, 0, NULL);
        CTy *ct = c->ty->kind == K_ARRAY || c->ty->kind == K_FUNC ? decay(c->ty) : no_qual(c->ty);
        CEx *pick = NULL, *def = NULL;
        while (accept(',')) {
            if (kw(KW_default)) { P++; expect(':'); def = assign_expr(); }
            else {
                CTy *t = type_name();
                expect(':');
                CEx *v = assign_expr();
                if (!pick && t->kind == ct->kind && ty_same(t, ct) && (t->kind != K_PTR || t->base->qual == ct->base->qual)) pick = v;
            }
        }
        expect(')');
        if (!pick) pick = def;
        if (!pick) err_at(t0, "_Generic has no case for %s", cf_type(ct));
        CEx *r = NEW(CEx);
        *r = *pick;             /* the others are never used, only typed: what they name still needs its declaration */
        r->paren = 1;
        r->t0 = t0;
        r->t1 = P;
        return r;
    }
    case KW_offsetof: {
        P++;
        expect('(');
        CTy *t = type_name();
        expect(',');
        int64_t off = 0;
        int known = 1;
        for (int first = 1;; first = 0) {
            if (first || is('.')) {
                if (!first) P++;
                CId *id = T[P].id;
                CTag *in = NULL;
                CField *f = id && is_rec(t) ? NULL : NULL;
                /* through unnamed members, adding where each lies */
                Lev st[64];
                int n = 0;
                if (!id || !find_lev(t, id, st, &n)) err_at(P, "no such member in %s", cf_type(t));
                for (int i = 0; i < n; i++) {
                    cf_layout(st[i].ty->tag);
                    f = &st[i].ty->tag->f[st[i].fi];
                    off += f->off;
                }
                (void)in;
                T[P].kind = CT_ID;
                P++;
                t = f->ty;
            } else if (accept('[')) {
                CEx *i = expr();
                walk(i, U_READ, NULL);
                expect(']');
                if (!t->base) err_at(P, "an index into something that is no array");
                t = t->base;
                if (i->isconst) off += i->iv * cf_sizeof(t);
                else known = 0;
            } else break;
        }
        expect(')');
        CEx *r = num(off, B(K_ULONG), t0);
        r->isconst = (uint8_t)known;
        return r;
    }
    case KW_vaarg: {
        P++;
        expect('(');
        CEx *a = assign_expr();
        walk(a, U_WRITE, NULL);
        expect(',');
        CTy *t = type_name();
        expect(')');
        return ex(X_VAARG, t, t0);
    }
    case KW_convert: case KW_bitcast: {        /* (value, type) and (type, value) */
        int cast = k->id->kw == KW_bitcast;
        P++;
        expect('(');
        CTy *t = cast ? type_name() : NULL;
        if (cast) expect(',');
        CEx *a = assign_expr();
        walk(a, U_READ, NULL);
        if (!cast) { expect(','); t = type_name(); }
        expect(')');
        return ex(X_VAARG, t, t0);
    }
    case KW_choose: {
        P++;
        expect('(');
        int64_t c = const_int(assign_expr(), "a choice");
        expect(',');
        CEx *a = assign_expr();
        expect(',');
        CEx *b = assign_expr();
        expect(')');
        CEx *r = NEW(CEx);
        *r = c ? *a : *b;
        r->paren = 1;
        r->t0 = t0;
        r->t1 = P;
        return r;
    }
    case KW_compat: {
        P++;
        expect('(');
        CTy *a = type_name();
        expect(',');
        CTy *b = type_name();
        expect(')');
        return num(ty_same(a, b), B(K_INT), t0);
    }
    default: err_at(P, "expected an expression");
    }
    P++;
    CSym *s = k->id->sym;
    if (!s) {
        if (!strcmp(k->id->s, "__func__") || !strcmp(k->id->s, "__FUNCTION__") || !strcmp(k->id->s, "__PRETTY_FUNCTION__")) {
            CTy *t = mk(K_ARRAY, with_qual(B(K_CHAR), Q_CONST));
            t->len = cur_fn ? cur_fn->id->n + 1 : 1;
            return ex(X_STR, t, t0);
        }
        CEx *e = ex(X_BUILTIN, B(K_UNK), t0);
        if (!is('(')) err_at(t0, "undeclared name");
        return e;
    }
    if (s->kind == S_TYPEDEF) err_at(t0, "a type where a value is expected");
    ref_sym(s);
    if (s->kind == S_ENUMC) return num(s->val, s->ty, t0);
    s->refd = 1;
    CEx *e = ex(X_ID, s->ty, t0);
    e->sym = s;
    e->tok = t0;
    if (s->kind == S_VAR && s->st == ST_STATIC && s->depth) PUSH(s->use_toks, s->nuse, t0);
    return e;
}

static CEx *postfix(CEx *e, int t0) {
    for (;;) {
        if (is('[')) {
            P++;
            CEx *i = expr();
            expect(']');
            CEx *r = ex(X_INDEX, B(K_UNK), t0);
            CTy *a = e->ty, *b = i->ty;
            if (a->kind == K_PTR || a->kind == K_ARRAY || a->kind == K_VECTOR) { r->ty = a->base; r->a = e; r->b = i; }
            else if (b->kind == K_PTR || b->kind == K_ARRAY) { r->ty = b->base; r->a = i; r->b = e; }
            else { r->a = e; r->b = i; if (a->kind != K_UNK) err_at(t0, "an index into %s", cf_type(a)); }
            e = r;
        } else if (is('(')) {
            P++;
            CEx *r = NEW(CEx);
            r->kind = X_CALL;
            r->t0 = t0;
            r->a = e;
            while (!is(')')) {
                CEx *a = assign_expr();
                PUSH(r->args, r->nargs, a);
                if (!accept(',')) break;
            }
            expect(')');
            r->t1 = P;
            CTy *f = e->ty;
            if (f->kind == K_PTR) f = f->base;
            if (e->kind == X_BUILTIN) {
                r->ty = builtin_ret(T[e->t0].id, r->args, r->nargs);
                const char *n = T[e->t0].id->s;
                if (!strcmp(n, "__builtin_constant_p") && r->nargs == 1) { r->isconst = 1; r->iv = r->args[0]->isconst; }
                else if (!strncmp(n, "__builtin_expect", 16) && r->nargs && r->args[0]->isconst) { r->isconst = 1; r->iv = r->args[0]->iv; }
                else if (!strncmp(n, "__builtin_bswap", 15) && r->nargs && r->args[0]->isconst) {
                    uint64_t v = (uint64_t)r->args[0]->iv;
                    r->isconst = 1;
                    r->iv = n[15] == '1' ? __builtin_bswap16((uint16_t)v) : n[15] == '3' ? (int64_t)__builtin_bswap32((uint32_t)v) : (int64_t)__builtin_bswap64(v);
                }
            } else if (f->kind == K_FUNC) r->ty = f->base;
            else if (f->kind == K_UNK) r->ty = B(K_UNK);
            else err_at(t0, "a call of %s", cf_type(e->ty));
            e = r;
        } else if (is('.') || is(OP2('-', '>'))) {
            int arrow = !is('.');
            P++;
            CId *id = T[P].id;
            if (!id) err_at(P, "expected a member's name");
            CTy *s = e->ty;
            if (arrow && is_ptr(s)) s = s->base;
            CEx *r = NEW(CEx);
            r->kind = arrow ? X_ARROW : X_DOT;
            r->a = e;
            r->t0 = t0;
            if (!is_rec(s)) err_at(P, "a member of %s", cf_type(e->ty));
            r->fld = find_member(s->tag, id, &r->in);
            if (!r->fld) err_at(P, "%s has no such member", cf_type(s));
            r->ty = s->qual ? with_qual(r->fld->ty, s->qual) : r->fld->ty;
            P++;
            r->t1 = P;
            e = r;
        } else if (is(OP2('+', '+')) || is(OP2('-', '-'))) {
            P++;
            CEx *r = ex(X_POSTINC, no_qual(e->ty), t0);
            r->a = e;
            e = r;
        } else return e;
    }
}

static CEx *unary(void) {
    int t0 = P;
    CTok *k = &T[P];
    if (k->kind == CT_P) {
        int op = k->op;
        if (op == OP2('+', '+') || op == OP2('-', '-')) {
            P++;
            CEx *a = unary(), *r = ex(X_PREINC, no_qual(a->ty), t0);
            r->a = a;
            return r;
        }
        if (op == OP2('&', '&')) {          /* a label's address */
            P += 2;
            nlabels++;
            return ex(X_LABEL, ptr_to(B(K_VOID)), t0);
        }
        if (op == '&' || op == '*' || op == '+' || op == '-' || op == '~' || op == '!') {
            P++;
            CEx *a = cast_expr();
            CEx *r;
            if (op == '&') {
                r = ex(X_ADDR, ptr_to(a->ty), t0);
                /* offsetof by hand: &((T *)0)->f */
                CEx *b = a;
                int64_t off = 0;
                int ok = 1;
                while (ok && (b->kind == X_DOT || b->kind == X_ARROW || b->kind == X_INDEX)) {
                    if (b->kind == X_INDEX) { ok = b->a->ty->kind == K_ARRAY && b->b->isconst; if (ok) off += b->b->iv * cf_sizeof(b->ty); b = b->a; continue; }
                    CTy *s = b->kind == X_ARROW ? b->a->ty->base : b->a->ty;
                    Lev st[64];
                    int n = 0;
                    if (!find_lev(s, b->fld->name, st, &n)) { ok = 0; break; }
                    for (int i = 0; i < n; i++) { cf_layout(st[i].ty->tag); off += st[i].ty->tag->f[st[i].fi].off; }
                    if (b->kind == X_ARROW) { ok = b->a->isconst && b->a->ty->kind == K_PTR; off += b->a->iv; b = NULL; break; }
                    b = b->a;
                }
                if (ok && !b) { r->isconst = 1; r->iv = off; }
            } else if (op == '*') {
                CTy *p = decay(a->ty);
                r = ex(X_DEREF, p->kind == K_PTR ? p->base : B(K_UNK), t0);
                if (p->kind != K_PTR && p->kind != K_UNK) err_at(t0, "`*` of %s", cf_type(a->ty));
            } else if (op == '!') {
                r = ex(X_NOT, B(K_INT), t0);
                if (a->isconst) { r->isconst = 1; r->iv = is_flt(a->ty) ? !a->fv : !a->iv; }
            } else {
                r = ex(X_UNARY, promote(a->ty), t0);
                r->op = op;
                if (a->isconst) {
                    r->isconst = 1;
                    if (is_flt(a->ty)) r->fv = op == '-' ? -a->fv : a->fv;
                    else r->iv = fit(op == '-' ? (int64_t)(0 - (uint64_t)a->iv) : op == '~' ? ~a->iv : a->iv, r->ty);
                }
            }
            r->a = a;
            return r;
        }
    } else if (k->kind == CT_ID && (k->id->kw == KW_sizeof || k->id->kw == KW_Alignof)) {
        int al = k->id->kw == KW_Alignof;
        P++;
        CTy *t;
        CTag *of = NULL;
        if (is('(') && starts_type(P + 1)) {
            P++;
            t = type_name();
            expect(')');
            if (is('{')) {          /* sizeof (T){ ... } */
                int64_t n = init(t);
                if (t->kind == K_ARRAY && t->len == -1) { CTy *c = NEW(CTy); *c = *t; c->len = n; t = c; }
                CEx *lit = ex(X_COMPOUND, t, t0 + 1);
                CEx *e = postfix(lit, t0 + 1);
                walk(e, 0, NULL);
                t = e->ty;
            }
        } else {
            CEx *e = unary();
            walk(e, 0, NULL);
            t = e->ty;
        }
        int64_t v = al ? cf_alignof(t) : cf_sizeof(t);
        while (t->kind == K_ARRAY) t = t->base;
        if (is_rec(t)) of = t->tag;
        CEx *r = ex(X_SIZEOF, B(K_ULONG), t0);
        r->in = of;
        r->iv = v;
        r->isconst = v >= 0;
        return r;
    } else if (k->kind == CT_ID && k->id->kw == KW_extension) {
        P++;
        return cast_expr();
    } else if (k->kind == CT_ID && k->id->kw == KW_real) {
        P++;
        CEx *a = cast_expr(), *r = ex(X_UNARY, a->ty->kind == K_COMPLEX ? a->ty->base : a->ty, t0);
        r->a = a;
        return r;
    }
    return postfix(primary(), t0);
}

static void to_int(CEx *r, const CEx *a) {
    if (is_flt(a->ty)) { r->iv = a->fv >= 9.2e18 || a->fv <= -9.2e18 ? (int64_t)(uint64_t)a->fv : (int64_t)a->fv; }
    else r->iv = a->iv;
    r->iv = fit(r->iv, r->ty);
}
static double to_dbl(const CEx *a) { return is_flt(a->ty) ? a->fv : is_unsigned(a->ty) ? (double)(uint64_t)a->iv : (double)a->iv; }

static CEx *cast_expr(void) {
    int t0 = P;
    if (is('(') && starts_type(P + 1)) {
        P++;
        CTy *t = type_name();
        expect(')');
        if (is('{')) {
            CSym *was = init_of;
            init_of = NULL;                 /* it may go anywhere */
            int64_t n = init(t);
            init_of = was;
            if (t->kind == K_ARRAY && t->len == -1) { CTy *c = NEW(CTy); *c = *t; c->len = n; t = c; }
            return postfix(ex(X_COMPOUND, t, t0), t0);
        }
        CEx *a = cast_expr(), *r = ex(X_CAST, no_qual(t), t0);
        r->a = a;
        if (a->isconst) {
            r->isconst = 1;
            if (is_flt(t)) r->fv = t->kind == K_FLOAT ? (double)(float)to_dbl(a) : to_dbl(a);
            else if (is_int(t) || t->kind == K_PTR) to_int(r, a);
            else r->isconst = 0;
        }
        return r;
    }
    return unary();
}

static int prec(int t) {
    if (T[t].kind != CT_P) return 0;
    switch (T[t].op) {
    case '*': case '/': case '%': return 10;
    case '+': case '-': return 9;
    case OP2('<', '<'): case OP2('>', '>'): return 8;
    case '<': case '>': case OP2('<', '='): case OP2('>', '='): return 7;
    case OP2('=', '='): case OP2('!', '='): return 6;
    case '&': return 5;
    case '^': return 4;
    case '|': return 3;
    case OP2('&', '&'): return 2;
    case OP2('|', '|'): return 1;
    }
    return 0;
}

static CEx *binary(int min) {
    int t0 = P;
    CEx *a = cast_expr();
    for (;;) {
        int pr = prec(P);
        if (!pr || pr < min) return a;
        int op = T[P++].op;
        CEx *b = binary(pr + 1);
        CEx *r = ex(op == OP2('&', '&') ? X_AND : op == OP2('|', '|') ? X_OR : X_BIN, B(K_INT), t0);
        r->op = op;
        r->a = a;
        r->b = b;
        CTy *x = a->ty, *y = b->ty;
        int both = a->isconst && b->isconst;
        if (pr <= 2) {
            int av = is_flt(a->ty) ? a->fv != 0 : a->iv != 0, bv = is_flt(b->ty) ? b->fv != 0 : b->iv != 0;
            if (both) { r->isconst = 1; r->iv = pr == 2 ? av && bv : av || bv; }
            else if (a->isconst && av == (pr == 1)) { r->isconst = 1; r->iv = pr == 1; }
        } else if (pr == 6 || pr == 7) {
            if (x->kind == K_VECTOR) {
                static CTy *iv[4];
                int64_t sz = cf_sizeof(x->base);
                int w = sz == 1 ? 0 : sz == 2 ? 1 : sz == 4 ? 2 : 3;
                if (!iv[w]) iv[w] = B(w == 0 ? K_SCHAR : w == 1 ? K_SHORT : w == 2 ? K_INT : K_LONG);
                r->ty = mk(K_VECTOR, iv[w]);
                r->ty->len = x->len;
            }
            if (both) {
                r->isconst = 1;
                if (is_flt(x) || is_flt(y)) {
                    double p = to_dbl(a), q = to_dbl(b);
                    r->iv = op == '<' ? p < q : op == '>' ? p > q : op == OP2('<', '=') ? p <= q : op == OP2('>', '=') ? p >= q : op == OP2('=', '=') ? p == q : p != q;
                } else {
                    CTy *c = is_ptr(x) || is_ptr(y) ? B(K_ULONG) : arith(x, y);
                    int64_t p = fit(a->iv, c), q = fit(b->iv, c);
                    if (is_unsigned(c)) { uint64_t m = (uint64_t)p, n = (uint64_t)q; r->iv = op == '<' ? m < n : op == '>' ? m > n : op == OP2('<', '=') ? m <= n : op == OP2('>', '=') ? m >= n : op == OP2('=', '=') ? m == n : m != n; }
                    else r->iv = op == '<' ? p < q : op == '>' ? p > q : op == OP2('<', '=') ? p <= q : op == OP2('>', '=') ? p >= q : op == OP2('=', '=') ? p == q : p != q;
                }
            }
        } else if (pr == 9 && (is_ptr(x) || is_ptr(y))) {
            r->ty = is_ptr(x) && is_ptr(y) ? B(K_LONG) : no_qual(decay(is_ptr(x) ? x : y));
            if (both && is_ptr(x) && !is_ptr(y)) { int64_t s = cf_sizeof(decay(x)->base); r->isconst = 1; r->iv = op == '+' ? a->iv + s * b->iv : a->iv - s * b->iv; }
            else if (both && is_ptr(x) && is_ptr(y)) { int64_t s = cf_sizeof(decay(x)->base); if (s > 0) { r->isconst = 1; r->iv = (a->iv - b->iv) / s; } }
        } else {
            r->ty = pr == 8 ? promote(x) : arith(x, y);
            if (both && is_flt(r->ty)) {
                double p = to_dbl(a), q = to_dbl(b);
                r->isconst = 1;
                r->fv = op == '+' ? p + q : op == '-' ? p - q : op == '*' ? p * q : p / q;
                if (r->ty->kind == K_FLOAT) r->fv = (float)r->fv;
            } else if (both && is_int(r->ty)) {
                int64_t p = fit(a->iv, r->ty), q = pr == 8 ? b->iv : fit(b->iv, r->ty), v = 0;
                uint64_t m = (uint64_t)p, n = (uint64_t)q;
                int uns = is_unsigned(r->ty);
                r->isconst = 1;
                switch (op) {
                case '+': v = (int64_t)(m + n); break;
                case '-': v = (int64_t)(m - n); break;
                case '*': v = (int64_t)(m * n); break;
                case '/': case '%':
                    if (!q || (p == INT64_MIN && q == -1)) { r->isconst = 0; break; }
                    v = uns ? (int64_t)(op == '/' ? m / n : m % n) : op == '/' ? p / q : p % q;
                    break;
                case OP2('<', '<'): v = n < 64 ? (int64_t)(m << n) : 0; break;
                case OP2('>', '>'): v = n < 64 ? (uns ? (int64_t)(m >> n) : p >> n) : 0; break;
                case '&': v = p & q; break;
                case '|': v = p | q; break;
                case '^': v = p ^ q; break;
                }
                r->iv = fit(v, r->ty);
            }
        }
        r->t1 = P;
        a = r;
    }
}

static CEx *cond_expr(void) {
    int t0 = P;
    CEx *c = binary(1);
    if (!is('?')) return c;
    P++;
    CEx *a = is(':') ? c : expr();
    expect(':');
    CEx *b = cond_expr();
    CEx *r = ex(X_COND, B(K_UNK), t0);
    r->a = c;
    r->b = a;
    r->c = b;
    CTy *x = a->ty, *y = b->ty;
    if (is_ptr(x) || is_ptr(y)) {
        x = decay(x);
        y = decay(y);
        if (x->kind != K_PTR) r->ty = no_qual(y);
        else if (y->kind != K_PTR) r->ty = no_qual(x);
        else {
            /* a null pointer takes the other's type; void * wins over the rest */
            CTy *t = a->isconst && x->base->kind == K_VOID ? y : b->isconst && y->base->kind == K_VOID ? x : y->base->kind == K_VOID ? y : x;
            int q = x->base->qual | y->base->qual;
            r->ty = (t->base->qual & q) == q ? no_qual(t) : ptr_to(with_qual(t->base, q));
        }
    } else if (x->kind == K_VOID || y->kind == K_VOID) r->ty = B(K_VOID);
    else if (is_rec(x) || x->kind == K_VALIST) r->ty = no_qual(x);
    else r->ty = arith(x, y);
    int cv = is_flt(c->ty) ? c->fv != 0 : c->iv != 0;
    CEx *pick = cv ? a : b;
    if (c->isconst && pick->isconst) {
        r->isconst = 1;
        if (is_flt(r->ty)) r->fv = to_dbl(pick);
        else to_int(r, pick);
    }
    return r;
}

static CEx *assign_expr(void) {
    int t0 = P;
    CEx *a = cond_expr();
    if (T[P].kind != CT_P) return a;
    int op = T[P].op;
    if (op != '=' && op != OP2('+', '=') && op != OP2('-', '=') && op != OP2('*', '=') && op != OP2('/', '=') && op != OP2('%', '=') && op != OP2('&', '=') &&
        op != OP2('|', '=') && op != OP2('^', '=') && op != OP3('<', '<', '=') && op != OP3('>', '>', '=')) return a;
    P++;
    CEx *b = assign_expr();
    CEx *r = ex(op == '=' ? X_ASSIGN : X_OPASSIGN, no_qual(a->ty), t0);
    r->op = op;
    r->a = a;
    r->b = b;
    return r;
}

static CEx *expr(void) {
    int t0 = P;
    CEx *a = assign_expr();
    while (is(',')) {
        P++;
        CEx *b = assign_expr();
        CEx *r = ex(X_COMMA, b->ty, t0);
        r->a = a;
        r->b = b;
        r->isconst = 0;
        a = r;
    }
    return a;
}

/* ---------- what an expression does with variables and functions ----------
 * how: 0 only its type counts (sizeof); U_READ its value is used; U_WRITE it is
 * assigned; U_ADDR its address goes on, to something of type dest if known;
 * U_CMP its address is compared. BOOL: only whether it is zero; CALL: called. */
enum { W_BOOL = 256, W_CALL = 512, W_VOID = 1024 };

static void addr_use(CSym *s, int how, CTy *dest) {
    if (how & U_CMP) { s->uses |= U_CMP; return; }
    s->uses |= U_ADDR;
    /* where it goes, can it be written through? */
    CTy *d = dest ? decay(dest) : NULL;
    if (!(d && d->kind == K_PTR && ty_const(d->base))) s->uses |= U_ADDRW;
}

static void fn_use(CSym *s, int tok, int how, CEx *call, int arg) {
    if (how & (W_CALL | W_BOOL) || how == 0) return;
    if (call && call->a->kind == X_ID && call->a->sym->kind == S_FUNC) {
        CPass x = { s, tok, call->a->sym, arg };
        PUSH(u->passes, u->npasses, x);
        return;
    }
    s->taken = 1;
    PUSH(s->use_toks, s->nuse, tok);
}

static CEx *walk_call;      /* set for the direct walk of an argument */
static int walk_arg;

static int is_null(CEx *e) {
    while (e->kind == X_CAST) e = e->a;
    return e->isconst && !is_flt(e->ty) && e->iv == 0;
}

static CTag *sizeof_in(CEx *e) {        /* a struct whose size an argument is made of */
    if (!e) return NULL;
    if (e->kind == X_SIZEOF) return e->in;
    if (e->kind == X_BIN) { CTag *a = sizeof_in(e->a); return a ? a : sizeof_in(e->b); }
    if (e->kind == X_CAST) return sizeof_in(e->a);
    return NULL;
}

/* a value of e's type becomes one of type `to` */
static void convert(CTy *to, CEx *e, int is_cast) {
    CTy *from = decay(e->ty);
    if (!to || to->kind != K_PTR) return;
    CTy *tb = to->base;
    while (tb->kind == K_ARRAY) tb = tb->base;
    if (!is_rec(tb) || !tb->tag) return;
    if (from->kind == K_PTR) {
        CTy *fb = from->base;
        while (fb->kind == K_ARRAY) fb = fb->base;
        if (is_rec(fb)) {
            if (fb->tag != tb->tag) {
                size_t i;
                for (i = 0; i < (size_t)u->npuns; i++) if (u->puns[i].a == fb->tag && u->puns[i].b == tb->tag) return;
                u->puns = u->npuns & (u->npuns - 1) ? u->puns : realloc(u->puns, sizeof *u->puns * (u->npuns ? (size_t)u->npuns * 2 : 1));
                u->puns[u->npuns].a = fb->tag;
                u->puns[u->npuns].b = tb->tag;
                u->puns[u->npuns++].tok = e->t0;
            }
            return;
        }
    }
    if (is_null(e)) return;
    CConv c = { .to = tb->tag, .from = from, .t0 = e->t0, .t1 = e->t1, .is_cast = is_cast };
    CEx *x = e;
    while (x->kind == X_CAST) x = x->a;
    if (x->kind == X_CALL) {
        if (x->a->kind == X_ID && x->a->sym->kind == S_FUNC) c.callee = x->a->sym;
        for (int i = 0; i < x->nargs && !c.szof; i++) {
            c.szof = sizeof_in(x->args[i]);
            CEx *a = x->args[i];
            while (a->kind == X_CAST) a = a->a;
            c.one = a->kind == X_SIZEOF && a->in == tb->tag;
        }
        /* `grow(p, n * sizeof *p)`, `calloc(n, sizeof *p)` */
        c.many = c.szof && !c.one;
        for (int i = 0; c.one && x->nargs == 2 && i < 2; i++) {
            CEx *a = x->args[i];
            while (a->kind == X_CAST) a = a->a;
            if (a->kind != X_SIZEOF && is_int(a->ty) && !(a->isconst && a->iv == 1) && x->a->kind == X_ID && strstr(x->a->sym->id->s, "calloc")) c.many = 1;
        }
    }
    PUSH(u->convs, u->nconvs, c);
}

/* ---------- where labels' addresses go ----------
 * A label is somewhere else in the next version of its function. So its
 * address, and how far it is from another one, may be in what lives as long
 * as one call of the function does, or in a constant table of the function
 * itself, and nowhere else. Who gets what from whom is noted while a function
 * is read, and followed at its end. */
typedef struct { CSym *from, *to; int tok; } CFlow;     /* from: NULL a label itself; to: NULL out of the function's hands */
static CFlow *flows;
static int nflows;

static int own_local(const CSym *s) { return s->kind == S_VAR && s->depth && s->st != ST_STATIC && s->st != ST_EXTERN; }
static CSym *local_of(CEx *e) {         /* the local that an assignment to e changes, or NULL */
    while (e->kind == X_DOT || (e->kind == X_INDEX && e->a->ty->kind == K_ARRAY)) e = e->a;
    return e->kind == X_ID && own_local(e->sym) ? e->sym : NULL;
}
static void flow(CEx *e, CSym *to, int tok) {
    if (!e) return;
    switch (e->kind) {
    case X_LABEL: { CFlow f = { NULL, to, tok }; PUSH(flows, nflows, f); return; }
    case X_ID:
        if (e->sym->kind == S_VAR && e->sym->depth && e->sym != to) { CFlow f = { e->sym, to, tok }; PUSH(flows, nflows, f); }
        return;
    case X_INDEX: case X_DOT: case X_ARROW: case X_DEREF: case X_ADDR: case X_CAST: case X_UNARY: case X_POSTINC: case X_PREINC:
        flow(e->a, to, tok);
        return;
    case X_ASSIGN: case X_OPASSIGN: case X_COMMA: flow(e->b, to, tok); return;
    case X_COND: flow(e->b, to, tok); flow(e->c, to, tok); return;
    case X_STMT: flow(e->a, to, tok); return;
    case X_BIN:
        switch (e->op) { case '<': case '>': case OP2('<', '='): case OP2('>', '='): case OP2('=', '='): case OP2('!', '='): return; }
        flow(e->a, to, tok);
        flow(e->b, to, tok);
        return;
    case X_CALL:
        if (e->a->kind == X_BUILTIN && e->nargs && !strncmp(T[e->a->t0].id->s, "__builtin_expect", 16)) flow(e->args[0], to, tok);
        return;
    }
}

/* at the end of a function that names a label's address */
static void follow_labels(void) {
    for (int again = 1; again;) {
        again = 0;
        for (int i = 0; i < nflows; i++) {
            CFlow *f = &flows[i];
            if (f->from && !f->from->label_addr) continue;
            if (!f->to) {
                if (f->from) err_at(f->tok, "the address of a label is in `%s`, and leaves the function here: a label is somewhere else once the function is changed; keep a number and look it up in a constant table", f->from->id->s);
                err_at(f->tok, "the address of a label leaves the function here: a label is somewhere else once the function is changed; keep a number and look it up in a constant table");
            }
            if (f->to->label_addr) continue;
            f->to->label_addr = again = 1;
        }
    }
}

static int outside_io(const char *f) {
    static const char *names[] = { "read", "write", "pread", "pwrite", "fread", "fwrite", "send", "recv", "sendto", "recvfrom", "ioctl", "setsockopt", "getsockopt", "bind", "connect" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(f, names[i])) return 1;
    return 0;
}

static void walk(CEx *e, int how, CTy *dest) {
    if (!e) return;
    CEx *call = walk_call;
    int arg = walk_arg;
    walk_call = NULL;
    if (dest && (how & U_READ) && e->kind != X_CAST) convert(dest, e, 0);
    int isarr = e->ty->kind == K_ARRAY;
    if (how & U_CMP) {
        /* where something is, compared or as a number: an array's is itself; a value that is read is only a value */
        if (isarr) how = U_CMP;
        else if (how & U_READ && ((e->kind == X_ID && e->ty->kind != K_FUNC) || e->kind == X_INDEX || e->kind == X_DOT || e->kind == X_ARROW || e->kind == X_DEREF)) how = U_READ;
    }
    if (how & (U_READ | U_ADDR) && (isarr || how & U_ADDR || is_rec(e->ty))) {
        CEx *r = e;
        while (r->kind == X_DOT || (r->kind == X_INDEX && r->a->ty->kind == K_ARRAY)) r = r->a;
        if (r->kind == X_ID) r->sym->copied = 1;
    }
    switch (e->kind) {
    case X_NUM: case X_FLT: case X_STR: case X_VAARG: case X_LABEL: case X_GENERIC: case X_BUILTIN: return;
    case X_SIZEOF: if (how && e->in) e->in->sized |= SZ_USED; return;
    case X_COMPOUND: return;            /* its values were looked at as it was read */
    case X_ID: {
        CSym *s = e->sym;
        if (s->kind == S_FUNC) { fn_use(s, e->tok, how, call, arg); return; }
        if (s->is_param) {              /* a function pointer handed in: does this function do more than call it? */
            if (call && call->a->kind == X_ID && call->a->sym->kind == S_FUNC) {
                s->passes = s->npasses & (s->npasses - 1) ? s->passes : realloc(s->passes, sizeof *s->passes * (s->npasses ? (size_t)s->npasses * 2 : 1));
                s->passes[s->npasses].fn = call->a->sym;
                s->passes[s->npasses++].arg = arg;
            } else if (how && !(how & (W_CALL | W_BOOL))) s->kept = 1;
        }
        if (isarr && (how & (U_READ | W_BOOL))) { if (how & U_READ) addr_use(s, U_ADDR, dest); }
        else if (how & (U_ADDR | U_CMP)) addr_use(s, how, dest);
        else s->uses |= how & (U_READ | U_WRITE);
        return;
    }
    case X_INDEX:
        /* reading an element of an array is reading the array; its address does not go anywhere */
        if (e->a->ty->kind == K_ARRAY || e->a->ty->kind == K_VECTOR) {
            if (isarr && (how & U_READ)) walk(e->a, U_ADDR, dest);
            else walk(e->a, how & W_BOOL ? U_READ | 2048 : how == U_READ ? 2048 : how, dest);
        } else walk(e->a, how ? U_READ : 0, NULL);
        walk(e->b, how ? U_READ : 0, NULL);
        return;
    case X_DOT:
        if (isarr && (how & U_READ)) walk(e->a, U_ADDR, dest);
        else walk(e->a, how == U_READ || how & W_BOOL ? 2048 : how, dest);
        return;
    case X_ARROW:
        if (e->a->ty->kind == K_ARRAY) walk(e->a, isarr && (how & U_READ) ? U_ADDR : how == U_READ ? 2048 : how, dest);
        else walk(e->a, how ? U_READ : 0, NULL);
        return;
    case X_ADDR:
        if (e->a->ty->kind == K_FUNC && e->a->kind == X_ID) { fn_use(e->a->sym, e->a->tok, how, call, arg); return; }
        if (!how || (how & W_BOOL)) { walk(e->a, 0, NULL); return; }
        if (e->a->kind == X_ARROW || e->a->kind == X_INDEX || e->a->kind == X_DOT || e->a->kind == X_ID || e->a->kind == X_DEREF)
            walk(e->a, how & U_CMP ? U_CMP : U_ADDR, dest);
        else walk(e->a, U_READ, NULL);
        return;
    case X_DEREF:
        if (e->a->ty->kind == K_ARRAY) walk(e->a, how == U_READ ? 2048 : how, dest);
        else if (e->ty->kind == K_FUNC) walk(e->a, how & W_CALL ? how : U_READ, NULL);
        else walk(e->a, how ? U_READ : 0, NULL);
        return;
    case X_POSTINC: case X_PREINC: walk(e->a, how ? U_READ | U_WRITE : 0, NULL); return;
    case X_NOT: walk(e->a, how ? W_BOOL : 0, NULL); return;
    case X_AND: case X_OR: walk(e->a, how ? W_BOOL : 0, NULL); walk(e->b, how ? W_BOOL : 0, NULL); return;
    case X_UNARY: walk(e->a, how ? U_READ : 0, NULL); return;
    case X_CAST: {
        CTy *d = e->ty->kind == K_PTR ? e->ty : is_int(e->ty) && how & U_READ && dest && dest->kind == K_PTR ? dest : NULL;
        if (how & U_READ) convert(e->ty, e->a, 1);
        if (how & U_READ && call) { walk_call = call; walk_arg = arg; }
        /* the cast may lose a const, or put one on something only read from here on */
        if (how == U_READ && dest && dest->kind == K_PTR && e->ty->kind == K_PTR && ty_const(e->ty->base)) d = e->ty;
        if (e->ty->kind == K_VOID) how = how ? W_VOID : 0;
        /* an address as a number: `(uintptr_t)p - (uintptr_t)table` */
        if (how & U_READ && is_int(e->ty) && (e->a->ty->kind == K_ARRAY || (e->a->ty->kind == K_PTR && e->a->kind != X_ID))) walk(e->a, U_CMP | U_READ, NULL);
        walk(e->a, how & (W_BOOL | W_CALL | U_CMP) ? how : how & W_VOID ? 2048 : how ? U_READ : 0, d);
        return;
    }
    case X_CALL: {
        walk(e->a, how || 1 ? W_CALL : 0, NULL);
        CTy *f = e->a->ty;
        if (f->kind == K_PTR) f = f->base;
        int sz = e->a->kind == X_BUILTIN && (!strcmp(T[e->a->t0].id->s, "__builtin_constant_p"));
        for (int i = 0; i < e->nargs; i++) {
            CTy *pt = f->kind == K_FUNC && i < f->nparams ? f->params[i] : NULL;
            if (!how || sz) { walk(e->args[i], 0, NULL); continue; }
            CTag *z = e->args[i]->kind == X_SIZEOF ? e->args[i]->in : NULL;
            const char *fn = e->a->kind == X_ID ? e->a->sym->id->s : e->a->kind == X_BUILTIN ? T[e->a->t0].id->s : "";
            if (z && (!strcmp(fn, "memset") || !strcmp(fn, "__builtin_memset"))) continue;
            if (z && e->a->kind == X_ID && e->a->sym->sys && outside_io(fn)) z->sized |= SZ_OUTSIDE;
            walk_call = e;
            walk_arg = i;
            walk(e->args[i], U_READ, pt);
            walk_call = NULL;
            if (strncmp(fn, "__builtin_expect", 16)) flow(e->args[i], NULL, e->args[i]->t0);
        }
        return;
    }
    case X_BIN: {
        int cmp = prec(0) * 0 + (e->op == '<' || e->op == '>' || e->op == OP2('<', '=') || e->op == OP2('>', '=') || e->op == OP2('=', '=') || e->op == OP2('!', '='));
        if (!how) { walk(e->a, 0, NULL); walk(e->b, 0, NULL); return; }
        if (cmp && (is_ptr(e->a->ty) || is_ptr(e->b->ty))) {
            if (is_null(e->b)) { walk(e->a, W_BOOL, NULL); return; }
            if (is_null(e->a)) { walk(e->b, W_BOOL, NULL); return; }
            walk(e->a, U_CMP | (is_ptr(e->a->ty) && e->a->ty->kind != K_PTR ? 0 : U_READ), NULL);
            walk(e->b, U_CMP | (is_ptr(e->b->ty) && e->b->ty->kind != K_PTR ? 0 : U_READ), NULL);
            return;
        }
        if (e->op == '/' && e->a->kind == X_SIZEOF && e->b->kind == X_SIZEOF) return;      /* how many elements */
        if (e->op == '-' && is_ptr(e->a->ty) && is_ptr(e->b->ty)) { walk(e->a, U_CMP | U_READ, NULL); walk(e->b, U_CMP | U_READ, NULL); return; }
        if ((e->op == '+' || e->op == '-') && (is_ptr(e->a->ty) || is_ptr(e->b->ty))) {
            /* p + i: where it goes, the array goes */
            walk(is_ptr(e->a->ty) ? e->a : e->b, how & 2048 ? 2048 : how & (W_BOOL | W_VOID) ? U_READ : how, dest);
            walk(is_ptr(e->a->ty) ? e->b : e->a, U_READ, NULL);
            return;
        }
        walk(e->a, U_READ, NULL);
        walk(e->b, U_READ, NULL);
        return;
    }
    case X_COND:
        walk(e->a, how ? W_BOOL : 0, NULL);
        if (call && how & U_READ) { walk_call = call; walk_arg = arg; }
        if (e->b != e->a) walk(e->b, how, dest ? dest : NULL);
        else walk(e->b, how, dest);
        if (call && how & U_READ) { walk_call = call; walk_arg = arg; }
        walk(e->c, how, dest);
        return;
    case X_ASSIGN: case X_OPASSIGN:
        walk(e->a, how || 1 ? (e->kind == X_ASSIGN ? U_WRITE : U_READ | U_WRITE) : 0, NULL);
        walk(e->b, U_READ, e->kind == X_ASSIGN ? e->a->ty : NULL);
        flow(e->b, local_of(e->a), e->b->t0);
        return;
    case X_COMMA:
        walk(e->a, W_VOID, NULL);
        walk(e->b, how, dest);
        return;
    case X_STMT:
        /* its last expression was not looked at yet */
        if (e->a) walk(e->a, how & W_VOID ? W_VOID : how, dest);
        return;
    }
}

/* ---------- statements ---------- */
static CEx *last_value;         /* of the block just read, if it ends with an expression */
static CTy *fn_ret;

static CEx *stmt_expr(int t0) {
    P++;
    expect('{');
    scope_in();
    CEx *was = last_value;
    last_value = NULL;
    block_items();
    CEx *v = last_value;
    last_value = was;
    expect('}');
    scope_out();
    expect(')');
    CEx *e = ex(X_STMT, v ? (v->ty->kind == K_ARRAY || v->ty->kind == K_FUNC ? decay(v->ty) : v->ty) : B(K_VOID), t0);
    e->a = v;
    return e;
}

static void declaration(int local);
static void statement(void);

static void full(int how) { CEx *e = expr(); walk(e, how, NULL); }

static void asm_stmt(void) {
    P++;
    while (kw(KW_volatile) || kw(KW_goto) || kw(KW_inline) || is_id("volatile")) P++;
    expect('(');
    while (T[P].kind == CT_STR) P++;
    for (int part = 0; part < 4 && is(':'); part++) {
        P++;
        while (!is(':') && !is(')')) {
            if (is('[')) P = skip_group(P);
            if (T[P].kind == CT_STR) {
                while (T[P].kind == CT_STR) P++;
                if (is('(')) {
                    P++;
                    CEx *e = expr();
                    walk(e, part == 0 ? U_READ | U_WRITE : U_READ, NULL);
                    if (part && (e->ty->kind != K_PTR)) walk(e, U_ADDR, NULL);     /* "m": by its address */
                    if (part) flow(e, NULL, e->t0);
                    expect(')');
                }
            } else if (T[P].kind == CT_ID) P++;
            if (!accept(',')) break;
        }
    }
    if (!is(')')) err_at(P, "an asm statement this does not know");
    P++;
    accept(';');
}

/* a block's last expression is a value only if the block is a ({ })'s: else it is looked at like any other */
static void unused_value(void) {
    if (last_value) walk(last_value, W_VOID, NULL);
    last_value = NULL;
}
static void inner_statement(void) { statement(); unused_value(); }

static void statement(void) {
    last_value = NULL;
    CTok *k = &T[P];
    if (is('{')) {
        P++;
        scope_in();
        block_items();
        unused_value();
        expect('}');
        scope_out();
        return;
    }
    if (accept(';')) return;
    if (k->kind == CT_ID) {
        switch (k->id->kw) {
        case KW_NONE:
            if (is_at(P + 1, ':')) { P += 2; if (kw(KW_attribute)) { Attr a = { 0 }; attributes(&a); } if (is('}')) return; statement(); return; }
            break;
        case KW_if:
            P++; expect('('); full(W_BOOL); expect(')');
            inner_statement();
            if (kw(KW_else)) { P++; inner_statement(); }
            return;
        case KW_while: P++; expect('('); full(W_BOOL); expect(')'); inner_statement(); return;
        case KW_do:
            P++;
            inner_statement();
            if (!kw(KW_while)) err_at(P, "expected `while`");
            P++; expect('('); full(W_BOOL); expect(')'); accept(';');
            return;
        case KW_for:
            P++;
            expect('(');
            scope_in();
            if (starts_decl(P)) declaration(1);
            else { if (!is(';')) full(W_VOID); expect(';'); }
            if (!is(';')) full(W_BOOL);
            expect(';');
            if (!is(')')) full(W_VOID);
            expect(')');
            inner_statement();
            scope_out();
            return;
        case KW_switch: P++; expect('('); full(U_READ); expect(')'); inner_statement(); return;
        case KW_case:
            P++;
            walk(cond_expr(), U_READ, NULL);
            if (accept(OP3('.', '.', '.'))) walk(cond_expr(), U_READ, NULL);
            expect(':');
            if (is('}')) return;
            if (starts_decl(P)) { declaration(1); return; }
            statement();
            return;
        case KW_default: P++; expect(':'); if (is('}')) return; if (starts_decl(P)) { declaration(1); return; } statement(); return;
        case KW_return:
            P++;
            if (!is(';')) { CEx *e = expr(); walk(e, U_READ, fn_ret); flow(e, NULL, e->t0); }
            expect(';');
            return;
        case KW_break: case KW_continue: P++; expect(';'); return;
        case KW_goto:
            P++;
            if (accept('*')) full(U_READ);
            else P++;
            expect(';');
            return;
        case KW_asm: asm_stmt(); return;
        case KW_label: while (!is(';')) P++; P++; return;
        case KW_attribute: { Attr a = { 0 }; attributes(&a); accept(';'); return; }
        }
    }
    CEx *e = expr();
    if (is(';') && is_at(P + 1, '}')) {
        /* maybe a ({ })'s value, looked at by who uses it: walked here if nobody does */
        P++;
        last_value = e;
        return;
    }
    walk(e, W_VOID, NULL);
    expect(';');
}

static int stmt_level;
static void block_items(void) {
    CEx *v = NULL;
    stmt_level++;
    while (!is('}')) {
        if (v) { walk(v, W_VOID, NULL); v = NULL; }
        if (T[P].kind == CT_EOF) err_at(P, "a block is never closed");
        last_value = NULL;
        if (starts_decl(P)) declaration(1);
        else statement();
        v = last_value;
    }
    stmt_level--;
    last_value = v;
}

/* ---------- declarations ---------- */
static void function_body(CSym *f, CSym **params, int np, int body) {
    CSym *was = cur_fn;
    CTy *wr = fn_ret;
    cur_fn = f;
    fn_ret = f->ty->base;
    f->defined = 1;
    f->body = body;
    f->params = params;
    f->nparams = np;
    int labels = nlabels;
    nflows = 0;
    init_of = NULL;
    scope_in();
    for (int i = 0; i < np; i++) {
        if (!params[i]) continue;
        undo_push(params[i]->id, 0);
        params[i]->id->sym = params[i];
        params[i]->depth = depth;
        params[i]->fn = f;
    }
    expect('{');
    block_items();
    unused_value();
    expect('}');
    scope_out();
    if (nlabels > labels) {
        follow_labels();
        for (int i = 0; i < u->nvars; i++)
            if (u->vars[i]->fn == f && u->vars[i]->label_addr && u->vars[i]->uses & U_WRITE) err_at(u->vars[i]->tok, "`%s` starts with the address of a label and is changed later: a label is somewhere else once the function is changed; keep a number", u->vars[i]->id->s);
    }
    cur_fn = was;
    fn_ret = wr;
}

static CTy *composite(CTy *was, CTy *now) {
    if (was->kind == K_ARRAY && now->kind == K_ARRAY && now->len < 0) return was;
    if (was->kind == K_FUNC && now->kind == K_FUNC && now->oldstyle) return was;
    return now;
}

static void declaration(int local) {
    int t0 = P;
    CDecl *d = NEW(CDecl), *outer = cur_decl;
    d->t0 = t0;
    d->storage = d->fnbody = -1;
    d->local = local;
    d->fn = cur_fn;
    d->index = u->ndecls;
    if (!local) PUSH(u->decls, u->ndecls, d);
    cur_decl = d;
    while (kw(KW_extension)) P++;
    if (kw(KW_Static_assert)) {
        d->is_static_assert = 1;
        int end = skip_group(P + 1);
        P += 2;
        CEx *e = cond_expr();
        walk(e, 0, NULL);
        /* sizes that are asserted are what somebody outside counts on */
        for (int i = t0; i < end; i++)
            if (T[i].kind == CT_ID && T[i].id->kw == KW_sizeof) {
                int was = P;
                P = i;
                CEx *s = unary();
                if (s->in) s->in->fixed = 1;
                P = was;
            }
        P = end;
        expect(';');
        goto done;
    }
    int spec0 = P;
    Spec sp = cf_specs(0);
    d->spec0 = spec0;
    d->spec1 = P;
    if (sp.st == ST_STATIC || sp.st == ST_EXTERN) d->storage = sp.st_tok;
    if (accept(';')) goto done;
    for (;;) {
        CId *id = NULL;
        int nt = P, d0 = P;
        CSym **params = NULL;
        int np = 0;
        CTy *ty = declarator(sp.ty, &id, &nt, &params, &np);
        int d1 = P;
        if (!id) err_at(P, "expected a name");
        Attr at = sp.at;
        int named = 0;
        while (kw(KW_attribute) || kw(KW_asm)) {
            if (kw(KW_asm)) named = asm_label();
            else attributes(&at);
        }
        int a1 = P;
        Attr own = at;
        own.align = own.align > sp.at.align ? own.align : 0;
        if (sp.at.vec == own.vec) own.vec = 0;
        if (sp.at.mode == own.mode) own.mode = NULL;
        ty = apply_attr(ty, &own);
        if (sp.align > ty->align && sp.st != ST_TYPEDEF) { Attr al = { .align = sp.align }; ty = apply_attr(ty, &al); }

        if (sp.st == ST_TYPEDEF) {
            CSym *s = id->sym && id->sym->depth == depth && id->sym->kind == S_TYPEDEF ? id->sym : declare(id, S_TYPEDEF, ST_TYPEDEF, ty, nt);
            if (ty->kind >= K_PTR || ty->align || ty->kind == K_ENUM) s->ty = ty;
            if ((is_rec(ty) || ty->kind == K_ENUM) && ty->tag && !ty->tag->name && !ty->tag->tydef) {
                ty->tag->tydef = s;
                if (tag_done && is_rec(ty)) tag_done(u, ty->tag);
            }
            PUSH(d->syms, d->nsyms, s);
        } else if (ty->kind == K_FUNC) {
            CSym *s = id->sym;
            /* a function declared in a block is the file's */
            if (!(s && s->kind == S_FUNC)) {
                int was = depth;
                if (local) { undo_push(id, 0); depth = 0; }
                s = declare(id, S_FUNC, sp.st, ty, nt);
                depth = was;
                PUSH(u->funcs, u->nfuncs, s);
            } else { s->ty = composite(s->ty, ty); if (sp.st == ST_STATIC) s->st = ST_STATIC; if (!T[nt].sys) s->sys = 0; }
            if (local) ref_sym(s);
            s->inl |= sp.inl;
            s->weak |= at.weak;
            if (at.ctor) s->ctor = at.ctor;
            s->asmname |= named;
            if (at.alias) { s->alias = at.alias; s->defined = 1; }
            PUSH(d->syms, d->nsyms, s);
            CDef def = { d0, d1, d1, a1, -1, -1, d };
            PUSH(s->defs, s->ndefs, def);
            if (is('{')) {
                if (local) err_at(P, "a function inside a function");
                s->fallback = at.weak;
                d->fnbody = P;
                d->nrefs_head = d->nrefs;
                d->ntrefs_head = d->ntrefs;
                function_body(s, params, np, P);
                goto done;
            }
            if (starts_decl(P)) err_at(P, "a function with old-style parameters");
        } else {
            CSym *s = id->sym;
            int file_level = !depth;
            if (local && sp.st == ST_EXTERN) {
                if (!(s && s->kind == S_VAR && s->depth == 0)) {
                    int was = depth;
                    undo_push(id, 0);
                    depth = 0;
                    s = declare(id, S_VAR, ST_EXTERN, ty, nt);
                    depth = was;
                    PUSH(u->vars, u->nvars, s);
                }
                ref_sym(s);
            } else if (file_level && s && s->kind == S_VAR && s->depth == 0) {
                s->ty = composite(s->ty, ty);
                if (sp.st == ST_STATIC) s->st = ST_STATIC;
                else if (sp.st != ST_EXTERN && s->st != ST_STATIC) s->st = ST_NONE;
                if (!T[nt].sys) s->sys = 0;
            } else {
                s = declare(id, S_VAR, sp.st == ST_NONE && local ? ST_AUTO : sp.st, ty, nt);
                if (file_level || sp.st == ST_STATIC) PUSH(u->vars, u->nvars, s);
            }
            s->thread |= sp.thread;
            s->weak |= at.weak;
            s->asmname |= named;
            if (local && sp.st == ST_STATIC)
                for (int i = 0; i < u->nvars - 1; i++) if (u->vars[i]->fn == cur_fn && u->vars[i]->id == id && u->vars[i]->depth) s->nth++;
            int i0 = -1, i1 = -1;
            if (accept('=')) {
                i0 = P;
                CSym *was_init = init_of;
                int labels = nlabels;
                init_of = s;
                if (sp.autotype) {
                    CEx *e = assign_expr();
                    walk(e, U_READ, NULL);
                    flow(e, s, e->t0);
                    s->ty = no_qual(decay(e->ty));
                } else {
                    int64_t n = init(ty);
                    if (ty->kind == K_ARRAY && ty->len == -1) {
                        CTy *c = NEW(CTy);
                        *c = *ty;
                        c->len = n;
                        s->ty = c;
                    }
                }
                i1 = P;
                init_of = was_init;
                if (cur_fn && nlabels > labels && s->st == ST_STATIC) s->label_addr = 1;
            }
            if (!file_level && i0 < 0 && s->st != ST_STATIC && s->st != ST_EXTERN) {
                const CTy *b = ty;
                while (b->kind == K_ARRAY) b = b->base;
                if (is_rec(b) && !b->tag->sys) {
                    u->autos = u->nautos & (u->nautos - 1) ? u->autos : realloc(u->autos, sizeof *u->autos * (u->nautos ? (size_t)u->nautos * 2 : 1));
                    u->autos[u->nautos].s = s;
                    u->autos[u->nautos++].d = d;
                }
            }
            if (file_level || sp.st == ST_STATIC || sp.st == ST_EXTERN) {
                if (sp.st != ST_EXTERN || i0 >= 0) s->defined = 1;
                CDef def = { d0, d1, d1, a1, i0, i1, d };
                PUSH(s->defs, s->ndefs, def);
                PUSH(d->syms, d->nsyms, s);
            }
        }
        if (!accept(',')) break;
    }
    expect(';');
done:
    d->t1 = P;
    cur_decl = outer;
    last_value = NULL;
}

/* ---------- a whole file ---------- */
/* library functions that call what they are given and forget it before they return */
static int only_calls(CSym *f) {
    static const char *names[] = { "qsort", "qsort_r", "bsearch", "lfind", "lsearch", "pthread_once", "call_once", "ftw", "nftw", "scandir", "dl_iterate_phdr", "tdelete", "twalk" };
    if (!f->sys) return 0;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(f->id->s, names[i])) return 1;
    return 0;
}

/* Is argument `arg` of f only ever called? For functions whose body is here. */
static int arg_only_called(CSym *f, int arg, int level) {
    if (only_calls(f)) return 1;
    if (!f->body || f->weak || level > 8 || arg >= f->nparams || !f->params || !f->params[arg]) return 0;
    CSym *p = f->params[arg];
    if (p->kept || p->uses & (U_WRITE | U_ADDR)) return 0;
    for (int i = 0; i < p->npasses; i++) {
        if (p->passes[i].fn == f && p->passes[i].arg == arg) continue;
        if (!arg_only_called(p->passes[i].fn, p->passes[i].arg, level + 1)) return 0;
    }
    return 1;
}

/* ---------- for C! files that know C's names (cinc.c), about the unit read last ---------- */

/* C's own spelling of a type, around a name; NULL if it has none */
char *cf_spell(const CTy *t, const char *inner) {
    const char *q = t->qual & Q_CONST ? t->qual & Q_VOLATILE ? "const volatile " : "const " : t->qual & Q_VOLATILE ? "volatile " : "";
    switch (t->kind) {
    case K_PTR: {
        const char *in = cf_fmt("*%s%s%s", q, t->qual & Q_ATOMIC ? "_Atomic " : "", inner);
        return cf_spell(t->base, t->base->kind == K_ARRAY || t->base->kind == K_FUNC ? cf_fmt("(%s)", in) : in);
    }
    case K_ARRAY: return cf_spell(t->base, t->len < 0 ? cf_fmt("%s[]", inner) : cf_fmt("%s[%lld]", inner, (long long)t->len));
    case K_FUNC: {
        char *s = cf_fmt("%s(", inner);
        for (int i = 0; i < t->nparams; i++) {
            char *a = cf_spell(t->params[i], "");
            if (!a) return NULL;
            s = cf_fmt("%s%s%s", s, i ? ", " : "", a);
        }
        return cf_spell(t->base, cf_fmt("%s%s)", s, t->vararg ? ", ..." : t->nparams || t->oldstyle ? "" : "void"));
    }
    case K_VECTOR: { char *e = cf_spell(t->base, ""); return e ? cf_fmt("%s__attribute__((vector_size(%lld))) %s", e, (long long)cf_sizeof((CTy *)t), inner) : NULL; }
    case K_VALIST: return cf_fmt("__builtin_va_list %s", inner);
    case K_UNK: case K_COMPLEX: return NULL;
    default: break;
    }
    const char *name = kind_words[t->kind];
    if (t->kind == K_BOOL) name = "_Bool";
    if (is_rec(t) || t->kind == K_ENUM) {
        const CTag *g = t->tag;
        if (g->name) name = cf_fmt("%s %s", kind_words[t->kind], g->name->s);
        else if (g->tydef) name = g->tydef->id->s;
        else if (t->kind == K_ENUM && g->ety) return cf_spell(g->ety, inner);
        else return NULL;
    }
    return cf_fmt("%s%s%s %s", q, t->qual & Q_ATOMIC ? "_Atomic " : "", name, inner);
}

/* An expression read as if it stood at the end of the file; NULL if it means nothing there. */
CEx *cf_value(const char *text) {
    const char *src = u->src;
    size_t n = u->n;
    CTok *t = u->t;
    int nt = u->nt, nerr = u->nerr;
    jmp_buf was;
    CEx *volatile e = NULL;
    memcpy(&was, &fail, sizeof was);
    u->src = text;
    u->n = strlen(text);
    u->t = NULL;
    u->nt = 0;
    if (!setjmp(fail)) {
        lex();
        P = 0;
        if (T[P].kind != CT_EOF) {
            e = expr();
            if (T[P].kind != CT_EOF) e = NULL;
        }
    }
    memcpy(&fail, &was, sizeof was);
    free(u->t);
    u->src = src;
    u->n = n;
    T = u->t = t;
    u->nt = nt;
    u->nerr = nerr;
    return e;
}

/* A C! file keeps the types, names and file table of its headers. Unlike
 * a .c file, it never writes their tokens out again. Give that space back
 * before reading the next file or forking the C workers. */
void cf_drop_tokens(void) {
    free(u->t);
    T = u->t = NULL;
    u->nt = 0;
}

CId *cf_id(const char *s) { return intern(cf_fmt("%s", s), (int)strlen(s)); }
CTy *cf_bytes(int64_t n) { CTy *t = mk(K_ARRAY, B(K_UCHAR)); t->len = n; return t; }

#ifdef __aarch64__
/* GCC's arm_neon.h has a pragma that declares the groups of vectors
 * without putting them in the preprocessed C. clang writes the structs. */
static void arm_group(const char *name, CTy *v, int count) {
    CTag *g = new_tag(K_STRUCT, NULL, 0);
    g->complete = g->sys = 1;
    g->tydef = declare(cf_id(name), S_TYPEDEF, ST_TYPEDEF, tag_type(g), 0);
    CTy *a = mk(K_ARRAY, v);
    a->len = count;
    CField f = { .name = cf_id("val"), .ty = a, .width = -1 };
    PUSH(g->f, g->nf, f);
    g->index = u->ntags;
    PUSH(u->tags, u->ntags, g);
}

/* glibc's math.h declares vector functions even for a file that only uses
 * ordinary arithmetic. gcc knows these NEON types without a typedef. The
 * SVE types have no size and only occur in prototypes here. */
static void arm_types(void) {
    declare(cf_id("__SVFloat32_t"), S_TYPEDEF, ST_TYPEDEF, B(K_UNK), 0);
    declare(cf_id("__SVFloat64_t"), S_TYPEDEF, ST_TYPEDEF, B(K_UNK), 0);
    declare(cf_id("__SVBool_t"), S_TYPEDEF, ST_TYPEDEF, B(K_UNK), 0);
    declare(cf_id("__fp16"), S_TYPEDEF, ST_TYPEDEF, B(K_F16), 0);
    declare(cf_id("__mfp8"), S_TYPEDEF, ST_TYPEDEF, B(K_MFP8), 0);

    if (!u->neon) {
        CTy *f = mk(K_VECTOR, B(K_FLOAT)), *d = mk(K_VECTOR, B(K_DOUBLE));
        f->len = 4;
        d->len = 2;
        declare(cf_id("__Float32x4_t"), S_TYPEDEF, ST_TYPEDEF, f, 0);
        declare(cf_id("__Float64x2_t"), S_TYPEDEF, ST_TYPEDEF, d, 0);
        return;
    }
    static const struct { const char *name; int kind; const char *mode; } types[] = {
        { "Int8", K_SCHAR, "qi" }, { "Int16", K_SHORT, "hi" }, { "Int32", K_INT, "si" }, { "Int64", K_LONG, "di" },
        { "Uint8", K_UCHAR }, { "Uint16", K_USHORT }, { "Uint32", K_UINT }, { "Uint64", K_ULONG },
        { "Float16", K_F16, "hf" }, { "Float32", K_FLOAT, "sf" }, { "Float64", K_DOUBLE, "df" }, { "Bfloat16", K_BF16, "bf" },
        { "Poly8", K_UCHAR }, { "Poly16", K_USHORT }, { "Poly64", K_ULONG }, { "Mfloat8", K_MFP8 }
    };
    declare(cf_id("__Poly128_t"), S_TYPEDEF, ST_TYPEDEF, B(K_UINT128), 0);
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        const char *name = types[i].name;
        CTy *base = B(types[i].kind);
        if (types[i].mode) declare(cf_id(cf_fmt("__builtin_aarch64_simd_%s", types[i].mode)), S_TYPEDEF, ST_TYPEDEF, base, 0);
        if (*name == 'P') declare(cf_id(cf_fmt("__%s_t", name)), S_TYPEDEF, ST_TYPEDEF, base, 0);
        for (int bytes = 8; bytes <= 16; bytes += 8) {
            int lanes = bytes / cf_sizeof(base);
            CTy *v = mk(K_VECTOR, base);
            v->len = lanes;
            declare(cf_id(cf_fmt("__%sx%d_t", name, lanes)), S_TYPEDEF, ST_TYPEDEF, v, 0);
            for (int count = 2; count <= 4; count++)
                arm_group(cf_fmt("%c%sx%dx%d_t", tolower(*name), name + 1, lanes, count), v, count);
        }
    }
}
#endif

CUnit *cf_parse(const char *path, const char *src, size_t n, void (*done)(CUnit *u, CTag *g)) {
    tag_done = done;
    /* one process reads many files: nothing of the last one may be known here, not even half a function an error ended it in */
    memset(ids, 0, sizeof ids);
    nundo = P = stmt_level = walk_arg = nlabels = nflows = 0;
    init_of = NULL;
    cur_fn = NULL;
    cur_decl = NULL;
    cur_outer = NULL;
    cur_member = NULL;
    walk_call = last_value = NULL;
    fn_ret = NULL;
    for (size_t i = 0; i < sizeof kws / sizeof *kws; i++) intern(kws[i].s, (int)strlen(kws[i].s))->kw = kws[i].kw;
    for (int i = 0; i <= K_VALIST; i++) ty_basic[i].kind = (uint8_t)i;
    u = NEW(CUnit);
    u->unsigned_char = CHAR_MIN == 0;
    u->path = path;
    u->src = src;
    u->n = n;
    depth = 0;
    lex();
    P = 0;
    if (setjmp(fail)) return u;
#ifdef __aarch64__
    arm_types();
#endif
    (void)cur_member;
    while (T[P].kind != CT_EOF) {
        if (accept(';')) continue;
        if (kw(KW_asm)) {
            CDecl *d = NEW(CDecl);
            d->t0 = P;
            d->storage = d->fnbody = -1;
            P = skip_group(P + 1);
            accept(';');
            d->t1 = P;
            PUSH(u->decls, u->ndecls, d);
            continue;
        }
        declaration(0);
    }
    for (int i = 0; i < u->ntags; i++) cf_layout(u->tags[i]);
    for (int i = 0; i < u->npasses; i++) {
        CPass *x = &u->passes[i];
        if (arg_only_called(x->callee, x->arg, 0)) { x->fn->raw = 1; continue; }
        x->fn->taken = 1;
        PUSH(x->fn->use_toks, x->fn->nuse, x->tok);
    }
    return u;
}
