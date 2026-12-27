/* cinc.c: C's names in C! files.
 *
 * `include "dom/dom.h";` makes what the header declares known in the file
 * that says it. The header goes through the C preprocessor and cfront.c, as
 * for a C file, and what the C! file uses of it is translated: types, enums,
 * functions, variables, and #defines that are a value. Nothing is copied: the
 * C that the file's functions become has the same #include, so layouts,
 * inline functions and macros are the C compiler's own business.
 *
 * Structs of C's are StructDecls that belong to no schema. One name is one
 * type in the whole program, whichever file included it. */
#include "cfront.h"
#include "cfiles.h"
#include "cinc.h"
#include <ctype.h>

static Loc nowhere;

/* ---------- files ---------- */
CInc *cinc_at(Program *p, Loc at) {
    for (int i = 0; at.file && i < p->nincs; i++)
        if (p->incs[i]->file == at.file || !strcmp(p->incs[i]->file, at.file)) return p->incs[i];
    return NULL;
}

CInc *cinc_add(Program *p, const char *file) {
    Loc at = { .file = file };
    CInc *c = cinc_at(p, at);
    if (c) return c;
    c = xalloc(sizeof *c);
    c->file = c->path = file;
    PUSH(p->incs, p->nincs, c);
    return c;
}

const char *cinc_short(const char *name) { const char *c = strrchr(name, ':'); return c ? c + 1 : name; }

/* ---------- types ---------- */
static const char *key_of(const CTag *g, const char *(*file)(int)) {
    if (g->name) return xfmt("%s %s", g->kind == K_STRUCT ? "struct" : "union", g->name->s);
    if (g->tydef) return xstrdup(g->tydef->id->s);
    return xfmt("a %s without a name (%s:%d)", g->kind == K_STRUCT ? "struct" : "union", file(g->file), g->line);
}
static const CUnit *unit;       /* the one whose types are looked at */
static const char *file_of(int i) { return i < unit->nfiles ? unit->files[i] : "?"; }

const char *cinc_spell(StructDecl *sd) { return sd->c_key && strncmp(sd->c_key, "a ", 2) ? sd->c_key : NULL; }

static StructDecl *struct_of(Program *p, const CTag *g) {
    const char *key = key_of(g, file_of);
    StructDecl *sd = nmap_get(&p->ctags, key);
    if (sd && !g->complete) return sd;
    if (sd) diag(sd->loc, "C has a %s of its own, with all that is in it: use that one, or have the header only name it", key);
    if ((sd = nmap_get(&p->ctypes, key))) return sd;
    sd = xalloc(sizeof *sd);
    sd->name = g->name ? xstrdup(g->name->s) : key;
    sd->c_key = key;
    sd->index = -1;
    sd->laid = 1;
    sd->size = sd->used = sd->align = 1;
    nmap_put(&p->ctypes, key, sd);
    return sd;
}

/* A vector is a struct without members: it can be held, copied and passed, and what to do with it C's functions say.
 * `name`: the typedef's; without one it is spelled out. */
static StructDecl *vector_of(Program *p, const CTy *t, const char *name) {
    const char *is = xfmt("%lld %d", (long long)cf_sizeof((CTy *)t), t->base->kind == K_LLONG ? K_LONG : t->base->kind == K_ULLONG ? K_ULONG : t->base->kind);
    const char *key = name ? name : cf_spell((CTy *)t, "");
    StructDecl *sd = key ? nmap_get(&p->ctypes, xfmt("vector %s", key)) : NULL;
    if (sd || !key) return sd;
    sd = xalloc(sizeof *sd);
    sd->name = sd->c_key = xstrdup(key);
    sd->vector = is;
    sd->index = -1;
    sd->laid = 1;
    sd->size = sd->used = cf_sizeof((CTy *)t);
    sd->align = cf_alignof((CTy *)t);
    nmap_put(&p->ctypes, xfmt("vector %s", key), sd);
    return sd;
}

static int kind_of(const CTy *t) {
    switch (t->kind) {
    case K_VOID: return TY_VOID;
    case K_BOOL: return TY_BOOL;
    case K_CHAR: case K_UCHAR: return TY_BYTE;
    case K_SCHAR: return TY_SBYTE;
    case K_SHORT: return TY_SHORT;
    case K_USHORT: return TY_USHORT;
    case K_INT: return TY_INT;
    case K_UINT: return TY_UINT;
    case K_LONG: case K_LLONG: return TY_LONG;
    case K_ULONG: case K_ULLONG: return TY_ULONG;
    case K_FLOAT: return TY_FLOAT;
    case K_DOUBLE: return TY_DOUBLE;
    case K_ENUM: {      /* its constants are ints, whatever the compiler keeps it in */
        int k = t->tag && t->tag->ety ? kind_of(t->tag->ety) : TY_INT;
        return k == TY_UINT ? TY_INT : k;
    }
    default: return TY_COTHER;
    }
}

static Type *type_of(Program *p, const CTy *t) {
    Type *r = xalloc(sizeof *r);
    r->c = t;
    switch (t->kind) {
    case K_PTR: {
        Type *to = type_of(p, t->base);
        if (to->kind == TY_CFUNC && to->bare) { to->bare = 0; return to; }
        r->kind = TY_PTR;
        r->elem = to->kind == TY_COTHER ? ty_prim(TY_VOID) : to;
        r->readonly = (t->base->qual & Q_CONST) != 0;
        return r;
    }
    case K_ARRAY:
        r->elem = type_of(p, t->base);
        if (r->elem->kind == TY_COTHER) { r->kind = TY_COTHER; return r; }
        r->kind = t->len > 0 && t->len <= INT32_MAX ? TY_ARRAY : TY_PTR;
        r->count = r->kind == TY_ARRAY ? (int)t->len : 0;
        return r;
    case K_FUNC:
        r->kind = TY_CFUNC;
        r->bare = 1;
        r->elem = type_of(p, t->base);
        r->variadic = t->vararg || t->oldstyle;
        for (int i = 0; i < t->nparams; i++) { Type *a = type_of(p, t->params[i]); PUSH(r->params, r->nparams, a); }
        return r;
    case K_STRUCT: case K_UNION:
        r->kind = TY_STRUCT;
        r->sd = struct_of(p, t->tag);
        return r;
    case K_VECTOR:
        r->sd = vector_of(p, t, NULL);
        r->kind = r->sd ? TY_STRUCT : TY_COTHER;
        return r;
    default:
        r->kind = kind_of(t);
        return r;
    }
}

int cinc_same(Type *t, const void *cty) {
    const CTy *c = cty;
    if (c->qual & Q_ATOMIC) return 0;
    switch (c->kind) {
    case K_PTR:
        if (t->kind == TY_CFUNC) return c->base->kind == K_FUNC;
        return t->kind == TY_PTR && (c->base->kind == K_VOID ? t->elem->kind == TY_VOID : cinc_same(t->elem, c->base));
    case K_ARRAY: return t->kind == TY_ARRAY && t->count == c->len && cinc_same(t->elem, c->base);
    case K_STRUCT: case K_UNION: return t->kind == TY_STRUCT && t->sd->c_key;       /* or C! has given the name its struct */
    case K_CHAR: case K_LLONG: case K_ULLONG: case K_ENUM: case K_BOOL: return 0;
    case K_VECTOR: return t->kind == TY_STRUCT && t->sd->vector;
    case K_LDOUBLE: case K_COMPLEX: case K_INT128: case K_UINT128: case K_F16: case K_BF16: case K_F128: case K_MFP8: case K_VALIST: return t->kind == TY_COTHER;
    default: return t->kind == kind_of(c);
    }
}

/* f->c is a CSym, or the type of the pointer it is called through */
static const CTy *fn_type(const Func *f, int through) {
    if (!f->c) return NULL;
    const CTy *t = through ? f->c : ((const CSym *)f->c)->ty;
    return t->kind == K_PTR ? t->base : t;
}
int cinc_result_same(const Func *f) { const CTy *t = fn_type(f, f->through); return !t || f->ret->kind == TY_VOID || cinc_same(f->ret, t->base); }
int cinc_param_same(const Func *f, int i) { const CTy *t = fn_type(f, f->through); return !t || i >= t->nparams || cinc_same(f->params[i]->type, t->params[i]); }

static int how_of(Type *t, const CTy *c) {
    if (c->kind == K_ARRAY && t->kind == TY_PTR) return CH_FIRST;
    if (c->qual & (Q_ATOMIC | Q_VOLATILE)) return CH_RAW;
    return t->kind == TY_COTHER || cinc_same(t, c) ? CH_SAME : CH_CAST;
}

static void members(Program *p, StructDecl *sd, const CTag *g, int64_t base) {
    for (int i = 0; i < g->nf; i++) {
        const CField *c = &g->f[i];
        if (!c->name) {
            if (c->width < 0 && c->ty->tag && (c->ty->kind == K_STRUCT || c->ty->kind == K_UNION)) members(p, sd, c->ty->tag, base + c->off);
            continue;
        }
        Field *f = xalloc(sizeof *f);
        f->name = xstrdup(c->name->s);
        f->type = type_of(p, c->ty);
        f->slot = -1;
        f->at = base + c->off;
        f->how = c->width >= 0 ? CH_RAW : how_of(f->type, c->ty);
        f->fixed = (c->ty->qual & Q_CONST) != 0;
        PUSH(sd->fields, sd->nfields, f);
    }
}

int cinc_open(Program *p, Loc at, StructDecl *sd) {
    if (sd->vector) return 1;
    CInc *inc = cinc_at(p, at);
    const CTag *g = inc ? nmap_get(&inc->types, sd->c_key) : NULL;
    if (!g) {
        diag(at, "what is in a %s is not known here: include the header that says it", sd->name);
        return 0;
    }
    if (sd->c) {
        const CTag *was = sd->c;
        if (was != g && (was->nf != g->nf || was->size != g->size)) { diag(at, "%s is one thing here and another in another C! file that includes C headers", sd->c_key); return 0; }
        return 1;
    }
    unit = inc->unit;
    sd->c = g;
    sd->size = sd->used = g->size;
    sd->align = g->align;
    members(p, sd, g, 0);
    return 1;
}

/* ---------- names ---------- */
static Func *func_of(Program *p, const CSym *s, const char *name) {
    Func *f = xalloc(sizeof *f);
    Type *t = type_of(p, s->ty);
    f->name = name;
    f->index = -1;
    f->c = s;
    f->ret = t->elem;
    f->is_extern = f->is_unsafe = 1;
    f->variadic = t->variadic;
    for (int i = 0; i < t->nparams; i++) {
        Var *v = xalloc(sizeof *v);
        v->name = xfmt("%d", i + 1);
        v->type = t->params[i];
        PUSH(f->params, f->nparams, v);
    }
    return f;
}

static CName *other(CName *n, const char *why) { n->kind = CN_OTHER; n->why = why; return n; }

static void variable(Program *p, CName *n, const CTy *t) {
    n->kind = CN_VAR;
    n->type = type_of(p, t);
    n->how = how_of(n->type, t);
    while (t->kind == K_ARRAY) t = t->base;
    n->readonly = (t->qual & Q_CONST) != 0;
    n->lvalue = n->how != CH_FIRST;
}

static CName *symbol(Program *p, CInc *inc, CName *n, CSym *s) {
    switch (s->kind) {
    case S_TYPEDEF:
        n->kind = CN_TYPE;
        n->type = type_of(p, s->ty);
        n->type->name = n->name;
        if (s->ty->kind == K_VECTOR) n->type->sd = vector_of(p, s->ty, n->name);
        return n;
    case S_ENUMC:
        n->kind = CN_INT;
        n->i = s->val;
        n->type = ty_prim(s->val == (int32_t)s->val ? TY_INT : TY_LONG);
        return n;
    case S_FUNC:
        n->kind = CN_FUNC;
        n->fn = func_of(p, s, n->name);
        nmap_put(&inc->protos, n->name, s);
        return n;
    case S_VAR: variable(p, n, s->ty); return n;
    }
    return other(n, "nothing that C! knows");
}

/* `#define NAME text`, for what text is once everything in it is expanded */
static CName *macro(Program *p, CInc *inc, CName *n, const char *text) {
    while (*text == ' ') text++;
    if (!*text) return other(n, "a macro that stands for nothing");
    if (!strcmp(text, n->name)) { n->kind = CN_MACRO; return n; }
    if (*text == '{') { n->kind = CN_BRACES; return n; }
    CEx *e = cf_value(text);
    if (!e || !e->ty || e->ty->kind == K_UNK) return other(n, "a macro that is not a value");
    if (e->kind == X_ID && e->sym && e->sym->kind == S_FUNC) return symbol(p, inc, n, e->sym);
    CTy *t = e->ty;
    if (e->isconst && t->kind >= K_BOOL && t->kind <= K_ENUM && kind_of(t) != TY_COTHER) {
        n->kind = CN_INT;
        n->i = e->iv;
        n->type = ty_prim(kind_of(t) == TY_BOOL || kind_of(t) == TY_BYTE ? TY_INT : kind_of(t));
        return n;
    }
    if (e->isconst && (t->kind == K_FLOAT || t->kind == K_DOUBLE)) {
        n->kind = CN_REAL;
        n->f = e->fv;
        n->type = ty_prim(kind_of(t));
        return n;
    }
    if (t->kind == K_FUNC || t->kind == K_VOID) return other(n, "a macro that is not a value");
    variable(p, n, t);
    n->kind = CN_EXPR;
    if (t->kind == K_ARRAY) {           /* text, mostly */
        Type *first = xalloc(sizeof *first);
        first->kind = TY_PTR;
        first->elem = type_of(p, t->base);
        first->readonly = 1;
        n->type = first;
        n->how = CH_FIRST;
    }
    n->lvalue = n->how != CH_FIRST && (e->kind == X_ID || e->kind == X_DEREF || e->kind == X_ARROW || e->kind == X_DOT || e->kind == X_INDEX);
    return n;
}

CName *cinc_name(Program *p, Loc at, const char *name) {
    CInc *inc = p->nincs ? cinc_at(p, at) : NULL;
    return inc ? nmap_get(&inc->names, name) : NULL;
}

int cinc_type(Program *p, Type *t) {
    CName *n = cinc_name(p, t->loc, t->name);
    if (!n || n->kind != CN_TYPE) {
        CInc *inc = p->nincs ? cinc_at(p, t->loc) : NULL;
        Type *tag = inc ? nmap_get(&inc->names, xfmt("struct %s", t->name)) : NULL;     /* `struct T` without a typedef */
        if (!tag) return 0;
        t->kind = tag->kind;
        t->sd = tag->sd;
        t->elem = tag->elem;
        return 1;
    }
    Loc loc = t->loc;
    *t = *n->type;
    t->loc = loc;
    return 1;
}

/* ---------- reading the headers ---------- */
#define NAMES "cbang_names_follow"
#define NAME "cbang_name "

static char *question(const CInc *c) {
    Buf b = { 0 };
    buf_puts(&b, "");
    for (int i = 0; i < c->nheaders; i++) buf_printf(&b, "# %d \"%s\"\n#include \"%s\"\n", c->lines[i], c->path, c->headers[i]);
    buf_puts(&b, NAMES "\n");
    for (int i = 0; i < c->nwords; i++) buf_printf(&b, "#ifdef %s\n" NAME "\"%s\" %s ;\n#endif\n", c->words[i], c->words[i], c->words[i]);
    for (int i = 0; i < c->nwords; i++) {
        const char *call = nmap_get(&c->calls, c->words[i]);
        if (call) buf_printf(&b, "#ifdef %s\n" NAME "\"%s(\" %s%s ;\n#endif\n", c->words[i], c->words[i], c->words[i], call);
    }
    return b.p;
}

static int answer(Program *p, CInc *c, char *text) {
    char *names = strstr(text, "\n" NAMES);
    if (!names) { diag(nowhere, "%s: the C preprocessor lost its place (this is a cbang bug)", c->path); return -1; }
    *names = 0;
    c->unit = unit = cf_parse(c->path, text, (size_t)(names - text), NULL);
    if (unit->nerr) { diag(nowhere, "%s\n(cbang could not read what %s includes)", unit->err, c->path); return -1; }
    for (int i = 0; i < unit->ntags; i++)
        if (unit->tags[i]->kind != K_ENUM && !unit->tags[i]->depth) nmap_put(&c->types, key_of(unit->tags[i], file_of), unit->tags[i]);

    /* `cbang_name "X" what X is;` line markers may stand in between */
    NameMap macros = { 0 };
    for (char *s = names + strlen(NAMES) + 1; (s = strstr(s, "\n" NAME));) {
        s += strlen(NAME) + 1;
        char *q = strchr(s + 1, '"'), *end = strstr(q, "\n" NAME);
        if (!end) end = q + strlen(q);
        const char *name = xstrndup(s + 1, (size_t)(q - s - 1));
        Buf what = { 0 };
        buf_puts(&what, "");
        for (char *l = q + 1; l < end;) {
            char *eol = memchr(l, '\n', (size_t)(end - l));
            if (!eol) eol = end;
            if (*l != '#') { buf_putn(&what, l, (size_t)(eol - l)); buf_puts(&what, " "); }
            l = eol + 1;
        }
        while (what.n && (what.p[what.n - 1] == ' ' || what.p[what.n - 1] == '\n')) what.p[--what.n] = 0;
        if (what.n && what.p[what.n - 1] == ';') what.p[--what.n] = 0;
        while (what.n && what.p[what.n - 1] == ' ') what.p[--what.n] = 0;
        nmap_put(&macros, name, what.p);
        s = end;
        if (!*s) break;
    }
    for (int i = 0; i < c->nwords; i++) {
        const char *w = c->words[i];
        CId *id = cf_id(w);
        CSym *s = id->sym && !id->sym->depth ? id->sym : NULL;
        char *m = nmap_get(&macros, w);
        if (id->tag && !id->tag->depth && id->tag->kind != K_ENUM && !(s && s->kind == S_TYPEDEF)) {
            CTy t = { .kind = (uint8_t)id->tag->kind, .tag = id->tag };
            nmap_put(&c->names, xfmt("struct %s", w), type_of(p, &t));
        }
        if (!s && !m) continue;
        CName *n = xalloc(sizeof *n);
        n->name = w;
        if (m) while (*m == ' ') m++;
        n = s && (!m || !strcmp(m, w)) ? symbol(p, c, n, s) : macro(p, c, n, m);
        if (n->kind == CN_MACRO && (m = nmap_get(&macros, xfmt("%s(", w)))) {
            CEx *e = cf_value(m);
            if (e && e->kind == X_CAST && e->ty && e->ty->kind != K_UNK && e->ty->kind != K_VOID) n->gives = type_of(p, e->ty);
        }
        nmap_put(&c->names, w, n);
    }
    nmap_clear(&macros);
    cf_drop_tokens();
    return 0;
}

/* `struct T;` in a header and `struct T { ... }` in a C! file that includes it are one type */
static void ours(Program *p, CInc *c, const char *text) {
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i];
        if (cinc_at(p, sd->loc) != c) continue;
        const char *key = xfmt("struct %s", cinc_short(sd->name));
        size_t n = strlen(key);
        const char *s = text;
        while ((s = strstr(s, key)) && (isalnum((unsigned char)s[n]) || s[n] == '_' || (s > text && (isalnum((unsigned char)s[-1]) || s[-1] == '_')))) s += n;
        if (!s) continue;
        StructDecl *other = nmap_get(&p->ctags, key);
        if (other) { diag(sd->loc, "C knows one %s, and %s is one already", key, other->name); continue; }
        nmap_put(&p->ctags, key, sd);
        sd->c_name = xstrdup(cinc_short(sd->name));
        sd->pointed = 1;
    }
}

int cinc_read(Program *p, const char *changeable, const char *bin, CfBuild *b, int jobs) {
    int n = 0;
    CInc **with = xalloc(sizeof *with * (size_t)(p->nincs + 1));
    const char **paths = xalloc(sizeof *paths * (size_t)(p->nincs + 1));
    char **texts = xalloc(sizeof *texts * (size_t)(p->nincs + 1));
    for (int i = 0; i < p->nincs; i++) {
        CInc *c = p->incs[i];
        size_t dir = strlen(changeable);
        if (!strncmp(c->file, changeable, dir) && c->file[dir] == '/') c->path = c->file + dir + 1;
        if (!c->nheaders) continue;
        with[n] = c;
        paths[n] = c->path;
        texts[n++] = question(c);
    }
    if (n && cfb_names(b, bin, n, paths, texts, jobs)) return -1;
    for (int i = 0; i < n; i++) ours(p, with[i], texts[i]);
    for (int i = 0; i < n; i++) if (answer(p, with[i], texts[i])) return -1;
    return 0;
}

/* ---------- functions that C calls ---------- */
static const CSym *proto_of(Program *p, Func *f) {
    CInc *inc = cinc_at(p, f->loc);
    return inc ? nmap_get(&inc->protos, cinc_short(f->name)) : NULL;
}

static const char *shown(const CSym *s) {
    const char *t = cf_spell(s->ty, s->id->s);
    return t ? t : s->id->s;
}

static int fits(Type *t, Type *c) {         /* one bit pattern, one meaning */
    if (t->kind != c->kind) return 0;
    switch (t->kind) {
    case TY_PTR: return t->readonly == c->readonly && fits(t->elem, c->elem);
    case TY_ARRAY: return t->count == c->count && fits(t->elem, c->elem);
    case TY_STRUCT: case TY_HANDLE: return t->sd == c->sd;
    case TY_CFUNC:
        if (!fits(t->elem, c->elem) || t->nparams != c->nparams || t->variadic != c->variadic) return 0;
        for (int i = 0; i < t->nparams; i++) if (!fits(t->params[i], c->params[i])) return 0;
        return 1;
    default: return 1;
    }
}

/* Do f's parameters from i on fit C's from k on? A view is a pointer and a length (one of bytes also a `void *` with one), or C's text, `const char *`, by itself. */
static int params_fit(Func *f, int i, const Type *c, const CTy *ct, int k) {
    if (i == f->nparams) return k == c->nparams;
    Var *v = f->params[i];
    Type *t = v->type, *to = k < c->nparams ? c->params[k] : NULL;
    if (!to) return 0;
    v->is_text = 0;
    if (t->kind != TY_SLICE) return fits(t, to) && params_fit(f, i + 1, c, ct, k + 1);
    int bytes = to->kind == TY_PTR && to->elem->kind == TY_VOID && t->elem->kind == TY_BYTE && !t->one;     /* `const void *data, size_t n` */
    if (to->kind != TY_PTR || (!bytes && !fits(t->elem, to->elem)) || (!t->readonly && to->readonly)) return 0;
    if (t->one) return params_fit(f, i + 1, c, ct, k + 1);
    Type *n = k + 1 < c->nparams ? c->params[k + 1] : NULL;
    if (n && (n->kind == TY_INT || n->kind == TY_UINT || n->kind == TY_LONG || n->kind == TY_ULONG) && params_fit(f, i + 1, c, ct, k + 2)) return 1;
    const CTy *text = ct->params[k];
    if (text->kind != K_PTR || text->base->kind != K_CHAR || !(text->base->qual & Q_CONST) || !params_fit(f, i + 1, c, ct, k + 1)) return 0;
    return v->is_text = 1;
}

void cinc_export(Program *p, Func *f) {
    const CSym *s = proto_of(p, f);
    int ordinary = !f->is_unsafe;
    for (int i = 0; i < f->nparams; i++) {
        Type *t = f->params[i]->type;
        if (t->kind == TY_HANDLE || t->kind == TY_ERR || t->kind == TY_ARRAY) diag(f->params[i]->loc, "C has no %s to pass", type_str(t));
    }
    if (f->ret->kind == TY_HANDLE || f->ret->kind == TY_ERR) diag(f->loc, "C has no %s to take", type_str(f->ret));
    if (ordinary && f->ret->kind != TY_VOID && !f->otherwise) diag(f->loc, "%s can fail, and C knows no Errors: say what it gets then, as in `else false {`", f->name);
    if (!ordinary && f->otherwise) diag(f->otherwise->loc, "an unsafe function cannot fail, so there is nothing for `else` to stand in for");
    if (f->ret->kind == TY_VOID && f->otherwise) diag(f->otherwise->loc, "%s returns nothing", f->name);
    if (!ordinary && f->budget_expr) diag(f->loc, "unsafe code spends no budget");
    if (!s) return;
    f->c = s;
    unit = cinc_at(p, f->loc)->unit;
    if (s->body || s->inl) { diag(f->loc, "%s is written in the header already", s->id->s); return; }
    Type *c = type_of(p, s->ty);
    int ok = !c->variadic && fits(f->ret, c->elem) && params_fit(f, 0, c, s->ty, 0);
    if (c->variadic && s->ty->vararg) diag(f->loc, "%s takes `...`, which a C! function cannot", s->id->s);
    else if (!ok) diag(f->loc, "%s is not what C has been told: `%s`", f->name, shown(s));
}

/* `const char *a0, size_t a1`: for one that a header declares its own types, so that both say the same */
char *cinc_params(Program *p, Func *f, const char **names, const char **ret) {
    (void)p;
    const CSym *s = f->c;
    Buf b = { 0 };
    buf_puts(&b, "");
    int n = 0;
    for (int i = 0; s && i < s->ty->nparams; i++) {
        char *one = cf_spell(s->ty->params[i], names[n]);
        if (!one) { diag(f->loc, "a parameter of %s has a type without a name", s->id->s); return b.p; }
        buf_printf(&b, "%s%s", n++ ? ", " : "", one);
    }
    if (!n) buf_puts(&b, "void");
    const char *r = s ? cf_spell(s->ty->base, "") : NULL;
    *ret = r ? r : "void";
    return b.p;
}
