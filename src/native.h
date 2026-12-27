/* native.h: a library that has C files in it (cfiles.c), in the holder: one
 * more part of holder.c. Its memory is C's own: it does not move and nothing
 * here looks into it. A swap gives the new library's functions to the stubs
 * that exist, and that is all of it. */
#ifdef _WIN32
/* C files need the ELF stubs and TLS layout. Refuse a library with C files
 * even if it was somehow built without the compiler's platform check. */
static const int cfiles_stay;
static int cfiles_open(Lib *l) { return dlsym(l->dl, "cb_cfiles") != NULL; }
static void cfiles_first(void) { }
static void cfiles_prepare(const Lib *l) { (void)l; }
static int cfiles_fits(const Lib *l) { (void)l; return 1; }
static void cfiles_carry(const Lib *l, const CbModule *m, void *state, int out) { (void)l; (void)m; (void)state; (void)out; }
static void cfiles_swap(const Lib *l) { (void)l; }
#else
#include "cfiles.h"
#ifdef __linux__
#include <link.h>
#endif

static int cfiles_open(Lib *l) {       /* once, for looking up a name reads much of its file */
    l->cfiles = dlsym(l->dl, "cb_cfiles");
    return l->cfiles && l->cfiles->version != CB_CFILES;
}

/* A library with C files stays for good, and so does every one after it:
 * threads and tables anywhere may be in its code, its constants or its memory. */
static int cfiles_stay;

static void cfiles_construct(const CbCFiles *c) { for (uint64_t i = 0; i < c->nctors; i++) c->ctors[i](); }

/* The versions that are loaded, oldest first. */
typedef struct { const CbCFiles *c; uintptr_t base; } Kept;
static Kept *kept;
static int nkept;
static pthread_mutex_t kept_lock = PTHREAD_MUTEX_INITIALIZER;

static uintptr_t base_of(const CbCFiles *c) { Dl_info i; return dladdr(c, &i) ? (uintptr_t)i.dli_fbase : 0; }
static void cfiles_keep(const CbCFiles *c) {
    cfiles_stay = 1;
    Kept k = { c, base_of(c) };
    pthread_mutex_lock(&kept_lock);
    PUSH(kept, nkept, k);
    pthread_mutex_unlock(&kept_lock);
}

/* What was read from a library's file need not stay in memory: it comes back
 * from there if somebody does need it, an old thread its code or a table an
 * old text. Only what can never have been written to. all: or only the names
 * and addresses that the loader wanted. */
#ifdef __linux__
static void cfiles_drop(uintptr_t base, int all) {
    const ElfW(Ehdr) *h = (const ElfW(Ehdr) *)base;
    if (!h || memcmp(h->e_ident, ELFMAG, SELFMAG)) return;
    const ElfW(Phdr) *p = (const ElfW(Phdr) *)(base + h->e_phoff);
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE), lo = 0, hi = 0;
    for (int i = 0; i < h->e_phnum; i++) {
        if (p[i].p_type != PT_DYNAMIC) continue;
        uintptr_t at[4] = { 0 }, size[4] = { 0 };
        for (const ElfW(Dyn) *d = (const ElfW(Dyn) *)(base + p[i].p_vaddr); d->d_tag != DT_NULL; d++) switch (d->d_tag) {
        case DT_TEXTREL: return;            /* its code was written to */
        case DT_SYMTAB: at[0] = d->d_un.d_ptr; break;
        case DT_STRTAB: at[1] = d->d_un.d_ptr; break;
        case DT_STRSZ: size[1] = d->d_un.d_val; break;
        case DT_RELA: at[2] = d->d_un.d_ptr; break;
        case DT_RELASZ: size[2] = d->d_un.d_val; break;
        case DT_JMPREL: at[3] = d->d_un.d_ptr; break;
        case DT_PLTRELSZ: size[3] = d->d_un.d_val; break;
        }
        for (int k = 0; k < 4; k++) {
            if (!at[k]) continue;
            if (at[k] < base) at[k] += base;
            if (!lo || at[k] < lo) lo = at[k];
            if (at[k] + size[k] > hi) hi = at[k] + size[k];
        }
    }
    for (int i = 0; i < h->e_phnum; i++) {
        if (p[i].p_type != PT_LOAD || p[i].p_flags & PF_W) continue;
        uintptr_t a = base + p[i].p_vaddr, b = a + p[i].p_filesz;
        if (!all) { if (a < lo) a = lo; if (b > hi) b = hi; }
        a = (a + page - 1) & ~(page - 1);
        b &= ~(page - 1);
        if (a < b) madvise((void *)a, b - a, MADV_DONTNEED);
    }
}
#else
static void cfiles_drop(uintptr_t base, int all) { (void)base; (void)all; }
#endif

/* Beside the program, once the swap is over: every version but the newest. */
static void *cfiles_sweep(void *arg) {
    (void)arg;
    usleep(1000 * 1000);
    for (int i = 0;; i++) {
        pthread_mutex_lock(&kept_lock);
        uintptr_t base = i + 1 < nkept ? kept[i].base : 0;
        pthread_mutex_unlock(&kept_lock);
        if (!base) return NULL;
        cfiles_drop(base, 1);
    }
}

/* before init, on the thread that runs it */
static uintptr_t own_thread;
static void cfiles_first(void) {
    const CbCFiles *c = cur.cfiles;
#ifdef __linux__
    own_thread = cb_self();
#endif
    if (!c) return;
    *c->env = (CbExportEnv){ &ctx, tick_budget, own_thread };
    cfiles_keep(c);
    cfiles_drop(base_of(c), 0);
    cfiles_construct(c);
}

/* beside the program: the constants that will be written over can be written to */
static void cfiles_prepare(const Lib *l) {
    const CbCFiles *c = l->cfiles;
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    for (uint64_t i = 0; c && i < c->nimages; i++) {
        const CbImage *m = &c->images[i];
        uintptr_t a = ((uintptr_t)m->to + m->start) & ~(page - 1), b = ((uintptr_t)m->to + m->end + page - 1) & ~(page - 1);
        mprotect((void *)a, b - a, PROT_READ | PROT_WRITE);
    }
    if (!c) return;
    *c->env = (CbExportEnv){ &ctx, tick_budget, own_thread };
    cfiles_drop(base_of(c), 0);
    uint32_t sum = 0;           /* read now, so that the swap need not wait for the disk */
    for (uint64_t i = 0; i < c->nslots; i += 64) sum += c->slots[i].slot;
    __asm__ volatile("" : : "r"(sum));
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &at, cfiles_sweep, NULL);
    pthread_attr_destroy(&at);
}

/* between two ticks */
static int cfiles_fits(const Lib *l) {
    const CbCFiles *c = l->cfiles;
    if (!c) return 1;
    for (uint64_t i = 0; i < c->nlibs; i++) {
        int have = 0;
        for (int k = 0; k < nkept; k++) have |= !strcmp(kept[k].c->code, c->libs[i]);
        if (!have) return 0;
    }
    return !strcmp(c->from, cur.m->code_hash);
}
/* What x.c had in a static is in a global of x.cbang from now on, or the other way (clayout.c). out: before the
 * running program's globals go; and in: once the new ones are there. Nobody else is at either: C's are of the
 * program's own thread if C! has them. */
static void cfiles_carry(const Lib *l, const CbModule *m, void *state, int out) {
    const CbCFiles *c = l->cfiles;
    for (uint64_t i = 0; c && i < c->ncarry; i++) {
        const CbCarry *x = &c->carry[i];
        if (!x->out != !out || x->field >= m->types[m->state_type].nfields) continue;
        void *g = (char *)state + m->types[m->state_type].fields[x->field].offset;
        if (out) memcpy(x->c, g, x->size);
        else memcpy(g, x->c, x->size);
    }
}
static void cfiles_swap(const Lib *l) {
    const CbCFiles *c = l->cfiles;
    if (!c) return;
    for (uint64_t i = 0; i < c->nimages; i++) {
        const CbImage *m = &c->images[i];
        /* a word at a time: another thread may be reading it */
        uint64_t k = m->start;
        for (; k + 8 <= m->end && !(((uintptr_t)m->to + k) & 7); k += 8) {
            uint64_t word;
            /* The image need not be as aligned as the place it goes. */
            memcpy(&word, (const char *)m->from + k, sizeof word);
            __atomic_store_n((uint64_t *)((char *)m->to + k), word, __ATOMIC_RELAXED);
        }
        for (; k < m->end; k++) ((char *)m->to)[k] = ((const char *)m->from)[k];
    }
    void **own = NULL;
    uint32_t lib = UINT32_MAX;
    for (uint64_t i = 0; i < c->nslots; i++) {
        const CbSlot *s = &c->slots[i];
        if (s->lib != lib) {
            lib = s->lib;
            for (int k = 0; k < nkept; k++) if (!strcmp(kept[k].c->code, c->libs[lib])) own = kept[k].c->own;
        }
        __atomic_store_n(&own[s->slot], (void *)((uintptr_t)&s->fn + (uintptr_t)(intptr_t)s->fn), __ATOMIC_RELEASE);
    }
    cfiles_keep(c);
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
#endif
