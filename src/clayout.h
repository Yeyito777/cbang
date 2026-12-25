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
       LT_GONE = 128 };     /* an earlier version's: memory of it may be left */
struct LType {
    const char *key;
    int kind;               /* 's', 'u' or 'e' */
    int flags, pack, align_attr;
    LField *f; int nf;
    const char *body;       /* as the summary has it */
    int64_t size; int align;
    int64_t spare_at, spare;    /* unused bytes at its end, zero in every object */
    int laid;
    const char *dirty_at;   /* where memory of it comes from that may hold anything */
    LType *old;             /* the running program's */
    int moved;              /* laid out by hand: members are not where the compiler would put them */
    const char *plan;       /* what files that know it are told (cfront.h), or NULL */
};
typedef struct {
    const char *link, *sig;
    int thread, constant, cls;
    int64_t size, room;     /* bytes; and how many it can grow to */
    int align;
    const char *unit;
    uint64_t init;          /* of the text of its initialiser */
    int inited, unsure;     /* it has one; one whose value the text does not tell */
    int gone, define, again;    /* now: define it; its initialiser is wanted beside it */
    int64_t from;           /* again: copied from this byte on */
} LVar;
typedef struct { const char *link, *sig; int defined, taken, isstatic, stub, old_stub; } LFunc;      /* stub: it has one; old_stub: from before */

typedef struct {
    LType **types; int ntypes; NameMap tmap;
    LVar **vars; int nvars; NameMap vmap;
    LFunc **funcs; int nfuncs; NameMap fmap;
    NameMap known;          /* constants whose address is known by in some file */
    const char **ctors; int nctors;
    const char **libs; int nlibs;   /* what the running program has loaded, oldest first */
    int threads;            /* it starts threads */
    NameMap clears;         /* functions that return cleared memory, by what they get it from: text, tabs between */
    const char **raw; int nraw;     /* the summaries' lines about memory that may not be clear */
} LProg;

/* why something cannot be done to a running program, in a word for counting and in a sentence for people */
typedef struct { const char *kind, *text; } LRefusal;

void cl_read(LProg *p, const char *summary);            /* one file's; all of them first, then: */
void cl_settle(LProg *p, int spares);                   /* who is held, what is fixed, where everything lies */
int cl_against(LProg *now, LProg *was, LRefusal **out);     /* now, laid out so that it can go on with was's memory */
void cl_plan(LProg *p);                                 /* writes the types' plans */
char *cl_save(LProg *p);                                /* all of it, as a program that runs it has it */
LProg *cl_load(const char *text);
#endif
