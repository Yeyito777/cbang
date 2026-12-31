#include "cbang.h"
#ifdef _WIN32
#include "winfs.h"
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <sys/random.h>          /* getentropy */
#include <sys/stat.h>
#endif
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

/* cbang keeps what it makes until it ends. Built with ASan it says so to the leak check, which is then for the
 * programs that run with --main, whose own leaks are looked for. */
int cb_leaks_wanted;
int __lsan_is_turned_off(void);
__attribute__((visibility("default"), used)) int __lsan_is_turned_off(void) { return !cb_leaks_wanted; }

void *xalloc(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p) { fprintf(stderr, "cbang: out of memory\n"); exit(2); }
    return p;
}

char *xstrndup(const char *s, size_t n) {
    char *p = xalloc(n + 1);
    memcpy(p, s, n);
    return p;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

char *xfmt(const char *fmt, ...) {
    /* The emitter makes many short names. Only format twice if the
     * first result did not fit. */
    char tmp[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if ((size_t)n < sizeof tmp) return xstrndup(tmp, (size_t)n);
    char *p = xalloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(p, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return p;
}

static void buf_reserve(Buf *b, size_t extra) {
    if (b->n + extra + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + extra + 1) cap *= 2;
        b->p = realloc(b->p, cap);
        b->cap = cap;
    }
}

void buf_putn(Buf *b, const char *s, size_t n) {
    buf_reserve(b, n);
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

void buf_puts(Buf *b, const char *s) { buf_putn(b, s, strlen(s)); }

void buf_printf(Buf *b, const char *fmt, ...) {
    if (!strchr(fmt, '%')) { buf_puts(b, fmt); return; }
    buf_reserve(b, 0);
    size_t room = b->cap - b->n;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->p + b->n, room, fmt, ap);
    va_end(ap);
    if ((size_t)n >= room) {
        buf_reserve(b, (size_t)n);
        va_start(ap, fmt);
        vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap);
        va_end(ap);
    }
    b->n += (size_t)n;
}

char *read_file(const char *path, size_t *len) {
#ifdef _WIN32
    FILE *f = cb_fopen(path, "rb");
    if (!f) return NULL;
    int64_t n;
    if (_fseeki64(f, 0, SEEK_END) || (n = _ftelli64(f)) < 0 || _fseeki64(f, 0, SEEK_SET)) { fclose(f); return NULL; }
#else
    /* A pipe in the source tree has no length. Do not wait for a
     * writer or mistake a failed seek for an empty file. */
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    long n;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
#endif
    char *p = xalloc((size_t)n + 1);
    if (n > 0 && fread(p, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(p); return NULL; }
    fclose(f);
    if (len) *len = (size_t)n;
    return p;
}

/* The pid is not enough: in two containers on one directory it is the same. */
char *process_name(void) {
    static uint32_t some;
    uint32_t mine = __atomic_load_n(&some, __ATOMIC_RELAXED), none = 0;
    if (!mine) {
#ifdef _WIN32
        if (BCryptGenRandom(NULL, (PUCHAR)&mine, sizeof mine, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) mine = (uint32_t)time(NULL);
#else
        if (getentropy(&mine, sizeof mine)) mine = (uint32_t)time(NULL);
#endif
        mine |= 1;
        if (!__atomic_compare_exchange_n(&some, &none, mine, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) mine = none;
    }
    return xfmt("%d-%08x", (int)getpid(), mine);
}

#ifndef _WIN32     /* winfs.c on Windows */
/* whole or not at all: the file is written beside its place and moved in, so a
 * process stopped half-way (a window closed during the compile) leaves no part of one */
int write_file(const char *path, const char *data, size_t len) {
    static unsigned serial;
    char tmp[4200], *me = process_name();
    snprintf(tmp, sizeof tmp, "%s.tmp%s.%u", path, me, __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED));
    free(me);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    int bad = fclose(f) != 0 || w != len;
    if (bad || rename(tmp, path)) { unlink(tmp); return -1; }
    return 0;
}

int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

#endif

uint64_t fnv1a(const void *data, size_t n, uint64_t h) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static uint32_t nmap_hash(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
    return h;
}

void *nmap_get(const NameMap *m, const char *key) {
    if (!m->cap) return NULL;
    for (uint32_t i = nmap_hash(key) & (uint32_t)(m->cap - 1);; i = (i + 1) & (uint32_t)(m->cap - 1)) {
        if (!m->keys[i]) return NULL;
        if (!strcmp(m->keys[i], key)) return m->vals[i];
    }
}

void nmap_put(NameMap *m, const char *key, void *val) {
    if ((m->n + 1) * 2 > m->cap) {
        NameMap big = { 0 };
        big.cap = m->cap ? m->cap * 2 : 64;
        big.keys = xalloc(sizeof *big.keys * (size_t)big.cap);
        big.vals = xalloc(sizeof *big.vals * (size_t)big.cap);
        for (int i = 0; i < m->cap; i++)
            if (m->keys[i]) nmap_put(&big, m->keys[i], m->vals[i]);
        free(m->keys);
        free(m->vals);
        *m = big;
    }
    uint32_t i = nmap_hash(key) & (uint32_t)(m->cap - 1);
    for (; m->keys[i]; i = (i + 1) & (uint32_t)(m->cap - 1))
        if (!strcmp(m->keys[i], key)) return;
    m->keys[i] = key;
    m->vals[i] = val;
    m->n++;
}

void nmap_clear(NameMap *m) {
    free(m->keys);
    free(m->vals);
    memset(m, 0, sizeof *m);
}

/* the identity of a file's content: used for assets, and to recognise a shader's text */
void cb_content_hash(const void *data, size_t n, char out[33]) {
    hash_hex(fnv1a(data, n, FNV_SEED), out);
    hash_hex(fnv1a(data, n, 0x9E3779B97F4A7C15ULL ^ (uint64_t)n), out + 16);
}

void hash_hex(uint64_t h, char out[17]) {
    snprintf(out, 17, "%016llx", (unsigned long long)h);
}

int cb_nerrors;
/* the path of the cbang that is running, to start another of */
const char *self_path(void) {
#ifdef _WIN32
    static char *path;
    if (!path) {
        wchar_t *w = xalloc(32768 * sizeof *w);
        DWORD n = GetModuleFileNameW(NULL, w, 32768);
        if (n && n < 32768) path = cb_utf8(w);
        free(w);
        if (!path) { fprintf(stderr, "cbang: cannot determine executable path\n"); exit(2); }
        for (char *s = path; *s; s++) if (*s == '\\') *s = '/';
    }
#else
    static char path[4096];
    if (path[0]) return path;
#ifdef __APPLE__
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size)) path[0] = 0;
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    path[n > 0 ? n : 0] = 0;
#endif
    if (!path[0]) snprintf(path, sizeof path, "cbang");
#endif
    return path;
}

Buf cb_diag;

void diag_reset(void) {
    cb_nerrors = 0;
    cb_diag.n = 0;
    if (cb_diag.p) cb_diag.p[0] = 0;
}

enum { MAX_ERRORS = 40 };

/* Point from the template's error back to the declaration that caused it,
 * once per failed specialization, without counting a second error. */
void diag_instance(const Instance *in, int before) {
    if (!in || cb_nerrors == before || cb_nerrors >= MAX_ERRORS) return;
    buf_printf(&cb_diag, "%s:%d:%d: note: instantiated '%s' as '%s' here\n",
               in->loc.file, in->loc.line, in->loc.col, in->generic, in->name);
}

void diag(Loc loc, const char *fmt, ...) {
    cb_nerrors++;
    if (cb_nerrors > MAX_ERRORS) return;
    if (cb_nerrors == MAX_ERRORS) { buf_puts(&cb_diag, "too many errors, stopping here\n"); return; }
    va_list ap;
    va_start(ap, fmt);
    char msg[1024];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (loc.file) buf_printf(&cb_diag, "%s:%d:%d: error: %s\n", loc.file, loc.line, loc.col, msg);
    else buf_printf(&cb_diag, "error: %s\n", msg);
}
