/* cfemit.c: writes a C file that cfront.c has read out again, as two files.
 * The code: the same tokens, with variables that are program memory declared
 * instead of defined, and functions whose address is wanted named by their
 * stub. The memory: those variables and nothing but what they need. */
#include "cfront.h"

static CUnit *u;
static const CEmit *o;
static CTok *T;

/* ---------- edits ---------- */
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
const char *cf_link_part(const char *s) {
    char *p = cf_alloc(strlen(s) * 3 + 1), *q = p;
    for (; *s; s++) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '.') *q++ = *s;
        else if (*s == '/') *q++ = '.';
        else q += sprintf(q, "$%02x", (unsigned char)*s);
    }
    return p;
}

static const char *fn_link(const CSym *f) { return f->st == ST_STATIC ? cf_fmt("%s.%s", cf_link_part(o->unit), f->id->s) : f->id->s; }

/* ---------- the plan ---------- */
typedef struct Item { char kind; const char *key, *rest; struct Item *next; } Item;
static Item *plan[1024];
static Item *planned(char kind, const char *key) {
    for (Item *i = plan[fnv1a(key, strlen(key), FNV_SEED) % 1024]; i; i = i->next) if (i->kind == kind && !strcmp(i->key, key)) return i;
    return NULL;
}
static void read_plan(const char *s) {
    memset(plan, 0, sizeof plan);
    while (s && *s) {
        const char *eol = strchr(s, '\n'), *t = s + 2;
        if (!eol) eol = s + strlen(s);
        while (t < eol && *t != '\t') t++;
        Item *i = cf_alloc(sizeof *i);
        i->kind = *s;
        i->key = cf_fmt("%.*s", (int)(t - s - 2), s + 2);
        i->rest = t < eol ? cf_fmt("%.*s", (int)(eol - t - 1), t + 1) : "";
        Item **at = &plan[fnv1a(i->key, strlen(i->key), FNV_SEED) % 1024];
        i->next = *at;
        *at = i;
        s = *eol ? eol + 1 : eol;
    }
}

/* ---------- types laid out by the plan ---------- */
static const char *key_of(CTag *g);
static int64_t bits_up(int64_t v, int64_t a) { return (v + a - 1) / a * a; }

static CField filler(const char *name, int64_t bytes) { return (CField){ .name = cf_id(name), .ty = cf_bytes(bytes), .width = -1, .s0 = -1 }; }

/* Told by the parser of a type that is complete now: its members are put in
 * the order they lie in, with unused bytes between them, so that the C
 * compiler puts each where the running program has it. */
static void lay_out(CUnit *unit, CTag *g) {
    u = unit;
    if (g->sys || g->kind == K_ENUM) return;
    const char *key = key_of(g);
    if (!key) return;
    Item *s = planned('S', key), *l = s ? NULL : planned('L', key);
    if (s) {
        PUSH(g->f, g->nf, filler("cb_spare", atoll(s->rest)));
        return;
    }
    if (!l) return;
    char *q;
    int64_t size = strtoll(l->rest, &q, 10), align = strtoll(q, &q, 10);
    int64_t *bit = cf_alloc(sizeof *bit * (size_t)(g->nf + 1));
    int *order = cf_alloc(sizeof *order * (size_t)(g->nf + 1)), n = 0;
    for (int i = 0; i < g->nf; i++) {
        bit[i] = strtoll(q, &q, 10);
        if (*q == ',') q++;
        if (g->f[i].width >= 0 && !g->f[i].name) continue;       /* padding: there will be other */
        int k = n++;
        for (; k && bit[order[k - 1]] > bit[i]; k--) order[k] = order[k - 1];
        order[k] = i;
    }
    CField *f = NULL;
    int nf = 0, holes = 0;
    int64_t pos = 0;
    CField first = filler("cb_align", 0);
    first.align = (int)align;
    PUSH(f, nf, first);
    for (int k = 0; k < n; k++) {
        CField x = g->f[order[k]];
        int64_t at = bit[order[k]], al = cf_alignof(x.ty);
        if (x.align > al) al = x.align;
        if (x.width < 0) {
            if (bits_up(pos, 8 * al) != at) { PUSH(f, nf, filler(cf_fmt("cb_hole%d", holes++), at / 8 - bits_up(pos, 8) / 8)); }
            pos = at + 8 * (cf_sizeof(x.ty) > 0 ? cf_sizeof(x.ty) : 0);
        } else {
            int64_t unit_bits = 8 * cf_sizeof(x.ty), start = at / unit_bits * unit_bits;
            if (pos < start) { PUSH(f, nf, filler(cf_fmt("cb_hole%d", holes++), start / 8 - bits_up(pos, 8) / 8)); pos = start; }
            if (pos < at) { CField pad = { .ty = x.ty, .width = (int)(at - pos), .s0 = x.s0, .s1 = x.s1, .d0 = -1 }; PUSH(f, nf, pad); }
            pos = at + x.width;
        }
        PUSH(f, nf, x);
    }
    pos = bits_up(pos, 8) / 8;
    if (pos < size && !g->flexible) PUSH(f, nf, filler("cb_spare", size - pos));
    /* An initialiser and a designator followed by more values both walk
     * the source members. Give those their offsets, not the padding or
     * the order of the members in memory. */
    CTag layout = *g;
    layout.f = g->moved = f;
    layout.nf = g->nmoved = nf;
    layout.laid = 0;
    cf_layout(&layout);
    g->size = layout.size;
    g->align = layout.align;
    g->laid = 1;
    int bad = g->size != size;
    for (int i = 0, k = 0; i < nf; i++) if (f[i].d0 >= 0 && f[i].s0 >= 0) {
        int at = order[k++];
        bad |= f[i].bit != bit[at];
        g->f[at] = f[i];
    }
    if (bad && !u->nerr++) snprintf(u->err, sizeof u->err, "%s:%d: cannot lay out %s as the running program has it (this is a cbang bug)", u->files[g->file], g->line, key);
}

/* tokens on one line, with the edits they have */
static void put_flat(Buf *b, int from, int to) {
    for (int i = from; i < to; i++) {
        if (T[i].gone) { if (T[i].pre) buf_puts(b, T[i].pre); continue; }
        if (T[i].pre) buf_puts(b, T[i].pre);
        if (T[i].as) buf_puts(b, T[i].as);
        else buf_putn(b, T[i].p, (size_t)T[i].n);
        if (T[i].post) buf_puts(b, T[i].post);
        buf_puts(b, " ");
    }
}

static void edit_types(void) {
    for (int i = 0; i < u->ntags; i++) {       /* those inside others come first */
        CTag *g = u->tags[i];
        if (g->kind == K_ENUM) continue;
        if (!g->moved) {
            if (!g->nf) continue;
            CField *last = &g->f[g->nf - 1];
            if (last->s0 < 0) before(g->close, cf_fmt("unsigned char cb_spare[%lld]; ", (long long)last->ty->len));
            continue;
        }
        Buf b = { 0 };
        buf_puts(&b, "");
        for (int k = 0; k < g->nmoved; k++) {
            CField *f = &g->moved[k];
            if (f->s0 < 0) {
                buf_printf(&b, "unsigned char %s[%lld]", f->name->s, (long long)f->ty->len);
                if (f->align) buf_printf(&b, " __attribute__((aligned(%d)))", f->align);
            } else {
                put_flat(&b, f->s0, f->s1);
                if (f->d0 >= 0) put_flat(&b, f->d0, f->d1);
                else buf_printf(&b, ": %d", f->width);
            }
            buf_puts(&b, "; ");
        }
        drop(g->open + 1, g->close);
        before(g->close, b.p);
    }
    for (int i = 0; i < u->nplaces; i++) before(u->places[i].tok, u->places[i].path);
}

/* ---------- memory that starts as anything ---------- */
/* The spare bytes of every object are zero, so that a member added later
 * starts as zero in the objects that exist. Where memory comes without that,
 * they are cleared: writes what does it for the object that `at` names. 1 if
 * there is nothing to do, else 2. */
static int clear_spare(Buf *b, const CTag *g, const char *at, int depth) {
    int did = 1;
    if (g->sys) return 1;
    int nf = g->moved ? g->nmoved : g->nf;
    const CField *fields = g->moved ? g->moved : g->f;
    for (int i = 0; i < nf; i++) {
        const CField *f = &fields[i];
        if (f->s0 < 0) {
            if (strcmp(f->name->s, "cb_spare")) continue;
            if (b) buf_printf(b, " __builtin_memset(%s.cb_spare, 0, sizeof %s.cb_spare);", at, at);
            did = 2;
            continue;
        }
        const CTy *t = f->ty;
        int n = 1;
        while (t->kind == K_ARRAY) { n = t->len == 1 ? n : 2; t = t->base; }
        if (t->kind != K_STRUCT && t->kind != K_UNION) continue;
        if (n > 1 || depth > 16) continue;      /* clayout.c knows of these: nothing can be added to them */
        const char *in = f->ty->kind == K_ARRAY ? cf_fmt("%s.%s[0]", at, f->name ? f->name->s : "") : f->name ? cf_fmt("%s.%s", at, f->name->s) : at;
        int k = clear_spare(b, t->tag, in, depth + 1);
        if (k > did) did = k;
    }
    return did;
}

static const char *type_name(const CTag *g) {
    return g->name ? cf_fmt("%s %s", g->kind == K_STRUCT ? "struct" : "union", g->name->s) : g->tydef ? g->tydef->id->s : NULL;
}

/* does a function of this name make objects? One that finds them must not have them written to. */
static int makes(const CSym *f) {
    static const char *parts[] = { "alloc", "new", "dup", "create", "make" };
    if (!strcmp(f->id->s, "calloc") || strstr(f->id->s, "realloc")) return 0;
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) if (strstr(f->id->s, parts[i])) return 1;
    return 0;
}

static void edit_uncleared(void) {
    if (o->own_stubs && !o->plan) return;
    for (int i = 0; i < u->nconvs; i++) {
        const CConv *k = &u->convs[i];
        Buf b = { 0 };
        const char *n = type_name(k->to);
        if (k->to->sys || !n || !k->callee || !k->one || !makes(k->callee) || clear_spare(&b, k->to, "(*cb_new)", 0) != 2) continue;
        before(k->t0, cf_fmt("({ %s *cb_new = (%s *)(", n, n));
        after(k->t1 - 1, cf_fmt("); if (cb_new) {%s } (void *)cb_new; })", b.p));
    }
    for (int i = 0; i < u->nautos; i++) {
        const CSym *s = u->autos[i].s;
        const CDecl *d = u->autos[i].d;
        Buf b = { 0 };
        if (!s->copied || T[d->t0 - 1].op == '(' || (s->ty->kind != K_STRUCT && s->ty->kind != K_UNION)) continue;
        if (clear_spare(&b, s->ty->tag, s->id->s, 0) == 2) after(d->t1 - 1, b.p);
    }
}

/* what the plan says a type's size and members are, for the C compiler to agree with */
static void check_types(Buf *b, const CDecl *d) {
    for (int i = 0; i < d->ntags; i++) {
        CTag *g = d->tags[i];
        if (g->depth || g->kind == K_ENUM || (!g->moved && (!g->nf || g->f[g->nf - 1].s0 >= 0))) continue;
        const char *n = type_name(g);
        if (!n) continue;
        cf_layout(g);
        buf_printf(b, " _Static_assert(sizeof(%s) == %lld", n, (long long)g->size);
        for (int k = 0; k < g->nmoved; k++) {
            CField *f = &g->moved[k];
            if (f->width < 0 && f->name) buf_printf(b, " && __builtin_offsetof(%s, %s) == %lld", n, f->name->s, (long long)f->off);
        }
        buf_puts(b, ", \"cbang: layout\");");
    }
}

/* ---------- which variable is what ---------- */
static int has_qual(const CTy *t, int q) { while (t->kind == K_ARRAY) t = t->base; return (t->qual & q) != 0; }

/* Does it matter where it is? One thing is known by its address wherever that goes; so are the structs of a table
 * (`o->def = &defs[i]`, and later `a->def == b->def`). An array of anything else only when it is compared itself. */
static int known_by(const CSym *s) {
    const CTy *t = s->ty;
    while (t->kind == K_ARRAY) t = t->base;
    return (s->ty->kind == K_ARRAY && ((t->kind != K_STRUCT && t->kind != K_UNION) || getenv("CF_NO_STRUCTS")) ? s->uses & U_CMP : s->uses & (U_ADDR | U_CMP)) != 0;
}

static void classify(CSym *s) {
    CVar *v = cf_alloc(sizeof *v);
    s->var = v;
    v->constant = !s->thread && !has_qual(s->ty, Q_VOLATILE | Q_ATOMIC) &&
                  (has_qual(s->ty, Q_CONST) || (s->st == ST_STATIC && !(s->uses & (U_WRITE | U_ADDRW))));
    v->cls = s->label_addr ? V_CODE : !v->constant ? V_MEM : known_by(s) ? V_CONST : V_CODE;
    if (s->st != ST_STATIC) {
        v->link = cf_fmt("cbv..%s", s->id->s);
        if (v->cls == V_CODE && planned('C', v->link)) v->cls = V_CONST;
        return;
    }
    if (!s->depth) { v->link = cf_fmt("cbv.%s.%s", cf_link_part(o->unit), s->id->s); return; }
    const char *n = s->nth ? cf_fmt("%s.%d", s->id->s, s->nth) : s->id->s;
    v->link = cf_fmt("cbv.%s.%s.%s", cf_link_part(o->unit), s->fn->id->s, n);
    v->name = cf_fmt("cbl_%s_%s_%d", s->fn->id->s, s->id->s, s->nth);
}

static int ours(const CSym *s) { return s->kind == S_VAR && s->defined && !s->sys && !s->weak && !s->asmname; }
/* the linker's own names, and what the plan says is a library's */
static int outside(const CSym *s) {
    static const char *names[] = { "__executable_start", "__ehdr_start", "etext", "_etext", "__etext", "edata", "_edata", "end", "_end", "__bss_start", "environ" };
    if (s->weak || !strncmp(s->id->s, "__start_", 8) || !strncmp(s->id->s, "__stop_", 7)) return 1;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!s->defined && !strcmp(s->id->s, names[i])) return 1;
    return planned('X', s->id->s) != NULL;
}

CUnit *cf_open(const char *path, const char *src, size_t n, const CEmit *opt) {
    o = opt;
    read_plan(opt->plan);
    u = cf_parse(path, src, n, opt->plan ? lay_out : NULL);
    T = u->t;
    if (u->nerr) return u;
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
    return u;
}

/* ---------- edits for both ---------- */
static int first_word(int t, int end, const char *w) {
    for (; t < end; t++) if (T[t].kind == CT_ID && !strcmp(T[t].id->s, w)) return t;
    return -1;
}

static int wants_stub(const CSym *f) { return f->taken && !f->sys && !f->asmname && !planned('X', f->id->s); }

/* what lies under another name, because it moved here from another file */
static const char *place_of(const char *link) { const Item *m = planned('M', link); return m ? m->rest : link; }

static const char *stub_decl(CSym *f) {
    return cf_fmt(" extern __typeof__(%s) cbs_%s __asm__(\"cbs.%s\") __attribute__((visibility(\"default\")%s));", f->id->s, f->id->s, place_of(fn_link(f)), f->weak ? ", weak" : "");
}

static char *text(int a, int b) {
    Buf s = { 0 };
    buf_puts(&s, "");
    put(&s, a, b, 0);
    return s.p;
}

/* `constructor(101)`: the holder calls them, once in a program's life; nothing calls destructors */
static void forget_attr(int t) {
    instead(t, "unused");
    if (T[t + 1].kind != CT_P || T[t + 1].op != '(') return;
    int end = t + 1;
    while (!(T[end].kind == CT_P && T[end].op == ')')) end++;
    drop(t + 1, end + 1);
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
    edit_types();
    edit_uncleared();
    for (int i = 0; i < u->nfuncs && !o->own_stubs; i++) if (u->funcs[i]->ctor) forget_attr(u->funcs[i]->ctor);
    for (int i = 0; i < u->ndtors && !o->own_stubs; i++) forget_attr(u->dtors[i]);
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

/* a variable of the program that is known outside this file, or lives apart from it */
static int constant(const CSym *s) { return !s->thread && !has_qual(s->ty, Q_VOLATILE | Q_ATOMIC) && has_qual(s->ty, Q_CONST); }
static int labelled(const CSym *s) {
    if (s->kind != S_VAR || s->sys || s->asmname || outside(s)) return 0;
    return s->var ? s->st != ST_STATIC || s->var->cls != V_CODE : s->st != ST_STATIC && !s->depth;
}
static const char *link_of(const CSym *s) { return s->var ? s->var->link : cf_fmt("cbv..%s", s->id->s); }
static int in_code(const CSym *s) { return s->var ? s->var->cls == V_CODE : constant(s) && !planned('C', link_of(s)); }

/* A declaration of variables. Those that live apart from this text are only
 * declared by it: `extern`, no initialiser. */
static void edit_decl(CDecl *d, int memory) {
    int apart = 0, here = 0;
    for (int j = 0; j < d->nsyms; j++) {
        const CSym *s = d->syms[j];
        if (s->kind != S_VAR || !s->var) continue;
        if (s->var->cls != V_CODE || (memory && s->st != ST_STATIC)) apart = 1;
        else here = 1;
    }
    if (apart && here && !u->nerr++) snprintf(u->err, sizeof u->err, "%s:%d: declare the table of labels by itself", u->files[T[d->t0].file], T[d->t0].line);
    if (apart) {
        if (d->storage < 0) before(d->spec0, "extern ");
        else if (!strcmp(T[d->storage].id->s, "static")) instead(d->storage, "extern");
    }
    for (int j = 0; j < d->nsyms; j++) {
        CSym *s = d->syms[j];
        int seen = 0;
        for (int i = 0; i < j; i++) if (d->syms[i] == s) seen = 1;
        if (seen || s->kind != S_VAR) continue;
        for (int k = 0; k < s->ndefs; k++) {
            const CDef *f = &s->defs[k];
            if (f->decl != d) continue;
            if (labelled(s)) after(f->d1 - 1, cf_fmt(" __asm__(\"%s\")%s", place_of(link_of(s)), in_code(s) ? "" : " __attribute__((visibility(\"default\")))"));
            if (!apart) continue;
            if (f->i0 >= 0) drop(f->i0 - 1, f->i1);
            /* the length its initialiser gave it */
            if (s->ty->kind == K_ARRAY && s->ty->len >= 0)
                for (int i = f->d0; i + 1 < f->d1; i++)
                    if (T[i].kind == CT_P && T[i].op == '[' && T[i + 1].kind == CT_P && T[i + 1].op == ']') { after(i, cf_fmt("%lld", (long long)s->ty->len)); break; }
        }
    }
}

/* ---------- the code ---------- */
static void mark(Buf *b, int t) { buf_printf(b, "\n# %d \"%s\"%s\n", T[t].line, u->files[T[t].file], T[t].sys ? " 3" : ""); }

/* `outside` names the program declares itself, though a library has them */
static int is_outside(const CDecl *d) {
    for (int j = 0; j < d->nsyms; j++) {
        CSym *s = d->syms[j];
        if (!s->defined && (s->kind == S_VAR || s->kind == S_FUNC) && outside(s)) return 1;
    }
    return 0;
}

/* names by which the linker finds functions of one file: for the table behind the stubs, and constructors */
static void name_statics(Buf *b) {
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (f->st != ST_STATIC || !f->defined || f->sys || f->asmname || !(f->taken || f->ctor)) continue;
        buf_printf(b, "extern __typeof__(%s) cbf_%s __asm__(\"cbf.%s\") __attribute__((alias(\"%s\"), visibility(\"hidden\")));\n", f->id->s, f->id->s, fn_link(f), f->id->s);
    }
}

static void own_stubs(Buf *b) {
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (!f->defined || f->sys || f->asmname || (f->st == ST_STATIC ? !f->taken : f->inl && !f->alias)) continue;
        const char *s = cf_fmt("cbs.%s", fn_link(f)), *bind = f->st == ST_STATIC || !f->weak ? ".globl" : ".weak";
        if (f->alias) {
            CSym *to = NULL;
            for (int k = 0; k < u->nfuncs; k++) if (u->funcs[k]->id == f->alias) to = u->funcs[k];
            if (to && to->taken) { buf_printf(b, "__asm__(\"%s %s\\n.set %s, %s\");\n", bind, s, s, cf_fmt("cbs.%s", fn_link(to))); continue; }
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
        for (int k = 0; k < s->ndefs; k++) {
            CDecl *d = s->defs[k].decl;
            if (d->need == -1) continue;
            d->need = -1;
            edit_decl(d, 0);
        }
    }
    for (int i = 0; i < u->nvars; i++) for (int k = 0; k < u->vars[i]->ndefs; k++) u->vars[i]->defs[k].decl->need = 0;
    for (int i = 0; i < u->ndecls; i++) {
        Buf c = { 0 };
        check_types(&c, u->decls[i]);
        if (c.p) after(u->decls[i]->t1 - 1, c.p);
    }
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
    else name_statics(&b);
    return b.p;
}

/* ---------- the memory ---------- */
static CDecl **need;
static int nneed;

static void want(CDecl *d);
static void want_tag(CTag *g) {
    if (g->named) want(g->named);
    if (g->decl) want(g->decl);
}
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

/* what is said about a variable: 1 define it, 2 only its initialiser, beside what exists */
static int asked(const CSym *s, long *room) {
    *room = 0;
    if (!s->var || s->var->cls == V_CODE) return 0;
    if (o->all_memory || o->own_stubs) return 1;
    Item *d = planned('D', s->var->link);
    if (d) { *room = atol(d->rest); return 1; }
    return planned('R', s->var->link) ? 2 : 0;
}

char *cf_memory(CUnit *unit, const CEmit *opt) {
    u = unit;
    o = opt;
    T = u->t;
    need = NULL;
    nneed = 0;
    int any = 0;
    long room;
    for (int i = 0; i < u->nvars; i++) if (asked(u->vars[i], &room)) { any = 1; want_sym(u->vars[i]); }
    if (!any) return NULL;
    qsort(need, (size_t)nneed, sizeof *need, cmp_decl);
    clear_edits();
    edit_common();
    edit_stub_decls();
    /* the definitions, each behind a declaration of the same name */
    Buf defs = { 0 };
    buf_puts(&defs, "");
    for (int i = 0; i < u->nvars; i++) {
        CSym *s = u->vars[i];
        int what = asked(s, &room);
        if (!what) continue;
        const char *n = s->var->name ? s->var->name : s->id->s;
        const CDef *f = NULL;
        for (int k = 0; k < s->ndefs; k++) if (s->defs[k].i0 >= 0) f = &s->defs[k];
        if (what == 2 && !f) f = &s->defs[0];
        if (f) mark(&defs, f->i0 >= 0 ? f->i0 : f->d0);
        else buf_puts(&defs, "\n");
        if (what == 2) buf_printf(&defs, "__typeof__(%s) cbi_%d __asm__(\"cbi.%s\") __attribute__((visibility(\"hidden\"), used, aligned(__alignof__(%s))))", n, i, s->var->link + 4, n);
        /* an array of 16 bytes and more lies at a multiple of 16: that is the ABI, and compilers count on it */
        else if (room) buf_printf(&defs, "struct { __typeof__(%s) v; char room[%ld]; } cbd_%d __asm__(\"%s\") __attribute__((visibility(\"default\"), used, aligned(__alignof__(%s) > 16 ? __alignof__(%s) : 16)))", n, room, i, place_of(s->var->link), n, n);
        else buf_printf(&defs, "%s__typeof__(%s) %s", s->thread ? "__thread " : "", n, n);
        if (f && f->i0 >= 0) {
            buf_puts(&defs, what == 1 && room ? " = { .v = " : " = ");
            put(&defs, f->i0, f->i1, 0);
            if (what == 1 && room) buf_puts(&defs, " }");
        }
        buf_puts(&defs, ";");
    }
    for (int i = 0; i < nneed; i++) if (need[i]->fnbody < 0) edit_decl(need[i], 1);
    Buf b = { 0 };
    if (u->neon) buf_puts(&b, "#pragma " CF_NEON "\n");
    buf_puts(&b, "#pragma GCC visibility push(hidden)\n");
    int pack = 0;
    for (int i = 0; i < nneed; i++) {
        CDecl *d = need[i];
        if (T[d->t0].pack != pack) { pack = T[d->t0].pack; if (pack) buf_printf(&b, "\n#pragma pack(%d)", pack); else buf_puts(&b, "\n#pragma pack()"); }
        int lib = T[d->t0].sys || is_outside(d);
        if (lib) buf_puts(&b, "\n#pragma GCC visibility push(default)");
        mark(&b, d->t0);
        if (d->fnbody >= 0) {
            /* only that it exists; its stub was declared before it if anybody wants it */
            if (T[d->t0].pre) buf_puts(&b, T[d->t0].pre);
            else { put(&b, d->t0, d->fnbody, 0); buf_puts(&b, ";"); }
        } else put(&b, d->t0, d->t1, 0);
        if (lib) buf_puts(&b, "\n#pragma GCC visibility pop\n");
        d->need = 0;
    }
    if (pack) buf_puts(&b, "\n#pragma pack()");
    buf_puts(&b, defs.p);
    buf_puts(&b, "\n#pragma GCC visibility pop\n");
    return b.p;
}

/* ---------- the summary ---------- */
/* One line for each type, variable and function of the program that this file
 * knows, tabs between the fields. A type is written as a signature:
 *   v b i1..i16 u1..u16 b2 f1..f16 c<sig> L   void, bool, numbers, complex, va_list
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
    case K_BF16: buf_puts(b, "b2"); return;
    case K_MFP8: buf_puts(b, "f1"); return;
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
    for (int i = a; i < b; i++) {
        h = fnv1a(" ", 1, fnv1a(T[i].p, (size_t)T[i].n, h));
        /* a named number is its value */
        if (T[i].kind == CT_ID && T[i].id->sym && T[i].id->sym->kind == S_ENUMC) h = fnv1a(&T[i].id->sym->val, sizeof T[i].id->sym->val, h);
    }
    return h;
}

/* Is what a function returns memory that another one returned, and nothing else? Names those it depends on. */
static int is_p(int t, int op) { return T[t].kind == CT_P && T[t].op == op; }
static int past(int t) { int d = 0; do { if (is_p(t, '(') || is_p(t, '{') || is_p(t, '[')) d++; if (is_p(t, ')') || is_p(t, '}') || is_p(t, ']')) d--; t++; } while (d); return t; }
static int a_call(int t, int end, Buf *deps) {       /* `(T *)g(...)` */
    if (is_p(t, '(')) t = past(t);
    if (T[t].kind != CT_ID || !is_p(t + 1, '(') || past(t + 1) != end) return 0;
    const CSym *g = T[t].id->sym;
    buf_printf(deps, "\t%s", g && g->kind == S_FUNC ? fn_link(g) : T[t].id->s);
    return 1;
}
static int gives_cleared(const CSym *f, Buf *deps) {
    if (!f->body || f->ty->base->kind != K_PTR) return 0;
    int end = past(f->body), any = 0;
    for (int i = f->body; i < end; i++) {
        if (T[i].kind != CT_ID || strcmp(T[i].id->s, "return")) continue;
        int a = i + 1, z = a;
        while (!is_p(z, ';')) z = is_p(z, '(') || is_p(z, '{') || is_p(z, '[') ? past(z) : z + 1;
        any = 1;
        if (is_p(a, '(') && past(a) == z && T[z - 2].kind == CT_NUM && T[z - 2].n == 1 && *T[z - 2].p == '0') continue;     /* NULL */
        if (a_call(a, z, deps)) continue;
        if (z != a + 1 || T[a].kind != CT_ID) return 0;
        const CId *v = T[a].id;
        for (int k = 0; k < f->nparams; k++) if (f->params && f->params[k] && f->params[k]->id == v) return 0;
        int set = 0;
        for (int k = f->body; k < end; k++) {
            if (T[k].kind != CT_ID || T[k].id != v || is_p(k - 1, '.') || (T[k - 1].kind == CT_P && T[k - 1].n == 2 && !memcmp(T[k - 1].p, "->", 2))) continue;
            if (is_p(k - 1, '&')) return 0;
            if (!is_p(k + 1, '=')) continue;
            int s = k + 2, e = s;
            while (!is_p(e, ';') && !is_p(e, ',') && !is_p(e, ')')) e = is_p(e, '(') || is_p(e, '{') || is_p(e, '[') ? past(e) : e + 1;
            if (!a_call(s, e, deps)) return 0;
            set = 1;
        }
        if (!set) return 0;
    }
    return any;
}

/* the structs of a constant table, one after another: so it is seen when one of them is in another's place */
static void table(Buf *b, const CSym *s) {
    const CTy *t = s->ty->base;
    const CDef *f = NULL;
    for (int k = 0; k < s->ndefs; k++) if (s->defs[k].i0 >= 0) f = &s->defs[k];
    if (!f || s->var->cls != V_CONST || (s->ty->kind == K_ARRAY && t->kind != K_STRUCT && t->kind != K_UNION) || s->ty->kind != K_ARRAY || !is_p(f->i0, '{') || past(f->i0) != f->i1) return;
    int64_t at = 0;
    for (int i = f->i0 + 1; i < f->i1 - 1;) {
        int z = i;
        while (z < f->i1 - 1 && !is_p(z, ',')) z = is_p(z, '(') || is_p(z, '{') || is_p(z, '[') ? past(z) : z + 1;
        if (is_p(i, '[')) {             /* `[N] = { ... }` */
            const CSym *n = T[i + 1].kind == CT_ID ? T[i + 1].id->sym : NULL;
            if (!is_p(i + 2, ']') || !is_p(i + 3, '=')) return;
            if (n && n->kind == S_ENUMC) at = n->val;
            else if (T[i + 1].kind == CT_NUM) at = strtoll(T[i + 1].p, NULL, 0);
            else return;
            i += 4;
        }
        buf_printf(b, "%lld:%08x,", (long long)at++, (unsigned)hash_tokens(i, z, FNV_SEED));
        i = z + 1;
    }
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
                   (g->fixed || g->sized & SZ_OUTSIDE ? 1 : 0) | (g->packed ? 2 : 0) | (g->flexible ? 4 : 0) | (g->depth ? 8 : 0) | (g->sized & SZ_USED ? 32 : 0) | g->room << 16, g->pack, g->align_attr);
        body(&b, g, 0);
        buf_puts(&b, "\n");
    }
    for (int i = 0; i < u->nvars; i++) {
        CSym *s = u->vars[i];
        if (!s->var) {
            /* another file's, or a library's that the program declares itself */
            if (s->sys || s->depth || s->asmname || s->weak || !s->refd) continue;
            if (constant(s)) buf_printf(&b, "K\tcbv..%s\t%d\n", s->id->s, known_by(s));
            buf_printf(&b, "U\t%s\n", s->id->s);
            continue;
        }
        if (s->var->cls == V_CODE && s->st == ST_STATIC) continue;
        uint64_t h = FNV_SEED;
        int how = 0;
        for (int k = 0; k < s->ndefs; k++) {
            const CDef *f = &s->defs[k];
            if (f->i0 < 0) continue;
            h = hash_tokens(f->i0, f->i1, h);
            how |= 1;
            for (int t = f->i0; t < f->i1; t++) if (T[t].kind == CT_ID && !strncmp(T[t].id->s, "sizeof", 6)) how |= 2;
        }
        if (s->uses & U_ADDR) how |= 4;
        buf_printf(&b, "V\t%s\t%d\t%d\t%d\t%lld\t%d\t%016llx\t%d\t", s->var->link, s->var->cls, s->var->constant, s->thread, (long long)cf_sizeof(s->ty), cf_alignof(s->ty), (unsigned long long)h, how);
        table(&b, s);
        buf_puts(&b, "\t");
        sig(&b, s->ty, 0);
        buf_puts(&b, "\n");
    }
    /* where memory of the program's types comes from that may hold anything */
    for (int i = 0; i < u->nconvs; i++) {
        const CConv *k = &u->convs[i];
        const char *key = k->to->sys ? NULL : key_of(k->to);
        if (key && k->many && k->szof == k->to) buf_printf(&b, "Y\t%s\n", key);
        if (!key || !k->callee || k->szof != k->to || !strcmp(k->callee->id->s, "bsearch")) continue;
        int one = k->one && makes(k->callee) && type_name(k->to);
        buf_printf(&b, "N\t%s\t%d\t%s\t%s:%d\n", key, one, fn_link(k->callee), u->files[T[k->t0].file], T[k->t0].line);
    }
    for (int i = 0; i < u->nautos; i++) {
        const CSym *s = u->autos[i].s;
        const CTy *t = s->ty;
        while (t->kind == K_ARRAY) t = t->base;
        const char *key = key_of(t->tag);
        if (s->copied && key) buf_printf(&b, "N\t%s\t%d\t\t%s:%d\n", key, s->ty->kind != K_ARRAY && T[u->autos[i].d->t0 - 1].op != '(', u->files[T[s->tok].file], T[s->tok].line);
    }
    /* its functions, and what is in them: so a later version knows what moved to another file */
    buf_printf(&b, "G\t%s\t", cf_link_part(o->unit));
    for (int i = 0; i < u->nfuncs; i++) {
        const CSym *f = u->funcs[i];
        if (f->defined && f->body && !f->sys) buf_printf(&b, "%s:%08x;", f->id->s, (unsigned)hash_tokens(f->body, past(f->body), FNV_SEED));
    }
    buf_puts(&b, "\n");
    int threads = 0;
    for (int i = 0; i < u->nfuncs; i++) {
        CSym *f = u->funcs[i];
        if (f->refd && (!strcmp(f->id->s, "pthread_create") || !strcmp(f->id->s, "thrd_create") || !strcmp(f->id->s, "clone"))) threads = 1;
        if (f->sys || f->asmname) continue;
        if (!f->defined && f->refd && !f->weak) buf_printf(&b, "U\t%s\n", f->id->s);
        Buf deps = { 0 };
        if (gives_cleared(f, &deps) && deps.n) buf_printf(&b, "W\t%s%s\n", fn_link(f), deps.p);
        if (f->ctor && f->defined) buf_printf(&b, "I\t%s\n", f->st == ST_STATIC ? cf_fmt("cbf.%s", fn_link(f)) : f->id->s);
        if (f->alias) buf_printf(&b, "A\t%s\t%s\n", fn_link(f), f->alias->s);
        if (!(f->taken || (f->defined && f->st != ST_STATIC))) continue;
        buf_printf(&b, "F\t%s\t%d\t%d\t%d\t", fn_link(f), f->defined ? f->fallback ? 3 : 1 : 0, f->taken, f->st == ST_STATIC);
        sig(&b, f->ty, 0);
        buf_puts(&b, "\n");
    }
    if (threads) buf_puts(&b, "P\n");
    return b.p;
}
