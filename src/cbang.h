/* cbang.h: shared declarations for the C! compiler and holder. */
#ifndef CBANG_H
#define CBANG_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <sys/types.h>

#define CB_VERSION "cbang-0.2.2"
#define CB_THREAD_STACK (64u * 1024 * 1024)
#define CB_LARGE_STACK_LEVEL 18

/* ---------- util ---------- */
typedef struct { const char *file; int line, col; } Loc;
typedef struct { char *p; size_t n, cap; } Buf;

void *xalloc(size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xfmt(const char *fmt, ...);
const char *self_path(void);
void buf_printf(Buf *b, const char *fmt, ...);
void buf_puts(Buf *b, const char *s);
void buf_putn(Buf *b, const char *s, size_t n);
char *read_file(const char *path, size_t *len);
int write_file(const char *path, const char *data, size_t len);
extern int cb_leaks_wanted;
char *process_name(void);     /* in the name of a file that only this process writes */
uint64_t fnv1a(const void *data, size_t n, uint64_t h);
#define FNV_SEED 1469598103934665603ULL
void hash_hex(uint64_t h, char out[17]);
void cb_content_hash(const void *data, size_t n, char out[33]);
int file_exists(const char *path);

/* names to things, for the checker's lookups: a program has thousands of
 * globals, constants and functions, and scanning them for every name it reads
 * was most of a compile. A name put twice keeps its first thing, as a scan
 * from the front would find. */
typedef struct { const char **keys; void **vals; int cap, n; } NameMap;
void *nmap_get(const NameMap *m, const char *key);
void nmap_put(NameMap *m, const char *key, void *val);
void nmap_clear(NameMap *m);

extern int cb_nerrors;
extern Buf cb_diag;
void diag(Loc loc, const char *fmt, ...);
void diag_reset(void);

#define PUSH(a, n, v) do { \
    if (((n) & ((n) - 1)) == 0) (a) = realloc((a), sizeof(*(a)) * ((n) ? (size_t)(n) * 2 : 1)); \
    (a)[(n)++] = (v); } while (0)

/* ---------- lexer ---------- */
enum { T_EOF, T_IDENT, T_INT, T_FLOAT, T_STR, T_PUNCT, T_KW, T_LONG, T_DOUBLE, T_LONG_MIN_MAG, T_UINT, T_ULONG };
typedef struct { int kind; Loc loc; const char *text; int64_t ival; double fval; } Token;
Token *cb_lex(const char *file, const char *src, int *ntok);

/* ---------- AST ---------- */
typedef struct Type Type;
typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Field Field;
typedef struct StructDecl StructDecl;
typedef struct EnumDecl EnumDecl;
typedef struct Func Func;
typedef struct Var Var;
typedef struct Program Program;
typedef struct Module Module;
typedef struct Instance Instance;

enum { TY_VOID, TY_INT, TY_FLOAT, TY_BOOL, TY_ERR, TY_ENUM, TY_STRUCT, TY_HANDLE, TY_ARRAY,
       TY_STR, TY_NULL, TY_NAMED, TY_BAD, TY_BYTE, TY_SLICE, TY_VECTOR, TY_LONG, TY_DOUBLE, TY_PTR,
       TY_SHORT, TY_USHORT, TY_SBYTE, TY_UINT, TY_ULONG,
       TY_CFUNC,            /* a pointer to a function of C's kind */
       TY_COTHER };         /* a type of C's that C! has nothing like: it can be passed on */
struct Type {
    int kind;
    const char *name;       /* TY_NAMED: unresolved name */
    int is_handle;          /* TY_NAMED with '@' */
    StructDecl *sd;         /* TY_STRUCT, TY_HANDLE */
    EnumDecl *ed;           /* TY_ENUM */
    Type *elem;             /* TY_ARRAY, TY_SLICE, TY_VECTOR, TY_PTR */
    int readonly;           /* TY_SLICE, TY_PTR declared const */
    int one;                /* TY_SLICE: `T&`, a view of one thing, whose name is that thing */
    int count;
    Expr *count_expr;
    int storage;            /* schema index of a row or a growable array's pool */
    const char *storage_name;
    Loc loc;
    Type **params; int nparams, variadic;   /* TY_CFUNC, whose elem is the result */
    int bare;               /* TY_CFUNC: the function itself, as a typedef can name it */
    const void *c;          /* TY_CFUNC, TY_COTHER: the type as cfront.c has it */
};

struct Field {
    const char *name;
    Type *type;
    Loc loc;
    Expr *def;
    int has_default;
    int64_t def_i;
    double def_f;
    int slot;               /* effects.c: its place in the struct that holds it */
    int pinned;             /* a global: something may keep its address (1), or did in the running program */
    int viewed;             /* a global passed as a view */
    int64_t at;             /* where it lies, in a struct or globals with a layout of their own (layout.c) */
    int how;                /* a struct of C's: CH_* (cinc.h) */
    int fixed;              /* it is declared const */
};

struct StructDecl {
    const char *name;
    Instance *instance;
    Field **fields;
    int nfields;
    Loc loc;
    int is_old;
    int index;              /* type index == pool index */
    int visiting, emitted;
    int pointed;            /* something may point into one: it stays where it is, and what is in it too */
    int viewed;             /* an array in one was passed as a view */
    int uncleared;          /* its spare room may hold anything */
    int laid;               /* layout.c gave its fields their places: `at`, size, align, used */
    int64_t size, used;     /* used: the end of all it ever held; from there to size are zeros */
    int align;
    Loc uncleared_at;
    const char *vector;     /* a vector of C's (__m128i): its bytes and elements; those that agree in it are one type */
    const char *c_name;     /* C knows it by this name, and nothing else of it */
    Func *migrate;
    StructDecl *renamed_from;
    NameMap fmap;           /* check.c: fields by name, for the first fmap_n fields */
    int fmap_n;
    const char *c_key;      /* a struct or union of C's (cinc.c): what it is known by */
    const void *c;          /* once its members are known: its CTag */
};

struct EnumDecl {
    const char *name;
    const char **members;
    int n;
    Loc loc;
    int is_old;
    int index;
};

typedef struct { const char *name; int code; Loc loc; } ErrorDecl;
/* what stands between the braces of a constant table: a value, or a list for an array or a struct */
typedef struct Init Init;
struct Init { Loc loc; const char *field; Expr *at; Expr *e; Init **items; int n; int place; int64_t i; double f; };   /* `.field = `, `[at] = ` */
typedef struct { const char *name; Type *type; Expr *value; Loc loc; int is_float; int64_t i; double f; int resolved, resolving, task_count; Init *table;
                 int ranged; int64_t least, most; } ConstDecl;      /* prove.c: of the numbers in the table, if ranged is 1 */

struct Var {
    const char *name;
    Type *type;
    int id;
    int is_ref;             /* migrate's old/new: emitted as (*name) */
    int readonly;
    int par_level;          /* how many parallel bodies enclose its declaration */
    int is_text;            /* an export's view that C gives as `const char *` alone */
    int is_param;           /* index + 1 among the function's parameters */
    int assigned;           /* reassigned somewhere after its declaration */
    int no_borrow;          /* a view, address or parallel copy is taken, or it is a parameter that is written */
    int borrowed;           /* a struct parameter passed by address instead of copied */
    int reused;             /* prove.c: the address of its object is kept beside this handle */
    Func *fn;               /* the function it was numbered in, and its number there (emit.c) */
    int num;
    Loc loc;
};

enum { EX_INT, EX_FLOAT, EX_BOOL, EX_NULL, EX_STR, EX_IDENT, EX_FIELD, EX_INDEX, EX_CALL,
       EX_UNARY, EX_BINARY, EX_CAST, EX_NEW, EX_TRY, EX_CATCH, EX_COND, EX_VIEW, EX_LONG, EX_DOUBLE,
       EX_ADDR, EX_DEREF, EX_SIZEOF, EX_NEWMEM, EX_RESIZE, EX_PART,
       EX_CALLP };          /* a call through a pointer to a C function, `a` */
enum { SP_NONE, SP_LEN, SP_COPY, SP_FILL, SP_PUSH, SP_RESIZE, SP_VIEW, SP_MACRO, SP_MIN, SP_MAX, SP_BITS };
enum { ID_VAR, ID_GLOBAL, ID_CONST, ID_ENUM, ID_ERR, ID_BUILTIN, ID_C, ID_FUNC, ID_TABLE };

typedef struct Builtin {
    const char *name;
    const char *sig;        /* return type then params: i=int f=float b=bool v=void; views:
                               s=const byte[] S=byte[] F=const float[] I=const int[] */
    const char *cfmt;       /* C expression with %s for the arguments, or NULL to call host */
    const char *host;       /* member of CbHost to call */
    int fallible;
    int level;              /* the floor level that introduced it; 0 = always there */
    int pure;               /* safe during migration: uses only its arguments */
    const char *wide_cfmt;  /* math overload compiled into the program */
} Builtin;

/* The floor only grows. A running game's holder has the floor it was started
 * with, so a program may use a function only if that holder has it. Levels up
 * to 5 predate this scheme. */
#define CB_FLOOR_LEVEL 40
#define CB_UNSAFE_LEVEL 32
#define CB_KINDS_LEVEL 32       /* short, ushort, sbyte, uint and ulong in memory */
#define CB_POINTERS_LEVEL 33    /* pointers in memory */
#define CB_EXPORT_LEVEL 35      /* functions that C calls */
#define CB_PHASE_LEVEL 17

/* A struct, or all globals together, may be at most 1 GB. The layout tables
 * the holder reads (rt.h) hold sizes and offsets in 32 bits, so 4 GB is the
 * hard end; a live change that moves the layout holds the old memory and the
 * new together while it migrates, and a fresh start zeroes all of it. The
 * generated C asserts it too. */
#define CB_MAX_TYPE_BYTES ((int64_t)1 << 30)
/* So no array has more elements than this, and no view of one made elsewhere
 * may: a sum of a place in it and a small number is then an int. */
#define CB_VIEW_MAX ((int64_t)1 << 30)

typedef struct { __int128 lo, hi; } Span128;
struct Expr {
    int kind;
    Loc loc;
    Type *type;
    int64_t ival;
    double fval;
    const char *name;
    const char *op;
    Expr *a, *b, *c;
    Expr **args;
    int nargs;
    Type *cast_to;
    /* resolved by the checker */
    int ident_kind;
    Var *var;
    Field *field;
    ConstDecl *table;       /* ID_TABLE */
    Func *fn;
    const Builtin *bi;
    StructDecl *sd;         /* EX_NEW target; EX_FIELD: struct that owns the field */
    int via_handle;         /* EX_FIELD through a handle */
    int via_ptr;            /* EX_FIELD through a pointer */
    int unchecked;          /* unsafe code: no test before it; EX_CAST from a real number: as the machine does it */
    int hex;                /* EX_INT written 0x...: its bits, for an unsigned type; EX_FLOAT written with an f */
    int static_ok;          /* EX_INDEX proven safe, ival stores its checked index */
    int safe;               /* prove.c: its check cannot fail; EX_FIELD: the object's address is at hand */
    int walked;             /* prove.c: it has been judged; 2: and the walk was over in it */
    Span128 *said;          /* CBANG_PROVE=test: what prove.c takes its value to lie between */
    int is_alive;           /* EX_CALL alive(h) */
    int is_print;
    int special;            /* EX_CALL: SP_LEN, SP_COPY, SP_FILL */
    struct CName *cn;       /* ID_C, SP_MACRO: a name of C's */
};

enum { ST_BLOCK, ST_DECL, ST_ASSIGN, ST_EXPR, ST_IF, ST_WHILE, ST_FOR, ST_FOREACH, ST_BREAK,
       ST_CONTINUE, ST_RETURN, ST_FAIL, ST_FREE, ST_SWITCH };

typedef struct { Expr **labels; int nlabels; int is_default; Stmt **body; int nbody; Loc loc; } Case;

struct Stmt {
    int kind;
    Loc loc;
    Stmt **body;
    int nbody;
    Var *var;               /* ST_DECL, ST_FOREACH */
    Type *decl_type;
    Expr **inits;           /* ST_DECL: int a[] = { ... } */
    int ninits;
    int has_inits;
    Expr *e;                /* init / condition / value / rhs */
    Expr *lhs;
    const char *op;         /* ST_ASSIGN: "=", "+=", ... */
    Stmt *init, *step, *then, *els;
    const char *pool_name;  /* ST_FOREACH */
    StructDecl *pool_sd;
    Case **cases;
    int ncases;
    int is_try;
    int is_unsafe;          /* ST_BLOCK written `unsafe { }`; a loop in unsafe code, which spends no budget;
                             * ST_ASSIGN whose division is not tested */
    int safe;               /* ST_ASSIGN: prove.c: the divisor is 1 or more */
    int walked;             /* prove.c: the last walk that came here */
    struct {                /* prove.c, a loop: every round adds `by` to var once, in `at`, and it goes on only while */
        Var *var;           /* var has not passed `to`, which the loop does not change; NULL if not known */
        int64_t by;
        Expr *to;
        Stmt *at;
        int strict;         /* it ends at `to`, not after it */
        int rounds;         /* how many at most, if that is known and there are few, or 0 */
    } counted;
    int phase_pct;           /* capped call in tick, 0 for ordinary statements */
    Expr **protected_globals;
    int nprotected;
    int protect_cost;
    Stmt *catch_block;
    Var *catch_var;
    const char *catch_name;
    int label;              /* loops: label number, set by the emitter */
    int is_parallel;        /* `parallel for` or `parallel { }` */
    Var **caps;             /* outer locals a parallel body reads */
    int ncaps;
    Expr *range_end;        /* parallel for (int i = a; i < END; i++) */
};

struct Func {
    Module *module;
    Instance *instance;
    Func *contract;         /* registry method implemented by this function */
    const char *name;
    Type *ret;
    Var **params;
    int nparams;
    Stmt *body;
    Loc loc;
    int is_unsafe;          /* returns its value directly, cannot fail, spends no budget */
    int is_extern;          /* a C function, with no body here */
    int variadic;           /* is_extern, declared with ... */
    const char *c_name;     /* is_extern, `= "free"`: what C calls it */
    int in_loop;            /* emit.c: some call of it is in a loop */
    int64_t locals;         /* emit.c: bytes of its arrays and structs */
    int spends;             /* facts.c: a call of it uses the budget (0 unknown, 1 no, 2 yes) */
    int is_inline;          /* written `inline`: copied wherever it is called */
    int is_export;          /* C calls it, by its name without the module or through its address */
    int is_main;            /* is_export: only the program's own thread does, so it may use globals */
    Expr *otherwise;        /* is_export: what C gets where it fails */
    Expr *budget_expr;      /* is_export: its own, not a tick's */
    int64_t budget;
    int ctx;                /* bits: 1 it uses globals, 2 it wants a context (rt.h) of its call, to spend and to fail in */
    int through;            /* EX_CALLP: `c` is the type of the pointer */
    const void *c;          /* a function of C's, or an export a header declares: its CSym */
    int entry;              /* prove.c: called from where it does not look, with anything */
    Span128 *takes, gives;  /* prove.c: what its parameters (a view: its length) and its result can be */
    Var **kept; int nkept;  /* prove.c: its reused handles */
    int walked;             /* CBANG_PROVE=test: the walk of prove.c that stands */
    int wild;               /* facts.c: unsafe code or C may run in a call of it */
    uint64_t *frees;        /* facts.c: the structs whose objects a call may free, a bit each */
    int can_fail;           /* emit.c: an Error can leave it (0 unknown, 1 no, 2 yes) */
    int has_phase;
    int has_depth;
    Expr *depth_expr;
    int depth_limit;
    int recursive;
    int depth_slot;
    int index;
    Func **callees;
    int ncallees;
    int island_entry, island_checked;
    int warm_checked, warm_backend;
    const char *warm_forbidden;
    const char *game_only;      /* operation unavailable in a worker */
    Loc game_only_at;
    int is_migrate;
    const char *impure;      /* first operation that rules out a migration helper */
    int helper_checked;
    const char *mig_type, *mig_old, *mig_new;
    StructDecl *mig_sd, *mig_old_sd;
    /* Tarjan */
    int t_index, t_low, t_on, scc;
    /* stack bound */
    long frame;
    /* what it reads and writes, for `parallel` (effects.c) */
    struct Effects *fx;
};

/* A registry declares methods. Its members are modules implementing them. */
struct Module {
    const char *name, *registry;
    Loc loc;
    int is_registry, order;
    NameMap values, functions, types;  /* short name to qualified name or Func */
    Func **methods; int nmethods;
    Module **members; int nmembers;
};

typedef struct { Module *scope; Expr *expr; } ModuleRef;
typedef struct { Module *scope; const char **name; Loc loc; } TypeRef;     /* where a type is named */

struct Instance {
    const char *generic, *name;
    Loc loc;
    Type **args; int nargs;
};
void diag_instance(const Instance *in, int before);
typedef struct {
    Loc loc;
    const char *owner;       /* new struct name, NULL for a struct rename */
    const char *from, *to;
    int type_index, field_index;
} Rename;

struct Program {
    int use_scheduler;
    int use_proofs;         /* `use proofs;`: checks that cannot fail are left out (prove.c) */
    NameMap generics;          /* name to Generic (parse.c) */
    Instance **instances; int ninstances;
    Module **modules; int nmodules;
    ModuleRef *refs; int nrefs;
    TypeRef *trefs; int ntrefs;
    NameMap private_names, private_types;
    const char *from_state; /* the running program's binary/CODE.cstate */
    NameMap ctags;          /* structs of C! that C knows by name only: `struct T` to StructDecl (cinc.c) */
    StructDecl **structs; int nstructs;
    EnumDecl **enums; int nenums;
    ErrorDecl **errors; int nerrors;
    ConstDecl **consts; int nconsts;
    Func **funcs; int nfuncs;
    const char *migration_file;   /* source identity for one-shot declarations */
    Func **migrates; int nmigrates;
    Rename **renames; int nrenames;
    int migration_v2;        /* renames, graph access or recursive helpers */
    Field **globals; int nglobals;
    StructDecl *state;
    Type **storage; int nstorage;    /* schema-only types after state */
    Program *old;
    int is_old;
    int ndepth;
    int nscc;
    int wide_schema;           /* long or double fields, including arrays */
    int more_kinds;            /* short, ushort, sbyte, uint or ulong in memory */
    int uses_unsafe;           /* unsafe code or C functions: the holder asks for --allow unsafe */
    const char **links; int nlinks;    /* libraries named with `link` */
    Program *running;          /* what `old` was, also while it is not compared with */
    int pointers;              /* memory holds pointers: nothing they can point to moves */
    int view_pointers;         /* a view is made a pointer somewhere */
    int own_layout;            /* its memory is not laid out as on a fresh start */
    int64_t state_used;        /* pointers: the end of all globals it ever had */
    int has_c;                  /* C files may define names that no C! file mentions */
    struct CInc **incs; int nincs;      /* files that know C's names */
    NameMap ctypes;             /* C's structs that they use, by key */
    int floor_needed;           /* the newest floor level any call needs */
    const char *floor_needed_by;
};

/* ---------- compiler passes ---------- */
void cb_parse(Program *p, const char *file, const char *src);
void cb_specialize(Program *p);
void cb_modules(Program *p);
const char *cb_cname(const char *name);
void cb_check(Program *p, const char *entry_file);
void cb_effects(Program *p);
int cb_writes(Func *f);         /* anything but its own locals? */
int cb_writes_global(Func *f, const void *global);
void cb_facts(Program *p);      /* wild and frees of every function */
extern int cb_prove_test;      /* CBANG_PROVE=test: all that prove.c takes for certain is tested as the program runs, which ends with where and what if it is not so */
void cb_prove(Program *p);      /* leaves out checks that cannot fail; after cb_check, before cb_emit */
int cb_in_order(const Expr *e); /* EX_INDEX: must C be made to do the array before the index? */
int cb_smaller(Stmt *s, int most);      /* fewer expressions and statements than that? */
enum { CB_SHORT_LOOP = 30 };             /* a loop's body so small that a test of the budget in each round shows */
int cb_plain_loop(Stmt *loop);  /* is its round all that uses the budget in it? */
int cb_spends_only_rounds(Stmt *loop);  /* does nothing in the loop use the budget but its rounds and those of loops in it? */
char *cb_schema_text(Program *p);
void cb_layout(Program *p);     /* where everything lies in a program whose memory holds pointers */
int64_t cb_type_layout(Type *t, int64_t *align);
/* The size of a struct whose fields end at `end` and that cannot move once it
 * exists: with room for fields still to come. For C! (layout.c) and C (clayout.c). */
int64_t cb_roomy_size(int64_t end, int64_t align, int64_t min);
#define CB_SAY_FIELD_TYPE "%s.%s cannot change from %s to %s while the program runs: something may point to a %s, so those that exist stay as they are. Give the field another name, or start the program again"
#define CB_SAY_FIELD_ROOM "%s.%s does not fit into the %s structs that exist: something may point to them, so they stay as they are, with %lld bytes to spare, and this takes %lld. Start the program again for it"
#define CB_SAY_GLOBAL_TYPE "global '%s' cannot change from %s to %s while the program runs: something may point to it, so it stays as it is. Use another name, or start the program again"
StructDecl *cb_find_struct(Program *p, const char *name);
Field *cb_find_field(StructDecl *sd, const char *name);
int cb_has_default(Type *t);
int cb_extern_known(Func *f);   /* emit.c: compiled in place, not declared */
char *cb_emit(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash);
/* The same C laid out in up to max_units groups of functions (unit_min
 * bytes each as a target; 0 for any size), plus a build id in large builds.
 * Each piece follows a CB_UNIT_MARK: everything before the first mark,
 * followed by one piece, is a translation unit of its own. */
char *cb_emit_units(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash,
                    int max_units, size_t unit_min);
/* The same program as many small files of C of its own, the last of them with
 * the library's tables: a light build's (compile.c). */
char **cb_emit_light(Program *p, const char *code_hash, const char *source_hash, const char *schema_hash, const char *from_hash, int *npieces);
/* A standalone translation unit with only the declarations it needs,
 * or NULL for a build using the shared header. */
char *cb_piece_file(const char *src, size_t n, int piece);
#define CB_UNIT_MARK "\n/*@cbang-unit@*/\n"
Type *ty_prim(int kind);
int cb_number_name(const char *name);  /* the kind of a number type that is not a keyword (long, uint...), or 0 */

const char *type_str(Type *t);
long cb_stack_bound(Program *p, const char *su_text);

/* ---------- driver ---------- */
int cb_light_build(void);
int cb_target_windows(void);    /* native or cross-compiling for x86-64 Windows */
typedef struct {
    int ok;
    char code_hash[17];
    char source_hash[17];
    char schema_hash[17];
    char lib_path[1200];
    int cached;
    const char *used_migrate;   /* exact one-shot source compiled into this change, or NULL */
    int migration_v2;
    int same_layout;        /* it migrates, to the layout it comes from */
    int schema_changed;
    long stack_bound;
    long tls;               /* thread-local storage of its C files */
    int has_c;              /* it has C files */
    char *notes;            /* what to say about the change, or NULL */
    int lib_fd, once;       /* cb_compile_main: the library, open; it is to be deleted after the run */
} CompileResult;
/* The program with C files of any place beside it, as a library of its own (`cbang --main`), kept for the next run. */
int cb_compile_main(const char *dir, int n, char *const *files, const char *flags, CompileResult *res);
int cb_run_main(const char *lib, int fd, const char *dir, int argc, char **argv);      /* holder.c: calls their main() */

/* from_code, from_source: the version that is running, its library's hash and its source's;
 * from_schema, from_text: schema hash and layout of the running program; or
 * NULL for a fresh build.
 * Diagnostics are left in cb_diag. */
int cb_compile(const char *dir, const char *from_code, const char *from_source, const char *from_schema, const char *from_text, int holder_level, CompileResult *out);
enum { CB_CC_KILLED = 2 };  /* -CB_CC_KILLED from cb_compile, CB_CC_KILLED from its subprocess */
int cb_compile_cached(const char *dir, CompileResult *out);   /* a fresh start's library if already built, without parsing; 0 if found */
extern volatile pid_t cb_cc_pid;      /* the C compiler while cb_compile runs it, else 0 */
extern int cb_cc_group;               /* run it in a process group of its own (whose id is cb_cc_pid) */
char *cb_emit_only(const char *dir);

/* ---------- key codes ----------
 * Letters, digits and punctuation are their ASCII code (letters upper case). */
enum {
    CBK_LEFT = 256, CBK_RIGHT, CBK_UP, CBK_DOWN,
    CBK_INSERT = 260, CBK_HOME, CBK_END, CBK_PAGEUP, CBK_PAGEDOWN, CBK_CAPSLOCK,
    CBK_F1 = 270,       /* .. F24 = 293 */
    CBK_LSHIFT = 300, CBK_RSHIFT, CBK_LCTRL, CBK_RCTRL, CBK_LALT, CBK_RALT, CBK_LCMD, CBK_RCMD,
    CBK_SHIFT = 310, CBK_CTRL, CBK_ALT, CBK_CMD,     /* either side */
    CBK_KP_0 = 320,     /* .. KP_9 = 329 */
    CBK_KP_PERIOD = 330, CBK_KP_ENTER, CBK_KP_PLUS, CBK_KP_MINUS, CBK_KP_MULTIPLY, CBK_KP_DIVIDE, CBK_KP_EQUALS,
    CBK_PRINTSCREEN = 340, CBK_SCROLLLOCK, CBK_PAUSE, CBK_MENU, CBK_NUMLOCK,
    CBK_COUNT = 512
};
int cb_key_code(const char *name);

/* ---------- assets ---------- */
typedef struct { char *name; char hash[33]; long size; int32_t version; } Asset;
typedef struct { Asset *items; int n; char id[17]; int32_t version; } Manifest;
int cb_name_ok(const char *s);
int cb_snapshot_assets(const char *dir, char id[17]);
Manifest *cb_manifest_load(const char *dir, const char *id);
void cb_manifest_free(Manifest *m);
const Asset *cb_manifest_find(const Manifest *m, const char *name);

/* ---------- holder ---------- */
typedef struct {
    int headless;       /* no window; also set by --terminal */
    int terminal;       /* the terminal it was started in is the program's, and time is real */
    int paused;         /* tick only when told to with `cbang step` */
    long ticks;         /* 0 = run until quit */
    int fps;            /* 0 = unthrottled (headless only) */
    int width, height, scale;
    double started_ms;  /* CLOCK_MONOTONIC when the process began, for the start-up times in `cbang perf` */
    int allow;          /* CB_ALLOW_*: what the person who started it lets it do beyond its own directory */
    int many;           /* others may already be running from the same directory */
    int quiet;          /* no word of its own about starting and stopping */
    int bare;           /* macOS: the picture fills the whole window, with no title bar */
    int hidden;         /* the window is made but not shown: the program shows it (window_show) */
    int spare;          /* 1: use a copy that waits, and see to it that another does; 2: be the one that waits */
    char **own;         /* cbang's own arguments, without the directory and the program's; ends with NULL */
    const char *class;  /* the name window managers know the window's kind by; NULL: SDL's choice */
    int argc;           /* what follows `--`: the program's own arguments */
    char **argv;
} RunOpts;
enum { CB_ALLOW_PTY = 1, CB_ALLOW_CLIPBOARD = 2, CB_ALLOW_FILES = 4, CB_ALLOW_MICROPHONE = 8, CB_ALLOW_UNSAFE = 16 };
#define CB_MAX_COPIES 256

/* macOS: the calling thread joins the game's work interval, if there is one (holder.c); nothing elsewhere */
void cb_join_game_group(void);
void cb_leave_game_group(void);         /* before the thread ends */
int cb_finish_snapshot(const char *dir, char id[17]);
int cb_add_warm_asset(const char *dir, int index, const char *text);
void cb_prewarm_legacy(const char *dir, const char *path, char id[17]);
int cb_upgrade(const char *dir, int report);
int cb_restoring(void);
int cb_run(const char *dir, RunOpts *o);
void cb_notify(void);                   /* something happened that a sleeping program wants to know of; any thread */
const char *cb_program_dir(void);     /* program root, to keep private caches outside it */
char *cb_plain_dir(const char *dir, int *copy);     /* DIR of DIR@N, and N (0: no number given) */
int cb_copies(const char *dir, int *numbers, int max);
int cb_client(const char *dir, const char *cmd, int quiet, char **reply);
void cb_sock_path(const char *dir, char *out, size_t n);

/* Windows distribution. A bundle loads a prebuilt library and its asset snapshot. */
int cb_build_windows(const char *dir);
#ifdef _WIN32
#ifdef CB_APP
void cb_require_vulkan(void);     /* in cb_app_start for a GPU-only application */
#endif
const char *cb_bundle(void);      /* application name, or NULL for an ordinary launch */
int cb_load_bundle(const char *dir, CompileResult *res, char assets_id[17]);
#endif

#endif
