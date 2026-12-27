#include "cbang.h"
#include <ctype.h>
#include <errno.h>

/* Group by first byte. Each row ends with a null pointer. */
static const char *const keywords[256][6] = {
    ['E'] = { "Error" }, ['b'] = { "bool", "byte", "break" },
    ['c'] = { "const", "case", "continue", "catch" },
    ['d'] = { "default", "depth" }, ['e'] = { "else", "enum", "error" },
    ['f'] = { "float", "for", "false", "fail", "free" },
    ['i'] = { "int", "if", "in" }, ['m'] = { "migrate" },
    ['n'] = { "new", "null" }, ['p'] = { "parallel" }, ['r'] = { "return" },
    ['s'] = { "struct", "switch" }, ['t'] = { "try", "true" },
    ['v'] = { "void" }, ['w'] = { "while" }
};

/* Longest first, with the single character last. */
static const char *const puncts[256][5] = {
    ['<'] = { "<<=", "<<", "<=", "<" }, ['>'] = { ">>=", ">>", ">=", ">" },
    ['+'] = { "++", "+=", "+" }, ['-'] = { "--", "-=", "-" },
    ['&'] = { "&&", "&=", "&" }, ['|'] = { "||", "|=", "|" },
    ['='] = { "==", "=" }, ['!'] = { "!=", "!" }, [':'] = { "::", ":" },
    ['*'] = { "*=", "*" }, ['/'] = { "/=", "/" }, ['%'] = { "%=", "%" }, ['^'] = { "^=", "^" },
    ['~'] = { "~" }, ['?'] = { "?" }, ['.'] = { "." }, [','] = { "," }, [';'] = { ";" },
    ['('] = { "(" }, [')'] = { ")" }, ['{'] = { "{" }, ['}'] = { "}" },
    ['['] = { "[" }, [']'] = { "]" }, ['@'] = { "@" }
};

Token *cb_lex(const char *file, const char *src, int *ntok) {
    Token *toks = NULL;
    int n = 0;
    int line = 1;
    const char *p = src, *line_start = src;
    for (;;) {
        while (*p) {
            if (*p == '\n') { line++; p++; line_start = p; }
            else if (isspace((unsigned char)*p)) p++;
            else if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; }
            else if (p[0] == '/' && p[1] == '*') {
                Loc l = { file, line, (int)(p - line_start) + 1 };
                p += 2;
                while (*p && !(p[0] == '*' && p[1] == '/')) {
                    if (*p == '\n') { line++; line_start = p + 1; }
                    p++;
                }
                if (!*p) { diag(l, "unterminated comment"); break; }
                p += 2;
            } else break;
        }
        Token t = { 0 };
        t.loc.file = file;
        t.loc.line = line;
        t.loc.col = (int)(p - line_start) + 1;
        if (!*p) { t.kind = T_EOF; t.text = "end of file"; PUSH(toks, n, t); break; }

        if (isalpha((unsigned char)*p) || *p == '_') {
            const char *s = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            t.text = xstrndup(s, (size_t)(p - s));
            t.kind = T_IDENT;
            const char *const *kw = keywords[(unsigned char)*s];
            for (; *kw; kw++)
                if (!strcmp(*kw, t.text)) { t.kind = T_KW; break; }
            PUSH(toks, n, t);
            continue;
        }
        if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
            const char *s = p;
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                p += 2;
                uint64_t v = 0;
                int digits = 0;
                while (isxdigit((unsigned char)*p)) {
                    int d = isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10);
                    v = v * 16 + (uint64_t)d;
                    digits++;
                    p++;
                }
                int uns = *p == 'u';
                if (uns) p++;
                int wide = *p == 'L';
                if (wide) p++;
                if (digits == 0 || digits > (wide ? 16 : 8)) diag(t.loc, "hex literal must have 1 to %d digits", wide ? 16 : 8);
                t.kind = uns ? (wide ? T_ULONG : T_UINT) : wide ? T_LONG : T_INT;
                t.ival = wide || uns ? (int64_t)v : (int32_t)(uint32_t)v;   /* 0xFFFFFFFF wraps to -1 */
            } else {
                int is_float = 0;
                while (isdigit((unsigned char)*p)) p++;
                if (*p == '.' && isdigit((unsigned char)p[1])) { is_float = 1; p++; while (isdigit((unsigned char)*p)) p++; }
                else if (*p == '.' && !isalpha((unsigned char)p[1]) && p[1] != '.') { is_float = 1; p++; }
                if (*p == 'e' || *p == 'E') {
                    const char *q = p + 1;
                    if (*q == '+' || *q == '-') q++;
                    if (isdigit((unsigned char)*q)) { is_float = 1; p = q; while (isdigit((unsigned char)*p)) p++; }
                }
                char *txt = xstrndup(s, (size_t)(p - s));
                if (*p == 'd' || *p == 'D') { p++; t.kind = T_DOUBLE; t.fval = strtod(txt, NULL); }
                else if (is_float) {
                    t.kind = T_FLOAT;
                    t.fval = strtof(txt, NULL);
                    if (*p == 'f') p++;
                    else t.ival = strtod(txt, NULL) != t.fval;      /* rounded, and nothing says that it is meant */
                }
                else {
                    int uns = *p == 'u';
                    if (uns) p++;
                    int wide = *p == 'L';
                    if (wide) p++;
                    t.kind = uns ? (wide ? T_ULONG : T_UINT) : wide ? T_LONG : T_INT;
                    errno = 0;
                    unsigned long long v = strtoull(txt, NULL, 10);
                    if (uns) {
                        if (errno || (!wide && v > UINT32_MAX)) { diag(t.loc, "integer literal %s does not fit in %s", txt, wide ? "ulong" : "uint"); v = 0; }
                    } else if (v > (wide ? 9223372036854775808ULL : 2147483648ULL)) {
                        diag(t.loc, "integer literal %s does not fit in %s", txt, wide ? "long" : "int");
                        v = 0;
                    }
                    if (!uns && v == 9223372036854775808ULL) t.kind = T_LONG_MIN_MAG;
                    t.ival = (int64_t)v;
                }
            }
            if (isalnum((unsigned char)*p) || *p == '_') diag(t.loc, "malformed number");
            t.text = xstrndup(s, (size_t)(p - s));
            PUSH(toks, n, t);
            continue;
        }
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            Buf b = { 0 };
            buf_puts(&b, "");
            while (*p && *p != q && *p != '\n') {
                char ch = *p++;
                if (ch == '\\') {
                    char e = *p;
                    if (!e || e == '\n') break;         /* unterminated, said below */
                    p++;
                    switch (e) {
                    case 'n': ch = '\n'; break;
                    case 't': ch = '\t'; break;
                    case 'r': ch = '\r'; break;
                    case 'f': ch = '\f'; break;
                    case 'e': ch = 27; break;
                    case 'x': {
                        int v = 0, k = 0;
                        for (; k < 2 && isxdigit((unsigned char)*p); k++, p++) v = v * 16 + (*p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10);
                        if (k < 2) diag(t.loc, "\\x takes two hex digits, as in \\x0c");
                        ch = (char)v;
                        break;
                    }
                    case '0': ch = 0; break;
                    case '\\': ch = '\\'; break;
                    case '"': ch = '"'; break;
                    case '\'': ch = '\''; break;
                    default: diag(t.loc, "unknown escape \\%c", e); ch = e;
                    }
                }
                buf_putn(&b, &ch, 1);
            }
            if (*p != q) diag(t.loc, "unterminated %s literal", q == '"' ? "string" : "character");
            else p++;
            if (q == '"') { t.kind = T_STR; t.text = b.p; t.ival = (int64_t)b.n; }
            else {
                t.kind = T_INT;
                if (b.n > 1) diag(t.loc, "character literal must be one character");
                t.ival = b.n ? (unsigned char)b.p[0] : 0;
                t.text = "char";
            }
            PUSH(toks, n, t);
            continue;
        }
        const char *const *op = puncts[(unsigned char)*p];
        for (; *op; op++) {
            const char *s = *op;
            size_t len = strlen(s);
            if (strncmp(p, s, len)) continue;
            t.kind = T_PUNCT;
            t.text = s;
            p += len;
            break;
        }
        if (!*op) {
            diag(t.loc, "unexpected character '%c'", *p);
            p++;
            continue;
        }
        PUSH(toks, n, t);
    }
    if (ntok) *ntok = n;
    return toks;
}
