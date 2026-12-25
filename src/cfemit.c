/* cfemit.c: writes a C file that cfront.c has read out again, as two files.
 * The code: the same tokens, with variables that are program memory declared
 * instead of defined, and functions whose address is wanted named by their
 * stub. The memory: those variables and nothing but what they need. */
#include "cfront.h"

static CUnit *u;
static const CEmit *o;
static CTok *T;

/* ---------- edits ---------- */
static const char *join(const char *a, const char *b) { return a ? cf_fmt("%s%s", a, b) : b; }
static char *cat(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    char *p = cf_alloc(n + m + 1);
    memcpy(p, a, n);
    memcpy(p + n, b, m + 1);
    return p;
}
static void before(int t, const char *s) { T[t].pre = T[t].pre ? cat(s, T[t].pre) : s; }
static void after(int t, const char *s) { T[t].post = T[t].post ? cat(T[t].post, s) : s; }
static void instead(int t, const char *s) { T[t].as = s; }
static void drop(int a, int b) { for (int i = a; i < b; i++) T[i].gone = 1; }
static void clear_edits(void) {
    for (int i = 0; i < u->nt; i++) { T[i].gone = 0; T[i].pre = T[i].post = T[i].as = NULL; T[i].jump = 0; }
}

/* the tokens [a, b) as they are now, with what lies between them */
static void put(Buf *b, int from, int to, int first_gap) {
    for (int i = from; i < to; i++) {
        const char *gap = i ? T[i - 1].p + T[i - 1].n : u->src;
        if (i > from || first_gap) buf_putn(b, gap, (size_t)(T[i].p - gap));
        if (T[i].gone) continue;
        if (T[i].pre) buf_puts(b, T[i].pre);
        if (T[i].as) buf_puts(b, T[i].as);
        else buf_putn(b, T[i].p, (size_t)T[i].n);
        if (T[i].post) buf_puts(b, T[i].post);
    }
}

/* ---------- names for the linker ---------- */
static const char *link_part(const char *s) {
    char *p = cf_alloc(strlen(s) * 3 + 1), *q = p;
    for (; *s; s++) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '.') *q++ = *s;
        else if (*s == '/') *q++ = '.';
        else q += sprintf(q, "$%02x", (unsigned char)*s);
    }
    return p;
}

const char *cf_stub_link(CUnit *unit, const CEmit *opt, CSym *f) {
    (void)unit;
    if (f->st == ST_STATIC) return cf_fmt("cbs.%s.%s", link_part(opt->unit), f->id->s);
    return cf_fmt("cbs.%s", f->id->s);
}

/* ---------- which variable is what ---------- */
static int has_qual(const CTy *t, int q) { while (t->kind == K_ARRAY) t = t->base; return (t->qual & q) != 0; }

static void classify(CSym *s) {
    CVar *v = cf_alloc(sizeof *v);
    s->var = v;
    v->constant = !s->thread && !has_qual(s->ty, Q_VOLATILE | Q_ATOMIC) &&
                  (has_qual(s->ty, Q_CONST) || (s->st == ST_STATIC && !(s->uses & (U_WRITE | U_ADDRW))));
    int known_by = s->ty->kind == K_ARRAY ? s->uses & U_CMP : s->uses & (U_ADDR | U_CMP);
    v->cls = s->label_addr ? V_CODE : !v->constant ? V_MEM : known_by ? V_CONST : V_CODE;
    if (s->st != ST_STATIC) { v->link = s->id->s; return; }
    if (!s->depth) { v->link = cf_fmt("cbv.%s.%s", link_part(o->unit), s->id->s); return; }
    const char *n = s->nth ? cf_fmt("%s.%d", s->id->s, s->nth) : s->id->s;
    v->link = cf_fmt("cbv.%s.%s.%s", link_part(o->unit), s->fn->id->s, n);
    v->name = cf_fmt("cbl_%s_%s_%d", s->fn->id->s, s->id->s, s->nth);
}

static int ours(const CSym *s) { return s->kind == S_VAR && s->defined && !s->sys && !s->weak && !s->asmname; }

void cf_classify(CUnit *unit, const CEmit *opt) {
    u = unit;
    o = opt;
    T = u->t;
    for (int i = 0; i < u->nvars; i++) if (ours(u->vars[i])) classify(u->vars[i]);
    /* one declaration is moved whole: `static int a, b[] = { 1 };` */
    for (int again = 1; again;) {
        again = 0;
        for (int i = 0; i < u->nvars; i++) {
            CSym *s = u->vars[i];
            if (!s->var || s->var->cls == V_CODE) continue;
            for (int k = 0; k < s->ndefs; k++) {
                CDecl *d = s->defs[k].decl;
                for (int j = 0; j < d->nsyms; j++) {
                    CSym *x = d->syms[j];
                    if (x->kind != S_VAR || !x->var || x->var->cls != V_CODE || x->label_addr) continue;
                    x->var->cls = V_CONST;
                    again = 1;
                }
            }
        }
    }
}

/* ---------- edits for both ---------- */
static int first_word(int t, int end, const char *w) {
    for (; t < end; t++) if (T[t].kind == CT_ID && !strcmp(T[t].id->s, w)) return t;
    return -1;
}

static int wants_stub(const CSym *f) { return f->taken && !f->sys && !f->asmname; }

static const char *stub_decl(CSym *f) {
    return cf_fmt(" extern __typeof__(%s) cbs_%s __asm__(\"%s\") __attribute__((visibility(\"default\")%s));", f->id->s, f->id->s, cf_stub_link(u, o, f), f->weak ? ", weak" : "");
}

static char *text(int a, int b) {
    Buf s = { 0 };
    buf_puts(&s, "");
    put(&s, a, b, 0);
    return s.p;
}

static void edit_common(void) {
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (!wants_stub(f)) continue;
        for (int k = 0; k < f->nuse; k++) instead(f->use_toks[k], cf_fmt("cbs_%s", f->id->s));
    }
    for (int i = 0; i < u->nvars; i++) {
        CSym *s = u->vars[i];
        if (!s->var || !s->var->name || s->var->cls == V_CODE) continue;
        for (int k = 0; k < s->nuse; k++) instead(s->use_toks[k], s->var->name);
        for (int k = 0; k < s->ndefs; k++) {
            int t = first_word(s->defs[k].d0, s->defs[k].d1, s->id->s);
            if (t >= 0) instead(t, s->var->name);
        }
    }
}

/* declares the stubs right behind each function's first declaration */
static void edit_stub_decls(void) {
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (!wants_stub(f)) continue;
        if (f->decl->fnbody >= 0) before(f->decl->t0, cat(cat(text(f->decl->t0, f->decl->fnbody), ";"), stub_decl(f)));
        else after(f->decl->t1 - 1, stub_decl(f));
    }
}

static void moved_declarator(CSym *s, const CDef *f, int define) {
    int t = f->d1 - 1;
    const char *label = s->st == ST_STATIC ? cf_fmt(" __asm__(\"%s\") __attribute__((visibility(\"default\")))", s->var->link) : " __attribute__((visibility(\"default\")))";
    after(t, label);
    if (define) return;
    if (f->i0 >= 0) drop(f->i0 - 1, f->i1);
    /* the length its initialiser gave it */
    if (s->ty->kind == K_ARRAY && s->ty->len >= 0)
        for (int i = f->d0; i + 1 < f->d1; i++)
            if (T[i].kind == CT_P && T[i].op == '[' && T[i + 1].kind == CT_P && T[i + 1].op == ']') { after(i, cf_fmt("%lld", (long long)s->ty->len)); break; }
}

static int moved(const CDecl *d) {
    for (int j = 0; j < d->nsyms; j++) if (d->syms[j]->kind == S_VAR && d->syms[j]->var && d->syms[j]->var->cls != V_CODE) return 1;
    return 0;
}

static void edit_decl(CDecl *d, int define, CSym *only) {
    if (d->storage >= 0) { if (!strcmp(T[d->storage].id->s, "static")) instead(d->storage, define ? "" : "extern"); }
    else if (!define) before(d->spec0, "extern ");
    for (int j = 0; j < d->nsyms; j++) {
        CSym *s = d->syms[j];
        if (s->kind != S_VAR || !s->var) continue;
        int seen = 0;
        for (int i = 0; i < j; i++) if (d->syms[i] == s) seen = 1;
        if (seen) continue;
        for (int k = 0; k < s->ndefs; k++) if (s->defs[k].decl == d) moved_declarator(s, &s->defs[k], define);
    }
    (void)only;
}

/* ---------- the code ---------- */
static void mark(Buf *b, int t) { buf_printf(b, "\n# %d \"%s\"%s\n", T[t].line, u->files[T[t].file], T[t].sys ? " 3" : ""); }

/* `outside` names the program declares itself, though a library has them */
static int is_outside(const CDecl *d) {
    for (int j = 0; j < d->nsyms; j++) {
        CSym *s = d->syms[j];
        if (!s->defined && (s->kind == S_VAR || s->kind == S_FUNC) && (s->weak || (o->outside && o->outside(s->id->s)))) return 1;
    }
    return 0;
}

static void own_stubs(Buf *b) {
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (!f->defined || f->sys || f->asmname || (f->st == ST_STATIC ? !f->taken : f->inl && !f->alias)) continue;
        const char *s = cf_stub_link(u, o, f), *bind = f->st == ST_STATIC || !f->weak ? ".globl" : ".weak";
        if (f->alias) {
            CSym *to = NULL;
            for (int k = 0; k < u->nfuncs; k++) if (u->funcs[k]->id == f->alias) to = u->funcs[k];
            if (to && to->taken) { buf_printf(b, "__asm__(\"%s %s\\n.set %s, %s\");\n", bind, s, s, cf_stub_link(u, o, to)); continue; }
        }
        buf_printf(b, "void *cbt_%s __asm__(\"%s.t\") __attribute__((used%s)) = (void *)%s;\n", f->id->s, s, f->weak ? ", weak" : "", f->id->s);
        buf_printf(b, "__asm__(\".pushsection .text.cbs,\\\"ax\\\",@progbits\\n.p2align 4\\n%s %s\\n.type %s,@function\\n%s: jmp *%s.t(%%rip)\\n.popsection\");\n", bind, s, s, s, s);
    }
}

char *cf_code(CUnit *unit, const CEmit *opt) {
    u = unit;
    o = opt;
    T = u->t;
    clear_edits();
    edit_common();
    for (int i = 0; i < u->nvars; i++) {
        CSym *s = u->vars[i];
        for (int k = 0; s->var && k < s->ndefs; k++) {
            CDecl *d = s->defs[k].decl;
            if (d->need == -1 || !moved(d)) continue;
            d->need = -1;
            edit_decl(d, 0, NULL);
        }
    }
    for (int i = 0; i < u->nvars; i++) for (int k = 0; k < u->vars[i]->ndefs; k++) u->vars[i]->defs[k].decl->need = 0;
    edit_stub_decls();
    /* what the program declares is in the same library as what uses it, and is reached directly */
    Buf b = { 0 };
    buf_puts(&b, "");
    int at = 0, hidden = 0;
    for (int i = 0; i < u->ndecls; i++) {
        CDecl *d = u->decls[i];
        int want = !T[d->t0].sys && !is_outside(d);
        if (want == hidden) continue;
        put(&b, at, d->t0, 1);
        const char *gap = d->t0 ? T[d->t0 - 1].p + T[d->t0 - 1].n : u->src;
        buf_putn(&b, gap, (size_t)(T[d->t0].p - gap));     /* pragmas, mostly */
        buf_puts(&b, want ? "\n#pragma GCC visibility push(hidden)" : "\n#pragma GCC visibility pop");
        mark(&b, d->t0);
        put(&b, d->t0, d->t0 + 1, 0);
        at = d->t0 + 1;
        hidden = want;
    }
    put(&b, at, u->nt, 1);
    if (hidden) buf_puts(&b, "\n#pragma GCC visibility pop\n");
    if (o->own_stubs) own_stubs(&b);
    return b.p;
}

/* ---------- the memory ---------- */
static CDecl **need;
static int nneed;

static void want(CDecl *d);
static void want_tag(CTag *g) { if (g->decl) want(g->decl); }
static void want_sym(CSym *s) {
    if (!s->decl) return;
    want(s->decl);
    if (s->kind == S_VAR) for (int k = 0; k < s->ndefs; k++) want(s->defs[k].decl);
}
static void want(CDecl *d) {
    if (d->need) return;
    d->need = 1;
    PUSH(need, nneed, d);
    int nr = d->fnbody >= 0 ? d->nrefs_head : d->nrefs, ng = d->fnbody >= 0 ? d->ntrefs_head : d->ntrefs;
    for (int i = 0; i < nr; i++) want_sym(d->refs[i]);
    for (int i = 0; i < ng; i++) want_tag(d->trefs[i]);
}
static int cmp_decl(const void *a, const void *b) { return (*(CDecl *const *)a)->t0 - (*(CDecl *const *)b)->t0; }

char *cf_memory(CUnit *unit, const CEmit *opt) {
    u = unit;
    o = opt;
    T = u->t;
    need = NULL;
    nneed = 0;
    int any = 0;
    for (int i = 0; i < u->nvars; i++)
        if (u->vars[i]->var && u->vars[i]->var->cls != V_CODE) { any = 1; want_sym(u->vars[i]); }
    if (!any) return NULL;
    qsort(need, (size_t)nneed, sizeof *need, cmp_decl);
    clear_edits();
    edit_common();
    edit_stub_decls();
    for (int i = 0; i < nneed; i++) if (moved(need[i])) edit_decl(need[i], 1, NULL);
    Buf b = { 0 };
    buf_puts(&b, "");
    int pack = 0;
    for (int i = 0; i < nneed; i++) {
        CDecl *d = need[i];
        if (T[d->t0].pack != pack) { pack = T[d->t0].pack; if (pack) buf_printf(&b, "\n#pragma pack(%d)", pack); else buf_puts(&b, "\n#pragma pack()"); }
        mark(&b, d->t0);
        if (d->fnbody >= 0) {
            /* only that it exists; its stub was declared before it if anybody wants it */
            if (T[d->t0].pre) { put(&b, d->t0, d->t0, 0); buf_puts(&b, T[d->t0].pre); }
            else { put(&b, d->t0, d->fnbody, 0); buf_puts(&b, ";"); }
        } else put(&b, d->t0, d->t1, 0);
        d->need = 0;
    }
    buf_puts(&b, "\n");
    (void)join;
    return b.p;
}

/* ---------- the summary ---------- */
/* One line for each type, variable and function of the program that this file
 * knows, tabs between the fields. A type is written as a signature:
 *   v b i1..i16 u1..u16 f2..f16 c<sig> L      void, bool, numbers, complex, va_list
 *   *<sig>  [N]<sig>  V<bytes>:<sig>          pointer, array, vector
 *   (<ret>|<params>)                          function
 *   e<bytes>{key}  {key}  S<bytes>:<align>{name}      enum, struct or union, one of a system header
 *   s<...>pPaA  n<...>pPaA                    a struct or union without a name, its members in place
 * Members, in a body or between < >: name ^_ width ^_ align ^_ packed ^_ sig ^^ */
static const char *key_of(CTag *g) {
    const char *n = g->name ? g->name->s : g->tydef ? g->tydef->id->s : NULL;
    if (!n && g->kind == K_ENUM && g->nmembers) n = cf_fmt("#%s", g->members[0]->id->s);
    if (!n) return NULL;
    if (g->depth && g->fn) return cf_fmt("%s@%s:%s", n, o->unit, g->fn->id->s);
    if (!strcmp(u->files[g->named_in], o->unit)) return cf_fmt("%s@%s", n, o->unit);
    return n;
}

static void sig(Buf *b, CTy *t, int in);
static void body(Buf *b, CTag *g, int in) {
    for (int i = 0; i < g->nf; i++) {
        CField *f = &g->f[i];
        /* an alignment asked for by its type's typedef counts like one of its own */
        int al = f->align > f->ty->align ? f->align : f->ty->align;
        buf_printf(b, "%s\x1f%d\x1f%d\x1f%d\x1f", f->name ? f->name->s : "", f->width, al, f->packed);
        sig(b, f->ty, in);
        buf_puts(b, "\x1e");
    }
}

static void sig(Buf *b, CTy *t, int in) {
    switch (t->kind) {
    case K_VOID: buf_puts(b, "v"); return;
    case K_BOOL: buf_puts(b, "b"); return;
    case K_CHAR: case K_SCHAR: buf_puts(b, "i1"); return;
    case K_UCHAR: buf_puts(b, "u1"); return;
    case K_SHORT: buf_puts(b, "i2"); return;
    case K_USHORT: buf_puts(b, "u2"); return;
    case K_INT: buf_puts(b, "i4"); return;
    case K_UINT: buf_puts(b, "u4"); return;
    case K_LONG: case K_LLONG: buf_puts(b, "i8"); return;
    case K_ULONG: case K_ULLONG: buf_puts(b, "u8"); return;
    case K_INT128: buf_puts(b, "i16"); return;
    case K_UINT128: buf_puts(b, "u16"); return;
    case K_F16: buf_puts(b, "f2"); return;
    case K_FLOAT: buf_puts(b, "f4"); return;
    case K_DOUBLE: buf_puts(b, "f8"); return;
    case K_LDOUBLE: buf_puts(b, sizeof(long double) == 8 ? "f8" : "f16"); return;
    case K_F128: buf_puts(b, "f16"); return;
    case K_COMPLEX: buf_puts(b, "c"); sig(b, t->base, in); return;
    case K_VALIST: buf_puts(b, "L"); return;
    case K_PTR: buf_puts(b, "*"); sig(b, t->base, 1); return;
    case K_ARRAY: buf_printf(b, "[%lld]", (long long)(t->len < 0 ? 0 : t->len)); sig(b, t->base, in); return;
    case K_VECTOR: buf_printf(b, "V%lld:", (long long)cf_sizeof(t)); sig(b, t->base, in); return;
    case K_FUNC:
        buf_puts(b, "(");
        sig(b, t->base, 1);
        for (int i = 0; i < t->nparams; i++) { buf_puts(b, "|"); sig(b, t->params[i], 1); }
        buf_puts(b, t->vararg ? "|.)" : t->oldstyle ? "|?)" : ")");
        return;
    case K_ENUM: {
        const char *k = t->tag ? key_of(t->tag) : NULL;
        buf_printf(b, "e%lld{%s}", (long long)cf_sizeof(t), k ? k : "");
        return;
    }
    case K_STRUCT: case K_UNION: {
        CTag *g = t->tag;
        const char *k = key_of(g);
        if (in && k) { buf_printf(b, "{%s}", k); return; }        /* pointed to: not every file knows what is in it */
        if (g->sys && g->complete) { buf_printf(b, "S%lld:%d{%s}", (long long)g->size, g->align, k ? k : ""); return; }
        if (k) { buf_printf(b, "{%s}", k); return; }
        buf_puts(b, t->kind == K_STRUCT ? "s<" : "n<");
        body(b, g, in);
        buf_printf(b, ">p%da%d", g->packed ? 1 : g->pack, g->align_attr);
        return;
    }
    }
    buf_puts(b, "?");
}

static uint64_t hash_tokens(int a, int b, uint64_t h) {
    for (int i = a; i < b; i++) h = fnv1a(" ", 1, fnv1a(T[i].p, (size_t)T[i].n, h));
    return h;
}

char *cf_summary(CUnit *unit, const CEmit *opt) {
    u = unit;
    o = opt;
    T = u->t;
    Buf b = { 0 };
    buf_puts(&b, "");
    for (int i = 0; i < u->ntags; i++) {
        CTag *g = u->tags[i];
        const char *k = key_of(g);
        if (g->sys || !k) continue;
        if (g->kind == K_ENUM) {
            buf_printf(&b, "E\t%s\t%lld\t", k, (long long)cf_sizeof(g->ety));
            for (int j = 0; j < g->nmembers; j++) buf_printf(&b, "%s=%lld;", g->members[j]->id->s, (long long)g->members[j]->val);
            buf_puts(&b, "\n");
            continue;
        }
        buf_printf(&b, "T\t%s\t%c\t%d\t%d\t%d\t", k, g->kind == K_STRUCT ? 's' : 'u',
                   (g->fixed || g->sized & SZ_OUTSIDE ? 1 : 0) | (g->packed ? 2 : 0) | (g->flexible ? 4 : 0) | (g->depth ? 8 : 0) | (g->sized & SZ_USED ? 32 : 0), g->pack, g->align_attr);
        body(&b, g, 0);
        buf_puts(&b, "\n");
    }
    for (int i = 0; i < u->nvars; i++) {
        CSym *s = u->vars[i];
        if (!s->var || s->var->cls == V_CODE) continue;
        uint64_t h = FNV_SEED;
        for (int k = 0; k < s->ndefs; k++) if (s->defs[k].i0 >= 0) h = hash_tokens(s->defs[k].i0, s->defs[k].i1, h);
        buf_printf(&b, "V\t%s\t%d\t%d\t%d\t%lld\t%d\t%016llx\t", s->var->link, s->var->cls, s->var->constant, s->thread, (long long)cf_sizeof(s->ty), cf_alignof(s->ty), (unsigned long long)h);
        sig(&b, s->ty, 0);
        buf_puts(&b, "\n");
    }
    int threads = 0;
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (!strcmp(f->id->s, "pthread_create") && f->nuse) threads = 1;
        if (f->sys || !(f->taken || (f->defined && f->st != ST_STATIC))) continue;
        buf_printf(&b, "F\t%s\t%d\t%d\t%d\t", f->st == ST_STATIC ? cf_stub_link(u, o, f) + 4 : f->id->s, f->defined, f->taken, f->st == ST_STATIC);
        sig(&b, f->ty, 0);
        buf_puts(&b, "\n");
    }
    if (threads) buf_puts(&b, "P\n");
    return b.p;
}
