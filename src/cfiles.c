/* cfiles.c: the C files of a program. Each .c under changeable/ is
 * preprocessed, read by cfront.c and written out by cfemit.c as code and
 * memory. What all of them say about types and variables is put together and,
 * for a change to a running program, held against what that program has
 * (clayout.c); then what is new is compiled, on all cores, and everything is
 * linked with a table of stubs: the addresses functions are known by.
 *
 * In binary/c/, all named by the hash of what they were made from:
 *   U.dep   what file U was made of when it was last read
 *   H.sum   what a file says about types, variables and functions
 *   H.o     compiled code or memory
 * and beside each library, binary/CODE.cstate: what a program that runs it has
 * in memory. */
#ifdef _WIN32
#include "cfiles.h"

/* The driver refuses C files and includes before calling the preprocessor.
 * Keep the rest of the C name checker available to the C! compiler. */
int cfb_names(CfBuild *b, const char *bin, int n, const char *const *paths, char **texts, int jobs) {
    (void)b; (void)bin; (void)n; (void)paths; (void)texts; (void)jobs;
    diag((Loc){ 0 }, "C headers are not supported on Windows");
    return -1;
}
#else
#include "cfront.h"
#include "clayout.h"
#include "cfiles.h"
#include "cccache.h"
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "rt.h"
extern const unsigned char cb_rt_h[];
extern const unsigned int cb_rt_h_len;

/* raised with every change of what cfront.c, cfemit.c or clayout.c write */
#define CF_VERSION "cf15.1"
#define STATE "# " CF_VERSION "\n"

typedef struct { const char *path; uint64_t hash; } Src;        /* path: within changeable/ */
typedef struct {
    const char *path;       /* within changeable/ */
    const char *flags;
    const char *dep;        /* its .dep */
    uint64_t pp;            /* the preprocessed text's hash; 0 not known yet */
    const char *sum_path;
    char *sum;
    const char *plan, *mem_plan;
    const char *code_o, *mem_o;
    int need_code, need_mem, have_pp;
    const char *gen;        /* its text, if the compiler wrote it: the functions of a C! file that knows C's names (cinc.c) */
    const char *unit;       /* what its names for the linker are made of: x.cbang is what x.c was */
    const char *extra;      /* it comes with the program for one run (cfb_main): the flags for it */
    const char *su;         /* gen: how much stack its functions use, as the C compiler says */
} Unit;
typedef struct { const char *what, *flags; int skip; } FlagLine;
struct CfBuild {
    LOurs *ours; int nours;                     /* structs of C! that the headers name */
    const char *dir;        /* changeable/ */
    Src *src; int nsrc;
    NameMap by_path;
    Unit *u; int nu;
    int nextra;             /* the last ones come with the program for one run */
    uint64_t names;         /* of the list of files */
    uint64_t hnames, cnames;    /* of those that are not C files: a new one can be what an #include means; and of those that are */
    const char *from;       /* the version that is running, or NULL */
    LProg *prog;
    const char **cbang; int ncbang;             /* the C! files, as clayout.h has them */
    LGlob *globs; int nglobs;                   /* and their globals */
    const char **clearing; int nclearing;       /* functions c.flags says return cleared memory */
    FlagLine *fl; int nfl, flags_read;
    const char *cache, *tmp;
    Buf files;              /* of a build for one run: `s STAMP PATH` for each file outside the program that is in it */
    const char *gen_flags;  /* the same arithmetic and loop options as for a C! file without headers */
};

static Loc nowhere;

/* ---------- the files ---------- */
static int has_end(const char *s, const char *end) { size_t n = strlen(s), m = strlen(end); return n > m && !strcmp(s + n - m, end); }
static int is_part(const char *name) {
    static const char *ends[] = { ".c", ".h", ".inc", ".def" };
    for (size_t i = 0; i < sizeof ends / sizeof *ends; i++) if (has_end(name, ends[i])) return 1;
    return !strcmp(name, "c.flags");
}

static void scan(CfBuild *b, const char *rel) {
    DIR *d = opendir(*rel ? xfmt("%s/%s", b->dir, rel) : b->dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char *path = *rel ? xfmt("%s/%s", rel, de->d_name) : xstrdup(de->d_name);
        struct stat st;
        if (stat(xfmt("%s/%s", b->dir, path), &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (strcmp(path, "assets")) scan(b, path); }
        else if (is_part(de->d_name)) { Src s = { path, 0 }; PUSH(b->src, b->nsrc, s); }
    }
    closedir(d);
}
static int cmp_src(const void *a, const void *b) { return strcmp(((const Src *)a)->path, ((const Src *)b)->path); }

/* ---------- c.flags ---------- */
/* What the C compiler is given: a line for all files, `path: flags` for one
 * file or those in one directory, `skip path` for files that are not the
 * program's, `cleared f g` for functions of the program that return memory
 * whose bytes are all zero. Only flags that say how to compile, none that name programs to run. */
static int flag_ok(const char *f) {
    if (f[0] != '-' || strpbrk(f, "'\\`$;&|<>()") || strstr(f, "plugin")) return 0;
    return strchr("DUIOfmW", f[1]) ? strncmp(f, "-Wl,", 4) && strncmp(f, "-Wa,", 4) && strncmp(f, "-Wp,", 4) && (f[1] == 'O' || f[1] == 'W' || f[2])
                                   : !strncmp(f, "-std=", 5) || !strcmp(f, "-pthread") || !strcmp(f, "-g") || !strcmp(f, "-g1");
}
static int under(const char *path, const char *dir) { size_t n = strlen(dir); while (n && dir[n - 1] == '/') n--; return !strncmp(path, dir, n) && (!path[n] || path[n] == '/'); }

static int read_flags(CfBuild *b) {
    if (b->flags_read) return b->flags_read < 0 ? -1 : 0;
    b->flags_read = 1;
    char *text = read_file(xfmt("%s/c.flags", b->dir), NULL);
    if (!text) return 0;
    int line = 0;
    for (char *s = text; s && *s;) {
        char *eol = strchr(s, '\n');
        if (eol) *eol = 0;
        line++;
        char *hash = strchr(s, '#');
        if (hash) *hash = 0;
        const char *what = "";
        char *colon = strstr(s, ": "), *save;
        if (!strncmp(s, "cleared ", 8)) {
            for (char *w = strtok_r(s + 8, " \t\r", &save); w; w = strtok_r(NULL, " \t\r", &save)) { const char *k = xstrdup(w); PUSH(b->clearing, b->nclearing, k); }
            s = eol ? eol + 1 : NULL;
            continue;
        }
        int skips = !strncmp(s, "skip ", 5);
        if (skips) what = s + 5;
        else if (colon && *s != '-') { *colon = 0; what = s; s = colon + 2; }
        Buf f = { 0 };
        buf_puts(&f, "");
        if (skips) { char *e = s + strlen(s); while (e > s && e[-1] == ' ') *--e = 0; }
        else for (char *w = strtok_r(s, " \t\r", &save); w; w = strtok_r(NULL, " \t\r", &save)) {
            if (!flag_ok(w)) { diag(nowhere, "changeable/c.flags line %d: %s is not a flag that can be given here (-D -U -I -O -f -m -W -g -std= -pthread)", line, w); b->flags_read = -1; return -1; }
            buf_printf(&f, " '%s'", w);
        }
        FlagLine l = { what, f.p, skips };
        if (skips || f.n) PUSH(b->fl, b->nfl, l);
        s = eol ? eol + 1 : NULL;
    }
    return 0;
}

/* for one file; NULL: it is not a part of the program */
static const char *flags_of(CfBuild *b, const char *path) {
    const char *f = "-std=gnu11 -O2 -I.";
    for (int i = 0; i < b->nfl; i++) {
        const FlagLine *l = &b->fl[i];
        if (*l->what && !under(path, l->what)) continue;
        if (l->skip) return NULL;
        f = xfmt("%s%s", f, l->flags);
    }
    return f;
}

static int use_flags(CfBuild *b) {
    if (read_flags(b)) return -1;
    int n = 0;
    for (int i = 0; i < b->nu; i++) {
        Unit *u = &b->u[i];
        u->flags = u->extra ? xfmt("%s %s", flags_of(b, "") ? flags_of(b, "") : "", u->extra) : flags_of(b, u->path);
        if (!u->flags && u->gen) u->flags = "-std=gnu11 -O2 -I.";
        if (u->flags) b->u[n++] = *u;
    }
    b->nu = n;
    return 0;
}

static int any_in(const char *dir, int depth) {
    DIR *d = opendir(dir);
    struct dirent *de;
    int found = 0;
    while (d && !found && (de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char *path = xfmt("%s/%s", dir, de->d_name);
        struct stat st;
        if (!stat(path, &st)) found = S_ISDIR(st.st_mode) ? (depth || strcmp(de->d_name, "assets")) && any_in(path, depth + 1) : has_end(de->d_name, ".c");
        free(path);
    }
    if (d) closedir(d);
    return found;
}
int cfb_any(const char *changeable) { return any_in(changeable, 0); }

CfBuild *cfb_open(const char *changeable, int also) {
    if (!also && !cfb_any(changeable)) return NULL;
    CfBuild *b = xalloc(sizeof *b);
    b->dir = xstrdup(changeable);
    scan(b, "");
    if (b->nsrc > 1) qsort(b->src, (size_t)b->nsrc, sizeof *b->src, cmp_src);
    /* Changing the search path can select a different header even when
     * every old dependency is still there, untouched. Both the program
     * and each unit (including what C! knows of C) need to see that. */
    static const char *const search[] = { "CPATH", "C_INCLUDE_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX", NULL };
    b->hnames = b->cnames = FNV_SEED;
    for (int i = 0; search[i]; i++) {
        const char *v = getenv(search[i]);
        if (v) b->hnames = fnv1a(v, strlen(v) + 1, b->hnames);
        b->hnames = fnv1a(&i, sizeof i, b->hnames);
    }
    b->names = b->hnames;
    for (int i = 0; i < b->nsrc; i++) {
        size_t n;
        char *text = read_file(xfmt("%s/%s", b->dir, b->src[i].path), &n);
        b->src[i].hash = text ? fnv1a(text, n, FNV_SEED) : 0;
        free(text);
        nmap_put(&b->by_path, b->src[i].path, &b->src[i]);
        b->names = fnv1a(b->src[i].path, strlen(b->src[i].path) + 1, b->names);
        uint64_t *of = has_end(b->src[i].path, ".c") ? &b->cnames : &b->hnames;
        *of = fnv1a(b->src[i].path, strlen(b->src[i].path) + 1, *of);
        if (has_end(b->src[i].path, ".c")) { Unit u = { .path = b->src[i].path, .unit = b->src[i].path }; PUSH(b->u, b->nu, u); }
    }
    return b;
}

int cfb_units(const CfBuild *b) { return b->nu; }

/* The functions of a C! file as C, one more file of the program. */
int cfb_add(CfBuild *b, const char *path, const char *text, Loc loc) {
    char *c = xstrdup(path);
    c[strlen(c) - strlen("bang")] = 0;          /* x.cbang: x.c */
    for (int i = 0; i < b->nu; i++)
        if (!strcmp(b->u[i].path, c)) { diag(loc, "%s and %s are the same part of the program, in C and in C!: one of them has to go", c, path); return -1; }
    Unit u = { .path = xstrdup(path), .unit = c, .gen = text };
    PUSH(b->u, b->nu, u);
    return 0;
}

void cfb_main(CfBuild *b, const char *path, const char *extra) {
    Unit u = { .path = xstrdup(path), .unit = xstrdup(path), .extra = xstrdup(extra) };
    PUSH(b->u, b->nu, u);
    b->nextra++;
}

/* A C! file that takes the place of a C one, statics and all (clayout.c, carry). */
static const char *unit_name(const char *path) {
    char *c = xstrdup(path);
    c[strlen(c) - strlen("bang")] = 0;
    return cf_link_part(c);
}
static void sig_of(Buf *b, const Type *t) {     /* cfemit.c, sig */
    switch (t->kind) {
    case TY_INT: buf_puts(b, "i4"); return;
    case TY_UINT: buf_puts(b, "u4"); return;
    case TY_BYTE: buf_puts(b, "u1"); return;
    case TY_SBYTE: buf_puts(b, "i1"); return;
    case TY_SHORT: buf_puts(b, "i2"); return;
    case TY_USHORT: buf_puts(b, "u2"); return;
    case TY_LONG: buf_puts(b, "i8"); return;
    case TY_ULONG: buf_puts(b, "u8"); return;
    case TY_FLOAT: buf_puts(b, "f4"); return;
    case TY_DOUBLE: buf_puts(b, "f8"); return;
    case TY_BOOL: buf_puts(b, "b"); return;
    case TY_VOID: buf_puts(b, "v"); return;
    case TY_PTR: buf_puts(b, "*"); sig_of(b, t->elem); return;
    case TY_CFUNC: buf_puts(b, "*("); buf_puts(b, "v)"); return;
    case TY_ARRAY: buf_printf(b, "[%d]", t->count); sig_of(b, t->elem); return;
    case TY_ENUM: buf_puts(b, "i4"); return;
    case TY_STRUCT:
        if (t->sd->c_name) { buf_printf(b, "{%s}", t->sd->c_name); return; }
        if (t->sd->c_key) { const char *sp = strchr(t->sd->c_key, ' '); buf_printf(b, "{%s}", sp ? sp + 1 : t->sd->c_key); return; }
    }
    buf_puts(b, "?");
}
void cfb_ours(CfBuild *b, const StructDecl *sd) {
    LOurs o = { sd->c_name, sd->size, sd->used, sd->align, sd->uncleared, NULL, 0, sd->loc };
    for (int i = 0; i < sd->nfields; i++) {
        Buf s = { 0 };
        sig_of(&s, sd->fields[i]->type);
        LField f = { .name = sd->fields[i]->name, .width = -1, .sig = strchr(s.p, '?') ? "?" : s.p, .bit = sd->fields[i]->at * 8 };
        PUSH(o.f, o.nf, f);
    }
    PUSH(b->ours, b->nours, o);
}
void cfb_cbang(CfBuild *b, const char *path) { const char *u = unit_name(path); PUSH(b->cbang, b->ncbang, u); }
void cfb_global(CfBuild *b, const char *path, const char *name, const Type *t, int field) {
    Buf s = { 0 };
    sig_of(&s, t);
    LGlob g = { unit_name(path), xstrdup(name), strchr(s.p, '?') ? "?" : s.p, field };
    PUSH(b->globs, b->nglobs, g);
}

uint64_t cfb_hash(const CfBuild *b) {
    /* Rebuild libraries which could have expanded a macro in another file.
     * The C layout records of running programs are still compatible. */
    static const char version[] = CF_VERSION "/local-macros";
    uint64_t h = fnv1a(version, sizeof version - 1, b->names);
    for (int i = 0; i < b->nsrc; i++) h = fnv1a(&b->src[i].hash, sizeof b->src[i].hash, h);
    return h;
}

/* ---------- many at once ---------- */
/* Runs job(b, todo[i]) for i in [0, n) in processes of their own, `jobs` at a time;
 * a process does a few and ends, which gives back what it took. A job that
 * fails says why in tmp/i.err. */
static int in_parallel(CfBuild *b, const int *todo, int n, int jobs, int (*job)(CfBuild *, int)) {
    if (n <= 0) return 0;
    int *next = mmap(NULL, sizeof *next, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (next == MAP_FAILED) return -1;
    *next = 0;
    int live = 0, bad = 0;
    if (jobs > n) jobs = n;
    for (;;) {
        while (live < jobs && __atomic_load_n(next, __ATOMIC_RELAXED) < n) {
            pid_t pid = fork();
            if (pid < 0) break;
            if (!pid) {
                int failed = 0;
                for (int k = 0; k < 12; k++) {
                    int i = __atomic_fetch_add(next, 1, __ATOMIC_RELAXED);
                    if (i >= n) break;
                    failed |= job(b, todo[i]);
                }
                _exit(failed ? 1 : 0);
            }
            live++;
        }
        if (!live) break;
        int st;
        pid_t pid = wait(&st);
        if (pid < 0) { if (errno == EINTR) continue; break; }
        live--;
        if (!WIFEXITED(st) || WEXITSTATUS(st)) bad = 1;
    }
    if (__atomic_load_n(next, __ATOMIC_RELAXED) < n) bad = 1;
    munmap(next, sizeof *next);
    return bad;
}

static void fail(CfBuild *b, int i, const char *text) { char *p = xfmt("%s/%d.err", b->tmp, i); write_file(p, text, strlen(text)); }

/* what went wrong, the first few files of it */
static int say_failures(CfBuild *b, int n) {
    int said = 0;
    for (int i = 0; i < n && said < 5; i++) {
        char *text = read_file(xfmt("%s/%d.err", b->tmp, i), NULL);
        if (!text || !*text) continue;
        diag(nowhere, "%.3000s", text);
        said++;
    }
    if (!said) diag(nowhere, "a C file could not be compiled, and nothing said why (this is a cbang bug)");
    return -1;
}

static const char *cc_name(void) { const char *cc = getenv("CBANG_CC"); return cc ? cc : "cc"; }
/* where a program is that is called by its name, or NULL */
static char *in_path(const char *name) {
    if (strchr(name, '/')) return xstrdup(name);
    char *path = xstrdup(getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin"), *save;
    for (char *d = strtok_r(path, ":", &save); d; d = strtok_r(NULL, ":", &save)) { char *p = xfmt("%s/%s", d, name); if (!access(p, X_OK)) return p; }
    return NULL;
}
const char *cfb_lld(void) {
    /* with lld the code's place in the file is its address then, without which perf cannot walk its stacks */
    return in_path("ld.lld") ? " -fuse-ld=lld -Wl,-z,separate-loadable-segments" : "";
}
static const char *linker(void) {
    const char *lld = cfb_lld();
    return *lld ? lld : in_path("mold") ? " -fuse-ld=mold" : "";
}
/* a directory of files, and it */
static void drop_dir(const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *de;
    while (d && (de = readdir(d))) if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) unlink(xfmt("%s/%s", dir, de->d_name));
    if (d) closedir(d);
    rmdir(dir);
}
/* a file that is as it was has the same one */
static uint64_t stamp(const struct stat *st) {
#ifdef __APPLE__
    int64_t what[3] = { (int64_t)st->st_mtimespec.tv_sec, (int64_t)st->st_mtimespec.tv_nsec, (int64_t)st->st_size };
#else
    int64_t what[3] = { (int64_t)st->st_mtim.tv_sec, (int64_t)st->st_mtim.tv_nsec, (int64_t)st->st_size };
#endif
    return fnv1a(what, sizeof what, FNV_SEED);
}
static int sh(const char *cmd) { int st = system(cmd); return st == -1 || !WIFEXITED(st) || WEXITSTATUS(st); }

/* the compiler's file: another one compiles everything again */
static uint64_t cc_id(void) {
    static uint64_t id;
    if (id) return id;
    const char *cc = cc_name();
    char *first = xstrdup(cc);              /* without options, in CBANG_CC="gcc -fsanitize=address" */
    first[strcspn(first, " ")] = 0;
    struct stat st = { 0 };
    char *path = in_path(first);
    if (!path || stat(path, &st)) st.st_size = 0;
    int64_t what[2] = { (int64_t)st.st_size, (int64_t)st.st_mtime };
    return id = fnv1a(what, sizeof what, fnv1a(cc, strlen(cc), FNV_SEED));
}

/* ---------- reading ---------- */
static const char *hex(uint64_t h) { char *s = xalloc(17); hash_hex(h, s); return s; }

/* the text the compiler sees, without where it comes from: moving a line up or down is no change */
static uint64_t hash_pp(const Unit *u, const char *s, size_t n) {
    if (strstr(u->flags, "'-g")) return fnv1a(s, n, FNV_SEED);      /* it is, for debug information */
    uint64_t h = FNV_SEED;
    const char *end = s + n;
    while (s < end) {
        const char *eol = memchr(s, '\n', (size_t)(end - s));
        if (!eol) eol = end;
        while (s < eol && (*s == ' ' || *s == '\t')) s++;
        if (s < eol && !(*s == '#' && s[1] == ' ')) h = fnv1a(s, (size_t)(eol - s) + (eol < end), h);
        s = eol + 1;
    }
    return h;
}

static uint64_t unit_key(const CfBuild *b, const Unit *u) {
    uint64_t h = fnv1a(CF_VERSION, strlen(CF_VERSION) + 1, cc_id());
    h = fnv1a(u->path, strlen(u->path) + 1, h);
    h = fnv1a(u->flags, strlen(u->flags) + 1, h);
    if (u->gen) h = fnv1a(u->gen, strlen(u->gen) + 1, h);
    return fnv1a(&b->hnames, sizeof b->hnames, h);
}

/* Hundreds of files include the same headers: each is looked at once, unless that says no. */
static int is_still(NameMap *seen, const char *path, uint64_t want) {
    uint64_t *was = nmap_get(seen, path);
    if (was && *was == want) return 1;
    struct stat st;
    if (stat(path, &st) || stamp(&st) != want) return 0;
    if (!was) { was = xalloc(sizeof *was); nmap_put(seen, xstrdup(path), was); }
    *was = want;
    return 1;
}

/* is what the file was made of unchanged? Its hash, or 0 */
static uint64_t read_dep(const CfBuild *b, const Unit *u, NameMap *seen) {
    char *text = read_file(u->dep, NULL);
    uint64_t pp = 0;
    if (!text) return 0;
    char *s = text;
    pp = strtoull(s, &s, 16);
    while (*s == '\n') s++;
    while (*s) {
        char *eol = strchr(s, '\n');
        if (!eol) { pp = 0; break; }
        *eol = 0;
        char kind = *s;
        uint64_t want = strtoull(s + 2, &s, 16);
        s++;
        if (kind == 'c') { if (want != b->cnames) { pp = 0; break; } }
        else if (kind == 'p') {
            Src *f = nmap_get(&b->by_path, s);
            if (!f || f->hash != want) { pp = 0; break; }
        } else {
            if (!is_still(seen, s, want)) { pp = 0; break; }
        }
        s = eol + 1;
    }
    free(text);
    return pp;
}

static const char *pp_path(const CfBuild *b, const Unit *u) { return xfmt("%s/%s.i", b->tmp, hex(fnv1a(u->path, strlen(u->path), FNV_SEED))); }

static const char *gen_path(const CfBuild *b, const Unit *u) { return xfmt("%s/%s.gen.c", b->tmp, hex(fnv1a(u->path, strlen(u->path), FNV_SEED))); }
static int preprocess(CfBuild *b, Unit *u, int i) {
    const char *cc = xfmt("%s -E -D__CBANG__=1 -include '%s/cbang_char.h'", cc_name(), b->cache);
    if (u->gen) {
        const char *slash = strrchr(u->path, '/'), *src = gen_path(b, u);
        if (write_file(src, u->gen, strlen(u->gen))) return -1;
        return sh(xfmt("cd '%s' && %s -iquote '%.*s' %s -isystem '%s' '%s' -o '%s' 2> '%s/%d.err'", b->dir, cc, slash ? (int)(slash - u->path) : 1, slash ? u->path : ".",
                       u->flags, b->cache, src, pp_path(b, u), b->tmp, i));
    }
    return sh(xfmt("cd '%s' && %s %s '%s' -o '%s' 2> '%s/%d.err'", b->dir, cc, u->flags, u->path, pp_path(b, u), b->tmp, i));
}

static struct timespec clock_of_files(void) {
    struct timespec t;
#ifdef CLOCK_REALTIME_COARSE
    clock_gettime(CLOCK_REALTIME_COARSE, &t);
#else
    clock_gettime(CLOCK_REALTIME, &t);
#endif
    return t;
}
static int newer_than(const struct stat *st, const struct timespec *t) {
#ifdef __APPLE__
    struct timespec m = st->st_mtimespec;
#else
    struct timespec m = st->st_mtim;
#endif
    return m.tv_sec > t->tv_sec || (m.tv_sec == t->tv_sec && m.tv_nsec >= t->tv_nsec);
}

/* 1: a file outside the program is newer than `after`, so the text may be of what it was before */
static int write_dep(CfBuild *b, Unit *u, const char *text, size_t n, const struct timespec *after, int i) {
    Buf d = { 0 };
    buf_printf(&d, "%s\n", hex(u->pp));
    NameMap seen = { 0 };
    const char *end = text + n;
    for (const char *s = text; s && s < end; s = memchr(s, '\n', (size_t)(end - s)), s = s ? s + 1 : NULL) {
        if (s[0] != '#' || s[1] != ' ') continue;
        const char *q = memchr(s, '"', 24), *e = q ? strchr(q + 1, '"') : NULL;
        if (!e || q[1] == '<') continue;
        char *name = xstrndup(q + 1, (size_t)(e - q - 1));
        if (nmap_get(&seen, name) || (u->gen && (!strcmp(name, u->path) || !strcmp(name, gen_path(b, u))))) { free(name); continue; }
        nmap_put(&seen, name, name);
        size_t len = strlen(name);
        if (len && name[len - 1] == '/') continue;              /* the directory it was compiled in */
        const char *p = name;
        while (p[0] == '.' && p[1] == '/') p += 2;
        if (*p != '/') {
            Src *f = nmap_get(&b->by_path, p);
            if (!f) {
                /* a/../b.h */
                char real[4096], root[4096];
                if (realpath(xfmt("%s/%s", b->dir, p), real) && realpath(b->dir, root) && !strncmp(real, root, strlen(root))) f = nmap_get(&b->by_path, real + strlen(root) + 1);
            }
            if (!f) { fail(b, i, xfmt("%s includes %s, which cannot be a part of the program: names of included files end in .h, .inc, .def or .c, and they are in changeable/", u->path, name)); return -1; }
            buf_printf(&d, "p %016llx %s\n", (unsigned long long)f->hash, f->path);
            if (has_end(f->path, ".c") && strcmp(f->path, u->path)) buf_printf(&d, "c %016llx .\n", (unsigned long long)b->cnames);
        } else {
            struct stat st;
            if (stat(p, &st)) continue;
            if (after && newer_than(&st, after)) return 1;
            buf_printf(&d, "s %016llx %s\n", (unsigned long long)stamp(&st), p);
        }
    }
    return write_file(u->dep, d.p, d.n);
}

static const char *sum_of(const CfBuild *b, const Unit *u, uint64_t pp) {
    uint64_t h = fnv1a(u->unit, strlen(u->unit) + 1, fnv1a(CF_VERSION, strlen(CF_VERSION) + 1, FNV_SEED));
    return xfmt("%s/%s.sum", b->cache, hex(fnv1a(&pp, sizeof pp, h)));
}

static int job_read(CfBuild *b, int i) {
    Unit *u = &b->u[i];
    int tries = 0;
again:;
    struct timespec began = clock_of_files();
    if (preprocess(b, u, i)) return 1;
    size_t n;
    char *text = read_file(pp_path(b, u), &n);
    if (!text) { fail(b, i, xfmt("%s: cannot be read", u->path)); return 1; }
    u->pp = hash_pp(u, text, n);
    const char *sum = sum_of(b, u, u->pp);
    if (!file_exists(sum)) {
        CEmit o = { .unit = u->unit };
        CUnit *c = cf_open(u->path, text, n, &o);
        if (c->nerr) { fail(b, i, xfmt("%s\n(cbang could not read this C)", c->err)); return 1; }
        char *s = cf_summary(c, &o);
        if (write_file(sum, s, strlen(s))) { fail(b, i, xfmt("cannot write %s", sum)); return 1; }
    }
    int rc = write_dep(b, u, text, n, tries < 3 ? &began : NULL, i);        /* a clock that is wrong is not waited for */
    if (rc == 1) { free(text); tries++; goto again; }
    return rc != 0;
}

/* ---------- writing ---------- */
static const char *cg_flags(const char *flags) {        /* without what the preprocessor took */
    Buf f = { 0 };
    buf_puts(&f, "");
    char *s = xstrdup(flags), *save;
    for (char *w = strtok_r(s, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
        const char *q = *w == '\'' ? w + 1 : w;
        if (!strncmp(q, "-I", 2) || !strncmp(q, "-D", 2) || !strncmp(q, "-U", 2)) continue;
        buf_printf(&f, "%s ", w);
    }
    return f.p;
}

/* Clang still expands names like linux in preprocessed input without -undef.
 * -falign-functions: which cache line a hot loop shares with what is chance otherwise, and chance is worth 3 % either way */
#define CG "-w -fPIC -fno-semantic-interposition -ftls-model=initial-exec -falign-functions=64 -x cpp-output -undef"

/* rt.h says why. Not a flag: other compilers refuse one they do not know, and pass over this. For clang see cb_cc_no_crc. */
#define NOT_THESE "#pragma GCC optimize (\"no-optimize-crc\", \"no-ipa-bit-cp\")\n"

/* What a file beside the program defines is there to be used, also where a header calls it weak.
   Only what it calls weak itself where it defines it gives way to the program's (`B` in its plan). */
#ifdef __linux__
#include <elf.h>
static void not_weak(const char *o, const char *plan) {
    int fd = open(o, O_RDWR | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || (size_t)st.st_size < sizeof(Elf64_Ehdr)) { if (fd >= 0) close(fd); return; }
    char *at = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (at == MAP_FAILED) return;
    const Elf64_Ehdr *h = (const Elf64_Ehdr *)at;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(at + h->e_shoff);
    for (int i = 0; i < h->e_shnum; i++) {
        if (sh[i].sh_type != SHT_SYMTAB) continue;
        Elf64_Sym *y = (Elf64_Sym *)(at + sh[i].sh_offset);
        const char *names = at + sh[sh[i].sh_link].sh_offset;
        for (size_t k = 0; k < sh[i].sh_size / sizeof *y; k++) {
            if (ELF64_ST_BIND(y[k].st_info) != STB_WEAK || y[k].st_shndx == SHN_UNDEF) continue;
            y[k].st_info = ELF64_ST_INFO(STB_GLOBAL, ELF64_ST_TYPE(y[k].st_info));
            if (!strstr(plan, xfmt("\nB\t%s\n", names + y[k].st_name))) continue;
            y[k].st_info = ELF64_ST_INFO(STB_GLOBAL, STT_NOTYPE);
            y[k].st_shndx = SHN_UNDEF;
            y[k].st_value = y[k].st_size = 0;
        }
    }
    munmap(at, (size_t)st.st_size);
}
#else
static void not_weak(const char *o, const char *plan) { (void)o; (void)plan; }
#endif

static const char *more_flags(const CfBuild *b, const Unit *u) { return u->gen ? b->gen_flags : cb_cc_no_crc(cc_name()); }
static int compile(CfBuild *b, const Unit *u, int i, const char *text, const char *o) {
    char *c = xfmt("%s/%d.c", b->tmp, i), *tmp = xfmt("%s/%d.o", b->tmp, i);
    text = xfmt(NOT_THESE "%s", text);
    if (u->gen) text = xfmt("%s\nstatic __attribute__((used)) void cbang_unit(void) { }\n", text);     /* clang says nothing of the stack in a file without functions */
    if (write_file(c, text, strlen(text))) { fail(b, i, xfmt("cannot write %s", c)); return 1; }
    if (sh(xfmt("%s %s " CG "%s -c '%s' -o '%s' 2> '%s/%d.err'", cc_name(), cg_flags(u->flags), more_flags(b, u), c, tmp, b->tmp, i))) return 1;
    if (!getenv("CBANG_KEEP_C")) unlink(c);
    if (u->gen && o == u->code_o && rename(xfmt("%s/%d.su", b->tmp, i), u->su)) { fail(b, i, xfmt("cannot write %s", u->su)); return 1; }
    if (u->extra) not_weak(tmp, xfmt("\n%s", u->plan));
    if (rename(tmp, o)) { fail(b, i, xfmt("cannot write %s", o)); return 1; }
    return 0;
}

static int job_write(CfBuild *b, int i) {
    Unit *u = &b->u[i];
    if (!file_exists(pp_path(b, u)) && preprocess(b, u, i)) return 1;
    size_t n;
    char *text = read_file(pp_path(b, u), &n);
    if (!text || hash_pp(u, text, n) != u->pp) { fail(b, i, xfmt("%s changed while it was compiled; run this again", u->path)); return 1; }
    CEmit o = { .unit = u->unit, .plan = u->mem_plan ? xfmt("%s%s", u->plan, u->mem_plan) : u->plan };
    CUnit *c = cf_open(u->path, text, n, &o);
    if (c->nerr) { fail(b, i, c->err); return 1; }
    if (u->need_code && compile(b, u, i, cf_code(c, &o), u->code_o)) return 1;
    if (c->nerr) { fail(b, i, c->err); return 1; }
    if (u->need_mem) {
        char *m = cf_memory(c, &o);
        if (c->nerr) { fail(b, i, c->err); return 1; }
        if (compile(b, u, i, m ? m : "", u->mem_o)) return 1;
    }
    return 0;
}

/* ---------- what each file is told ---------- */
static const char *field(const char *s, char *out, size_t n) {
    size_t k = 0;
    while (*s && *s != '\t' && *s != '\n') { if (k + 1 < n) out[k++] = *s; s++; }
    out[k] = 0;
    return s;
}

static void plan_unit(CfBuild *b, Unit *u) {
    LProg *p = b->prog;
    Buf code = { 0 }, mem = { 0 };
    buf_puts(&code, "");
    char name[1024];
    for (const char *s = u->sum; *s;) {
        char kind = *s;
        field(s + 2, name, sizeof name);
        if (kind == 'T') { LType *t = nmap_get(&p->tmap, name); if (t && t->plan) buf_puts(&code, t->plan); }
        else if (kind == 'V' || kind == 'K') {
            LVar *v = nmap_get(&p->vmap, name);
            if (v && strcmp(v->at, name)) buf_printf(&code, "M\t%s\t%s\n", name, v->at);
            if (v && v->cls == 2) buf_printf(&code, "C\t%s\n", name);
            if (v && kind == 'V' && v->define) buf_printf(&mem, "D\t%s\t%lld\n", name, (long long)v->room);
            if (v && kind == 'V' && v->again) buf_printf(&mem, "R\t%s\n", name);
        } else if (kind == 'U') {
            LFunc *f = nmap_get(&p->fmap, name);
            LVar *v = nmap_get(&p->vmap, xfmt("cbv..%s", name));
            if (!(f && f->defined) && !v) buf_printf(&code, "X\t%s\n", name);
            if (v && strcmp(v->at, v->link)) buf_printf(&code, "M\t%s\t%s\n", v->link, v->at);
        } else if (kind == 'F') {
            LFunc *f = nmap_get(&p->fmap, name);
            if (f && f->stub && strcmp(f->at, name)) buf_printf(&code, "M\t%s\t%s\n", name, f->at);
            if (u->extra && f && f->strong && s[2 + strlen(name) + 1] == '3') buf_printf(&code, "B\t%s\n", name);
        }
        const char *eol = strchr(s, '\n');
        s = eol ? eol + 1 : s + strlen(s);
    }
    u->plan = code.p;
    u->mem_plan = mem.p;
    uint64_t h = fnv1a(&u->pp, sizeof u->pp, unit_key(b, u));
    h = fnv1a(NOT_THESE CG, strlen(NOT_THESE CG), fnv1a(code.p, code.n, h));
    h = fnv1a(more_flags(b, u), strlen(more_flags(b, u)), h);
    u->code_o = xfmt("%s/%s.o", b->cache, hex(h));
    u->su = u->gen ? xfmt("%s/%s.su", b->cache, hex(h)) : NULL;
    u->need_code = !file_exists(u->code_o) || (u->su && !file_exists(u->su));
    if (mem.n) {
        u->mem_o = xfmt("%s/%s.o", b->cache, hex(fnv1a(mem.p, mem.n, h)));
        u->need_mem = !file_exists(u->mem_o);
    }
}

/* ---------- stubs ---------- */
#if defined(__aarch64__)
#define STUB_JUMP(b, n) buf_printf(b, "\tadrp x16, .Lt%d\n\tldr x16, [x16, :lo12:.Lt%d]\n\tbr x16\n", n, n)
#else
#define STUB_JUMP(b, n) buf_printf(b, "\tjmp *.Lt%d(%%rip)\n", n)
#endif
static const char *fn_symbol(const LFunc *f) { return f->isstatic ? xfmt("cbf.%s", f->link) : f->link; }

static char *stubs(CfBuild *b, const char *code, const char *from, LProg *was) {
    LProg *p = b->prog;
    Buf s = { 0 };
    buf_puts(&s, "\t.section .text.cbs, \"ax\", %progbits\n");
    for (int i = 0; i < p->nfuncs; i++) {
        LFunc *f = p->funcs[i];
        if (!f->stub || f->old_stub) continue;
        buf_printf(&s, "\t.p2align 4\n\t.globl cbs.%s\n\t.type cbs.%s, %%function\ncbs.%s:\n", f->at, f->at, f->at);
        STUB_JUMP(&s, i);
    }
    int own = 0;
    buf_puts(&s, "\t.data\n\t.p2align 3\n.Lown:\n");
    for (int i = 0; i < p->nfuncs; i++) {
        LFunc *f = p->funcs[i];
        if (!f->stub || f->old_stub) continue;
        buf_printf(&s, ".Lt%d:\t.quad %s\n", i, fn_symbol(f));
        f->lib = code;
        f->slot = own++;
    }
    buf_printf(&s, "\t.globl cb_export_env\n\t.hidden cb_export_env\n\t.type cb_export_env, %%object\n\t.size cb_export_env, %d\ncb_export_env:\n\t.zero %d\n", (int)sizeof(CbExportEnv), (int)sizeof(CbExportEnv));
    int slots = 0, images = 0, ctors = 0;
    /* as numbers, not as addresses: those would be memory of its own for every version, and a name to look up each */
    buf_puts(&s, "\t.section .rodata, \"a\", %progbits\n\t.p2align 2\n.Lslots:\n");
    for (int i = 0; i < p->nfuncs; i++) {
        LFunc *f = p->funcs[i];
        if (!f->old_stub || !f->defined || (f->isstatic && !f->taken)) continue;
        int lib = 0;
        while (strcmp(p->libs[lib], f->lib)) lib++;
        buf_printf(&s, "\t.long %d, %d\n\t.long %s - .\n", lib, f->slot, fn_symbol(f));
        slots++;
    }
    buf_puts(&s, ".Llibs:\n");
    for (int i = 0; i < p->nlibs; i++) buf_printf(&s, "\t.asciz \"%s\"\n", p->libs[i]);
    buf_puts(&s, "\t.section .data.rel.ro, \"aw\", %progbits\n\t.p2align 3\n.Limages:\n");
    for (int i = 0; i < p->nvars; i++) {
        LVar *v = p->vars[i];
        if (!v->again) continue;
        buf_printf(&s, "\t.quad %s, cbi.%s, %lld, %lld\n", v->at, v->link + 4, (long long)v->from, (long long)v->size);
        images++;
    }
    buf_puts(&s, ".Lcarry:\n");
    for (int i = 0; i < p->ncarry; i++) buf_printf(&s, "\t.quad %s\n\t.long %d, %d\n\t.quad %lld\n", p->carry[i].v->at, p->carry[i].field, p->carry[i].out, (long long)p->carry[i].v->size);
    buf_puts(&s, ".Lctors:\n");
    for (int i = 0; i < p->nctors; i++) {
        int old = 0;
        for (int k = 0; was && k < was->nctors; k++) old |= !strcmp(was->ctors[k], p->ctors[i]);
        for (int k = 0; k < p->nran; k++) old |= !strcmp(p->ran[k], p->ctors[i]);
        if (old) continue;
        buf_printf(&s, "\t.quad %s\n", p->ctors[i]);
        ctors++;
    }
    buf_printf(&s, "\t.globl cb_cfiles\n\t.type cb_cfiles, %%object\n\t.size cb_cfiles, %d\ncb_cfiles:\n\t.quad %d, .Lcode, .Lfrom, %d, .Lslots, %d, .Limages, %d, .Lctors, %d, .Llibs, %d, .Lown, cb_export_env, %d, .Lcarry\n",
               (int)sizeof(CbCFiles), CB_CFILES, slots, images, ctors, p->nlibs, own, p->ncarry);
    if (b->nextra) {
        const LFunc *m = nmap_get(&p->fmap, "main");
        int args = 0;
        for (const char *q = m->sig; *q; q++) if (*q == '|' && q[1] != '?') args++;
        buf_printf(&s, "\t.globl cbang_main\n\t.type cbang_main, %%object\n\t.size cbang_main, 16\ncbang_main:\n\t.quad main, %d\n", args);
    }
    buf_printf(&s, "\t.globl cb_code_id\n\t.type cb_code_id, %%object\n\t.size cb_code_id, 17\ncb_code_id:\n.Lcode:\t.asciz \"%s\"\n.Lfrom:\t.asciz \"%s\"\n\t.section .note.GNU-stack, \"\", %%progbits\n", code, from ? from : "");
    return s.p;
}

/* ---------- all of it ---------- */
#define KEEP_SECONDS 86400      /* a library of `cbang --main` that nothing runs any more */
static void old_files(const char *dir) {        /* what no build has used for a while */
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    time_t now = time(NULL);
    while ((de = readdir(d))) {
        char *path = xfmt("%s/%s", dir, de->d_name);
        struct stat st;
        if (de->d_name[0] == '.') {         /* of a build that was stopped */
            if (!strncmp(de->d_name, ".tmp", 4) && !stat(path, &st) && now - st.st_mtime > 86400) drop_dir(path);
            free(path);
            continue;
        }
        int large = has_end(de->d_name, ".so") || strstr(de->d_name, ".so.tmp") != NULL;
        if (!stat(path, &st) && S_ISREG(st.st_mode) && now - st.st_mtime > (large ? KEEP_SECONDS : 7 * 86400)) unlink(path);
        free(path);
    }
    closedir(d);
}
/* Versions of a large program take room on the disk. The newest stay, and those that the running program's later
 * versions are linked with; it can do without the files of the others, though it has them loaded. */
#define VERSIONS 20
typedef struct { const char *code; time_t at; } Version;
static int newer(const void *a, const void *b) { const Version *x = a, *y = b; return (x->at < y->at) - (x->at > y->at); }
static void old_versions(const char *bin, const LProg *p, const char *code, const char *from) {
    DIR *d = opendir(bin);
    if (!d) return;
    Version *v = NULL;
    int n = 0;
    struct dirent *de;
    struct stat st;
    while ((de = readdir(d))) {
        const char *dot = strrchr(de->d_name, '.');
        if (!dot || strcmp(dot, ".cstate") || stat(xfmt("%s/%s", bin, de->d_name), &st)) continue;
        Version x = { xstrndup(de->d_name, (size_t)(dot - de->d_name)), st.st_mtime };
        PUSH(v, n, x);
    }
    closedir(d);
    if (n) qsort(v, (size_t)n, sizeof *v, newer);
    for (int i = VERSIONS; i < n; i++) {
        int needed = !strcmp(v[i].code, code) || !strcmp(v[i].code, from);
        for (int k = 0; k < p->nlibs; k++) needed |= !strcmp(p->libs[k], v[i].code);
        if (needed) continue;
        static const char *ends[] = { "so", "meta", "c", "cstate" };
        for (size_t k = 0; k < sizeof ends / sizeof *ends; k++) unlink(xfmt("%s/%s.%s", bin, v[i].code, ends[k]));
        unlink(xfmt("%s/c/%s.stubs.o", bin, v[i].code));
        unlink(xfmt("%s/c/%s.link", bin, v[i].code));
    }
}

static void used(const char *path) {
    struct stat st;
    if (!stat(path, &st) && time(NULL) - st.st_mtime > 86400) utimensat(AT_FDCWD, path, NULL, 0);
}

/* ---------- libraries of `cbang --main` ---------- */
/* One is kept for each main(), in binary/c: SLOT.main says what it was made of, and that is all that has to be
 * looked at to use it again: the program's files by what is in them (key), every other file by its time and size.
 * SLOT is the files, the flags and the compiler. Another library takes the place of the slot's last one. */

/* every file outside the program that a part of it includes */
static void add_files(CfBuild *b) {
    NameMap seen = { 0 };
    buf_puts(&b->files, "");
    for (int i = 0; i < b->nu; i++) {
        char *text = read_file(b->u[i].dep, NULL);
        for (char *s = text; s && *s;) {
            char *eol = strchr(s, '\n');
            if (!eol) break;
            *eol = 0;
            if (*s == 's' && s[1] == ' ' && !nmap_get(&seen, s)) { nmap_put(&seen, xstrdup(s), s); buf_printf(&b->files, "%s\n", s); }
            s = eol + 1;
        }
        free(text);
    }
}

static const char *slot_path(const char *bin, const char *slot, const char *end) { return xfmt("%s/c/%s.%s", bin, slot, end); }
static uint64_t kept_key(uint64_t key) {
    static const char *of[] = { "CBANG_LDFLAGS", "CBANG_NO_SPARES", "LIBRARY_PATH", NULL };
    uint64_t h = fnv1a(CF_VERSION, strlen(CF_VERSION), key), id = cc_id();
    struct stat st;
    h = fnv1a(&id, sizeof id, h);
    h = fnv1a(linker(), strlen(linker()), h);
    for (int i = 0; of[i]; i++) { const char *v = getenv(of[i]); if (v) h = fnv1a(v, strlen(v) + 1, h); h = fnv1a(&i, sizeof i, h); }
    if (!stat(self_path(), &st)) { id = stamp(&st); h = fnv1a(&id, sizeof id, h); }
    return h;
}
int cfb_kept(const char *bin, const char *slot, uint64_t key, char *lib, size_t n, long *tls) {
    char *text = read_file(slot_path(bin, slot, "main"), NULL), name[64];
    unsigned long long k;
    int at = 0, fd = -1;
    if (text && sscanf(text, "%llx %63s %ld\n%n", &k, name, tls, &at) == 3 && at && k == kept_key(key)) {
        int same = 1;
        for (char *s = text + at; same && *s;) {
            char *eol = strchr(s, '\n'), *path;
            struct stat st;
            if (!eol) { same = 0; break; }
            *eol = 0;
            uint64_t want = strtoull(s + 2, &path, 16);
            same = !stat(path + 1, &st) && stamp(&st) == want;
            s = eol + 1;
        }
        snprintf(lib, n, "%s/c/%s", bin, name);
        if (same && (fd = open(lib, O_RDONLY)) >= 0) {
            struct stat st;
            if (!fstat(fd, &st) && time(NULL) - st.st_mtime > 3600) { utimensat(AT_FDCWD, lib, NULL, 0); utimensat(AT_FDCWD, slot_path(bin, slot, "main"), NULL, 0); }
        }
    }
    free(text);
    return fd;
}
int cfb_keep(CfBuild *b, const char *bin, const char *slot, uint64_t key, char *lib, size_t n, long tls) {
    struct statvfs disk;
    const char *list = slot_path(bin, slot, "main");
    if (!statvfs(bin, &disk) && disk.f_bavail < disk.f_blocks / 20) return -1;         /* it has room for other things only */
    key = kept_key(key);
    char *name = xfmt("%s-%s.so", slot, hex(fnv1a(b->files.p, b->files.n, key))), *was = read_file(list, NULL), old[64], *to = xfmt("%s/c/%s", bin, name);
    if (rename(lib, to)) return -1;
    snprintf(lib, n, "%s", to);
    char *text = xfmt("%016llx %s %ld\n%s", (unsigned long long)key, name, tls, b->files.p);
    if (write_file(list, text, strlen(text))) return -1;
    if (was && sscanf(was, "%*x %63s", old) == 1 && strcmp(old, name) && !strchr(old, '/')) unlink(xfmt("%s/c/%s", bin, old));
    return 0;
}
/* Runs of one main() that begin at once: the first makes the library, the others take it. */
int cfb_turn(const char *bin, const char *slot) {
    mkdir(bin, 0755);
    mkdir(xfmt("%s/c", bin), 0755);
    int fd = open(slot_path(bin, slot, "lock"), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) flock(fd, LOCK_EX);
    return fd;
}

/* What the C! files see of C: each text as the C preprocessor leaves it, kept as long as nothing it was made of changes. */
static const char *kept_text(const CfBuild *b, const Unit *u) { return xfmt("%s/%s.names", b->cache, hex(unit_key(b, u))); }

/* A fork copies the page tables of the whole compiler. On an edit most
 * files need only a look at their dependencies. Send only misses to the
 * workers, and share the lookups of common headers within this pass. */
static int unread(CfBuild *b, int *todo, int names) {
    NameMap seen = { 0 };
    int n = 0;
    for (int i = 0; i < b->nu; i++) {
        Unit *u = &b->u[i];
        uint64_t pp = read_dep(b, u, &seen);
        if (!pp || !file_exists(names ? kept_text(b, u) : sum_of(b, u, pp))) todo[n++] = i;
    }
    nmap_clear(&seen);
    return n;
}

static int job_names(CfBuild *b, int i) {
    Unit *u = &b->u[i];
    if (preprocess(b, u, i)) return 1;
    size_t n;
    char *text = read_file(pp_path(b, u), &n);
    if (!text) { fail(b, i, xfmt("%s: cannot be read", u->path)); return 1; }
    u->pp = 1;
    return write_dep(b, u, text, n, NULL, i) || write_file(kept_text(b, u), text, n);
}
/* A changed header compiles everything including it again, so leave it
 * alone when its contents are the same. */
static int cache_header(const char *path, const char *text, size_t len) {
    size_t n;
    char *was = read_file(path, &n);
    int same = was && n == len && !memcmp(was, text, n);
    free(was);
    if (!same && write_file(path, text, len)) { diag(nowhere, "cannot write %s", path); return -1; }
    return 0;
}

static int make_cache(CfBuild *b, const char *bin) {
    char root[4096];
    mkdir(bin, 0755);
    if (!realpath(bin, root)) { diag(nowhere, "cannot find %s", bin); return -1; }
    b->cache = xfmt("%s/c", root);
    mkdir(b->cache, 0755);
    b->tmp = xfmt("%s/.tmp%s", b->cache, process_name());
    if (mkdir(b->tmp, 0700) && errno != EEXIST) { diag(nowhere, "cannot write into %s", b->cache); return -1; }
    /* Ask the preprocessor for each file: c.flags may change char's sign. */
    static const char probe[] = "#ifdef __CHAR_UNSIGNED__\n#pragma " CF_CHAR "1\n#else\n#pragma " CF_CHAR "0\n#endif\n";
    if (cache_header(xfmt("%s/cbang_char.h", b->cache), probe, sizeof probe - 1)) return -1;
    return cache_header(xfmt("%s/cbang_rt.h", b->cache), (const char *)cb_rt_h, cb_rt_h_len);
}
int cfb_names(CfBuild *b, const char *bin, int n, const char *const *paths, char **texts, int jobs) {
    if (read_flags(b) || make_cache(b, bin)) return -1;
    CfBuild x = *b;
    x.u = xalloc(sizeof *x.u * (size_t)(n + 1));
    x.nu = n;
    for (int i = 0; i < n; i++) {
        Unit *u = &x.u[i];
        u->path = u->unit = paths[i];
        u->gen = texts[i];
        if (!(u->flags = flags_of(b, u->path))) u->flags = "-std=gnu11 -I.";
        u->dep = xfmt("%s/%s.dep", b->cache, hex(unit_key(b, u)));
    }
    int *todo = xalloc(sizeof(int) * (size_t)n);
    int ntodo = unread(&x, todo, 1);
    int bad = in_parallel(&x, todo, ntodo, jobs, job_names);
    if (bad) say_failures(&x, n);
    for (int i = 0; i < n && !bad; i++) {
        const char *kept = kept_text(b, &x.u[i]);
        if (!(texts[i] = read_file(kept, NULL))) { diag(nowhere, "%s changed while it was read; run this again", paths[i]); bad = 1; }
        used(kept);
        used(x.u[i].dep);
    }
    drop_dir(b->tmp);
    return bad ? -1 : 0;
}
char *cfb_stack(const CfBuild *b) {
    Buf s = { 0 };
    buf_puts(&s, "");
    for (int i = 0; i < b->nu; i++) if (b->u[i].su) { char *t = read_file(b->u[i].su, NULL); buf_puts(&s, t ? t : ""); }
    return s.p;
}

static double secs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
/* Many runs of one program's tests begin at once: the first compiles what they share, the others wait for it. */
static int one_at_a_time(CfBuild *b) {
    int fd = open(xfmt("%s/lock", b->cache), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) flock(fd, LOCK_EX);
    return fd;
}
static void took(const char *what) {
    static double last;
    double now = secs();
    if (getenv("CBANG_TIMES") && what) fprintf(stderr, "  %-22s %6.0f ms\n", what, (now - last) * 1000);
    last = now;
}

static const char *short_name(const char *link) { const char *dot = strrchr(link, '.'); return dot && dot[1] && !(dot[1] >= '0' && dot[1] <= '9') ? dot + 1 : link; }

int cfb_build(CfBuild *b, const char *bin, const char *code, const char *from, int jobs, char **link, char **notes) {
#ifndef __linux__
    diag(nowhere, "a program can have C files only on Linux yet");
    return -1;
#endif
    took(NULL);
    b->from = from;
    Buf note = { 0 };
    buf_puts(&note, "");
    if (use_flags(b)) return -1;
    if (!b->nu) { diag(nowhere, "changeable/c.flags skips every C file"); return -1; }
    char root[4096];
    if (!realpath(bin, root)) { diag(nowhere, "cannot find %s", bin); return -1; }
    if (make_cache(b, bin)) return -1;
    b->gen_flags = xfmt(CB_GEN_FLAGS "%s", cb_cc_no_crc(cc_name()));
    int bad = -1;

    /* read what changed */
    for (int i = 0; i < b->nu; i++) b->u[i].dep = xfmt("%s/%s.dep", b->cache, hex(unit_key(b, &b->u[i])));
    int own = b->nu - b->nextra, lock = -1;
    int *todo = xalloc(sizeof(int) * (size_t)b->nu);
    int ntodo = unread(b, todo, 0);
    if (b->nextra && ntodo && todo[0] < own) {
        lock = one_at_a_time(b);
        ntodo = unread(b, todo, 0);     /* another build may have done it */
    }
    int failed = in_parallel(b, todo, ntodo, jobs, job_read);
    if (failed) { say_failures(b, b->nu); goto out; }
    took(xfmt("reading %d", ntodo));
    b->prog = xalloc(sizeof *b->prog);
    b->prog->cbang = b->cbang;
    b->prog->ncbang = b->ncbang;
    b->prog->globs = b->globs;
    b->prog->nglobs = b->nglobs;
    b->prog->ours = b->ours;
    b->prog->nours = b->nours;
    for (int i = 0; i < b->nclearing; i++) nmap_put(&b->prog->clears, b->clearing[i], "!");
    NameMap seen = { 0 };
    for (int i = 0; i < b->nu; i++) {
        Unit *u = &b->u[i];
        u->pp = read_dep(b, u, &seen);
        u->sum = u->pp ? read_file(sum_of(b, u, u->pp), NULL) : NULL;
        if (!u->sum) { diag(nowhere, "%s changed while it was compiled; run this again", u->path); goto out; }
        used(u->dep);
        used(sum_of(b, u, u->pp));
        if (i < own) cl_read(b->prog, u->sum);
    }
    nmap_clear(&seen);
    for (int i = 0; i < b->nours; i++) {
        LType *t = nmap_get(&b->prog->tmap, b->ours[i].name);
        if (t && t->nf) diag(b->ours[i].loc, "a C file still knows what is in struct %s, which C! has now: they would not agree on it", b->ours[i].name);
    }
    if (cb_nerrors) goto out;

    /* and hold it against what is running */
    cl_settle(b->prog, !getenv("CBANG_NO_SPARES"));
    LProg *was = NULL;
    if (from) {
        char *text = read_file(xfmt("%s/%s.cstate", root, from), NULL);
        if (!text) {
            char *meta = read_file(xfmt("%s/%s.meta", root, from), NULL);
            if (!meta || strstr(meta, "\ncfiles=1\n")) { diag(nowhere, "binary/%s.cstate is gone, which says what the running program has in memory; restart it to change it", from); goto out; }
            text = "";              /* it has no C files yet */
        } else if (strncmp(text, STATE, strlen(STATE))) { diag(nowhere, "the running program was built by another version of cbang; restart it to change it"); goto out; }
        was = cl_load(text);
        for (int i = 0; i < was->nlibs; i++)
            if (!file_exists(xfmt("%s/%s.so", root, was->libs[i]))) { diag(nowhere, "binary/%s.so is gone, which the running program was built from; restart it to change it", was->libs[i]); goto out; }
        LRefusal *r;
        int n = cl_against(b->prog, was, &r);
        for (int i = 0; i < n && i < 12; i++) diag(nowhere, "%s", r[i].text);
        if (n > 12) diag(nowhere, "and %d more like these", n - 12);
        if (n) { diag(nowhere, "C files cannot be changed like this while the program runs; restart it for these changes"); goto out; }
        for (int i = 0; i < b->prog->nvars; i++) {
            LVar *v = b->prog->vars[i], *w = v->old;
            if (w && w != v && !w->gone && v->cls == 1 && v->init != w->init) buf_printf(&note, "note: %s starts out differently now; the running program keeps the value it has\n", short_name(v->link));
        }
    }
    if (was) {
        const char *left = cl_left(b->prog, was);
        if (*left) buf_printf(&note, "note: no global of the C! has the name of %s, which the C kept: what is in it is left behind\n", left);
    }
    cl_plan(b->prog);
    if (b->nextra) {
        char **sums = xalloc(sizeof *sums * (size_t)b->nextra);
        for (int i = 0; i < b->nextra; i++) sums[i] = b->u[own + i].sum;
        cl_extra(b->prog, sums, b->nextra);
    }
    LFunc *m = nmap_get(&b->prog->fmap, "main");
    if (b->nextra && !(m && m->defined)) { diag(nowhere, "%s defines no main()", b->u[own].path); goto out; }
    if (m && m->defined && !from && !b->nextra) buf_puts(&note, "note: main() of the C files is not called: a program begins with init()\n");
    took("comparing");

    /* compile what is not there yet */
    ntodo = 0;
    for (int i = 0; i < b->nu; i++) {
        plan_unit(b, &b->u[i]);
        if (b->u[i].need_code || b->u[i].need_mem) todo[ntodo++] = i;
    }
    if (b->nextra && ntodo && todo[0] < own) {
        if (lock < 0) lock = one_at_a_time(b);
        ntodo = 0;
        for (int i = 0; i < b->nu; i++) {
            Unit *u = &b->u[i];
            u->need_code = u->need_code && (!file_exists(u->code_o) || (u->su && !file_exists(u->su)));
            u->need_mem = u->need_mem && !file_exists(u->mem_o);
            if (u->need_code || u->need_mem) todo[ntodo++] = i;
        }
    }
    took("planning");
    if (in_parallel(b, todo, ntodo, jobs, job_write)) { say_failures(b, b->nu); goto out; }
    took(xfmt("compiling %d", ntodo));
    if (lock >= 0) close(lock);
    lock = -1;

    /* and what the linker is given */
    char *s_path = xfmt("%s/stubs.s", b->tmp), *stubs_o = xfmt("%s/%s.stubs.o", b->cache, code), *s = stubs(b, code, from, was);
    if (b->nextra) stubs_o = xfmt("%s/%s.o", b->cache, hex(fnv1a(s, strlen(s), cc_id())));      /* most often it is there already */
    if (!b->nextra || !file_exists(stubs_o)) {
        const char *tmp_o = xfmt("%s/stubs.o", b->tmp);
        if (write_file(s_path, s, strlen(s)) || sh(xfmt("%s -c '%s' -o '%s' 2> '%s/0.err'", cc_name(), s_path, tmp_o, b->tmp)) || rename(tmp_o, stubs_o)) { say_failures(b, 1); goto out; }
    } else used(stubs_o);
    if (getenv("CBANG_KEEP_C")) rename(s_path, xfmt("%s/%s.stubs.s", b->cache, code));
    Buf l = { 0 };
    buf_puts(&l, "");
    for (int k = 0; k < b->nu; k++) {
        int i = (k + own) % b->nu;
        buf_printf(&l, "'%s'\n", b->u[i].code_o);
        used(b->u[i].code_o);
        if (b->u[i].su) used(b->u[i].su);
        if (b->u[i].mem_o) { buf_printf(&l, "'%s'\n", b->u[i].mem_o); used(b->u[i].mem_o); }
    }
    buf_printf(&l, "'%s'\n", stubs_o);
    if (was) for (int i = was->nlibs - 1; i >= 0; i--) buf_printf(&l, "'%s/%s.so'\n", root, was->libs[i]);
    const char *rsp = b->nextra ? xfmt("%s/%s.link", b->cache, process_name()) : xfmt("%s/%s.link", b->cache, code), *map = xfmt("%s/exports", b->cache);
    static const char exports[] = "{ global: cbang_module; cbang_*; cb_cfiles; cbs.*; cbv.*; local: *; };\n";
    static const char fewer[] = "{ global: cbang_module; cbang_*; cb_cfiles; local: *; };\n";
    if (b->nextra) map = xfmt("%s/exports.main", b->cache);
    const char *names = b->nextra ? fewer : exports;
    if (write_file(rsp, l.p, l.n) || write_file(map, names, strlen(names))) { diag(nowhere, "cannot write into %s", b->cache); goto out; }
    if (b->nextra) add_files(b);
    *link = xfmt(" '@%s'%s -Wl,-Bsymbolic,-z,defs,--version-script='%s',-soname,%s.so,-rpath,'$ORIGIN'%s", rsp, linker(), map, code, b->nextra ? ",-z,muldefs" : "");
    *notes = note.p;
    took("stubs");
    old_files(b->cache);
    bad = 0;
out:
    if (lock >= 0) close(lock);
    drop_dir(b->tmp);
    return bad;
}

int cfb_built(CfBuild *b, const char *bin, const char *code) {
    LProg *p = b->prog;
    const char *me = xstrdup(code);
    /* a library that brought nothing of its own to memory is not needed by later ones */
    int brings = !p->nlibs;
    for (int i = 0; i < p->nvars && !brings; i++) brings = p->vars[i]->define;
    for (int i = 0; i < p->nfuncs && !brings; i++) brings = p->funcs[i]->stub && !p->funcs[i]->old_stub;
    if (brings) {
        const char **libs = NULL;
        int n = 0;
        for (int i = 0; i < p->nlibs; i++) PUSH(libs, n, p->libs[i]);
        PUSH(libs, n, me);
        p->libs = libs;
        p->nlibs = n;
    }
    char *s = xfmt(STATE "%s", cl_save(p));
    if (write_file(xfmt("%s/%s.cstate", bin, code), s, strlen(s))) return -1;
    if (b->from) old_versions(bin, p, code, b->from);
    return 0;
}

#ifdef __linux__
long cfb_tls(const char *lib) {
    FILE *f = fopen(lib, "rb");
    Elf64_Ehdr h;
    long n = 0;
    if (!f) return 0;
    if (fread(&h, sizeof h, 1, f) == 1 && !fseek(f, (long)h.e_phoff, SEEK_SET))
        for (int i = 0; i < h.e_phnum; i++) {
            Elf64_Phdr p;
            if (fread(&p, sizeof p, 1, f) != 1) break;
            if (p.p_type == PT_TLS) n = (long)p.p_memsz;
        }
    fclose(f);
    return n;
}
#else
long cfb_tls(const char *lib) { (void)lib; return 0; }
#endif
#endif
