#include "cbang.h"
#include "cinc.h"

static Token *toks;
static int pos, ntoks;
static Program *prog;
static int panic_stop;
static Module *scope;

static int type_param(Token *t);
static int unbound_param(Type *ty);
static void bind_type(Type *ty);
static const char *pool_type(const char *name, Loc loc);
static void bind_call(Expr *e);

static Token *peek(void) { return &toks[pos]; }
static Token *peekn(int k) { return &toks[pos + k < ntoks ? pos + k : ntoks - 1]; }
static Token *advance(void) { Token *t = &toks[pos]; if (pos < ntoks - 1) pos++; return t; }

static int is_tok(Token *t, const char *s) {
    return (t->kind == T_PUNCT || t->kind == T_KW) && t->text[0] == s[0] && !strcmp(t->text, s);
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

static int64_t take_int(void) {
    if (panic_stop) return 0;
    if (peek()->kind != T_INT) { diag(peek()->loc, "expected a number but found '%s'", peek()->text); panic_stop = 1; return 0; }
    return advance()->ival;
}

static const char *qualified(const char *name) {
    if (!accept("::")) return name;
    return xfmt("%s::%s", name, expect_ident("a member name"));
}

static void remember_use(Expr *e) {
    if (scope || strchr(e->name, ':')) {
        ModuleRef ref = { scope, e };
        PUSH(prog->refs, prog->nrefs, ref);
    }
}

static void remember_type(const char **name, Loc loc) {
    if (!scope && !strchr(*name, ':')) return;
    TypeRef ref = { scope, name, loc };
    PUSH(prog->trefs, prog->ntrefs, ref);
}

/* Syntax nodes live as long as the compiler. Allocate them in batches
 * so walking a function touches fewer pages. */
static Expr *new_expr(int kind, Loc loc) {
    static Expr *next;
    static int left;
    if (!left) {
        left = 256;
        next = xalloc(sizeof *next * (size_t)left);
    }
    Expr *e = next++;
    left--;
    e->kind = kind;
    e->loc = loc;
    return e;
}

static Stmt *new_stmt(int kind, Loc loc) {
    static Stmt *next;
    static int left;
    if (!left) {
        left = 128;
        next = xalloc(sizeof *next * (size_t)left);
    }
    Stmt *s = next++;
    left--;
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

static Type *pointer_to(Type *elem, Loc loc) {
    Type *ty = xalloc(sizeof *ty);
    ty->kind = TY_PTR;
    ty->elem = elem;
    ty->loc = loc;
    return ty;
}

/* `const T*`: what is pointed to, the last * aside, is only read */
static int make_readonly(Type *ty) {
    if (ty->kind != TY_PTR) return unbound_param(ty);
    while (ty->elem->kind == TY_PTR) ty = ty->elem;
    ty->readonly = 1;
    return 1;
}

static Type *parse_base_type(void);

/* how many tokens from k on are stars, with `const` between them: T* const* */
static int stars_at(int k) {
    int n = 0;
    while (is_tok(peekn(k + n), "*") || (n && is_tok(peekn(k + n), "const") && is_tok(peekn(k + n + 1), "*"))) n++;
    return n;
}

/* type := 'const'? base ('*' ('const'? '*')*)?: `const T* const* p` points to pointers that are only read, to T that are only read */
static Type *parse_type(void) {
    Token *t = peek();
    int is_const = accept("const");
    Type *ty = parse_base_type();
    for (int n = panic_stop ? 0 : stars_at(0), fixed = 0; n; n--) {
        Token *s = advance();
        if (is_tok(s, "const")) { fixed = 1; continue; }
        ty = pointer_to(ty, s->loc);
        ty->readonly = fixed;
        fixed = 0;
    }
    if (is_const && !make_readonly(ty) && !panic_stop) {
        diag(t->loc, "'const' in front of a type is for what a pointer points to: `const %s*`", ty->kind == TY_NAMED ? ty->name : "T");
        panic_stop = 1;
    }
    return ty;
}

/* base := ('int'|'float'|'bool'|'void'|'Error'|IDENT) '@'? */
static Type *parse_base_type(void) {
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
    ty->name = qualified(t->text);
    if (accept("@")) ty->is_handle = 1;
    bind_type(ty);
    if (ty->kind == TY_NAMED) remember_type(&ty->name, t->loc);      /* a generic's parameter may be int */
    return ty;
}

/* Views and references outside a parameter list. */
static int reject_view_here(Type *ty) {
    if (panic_stop) return 1;
    if (at("&")) diag(peek()->loc, "a reference like `%s&` exists only as a function parameter", type_str(ty));
    else if (at("[") && is_tok(peekn(1), "]"))
        diag(peek()->loc, "a view like `%s[]` exists only as a function parameter; memory holds arrays of a fixed length, written `%s name[N]`",
             type_str(ty), type_str(ty));
    else return 0;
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

/* the value of a constant table: { 1, 2, { 3 } }, "text" for a row of bytes, [at] = and .field = to say which */
static Init *parse_init(void) {
    Init *in = xalloc(sizeof *in);
    in->loc = peek()->loc;
    if (!accept("{")) { in->e = parse_ternary(); return in; }
    while (!panic_stop && !at("}")) {
        const char *field = NULL;
        Expr *place = NULL;
        if (accept(".")) { field = expect_ident("a field name"); expect("="); }
        else if (accept("[")) { place = parse_ternary(); expect("]"); expect("="); }
        Init *item = parse_init();
        item->field = field;
        item->at = place;
        PUSH(in->items, in->n, item);
        if (!accept(",")) break;
    }
    expect("}");
    return in;
}

/* how many tokens the name at k takes: 3 for M::T, else 1 */
static int member_name_at(int k) {
    return peekn(k)->kind == T_IDENT && is_tok(peekn(k + 1), "::") && peekn(k + 2)->kind == T_IDENT ? 3 : 1;
}

/* `new T[n]`, for unsafe code: n of any type, beside `new Struct` for a handle */
static int new_memory(void) {
    Token *t = peek();
    int k = member_name_at(0);
    Token *n = peekn(k);
    return is_type_kw(t) || is_tok(t, "const") || (t->kind == T_IDENT && (is_tok(n, "[") || is_tok(n, "*") || (is_tok(n, "@") && (is_tok(peekn(k + 1), "[") || is_tok(peekn(k + 1), "*")))));
}

static int starts_decl(void) {
    Token *t = peek();
    if (is_type_kw(t) || is_tok(t, "const")) return 1;
    if (t->kind != T_IDENT) return 0;
    int in = is_tok(peekn(1), "::") && peekn(2)->kind == T_IDENT ? 2 : 0;      /* M::T */
    Token *n = peekn(in + 1);
    if (is_tok(n, "*") || (is_tok(n, "@") && is_tok(peekn(in + 2), "*"))) {     /* T* p: a product is not a statement */
        int k = in + (is_tok(n, "*") ? 1 : 2);
        k += stars_at(k);
        return peekn(k)->kind == T_IDENT && (is_tok(peekn(k + 1), "=") || is_tok(peekn(k + 1), ";") || is_tok(peekn(k + 1), "[") || is_tok(peekn(k + 1), "catch"));
    }
    if (n->kind == T_IDENT) return 1;
    if (is_tok(n, "@") && peekn(in + 2)->kind == T_IDENT) return 1;
    return 0;
}

/* Decimal magnitudes allowed only after unary minus. The int magnitude
 * fits in a token's int64_t, and hex tokens already hold their signed value. */
static int min_magnitude(Token *t) {
    return t->kind == T_LONG_MIN_MAG || (t->kind == T_INT && t->ival > INT32_MAX);
}

static Expr *parse_primary(void) {
    Token *t = peek();
    Expr *e;
    switch (t->kind) {
    case T_UINT: case T_ULONG:
        advance();
        e = new_expr(EX_CAST, t->loc);
        e->cast_to = ty_prim(t->kind == T_UINT ? TY_UINT : TY_ULONG);
        e->a = new_expr(EX_LONG, t->loc);
        e->a->ival = t->ival;
        return e;
    case T_LONG_MIN_MAG: case T_LONG: case T_INT:
        if (min_magnitude(t)) diag(t->loc, "integer literal %s does not fit in %s", t->text, t->kind == T_INT ? "int" : "long");
        advance();
        e = new_expr(t->kind == T_INT ? EX_INT : EX_LONG, t->loc);
        e->hex = t->kind == T_INT && t->text[0] == '0' && (t->text[1] == 'x' || t->text[1] == 'X');
        e->ival = t->ival;
        return e;
    case T_DOUBLE: case T_FLOAT:
        advance();
        e = new_expr(t->kind == T_FLOAT ? EX_FLOAT : EX_DOUBLE, t->loc);
        e->fval = t->fval;
        e->hex = t->kind == T_FLOAT && t->ival;
        return e;
    case T_STR:
        advance();
        e = new_expr(EX_STR, t->loc);
        e->name = t->text;
        e->ival = t->ival;              /* its length: there may be zeros in it */
        return e;
    case T_IDENT:
        advance();
        if (!strcmp(t->text, "sizeof") && at("(") && (is_type_kw(peekn(1)) || is_tok(peekn(1), "const") || (peekn(1)->kind == T_IDENT && (is_tok(peekn(2), ")") || is_tok(peekn(2), "::") || is_tok(peekn(2), "@") || is_tok(peekn(2), "*"))))) {
            advance();
            e = new_expr(EX_SIZEOF, t->loc);
            e->cast_to = parse_type();
            expect(")");
            return e;
        }
        e = new_expr(EX_IDENT, t->loc);
        e->name = qualified(t->text);
        if (accept("(")) {
            e->kind = EX_CALL;
            if (!at(")")) {
                do {
                    Expr *a = parse_expr();
                    PUSH(e->args, e->nargs, a);
                } while (!panic_stop && accept(","));
            }
            expect(")");
            bind_call(e);
            if (!strcmp(e->name, "count") && e->nargs == 1 && e->args[0]->kind == EX_IDENT) {
                /* Resolve the argument with its call: a module may still
                 * declare a function called count later in the file. */
                if (prog->nrefs && prog->refs[prog->nrefs - 1].expr == e->args[0]) prog->nrefs--;
                if (!scope) remember_type(&e->args[0]->name, e->args[0]->loc);
            }
        }
        remember_use(e);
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
            f->name = peek()->kind == T_KW ? advance()->text : qualified(expect_ident("a field name"));     /* C has other keywords */
            e = f;
        } else if (accept("[")) {
            Expr *ix = new_expr(EX_INDEX, t->loc);
            ix->a = e;
            if (!at(":")) ix->b = parse_expr();
            if (accept(":")) {      /* a[from:to], either of them left out */
                ix->kind = EX_PART;
                if (!at("]")) ix->c = parse_expr();
            }
            expect("]");
            e = ix;
        } else if ((e->kind == EX_FIELD || e->kind == EX_INDEX) && accept("(")) {      /* through a pointer to a C function */
            Expr *call = new_expr(EX_CALLP, t->loc);
            call->a = e;
            if (!at(")")) {
                do {
                    Expr *a = parse_expr();
                    PUSH(call->args, call->nargs, a);
                } while (!panic_stop && accept(","));
            }
            expect(")");
            e = call;
        } else break;
    }
    return e;
}

/* long, double and the other number types with no keyword are ordinary identifiers outside type positions. When
 * (long) could be a parenthesized value followed by subtraction, preserve
 * that reading. Write (long)(-x) to convert a negative operand. An & or *
 * that touches what follows it, as in (long)&x, is an address or what a
 * pointer points to; with spaces around it, `(long) & x`, it is between two values. */
static int wide_cast(Token *name, Token *arg) {
    int kind = name->kind == T_IDENT ? cb_number_name(name->text) : 0;
    if (!kind) return 0;
    if (kind != TY_LONG && kind != TY_DOUBLE && is_tok(arg, "-")) return 1;
    return arg->kind == T_IDENT || arg->kind == T_INT || arg->kind == T_FLOAT ||
           arg->kind == T_LONG || arg->kind == T_DOUBLE || arg->kind == T_UINT || arg->kind == T_ULONG || is_tok(arg, "try") || is_tok(arg, "true") || is_tok(arg, "false") ||
           is_tok(arg, "(") || is_tok(arg, "~") || is_tok(arg, "!") ||
           ((is_tok(arg, "&") || is_tok(arg, "*")) && arg[1].loc.line == arg->loc.line && arg[1].loc.col == arg->loc.col + 1);
}

/* `(T*)`, `(const T*)`, `(T@*)`: nothing else can have a * before the closing parenthesis */
static int pointer_cast(void) {
    if (!at("(")) return 0;
    int k = is_tok(peekn(1), "const") ? 2 : 1;
    if (k == 2 && type_param(peekn(k)) && is_tok(peekn(k + 1), ")")) return 1;  /* (const P) */
    if (peekn(k)->kind != T_IDENT && !is_type_kw(peekn(k))) return 0;
    k += member_name_at(k);
    if (is_tok(peekn(k), "@")) k++;
    if (!is_tok(peekn(k), "*")) return 0;
    k += stars_at(k);
    return is_tok(peekn(k), ")");
}

static Expr *parse_unary(void) {
    Token *t = peek();
    if (pointer_cast()) {
        advance();
        Expr *e = new_expr(EX_CAST, t->loc);
        e->cast_to = parse_type();
        expect(")");
        if (!panic_stop) e->a = parse_unary();
        return e;
    }
    if (at("&") || at("*")) {
        advance();
        Expr *e = new_expr(t->text[0] == '&' ? EX_ADDR : EX_DEREF, t->loc);
        e->a = parse_unary();
        return e;
    }
    if (at("-") && min_magnitude(peekn(1))) {
        advance();
        int wide = advance()->kind == T_LONG_MIN_MAG;
        Expr *e = new_expr(wide ? EX_LONG : EX_INT, t->loc);
        e->ival = wide ? INT64_MIN : INT32_MIN;
        return e;
    }
    if (at("-") || at("!") || at("~")) {
        advance();
        Expr *e = new_expr(EX_UNARY, t->loc);
        e->op = t->text;
        e->a = parse_unary();
        return e;
    }
    if (at("(") && is_tok(peekn(2), ")") && (is_type_kw(peekn(1)) || type_param(peekn(1)) || wide_cast(peekn(1), peekn(3)))) {
        advance();
        Expr *e = new_expr(EX_CAST, t->loc);
        e->cast_to = parse_type();
        /* A type argument can be a struct named long, or even long@.
         * Resolve (T) when all concrete declarations are known. */
        if (e->cast_to->kind == TY_NAMED && !type_param(t + 1))
            e->cast_to->kind = cb_number_name(e->cast_to->name);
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
                f->name = qualified(expect_ident("a field name"));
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
        if (new_memory()) {
            Expr *e = new_expr(EX_NEWMEM, t->loc);
            e->cast_to = parse_type();
            expect("[");
            e->a = parse_expr();
            expect("]");
            return e;
        }
        Expr *e = new_expr(EX_NEW, t->loc);
        e->name = qualified(expect_ident("a struct name after 'new'"));
        e->name = pool_type(e->name, t->loc);
        remember_type(&e->name, t->loc);
        return e;
    }
    return parse_postfix();
}

static int binary_prec(Token *t) {
    if (t->kind != T_PUNCT) return -1;
    /* Most punctuation here is a single operator or ends the expression. */
    static const unsigned char single[256] = {
        ['|'] = 3, ['^'] = 4, ['&'] = 5, ['<'] = 7, ['>'] = 7,
        ['+'] = 9, ['-'] = 9, ['*'] = 10, ['/'] = 10, ['%'] = 10
    };
    const char *op = t->text;
    if (!op[1]) {
        int prec = single[(unsigned char)*op];
        return prec ? prec : -1;
    }
    if (!strcmp(op, "||")) return 1;
    if (!strcmp(op, "&&")) return 2;
    if (!strcmp(op, "==") || !strcmp(op, "!=")) return 6;
    if (!strcmp(op, "<=") || !strcmp(op, ">=")) return 7;
    if (!strcmp(op, "<<") || !strcmp(op, ">>")) return 8;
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
    /* Contextual: an existing call to a function named phase still parses
     * as before. Only phase(N) followed by a name starts the new statement. */
    int pct = 0;
    if (t->kind == T_IDENT && !strcmp(t->text, "phase") && is_tok(peekn(1), "(") &&
        peekn(2)->kind == T_INT && is_tok(peekn(3), ")") && peekn(4)->kind == T_IDENT) {
        advance();
        advance();
        int64_t n = advance()->ival;
        advance();
        if (n < 1 || n > 100) diag(t->loc, "phase percentage must be between 1 and 100");
        else pct = (int)n;
    }
    Stmt *s = parse_simple();
    if (pct && !panic_stop) {
        s->phase_pct = pct;
        if (s->kind != ST_EXPR || s->e->kind != EX_CALL)
            diag(t->loc, "a phase needs a function call");
        if (peek()->kind == T_IDENT && !strcmp(peek()->text, "protect")) {
            advance();
            expect("(");
            do {
                Expr *g = new_expr(EX_IDENT, peek()->loc);
                g->name = qualified(expect_ident("a global to protect"));
                remember_use(g);
                PUSH(s->protected_globals, s->nprotected, g);
            } while (!panic_stop && accept(","));
            expect(")");
        }
    }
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

static Expr *parse_condition(void) {
    Expr *e = parse_expr();
    if (!panic_stop && at("=")) {
        diag(peek()->loc, "assignment is a statement. Use '==' to compare values");
        panic_stop = 1;
    }
    return e;
}

static Stmt *parse_stmt(void) {
    Token *t = peek();
    if (panic_stop) return new_stmt(ST_BLOCK, t->loc);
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
    if (t->kind == T_IDENT && !strcmp(t->text, "unsafe") && is_tok(peekn(1), "{")) {
        advance();
        Stmt *s = parse_block();
        s->is_unsafe = 1;
        return s;
    }
    if (t->kind == T_IDENT && !strcmp(t->text, "unsafe")) {      /* unsafe byte buf[4096]; is not cleared */
        int save = pos;
        advance();
        if (starts_decl()) {
            Stmt *s = parse_handled(1);
            s->is_unsafe = 1;
            return s;
        }
        pos = save;
    }
    if (accept("if")) {
        Stmt *s = new_stmt(ST_IF, t->loc);
        expect("(");
        s->e = parse_condition();
        expect(")");
        s->then = parse_stmt();
        if (accept("else")) s->els = parse_stmt();
        return s;
    }
    if (accept("while")) {
        Stmt *s = new_stmt(ST_WHILE, t->loc);
        expect("(");
        s->e = parse_condition();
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
                s->pool_name = qualified(expect_ident("a struct name after 'in'"));
                s->pool_name = pool_type(s->pool_name, t->loc);
                remember_type(&s->pool_name, t->loc);
                expect(")");
                s->then = parse_stmt();
                return s;
            }
            pos = save;
        }
        Stmt *s = new_stmt(ST_FOR, t->loc);
        if (!at(";")) s->init = parse_handled(0);
        expect(";");
        if (!at(";")) s->e = parse_condition();
        expect(";");
        if (!panic_stop && !at(")")) s->step = parse_handled(0);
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

static const char *type_name(const char *name, Loc loc, int exported);
static void parse_struct(int exported) {
    StructDecl *sd = xalloc(sizeof *sd);
    sd->loc = peek()->loc;
    sd->name = type_name(expect_ident("a struct name"), sd->loc, exported);
    sd->is_old = prog->is_old;
    if (sd->is_old && !at("{")) {       /* `struct Node fixed SIZE USED ALIGN {`: one that stays where it is */
        expect_ident("fixed");
        sd->laid = sd->pointed = 1;
        sd->size = take_int();
        sd->used = take_int();
        sd->align = (int)take_int();
        sd->uncleared = accept("!");
    }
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
        if (sd->laid && accept("@")) f->at = take_int();
        expect(";");
        PUSH(sd->fields, sd->nfields, f);
    }
    expect("}");
    accept(";");
    PUSH(prog->structs, prog->nstructs, sd);
}

static const char *member_name(const char *name, Loc loc, int exported, Func *function);
static void parse_enum(int exported) {
    EnumDecl *ed = xalloc(sizeof *ed);
    ed->loc = peek()->loc;
    ed->name = type_name(expect_ident("an enum name"), ed->loc, exported);
    ed->is_old = prog->is_old;
    expect("{");
    while (!panic_stop && !at("}") && peek()->kind != T_EOF) {
        Loc at = peek()->loc;
        const char *m = expect_ident("an enum member");
        if (scope) member_name(m, at, exported, NULL);      /* its own name stays short: it belongs to an enum that has the module's */
        PUSH(ed->members, ed->n, m);
        if (!accept(",")) break;
    }
    expect("}");
    accept(";");
    PUSH(prog->enums, prog->nenums, ed);
}

/* a struct's or an enum's: as a module's other members, but beside them, so that `Frame` can also be a function */
static const char *type_name(const char *name, Loc loc, int exported) {
    if (prog->is_old) return qualified(name);
    if (!scope) return name;
    const char *full = xfmt("%s::%s", scope->name, name);
    if (nmap_get(&scope->types, name)) diag(loc, "type '%s' is defined twice", full);
    nmap_put(&scope->types, name, (void *)full);
    if (!exported) nmap_put(&prog->private_types, full, scope);
    return full;
}

static void parse_toplevel(void);

static void parse_module(void) {
    Module *m = xalloc(sizeof *m);
    m->is_registry = !strcmp(advance()->text, "registry");
    m->loc = peek()->loc;
    m->name = expect_ident("a module or registry name");
    if (!m->is_registry && accept(":")) {
        m->registry = expect_ident("a registry name");
        if (accept("(")) {
            Token *order = advance();
            if (order->kind != T_INT || order->ival < 0 || order->ival > INT32_MAX) {
                diag(order->loc, "registry order must be a nonnegative int literal");
                panic_stop = 1;
            } else m->order = (int)order->ival;
            expect(")");
        }
    }
    PUSH(prog->modules, prog->nmodules, m);
    expect("{");
    scope = m;
    while (!panic_stop && !at("}") && peek()->kind != T_EOF) parse_toplevel();
    scope = NULL;
    expect("}");
}

static const char *member_name(const char *name, Loc loc, int exported, Func *function) {
    if (!scope) return name;
    const char *full = xfmt("%s::%s", scope->name, name);
    if (nmap_get(&scope->values, name) || nmap_get(&scope->functions, name))
        diag(loc, "member '%s' is defined twice", full);
    if (function) nmap_put(&scope->functions, name, function);
    else nmap_put(&scope->values, name, (void *)full);
    if (!exported && !scope->is_registry) nmap_put(&prog->private_names, full, scope);
    return full;
}
static int ident_is(Token *t, const char *word) {
    return t->kind == T_IDENT && !strcmp(t->text, word);
}

static void parse_task(void);

static void parse_toplevel(void) {
    /* Contextual: task is still a legal type, function or variable name. */
    if (!scope && ident_is(peek(), "task") && peekn(1)->kind == T_IDENT &&
        (is_tok(peekn(2), "{") || ident_is(peekn(2), "retries"))) {
        parse_task();
        return;
    }
    Token *t = peek();
    if (!scope && ident_is(t, "use") && (ident_is(peekn(1), "scheduler") || ident_is(peekn(1), "proofs")) && is_tok(peekn(2), ";")) {
        if (ident_is(peekn(1), "scheduler")) prog->use_scheduler = 1; else prog->use_proofs = 1;
        advance(); advance(); advance();
        return;
    }
    /* Contextual words keep old types and bindings named module, registry or pub valid. */
    if (!scope && t->kind == T_IDENT && (!strcmp(t->text, "module") || !strcmp(t->text, "registry"))
        && peekn(1)->kind == T_IDENT && (is_tok(peekn(2), "{") || is_tok(peekn(2), ":"))) {
        parse_module();
        return;
    }
    int exported = scope && !scope->is_registry && t->kind == T_IDENT && !strcmp(t->text, "pub");
    if (exported) advance();
    /* Contextual like module: a type, variable or function may still be called unsafe, extern or link. */
    if (!scope && ident_is(t, "link") && peekn(1)->kind == T_STR && is_tok(peekn(2), ";")) {
        advance();
        const char *lib = advance()->text;
        advance();
        if (!lib[0] || strspn(lib, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+-.") != strlen(lib))
            diag(t->loc, "link takes the name of a library, as in `link \"m\";`");
        PUSH(prog->links, prog->nlinks, lib);
        prog->uses_unsafe = 1;
        return;
    }
    if (!scope && ident_is(t, "include") && peekn(1)->kind == T_STR && is_tok(peekn(2), ";")) {     /* contextual, too */
        advance();
        Token *h = advance();
        advance();
        if (!h->text[0] || strlen(h->text) != (size_t)h->ival || strpbrk(h->text, "\"\n\\'")) { diag(h->loc, "include takes the name of a C header, as in `include \"math.h\";`"); return; }
        CInc *c = cinc_add(prog, t->loc.file);
        PUSH(c->headers, c->nheaders, h->text);
        c->nheaders--;
        PUSH(c->lines, c->nheaders, h->loc.line);
        prog->uses_unsafe = 1;
        return;
    }
    /* A leading const can belong to a pointer return type, including
     * one in a registry and one supplied as a generic argument. */
    int named = 1 + member_name_at(1);
    int const_pointer = at("const") && (type_param(peekn(1)) || is_tok(peekn(named + is_tok(peekn(named), "@")), "*"));
    if (scope && (at("migrate") || (scope->is_registry && (at("struct") || at("enum") || at("error") || (at("const") && !const_pointer) || at("depth"))))) {
        diag(t->loc, scope->is_registry ? "a registry contains function signatures" :
             "`migrate` stands outside of modules: `migrate %s::T(...)`", scope->name);
        panic_stop = 1;
        return;
    }
    if (accept("struct")) { parse_struct(exported); return; }
    if (prog->is_old && ident_is(t, "fixed") && peekn(1)->kind == T_INT) {      /* `fixed USED;`: globals that stay where they are */
        advance();
        prog->pointers = 1;
        prog->state_used = take_int();
        expect(";");
        return;
    }
    if (accept("enum")) { parse_enum(exported); return; }
    if (accept("error")) {
        do {
            ErrorDecl *ed = xalloc(sizeof *ed);
            ed->loc = peek()->loc;
            ed->name = member_name(expect_ident("an error name"), ed->loc, exported, NULL);
            PUSH(prog->errors, prog->nerrors, ed);
        } while (!panic_stop && accept(","));
        expect(";");
        return;
    }
    if (!const_pointer && accept("const")) {
        ConstDecl *cd = xalloc(sizeof *cd);
        cd->type = parse_type();
        cd->loc = peek()->loc;
        cd->name = member_name(expect_ident("a constant name"), cd->loc, exported, NULL);
        if (at("[")) {
            cd->type = parse_array_suffix(cd->type, 1, 0);
            expect("=");
            cd->table = parse_init();
            expect(";");
            PUSH(prog->consts, prog->nconsts, cd);
            return;
        }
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
        if (nt->kind == T_IDENT) { advance(); f->mig_type = qualified(nt->text); }
        else { diag(nt->loc, "expected a struct name (or 'state') after 'migrate'"); panic_stop = 1; return; }
        if (at(".") || (peek()->kind == T_IDENT && !strcmp(peek()->text, "to"))) {
            Rename *r = xalloc(sizeof *r);
            r->loc = t->loc;
            if (accept(".")) {
                r->owner = f->mig_type;
                r->from = qualified(expect_ident("the old field name"));
            } else r->from = f->mig_type;
            if (strcmp(expect_ident("'to'"), "to")) { diag(t->loc, "expected 'to' in rename"); panic_stop = 1; return; }
            r->to = qualified(expect_ident("the new name"));
            expect(";");
            PUSH(prog->renames, prog->nrenames, r);
            return;
        }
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
    /* what a function can be, in any order */
    Func *fn_attr = NULL;
    int is_unsafe = 0, is_extern = 0, is_export = 0, is_main = 0, is_inline = 0;
    for (;;) {
        Token *w = peek(), *n = peekn(1);
        int budget = ident_is(w, "budget") && is_tok(n, "(");
        if (budget || at("depth")) {
            advance();
            if (!fn_attr) fn_attr = xalloc(sizeof *fn_attr);
            expect("(");
            Expr *e = parse_ternary();
            expect(")");
            if (panic_stop) return;
            if (budget) fn_attr->budget_expr = e;
            else { fn_attr->has_depth = 1; fn_attr->depth_expr = e; }
            continue;
        }
        if (!is_type_kw(n) && !is_tok(n, "const") && !(n->kind == T_IDENT && !is_tok(peekn(2), "(")) && !(ident_is(n, "budget") && is_tok(peekn(2), "(")) && !is_tok(n, "depth")) break;
        if (ident_is(w, "unsafe")) is_unsafe = prog->uses_unsafe = 1;
        else if (ident_is(w, "extern")) is_extern = is_unsafe = prog->uses_unsafe = 1;
        else if (ident_is(w, "export")) is_export = prog->uses_unsafe = 1;
        else if (ident_is(w, "inline")) is_inline = 1;
        else if (ident_is(w, "main") && (ident_is(n, "export") || ident_is(n, "unsafe") || ident_is(n, "budget") || is_tok(n, "depth"))) is_main = 1;
        else break;
        advance();
    }
    if (is_main && !is_export) diag(t->loc, "`main` belongs to `export`: a function that C calls on the program's own thread only");
    if (is_export && is_extern) { diag(t->loc, "a function is C's (`extern`) or for C (`export`), not both"); is_export = 0; }
    if (!is_type_kw(peek()) && peek()->kind != T_IDENT && !at("const")) {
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
        f->name = member_name(name, nt->loc, exported || is_export, f);     /* who can be called from C can be called from here */
        f->module = scope;
        f->ret = ty;
        f->loc = nt->loc;
        f->is_unsafe = is_unsafe;
        f->is_extern = is_extern;
        f->is_export = is_export;
        f->is_main = is_main;
        f->is_inline = is_inline;
        if (is_inline && (is_extern || is_export)) diag(nt->loc, "`inline` copies a function into the C! functions that call it: %s", is_extern ? "there is no body of an `extern` to copy" : "write one of them for the `export` to call");
        if (is_export) cinc_add(prog, t->loc.file);
        if (f->budget_expr && !is_export) diag(nt->loc, "`budget(N)` is for functions that C calls (`export`); the others spend their caller's");
        if (is_unsafe && scope && scope->is_registry) diag(nt->loc, "a registry's functions are ordinary ones; they can hold unsafe blocks");
        if (!at(")")) {
            do {
                if (is_extern && at(".") && is_tok(peekn(1), ".") && is_tok(peekn(2), ".") && is_tok(peekn(3), ")")) {
                    advance(); advance(); advance();
                    f->variadic = 1;
                    break;
                }
                /* `const T[] name` and `T[] name` are views of an array */
                int is_const = accept("const");
                Type *pt = parse_type();
                /* `const T* const[] name`: a view that is only read, of pointers to what is only read */
                if (at("const") && is_tok(peekn(1), "[")) {
                    if (pt->kind != TY_PTR && !unbound_param(pt)) {
                        diag(peek()->loc, "only pointers take 'const' here. For a read-only view write `const %s[] name`", type_str(pt));
                        panic_stop = 1;
                        return;
                    }
                    advance();
                    if (is_const) make_readonly(pt);
                    is_const = 1;
                }
                if (at("[") && is_tok(peekn(1), "]")) {
                    Type *view = xalloc(sizeof *view);
                    view->kind = TY_SLICE;
                    view->elem = pt;
                    view->readonly = is_const;
                    view->loc = advance()->loc;
                    advance();
                    pt = view;
                } else if (at("&")) {
                    /* `T& x`: what the caller has, not a copy */
                    Type *ref = xalloc(sizeof *ref);
                    ref->kind = TY_SLICE;
                    ref->one = 1;
                    ref->elem = pt;
                    ref->readonly = is_const;
                    ref->loc = advance()->loc;
                    pt = ref;
                }
                Token *pn = peek();
                const char *pname = expect_ident("a parameter name");
                if (panic_stop) return;
                if (at("[")) {
                    diag(peek()->loc, "to take an array, write the parameter as a view: `%s%s[] %s`", is_const ? "const " : "", type_str(pt), pname);
                    panic_stop = 1;
                } else if (is_const && pt->kind != TY_SLICE && !make_readonly(pt)) {
                    diag(pt->loc, "a value parameter is already a copy. For a read-only reference write `const %s& %s`, for a view `const %s[] %s`",
                         type_str(pt), pname, type_str(pt), pname);
                    panic_stop = 1;
                }
                Var *v = new_var(pname, pt, pn->loc);
                PUSH(f->params, f->nparams, v);
            } while (!panic_stop && accept(","));
        }
        expect(")");
        if (is_export && accept("else")) f->otherwise = parse_ternary();
        if (panic_stop) return;
        if (scope && scope->is_registry) {
            expect(";");
            PUSH(scope->methods, scope->nmethods, f);
            return;
        }
        if (is_extern) {
            if (accept("=")) {
                if (peek()->kind != T_STR || !peek()->text[0] || strspn(peek()->text, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != strlen(peek()->text))
                    diag(peek()->loc, "C's own name for the function goes here, as in `extern void c_free(void* p) = \"free\";`");
                f->c_name = advance()->text;
            }
            expect(";");
        }
        else f->body = parse_block();
        PUSH(prog->funcs, prog->nfuncs, f);
        return;
    }
    if (is_unsafe || is_export || is_inline) { diag(nt->loc, "'%s' is for functions; memory is declared as ever", is_extern ? "extern" : is_export ? "export" : is_unsafe ? "unsafe" : "inline"); panic_stop = 1; return; }
    if (fn_attr) diag(nt->loc, "'depth' applies to functions only");
    /* a global: part of the program's state */
    Field *g = xalloc(sizeof *g);
    if (scope && scope->is_registry) {
        diag(nt->loc, "a registry contains function signatures");
        panic_stop = 1;
        return;
    }
    g->name = prog->is_old ? qualified(name) : member_name(name, nt->loc, exported, NULL);
    g->loc = nt->loc;
    g->type = parse_array_suffix(ty, 0, 1);
    if (at("=") && is_tok(peekn(1), "{")) {
        diag(peek()->loc, "only a local array can be given its values where it is declared; fill a global array in init, or copy() a local one into it");
        panic_stop = 1;
        return;
    }
    if (accept("=")) g->def = parse_expr();
    if (prog->is_old && prog->pointers && accept("@")) {
        g->at = take_int();
        g->pinned = accept("!");
    }
    expect(";");
    PUSH(prog->globals, prog->nglobals, g);
}

#include "generic.inc"
/* Tasks are sugar for ordinary C! declarations. Parse the user's blocks as
 * functions in place (preserving their source locations), then parse just the
 * scheduler from fixed templates. Only identifiers and checked integers are
 * interpolated. All of it goes through the usual type, effects, recursion,
 * stack, budget and migration checks. No saved stack or holder-side state. */
static int task_number(int min) {
    Token *t = peek();
    if (panic_stop) return 0;
    if (t->kind != T_INT || t->ival < min || t->ival > INT32_MAX) {
        diag(t->loc, "expected a task %s", min ? "batch size of at least 1" : "retry count of at least 0");
        panic_stop = 1;
        return 0;
    }
    advance();
    return (int)t->ival;
}

static void parse_task(void) {
    Loc loc = advance()->loc;
    const char *name = expect_ident("a task name");
    int retries = -1;
    if (ident_is(peek(), "retries")) {
        advance();
        expect("(");
        retries = task_number(0);
        expect(")");
    }
    expect("{");
    Buf fields = {0}, run = {0}, done = {0}, progress = {0};
    int n = 0;
    while (!panic_stop && !at("}") && peek()->kind != T_EOF) {
        Token *kind = advance();
        int each = ident_is(kind, "each"), poll = ident_is(kind, "await");
        if (!each && !poll && !ident_is(kind, "step")) {
            diag(kind->loc, "expected step, each or await in task %s", name);
            panic_stop = 1;
            return;
        }
        const char *label = expect_ident("a step name");
        Func *f = xalloc(sizeof *f);
        f->name = xfmt("%s_%s", name, label);
        f->ret = ty_prim(poll ? TY_BOOL : TY_VOID);
        f->loc = kind->loc;
        const char *limit = "1";
        int batch = 1;
        if (each) {
            expect("(");
            const char *index = expect_ident("an index name");
            Var *v = new_var(index, ty_prim(TY_INT), f->loc);
            PUSH(f->params, f->nparams, v);
            expect(",");
            if (panic_stop) return;
            if (ident_is(peek(), "len") && is_tok(peekn(1), "(")) {
                advance(); advance();
                const char *items = qualified(expect_ident("an array in len"));
                expect(")");
                limit = xfmt("len(%s)", items);
            } else {
                ConstDecl *count = xalloc(sizeof *count);
                count->name = limit = xfmt("%s_count", f->name);
                count->loc = peek()->loc;
                count->type = ty_prim(TY_INT);
                count->task_count = 1;
                count->value = parse_ternary();
                PUSH(prog->consts, prog->nconsts, count);
            }
            expect(",");
            batch = task_number(1);
            expect(")");
        }
        if (panic_stop) return;
        f->body = parse_block();
        if (panic_stop) return;
        PUSH(prog->funcs, prog->nfuncs, f);
        n++;

        /* Named cursors, never ordinals: moving a step or inserting another
         * cannot give it its neighbour's completion or retry count. */
        const char *cursor = xfmt("%s_state.next_%s", name, label);
        const char *tries = xfmt("%s_state.tries_%s", name, label);
        buf_printf(&fields, "int next_%s;", label);
        buf_printf(&done, "if (%s < %s) { return false; }", cursor, limit);
        buf_printf(&progress, "%s_fraction += %s >= %s ? 1.0 : (float)%s / (float)%s;",
                   name, cursor, limit, cursor, limit);
        buf_printf(&run, "if (%s < %s) {", cursor, limit);
        if (each)
            buf_printf(&run, "for (int %s_batch = 0; %s_batch < %d && %s < %s; %s_batch++) {",
                       name, name, batch, cursor, limit, name);
        if (retries < 0) buf_puts(&run, "try ");
        if (poll) buf_printf(&run, "bool %s_ready = ", name);
        buf_printf(&run, "%s(%s)", f->name, each ? cursor : "");
        if (retries < 0) buf_puts(&run, ";");
        else {
            buf_printf(&fields, "int tries_%s;", label);
            buf_printf(&run,
                " catch (%s_error) {"
                " if (%s_error != OutOfBudget) { fail %s_error; }"
                " %s_state.failures++;"
                " print(\"task %s.%s ran out of budget, attempt\", %s + 1);"
                " if (%s < %d) { %s++; return false; }"
                " %s = 0; %s++; fail %s_error; }"
                " %s = 0;", name, name, name, name, name, label, tries,
                tries, retries, tries, tries, cursor, name, tries);
        }
        if (poll) buf_printf(&run, "if (!%s_ready) { return false; }", name);
        buf_printf(&run, "%s++;", cursor);
        if (each) buf_puts(&run, "}");
        buf_printf(&run, "return try %s_done(); }", name);
    }
    expect("}");
    if (panic_stop) return;
    if (!n) { diag(loc, "task %s needs at least one step", name); return; }

    Buf src = {0};
    buf_printf(&src, "struct %s_State { %s %s } %s_State %s_state;",
               name, fields.p, retries < 0 ? "" : "int failures;", name, name);
    buf_printf(&src, "const int %s_steps = %d;", name, n);
    buf_printf(&src, "void %s_reset() { %s_State %s_empty; %s_state = %s_empty; }",
               name, name, name, name, name);
    buf_printf(&src, "bool %s_done() { %s return true; }", name, done.p);
    buf_printf(&src, "float %s_progress() { float %s_fraction; %s return %s_fraction / %d.0; }",
               name, name, progress.p, name, n);
    buf_printf(&src, "bool %s() { %s return true; }", name, run.p);
    free(fields.p); free(done.p); free(progress.p); free(run.p);

    Token *saved = toks;
    int at_token = pos, length = ntoks;
    toks = cb_lex(loc.file, src.p, &ntoks);
    for (int i = 0; i < ntoks; i++) toks[i].loc = loc;
    pos = 0;
    while (peek()->kind != T_EOF && !panic_stop) parse_toplevel();
    free(src.p);
    free(toks);
    toks = saved; pos = at_token; ntoks = length;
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
    int before = cb_nerrors, generics = p->generics.n;
    toks = cb_lex(file, src, &ntoks);
    if (cb_nerrors != before) { free(toks); return; }
    if (p->is_old) {
        int n = 0;
        for (int i = 0; i < ntoks; i++) {
            if (is_tok(&toks[i], "!") && i + 1 < ntoks && toks[i+1].kind == T_IDENT) {
                i++;
                const char *name = toks[i].text;
                if (i + 2 < ntoks && is_tok(&toks[i+1], "::") && toks[i+2].kind == T_IDENT) {
                    i += 2;
                    name = xfmt("%s::%s", name, toks[i].text);
                }
                toks[i].text = xfmt("!%s", name);
            }
            toks[n++] = toks[i];
        }
        ntoks = n;
    }
    pos = 0;
    prog = p;
    panic_stop = 0;
    while (peek()->kind != T_EOF && !panic_stop) {
        if (!parse_generic()) parse_toplevel();
    }
    if (p->is_old && !panic_stop) unpack_storage(p);
    CInc *c = p->nincs ? p->incs[p->nincs - 1] : NULL;
    if (c && c->file == file && c->nheaders) {
        NameMap seen = { 0 };
        for (int i = 0; i < ntoks; i++) {
            if (toks[i].kind != T_IDENT || nmap_get(&seen, toks[i].text)) continue;
            nmap_put(&seen, toks[i].text, &toks[i]);
            PUSH(c->words, c->nwords, toks[i].text);
        }
        for (int i = 0; i + 1 < ntoks; i++) {
            if (toks[i].kind != T_IDENT || toks[i + 1].kind != T_PUNCT || strcmp(toks[i + 1].text, "(") || nmap_get(&c->calls, toks[i].text)) continue;
            Buf x = { 0 };
            buf_puts(&x, "(");
            int k = i + 2, depth = 1, some = 0;
            for (; k < ntoks && depth; k++) {
                const char *t = toks[k].kind == T_PUNCT ? toks[k].text : "";
                depth += (*t && strchr("([{", *t) && !t[1]) - (*t && strchr(")]}", *t) && !t[1]);
                if (depth && !some++) buf_puts(&x, C_ANY);
                if (depth == 1 && !strcmp(t, ",")) buf_puts(&x, ", " C_ANY);
            }
            buf_puts(&x, ")");
            nmap_put(&c->calls, toks[i].text, x.p);
        }
        nmap_clear(&seen);
    }
    /* Only generic declarations replay tokens later. The rest of the
     * tree keeps the separately allocated text and copies locations. */
    if (p->generics.n == generics) free(toks);
}
