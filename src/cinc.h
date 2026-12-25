/* cinc.h: C's names in C! files, brought in by `include "x.h";` (cinc.c), and
 * the functions that C calls (`export`). See CFILES.md. */
#ifndef CINC_H
#define CINC_H
#include "cbang.h"
#include "cfiles.h"

/* How a place of C's is read and written as the C! type it has here (its C
 * type may be another of the same bytes: char, an enum). */
enum {
    CH_SAME,        /* the types are one */
    CH_CAST,        /* through a pointer to C!'s type */
    CH_RAW,         /* only as C's: a bit-field, volatile, atomic */
    CH_FIRST,       /* an array without a length: the address of its first element */
};
enum { CN_NONE, CN_TYPE, CN_FUNC, CN_VAR, CN_INT, CN_REAL, CN_EXPR, CN_MACRO, CN_BRACES /* `{ ... }`, what a struct begins with */, CN_OTHER };
typedef struct CName {
    int kind;
    const char *name;
    Type *type;
    Func *fn;
    int64_t i;
    double f;
    int how, readonly, lvalue;
    Type *gives;            /* CN_MACRO: its type, if it says it itself, as in `((T)...)` */
    const char *why;        /* CN_OTHER: what it is, for the person */
} CName;

#define C_ANY "__builtin_cbang_any()"        /* a value that nothing is known of */
typedef struct CInc {       /* a C! file that includes C headers or exports functions */
    const char *file;       /* as in Loc */
    const char *path;       /* within changeable/ */
    const char **headers; int *lines; int nheaders;
    const char **words; int nwords;     /* every name the file uses */
    NameMap calls;          /* word: with how many arguments it is called, as "x(x)" */
    const void *unit;       /* what was read (cfront.h) */
    NameMap names;          /* word: CName */
    NameMap types;          /* key: CTag, those with a body */
    NameMap protos;         /* word: CSym of a function */
    Buf text;               /* its functions as C (emit.c) */
} CInc;

CInc *cinc_at(Program *p, Loc at);                      /* of the file `at` is in, or NULL */
CInc *cinc_add(Program *p, const char *file);           /* parse.c: the file is such a one */
int cinc_read(Program *p, const char *changeable, const char *bin, CfBuild *b, int jobs);   /* all the headers */
CName *cinc_name(Program *p, Loc at, const char *name);
int cinc_type(Program *p, Type *t);                     /* TY_NAMED becomes C's type of that name; 0 if there is none */
int cinc_open(Program *p, Loc at, StructDecl *sd);      /* the members of a struct of C's are wanted; 0 with a diagnostic */
int cinc_same(Type *t, const void *cty);                /* is it that C type? */
void cinc_export(Program *p, Func *f);                  /* checks it against its prototype */
char *cinc_params(Program *p, Func *f, const char **names, const char **ret);   /* an export's C parameters, named a0, a1..; its result */
int cinc_result_same(const Func *f);                    /* a function of C's: is its result what f->ret is in C? */
int cinc_param_same(const Func *f, int i);
const char *cinc_short(const char *name);               /* without its module */
const char *cinc_spell(StructDecl *sd);                 /* what C calls it, or NULL */
#endif
