/* Resolve module members and expand registries into ordinary C! functions
 * before checking. No new runtime representation, indirect call or effect. */
#include "cbang.h"
#include "rt.h"

/* Keep source names in diagnostics and schemas. C symbols and the stack
 * report use an injective spelling, including for pre-existing cbm_ names. */
const char *cb_cname(const char *name) {
    const char *sep = strchr(name, ':');
    if (sep) return xfmt("cbm_%zu_%s_%s", (size_t)(sep - name),
                         xstrndup(name, (size_t)(sep - name)), sep + 2);
    return !strncmp(name, "cbm_", 4) ? xfmt("cbm_0_%s", name) : name;
}

static void resolve_type_name(Program *p, TypeRef ref) {
    if (strchr(*ref.name, ':')) {
        Module *owner = nmap_get(&p->private_types, *ref.name);
        if (owner && owner != ref.scope) diag(ref.loc, "'%s' is private to module %s", *ref.name, owner->name);
    } else if (ref.scope) {
        const char *full = nmap_get(&ref.scope->types, *ref.name);
        if (full) *ref.name = full;
    }
}

static void resolve_use(Program *p, ModuleRef ref) {
    Expr *e = ref.expr;
    if (!strchr(e->name, ':')) {
        if (e->kind == EX_CALL) {
            Func *f = nmap_get(&ref.scope->functions, e->name);
            /* The built-in counts a pool. A module method takes a value. */
            if (!strcmp(e->name, "count") && e->nargs == 1 && e->args[0]->kind == EX_IDENT) {
                Expr *arg = e->args[0];
                if (f) resolve_use(p, (ModuleRef){ ref.scope, arg });
                else resolve_type_name(p, (TypeRef){ ref.scope, &arg->name, arg->loc });
            }
            if (f) e->name = f->name;
        } else {
            const char *full = nmap_get(&ref.scope->values, e->name);
            Func *f = full ? NULL : nmap_get(&ref.scope->functions, e->name);
            if (full) e->name = full;
            else if (f && f->is_export) e->name = f->name;      /* its address, for C */
        }
    } else {
        Module *owner = nmap_get(&p->private_names, e->name);
        if (owner && owner != ref.scope) diag(e->loc, "'%s' is private to module %s", e->name, owner->name);
    }
}

static int member_order(const void *a, const void *b) {
    const Module *x = *(Module *const *)a, *y = *(Module *const *)b;
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    return strcmp(x->name, y->name);
}

static Expr *expr(int kind, Loc loc, const char *name) {
    Expr *e = xalloc(sizeof *e);
    e->kind = kind;
    e->loc = loc;
    e->name = name;
    return e;
}

/* R::f(i, args...) becomes switch (i) { case 0: return try A::f(args...);
 * ... default: fail OutOfBounds; }. Void methods need no return. */
static void dispatch(Program *p, Module *r, Func *f) {
    Var *id = xalloc(sizeof *id);
    id->type = ty_prim(TY_INT);
    id->loc = f->loc;
    id->name = "0";  /* impossible source identifier, emitted as l_0_N */
    PUSH(f->params, f->nparams, id);
    memmove(f->params + 1, f->params, sizeof *f->params * (size_t)(f->nparams - 1));
    f->params[0] = id;

    Stmt *sw = xalloc(sizeof *sw);
    sw->kind = ST_SWITCH;
    sw->loc = f->loc;
    sw->e = expr(EX_IDENT, f->loc, id->name);
    const char *method = strchr(f->name, ':') + 2;
    for (int i = 0; i <= r->nmembers; i++) {
        Case *c = xalloc(sizeof *c);
        Stmt *s = xalloc(sizeof *s);
        if (i < r->nmembers) {
            Module *m = r->members[i];
            Func *target = nmap_get(&m->functions, method);
            if (!target) {
                diag(m->loc, "module %s must implement %s", m->name, f->name);
                continue;
            }
            target->contract = f;
            c->loc = s->loc = m->loc;
            Expr *label = expr(EX_INT, m->loc, NULL);
            label->ival = i;
            PUSH(c->labels, c->nlabels, label);
            s->kind = f->ret->kind == TY_VOID ? ST_EXPR : ST_RETURN;
            s->is_try = 1;
            Expr *call = s->e = expr(EX_CALL, m->loc, target->name);
            for (int j = 1; j < f->nparams; j++) {
                Expr *arg = expr(EX_IDENT, m->loc, f->params[j]->name);
                PUSH(call->args, call->nargs, arg);
            }
        } else {
            c->loc = s->loc = f->loc;
            c->is_default = 1;
            s->kind = ST_FAIL;
            s->e = expr(EX_IDENT, f->loc, "OutOfBounds");
            s->e->ident_kind = ID_ERR;
            s->e->ival = CB_E_BOUNDS;
        }
        PUSH(c->body, c->nbody, s);
        PUSH(sw->cases, sw->ncases, c);
    }
    f->body = sw;
    PUSH(p->funcs, p->nfuncs, f);
}

void cb_modules(Program *p) {
    NameMap names = { 0 };
    for (int i = 0; i < p->nmodules; i++) {
        Module *m = p->modules[i];
        if (nmap_get(&names, m->name)) diag(m->loc, "module or registry %s is defined twice", m->name);
        nmap_put(&names, m->name, m);
    }
    for (int i = 0; i < p->nrefs; i++) resolve_use(p, p->refs[i]);
    for (int i = 0; i < p->ntrefs; i++) resolve_type_name(p, p->trefs[i]);
    for (int i = 0; i < p->nmodules; i++) {
        Module *m = p->modules[i];
        if (!m->registry) continue;
        Module *r = nmap_get(&names, m->registry);
        if (!r || !r->is_registry) diag(m->loc, "unknown registry '%s'", m->registry);
        else PUSH(r->members, r->nmembers, m);
    }
    nmap_clear(&names);
    if (cb_nerrors) return;
    for (int i = 0; i < p->nmodules; i++) {
        Module *r = p->modules[i];
        if (!r->is_registry) continue;
        if (!r->nmethods) diag(r->loc, "registry %s needs at least one method", r->name);
        if (r->nmembers > 1) qsort(r->members, (size_t)r->nmembers, sizeof *r->members, member_order);
        ConstDecl *count = xalloc(sizeof *count);
        count->name = xfmt("%s::count", r->name);
        count->loc = r->loc;
        count->type = ty_prim(TY_INT);
        count->value = expr(EX_INT, r->loc, NULL);
        /* Known even in a constant declared before the registry. */
        count->resolved = 1;
        count->i = count->value->ival = r->nmembers;
        PUSH(p->consts, p->nconsts, count);
        for (int j = 0; j < r->nmethods; j++) dispatch(p, r, r->methods[j]);
    }
}
