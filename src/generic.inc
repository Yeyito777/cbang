/* Part of parse.c. Parse a template once for syntax, then parse the same
 * declaration with each requested set of bindings. Each instance gets a
 * fresh AST (checking mutates it). Never rewrite tokens or value names. */
typedef struct {
    const char *name;
    const char **params;
    int nparams, is_struct;
    Token *tokens;
    int start, end, ntokens;
} Generic;

static Generic *pattern;
static Instance *binding;

static int param_index(const char *name) {
    if (pattern)
        for (int i = 0; i < pattern->nparams; i++)
            if (!strcmp(pattern->params[i], name)) return i;
    return -1;
}

static int type_param(Token *t) {
    return t->kind == T_IDENT && param_index(t->text) >= 0;
}

/* Only during the syntax pass. On replay, const must qualify a real pointer. */
static int unbound_param(Type *ty) {
    return !binding && ty->kind == TY_NAMED && !ty->is_handle && param_index(ty->name) >= 0;
}

/* Called only for a named type, before name resolution. */
static void bind_type(Type *ty) {
    if (!binding) return;
    int i = param_index(ty->name);
    if (i >= 0) {
        Type *arg = binding->args[i];
        if (ty->is_handle && (arg->kind != TY_NAMED || arg->is_handle))
            diag(ty->loc, "%s@ needs a struct type in '%s'", ty->name, binding->name);
        /* Each use needs its own pointer chain: const qualification and
         * type resolution both change nodes in place. */
        Loc loc = ty->loc;
        int handle = ty->is_handle;
        for (;;) {
            *ty = *arg;
            ty->loc = loc;
            if (arg->kind != TY_PTR) break;
            ty->elem = xalloc(sizeof *ty);
            ty = ty->elem;
            arg = arg->elem;
        }
        ty->is_handle |= handle;
    } else if (pattern->is_struct && !strcmp(ty->name, pattern->name)) {
        ty->name = binding->name;  /* Node@ next inside Node */
    }
}

static const char *pool_type(const char *name, Loc loc) {
    if (!binding) return name;
    Type ty = { .kind = TY_NAMED, .name = name, .loc = loc };
    bind_type(&ty);
    if (ty.kind == TY_NAMED && !ty.is_handle) return ty.name;
    diag(loc, "%s must name a struct in '%s'", name, binding->name);
    return name;
}

static void bind_call(Expr *e) {
    if (!binding) return;
    if (!pattern->is_struct && !strcmp(e->name, pattern->name))
        e->name = binding->name;  /* direct recursion */
    else if (!strcmp(e->name, "count") && e->nargs == 1 && e->args[0]->kind == EX_IDENT)
        e->args[0]->name = pool_type(e->args[0]->name, e->args[0]->loc);
}

/* 'instantiate' might also be an ordinary return type. A parameter list
 * followed by '{' belongs to a function, even when the list is empty. */
static int starts_instance(void) {
    if (peekn(1)->kind != T_IDENT || !is_tok(peekn(2), "(")) return 0;
    int k = 3;
    while (peekn(k)->kind != T_EOF && !is_tok(peekn(k), ")")) k++;
    return !is_tok(peekn(k + 1), "{");
}

static int parse_generic(void) {
    Token *t = peek();
    if (t->kind != T_IDENT) return 0;
    if (!strcmp(t->text, "instantiate") && starts_instance()) {
        advance();
        Instance *in = xalloc(sizeof *in);
        in->generic = expect_ident("a generic name");
        expect("(");
        if (!at(")")) {
            do {
                Type *arg = parse_type();
                PUSH(in->args, in->nargs, arg);
            } while (!panic_stop && accept(","));
        }
        expect(")");
        if (peek()->kind != T_IDENT || strcmp(peek()->text, "as")) {
            if (!panic_stop) diag(peek()->loc, "expected 'as' and a concrete name");
            panic_stop = 1;
            return 1;
        }
        advance();
        in->loc = peek()->loc;
        in->name = expect_ident("a concrete name");
        expect(";");
        PUSH(prog->instances, prog->ninstances, in);
        return 1;
    }
    if (strcmp(t->text, "generic") || !is_tok(peekn(1), "(")) return 0;
    advance();
    advance();
    Generic *g = xalloc(sizeof *g);
    pattern = g;
    do {
        Loc loc = peek()->loc;
        const char *param = expect_ident("a type parameter");
        if (param_index(param) >= 0) diag(loc, "type parameter '%s' is repeated", param);
        PUSH(g->params, g->nparams, param);
    } while (!panic_stop && accept(","));
    expect(")");
    g->tokens = toks;
    g->ntokens = ntoks;
    g->start = pos;
    Program scratch = {0}, *save = prog;
    prog = &scratch;
    if (!panic_stop) parse_toplevel();
    prog = save;
    pattern = NULL;
    if (panic_stop) return 1;
    g->end = pos;
    /* Inspect declarations, not the first two words: unsafe T f(...) is
     * a function too. Never replay a module or task as one instance. */
    if (scratch.nmodules || scratch.nstructs + scratch.nfuncs != 1) {
        diag(t->loc, "generic requires a function or struct");
        return 1;
    }
    g->is_struct = scratch.nstructs != 0;
    g->name = g->is_struct ? scratch.structs[0]->name : scratch.funcs[0]->name;
    for (int i = 0; i < g->nparams; i++)
        if (!strcmp(g->name, g->params[i]))
            diag(t->loc, "generic '%s' shares its name with a type parameter", g->name);
    if (nmap_get(&prog->generics, g->name)) diag(t->loc, "generic '%s' is defined twice", g->name);
    nmap_put(&prog->generics, g->name, g);
    return 1;
}

/* All files have been parsed. Instances are finite, explicit and independent
 * of file order. The checker sees ordinary declarations with stable names. */
void cb_specialize(Program *p) {
    for (int i = 0; i < p->ninstances; i++) {
        Instance *in = p->instances[i];
        Generic *g = nmap_get(&p->generics, in->generic);
        if (!g) {
            diag(in->loc, "unknown generic '%s'", in->generic);
            continue;
        }
        if (in->nargs != g->nparams) {
            diag(in->loc, "'%s' expects %d type arguments, got %d", g->name, g->nparams, in->nargs);
            continue;
        }
        prog = p;
        toks = g->tokens;
        ntoks = g->ntokens;
        pos = g->start;
        panic_stop = 0;
        pattern = g;
        binding = in;
        int ns = p->nstructs, nf = p->nfuncs;
        int before = cb_nerrors;
        parse_toplevel();
        diag_instance(in, before);
        binding = NULL;
        pattern = NULL;
        if (panic_stop || pos != g->end ||
            p->nstructs != ns + g->is_struct || p->nfuncs != nf + !g->is_struct) {
            if (cb_nerrors == before) diag(in->loc, "could not specialize '%s' as '%s'", g->name, in->name);
            return;
        }
        if (g->is_struct) {
            StructDecl *sd = p->structs[p->nstructs - 1];
            sd->instance = in;
            sd->name = in->name;
            sd->loc = in->loc;
        } else {
            Func *f = p->funcs[p->nfuncs - 1];
            f->instance = in;
            f->name = in->name;
            f->loc = in->loc;
        }
    }
}
