/* cfiles.h: the C files of a program, from source to what the linker takes
 * (cfiles.c), and what the holder is told about them. See CFILES.md. */
#ifndef CFILES_H
#define CFILES_H
#include <stdint.h>
#include <stddef.h>

/* In every library of a program with C files, under the name `cb_cfiles`:
 * what is left to do once it is loaded, between two ticks. */
typedef struct { uint32_t lib, slot; int32_t fn; } CbSlot;       /* a stub that exists: the library that has its word, which of its words, and how far its function's newest code is from `fn` */
typedef struct { void *to; const void *from; uint64_t start, end; } CbImage;   /* bytes of a constant, or of a longer array's new elements */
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
} CbCFiles;
#define CB_CFILES 2
/* The program's own C can name the version it is: `extern const char cb_code_id[];`, as `cbang status` says it after code=. */

typedef struct CfBuild CfBuild;
int cfb_any(const char *changeable);                    /* has it C files? */
CfBuild *cfb_open(const char *changeable);              /* NULL: no C files */
uint64_t cfb_hash(const CfBuild *b);                    /* of all their names and bytes */
/* Compiles what is not compiled yet. from: the version that is running, or
 * NULL for a fresh start. *link gets what the linker needs, *notes what the
 * person should know. Returns -1 with diagnostics. */
int cfb_build(CfBuild *b, const char *bin, const char *code, const char *from, int jobs, char **link, char **notes);
int cfb_built(CfBuild *b, const char *bin, const char *code);   /* the library is in place: remember what it runs with */
long cfb_tls(const char *lib);                          /* bytes of thread-local storage in a library */
#endif
