/* cccache.c: what the C compiler made, kept for every program and checkout on
 * this computer: ~/.cache/cbang/cc, or CBANG_CACHE (`off` for none).
 *
 * An entry's name is the SHA-256 of all that decides what the compiler makes:
 * the whole C text, the flags, and the compiler itself (cb_cc_identity). So
 * an entry is right for as long as it exists, and any may be deleted at any
 * time. An entry is one file, written beside its place and moved in, with its
 * own name and a checksum in front: one that is damaged counts as none. */
#include "cbang.h"
#include "cccache.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
extern const unsigned char cb_rt_h[];
extern const unsigned int cb_rt_h_len;

/* ---------- SHA-256 ---------- */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };

static uint32_t ror(uint32_t x, int n) { return x >> n | x << (32 - n); }

static void sha_block(uint32_t h[8], const unsigned char *p) {
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; i++, p += 4) w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, h, sizeof s);
    for (int i = 0; i < 64; i++) {
        uint32_t a = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K256[i] + w[i];
        uint32_t b = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof *s);
        s[4] += a;
        s[0] = a + b;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}

/* Rebuilding a light program reads tens of MB of generated C just to
 * find what is already built. Use the system's streaming SHA-256 where
 * available. Only fixed-size contexts can be copied along with CbSha. */
#ifdef CB_SHA_OPENSSL
#include <dlfcn.h>
#include <pthread.h>
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int (*system_begin)(SHA256_CTX *);
static int (*system_add)(SHA256_CTX *, const void *, size_t);
static int (*system_end)(unsigned char *, SHA256_CTX *);

static void load_sha(void) {
    void *so = dlopen("libcrypto.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!so) return;
    system_begin = dlsym(so, "SHA256_Init");
    system_add = dlsym(so, "SHA256_Update");
    system_end = dlsym(so, "SHA256_Final");
    if (!system_begin || !system_add || !system_end) {
        system_begin = NULL;
        dlclose(so);
    }
}
#endif

void cb_sha_begin(CbSha *s) {
#ifdef CB_SHA_COMMONCRYPTO
    CC_SHA256_Init(&s->ctx);
    return;
#elif defined(CB_SHA_OPENSSL)
    pthread_once(&once, load_sha);
    if (system_begin) { system_begin(&s->ctx); return; }
#endif
    static const uint32_t first[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memset(s, 0, sizeof *s);
    memcpy(s->h, first, sizeof first);
}

static void sha_bytes(CbSha *s, const void *data, size_t n) {
    const unsigned char *p = data;
#ifdef CB_SHA_COMMONCRYPTO
    while (n) {
        CC_LONG chunk = n > UINT32_MAX ? UINT32_MAX : (CC_LONG)n;
        CC_SHA256_Update(&s->ctx, p, chunk);
        p += chunk;
        n -= chunk;
    }
    return;
#elif defined(CB_SHA_OPENSSL)
    if (system_begin) { if (n) system_add(&s->ctx, p, n); return; }
#endif
    s->len += n;
    while (n) {
        if (!s->n && n >= 64) { sha_block(s->h, p); p += 64; n -= 64; continue; }
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->part + s->n, p, k);
        s->n += k;
        p += k;
        n -= k;
        if (s->n == 64) { sha_block(s->h, s->part); s->n = 0; }
    }
}

/* the length goes first, so that no two lists of parts are the same bytes */
void cb_sha_add(CbSha *s, const void *data, size_t n) {
    uint64_t len = n;
    sha_bytes(s, &len, sizeof len);
    sha_bytes(s, data, n);
}

void cb_sha_end(CbSha *s, char hex[65]) {
#if defined(CB_SHA_COMMONCRYPTO) || defined(CB_SHA_OPENSSL)
#ifdef CB_SHA_OPENSSL
    if (system_begin)
#endif
    {
        unsigned char bytes[32];
#ifdef CB_SHA_COMMONCRYPTO
        CC_SHA256_Final(bytes, &s->ctx);
#else
        system_end(bytes, &s->ctx);
#endif
        static const char digits[] = "0123456789abcdef";
        for (int i = 0; i < 32; i++) {
            hex[2*i] = digits[bytes[i] >> 4];
            hex[2*i+1] = digits[bytes[i] & 15];
        }
        hex[64] = 0;
        return;
    }
#endif
    uint64_t bits = s->len * 8;
    unsigned char end[72] = { 0x80 };
    size_t pad = (s->n < 56 ? 56 : 120) - s->n;
    for (int i = 0; i < 8; i++) end[pad + (size_t)i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_bytes(s, end, pad + 8);
    for (int i = 0; i < 8; i++) snprintf(hex + 8 * i, 9, "%08x", s->h[i]);
}

#ifndef _WIN32      /* the shared object cache needs POSIX file locks */
/* ---------- which compiler ---------- */
static void add_file(CbSha *s, const char *path) {
    struct stat st;
    char *real = path[0] == '/' ? realpath(path, NULL) : NULL;
    if (!real || stat(real, &st)) return;
    char *id = xfmt("%s %lld %lld", real, (long long)st.st_size, (long long)st.st_mtime);
    cb_sha_add(s, id, strlen(id));
    free(real);
}

/* What `cc flags` is, from what it says itself, so that a program that only
 * runs the compiler elsewhere (CBANG_CC="that-program cc") shares what it
 * made: its version, target and every flag as it understands them, the text
 * of the headers that rt.h includes with all their macros, and the files that
 * are its compiler proper and its assembler. NULL: it does not say. */
static int is_open(void);
static char *dir;           /* NULL: no cache */

/* What it said is kept as well, with the time and size of each file it told of, for as long as those are the same:
 * the answer takes three processes, and is wanted by every build. */
static void add_stat(CbSha *s, const char *path) {
    struct stat st;
    char *id = stat(path, &st) ? xfmt("%s -", path) :
#ifdef __APPLE__
        xfmt("%s %lld %lld.%ld", path, (long long)st.st_size, (long long)st.st_mtimespec.tv_sec, (long)st.st_mtimespec.tv_nsec);
#else
        xfmt("%s %lld %lld.%ld", path, (long long)st.st_size, (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec);
#endif
    cb_sha_add(s, id, strlen(id));
    free(id);
}
/* the files that a command's words name, and what else decides how it understands them */
static char *said_path(const char *cc, const char *flags) {
    static const char *of[] = { "PATH", "CPATH", "C_INCLUDE_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX", "SDKROOT", "MACOSX_DEPLOYMENT_TARGET", "DEVELOPER_DIR", NULL };
    CbSha s;
    char key[65], here[4096], *words = xstrdup(cc), *save;
    cb_sha_begin(&s);
    cb_sha_add(&s, cc, strlen(cc));
    cb_sha_add(&s, flags, strlen(flags));
    cb_sha_add(&s, cb_rt_h, cb_rt_h_len);
    if (cc[0] != '/' && getcwd(here, sizeof here)) cb_sha_add(&s, here, strchr(cc, '/') ? strlen(here) : 0);
    for (int i = 0; of[i]; i++) { const char *v = getenv(of[i]); cb_sha_add(&s, v ? v : "", v ? strlen(v) + 1 : 0); }
    /* stat cannot expand the shell's quoted $HOME. Track the wrapper
     * itself so changing what it invokes asks the compiler again. */
    if (!strcmp(cc, CB_USER_CC) && getenv("HOME")) add_stat(&s, xfmt("%s" CB_USER_CC_PATH, getenv("HOME")));
    for (char *w = strtok_r(words, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
        if (*w == '-') continue;
        if (strchr(w, '/')) { add_stat(&s, w); continue; }
        char *path = xstrdup(getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin"), *next;
        for (char *d = strtok_r(path, ":", &next); d; d = strtok_r(NULL, ":", &next)) { char *p = xfmt("%s/%s", d, w); if (!access(p, X_OK)) { add_stat(&s, p); break; } }
        free(path);
    }
    cb_sha_end(&s, key);
    free(words);
    return xfmt("%s/cc-%.32s", dir, key);
}
/* ID, what add_stat made of the files, and the files */
static char *stats_of(const char *files) {
    CbSha s;
    char *out = xalloc(65);
    cb_sha_begin(&s);
    for (const char *p = files; *p;) {
        size_t n = strcspn(p, "\n");
        char *path = xstrndup(p, n);
        add_stat(&s, path);
        free(path);
        p += n + (p[n] != 0);
    }
    cb_sha_end(&s, out);
    return out;
}
static char *said(const char *path) {
    char *text = read_file(path, NULL), *id = NULL;
    if (text && strlen(text) > 130 && text[64] == '\n' && text[129] == '\n' && !strncmp(text + 65, stats_of(text + 130), 64)) id = xstrndup(text, 64);
    free(text);
    return id;
}

const char *cb_cc_identity(const char *cc, const char *flags, const char *rt_path) {
    static NameMap known;
    if (!is_open()) return NULL;
    char *rt = realpath(rt_path, NULL);
    if (!rt) return NULL;
    char *ask = xfmt("%s%s -v -dD -E -x c - < '%s' 2>&1 && { %s -print-prog-name=cc1; command -v \"$(%s -print-prog-name=as)\" || echo none; }", cc, flags, rt, cc, cc);
    char *rt_real = rt;
    char *key = xfmt("%s\n%s", cc, flags), *id = nmap_get(&known, key);
    if (id) return id;
    char *kept = said_path(cc, flags);
    if ((id = said(kept))) { nmap_put(&known, key, id); return id; }
    Buf told = { 0 };
    NameMap seen = { 0 };
    buf_puts(&told, "");
    /* from / where it can be, as clang says where it is run */
    int here = cc[0] != '/' && strcspn(cc, "/") < strcspn(cc, " ");
    FILE *f = popen(here ? ask : xfmt("cd / && %s", ask), "r");
    if (!f) return NULL;
    CbSha s;
    cb_sha_begin(&s);
    char *line = NULL, *last[2] = { NULL, NULL };
    size_t cap = 0, lines = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        lines++;
        if (line[n - 1] == '\n') line[--n] = 0;
        free(last[0]);
        last[0] = last[1];
        last[1] = xstrdup(line);
        if (!strncmp(line, "COLLECT_GCC=", 12)) continue;       /* the name it was called by */
        cb_sha_add(&s, line, (size_t)n);
        char *f1 = line[0] == '#' && line[1] == ' ' ? strstr(line, " \"/") : NULL, *f2 = f1 ? strchr(f1 + 2, '"') : NULL;
        if (f2 && f2[-1] != '/') {
            char *name = xstrndup(f1 + 2, (size_t)(f2 - f1 - 2));
            if (strcmp(name, rt_real) && !nmap_get(&seen, name)) { nmap_put(&seen, name, name); buf_printf(&told, "%s\n", name); }
        }
        char *q = strstr(line, "\" -cc1 ");                     /* clang: ` "/usr/bin/clang-22" -cc1 ...` */
        if (q && !strncmp(line, " \"/", 3)) { *q = 0; add_file(&s, line + 2); buf_printf(&told, "%s\n", line + 2); }
    }
    free(line);
    if (pclose(f) || lines < 100) return NULL;
    add_file(&s, last[0]);
    add_file(&s, last[1]);
    id = xalloc(65);
    cb_sha_end(&s, id);
    nmap_put(&known, key, id);
    for (int i = 0; i < 2; i++) if (last[i][0] == '/') buf_printf(&told, "%s\n", last[i]);
    char *text = xfmt("%s\n%s\n%s", id, stats_of(told.p), told.p);
    write_file(kept, text, strlen(text));
    return id;
}

/* ---------- the entries ---------- */
#define MAGIC "cbang-cc-1\n"
typedef struct { char magic[12], key[64], pad[4]; uint64_t on, sun, sum; } Head;
static int lock_fd = -1;

static int make_dirs(char *path) {
    for (char *p = path + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(path, 0700); *p = '/'; }
    mkdir(path, 0700);
    return access(path, W_OK);
}

static int is_open(void) {
    static int tried;
    if (tried) return dir != NULL;
    tried = 1;
    const char *own = getenv("CBANG_CACHE"), *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    if (own && (!strcmp(own, "off") || !strcmp(own, "0"))) return 0;
    char *d = own && *own ? xstrdup(own) : xdg && *xdg == '/' ? xfmt("%s/cbang/cc", xdg) : home && *home == '/' ? xfmt("%s/.cache/cbang/cc", home) : NULL;
    if (!d || make_dirs(d)) return 0;
    lock_fd = open(xfmt("%s/locks", d), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    dir = d;
    return 1;
}

static char *entry_path(const char *key) { return xfmt("%s/%.2s/%s", dir, key, key + 2); }

/* a word of the command `cc`, or a compiler that a script may call: where it is, its size and time */
static void add_word(Buf *b, const char *w) {
    struct stat st;
    char *path = xstrdup(strchr(w, '/') ? "" : getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin"), *save;
    char *real = strchr(w, '/') ? realpath(w, NULL) : NULL, *p = real;
    for (char *d = strtok_r(path, ":", &save); d && !p; d = strtok_r(NULL, ":", &save)) if (access(p = xfmt("%s/%s", d, w), X_OK)) p = NULL;
    if (p && !stat(p, &st)) buf_printf(b, "%s %lld %lld\n", p, (long long)st.st_size, (long long)st.st_mtime);
    free(path);
    free(real);
}

/* clang (22) puts a table in place of a loop that computes a CRC, and what counted its rounds is wrong behind
 * the loop: 1 and not 8. This is the option to leave such loops alone for a clang that has it, and "" for others:
 * asked of the compiler itself, as Apple's has other numbers. The answer is kept while the compiler is the same file. */
const char *cb_cc_no_crc(const char *cc) {
    static const char option[] = " -mllvm -disable-loop-idiom-hashrecognize";
    static NameMap known;
    const char *has = nmap_get(&known, cc), *home = getenv("HOME");
    if (has) return has;
    char *name = xstrdup(cc), *words = xstrdup(cc), *save, *path = NULL, *was = NULL, *line = NULL, key[65];
    Buf who = { 0 }, now = { 0 };
    buf_puts(&who, cc);
    buf_puts(&who, "\n");
    for (char *w = strtok_r(words, " \"'", &save); w; w = strtok_r(NULL, " \"'", &save)) if (*w != '-') add_word(&who, w);
    if (home) add_word(&who, xfmt("%s" CB_USER_CC_PATH, home));
    for (int i = 0; i < 3; i++) add_word(&who, i == 0 ? "cc" : i == 1 ? "gcc" : "clang");
    if (is_open()) {
        CbSha s;
        cb_sha_begin(&s);
        cb_sha_add(&s, option, sizeof option);
        cb_sha_add(&s, who.p, who.n);
        cb_sha_end(&s, key);
        path = xfmt("%s/no-crc-%.32s", dir, key);
        was = read_file(path, NULL);
    }
    /* `yes` or `no`, and the clang that said it: a script may have called one that is nowhere above */
    char *eol = was ? strchr(was, '\n') : NULL, *at = eol ? strrchr(eol, '/') : NULL;
    if (at) { char *file = xstrndup(eol + 1, strcspn(eol + 1, " ")); add_word(&now, file); }
    if (eol && !strcmp(now.p ? now.p : "", eol + 1)) has = was[0] == 'y' ? option : "";
    if (!has) {
        FILE *f = popen(xfmt("%s%s -v -E -x c /dev/null -o /dev/null 2>&1", cc, option), "r");
        size_t cap = 0;
        now.n = 0;
        while (f && getline(&line, &cap, f) > 0) {
            char *q = strstr(line, "\" -cc1 ");
            if (q && !strncmp(line, " \"/", 3) && !now.n) { *q = 0; add_word(&now, line + 2); }
        }
        has = f && !pclose(f) ? option : "";
        char *text = xfmt("%s\n%s", *has ? "yes" : "no", now.n ? now.p : "");
        if (path) write_file(path, text, strlen(text));
        free(line);
    }
    free(words);
    free(was);
    nmap_put(&known, name, (void *)(uintptr_t)has);
    return has;
}

/* A hint for deciding whether to precompile rt.h. Never used to decide
 * whether to take an object: cb_cache_get still checks every entry. */
int cb_cache_missing(const char *key) {
    if (!key[0] || !is_open()) return 1;
    char *path = entry_path(key);
    int missing = access(path, F_OK);
    free(path);
    return missing != 0;
}

static int whole_read(int fd, void *to, size_t n) {
    for (size_t got = 0; got < n;) {
        ssize_t r = read(fd, (char *)to + got, n - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

char *cb_cache_get(const char *key, const char *o_path) {
    if (!is_open()) return NULL;
    char *path = entry_path(key), *data = NULL, *su = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    Head h;
    if (fd >= 0 && !fstat(fd, &st) && !whole_read(fd, &h, sizeof h) && !memcmp(h.magic, MAGIC, sizeof MAGIC) && !memcmp(h.key, key, 64) &&
        h.on < (uint64_t)st.st_size && h.sun < (uint64_t)st.st_size && sizeof h + h.on + h.sun == (uint64_t)st.st_size) {
        data = malloc((size_t)(h.on + h.sun) + 1);
        if (data && !whole_read(fd, data, (size_t)(h.on + h.sun)) && fnv1a(data, (size_t)(h.on + h.sun), FNV_SEED) == h.sum &&
            !write_file(o_path, data, (size_t)h.on)) su = xstrndup(data + h.on, (size_t)h.sun);
        if (su && time(NULL) - st.st_mtime > 3600) utimensat(AT_FDCWD, path, NULL, 0);     /* what was used last stays longest */
    }
    if (fd >= 0) close(fd);
    free(data);
    free(path);
    return su;
}

typedef struct { char *path; off_t size; time_t at; } Entry;
static int cmp_entry(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return x->at < y->at ? -1 : x->at > y->at;
}

/* Now and then: down to three quarters of CBANG_CACHE_MB (2048) if it is over it, the longest unused first. */
static void prune(void) {
    char *stamp = xfmt("%s/pruned", dir);
    struct stat st;
    time_t now = time(NULL);
    const char *own = getenv("CBANG_CACHE_MB");
    if (!stat(stamp, &st) && now >= st.st_mtime && now - st.st_mtime < (own ? 5 : 600)) return;
    write_file(stamp, "", 0);
    off_t limit = (off_t)(own && atol(own) > 0 ? atol(own) : 2048) << 20, total = 0;
    Entry *list = NULL;
    int n = 0;
    for (int k = 0; k < 256; k++) {
        char *sub = xfmt("%s/%02x", dir, k);
        DIR *d = opendir(sub);
        struct dirent *de;
        while (d && (de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            Entry e = { .path = xfmt("%s/%s", sub, de->d_name) };
            if (stat(e.path, &st)) continue;
            if (strstr(de->d_name, ".tmp")) {       /* left by a process that was stopped */
                if (now - st.st_mtime > 3600) unlink(e.path);
                continue;
            }
            e.size = st.st_size;
            e.at = st.st_mtime;
            total += e.size;
            PUSH(list, n, e);
        }
        if (d) closedir(d);
    }
    if (total > limit) {
        qsort(list, (size_t)n, sizeof *list, cmp_entry);
        for (int i = 0; i < n && total > limit / 4 * 3; i++)
            if (!unlink(list[i].path)) total -= list[i].size;
    }
    for (int i = 0; i < n; i++) free(list[i].path);
    free(list);
}

void cb_cache_put(const char *key, const char *o_path, const char *su_path) {
    if (!is_open()) return;
    size_t on = 0, sun = 0;
    char *o = read_file(o_path, &on), *su = su_path ? read_file(su_path, &sun) : NULL;
    if (o && on && (su || !su_path)) {
        Head h = { .on = on, .sun = sun };
        memcpy(h.magic, MAGIC, sizeof MAGIC);
        memcpy(h.key, key, 64);
        Buf b = { 0 };
        buf_putn(&b, (char *)&h, sizeof h);
        buf_putn(&b, o, on);
        if (sun) buf_putn(&b, su, sun);
        h.sum = fnv1a(b.p + sizeof h, on + sun, FNV_SEED);
        memcpy(b.p, &h, sizeof h);
        mkdir(xfmt("%s/%.2s", dir, key), 0700);
        char *path = entry_path(key);
        write_file(path, b.p, b.n);         /* a full disk: then it is not kept */
        free(path);
        free(b.p);
        prune();
    }
    free(o);
    free(su);
}

/* The first 2^60 bytes of locks are for keys. The next 64 are the
 * compilers shared by all builds. fcntl locks belong to the process, so
 * remember which it holds already. No slots are held for cache hits or
 * while waiting on another build. Exiting frees all slots automatically. */
static unsigned char held[64];
static int slot_lock(int i, short type) {
    struct flock l = { .l_type = type, .l_whence = SEEK_SET, .l_start = (1LL << 60) + i, .l_len = 1 };
    return fcntl(lock_fd, F_SETLK, &l);
}
int cb_cache_slot(void) {
    if (!is_open() || lock_fd < 0) return 0;
    const char *env = getenv("CBANG_TOTAL_JOBS");
    long n = env && atol(env) > 0 ? atol(env) : sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) return 0;
    for (int i = 0; i < n && i < 64; i++) {
        if (held[i]) continue;
        if (!slot_lock(i, F_WRLCK)) { held[i] = 1; return i + 1; }
        if (errno != EAGAIN && errno != EACCES) return 0;
    }
    return -1;
}
void cb_cache_release(int slot) {
    if (slot <= 0) return;
    slot_lock(slot - 1, F_UNLCK);
    held[slot - 1] = 0;
}

/* One process at a time makes an entry; others that need it do something else
 * or wait. The lock is a byte of one file, at the place the key says, and is
 * gone with the process that holds it. Two keys at one place only wait for
 * each other. */
static struct flock lock_at(const char *key, short type) {
    uint64_t at = strtoull(xfmt("%.15s", key), NULL, 16);
    return (struct flock){ .l_type = type, .l_whence = SEEK_SET, .l_start = (off_t)at, .l_len = 1 };
}
int cb_cache_lock(const char *key) {
    if (!is_open() || lock_fd < 0) return 0;
    struct flock l = lock_at(key, F_WRLCK);
    return fcntl(lock_fd, F_SETLK, &l) && (errno == EAGAIN || errno == EACCES) ? -1 : 0;
}
void cb_cache_unlock(const char *key) {
    if (!is_open() || lock_fd < 0) return;
    struct flock l = lock_at(key, F_UNLCK);
    fcntl(lock_fd, F_SETLK, &l);
}
#endif
