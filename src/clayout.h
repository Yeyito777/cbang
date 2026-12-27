/* clayout.h: what the C files of a program keep in memory, over the whole
 * program: read from one summary per file, compared with what a running
 * program has, and laid out so that what is there stays where it is. */
#ifndef CLAYOUT_H
#define CLAYOUT_H
#include "cbang.h"

typedef struct LType LType;
typedef struct {
    const char *name;       /* "": unnamed */
    int width, align, packed;
    const char *sig;        /* its type, see clayout.c */
    int64_t bit;            /* where it is, in bits */
} LField;

enum { LT_FIXED = 1,        /* something outside counts on its size */
       LT_PACKED = 2, LT_FLEX = 4, LT_LOCAL = 8,
       LT_MULTI = 16,       /* files disagree about what it is */
       LT_HELD = 32,        /* there may be one in memory between two ticks */
       LT_DIRTY = 64,       /* its spare bytes may not be zero */
       LT_ROW = 256,        /* there are arrays of it on the heap */
       LT_GONE = 128 };     /* an earlier version's: memory of it may be left */
struct LType {
    const char *key;
    int kind;               /* 's', 'u' or 'e' */
    int flags, pack, align_attr;
    LField *f; int nf;
    const char *body;       /* as the summary has it */
    int64_t size; int align;
    int room;               /* 0: none asked for; else one more than the bytes its source asks for */
    int64_t spare_at, spare;    /* unused bytes at its end, zero in every object */
    int laid;
    const char *dirty_at;   /* where memory of it comes from that may hold anything */
    LType *old;             /* the running program's */
    int moved;              /* laid out by hand: members are not where the compiler would put them */
    const char *plan;       /* what files that know it are told (cfront.h), or NULL */
};
typedef struct LVar LVar;
struct LVar {
    const char *link, *sig;
    const char *at;         /* the name it lies under: its own, or the one it had in another file */
    LVar *old;              /* the running program's */
    int thread, constant, cls;
    int64_t size, room;     /* bytes; and how many it can grow to */
    int align;
    const char *unit;
    uint64_t init;          /* of the text of its initialiser */
    const char *table;      /* a constant table's structs: `index:hash,` each */
    int inited, unsure;     /* it has one; one whose value the text does not tell */
    int given;              /* its address goes somewhere */
    int gone, define, again;    /* now: define it; its initialiser is wanted beside it */
    int64_t from;           /* again: copied from this byte on */
    int moved;              /* the running program's: under another name now */
};
typedef struct { const char *link, *sig, *at; int defined, strong, taken, isstatic, stub, old_stub, gone, moved;
                 const char *lib; int slot; /* which library has the word its stub jumps through, and which one it is */ } LFunc;   /* stub: it has one; old_stub: from before */
typedef struct { const char *name, *text; NameMap fns; } LUnit;     /* a file and its functions, `name:hash;` each */

/* A global of a C! file, for what x.c kept in a static and x.cbang keeps in a global of that name (or the other way). */
typedef struct { const char *unit, *name, *sig; int field; } LGlob;
/* A struct of C!'s, by the name C has for it or would have (`Node@src/x.c`); `used`: its fields end there, and zeros follow, unless `dirty`. */
typedef struct { const char *name; int64_t size, used; int align, dirty; LField *f; int nf; Loc loc;
                 const char *was;               /* it was this struct of C's until now */
                 const char *shown, *old;       /* what C! calls it, and called it in the running program */
                 const char *added, *dirty_at; Loc added_at;    /* it has a new field */
                 const char **from; int nfrom;  /* the functions its memory comes from */
                 LType *t; } LOurs;             /* as a type, once somebody asks */
typedef struct { const LVar *v; int field; int out; } LCarry;      /* its value goes along: into the global `field` of the new program, or out of that of the running one */

typedef struct {
    LGlob *globs; int nglobs;
    LOurs *ours; int nours;
    NameMap enums;          /* C!'s, as the bodies of C's */
    const char **cbang; int ncbang; /* the C! files, as units: `src.a.c` is src/a.cbang */
    LCarry *carry; int ncarry;
    LType **types; int ntypes; NameMap tmap;
    LVar **vars; int nvars; NameMap vmap;
    LFunc **funcs; int nfuncs; NameMap fmap;
    LUnit **units; int nunits; NameMap umap;
    NameMap known;          /* constants whose address is known by in some file */
    const char **ctors; int nctors;
    const char **ran; int nran;     /* constructors that ran and are gone, or are in another file now */
    const char **libs; int nlibs;   /* what the running program has loaded, oldest first */
    int threads;            /* it starts threads */
    const char *notes;      /* what a change does that may not be meant, or NULL */
    NameMap clears;         /* functions that return cleared memory, by what they get it from: text, tabs between */
    const char **rows; int nrows;   /* types there are arrays of on the heap */
    const char **raw; int nraw;     /* the summaries' lines about memory that may not be clear */
} LProg;

/* why something cannot be done to a running program, in a word for counting and in a sentence for people */
typedef struct { const char *kind, *text; } LRefusal;

void cl_read(LProg *p, const char *summary);            /* one file's; all of them first, then: */
extern int cl_rows;
void cl_settle(LProg *p, int spares);                   /* who is held, what is fixed, where everything lies */
int cl_against(LProg *now, LProg *was, LRefusal **out);     /* now, laid out so that it can go on with was's memory */
void cl_extra(LProg *p, char *const *summaries, int n);     /* files beside the program (--main), once it is settled and planned: they change nothing for it */
void cl_plan(LProg *p);                                 /* writes the types' plans */
const char *cl_left(const LProg *now, const LProg *was);    /* what x.c kept and x.cbang does not, for people; "" if nothing */
char *cl_save(LProg *p);                                /* all of it, as a program that runs it has it */
LProg *cl_load(const char *text);
const LType *cl_held(const char *state, const char *name);  /* struct NAME, if the program whose state this file is may have some in memory */
const LType *cl_type(const char *state, const char *key);   /* the same by its whole key */
int cl_dirty(const LType *t);
const char *cl_added(LProg *now, LProg *was, int i);     /* why the new field of C!'s struct i may not start as zero, or NULL */
#endif
