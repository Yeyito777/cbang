#include "cbang.h"
#include <ctype.h>
#include <errno.h>

static const char *keywords[] = {
    "struct", "enum", "error", "const", "migrate", "depth", "if", "else", "while", "for", "in",
    "switch", "case", "default", "break", "continue", "return", "fail", "free", "try", "catch", "parallel",
    "new", "true", "false", "null", "int", "float", "bool", "byte", "void", "Error", NULL
};

/* longest first */
static const char *puncts[] = {
    "<<=", ">>=", "::",
    "==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "+=", "-=", "*=", "/=", "%=", "&=", "|=",
    "^=", "++", "--",
    "+", "-", "*", "/", "%", "&", "|", "^", "~", "!", "<", ">", "=", "?", ":", ".", ",", ";",
    "(", ")", "{", "}", "[", "]", "@", NULL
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
            for (int i = 0; keywords[i]; i++)
                if (!strcmp(keywords[i], t.text)) { t.kind = T_KW; break; }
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
                else if (is_float) { if (*p == 'f') { p++; t.ival = 1; } t.kind = T_FLOAT; t.fval = strtod(txt, NULL); }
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
        int matched = 0;
        for (int i = 0; puncts[i]; i++) {
            size_t len = strlen(puncts[i]);
            if (!strncmp(p, puncts[i], len)) {
                t.kind = T_PUNCT;
                t.text = puncts[i];
                p += len;
                matched = 1;
                break;
            }
        }
        if (!matched) {
            diag(t.loc, "unexpected character '%c'", *p);
            p++;
            continue;
        }
        PUSH(toks, n, t);
    }
    if (ntok) *ntok = n;
    return toks;
}
