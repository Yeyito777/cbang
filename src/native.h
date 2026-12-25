/* native.h: a library that has C files in it (cfiles.c), in the holder: one
 * more part of holder.c. Its memory is C's own: it does not move and nothing
 * here looks into it. A swap gives the new library's functions to the stubs
 * that exist, and that is all of it. */
#include "cfiles.h"
#include <sys/mman.h>

static const CbCFiles *cfiles_of(const Lib *l) {
    const CbCFiles *c = l->dl ? dlsym(l->dl, "cb_cfiles") : NULL;
    return c && c->version == CB_CFILES ? c : NULL;
}

/* A library with C files stays for good, and so does every one after it:
 * threads and tables anywhere may be in its code, its constants or its memory. */
static int cfiles_stay;

static void cfiles_construct(const CbCFiles *c) { for (uint64_t i = 0; i < c->nctors; i++) c->ctors[i](); }

/* before init, on the thread that runs it */
static void cfiles_first(void) {
    const CbCFiles *c = cfiles_of(&cur);
    if (!c) return;
    cfiles_stay = 1;
    cfiles_construct(c);
}

/* beside the program: the constants that will be written over can be written to */
static void cfiles_prepare(const Lib *l) {
    const CbCFiles *c = cfiles_of(l);
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    for (uint64_t i = 0; c && i < c->nimages; i++) {
        const CbImage *m = &c->images[i];
        uintptr_t a = ((uintptr_t)m->to + m->start) & ~(page - 1), b = ((uintptr_t)m->to + m->end + page - 1) & ~(page - 1);
        mprotect((void *)a, b - a, PROT_READ | PROT_WRITE);
    }
}

/* between two ticks */
static int cfiles_fits(const Lib *l) {
    const CbCFiles *c = cfiles_of(l);
    return !c || !strcmp(c->from, cur.m->code_hash);
}
static void cfiles_swap(const Lib *l) {
    const CbCFiles *c = cfiles_of(l);
    if (!c) return;
    cfiles_stay = 1;
    for (uint64_t i = 0; i < c->nimages; i++) {
        const CbImage *m = &c->images[i];
        /* a word at a time: another thread may be reading it */
        uint64_t k = m->start;
        for (; k + 8 <= m->end && !(((uintptr_t)m->to + k) & 7); k += 8) __atomic_store_n((uint64_t *)((char *)m->to + k), *(const uint64_t *)((const char *)m->from + k), __ATOMIC_RELAXED);
        for (; k < m->end; k++) ((char *)m->to)[k] = ((const char *)m->from)[k];
    }
    for (uint64_t i = 0; i < c->nslots; i++) __atomic_store_n(c->slots[i].slot, c->slots[i].fn, __ATOMIC_RELEASE);
    cfiles_construct(c);
}

/* Their thread-local storage is where C's own is: at a fixed distance from
 * each thread's register, which is as fast as it gets. The system keeps room
 * for that only if it is told so when the process begins. So a program that
 * needs it begins twice: once to find out how much, and then with that room.
 * Nothing exists yet: no thread, no window, no socket. */
#ifdef __linux__
#define TLS_VAR "GLIBC_TUNABLES"
static void cfiles_begin(const char *dir) {
    const char *was = getenv("CBANG_TUNABLES");
    if (was) {
        if (*was) setenv(TLS_VAR, was, 1);
        else unsetenv(TLS_VAR);
        unsetenv("CBANG_TUNABLES");
        return;
    }
    CompileResult res;
    if (cb_compile_cached(dir, &res)) {
        char *argv[] = { (char *)self_path(), "--cbang", "compile", (char *)dir, NULL };
        pid_t pid;
        if (posix_spawn(&pid, self_path(), NULL, NULL, argv, environ)) return;
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) { }
        if (cb_compile_cached(dir, &res)) return;       /* prepare() says what is wrong */
    }
    if (!res.has_c || !res.tls) return;
    Buf all = { 0 };
    char part[4096];
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    for (ssize_t got; fd >= 0 && (got = read(fd, part, sizeof part)) > 0;) buf_putn(&all, part, (size_t)got);
    if (fd >= 0) close(fd);
    if (!all.n) return;
    char *args = all.p;
    char **argv = NULL;
    int argc = 0;
    for (size_t i = 0; i < all.n; i += strlen(args + i) + 1) PUSH(argv, argc, args + i);
    PUSH(argv, argc, NULL);
    was = getenv(TLS_VAR);
    setenv("CBANG_TUNABLES", was ? was : "", 1);
    /* the rest is for thread-local variables that changes will add */
    setenv(TLS_VAR, xfmt("%s%sglibc.rtld.optional_static_tls=%ld", was ? was : "", was && *was ? ":" : "", res.tls + res.tls / 4 + 16384), 1);
    execv("/proc/self/exe", argv);
    unsetenv("CBANG_TUNABLES");
}
#else
static void cfiles_begin(const char *dir) { (void)dir; }
#endif
