/* clayout.c: what the C files of a program keep in memory. Every file's
 * summary (cfemit.c, cf_summary) is read into one picture of the program: its
 * types, variables and functions. A fresh start lays the types out as the C
 * compiler does, with some spare room; a change is laid out against what is
 * running, so that every member that is still there stays where it is, or it
 * is refused, with the reason. */
#include "clayout.h"

static char *str(const char *p, size_t n) { return xstrndup(p, n); }

/* ---------- reading ---------- */
static const char *next_tab(const char **p) {
    const char *s = *p, *e = s;
    while (*e && *e != '\t' && *e != '\n') e++;
    *p = *e == '\t' ? e + 1 : e;
    return str(s, (size_t)(e - s));
}

static const char *sig_end(const char *s) {     /* behind the signature that starts at s */
    for (;;) {
        switch (*s) {
        case '*': s++; continue;
        case '[': while (*s != ']') s++; s++; continue;
        case 'c': s++; continue;
        case 'V': while (*s != ':') s++; s++; continue;
        case 'v': case 'b': case 'L': case '?': case '.': return s + 1;
        case 'i': case 'u': case 'f': s++; while (*s >= '0' && *s <= '9') s++; return s;
        case '(': { int d = 0; do { if (*s == '(') d++; if (*s == ')') d--; s++; } while (d && *s); return s; }
        case 'e': case 'S': case '{': while (*s && *s != '}') s++; return *s ? s + 1 : s;
        case 's': case 'n': { int d = 0; s++; do { if (*s == '<') d++; if (*s == '>') d--; s++; } while (d && *s); while (*s == 'p' || *s == 'a' || *s == '-' || (*s >= '0' && *s <= '9')) s++; return s; }
        }
        return s;
    }
}

static int read_body(const char *s, LField **out) {
    LField *f = NULL;
    int n = 0;
    while (*s && *s != '>') {
        LField x = { 0 };
        const char *e = strchr(s, '\x1f');
        if (!e) break;
        x.name = str(s, (size_t)(e - s));
        x.width = atoi(e + 1);
        e = strchr(e + 1, '\x1f');
        x.align = atoi(e + 1);
        e = strchr(e + 1, '\x1f');
        x.packed = atoi(e + 1);
        e = strchr(e + 1, '\x1f') + 1;
        s = sig_end(e);
        x.sig = str(e, (size_t)(s - e));
        PUSH(f, n, x);
        if (*s == '\x1e') s++;
    }
    *out = f;
    return n;
}

static void read_unit(LProg *p, const char *q, const char *eol) {
    LUnit *f = xalloc(sizeof *f);
    f->name = next_tab(&q);
    f->text = str(q, (size_t)(eol - q));
    for (const char *s = f->text; *s;) {
        const char *c = strchr(s, ':'), *e = strchr(c, ';');
        nmap_put(&f->fns, str(s, (size_t)(c - s)), (void *)(c + 1));
        s = e + 1;
    }
    PUSH(p->units, p->nunits, f);
    nmap_put(&p->umap, f->name, f);
}

void cl_read(LProg *p, const char *s) {
    while (*s) {
        const char *eol = strchr(s, '\n');
        if (!eol) eol = s + strlen(s);
        char kind = *s;
        const char *q = s + 2;
        if (kind == 'T' || kind == 'E') {
            const char *key = next_tab(&q);
            LType *t = nmap_get(&p->tmap, key);
            int k = kind == 'E' ? 'e' : *next_tab(&q), flags = atoi(next_tab(&q)), pack = 0, al = 0;
            if (kind == 'T') { pack = atoi(next_tab(&q)); al = atoi(next_tab(&q)); }
            size_t n = (size_t)(eol - q);
            if (t) {
                if (kind == 'T') t->flags |= flags & (LT_FIXED | LT_HELD);
                if (strncmp(t->body, q, n) || t->body[n]) t->flags |= LT_MULTI;
            } else {
                t = xalloc(sizeof *t);
                t->key = key;
                t->kind = k;
                t->flags = kind == 'T' ? flags & 0xffff : 0;
                t->room = kind == 'T' ? flags >> 16 : 0;
                t->pack = pack;
                t->align_attr = al;
                t->body = str(q, n);
                if (kind == 'E') t->size = flags;
                else t->nf = read_body(t->body, &t->f);
                PUSH(p->types, p->ntypes, t);
                nmap_put(&p->tmap, key, t);
            }
        } else if (kind == 'V') {
            LVar *v = xalloc(sizeof *v);
            v->link = v->at = next_tab(&q);
            v->cls = atoi(next_tab(&q));
            v->constant = atoi(next_tab(&q));
            v->thread = atoi(next_tab(&q));
            v->size = atoll(next_tab(&q));
            v->align = atoi(next_tab(&q));
            v->init = strtoull(next_tab(&q), NULL, 16);
            int how = atoi(next_tab(&q));
            v->inited = how & 1;
            v->unsure = how >> 1 & 1;
            v->given = how >> 2;
            v->table = next_tab(&q);
            v->sig = str(q, (size_t)(eol - q));
            if (!nmap_get(&p->vmap, v->link)) { PUSH(p->vars, p->nvars, v); nmap_put(&p->vmap, v->link, v); }
        } else if (kind == 'F') {
            const char *name = next_tab(&q);
            LFunc *f = nmap_get(&p->fmap, name);
            if (!f) { f = xalloc(sizeof *f); f->link = f->at = name; PUSH(p->funcs, p->nfuncs, f); nmap_put(&p->fmap, name, f); }
            int def = atoi(next_tab(&q));
            if (def == 3) def = !f->defined;            /* only if nobody else has it */
            else if (def) f->strong = 1;
            f->defined |= def;
            f->taken |= atoi(next_tab(&q));
            f->isstatic = atoi(next_tab(&q));
            if (!f->sig || def) f->sig = str(q, (size_t)(eol - q));
        } else if (kind == 'P') p->threads = 1;
        else if (kind == 'Y') { const char *l = str(q, (size_t)(eol - q)); PUSH(p->rows, p->nrows, l); }
        else if (kind == 'G') read_unit(p, q, eol);
        else if (kind == 'N') { const char *l = str(q, (size_t)(eol - q)); PUSH(p->raw, p->nraw, l); }
        else if (kind == 'W') { const char *name = next_tab(&q); nmap_put(&p->clears, name, (void *)str(q, (size_t)(eol - q))); }
        else if (kind == 'I') { const char *name = next_tab(&q); PUSH(p->ctors, p->nctors, name); }
        else if (kind == 'K') { const char *link = next_tab(&q); if (*q == '1') nmap_put(&p->known, link, p); }
        s = *eol ? eol + 1 : eol;
    }
}

/* ---------- sizes ---------- */
static void lay(LProg *p, LType *t);
static int64_t up(int64_t v, int64_t a) { return a > 1 ? (v + a - 1) / a * a : v; }

static const char *key_in(const char *s) { const char *a = strchr(s, '{') + 1, *e = strchr(a, '}'); return str(a, (size_t)(e - a)); }

static LField *anon_body(const char *s, int *n, int *pack, int *al) {   /* s at `s<` or `n<` */
    LField *f;
    *n = read_body(s + 2, &f);
    const char *e = sig_end(s);
    while (*e != 'p' || e[-1] != '>') e--;
    *pack = atoi(e + 1);
    *al = atoi(strchr(e, 'a') + 1);
    return f;
}
static void place(LProg *p, int kind, LField *f, int n, int packed, int pack, int al, int64_t *size, int *align);

static void sig_size(LProg *p, const char *s, int64_t *size, int *align) {
    *size = 1;
    *align = 1;
    switch (*s) {
    case 'v': case 'b': case '(': case '?': return;
    case 'i': case 'u': case 'f': *size = *align = atoi(s + 1); return;
    case '*': *size = *align = 8; return;
    case 'L': *size = sizeof(va_list); *align = 8; return;
    case 'c': sig_size(p, s + 1, size, align); *size *= 2; return;
    case 'V': *size = atoi(s + 1); *align = (int)*size; return;
    case '[': { int64_t n = atoll(s + 1); sig_size(p, strchr(s, ']') + 1, size, align); *size *= n; return; }
    case 'e': *size = *align = atoi(s + 1); return;
    case 'S': *size = atoll(s + 1); *align = atoi(strchr(s, ':') + 1); return;
    case '{': {
        LType *t = nmap_get(&p->tmap, key_in(s));
        if (!t) { *size = 0; return; }
        lay(p, t);
        *size = t->size;
        *align = t->align;
        return;
    }
    case 's': case 'n': {
        int n, pack, al;
        LField *f = anon_body(s, &n, &pack, &al);
        place(p, *s, f, n, pack == 1, pack == 1 ? 0 : pack, al, size, align);
        return;
    }
    }
}

/* as cf_layout does it (cfront.c), from signatures */
static void place(LProg *p, int kind, LField *f, int n, int packed_all, int pack, int al_attr, int64_t *size, int *align) {
    int64_t pos = 0, max = 0;
    *align = 1;
    for (int i = 0; i < n; i++) {
        int64_t sz;
        int nat, packed = packed_all || f[i].packed;
        sig_size(p, f[i].sig, &sz, &nat);
        int al = packed ? 1 : nat;
        if (f[i].align > al) al = f[i].align;
        if (pack && al > pack) al = pack;
        if (kind != 's') pos = 0;
        if (f[i].width >= 0) {
            if (pack && nat > pack) nat = pack;
            if (!f[i].width) pos = up(pos, 8 * (int64_t)nat);
            else {
                if (f[i].align) pos = up(pos, 8 * (int64_t)f[i].align);
                if (!packed && pos % (8 * nat) + f[i].width > 8 * sz) pos = up(pos, 8 * (int64_t)nat);
            }
            f[i].bit = pos;
            pos += f[i].width;
#if defined(__aarch64__) && !defined(__APPLE__)
            if (!packed && nat > *align) *align = nat;
#else
            if (*f[i].name && !packed && nat > *align) *align = nat;
#endif
            if (f[i].align > *align) *align = f[i].align;
        } else {
            pos = up(pos, 8 * (int64_t)al);
            f[i].bit = pos;
            pos += 8 * sz;
            if (al > *align) *align = al;
        }
        if (pos > max) max = pos;
    }
    if (al_attr > *align) *align = al_attr;
    *size = up(up(max, 8) / 8, *align);
}

/* May it have room for members to come? The rule for how much is C!'s own
 * (layout.c). A size that is asserted is kept: so a program says a type is tight. */
#define SPARE_MIN 32
int cl_rows;             /* room for those in rows as well (for measuring) */
static int roomy(const LType *t) { if (!cl_rows && !t->room && t->flags & LT_ROW) return 0; return t->flags & LT_HELD && !(t->flags & (LT_FIXED | LT_PACKED | LT_FLEX | LT_MULTI)) && !t->pack; }

/* an array of the program can grow into what lies behind it: half as much again, or a few */
static int64_t room_for(LProg *p, const LVar *v) {
    int64_t el, few;
    int al;
    if (*v->sig != '[' || v->thread) return 0;
    sig_size(p, strchr(v->sig, ']') + 1, &el, &al);
    few = el * 8 > 1024 ? 1024 / (el ? el : 1) * el : el * 8;
    if (few < 16) few = 16;
    int64_t n = v->size / 2 > 65536 ? 65536 : v->size / 2;
    return up(n > few ? n : few, 16);
}

/* the bytes of a variable, with the room that its structs have */
static void size_of(LProg *p, LVar *v) {
    int64_t n;
    int al;
    sig_size(p, v->sig, &n, &al);
    if (n > 0) v->size = n;
}

static int with_spares;
static int64_t end_of(LProg *p, LField *f) {
    int64_t sz;
    int al;
    if (f->width >= 0) return f->bit + f->width;
    sig_size(p, f->sig, &sz, &al);
    return f->bit + 8 * sz;
}
static void lay(LProg *p, LType *t) {
    if (t->laid || t->kind == 'e') { if (t->kind == 'e') t->align = (int)t->size; return; }
    t->laid = 1;
    place(p, t->kind, t->f, t->nf, (t->flags & LT_PACKED) != 0, t->pack, t->align_attr, &t->size, &t->align);
    /* the bytes behind the last member are there anyway */
    if (t->kind == 's' && !(t->flags & (LT_FIXED | LT_PACKED | LT_FLEX | LT_MULTI)) && !t->pack) {
        int64_t end = 0;
        for (int i = 0; i < t->nf; i++) { int64_t e = end_of(p, &t->f[i]); if (e > end) end = e; }
        end = up(end, 8) / 8;
        t->spare_at = end;
        if (with_spares && roomy(t)) {
            int64_t size = t->room ? up(end + t->room - 1, t->align) : cb_roomy_size(end, t->align, SPARE_MIN);
            if (size > t->size) t->size = size;
        }
        t->spare = t->size - end;
    }
}

/* ---------- who may be in memory ---------- */
static void hold_sig(LProg *p, const char *s);
static void hold(LProg *p, LType *t, int again) {
    if (!t || (t->flags & LT_HELD && !again)) return;
    t->flags |= LT_HELD;
    for (int i = 0; i < t->nf; i++) hold_sig(p, t->f[i].sig);
}
static void hold_sig(LProg *p, const char *s) {
    while (*s == '[') s = strchr(s, ']') + 1;
    if (*s == '{') hold(p, nmap_get(&p->tmap, key_in(s)), 0);
    else if (*s == 's' || *s == 'n') {
        LField *f;
        int n = read_body(s + 2, &f);
        for (int i = 0; i < n; i++) hold_sig(p, f[i].sig);
    }
}

/* There are many of these one behind the other, and of what is in them. */
static void row_sig(LProg *p, const char *s);
static void row(LProg *p, LType *t) {
    if (!t || t->flags & LT_ROW) return;
    t->flags |= LT_ROW;
    for (int i = 0; i < t->nf; i++) row_sig(p, t->f[i].sig);
}
static void row_sig(LProg *p, const char *s) {
    while (*s == '[') s = strchr(s, ']') + 1;
    if (*s == '{') row(p, nmap_get(&p->tmap, key_in(s)));
}

/* does this function return cleared memory? */
static int clears(LProg *p, const char *f, int level) {
    if (!strcmp(f, "calloc")) return 1;
    const char *deps = nmap_get(&p->clears, f);
    if (!deps || level > 8) return 0;
    while (*deps) {
        const char *g = next_tab(&deps);
        if (*g != '!' && !clears(p, g, level + 1)) return 0;        /* "!": the program says so */
    }
    return 1;
}

static int spare_inside(LProg *p, const char *sig, int in_array) {     /* an array of structs with room of their own? */
    while (*sig == '[') { in_array = 1; sig = strchr(sig, ']') + 1; }
    if (*sig != '{') return 0;
    LType *t = nmap_get(&p->tmap, key_in(sig));
    if (!t) return 0;
    if (in_array) return 1;
    for (int i = 0; i < t->nf; i++) if (spare_inside(p, t->f[i].sig, 0)) return 1;
    return 0;
}

/* everything of a type that lies in memory that may hold anything */
static void dirty(LProg *p, LType *t, const char *where, int only_arrays) {
    if (!t || t->flags & LT_DIRTY) return;
    if (!only_arrays) { t->flags |= LT_DIRTY; t->dirty_at = where; }
    for (int i = 0; i < t->nf; i++) {
        const char *s = t->f[i].sig;
        int arr = *s == '[';
        while (*s == '[') s = strchr(s, ']') + 1;
        if (*s == '{') dirty(p, nmap_get(&p->tmap, key_in(s)), where, only_arrays && !arr);
    }
}

void cl_settle(LProg *p, int spares) {
    with_spares = spares;
    for (int i = 0; i < p->nrows; i++) row(p, nmap_get(&p->tmap, p->rows[i]));
    for (int i = 0; i < p->ntypes; i++)
        for (int k = 0; k < p->types[i]->nf; k++) if (*p->types[i]->f[k].sig == '[') row_sig(p, p->types[i]->f[k].sig);
    for (int i = 0; i < p->nvars; i++) hold_sig(p, p->vars[i]->sig);
    for (int i = 0; i < p->ntypes; i++) if (p->types[i]->flags & LT_HELD) hold(p, p->types[i], 1);
    for (int i = 0; i < p->ntypes; i++) lay(p, p->types[i]);
    for (int i = 0; i < p->nraw; i++) {
        const char *q = p->raw[i], *key = next_tab(&q), *one = next_tab(&q), *f = next_tab(&q);
        LType *t = nmap_get(&p->tmap, key);
        if (!t || (*f && clears(p, f, 0))) continue;
        /* one object: its spare bytes are cleared where it is made (cfemit.c), but not those of arrays in it */
        int whole = *one != '1';
        if (!whole) { int in = 0; for (int k = 0; k < t->nf; k++) in |= spare_inside(p, t->f[k].sig, 0); whole = in; }
        if (whole) dirty(p, t, q, *one == '1' ? 2 : 0);
    }
    for (int i = 0; i < p->nours; i++)
        for (int k = 0; k < p->ours[i].nfrom && !p->ours[i].dirty; k++) p->ours[i].dirty = !clears(p, p->ours[i].from[k], 0);
    for (int i = 0; i < p->nvars; i++) {
        LVar *v = p->vars[i];
        size_of(p, v);
        if (!v->cls && v->constant && nmap_get(&p->known, v->link)) v->cls = 2;
        v->define = v->cls != 0;
        v->room = v->define ? room_for(p, v) : 0;
    }
    for (int i = 0; i < p->nfuncs; i++) p->funcs[i]->stub = p->funcs[i]->taken && p->funcs[i]->defined;
}

void cl_extra(LProg *p, char *const *summaries, int n) {
    int nt = p->ntypes, nv = p->nvars, spares = with_spares;
    for (int i = 0; i < n; i++) cl_read(p, summaries[i]);
    with_spares = 0;            /* for what only these know, which nobody will change */
    for (int i = nt; i < p->ntypes; i++) lay(p, p->types[i]);
    with_spares = spares;
    for (int i = nv; i < p->nvars; i++) {
        LVar *v = p->vars[i];
        size_of(p, v);
        if (!v->cls && v->constant && nmap_get(&p->known, v->link)) v->cls = 2;
        v->define = v->cls != 0;
    }
    for (int i = 0; i < p->nfuncs; i++) p->funcs[i]->stub = p->funcs[i]->taken && p->funcs[i]->defined;
}

/* ---------- a change against what is running ---------- */
static LRefusal *ref;
static int nref;
static void refuse(const char *kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void refuse(const char *kind, const char *fmt, ...) {
    va_list ap;
    char msg[600];
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    LRefusal r = { kind, xstrdup(msg) };
    PUSH(ref, nref, r);
}

/* the running program's type of this key: the same, or one that was moved to another file */
static const char *base_name(const char *key) { const char *at = strchr(key, '@'); return at ? str(key, (size_t)(at - key)) : key; }
static LField *field_named(LField *f, int n, const char *name) {
    for (int i = 0; i < n; i++) if (!strcmp(f[i].name, name)) return &f[i];
    return NULL;
}

/* a struct of C!'s as one of C's, in the running program */
static LOurs *ours_of(const LProg *p, const char *key) { for (int i = 0; i < p->nours; i++) if (!strcmp(p->ours[i].name, key)) return &p->ours[i]; return NULL; }
static LType *as_type(LOurs *o) {
    if (o->t) return o->t;
    LType *w = o->t = xalloc(sizeof *w);
    *w = (LType){ .key = o->name, .kind = 's', .flags = LT_HELD | (o->dirty ? LT_DIRTY : 0), .f = o->f, .nf = o->nf, .body = "C!'s", .size = o->size,
                  .align = o->align, .spare_at = o->used, .spare = o->size - o->used, .laid = 1, .dirty_at = o->dirty_at ? o->dirty_at : "C!" };
    return w;
}
static LType *had(LProg *was, const char *key) {        /* the running program's type of that name, C!'s if C only names it */
    LType *t = nmap_get(&was->tmap, key);
    LOurs *o = t && (t->nf || t->kind == 'e') ? NULL : ours_of(was, key);
    return o ? as_type(o) : t;
}
static int is_gone(LProg *now, const char *key) { LType *t = nmap_get(&now->tmap, key); return !(t && (t->nf || t->kind == 'e')) && !ours_of(now, key); }

static int follow(LProg *now, LProg *was, NameMap *taken, const char *n, const char *o) {
    for (; (*n == '*' && *o == '*') || (*n == '[' && *o == '['); n = *n == '*' ? n + 1 : strchr(n, ']') + 1) o = *o == '*' ? o + 1 : strchr(o, ']') + 1;
    if (*n != '{' || *o != '{') return 0;
    const char *a = key_in(n), *b = key_in(o);
    LType *t = strcmp(a, b) ? nmap_get(&now->tmap, a) : NULL, *w = t && !t->old && t->nf ? had(was, b) : NULL;
    if (!w || !w->nf || w->kind != t->kind || had(was, a) || !is_gone(now, b) || nmap_get(taken, b)) return 0;
    nmap_put(taken, b, t);
    t->old = w;
    return 1;
}

static void match_types(LProg *now, LProg *was) {
    NameMap gone = { 0 }, taken = { 0 };
    int *twice = xalloc(sizeof(int) * (size_t)(was->ntypes + 1));
    for (int i = 0; i < was->ntypes; i++) {
        if (nmap_get(&now->tmap, was->types[i]->key)) continue;
        const char *b = base_name(was->types[i]->key);
        LType **at = nmap_get(&gone, b);
        if (at) twice[at - was->types]++;
        else nmap_put(&gone, b, &was->types[i]);
    }
    for (int i = 0; i < now->ntypes; i++) {
        LType *t = now->types[i];
        t->old = t->kind == 's' && t->nf ? had(was, t->key) : nmap_get(&was->tmap, t->key);
        if (t->old && (t->old->nf || t->kind != 's' || !was->nours)) continue;
        LOurs *o = t->kind == 's' && t->nf ? ours_of(was, base_name(t->key)) : NULL;        /* C!'s until now, and C had its name */
        if (o) t->old = as_type(o);
        if (t->old) continue;
        LType **at = nmap_get(&gone, base_name(t->key));
        if (at && !twice[at - was->types] && (*at)->kind == t->kind) t->old = *at;
    }
    /* what has another name now is known by what pointed to it */
    for (int i = 0; i < now->ntypes; i++) if (now->types[i]->old) nmap_put(&taken, now->types[i]->old->key, now);
    for (int i = 0; i < now->nvars; i++) {
        LVar *w = nmap_get(&was->vmap, now->vars[i]->link);
        if (w) follow(now, was, &taken, now->vars[i]->sig, w->sig);
    }
    for (int more = 1; more; ) {
        more = 0;
        for (int i = 0; i < now->ntypes; i++) {
            LType *t = now->types[i], *w = t->old;
            for (int k = 0; w && t->kind != 'e' && k < t->nf; k++) {
                const LField *f = *t->f[k].name ? field_named(w->f, w->nf, t->f[k].name) : NULL;
                if (f) more |= follow(now, was, &taken, t->f[k].sig, f->sig);
            }
        }
    }
    nmap_clear(&gone);
    nmap_clear(&taken);
}

/* Does a value of the old type mean the same as one of the new? Both at the start of a signature. */
static int same_sig(LProg *now, LProg *was, const char *n, const char *o);
static int same_target(LProg *now, LProg *was, const char *n, const char *o) {
    /* what a pointer points to: bytes and void are pointed to by anybody */
    if (*n == 'v' || *o == 'v' || ((n[0] == 'i' || n[0] == 'u') && n[1] == '1' && n[2] < '0') || ((o[0] == 'i' || o[0] == 'u') && o[1] == '1' && o[2] < '0')) return 1;
    if (*n == '(' && *o == '(') return 1;      /* functions: each is compared by itself */
    if (*n == '{' && *o == '{') {
        const char *a = key_in(n), *b = key_in(o);
        if (!strcmp(a, b)) return 1;
        LType *t = nmap_get(&now->tmap, a);
        if (t && t->old && !strcmp(t->old->key, b)) return 1;
        const LOurs *c = ours_of(now, a);
        if (c) { const LType *w = nmap_get(&was->tmap, b); return (c->was && !strcmp(c->was, b)) || (w && w->nf && !(w->flags & LT_HELD)); }
        /* renamed: the old name is gone and the new one is new, and it is not known what was in it, or there is none in memory */
        const LType *w = had(was, b);
        return is_gone(now, b) && !had(was, a) && (!t || !t->nf || !w || !w->nf || !(w->flags & LT_HELD));
    }
    return same_sig(now, was, n, o);
}
/* An enum that went from C to C!, or back. Its members often lose the front of their names (KIND_TEXT, Text),
 * so those that end alike are held to be the same one: they must be the same number. */
static int ends(const char *a, size_t n, const char *b, size_t m) {
    if (m > n) return ends(b, m, a, n);
    return !strncasecmp(a + n - m, b, m) && (n == m || a[n - m - 1] == '_');
}
static int same_enum(LProg *now, LProg *was, const char *a, const char *b) {
    const char *ours = nmap_get(&now->enums, a), *theirs = nmap_get(&was->enums, b);
    if (!ours && !theirs) return 1;     /* C's, both: compare_enum */
    const LType *t = ours ? NULL : nmap_get(&now->tmap, a), *w = theirs ? NULL : nmap_get(&was->tmap, b);
    const char *n = ours ? ours : t ? t->body : "", *o = theirs ? theirs : w ? w->body : "";
    for (const char *p = n, *e; *p; p = strchr(e, ';') + 1) {
        int seen = 0, same = 0;
        e = strchr(p, '=');
        for (const char *q = o, *f; *q; q = strchr(f, ';') + 1) {
            f = strchr(q, '=');
            if (!ends(p, (size_t)(e - p), q, (size_t)(f - q))) continue;
            seen = 1;
            same |= atoll(e + 1) == atoll(f + 1);
        }
        if (seen && !same) return 0;
    }
    return 1;
}
static int is_num(char c) { return c == 'i' || c == 'u' || c == 'e'; }
static int same_sig(LProg *now, LProg *was, const char *n, const char *o) {
    if (is_num(*n) && is_num(*o)) return atoi(n + 1) == atoi(o + 1) && (*n != 'e' || *o != 'e' || same_enum(now, was, key_in(n), key_in(o)));       /* signedness aside, and an enum is its number */
    if (*n != *o) return 0;
    switch (*n) {
    case '*': return same_target(now, was, n + 1, o + 1);
    case '[': return atoll(n + 1) == atoll(o + 1) && same_sig(now, was, strchr(n, ']') + 1, strchr(o, ']') + 1);
    case 'c': return same_sig(now, was, n + 1, o + 1);
    case 'V': return atoi(n + 1) == atoi(o + 1);
    case 'f': return atoi(n + 1) == atoi(o + 1);
    case '{': {
        const char *a = key_in(n), *b = key_in(o);
        LType *t = nmap_get(&now->tmap, a);
        return !strcmp(a, b) || (t && t->old && !strcmp(t->old->key, b));      /* its own members are looked at on their own */
    }
    case '(': {
        n++;
        o++;
        while (*n && *n != ')' && *o && *o != ')') {
            if (!same_sig(now, was, n, o)) return 0;
            n = sig_end(n);
            o = sig_end(o);
            if (*n == '|') n++;
            if (*o == '|') o++;
        }
        return *n == *o;
    }
    case 'S': return !strncmp(n, o, (size_t)(sig_end(n) - n)) && sig_end(o) - o == sig_end(n) - n;
    case 's': case 'n': {
        LField *a, *b;
        int na = read_body(n + 2, &a), nb = read_body(o + 2, &b);
        if (na != nb) return 0;
        for (int i = 0; i < na; i++)
            if (a[i].width != b[i].width || a[i].align != b[i].align || !same_sig(now, was, a[i].sig, b[i].sig)) return 0;
        return 1;
    }
    }
    return 1;
}

static const char *say(const char *s) {        /* a signature for people */
    switch (*s) {
    case 'v': return "void";
    case 'b': return "bool";
    case 'i': return s[1] == '1' && s[2] != '6' ? "char" : s[1] == '2' ? "short" : s[1] == '4' ? "int" : s[1] == '8' ? "long" : "__int128";
    case 'u': return s[1] == '1' && s[2] != '6' ? "unsigned char" : s[1] == '2' ? "unsigned short" : s[1] == '4' ? "unsigned" : s[1] == '8' ? "unsigned long" : "unsigned __int128";
    case 'f': return s[1] == '4' ? "float" : s[1] == '8' ? "double" : s[1] == '2' ? "_Float16" : "long double";
    case '*': return s[1] == '(' ? "a function pointer" : xfmt("%s *", say(s + 1));
    case '[': return xfmt("%s[%lld]", say(strchr(s, ']') + 1), atoll(s + 1));
    case 'e': return xfmt("enum %s", base_name(key_in(s)));
    case '{': case 'S': return base_name(key_in(s));
    case 's': return "struct { ... }";
    case 'n': return "union { ... }";
    }
    return "a value";
}


/* the unnamed members of a struct are matched by their first name inside */
static const char *first_name(const char *s) {
    if (*s != 's' && *s != 'n') return "";
    LField *f;
    int n = read_body(s + 2, &f);
    for (int i = 0; i < n; i++) { const char *r = *f[i].name ? f[i].name : first_name(f[i].sig); if (*r) return r; }
    return "";
}

#define SAY_ENUM "enum %s: its members are other numbers in C! than in C, and %s.%s of what is in memory is one: give them the same order, or start the program again"
static void compare_type(LProg *now, LProg *was, LType *t) {
    LType *w = t->old;
    const char *name = base_name(t->key);
    if (w->kind != t->kind) { if ((w->flags | t->flags) & LT_HELD) refuse("kind", "%s is a different kind of type now", name); return; }
    if (!strcmp(t->body, w->body) && t->align_attr == w->align_attr && t->pack == w->pack && !((t->flags ^ w->flags) & (LT_PACKED | LT_MULTI))) {
        t->f = w->f;
        t->nf = w->nf;
        t->size = w->size;
        t->align = w->align;
        t->spare = w->spare;
        t->spare_at = w->spare_at;
        t->moved = w->moved;
        t->laid = 1;
        if (w->flags & LT_DIRTY) { t->flags |= LT_DIRTY; t->dirty_at = w->dirty_at; }
        return;
    }
    if (!(w->flags & LT_HELD)) return;          /* none in memory: laid out afresh */
    if (t->kind == 'u') { refuse("union", "union %s changed", name); return; }
    if ((t->flags | w->flags) & (LT_PACKED | LT_MULTI) || t->pack || w->pack) { refuse("packed", "%s is packed, or differs from file to file, and changed", name); return; }
    int64_t at = w->spare_at, end = w->spare_at + w->spare;
    const LField *first = NULL;
    for (int i = 0; i < t->nf; i++) {
        LField *f = &t->f[i], *o = NULL;
        if (*f->name) o = field_named(w->f, w->nf, f->name);
        else if (f->width < 0) { const char *inner = first_name(f->sig); for (int k = 0; k < w->nf && !o; k++) if (!*w->f[k].name && !strcmp(first_name(w->f[k].sig), inner)) o = &w->f[k]; }
        else continue;
        if (o) {
            if (f->width == o->width && f->align == o->align && same_sig(now, was, f->sig, o->sig)) { f->bit = o->bit; continue; }
            if (*f->sig == '[' && *o->sig == '[' && atoll(f->sig + 1) > atoll(o->sig + 1)) refuse("array member", CB_SAY_FIELD_TYPE, name, f->name, say(o->sig), say(f->sig), name);
            else if ((*f->sig == 's' || *f->sig == 'n') && *f->sig == *o->sig) refuse(*f->sig == 's' ? "inner struct" : "inner union", "the members inside %s.%s changed", name, *f->name ? f->name : "{ }");
            else if (*f->sig == 'e' && *o->sig == 'e' && atoi(f->sig + 1) == atoi(o->sig + 1)) refuse("enum", SAY_ENUM, base_name(key_in(f->sig)), name, f->name);
            else refuse("type", CB_SAY_FIELD_TYPE, name, f->name, say(o->sig), say(f->sig), name);
            continue;
        }
        int64_t size;
        int al;
        sig_size(now, f->sig, &size, &al);
        if (f->align > al) al = f->align;
        /* new bit-fields share a unit of their own */
        if (f->width >= 0) {
            LField *b = i && t->f[i - 1].width >= 0 && !field_named(w->f, w->nf, t->f[i - 1].name) ? &t->f[i - 1] : NULL;
            if (b && b->bit % (8 * size) + b->width + f->width <= 8 * size) { f->bit = b->bit + b->width; continue; }
        }
        int64_t to = up(at, al);
        if (al > w->align || to + size > end) {
            refuse(w->size >= 128 ? "no room (large)" : "no room", CB_SAY_FIELD_ROOM, name, *f->name ? f->name : "{ }", name, (long long)(end - at), (long long)size);
            continue;
        }
        if ((t->flags | w->flags) & LT_DIRTY)
            refuse("uncleared", "%s.%s cannot be added while the program runs: memory that is not cleared is used as %s structs (%s), and there the new field could start as anything", name, *f->name ? f->name : "{ }", name, w->flags & LT_DIRTY ? w->dirty_at : t->dirty_at);
        f->bit = 8 * to;
        at = to + size;
        if (!first) first = f;
    }
    const LField *gone = NULL;
    int n = 0;
    for (int i = 0; first && i < w->nf; i++)
        if (*w->f[i].name && *first->name && !field_named(t->f, t->nf, w->f[i].name) && w->f[i].width == first->width && !strcmp(w->f[i].sig, first->sig)) { gone = &w->f[i]; n++; }
    if (n == 1) now->notes = xfmt("%s" CB_SAY_RENAMED, now->notes ? now->notes : "", name, gone->name, name, first->name, "");
    if (w->flags & LT_DIRTY) { t->flags |= LT_DIRTY; t->dirty_at = w->dirty_at; }
    t->size = w->size;
    t->align = w->align;
    t->spare_at = at;
    t->spare = end - at;
    t->moved = 1;
    t->laid = 1;
}

static void compare_enum(LType *t) {
    LType *w = t->old;
    if (!strcmp(t->body, w->body)) return;
    if (t->size != w->size) { refuse("enum", "enum %s has another size", base_name(t->key)); return; }
    /* the old members that have another value now */
    int changed = 0, last = 0;
    const char *which = NULL;
    for (const char *s = w->body; *s;) {
        const char *eq = strchr(s, '='), *e = strchr(eq, ';');
        size_t n = (size_t)(eq - s);
        last = 0;
        for (const char *q = t->body; *q;) {
            const char *qe = strchr(q, '='), *qn = strchr(qe, ';');
            if ((size_t)(qe - q) == n && !strncmp(q, s, n)) {
                if (qn - qe != e - eq || strncmp(qe, eq, (size_t)(e - eq))) { changed++; last = 1; if (!which) which = str(s, n); }
                break;
            }
            q = qn + 1;
        }
        s = e + 1;
    }
    if (changed == 1 && last) return;           /* only the last one: it counts the others */
    if (changed) refuse("enum", "enum %s: %s and %d other members have other values than before; add new ones at the end", base_name(t->key), which, changed - 1);
}

/* `cbv.src.a.c.table` for people: src/a.c's name is part of it, its last part is the variable */
static const char *var_name(const char *link) { const char *dot = strrchr(link, '.'); return dot && dot[1] && !(dot[1] >= '0' && dot[1] <= '9') ? dot + 1 : link + 4; }

/* ---------- what moved to another file ---------- */
/* `src.a.c.f.count`: in the file src.a.c, f.count; what is not static is in no file: `` and `count` */
static const LUnit nofile = { .name = "" };
static const LUnit *split(LProg *p, const char *link, const char **tail) {
    if (!strncmp(link, "cbv.", 4)) link += 4;
    *tail = link;
    if (*link == '.') { ++*tail; return &nofile; }
    for (const char *d = strchr(link, '.'); d; d = strchr(d + 1, '.')) {
        char *name = str(link, (size_t)(d - link));
        const LUnit *f = nmap_get(&p->umap, name);
        free(name);
        if (f) { *tail = d + 1; return f; }
    }
    return strchr(link, '.') ? NULL : &nofile;
}

/* how many functions that were in one file are in the other now */
static int went(LProg *now, LProg *was, const LUnit *a, const LUnit *b) {
    static const LUnit *la, *lb;
    static LProg *lp;
    static int last;
    if (a == la && b == lb && now == lp) return last;
    int n = 0;
    const LUnit *an = nmap_get(&now->umap, a->name), *bw = nmap_get(&was->umap, b->name);
    for (int i = 0; i < a->fns.cap; i++) {
        const char *f = a->fns.keys[i];
        n += f && !(an && nmap_get(&an->fns, f)) && !(bw && nmap_get(&bw->fns, f)) && nmap_get(&b->fns, f);
    }
    la = a;
    lb = b;
    lp = now;
    return last = n;
}

/* the text behind the file's name, for what is gone and for what is new; a name that is there twice is neither */
static char twice;
static void once(NameMap *m, const char *tail, void *what) {
    if (!nmap_get(m, tail)) { nmap_put(m, tail, what); return; }
    nmap_put(m, xfmt("%s 2", tail), &twice);
}
static void *only(NameMap *m, const char *tail) { return nmap_get(m, xfmt("%s 2", tail)) ? NULL : nmap_get(m, tail); }

/* A name for something new that nothing in memory has: a library that is still loaded may have used the plain one. */
static const char *free_name(NameMap *used, const char *link) {
    const char *s = link;
    for (int i = 1; nmap_get(used, s); i++) s = xfmt("%s..%d", link, i);
    return s;
}

static void match_moved(LProg *now, LProg *was) {
    NameMap gone = { 0 }, fresh = { 0 }, used = { 0 };
    const char *tail, *t2;
    for (int i = 0; i < was->nvars; i++) {
        LVar *w = was->vars[i];
        if (w->cls) nmap_put(&used, w->at, w);
        if (w->cls && !w->gone && !nmap_get(&now->vmap, w->link) && split(was, w->link, &tail)) once(&gone, tail, w);
    }
    for (int i = 0; i < now->nvars; i++) {
        LVar *v = now->vars[i];
        v->old = nmap_get(&was->vmap, v->link);
        if (!v->old && v->cls && split(now, v->link, &tail)) once(&fresh, tail, v);
    }
    for (int i = 0; i < now->nvars; i++) {
        LVar *v = now->vars[i];
        const LUnit *b, *a;
        if (v->old || !v->cls || !(b = split(now, v->link, &tail)) || only(&fresh, tail) != v) continue;
        LVar *w = only(&gone, tail);
        if (!w || w->thread != v->thread || w->init != v->init || w->inited != v->inited || !same_sig(now, was, v->sig, w->sig)) continue;
        a = split(was, w->link, &t2);
        if (*a->name && *b->name && !went(now, was, a, b)) continue;
        v->old = w;
        w->moved = 1;
    }
    for (int i = 0; i < now->nvars; i++) {
        LVar *v = now->vars[i];
        v->at = v->old && v->old->cls ? v->old->at : free_name(&used, v->link);
    }

    NameMap fgone = { 0 }, ffresh = { 0 }, fused = { 0 };
    for (int i = 0; i < was->nfuncs; i++) {
        LFunc *w = was->funcs[i];
        nmap_put(&fused, w->at, w);
        if (!w->gone && !nmap_get(&now->fmap, w->link) && split(was, w->link, &tail)) once(&fgone, tail, w);
    }
    for (int i = 0; i < now->nfuncs; i++) {
        LFunc *f = now->funcs[i];
        if (f->defined && !nmap_get(&was->fmap, f->link) && split(now, f->link, &tail)) once(&ffresh, tail, f);
    }
    for (int i = 0; i < now->nfuncs; i++) {
        LFunc *f = now->funcs[i], *w = nmap_get(&was->fmap, f->link);
        const LUnit *a, *b;
        if (!w && f->defined && (b = split(now, f->link, &tail)) && only(&ffresh, tail) == f && (w = only(&fgone, tail))) {
            /* memory may hold its address, with data of its own: it has to be the same function */
            a = split(was, w->link, &t2);
            const char *was_in = nmap_get(&a->fns, tail), *is_in = nmap_get(&b->fns, tail);
            int same = was_in && is_in && !strncmp(was_in, is_in, 8);
            if (!same_sig(now, was, f->sig, w->sig) || !(same || !*a->name || !*b->name || went(now, was, a, b) > 1)) w = NULL;
            else w->moved = 1;
        }
        f->at = w ? w->at : free_name(&fused, f->link);
        if (w && w->stub) { f->stub = f->old_stub = 1; f->lib = w->lib; f->slot = w->slot; }
    }

    /* a constructor has run, whichever file it is in now */
    for (int i = 0; i < was->nctors; i++) {
        const char *c = was->ctors[i];
        int there = 0;
        for (int k = 0; k < now->nctors; k++) there |= !strcmp(now->ctors[k], c);
        if (there) continue;
        if (!strncmp(c, "cbf.", 4) && split(was, c + 4, &tail))
            for (int k = 0; k < now->nctors; k++)
                if (!strncmp(now->ctors[k], "cbf.", 4) && split(now, now->ctors[k] + 4, &t2) && !strcmp(tail, t2)) PUSH(now->ran, now->nran, now->ctors[k]);
        PUSH(now->ran, now->nran, c);
    }
    for (int i = 0; i < was->nran; i++) PUSH(now->ran, now->nran, was->ran[i]);
}

/* Is a struct of the table that was there in another's place now? Pointers to it would mean the other one.
 * The last one may move on: it says where the table ends. */
typedef struct { int64_t at; int many; } Elem;
static void elems(NameMap *m, const char *s, int but_last) {
    while (*s) {
        char *e;
        int64_t at = strtoll(s, &e, 10);
        char *h = str(e + 1, 8);
        s = e + 10;
        Elem *x = nmap_get(m, h);
        if (!x) { x = xalloc(sizeof *x); x->at = at; nmap_put(m, h, x); }
        x->many += *s || !but_last ? 1 : 2;
    }
}
static int64_t shifted(const char *o, const char *n) {
    NameMap was = { 0 }, is = { 0 };
    int64_t first = -1;
    elems(&was, o, 1);
    elems(&is, n, 0);
    for (int i = 0; i < was.cap; i++) {
        Elem *w = was.keys[i] ? was.vals[i] : NULL, *x = w ? nmap_get(&is, was.keys[i]) : NULL;
        if (x && w->many == 1 && x->many == 1 && x->at != w->at && (first < 0 || w->at < first)) first = w->at;
    }
    return first;
}

/* x.c is x.cbang now, or was it: what a static of the one held is what the global of the other begins with. */
static int is_cbang(const LProg *p, const char *unit) { for (int i = 0; i < p->ncbang; i++) if (!strcmp(p->cbang[i], unit)) return 1; return 0; }
static const LGlob *glob(const LProg *p, const char *unit, const char *name) {
    for (int i = 0; i < p->nglobs; i++) if (!strcmp(p->globs[i].name, name) && !strcmp(p->globs[i].unit, unit)) return &p->globs[i];
    return NULL;
}
static void carry(LProg *now, LProg *was) {
    const char *tail;
    for (int i = 0; i < was->nvars; i++) {
        const LVar *w = was->vars[i];
        const LUnit *a;
        const LGlob *g;
        if (w->cls != 1 || w->gone || w->moved || nmap_get(&now->vmap, w->link) || !(a = split(was, w->link, &tail)) || !(g = glob(now, a->name, tail))) continue;
        if (w->thread) refuse("carry", "%s was a variable of each thread in C, and is one global in C!: give the global another name", tail);
        else if (!same_sig(now, was, g->sig, w->sig)) refuse("carry", "%s is %s in C and something else in C!, so its value cannot go along: give the global another name if it is to begin anew", tail, say(w->sig));
        else if (w->given && *w->sig != '[') refuse("carry", "the C had given the address of %s to something, which would not see the C! global: leave the variable in a C file, or give the global another name", tail);
        else { LCarry c = { w, g->field, 0 }; PUSH(now->carry, now->ncarry, c); }
    }
    for (int i = 0; i < now->nvars; i++) {
        LVar *v = now->vars[i];
        const LUnit *b;
        const LGlob *g;
        if (v->cls != 1 || v->thread || (v->old && !v->old->gone) || !(b = split(now, v->link, &tail)) || !(g = glob(was, b->name, tail))) continue;
        if (!same_sig(now, was, v->sig, g->sig)) refuse("carry", "%s is %s in C and was something else in C!, so its value cannot go along: give the variable another name if it is to begin anew", tail, say(v->sig));
        else { LCarry c = { v, g->field, 1 }; PUSH(now->carry, now->ncarry, c); }
    }
}
/* A struct that was C's and is C!'s now. Those in memory stay as they are, and layout.c saw to it. */
static int is_held(const LType *t, const char *name) { return t->kind == 's' && t->nf && t->flags & LT_HELD && !strcmp(base_name(t->key), name); }
static void handed(LProg *now, LProg *was, const LOurs *c, const LType *t) {
    for (int i = 0; i < c->nf; i++) {
        const LField *f = &c->f[i], *w = field_named(t->f, t->nf, f->name);
        if (w && (w->bit != f->bit || w->width >= 0 || !same_sig(now, was, f->sig, w->sig)))
        {
            if (w->width < 0 && *w->sig == 'e' && *f->sig == 'e' && atoi(w->sig + 1) == atoi(f->sig + 1)) refuse("handed", SAY_ENUM, base_name(key_in(w->sig)), base_name(t->key), f->name);
            else refuse("handed", "struct %s was C's, where its '%s' is %s and not what it is in C!. There may be some in memory: start the program again for it", base_name(t->key), f->name, w->width >= 0 ? "a bit-field" : say(w->sig));
        }
    }
    if (c->size != t->size || (t->flags & (LT_PACKED | LT_MULTI))) refuse("handed", "struct %s was C's and lies in memory as C! cannot have it: start the program again for it", base_name(t->key));
}
static void hand_over(LProg *now, LProg *was) {
    for (int i = 0; i < now->nours; i++)
        if (now->ours[i].was) handed(now, was, &now->ours[i], nmap_get(&was->tmap, now->ours[i].was));
}
const char *cl_left(const LProg *now, const LProg *was) {
    Buf b = { 0 };
    buf_puts(&b, "");
    const char *tail;
    for (int i = 0; i < was->nvars; i++) {
        const LVar *w = was->vars[i];
        const LUnit *a;
        if (w->cls != 1 || w->moved || !(a = split((LProg *)was, w->link, &tail)) || is_cbang(was, a->name) || !is_cbang(now, a->name) || glob(now, a->name, tail)) continue;
        buf_printf(&b, "%s%s", b.n ? ", " : "", tail);
    }
    return b.p;
}

int cl_against(LProg *now, LProg *was, LRefusal **out) {
    ref = NULL;
    nref = 0;
    match_types(now, was);
    for (int i = 0; i < now->ntypes; i++) now->types[i]->laid = now->types[i]->kind == 'e';
    /* members before the types that hold them: sizes come from what was decided for them */
    for (int i = 0; i < now->ntypes; i++) {
        LType *t = now->types[i];
        if (t->kind == 'e') { t->align = (int)t->size; if (t->old && t->old->kind == 'e') compare_enum(t); continue; }
        if (t->old) compare_type(now, was, t);
    }
    for (int i = 0; i < now->ntypes; i++) lay(now, now->types[i]);
    match_moved(now, was);
    carry(now, was);
    hand_over(now, was);
    for (int i = 0; i < now->nvars; i++) {
        LVar *v = now->vars[i], *w = v->old;
        if (!w || !w->cls) {                        /* new; or only now somebody keeps its address: from now on it has one place */
            size_of(now, v);
            if (v->define) v->room = room_for(now, v);
            continue;
        }
        if (!v->cls) v->cls = w->cls;
        if (v->thread != w->thread) { refuse("variable", "%s moved into or out of thread-local storage; give it a new name", var_name(v->link)); continue; }
        int64_t cap = w->size + w->room;
        if (!same_sig(now, was, v->sig, w->sig)) {
            if (*v->sig != '[' || *w->sig != '[' || !same_sig(now, was, strchr(v->sig, ']') + 1, strchr(w->sig, ']') + 1)) {
                refuse("variable type", CB_SAY_GLOBAL_TYPE, var_name(v->link), say(w->sig), say(v->sig));
                continue;
            }
            int64_t el, n = atoll(v->sig + 1);
            int al;
            sig_size(now, strchr(v->sig, ']') + 1, &el, &al);
            v->size = el * n;
            if (v->size > cap) {
                refuse(v->constant ? "constant array" : "array", CB_SAY_GLOBAL_TYPE, var_name(v->link), say(w->sig), say(v->sig));
                continue;
            }
            if (v->size > w->size && v->inited) { v->again = 1; v->from = w->size; }
        } else v->size = w->size;
        v->define = 0;
        v->room = cap - v->size;
        int64_t which = v->cls == 2 && v->init != w->init ? shifted(w->table, v->table) : -1;
        if (which >= 0) { refuse("table", "%s: its element %lld is in another place now, and something may point to it; add new ones at the end", var_name(v->link), (long long)which); continue; }
        if (v->cls == 2 && (v->init != w->init || v->unsure)) { v->again = 1; v->from = 0; }
    }
    for (int i = 0; i < was->nvars; i++) {
        LVar *w = was->vars[i];
        if (!w->cls || w->moved || nmap_get(&now->vmap, w->link)) continue;
        w->gone = 1;
        w->define = w->again = 0;
        PUSH(now->vars, now->nvars, w);
        nmap_put(&now->vmap, w->link, w);
    }
    for (int i = 0; i < now->nfuncs; i++) {
        LFunc *f = now->funcs[i], *w = nmap_get(&was->fmap, f->link);
        if (!w || !w->stub) continue;
        if (!f->defined || !was->threads || !strcmp(f->sig, w->sig) || same_sig(now, was, f->sig, w->sig)) continue;
        refuse("function", "%s is called through pointers and takes or returns something else now, and other threads may be about to call it; give it a new name", f->link);
    }
    for (int i = 0; i < was->nfuncs; i++) {
        LFunc *w = was->funcs[i];
        if (!w->stub || w->moved || nmap_get(&now->fmap, w->link)) continue;
        w->defined = w->taken = 0;
        w->gone = 1;
        w->old_stub = 1;
        PUSH(now->funcs, now->nfuncs, w);
        nmap_put(&now->fmap, w->link, w);
    }
    for (int i = 0; i < was->ntypes; i++) {
        LType *w = was->types[i];
        if (nmap_get(&now->tmap, w->key)) continue;
        int taken = 0;
        for (int k = 0; k < now->ntypes && !taken; k++) taken = now->types[k]->old == w;
        if (taken) continue;
        w->flags |= LT_GONE;
        w->laid = 1;
        PUSH(now->types, now->ntypes, w);
        nmap_put(&now->tmap, w->key, w);
    }
    now->libs = was->libs;
    now->nlibs = was->nlibs;
    now->threads |= was->threads;
    *out = ref;
    return nref;
}

/* ---------- for the compiler ---------- */
void cl_plan(LProg *p) {
    for (int i = 0; i < p->ntypes; i++) {
        LType *t = p->types[i];
        t->plan = NULL;
        if (t->kind == 'e' || t->flags & (LT_MULTI | LT_GONE)) continue;
        if (t->moved) {
            Buf b = { 0 };
            buf_printf(&b, "L\t%s\t%lld %d ", t->key, (long long)t->size, t->align);
            for (int k = 0; k < t->nf; k++) buf_printf(&b, "%lld,", (long long)t->f[k].bit);
            buf_puts(&b, "\n");
            t->plan = b.p;
        } else if (t->spare > 0 && t->nf) t->plan = xfmt("S\t%s\t%lld\n", t->key, (long long)t->spare);
    }
}

/* ---------- what a program runs with, in a file ---------- */
char *cl_save(LProg *p) {
    Buf b = { 0 };
    buf_printf(&b, "H\t%d\n", p->threads);
    for (int i = 0; i < p->nlibs; i++) buf_printf(&b, "L\t%s\n", p->libs[i]);
    for (int i = 0; i < p->ncbang; i++) buf_printf(&b, "C\t%s\n", p->cbang[i]);
    for (int i = 0; i < p->nglobs; i++) if (*p->globs[i].sig != '?') buf_printf(&b, "B\t%s\t%s\t%d\t%s\n", p->globs[i].unit, p->globs[i].name, p->globs[i].field, p->globs[i].sig);
    for (int i = 0; i < p->nours; i++) {
        const LOurs *o = &p->ours[i];
        buf_printf(&b, "O\t%s\t%s\t%s\t%lld\t%d\t%lld\t%d", o->name, o->shown, o->dirty ? o->dirty_at : "", (long long)o->size, o->align, (long long)o->used, o->dirty);
        for (int k = 0; k < o->nf; k++) buf_printf(&b, "\t%s\t%lld\t%s", o->f[k].name, (long long)o->f[k].bit, o->f[k].sig);
        buf_puts(&b, "\n");
    }
    for (int i = 0; i < p->enums.cap; i++) if (p->enums.keys[i]) buf_printf(&b, "M\t%s\t%s\n", p->enums.keys[i], (const char *)p->enums.vals[i]);
    for (int i = 0; i < p->ntypes; i++) {
        LType *t = p->types[i];
        if (t->kind == 'e') { buf_printf(&b, "E\t%s\t%lld\t%s\n", t->key, (long long)t->size, t->body); continue; }
        buf_printf(&b, "T\t%s\t%c\t%d\t%d\t%d\t%lld\t%d\t%lld\t%lld\t%d\t", t->key, t->kind, t->flags, t->pack, t->align_attr, (long long)t->size, t->align, (long long)t->spare_at, (long long)t->spare, t->moved);
        for (int k = 0; k < t->nf; k++) buf_printf(&b, "%lld,", (long long)t->f[k].bit);
        buf_printf(&b, "\t%s\t%s\n", t->dirty_at ? t->dirty_at : "", t->body);
    }
    for (int i = 0; i < p->nvars; i++) {
        LVar *v = p->vars[i];
        buf_printf(&b, "V\t%s\t%s\t%d\t%d\t%d\t%d\t%lld\t%d\t%016llx\t%d\t%lld\t%s\t%s\n", v->link, v->at == v->link ? "" : v->at, v->gone, v->cls, v->constant, v->thread, (long long)v->size, v->align, (unsigned long long)v->init, v->inited | v->given << 1, (long long)v->room, v->table, v->sig);
    }
    for (int i = 0; i < p->nfuncs; i++) if (p->funcs[i]->stub) buf_printf(&b, "F\t%s\t%s\t%s\t%d\t%d\t%d\t%s\n", p->funcs[i]->link, p->funcs[i]->at, p->funcs[i]->lib, p->funcs[i]->slot, p->funcs[i]->gone, p->funcs[i]->isstatic, p->funcs[i]->sig);
    for (int i = 0; i < p->nctors; i++) buf_printf(&b, "I\t%s\n", p->ctors[i]);
    for (int i = 0; i < p->nran; i++) buf_printf(&b, "J\t%s\n", p->ran[i]);
    for (int i = 0; i < p->nunits; i++) buf_printf(&b, "G\t%s\t%s\n", p->units[i]->name, p->units[i]->text);
    return b.p;
}

int cl_dirty(const LType *t) { return (t->flags & LT_DIRTY) != 0; }
static LProg *running(const char *state) {
    static char *path;
    static LProg *p;
    if (!path || strcmp(path, state)) {
        char *text = read_file(state, NULL);
        path = xstrdup(state);
        p = text ? cl_load(text) : NULL;
    }
    return p;
}
const LType *cl_held(const char *state, const char *name) {
    const LProg *p = running(state);
    for (int i = 0; p && i < p->ntypes; i++) if (is_held(p->types[i], name)) return p->types[i];
    return NULL;
}
const LType *cl_type(const char *state, const char *key) {
    LProg *p = running(state);
    const LType *t = p ? nmap_get(&p->tmap, key) : NULL;
    return t && t->kind == 's' && t->nf && t->flags & LT_HELD ? t : NULL;
}
const char *cl_added(LProg *now, LProg *was, int i) {
    const LOurs *o = &now->ours[i];
    if (!o->added) return NULL;
    if (o->dirty) return o->dirty_at;
    for (int k = 0; k < was->nours; k++) if (!strcmp(was->ours[k].shown, o->old) && was->ours[k].dirty) return was->ours[k].dirty_at;
    return NULL;
}

LProg *cl_load(const char *s) {
    LProg *p = xalloc(sizeof *p);
    while (*s) {
        const char *eol = strchr(s, '\n'), *q = s + 2;
        if (!eol) eol = s + strlen(s);
        switch (*s) {
        case 'H': p->threads = atoi(q); break;
        case 'L': { const char *l = next_tab(&q); PUSH(p->libs, p->nlibs, l); break; }
        case 'C': { const char *l = next_tab(&q); PUSH(p->cbang, p->ncbang, l); break; }
        case 'B': {
            LGlob g = { .unit = next_tab(&q) };
            g.name = next_tab(&q);
            g.field = atoi(next_tab(&q));
            g.sig = str(q, (size_t)(eol - q));
            PUSH(p->globs, p->nglobs, g);
            break;
        }
        case 'O': {
            LOurs o = { .name = next_tab(&q) };
            o.shown = next_tab(&q);
            o.dirty_at = next_tab(&q);
            o.size = atoll(next_tab(&q));
            o.align = atoi(next_tab(&q));
            o.used = atoll(next_tab(&q));
            o.dirty = atoi(next_tab(&q));
            while (q < eol) {
                LField f = { .name = next_tab(&q), .width = -1 };
                f.bit = atoll(next_tab(&q));
                f.sig = next_tab(&q);
                PUSH(o.f, o.nf, f);
            }
            PUSH(p->ours, p->nours, o);
            break;
        }
        case 'M': { const char *key = next_tab(&q); nmap_put(&p->enums, key, str(q, (size_t)(eol - q))); break; }
        case 'I': { const char *l = next_tab(&q); PUSH(p->ctors, p->nctors, l); break; }
        case 'J': { const char *l = next_tab(&q); PUSH(p->ran, p->nran, l); break; }
        case 'G': read_unit(p, q, eol); break;
        case 'E': case 'T': {
            LType *t = xalloc(sizeof *t);
            t->key = next_tab(&q);
            t->laid = 1;
            if (*s == 'E') { t->kind = 'e'; t->size = t->align = atoi(next_tab(&q)); t->body = str(q, (size_t)(eol - q)); }
            else {
                t->kind = *next_tab(&q);
                t->flags = atoi(next_tab(&q));
                t->pack = atoi(next_tab(&q));
                t->align_attr = atoi(next_tab(&q));
                t->size = atoll(next_tab(&q));
                t->align = atoi(next_tab(&q));
                t->spare_at = atoll(next_tab(&q));
                t->spare = atoll(next_tab(&q));
                t->moved = atoi(next_tab(&q));
                const char *bits = next_tab(&q);
                t->dirty_at = next_tab(&q);
                t->body = str(q, (size_t)(eol - q));
                t->nf = read_body(t->body, &t->f);
                for (int i = 0; i < t->nf; i++) { t->f[i].bit = strtoll(bits, (char **)&bits, 10); if (*bits == ',') bits++; }
            }
            PUSH(p->types, p->ntypes, t);
            nmap_put(&p->tmap, t->key, t);
            break;
        }
        case 'V': {
            LVar *v = xalloc(sizeof *v);
            v->link = next_tab(&q);
            v->at = next_tab(&q);
            if (!*v->at) v->at = v->link;
            v->gone = atoi(next_tab(&q));
            v->cls = atoi(next_tab(&q));
            v->constant = atoi(next_tab(&q));
            v->thread = atoi(next_tab(&q));
            v->size = atoll(next_tab(&q));
            v->align = atoi(next_tab(&q));
            v->init = strtoull(next_tab(&q), NULL, 16);
            v->inited = atoi(next_tab(&q));
            v->given = v->inited >> 1;
            v->inited &= 1;
            v->room = atoll(next_tab(&q));
            v->table = next_tab(&q);
            v->sig = str(q, (size_t)(eol - q));
            PUSH(p->vars, p->nvars, v);
            nmap_put(&p->vmap, v->link, v);
            break;
        }
        case 'F': {
            LFunc *f = xalloc(sizeof *f);
            f->link = next_tab(&q);
            f->at = next_tab(&q);
            f->lib = next_tab(&q);
            f->slot = atoi(next_tab(&q));
            f->gone = atoi(next_tab(&q));
            f->isstatic = atoi(next_tab(&q));
            f->sig = str(q, (size_t)(eol - q));
            f->stub = f->defined = f->taken = 1;
            PUSH(p->funcs, p->nfuncs, f);
            nmap_put(&p->fmap, f->link, f);
            break;
        }
        }
        s = *eol ? eol + 1 : eol;
    }
    return p;
}
