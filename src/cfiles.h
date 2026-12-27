/* cfiles.h: the C files of a program, from source to what the linker takes
 * (cfiles.c), and what the holder is told about them. See CFILES.md. */
#ifndef CFILES_H
#define CFILES_H
#include <stdint.h>
#include <stddef.h>
#include "cbang.h"

/* For generated C, including a C! file that uses C headers. Each floating
 * operation rounds on its own, as it does in check.c's constant evaluator. */
#define CB_GEN_FLAGS " -fwrapv -fno-strict-aliasing -fno-math-errno -ffp-contract=off -fstack-usage"

/* In every library of a program with C files, under the name `cb_cfiles`:
 * what is left to do once it is loaded, between two ticks. */
typedef struct { uint32_t lib, slot; int32_t fn; } CbSlot;       /* a stub that exists: the library that has its word, which of its words, and how far its function's newest code is from `fn` */
typedef struct { void *to; const void *from; uint64_t start, end; } CbImage;   /* bytes of a constant, or of a longer array's new elements */
typedef struct CbCarry { void *c; int32_t field, out; uint64_t size; } CbCarry;       /* a static of x.c whose value goes into a global of x.cbang, or (out) comes from one of the running version */
typedef struct CbCFiles {
    uint64_t version;       /* CB_CFILES */
    const char *code, *from;    /* the version it is, and the one it can follow; "" on a fresh start */
    uint64_t nslots;
    const CbSlot *slots;
    uint64_t nimages;
    const CbImage *images;
    uint64_t nctors;
    void (**ctors)(void);
    uint64_t nlibs;
    const char (*libs)[17];     /* the versions that slots are in */
    uint64_t nown;
    void **own;                 /* the words of the stubs that are in this library */
    struct CbExportEnv *env;
    uint64_t ncarry;
    const struct CbCarry *carry;
} CbCFiles;
#define CB_CFILES 3
/* The program's own C can name the version it is: `extern const char cb_code_id[];`, as `cbang status` says it after code=. */

typedef struct CfBuild CfBuild;
const char *cfb_lld(void);                              /* linker flags for lld if installed, else "" */
int cfb_any(const char *changeable);                    /* has it C files? */
CfBuild *cfb_open(const char *changeable, int also);    /* NULL: no C files, unless there may be C! files that know of C */
int cfb_units(const CfBuild *b);                        /* how many files */
int cfb_add(CfBuild *b, const char *path, const char *text, Loc loc);     /* one more: a C! file's functions as C */
/* texts[i], C that belongs beside paths[i], as the C preprocessor leaves it */
int cfb_names(CfBuild *b, const char *bin, int n, const char *const *paths, char **texts, int jobs);
void cfb_ours(CfBuild *b, const StructDecl *sd);         /* a struct of C!'s that C only names, laid out */
void cfb_cbang(CfBuild *b, const char *path);           /* there is this C! file, */
void cfb_global(CfBuild *b, const char *path, const char *name, const Type *t, int field);     /* and this global in it */
char *cfb_stack(const CfBuild *b);                      /* what the C compiler says of the stack that cfb_add's texts use */
/* A C file of any place, by its whole path, that is no part of the program but comes with it for one run
 * (`--main`): what it defines goes before what the program does. extra: flags for it. */
void cfb_main(CfBuild *b, const char *path, const char *extra);
uint64_t cfb_hash(const CfBuild *b);                    /* of all their names and bytes */
/* Compiles what is not compiled yet. from: the version that is running, or
 * NULL for a fresh start. *link gets what the linker needs, *notes what the
 * person should know. Returns -1 with diagnostics. */
int cfb_build(CfBuild *b, const char *bin, const char *code, const char *from, int jobs, char **link, char **notes);
int cfb_built(CfBuild *b, const char *bin, const char *code);   /* the library is in place: remember what it runs with */
/* The library of an earlier `cbang --main`, opened, if nothing it was made of has changed; else -1. slot: which main(),
 * key: the program's files. Its path is lib. */
int cfb_kept(const char *bin, const char *slot, uint64_t key, char *lib, size_t n, long *tls);
int cfb_keep(CfBuild *b, const char *bin, const char *slot, uint64_t key, char *lib, size_t n, long tls);      /* lib, just built, moves there; -1: it does not */
int cfb_turn(const char *bin, const char *slot);        /* waits until no other process makes it; what to close then */
long cfb_tls(const char *lib);                          /* bytes of thread-local storage in a library */
#endif
