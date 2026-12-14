#include "cbang.h"

static Token *toks;
static int pos, ntoks;
static Program *prog;
static int panic_stop;

static Token *peek(void) { return &toks[pos]; }
static Token *peekn(int k) { return &toks[pos + k < ntoks ? pos + k : ntoks - 1]; }
static Token *advance(void) { Token *t = &toks[pos]; if (pos < ntoks - 1) pos++; return t; }

static int is_tok(Token *t, const char *s) {
    return (t->kind == T_PUNCT || t->kind == T_KW) && !strcmp(t->text, s);
}
static int at(const char *s) { return is_tok(peek(), s); }
static int accept(const char *s) { if (at(s)) { advance(); return 1; } return 0; }

static void expect(const char *s) {
    if (panic_stop) return;         /* one syntax error per file; the rest would be noise */
    if (accept(s)) return;
    Token *t = peek();
    diag(t->loc, "expected '%s' but found '%s'", s, t->text);
    panic_stop = 1;
}

static const char *expect_ident(const char *what) {
    Token *t = peek();
    if (panic_stop) return "_error_";
    if (t->kind == T_IDENT) { advance(); return t->text; }
    diag(t->loc, "expected %s but found '%s'", what, t->text);
    panic_stop = 1;
    return "_error_";
}

static Expr *new_expr(int kind, Loc loc) {
    Expr *e = xalloc(sizeof *e);
    e->kind = kind;
    e->loc = loc;
    return e;
}

static Stmt *new_stmt(int kind, Loc loc) {
    Stmt *s = xalloc(sizeof *s);
    s->kind = kind;
    s->loc = loc;
    return s;
}

static Expr *parse_expr(void);
static Expr *parse_ternary(void);
static Stmt *parse_stmt(void);
static Stmt *parse_block(void);

static int is_type_kw(Token *t) {
    return t->kind == T_KW && (!strcmp(t->text, "int") || !strcmp(t->text, "float") ||
                               !strcmp(t->text, "bool") || !strcmp(t->text, "void") ||
                               !strcmp(t->text, "byte") ||
                               !strcmp(t->text, "Error"));
}

/* type := ('int'|'float'|'bool'|'void'|'Error'|IDENT) '@'? */
static Type *parse_type(void) {
    Token *t = advance();
    Type *ty = xalloc(sizeof *ty);
    ty->loc = t->loc;
    if (t->kind == T_KW) {
        if (!strcmp(t->text, "int")) ty->kind = TY_INT;
        else if (!strcmp(t->text, "float")) ty->kind = TY_FLOAT;
        else if (!strcmp(t->text, "bool")) ty->kind = TY_BOOL;
        else if (!strcmp(t->text, "byte")) ty->kind = TY_BYTE;
        else if (!strcmp(t->text, "void")) ty->kind = TY_VOID;
        else if (!strcmp(t->text, "Error")) ty->kind = TY_ERR;
        else { diag(t->loc, "expected a type but found '%s'", t->text); panic_stop = 1; ty->kind = TY_BAD; }
        if (at("@")) { diag(peek()->loc, "only struct types can be referenced with '@'"); advance(); }
        return ty;
    }
    if (t->kind != T_IDENT) {
        diag(t->loc, "expected a type but found '%s'", t->text);
        panic_stop = 1;
        ty->kind = TY_BAD;
        return ty;
    }
    ty->kind = TY_NAMED;
    ty->name = t->text;
    if (accept("@")) ty->is_handle = 1;
    return ty;
}

/* `T[] name` outside a parameter list: say why, instead of a syntax error */
static int reject_view_here(Type *ty) {
    if (!(at("[") && is_tok(peekn(1), "]"))) return 0;
    diag(peek()->loc, "a view like `%s[]` exists only as a function parameter; memory holds arrays of a fixed length, written `%s name[N]`",
         ty->kind == TY_NAMED ? ty->name : "int", ty->kind == TY_NAMED ? ty->name : "int");
    panic_stop = 1;
    return 1;
}

/* In a[H][W], the first suffix is the outermost array. Only a global
 * may have a growable outer dimension. */
static Type *parse_array_suffix(Type *base, int local, int global) {
    Type *result = base, **next = &result;
    int rank = 0;
    while (!panic_stop && at("[")) {
        if (++rank > 16) { diag(peek()->loc, "at most 16 array dimensions"); panic_stop = 1; break; }
        Type *arr = xalloc(sizeof *arr);
        arr->loc = advance()->loc;
        arr->kind = TY_ARRAY;
        if (accept("*")) {
            if (!global || rank != 1) diag(arr->loc, "[*] is only for the first dimension of a global");
            arr->kind = TY_VECTOR;
        } else if (at("]") && local && rank == 1) arr->count = -1;
        else arr->count_expr = parse_ternary();
        expect("]");
        *next = arr;
        next = &arr->elem;
    }
    *next = base;
    return result;
}

static int starts_decl(void) {
    Token *t = peek();
    if (is_type_kw(t)) return 1;
    if (t->kind != T_IDENT) return 0;
    Token *n = peekn(1);
    if (n->kind == T_IDENT) return 1;
    if (is_tok(n, "@") && peekn(2)->kind == T_IDENT) return 1;
    return 0;
}

static Expr *parse_primary(void) {
    Token *t = peek();
    Expr *e;
    switch (t->kind) {
    case T_INT:
        advance();
        e = new_expr(EX_INT, t->loc);
        e->ival = t->ival;
        return e;
    case T_FLOAT:
        advance();
        e = new_expr(EX_FLOAT, t->loc);
        e->fval = t->fval;
        return e;
    case T_STR:
        advance();
        e = new_expr(EX_STR, t->loc);
        e->name = t->text;
        return e;
    case T_IDENT:
        advance();
        if (at("(")) {
            advance();
            e = new_expr(EX_CALL, t->loc);
            e->name = t->text;
            if (!at(")")) {
                do {
                    Expr *a = parse_expr();
                    PUSH(e->args, e->nargs, a);
                } while (!panic_stop && accept(","));
            }
            expect(")");
            return e;
        }
        e = new_expr(EX_IDENT, t->loc);
        e->name = t->text;
        return e;
    default:
        break;
    }
    if (accept("true")) { e = new_expr(EX_BOOL, t->loc); e->ival = 1; return e; }
    if (accept("false")) { e = new_expr(EX_BOOL, t->loc); e->ival = 0; return e; }
    if (accept("null")) return new_expr(EX_NULL, t->loc);
    if (accept("(")) {
        e = parse_expr();
        expect(")");
        return e;
    }
    diag(t->loc, "expected an expression but found '%s'", t->text);
    panic_stop = 1;
    advance();
    e = new_expr(EX_INT, t->loc);
    return e;
}

static Expr *parse_postfix(void) {
    Expr *e = parse_primary();
    while (!panic_stop) {
        Token *t = peek();
        if (accept(".")) {
            Expr *f = new_expr(EX_FIELD, t->loc);
            f->a = e;
            f->name = expect_ident("a field name");
            e = f;
        } else if (accept("[")) {
            Expr *ix = new_expr(EX_INDEX, t->loc);
            ix->a = e;
            ix->b = parse_expr();
            expect("]");
            e = ix;
        } else break;
    }
    return e;
}

static Expr *parse_unary(void) {
    Token *t = peek();
    if (at("-") || at("!") || at("~")) {
        advance();
        Expr *e = new_expr(EX_UNARY, t->loc);
        e->op = t->text;
        e->a = parse_unary();
        return e;
    }
    if (at("(") && is_type_kw(peekn(1)) && is_tok(peekn(2), ")")) {
        advance();
        Expr *e = new_expr(EX_CAST, t->loc);
        e->cast_to = parse_type();
        expect(")");
        e->a = parse_unary();
        return e;
    }
    if (accept("try")) {
        /* in operand position, try covers just this operand: a * try f(x) */
        Expr *e = new_expr(EX_TRY, t->loc);
        e->a = parse_unary();
        return e;
    }
    if (at("new") && is_tok(peekn(1), ".")) {
        /* inside migrate, `new` names the value being built */
        advance();
        Expr *e = new_expr(EX_IDENT, t->loc);
        e->name = "new";
        while (!panic_stop) {
            Token *d = peek();
            if (accept(".")) {
                Expr *f = new_expr(EX_FIELD, d->loc);
                f->a = e;
                f->name = expect_ident("a field name");
                e = f;
            } else if (accept("[")) {
                Expr *ix = new_expr(EX_INDEX, d->loc);
                ix->a = e;
                ix->b = parse_expr();
                expect("]");
                e = ix;
            } else break;
        }
        return e;
    }
    if (accept("new")) {
        Expr *e = new_expr(EX_NEW, t->loc);
        e->name = expect_ident("a struct name after 'new'");
        return e;
    }
    return parse_postfix();
}

static int binary_prec(Token *t) {
    if (t->kind != T_PUNCT) return -1;
    static const struct { const char *op; int prec; } table[] = {
        { "||", 1 }, { "&&", 2 }, { "|", 3 }, { "^", 4 }, { "&", 5 },
        { "==", 6 }, { "!=", 6 }, { "<", 7 }, { "<=", 7 }, { ">", 7 }, { ">=", 7 },
        { "<<", 8 }, { ">>", 8 }, { "+", 9 }, { "-", 9 }, { "*", 10 }, { "/", 10 }, { "%", 10 },
        { NULL, 0 }
    };
    for (int i = 0; table[i].op; i++)
        if (!strcmp(t->text, table[i].op)) return table[i].prec;
    return -1;
}

static Expr *parse_binary(int min_prec) {
    Expr *lhs = parse_unary();
    while (!panic_stop) {
        Token *t = peek();
        int prec = binary_prec(t);
        if (prec < min_prec || prec < 0) break;
        advance();
        Expr *rhs = parse_binary(prec + 1);
        Expr *e = new_expr(EX_BINARY, t->loc);
        e->op = t->text;
        e->a = lhs;
        e->b = rhs;
        lhs = e;
    }
    return lhs;
}

static Expr *parse_ternary(void) {
    Expr *cond = parse_binary(1);
    Token *t = peek();
    if (accept("?")) {
        Expr *e = new_expr(EX_COND, t->loc);
        e->a = cond;
        e->b = parse_expr();
        expect(":");
        e->c = parse_ternary();
        return e;
    }
    return cond;
}

/* `catch {` and `catch (name) {` belong to the enclosing statement */
static int catch_is_block(void) {
    if (!at("catch")) return 0;
    if (is_tok(peekn(1), "{")) return 1;
    return is_tok(peekn(1), "(") && peekn(2)->kind == T_IDENT && is_tok(peekn(3), ")") &&
           is_tok(peekn(4), "{");
}

/* expr := 'try' expr | ternary ('catch' ternary)? */
static Expr *parse_expr(void) {
    Token *t = peek();
    if (accept("try")) {
        Expr *e = new_expr(EX_TRY, t->loc);
        e->a = parse_expr();
        return e;
    }
    Expr *e = parse_ternary();
    if (at("catch") && !catch_is_block()) {
        Token *c = advance();
        Expr *x = new_expr(EX_CATCH, c->loc);
        x->a = e;
        x->b = parse_ternary();
        return x;
    }
    return e;
}

static Var *new_var(const char *name, Type *type, Loc loc) {
    Var *v = xalloc(sizeof *v);
    v->name = name;
    v->type = type;
    v->loc = loc;
    return v;
}

static const char *assign_ops[] = { "=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", NULL };

/* a statement with no trailing ';' and no handlers: decl, assignment, call, return, fail, free */
static Stmt *parse_simple(void) {
    Token *t = peek();
    if (accept("return")) {
        Stmt *s = new_stmt(ST_RETURN, t->loc);
        if (!at(";") && !at("catch")) s->e = parse_expr();
        return s;
    }
    if (accept("fail")) {
        Stmt *s = new_stmt(ST_FAIL, t->loc);
        s->e = parse_expr();
        return s;
    }
    if (accept("free")) {
        Stmt *s = new_stmt(ST_FREE, t->loc);
        s->e = parse_expr();
        return s;
    }
    if (starts_decl()) {
        Stmt *s = new_stmt(ST_DECL, t->loc);
        Type *ty = parse_type();
        if (reject_view_here(ty)) return s;
        Token *nt = peek();
        const char *name = expect_ident("a variable name");
        ty = parse_array_suffix(ty, 1, 0);
        s->decl_type = ty;
        s->var = new_var(name, ty, nt->loc);
        if (accept("=")) {
            if (at("{")) {
                /* an array's values, in order; the rest stay zero */
                advance();
                s->has_inits = 1;
                while (!panic_stop && !at("}")) {
                    Expr *v = parse_expr();
                    PUSH(s->inits, s->ninits, v);
                    if (!accept(",")) break;
                }
                expect("}");
            } else s->e = parse_expr();
        }
        return s;
    }
    Expr *e = parse_expr();
    Token *o = peek();
    if (o->kind == T_PUNCT) {
        for (int i = 0; assign_ops[i]; i++) {
            if (!strcmp(o->text, assign_ops[i])) {
                advance();
                Stmt *s = new_stmt(ST_ASSIGN, o->loc);
                s->lhs = e;
                s->op = assign_ops[i];
                s->e = parse_expr();
                return s;
            }
        }
        if (!strcmp(o->text, "++") || !strcmp(o->text, "--")) {
            advance();
            Stmt *s = new_stmt(ST_ASSIGN, o->loc);
            s->lhs = e;
            s->op = o->text[0] == '+' ? "+=" : "-=";
            s->e = new_expr(EX_INT, o->loc);
            s->e->ival = 1;
            return s;
        }
    }
    Stmt *s = new_stmt(ST_EXPR, e->loc);
    s->e = e;
    return s;
}

/* 'try'? simple ('catch' ('(' name ')')? block)? */
static Stmt *parse_handled(int need_semi) {
    int is_try = 0;
    Token *t = peek();
    if (at("try")) {
        /* statement-level try covers the whole statement, including its left-hand side */
        advance();
        is_try = 1;
    }
    Stmt *s = parse_simple();
    s->is_try = is_try;
    if (panic_stop) return s;
    if (catch_is_block()) {
        advance();
        if (is_try) diag(t->loc, "a statement cannot have both 'try' and a 'catch' block");
        if (accept("(")) {
            Token *nt = peek();
            s->catch_name = expect_ident("a name for the caught Error");
            s->catch_var = new_var(s->catch_name, NULL, nt->loc);
            expect(")");
        }
        s->catch_block = parse_block();
        if (need_semi) accept(";");
        return s;
    }
    if (need_semi) expect(";");
    return s;
}

static Stmt *parse_block(void) {
    Token *t = peek();
    Stmt *b = new_stmt(ST_BLOCK, t->loc);
    expect("{");
    while (!panic_stop && !at("}") && peek()->kind != T_EOF) {
        Stmt *s = parse_stmt();
        PUSH(b->body, b->nbody, s);
    }
    expect("}");
    return b;
}

static Stmt *parse_stmt(void) {
    Token *t = peek();
    if (accept("parallel")) {
        /* parallel for (...) body   or   parallel { job; job; } */
        if (!at("for") && !at("{")) {
            diag(peek()->loc, "'parallel' is followed by 'for' or by a { block } of jobs");
            panic_stop = 1;
            return new_stmt(ST_BLOCK, t->loc);
        }
        Stmt *s = parse_stmt();
        s->is_parallel = 1;
        s->loc = t->loc;
        return s;
    }
    if (at("{")) return parse_block();
    if (accept("if")) {
        Stmt *s = new_stmt(ST_IF, t->loc);
        expect("(");
        s->e = parse_expr();
        expect(")");
        s->then = parse_stmt();
        if (accept("else")) s->els = parse_stmt();
        return s;
    }
    if (accept("while")) {
        Stmt *s = new_stmt(ST_WHILE, t->loc);
        expect("(");
        s->e = parse_expr();
        expect(")");
        s->then = parse_stmt();
        return s;
    }
    if (accept("for")) {
        expect("(");
        if (starts_decl()) {
            /* for (Type@ name in Type): visit every live object in a pool */
            int save = pos;
            Type *ty = parse_type();
            Token *nt = peek();
            if (nt->kind == T_IDENT && is_tok(peekn(1), "in")) {
                advance();
                advance();
                Stmt *s = new_stmt(ST_FOREACH, t->loc);
                s->decl_type = ty;
                s->var = new_var(nt->text, ty, nt->loc);
                s->pool_name = expect_ident("a struct name after 'in'");
                expect(")");
                s->then = parse_stmt();
                return s;
            }
            pos = save;
        }
        Stmt *s = new_stmt(ST_FOR, t->loc);
        if (!at(";")) s->init = parse_handled(0);
        expect(";");
        if (!at(";")) s->e = parse_expr();
        expect(";");
        if (!at(")")) s->step = parse_handled(0);
        expect(")");
        s->then = parse_stmt();
        return s;
    }
    if (accept("switch")) {
        Stmt *s = new_stmt(ST_SWITCH, t->loc);
        expect("(");
        s->e = parse_expr();
        expect(")");
        expect("{");
        while (!panic_stop && !at("}") && peek()->kind != T_EOF) {
            Case *c = xalloc(sizeof *c);
            c->loc = peek()->loc;
            if (accept("default")) c->is_default = 1;
            else {
                expect("case");
                do {
                    Expr *l = parse_ternary();
                    PUSH(c->labels, c->nlabels, l);
                } while (!panic_stop && accept(","));
            }
            expect(":");
            while (!panic_stop && !at("case") && !at("default") && !at("}") && peek()->kind != T_EOF) {
                Stmt *b = parse_stmt();
                PUSH(c->body, c->nbody, b);
            }
            PUSH(s->cases, s->ncases, c);
        }
        expect("}");
        return s;
    }
    if (accept("break")) { expect(";"); return new_stmt(ST_BREAK, t->loc); }
    if (accept("continue")) { expect(";"); return new_stmt(ST_CONTINUE, t->loc); }
    if (accept(";")) return new_stmt(ST_BLOCK, t->loc);
    return parse_handled(1);
}

static void parse_struct(void) {
    StructDecl *sd = xalloc(sizeof *sd);
    sd->loc = peek()->loc;
    sd->name = expect_ident("a struct name");
    sd->is_old = prog->is_old;
    expect("{");
    while (!panic_stop && !at("}") && peek()->kind != T_EOF) {
        Field *f = xalloc(sizeof *f);
        Type *ty = parse_type();
        if (reject_view_here(ty)) break;
        f->loc = peek()->loc;
        f->name = expect_ident("a field name");
        f->type = parse_array_suffix(ty, 0, 0);
        if (at("=") && is_tok(peekn(1), "{")) { diag(peek()->loc, "a field's array cannot be given values here; fill it after `new`"); panic_stop = 1; break; }
        if (accept("=")) f->def = parse_expr();
        expect(";");
        PUSH(sd->fields, sd->nfields, f);
    }
    expect("}");
    accept(";");
    PUSH(prog->structs, prog->nstructs, sd);
}

static void parse_enum(void) {
    EnumDecl *ed = xalloc(sizeof *ed);
    ed->loc = peek()->loc;
    ed->name = expect_ident("an enum name");
    ed->is_old = prog->is_old;
    expect("{");
    while (!panic_stop && !at("}") && peek()->kind != T_EOF) {
        const char *m = expect_ident("an enum member");
        PUSH(ed->members, ed->n, m);
        if (!accept(",")) break;
    }
    expect("}");
    accept(";");
    PUSH(prog->enums, prog->nenums, ed);
}

static void parse_toplevel(void) {
    Token *t = peek();
    if (accept("struct")) { parse_struct(); return; }
    if (accept("enum")) { parse_enum(); return; }
    if (accept("error")) {
        do {
            ErrorDecl *ed = xalloc(sizeof *ed);
            ed->loc = peek()->loc;
            ed->name = expect_ident("an error name");
            PUSH(prog->errors, prog->nerrors, ed);
        } while (!panic_stop && accept(","));
        expect(";");
        return;
    }
    if (accept("const")) {
        ConstDecl *cd = xalloc(sizeof *cd);
        cd->type = parse_type();
        cd->loc = peek()->loc;
        cd->name = expect_ident("a constant name");
        expect("=");
        cd->value = parse_expr();
        expect(";");
        PUSH(prog->consts, prog->nconsts, cd);
        return;
    }
    if (accept("migrate")) {
        Func *f = xalloc(sizeof *f);
        f->loc = t->loc;
        f->is_migrate = 1;
        Token *nt = peek();
        if (nt->kind == T_IDENT) { advance(); f->mig_type = nt->text; }
        else { diag(nt->loc, "expected a struct name (or 'state') after 'migrate'"); panic_stop = 1; return; }
        f->name = xfmt("migrate %s", f->mig_type);
        expect("(");
        f->mig_old = expect_ident("a name for the old value");
        expect(",");
        if (accept("new")) f->mig_new = "new";
        else f->mig_new = expect_ident("a name for the new value");
        expect(")");
        f->body = parse_block();
        f->ret = ty_prim(TY_VOID);
        PUSH(prog->migrates, prog->nmigrates, f);
        return;
    }
    Func *fn_attr = NULL;
    if (at("depth")) {
        advance();
        fn_attr = xalloc(sizeof *fn_attr);
        fn_attr->has_depth = 1;
        expect("(");
        fn_attr->depth_expr = parse_ternary();
        expect(")");
        if (panic_stop) return;
    }
    if (!is_type_kw(peek()) && peek()->kind != T_IDENT) {
        diag(t->loc, "expected a declaration but found '%s'", t->text);
        panic_stop = 1;
        return;
    }
    Type *ty = parse_type();
    if (reject_view_here(ty)) return;
    Token *nt = peek();
    const char *name = expect_ident("a name");
    if (panic_stop) return;
    if (at("(")) {
        advance();
        Func *f = fn_attr ? fn_attr : xalloc(sizeof *f);
        f->name = name;
        f->ret = ty;
        f->loc = nt->loc;
        if (!at(")")) {
            do {
                /* `const T[] name` and `T[] name` are views of an array */
                int is_const = accept("const");
                Type *pt = parse_type();
                if (at("[") && is_tok(peekn(1), "]")) {
                    Type *view = xalloc(sizeof *view);
                    view->kind = TY_SLICE;
                    view->elem = pt;
                    view->readonly = is_const;
                    view->loc = advance()->loc;
                    advance();
                    pt = view;
                } else if (is_const) {
                    diag(peek()->loc, "'const' applies to array views only: write `const %s[] name`", pt->kind == TY_NAMED ? pt->name : "T");
                    panic_stop = 1;
                }
                Token *pn = peek();
                const char *pname = expect_ident("a parameter name");
                if (at("[")) { diag(pn->loc, "to take an array, write the parameter as a view: `%s[] %s`", pt->kind == TY_NAMED ? pt->name : "int", pname); panic_stop = 1; }
                Var *v = new_var(pname, pt, pn->loc);
                PUSH(f->params, f->nparams, v);
            } while (!panic_stop && accept(","));
        }
        expect(")");
        if (panic_stop) return;
        f->body = parse_block();
        PUSH(prog->funcs, prog->nfuncs, f);
        return;
    }
    if (fn_attr) diag(nt->loc, "'depth' applies to functions only");
    /* a global: part of the program's state */
    Field *g = xalloc(sizeof *g);
    g->name = name;
    g->loc = nt->loc;
    g->type = parse_array_suffix(ty, 0, 1);
    if (at("=") && is_tok(peekn(1), "{")) {
        diag(peek()->loc, "only a local array can be given its values where it is declared; fill a global array in init, or copy() a local one into it");
        panic_stop = 1;
        return;
    }
    if (accept("=")) g->def = parse_expr();
    expect(";");
    PUSH(prog->globals, prog->nglobals, g);
}

/* The holder prints the physical schema. Reassemble its private, single-field
 * row types and dense pools before checking a migration against the logical
 * layout. Their ! prefix can never be part of a source identifier. */
static void unpack_storage(Program *p) {
    NameMap rows = { 0 };
    int keep = 0;
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i];
        if (sd->name[0] != '!') { p->structs[keep++] = sd; continue; }
        if (sd->nfields != 1) { diag(sd->loc, "invalid storage schema"); return; }
        nmap_put(&rows, sd->name, sd->fields[0]->type);
    }
    p->nstructs = keep;
    for (int i = 0; i <= keep; i++) {
        int n = i == keep ? p->nglobals : p->structs[i]->nfields;
        Field **fields = i == keep ? p->globals : p->structs[i]->fields;
        for (int k = 0; k < n; k++) {
            Field *f = fields[k];
            Type **slot = &f->type;
            if (i == keep) {
                Type *elem = nmap_get(&rows, xfmt("!vec_%s", f->name));
                if (elem) { (*slot)->kind = TY_VECTOR; (*slot)->elem = elem; }
            }
            for (int depth = 0; (*slot)->kind == TY_ARRAY || (*slot)->kind == TY_VECTOR; depth++) {
                if (depth >= 16) { diag(f->loc, "invalid storage rank"); return; }
                slot = &(*slot)->elem;
                if ((*slot)->kind == TY_NAMED && (*slot)->name[0] == '!') {
                    Type *row = nmap_get(&rows, (*slot)->name);
                    if (!row) { diag(f->loc, "missing storage row"); return; }
                    *slot = row;
                }
            }
        }
    }
    nmap_clear(&rows);
}

void cb_parse(Program *p, const char *file, const char *src) {
    int before = cb_nerrors;
    toks = cb_lex(file, src, &ntoks);
    if (cb_nerrors != before) return;
    if (p->is_old) {
        int n = 0;
        for (int i = 0; i < ntoks; i++) {
            if (is_tok(&toks[i], "!") && i + 1 < ntoks && toks[i+1].kind == T_IDENT) {
                i++;
                toks[i].text = xfmt("!%s", toks[i].text);
            }
            toks[n++] = toks[i];
        }
        ntoks = n;
    }
    pos = 0;
    prog = p;
    panic_stop = 0;
    while (peek()->kind != T_EOF && !panic_stop) parse_toplevel();
    if (p->is_old && !panic_stop) unpack_storage(p);
}
