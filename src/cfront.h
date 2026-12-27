/* cfront.h: C files in a C! program, the front end (cfront.c, cfemit.c).
 * One preprocessed C file is parsed whole, with types, and its tokens are kept:
 * what comes out is the same tokens with a few edits. See CFILES.md. */
#ifndef CFRONT_H
#define CFRONT_H
#include "cbang.h"

typedef struct CId CId;
typedef struct CTy CTy;
typedef struct CTag CTag;
typedef struct CSym CSym;
typedef struct CEx CEx;
typedef struct CDecl CDecl;

/* ---------- tokens ---------- */
#define CF_NEON "GCC aarch64 \"arm_neon.h\""
#define CF_CHAR "cbang unsigned_char "
enum { CT_EOF, CT_ID, CT_NUM, CT_CHR, CT_STR, CT_P };
typedef struct {
    const char *p;          /* in the source text; what lies between two tokens is copied as it is */
    int n;
    int line;
    uint16_t file;
    uint8_t kind, sys, pack;
    int op;                 /* CT_P: its characters, low byte first */
    CId *id;                /* CT_ID */
    /* edits */
    uint8_t gone;
    const char *pre, *post, *as;
    int jump;               /* after `as`: go on at this token (0: the next) */
} CTok;

struct CId {
    const char *s;
    int n, kw;
    int weak;               /* `#pragma weak` */
    CSym *sym;              /* the innermost ordinary meaning */
    CTag *tag;
    CId *next;
    uint32_t hash;
};

/* ---------- types ---------- */
enum { K_UNK, K_VOID, K_BOOL, K_CHAR, K_SCHAR, K_UCHAR, K_SHORT, K_USHORT, K_INT, K_UINT, K_LONG, K_ULONG, K_LLONG, K_ULLONG,
       K_INT128, K_UINT128, K_ENUM, K_FLOAT, K_DOUBLE, K_LDOUBLE, K_F16, K_BF16, K_F128, K_MFP8, K_COMPLEX, K_PTR, K_ARRAY, K_FUNC, K_STRUCT, K_UNION, K_VECTOR, K_VALIST };
enum { Q_CONST = 1, Q_VOLATILE = 2, Q_ATOMIC = 4 };
struct CTy {
    uint8_t kind, qual, vararg, oldstyle;
    uint8_t noreturn;
    int align;              /* asked for by an attribute, else 0 */
    CTy *base;              /* pointer, array, vector, function's result, complex */
    int64_t len;            /* array, vector: elements; -1 not known yet, -2 known only at run time */
    CTag *tag;              /* struct, union, enum */
    CTy **params; int nparams;
    CSym *tydef;            /* the name it was written with, for messages */
};

typedef struct {
    CId *name;              /* NULL: an unnamed member (a struct or union whose members are ours, or a bit-field's padding) */
    CTy *ty;
    int width;              /* bit-field, else -1 */
    int align;              /* asked for */
    int packed;
    int64_t off;            /* bytes; for a bit-field the bit is in `bit` */
    int64_t bit;            /* from the start of the struct, in bits */
    int s0, s1;             /* the tokens of its specifiers, [s0, s1) */
    int d0, d1;             /* the tokens of its declarator, with width and attributes */
    int first;              /* the first declarator after its specifiers */
} CField;

struct CTag {
    int kind;               /* K_STRUCT, K_UNION, K_ENUM */
    CId *name;              /* NULL: none */
    CSym *tydef;            /* the first typedef of a tag without a name */
    int depth;              /* scope: 0 file */
    CSym *fn;               /* the function it is defined in, or NULL */
    int complete, laid, packed, align_attr, pack, flexible, sys;
    int file, line;
    int named_in;           /* the file that first names it */
    CField *f; int nf;
    int64_t size; int align;
    int t0, open, close;    /* tokens: `struct`, `{`, `}` */
    /* enum */
    CSym **members; int nmembers;
    CTy *ety;               /* the integer type of an enum */
    CTag *outer;            /* a tag defined inside another's members */
    int room;               /* one more than the spare bytes it asks for, or 0 */
    int fixed;              /* its size is asserted somewhere */
    int sized;              /* SZ_* */
    int index;
    CDecl *decl;            /* the declaration it is defined in */
    CDecl *named;           /* the one that first names it: outside of it, another prototype's `struct S` would be another S */
    CField *moved; int nmoved;  /* the layout to emit, with padding. f stays in declaration order for initialisers */
};

/* ---------- names ---------- */
enum { S_VAR, S_FUNC, S_TYPEDEF, S_ENUMC, S_LABELC };
enum { ST_NONE, ST_STATIC, ST_EXTERN, ST_AUTO, ST_REGISTER, ST_TYPEDEF };
/* what is done with a variable; the address-taken flags are about the object, whichever part of it */
enum { U_READ = 1, U_WRITE = 2, U_ADDR = 4 /* its address goes somewhere */, U_ADDRW = 8 /* where it may be written through */,
       U_CMP = 16 /* its address is compared or subtracted */ };
typedef struct { int d0, d1, a0, a1, i0, i1; CDecl *decl; } CDef;   /* tokens: declarator, attributes, initialiser; the declaration */
struct CSym {
    CId *id;
    int kind, st;           /* S_*, ST_* */
    CTy *ty;
    int depth;              /* 0 file */
    int thread, is_param, inl;
    int tok;                /* where it is first named */
    int sys;                /* declared in a system header */
    int64_t val;            /* S_ENUMC */
    CSym *fn;               /* the function a local belongs to */
    int uses;               /* U_* */
    int defined;            /* function: has a body. variable: has a definition here */
    int taken;              /* function: its address is wanted (a stub's name is used) */
    int raw;                /* function: its address is wanted as it is */
    int weak;
    int fallback;           /* a function whose definition itself is weak: another file's comes first */
    int ctor;               /* the token of `constructor`, or 0 */
    int refd;               /* named somewhere */
    int copied;             /* a local: its value or its address goes somewhere */
    CId *alias;
    int body;               /* function: the token of its `{` */
    int nparams; CSym **params;
    CDef *defs; int ndefs;  /* variables of the file, statics: every declaration of it here */
    CDecl *decl;            /* the first declaration that names it */
    int nth;                /* static local: which one of its name in its function */
    int *use_toks; int nuse;    /* static locals and functions: the tokens that name it, for renaming */
    int label_addr;         /* it holds a label's address, or how far apart two are */
    int asmname;            /* it has an asm name of its own */
    /* parameters: whether a function pointer passed in only gets called */
    int kept;
    struct { CSym *fn; int arg; } *passes; int npasses;
    struct CVar *var;       /* what cfemit.c decided */
};

/* one declaration of the file */
struct CDecl {
    int t0, t1;             /* tokens [t0, t1) */
    int spec0, spec1;       /* its specifiers */
    int storage;            /* the token of `static`/`extern`, or -1 */
    int fnbody;             /* a function's `{`, or -1 */
    int is_static_assert, local;
    CSym *fn;               /* local: in this function */
    CSym **syms; int nsyms; /* what it declares */
    CTag **tags; int ntags; /* tags it defines */
    CSym **refs; int nrefs; /* names of the file it uses */
    CTag **trefs; int ntrefs;
    int nrefs_head, ntrefs_head;    /* function: those before its body */
    int index, need;
};

/* ---------- expressions ---------- */
enum { X_NUM, X_FLT, X_STR, X_ID, X_CALL, X_INDEX, X_DOT, X_ARROW, X_POSTINC, X_PREINC, X_ADDR, X_DEREF, X_UNARY, X_NOT, X_SIZEOF, X_CAST,
       X_COMPOUND, X_BIN, X_AND, X_OR, X_COND, X_ASSIGN, X_OPASSIGN, X_COMMA, X_STMT, X_LABEL, X_GENERIC, X_VAARG, X_BUILTIN };
struct CEx {
    uint8_t kind, isconst, paren;
    int op;
    CTy *ty;
    CEx *a, *b, *c;
    CEx **args; int nargs;
    CSym *sym;
    CField *fld; CTag *in;  /* X_DOT, X_ARROW: the member, and the struct it is directly in */
    int64_t iv;             /* value of an integer constant */
    double fv;
    int t0, t1;
    int tok;                /* X_ID: the name itself */
};

/* a value in a braced list that has no designator, and the one it would have: `.b[2].c` */
typedef struct { int tok; const char *path; } CPlace;

/* a use of a function's address that may be left as it is once the whole file is known */
typedef struct { CSym *fn; int tok; CSym *callee; int arg; } CPass;

/* a value of one type turned into a pointer to a struct */
typedef struct { CTag *to; CTy *from; CSym *callee; int t0, t1; int is_cast; CTag *szof; int one, many; /* its size is asked for, once; for more than one */ } CConv;

/* what is known about the size of a type: it was asked for, other than to clear one or to count an array */
enum { SZ_USED = 1, SZ_OUTSIDE = 2 /* handed to something that reads or writes files or sockets */ };

typedef struct {
    const char *path;       /* as the compiler was given it */
    const char *src; size_t n;
    CTok *t; int nt;
    const char **files; int nfiles;
    CDecl **decls; int ndecls;      /* of the file, in order */
    CTag **tags; int ntags;         /* every struct, union and enum with a body, in order */
    CSym **vars; int nvars;         /* variables of the file and static locals */
    CSym **funcs; int nfuncs;
    CPass *passes; int npasses;
    CConv *convs; int nconvs;
    struct { CTag *a, *b; int tok; } *puns; int npuns;      /* casts between pointers to two structs */
    struct { CSym *s; CDecl *d; } *autos; int nautos;       /* locals of a struct type that start as anything */
    int *dtors; int ndtors;         /* tokens of `destructor` */
    CPlace *places; int nplaces;    /* in lists for structs that were laid out by hand */
    CSym **syms; int nsyms;         /* all of the file's scope */
    int neon;                       /* GCC's pragma declared the NEON tuples */
    int unsigned_char;              /* plain char in this translation unit */
    int nerr;
    char err[512];
} CUnit;

/* tag_done is told of every type as soon as it is known, and may set `moved` */
CUnit *cf_parse(const char *path, const char *src, size_t n, void (*tag_done)(CUnit *u, CTag *g));
const char *cf_type(const CTy *t);
int64_t cf_sizeof(CTy *t);
int cf_alignof(CTy *t);
void cf_layout(CTag *t);
void *cf_alloc(size_t n);
char *cf_fmt(const char *fmt, ...);
CId *cf_id(const char *s);
CTy *cf_bytes(int64_t n);       /* unsigned char[n] */
char *cf_spell(const CTy *t, const char *inner);        /* `T inner` as C writes it; NULL: it has no name */
CEx *cf_value(const char *text);        /* an expression at the end of the unit read last, or NULL */
void cf_drop_tokens(void);      /* after the last cf_value of a unit read for its headers */

/* ---------- writing it out again (cfemit.c) ---------- */
enum { V_CODE, V_MEM, V_CONST };    /* stays in the code; program memory; a constant whose address is known by, one place for good */
typedef struct CVar {
    int cls;
    int constant;           /* never written */
    const char *link;       /* the name the linker knows it by */
    const char *name;       /* the name in the text, if it had to change */
} CVar;

/* What the rest of the program means for one file, a line each:
 *   X name                 a library's, though the program declares it
 *   C name                 a constant of the program whose address is known by somewhere
 *   S key bytes            the type gets a last member of so many unused bytes
 *   L key size align bit,bit,...       the type's members lie there, one for each in the order they are written
 *   D link room            this variable is defined now, with so many bytes behind it
 *   M name link            this variable or function moved here from another file and lies there under that name
 *   R link                 its initialiser is wanted beside the one that exists */
typedef struct {
    const char *unit;       /* the file's name within the program */
    int own_stubs;          /* define the stubs of this file's functions here (for tests that link plain programs) */
    int all_memory;         /* define every variable, whatever the plan says */
    const char *plan;
} CEmit;

CUnit *cf_open(const char *path, const char *src, size_t n, const CEmit *o);   /* cf_parse, told of the plan, and cf_classify */
char *cf_code(CUnit *u, const CEmit *o);        /* the file, its memory declared but not defined */
char *cf_memory(CUnit *u, const CEmit *o);      /* its memory, or NULL if none of it is wanted */
char *cf_summary(CUnit *u, const CEmit *o);     /* what clayout.c wants to know of it */
const char *cf_link_part(const char *unit);     /* a file's name as a part of a linker name */

#endif
