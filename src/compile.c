/* compile.c: source directory -> checked C -> shared library in binary/. */
#include "cbang.h"
#include "cfiles.h"
#include "cinc.h"
#include <dirent.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <errno.h>
#include <spawn.h>
#include <sys/wait.h>

extern const unsigned char cb_rt_h[], cb_scheduler[];
extern const unsigned int cb_rt_h_len;

/* The old holder may still be running an 8 MiB game thread. Never send
 * it a cached build that needs one of the new, larger stacks. */
static long stack_limit(int holder_level) {
    return holder_level && holder_level < CB_LARGE_STACK_LEVEL ? 6L << 20 : CB_THREAD_STACK - (4L << 20);
}

static char **files;
static int nfiles;
static CfBuild *cfiles;         /* the program's C files, or NULL */

static int cmp_str(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }

static void scan_dir(const char *dir, int depth) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char *path = xfmt("%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (strcmp(de->d_name, "assets") || depth) scan_dir(path, depth + 1); }
        else {
            size_t n = strlen(path);
            if (n > 6 && !strcmp(path + n - 6, ".cbang")) PUSH(files, nfiles, path);
        }
    }
    closedir(d);
}

/* the C compiler while it runs, so a holder closed during its first compile can stop it (holder.c);
 * with cb_cc_group set it runs in a process group of its own, which is then stopped whole */
volatile pid_t cb_cc_pid;
int cb_cc_group;

/* Runs the n commands at once, each with its errors in its own file. With
 * cb_cc_group set they share one process group, the first one's, which
 * cb_cc_pid names while they run. */
static int run_cc_all(char **cmds, char **errfiles, int n) {
    extern char **environ;
    pid_t *pids = xalloc(sizeof *pids * (size_t)n);
    pid_t group = 0;
    for (int i = 0; i < n; i++) {
        char *argv[] = { "sh", "-c", xfmt("%s 2> '%s'", cmds[i], errfiles[i]), NULL };
        for (int try = 0; try < 2 && !pids[i]; try++) {
            posix_spawnattr_t attr;
            posix_spawnattr_init(&attr);
            if (cb_cc_group) {
                posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
                posix_spawnattr_setpgroup(&attr, try ? 0 : group);   /* the first's group may already be gone */
            }
            if (posix_spawn(&pids[i], "/bin/sh", NULL, &attr, argv, environ)) pids[i] = 0;
            posix_spawnattr_destroy(&attr);
        }
        if (pids[i] && !group) {
            group = pids[i];
            __atomic_store_n(&cb_cc_pid, group, __ATOMIC_RELAXED);
        }
    }
    int bad = -1;
    for (int i = 0; i < n; i++) {
        int st = -1;
        if (pids[i]) while (waitpid(pids[i], &st, 0) < 0 && errno == EINTR) { }
        if (bad < 0 && !(pids[i] && WIFEXITED(st) && WEXITSTATUS(st) == 0)) bad = i;
    }
    __atomic_store_n(&cb_cc_pid, 0, __ATOMIC_RELAXED);
    free(pids);
    if (bad >= 0) {
        char *err = read_file(errfiles[bad], NULL);
        Loc none = { 0 };
        diag(none, "the C compiler rejected the generated code (this is a cbang bug):\n%s\n%.2000s", cmds[bad], err ? err : "");
        return -1;
    }
    return 0;
}

static int run_cc(const char *cmd, const char *errfile) {
    char *c = (char *)cmd, *e = (char *)errfile;
    return run_cc_all(&c, &e, 1);
}

static int run_cc_quiet(const char *cmd, const char *errfile, const char *outfile) {
    int st = system(xfmt("%s 2> '%s' > '%s'", cmd, errfile, outfile));
    return st == -1 || !WIFEXITED(st) || WEXITSTATUS(st) ? -1 : 0;
}

/* a program with C files may well name something that is nowhere: said once each, not as our bug */
static void say_link_errors(const char *errfile) {
    char *err = read_file(errfile, NULL);
    Loc none = { 0 };
    NameMap said = { 0 };
    int n = 0;
    static const char *marks[] = { "undefined reference to `", "undefined symbol: ", "multiple definition of `", "duplicate symbol: " };
    for (size_t k = 0; err && k < sizeof marks / sizeof *marks; k++)
        for (char *s = err; (s = strstr(s, marks[k])) && n < 12;) {
            s += strlen(marks[k]);
            char *name = xstrndup(s, strcspn(s, "'\n;"));
            if (nmap_get(&said, name)) continue;
            nmap_put(&said, name, name);
            diag(none, k < 2 ? "%s is used but is nowhere: not in the program, nor in a library it names with `link`" : "%s is there twice", !strncmp(name, "cbv..", 5) ? name + 5 : name);
            n++;
        }
    if (!n) diag(none, "the linker failed:\n%.2000s", err ? err : "");
}

/* A static library that a program with C files links would be in every
 * version of it anew, with memory of its own each time. The linker says what it took. */
static int say_static_libs(const char *trace) {
    char *s = read_file(trace, NULL);
    Loc none = { 0 };
    for (char *p = s; p && (p = strstr(p, ".a")); p += 2) {
        if (p[2] && !strchr("():\n ", p[2])) continue;
        char *b = p;
        while (b > s && !strchr("/(\n ", b[-1])) b--;
        char *name = xstrndup(b, (size_t)(p + 2 - b));
        if (strncmp(name, "lib", 3) || !strncmp(name, "libgcc", 6) || !strncmp(name, "libclang_rt", 11) || strstr(name, "_nonshared.a")) continue;
        char *from = b; /* libpthread.a and the like of a newer C library: an archive with nothing in it */
        while (from > s && !strchr("(\n ", from[-1])) from--;
        struct stat st;
        if (!stat(xstrndup(from, (size_t)(p + 2 - from)), &st) && st.st_size <= 8) continue;
        diag(none, "%s is a static library: every change of the running program would bring a copy of it with memory of its own; link a shared one (lib%.*s.so)", name, (int)(strlen(name) - 5), name + 3);
        return -1;
    }
    return 0;
}

/* How many pieces to compile at once: CBANG_JOBS, else one for each core,
 * none smaller than UNIT_MIN bytes of C, where starting another compiler costs
 * more than it saves. */
#define UNIT_MIN (256 * 1024)
static int cc_jobs(size_t *unit_min) {
    const char *env = getenv("CBANG_JOBS");
    long n = env && atol(env) > 0 ? atol(env) : sysconf(_SC_NPROCESSORS_ONLN);
    *unit_min = env && atol(env) > 0 ? 0 : UNIT_MIN;
    return n < 1 ? 1 : n > 64 ? 64 : (int)n;
}

/* The pieces of generated C (cb_emit_units): the head before the first mark,
 * and each piece after a mark. */
typedef struct { const char *p; size_t n; } Span;
static int split_units(const char *src, Span *head, Span **out) {
    size_t ml = strlen(CB_UNIT_MARK);
    const char *s = strstr(src, CB_UNIT_MARK);
    if (!s) return 0;
    head->p = src;
    head->n = (size_t)(s - src);
    Span *pcs = NULL;
    int n = 0;
    while (s) {
        const char *next = strstr(s + ml, CB_UNIT_MARK);
        Span sp = { s, next ? (size_t)(next - s) : strlen(s) };
        PUSH(pcs, n, sp);
        s = next;
    }
    *out = pcs;
    return n;
}

static const char *meta_get(const char *meta, const char *key, char *out, size_t n) {
    out[0] = 0;
    const char *p = meta;
    size_t klen = strlen(key);
    while (p && *p) {
        if (!strncmp(p, key, klen) && p[klen] == '=') {
            const char *v = p + klen + 1;
            size_t len = strcspn(v, "\n");
            if (len >= n) len = n - 1;
            memcpy(out, v, len);
            out[len] = 0;
            return out;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return NULL;
}

/* which kind of machine a built library is for: a program's directory may be copied to another */
static const char *platform(void) {
    static char name[160];
    struct utsname u;
    if (!name[0]) {
        if (uname(&u)) snprintf(name, sizeof name, "unknown");
        else snprintf(name, sizeof name, "%s-%s", u.sysname, u.machine);
    }
    return name;
}

static char *const *mains;      /* cb_compile_main */
static int nmains;
static const char *main_flags;

/* Might it include C headers, or define functions for C? What C files there are is then part of what it is. */
static int knows_c(const char *src) { return strstr(src, "include \"") != NULL || strstr(src, "export ") != NULL; }

static Program *load_program(const char *dir, const char *from_text, char **main_path, char **migrate_src, uint64_t *src_hash) {
    char *changeable = xfmt("%s/changeable", dir);
    Loc none = { 0 };
    files = NULL;
    nfiles = 0;
    scan_dir(changeable, 0);
    if (nfiles > 1) qsort(files, (size_t)nfiles, sizeof *files, cmp_str);
    *main_path = xfmt("%s/main.cbang", changeable);
    char *migrate_path = xfmt("%s/migrate.cbang", changeable);
    if (!file_exists(*main_path)) {
        diag(none, "%s is missing: every program needs a main.cbang that defines `void init()` and `void tick()`", *main_path);
        return NULL;
    }
    Program *p = xalloc(sizeof *p);
    uint64_t h = fnv1a(CB_VERSION, strlen(CB_VERSION), FNV_SEED);
    h = fnv1a(cb_rt_h, cb_rt_h_len, h);
    h = fnv1a(cb_scheduler, strlen((const char *)cb_scheduler), h);
    *migrate_src = NULL;
    int may = 0;
    for (int i = 0; i < nfiles; i++) {
        size_t len;
        char *src = read_file(files[i], &len);
        if (!src) { diag(none, "cannot read %s", files[i]); continue; }
        if (!strcmp(files[i], migrate_path)) { *migrate_src = src; continue; }
        const char *name = !strcmp(files[i], *main_path) ? *main_path : files[i];
        h = fnv1a(files[i] + strlen(changeable), strlen(files[i]) - strlen(changeable), h);
        h = fnv1a(src, len + 1, h);
        may |= knows_c(src);
        cb_parse(p, name, src);
    }
    if (p->use_scheduler) cb_parse(p, "(scheduler)", (const char *)cb_scheduler);
    cfiles = cfb_open(changeable, may || nmains);
    if (cfiles) h ^= cfb_hash(cfiles);
    if (cfiles && !cfb_units(cfiles) && !p->nincs && !nmains) cfiles = NULL;
    if (cfiles) p->uses_unsafe = 1;
    *src_hash = h;
    if (p->nmigrates || p->nrenames)
        diag(none, "put one-shot migrations in changeable/migrate.cbang");
    if (cb_nerrors) return NULL;

    if (from_text) {
        Program *old = xalloc(sizeof *old);
        old->is_old = 1;
        cb_parse(old, "(running program)", xstrdup(from_text));
        if (cb_nerrors) return NULL;
        p->old = p->running = old;
    }
    size_t unit_min;
    if (p->nincs && cinc_read(p, changeable, xfmt("%s/binary", dir), cfiles, cc_jobs(&unit_min))) return NULL;
    return p;
}

/* A fresh start's library, if it is already built, found without parsing or
 * checking anything. On a fresh start the code hash is the source hash: this
 * cbang's version, rt.h, and the name and bytes of every source file except
 * migrate.cbang, hashed exactly as load_program does. A library under that
 * hash is what cb_compile would return after checking the same bytes, so this
 * cannot give older code than the source. Returns 0 if found; the source's
 * hash is there either way. */
int cb_compile_cached(const char *dir, CompileResult *res) {
    memset(res, 0, sizeof *res);
    char *changeable = xfmt("%s/changeable", dir);
    char *main_path = xfmt("%s/main.cbang", changeable), *migrate_path = xfmt("%s/migrate.cbang", changeable);
    if (!file_exists(main_path)) return -1;
    files = NULL;
    nfiles = 0;
    scan_dir(changeable, 0);
    if (nfiles > 1) qsort(files, (size_t)nfiles, sizeof *files, cmp_str);
    uint64_t h = fnv1a(CB_VERSION, strlen(CB_VERSION), FNV_SEED);
    h = fnv1a(cb_rt_h, cb_rt_h_len, h);
    h = fnv1a(cb_scheduler, strlen((const char *)cb_scheduler), h);
    int may = 0;
    for (int i = 0; i < nfiles; i++) {
        if (!strcmp(files[i], migrate_path)) continue;
        size_t len;
        char *src = read_file(files[i], &len);
        if (!src) return -1;
        h = fnv1a(files[i] + strlen(changeable), strlen(files[i]) - strlen(changeable), h);
        h = fnv1a(src, len + 1, h);
        may |= knows_c(src);
        free(src);
    }
    cfiles = cfb_open(changeable, may);
    if (cfiles) h ^= cfb_hash(cfiles);
    char hash[17];
    hash_hex(h, hash);
    memcpy(res->source_hash, hash, 17);
    char *bin = xfmt("%s/binary", dir);
    char *meta = read_file(xfmt("%s/%s.meta", bin, hash), NULL);
    char schema[64], from[64], built_for[160], stack[64];
    if (!meta || !meta_get(meta, "platform", built_for, sizeof built_for) || strcmp(built_for, platform()) || !meta_get(meta, "schema", schema, sizeof schema) ||
        strlen(schema) != 16 || (meta_get(meta, "from", from, sizeof from) && from[0]))
        return -1;
    snprintf(res->lib_path, sizeof res->lib_path, "%s/%s.so", bin, hash);
    if (!file_exists(res->lib_path) || !file_exists(xfmt("%s/schema-%s.cbang", bin, schema))) return -1;
    memcpy(res->code_hash, hash, 17);
    memcpy(res->schema_hash, schema, 17);
    if (!meta_get(meta, "stack", stack, sizeof stack)) return -1;
    res->stack_bound = atol(stack);
    if (res->stack_bound < 0 || res->stack_bound > stack_limit(0)) return -1;
    if (meta_get(meta, "tls", stack, sizeof stack)) res->tls = atol(stack);
    res->has_c = strstr(meta, "\ncfiles=1\n") != NULL;
    res->cached = res->ok = 1;
    return 0;
}

int cb_compile_main(const char *dir, int n, char *const *of, const char *flags, CompileResult *res) {
    mains = of;
    nmains = n;
    main_flags = flags;
    int rc = cb_compile(dir, NULL, NULL, NULL, NULL, 0, res);
    const char *bin = xfmt("%s/binary", dir);
    unlink(xfmt("%s/%s.c", bin, res->code_hash));
    unlink(xfmt("%s/c/%s.stubs.o", bin, res->code_hash));
    unlink(xfmt("%s/c/%s.link", bin, res->code_hash));
    return rc;
}

int cb_compile(const char *dir, const char *from_code, const char *from_source, const char *from_schema, const char *from_text, int holder_level, CompileResult *res) {
    memset(res, 0, sizeof *res);
    diag_reset();
    Loc none = { 0 };
    char *main_path, *migrate_src;
    uint64_t h;
    if (!from_schema || !from_text) from_schema = from_text = NULL;
    Program *p = load_program(dir, from_text, &main_path, &migrate_src, &h);
    if (!p) return -1;

    /* The schema is needed before the migrate file can be judged, so check once
     * without it; if the layout changed, parse it and check again. */
    int with_migrate = 0;
    /* The game must also compile after the one-shot helpers disappear.
     * Defer comparison with the running schema to the second pass. */
    if (migrate_src) p->old = NULL;
    p->from_state = from_code ? xfmt("%s/binary/%s.cstate", dir, from_code) : NULL;
    cb_check(p, main_path);
    if (cb_nerrors) return -1;
    char *schema = cb_schema_text(p);
    char schema_hash[17] = "";
    if (schema) hash_hex(fnv1a(schema, strlen(schema), FNV_SEED), schema_hash);
    /* A migration is a part of the change also where the layout stays: what a value means may be all that
     * changes. Not if the program has this source already, as a copy that was changed before the others. */
    int changed = from_schema && schema && strcmp(schema_hash, from_schema);
    if (from_schema && schema && !changed && migrate_src && from_source) {
        char now[17];
        hash_hex(h, now);
        changed = strcmp(now, from_source) != 0;
    }
    if (changed && migrate_src) {
        diag_reset();
        p = load_program(dir, from_text, &main_path, &migrate_src, &h);
        if (!p || !migrate_src) { diag(none, "migration source changed during compilation; retry"); return -1; }
        int globals = p->nglobals, structs = p->nstructs, enums = p->nenums;
        cb_parse(p, xfmt("%s/changeable/migrate.cbang", dir), migrate_src);
        if (globals != p->nglobals || structs != p->nstructs || enums != p->nenums)
            diag(none, "migrate.cbang cannot add globals or types: it is removed after the swap");
        if (cb_nerrors) return -1;
        p->from_state = from_code ? xfmt("%s/binary/%s.cstate", dir, from_code) : NULL;
        cb_check(p, main_path);
        with_migrate = 1;
        if (!cb_nerrors) {
            schema = cb_schema_text(p);
            hash_hex(fnv1a(schema, strlen(schema), FNV_SEED), schema_hash);
        }
    }
    if (cb_nerrors) return -1;
    if (holder_level && p->floor_needed > holder_level) {
        diag(none, "%s needs a newer cbang than the one running this game, which was started before it existed. "
                   "Everything else can still be applied; use cbang upgrade with a compatible holder or restart the game", p->floor_needed_by);
        return -1;
    }
    if (!changed) p->old = NULL;    /* same layout: nothing to migrate */

    hash_hex(h, res->source_hash);
    if (p->own_layout) h = fnv1a(schema_hash, 16, h);       /* the same source with other places is other code */
    if (changed) {
        h = fnv1a(from_schema, strlen(from_schema), h);
        if (with_migrate) h = fnv1a(migrate_src, strlen(migrate_src) + 1, h);
    }
    /* what C files are built to depends on what the running program has in memory */
    if (cfiles && from_code) h = fnv1a(from_code, strlen(from_code), h);
    res->has_c = cfiles != NULL;
    if (nmains) { int me = (int)getpid(); h = fnv1a(&me, sizeof me, fnv1a(mains[0], strlen(mains[0]), h)); }      /* this run's alone */
    hash_hex(h, res->code_hash);
    strcpy(res->schema_hash, schema_hash);
    res->schema_changed = changed;
    res->used_migrate = with_migrate && (p->nmigrates || p->nrenames);
    res->same_layout = changed && !strcmp(schema_hash, from_schema);
    res->migration_v2 = p->migration_v2;

    if (cfiles && from_code && from_source && !strcmp(from_source, res->source_hash)) {       /* it runs already */
        res->cached = res->ok = 1;
        return 0;
    }

    char *bin = xfmt("%s/binary", dir);
    mkdir(bin, 0755);
    snprintf(res->lib_path, sizeof res->lib_path, "%s/%s.so", bin, res->code_hash);
    char *meta_path = xfmt("%s/%s.meta", bin, res->code_hash);
    char *schema_path = xfmt("%s/schema-%s.cbang", bin, schema_hash);
    if (!file_exists(schema_path)) write_file(schema_path, schema, strlen(schema));

    if (file_exists(res->lib_path) && file_exists(meta_path) && (!cfiles || file_exists(xfmt("%s/%s.cstate", bin, res->code_hash)))) {
        char *meta = read_file(meta_path, NULL);
        char tmp[64], built_for[160];
        /* a library built on another kind of machine is built again here */
        if (meta && meta_get(meta, "platform", built_for, sizeof built_for) && !strcmp(built_for, platform())) {
            if (meta_get(meta, "stack", tmp, sizeof tmp)) {
                res->stack_bound = atol(tmp);
                if (res->stack_bound >= 0 && res->stack_bound <= stack_limit(holder_level)) {
                    if (meta_get(meta, "tls", tmp, sizeof tmp)) res->tls = atol(tmp);
                    res->cached = res->ok = 1;
                    return 0;
                }
            }
        }
    }

    size_t unit_min;
    int jobs = cc_jobs(&unit_min), retry_whole;
    char *c_link = "", *notes = NULL;
    /* Compiled in pieces, a function inlined in one file can be left out of line
     * (it is called from another piece), and the stack bound counts its frame
     * again; in a recursion, times its depth limit (AnyCraft, Nov 2026, Apple
     * clang: 4.6 MB in one file, 5.7 MB in pieces, 10.7 MB with a variant). A
     * build in pieces over the limit is made again in one file, as cbang
     * always built, so what built before still builds. */
again:
    retry_whole = 0;
    cb_prove(p);
    char *c_src = cb_emit_units(p, res->code_hash, res->source_hash, schema_hash, changed ? from_schema : "", jobs, unit_min);
    if (cfiles && !*c_link) {
        for (int i = 0; i < p->nincs; i++) if (p->incs[i]->text.n && cfb_add(cfiles, p->incs[i]->path, p->incs[i]->text.p, (Loc){ p->incs[i]->file, 1, 1 })) return -1;
        for (int i = 0; i < nfiles; i++) cfb_cbang(cfiles, files[i] + strlen(dir) + strlen("/changeable/"));
        for (int i = 0; i < p->state->nfields; i++) {
            const Field *f = p->state->fields[i];
            if (f->loc.file && strstr(f->loc.file, "/changeable/")) cfb_global(cfiles, f->loc.file + strlen(dir) + strlen("/changeable/"), cinc_short(f->name), f->type, i);
        }
        for (int i = 0; i < p->ctags.cap; i++) if (p->ctags.keys[i]) cfb_ours(cfiles, p->ctags.vals[i]);
        for (int i = 0; i < nmains; i++) cfb_main(cfiles, mains[i], main_flags);
        if (cb_nerrors || cfb_build(cfiles, bin, res->code_hash, from_code, jobs, &c_link, &notes)) return -1;
        if (notes && *notes) res->notes = notes;
    }
    /* the compiler's own files are this process's: two builds of one version at once (a start and
     * `cbang build`) each make their own, and the library is moved into place whole */
    int me = (int)getpid();
    char *c_path = xfmt("%s/%s.c", bin, res->code_hash);
    char *err_path = xfmt("%s/%s.%d.err", bin, res->code_hash, me);
    char *tmp_lib = xfmt("%s/%s.so.tmp%d", bin, res->code_hash, me);
    char *rt_path = xfmt("%s/rt.h", bin);
    if (write_file(c_path, c_src, strlen(c_src)) || write_file(rt_path, (const char *)cb_rt_h, cb_rt_h_len)) {
        diag(none, "cannot write into %s", bin);
        return -1;
    }
    const char *cc = getenv("CBANG_CC");
    if (!cc) cc = "cc";

    /* The whole file is kept as the program's C; what is compiled is that file
     * cut into one piece for each core, compiled at once (a large game is
     * hundreds of thousands of lines, a minute for one compiler). */
    Span head, *pcs = NULL;
    int nunits = split_units(c_src, &head, &pcs);
    if (nunits < 2) nunits = 0;     /* one piece: the whole file is compiled as it is */
    char *head_path = xfmt("%s/%s.%d.h", bin, res->code_hash, me);
    char **unit_c = xalloc(sizeof(char *) * (size_t)(nunits + 1)), **unit_o = xalloc(sizeof(char *) * (size_t)(nunits + 1));
    char **unit_su = xalloc(sizeof(char *) * (size_t)(nunits + 1)), **unit_err = xalloc(sizeof(char *) * (size_t)(nunits + 1));
    char **cmds = xalloc(sizeof(char *) * (size_t)(nunits + 1));
    int nobj = nunits ? nunits : 1, bad = 0;
    if (nunits && write_file(head_path, head.p, head.n)) bad = 1;
    for (int k = 0; k < nobj && !bad; k++) {
        if (nunits) {
            unit_c[k] = xfmt("%s/%s.%d.u%d.c", bin, res->code_hash, me, k);
            Buf u = { 0 };
            buf_printf(&u, "#include \"%s.%d.h\"\n", res->code_hash, me);
            buf_putn(&u, pcs[k].p, pcs[k].n);
            if (write_file(unit_c[k], u.p, u.n)) bad = 1;
            free(u.p);
        } else unit_c[k] = c_path;
        unit_o[k] = xfmt("%s/%s.%d.u%d.o", bin, res->code_hash, me, k);
        unit_su[k] = xfmt("%s/%s.%d.u%d.su", bin, res->code_hash, me, k);
        unit_err[k] = xfmt("%s/%s.%d.u%d.err", bin, res->code_hash, me, k);
        cmds[k] = xfmt("%s -std=gnu11 -O2 -falign-functions=64 -fPIC -fwrapv -fno-strict-aliasing -fno-math-errno -w -fstack-usage -c '%s' -o '%s'", cc, unit_c[k], unit_o[k]);
    }
    if (bad) diag(none, "cannot write into %s", bin);
    if (!bad) bad = run_cc_all(cmds, unit_err, nobj);
    if (!bad) {
        Buf objs = { 0 };
        buf_puts(&objs, "");
        for (int k = 0; k < nobj; k++) buf_printf(&objs, " '%s'", unit_o[k]);
        for (int k = 0; k < p->nlinks; k++) buf_printf(&objs, " -l%s", p->links[k]);
        if (cfiles) {
            const char *own = getenv("CBANG_LDFLAGS");      /* where this machine has its libraries */
            const char *trace = xfmt("%s.trace", err_path);
            bad = run_cc_quiet(xfmt("%s -shared -Wl,-t -o '%s'%s %s%s -lm -lpthread", cc, tmp_lib, c_link, own ? own : "", objs.p), err_path, trace);
            if (bad) say_link_errors(err_path);
            else bad = say_static_libs(trace);
            unlink(trace);
        } else bad = run_cc(xfmt("%s -shared -o '%s'%s -lm", cc, tmp_lib, objs.p), err_path);
        free(objs.p);
    }
    if (!bad) {
        Buf su = { 0 };
        int have_su = 1;
        buf_puts(&su, "");
        for (int k = 0; k < nobj && have_su; k++) {
            char *one = read_file(unit_su[k], NULL);
            if (one) buf_puts(&su, one);
            else have_su = 0;
            free(one);
        }
        if (cfiles) buf_puts(&su, cfb_stack(cfiles));
        res->stack_bound = have_su ? cb_stack_bound(p, su.p) : -1;
        free(su.p);
        if (nunits && (!have_su || !su.n)) {
            /* Clang can eliminate a whole split unit and omit its .su.
             * Retry as one unit and require a complete report there. */
            retry_whole = 1;
            bad = 1;
        } else if (!have_su || !su.n) {
            diag(none, "the C compiler did not report stack usage; cannot check this build");
            bad = 1;
        } else if (res->stack_bound > stack_limit(holder_level) && nunits) {
            retry_whole = 1;
            bad = 1;
        } else if (res->stack_bound > stack_limit(holder_level)) {
            diag(none, "this program can need up to %ld KB of stack, more than the %ld KB available: lower a `depth(...)` limit or move large locals into globals or pooled structs",
                 res->stack_bound / 1024, stack_limit(holder_level) / 1024);
            bad = 1;
        } else if (rename(tmp_lib, res->lib_path)) {
            diag(none, "cannot write %s", res->lib_path);
            bad = 1;
        }
    }
    for (int k = 0; k < nobj; k++) {
        if (nunits && unit_c[k]) unlink(unit_c[k]);
        if (unit_o[k]) { unlink(unit_o[k]); unlink(unit_su[k]); unlink(unit_err[k]); }
    }
    if (nunits) unlink(head_path);
    unlink(err_path);
    unlink(tmp_lib);
    if (retry_whole && jobs > 1) {
        jobs = 1;
        goto again;
    }
    if (bad) return -1;
    char *of_c = "";
    if (cfiles) {
        res->tls = cfb_tls(res->lib_path);
        of_c = xfmt("cfiles=1\ntls=%ld\n", res->tls);
        if (nmains) { res->has_c = res->ok = 1; return 0; }
        if (cfb_built(cfiles, bin, res->code_hash)) { diag(none, "cannot write into %s", bin); return -1; }
    }
    char *meta = xfmt("schema=%s\nfrom=%s\nstack=%ld\nplatform=%s\n%s%s", schema_hash, changed ? from_schema : "", res->stack_bound, platform(), p->uses_unsafe ? "unsafe=1\n" : "", of_c);
    write_file(meta_path, meta, strlen(meta));
    res->ok = 1;
    return 0;
}

char *cb_emit_only(const char *dir) {
    diag_reset();
    char *main_path, *migrate_src;
    uint64_t h;
    Program *p = load_program(dir, NULL, &main_path, &migrate_src, &h);
    if (!p) return NULL;
    cb_check(p, main_path);
    if (cb_nerrors) return NULL;
    cb_prove(p);
    return cb_emit(p, "debug", "debug", "debug", "");
}
