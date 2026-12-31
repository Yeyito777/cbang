/* compile.c: source directory -> checked C -> shared library in binary/. */
#include "cbang.h"
#include "cfiles.h"
#include "cccache.h"
#include "cinc.h"
#include <ctype.h>
#include <errno.h>
#ifdef _WIN32
#include "winspawn.h"
#define unlink cb_unlink
#define rename cb_rename
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <spawn.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/wait.h>
#endif

extern const unsigned char cb_rt_h[], cb_rt_win_h[], cb_scheduler[];
extern const unsigned int cb_rt_h_len;

/* A release made by build-windows has one entry point: binary/windows.txt
 * names both halves of the version. It is published after the DLL and assets. */
static int packaging;
int cb_target_windows(void) {
#ifdef _WIN32
    return 1;
#else
    return packaging;
#endif
}

int cb_build_windows(const char *dir) {
    CompileResult res;
    char assets[17];
#ifndef _WIN32
    /* Avoid a leading '-' or '@' being interpreted by GCC. */
    const char *abs = realpath(dir, NULL);
    if (!abs) {
        diag_reset();
        diag((Loc){ 0 }, "cannot find %s", dir);
        return -1;
    }
    dir = abs;
#endif
    packaging = 1;
    int rc = cb_compile(dir, NULL, NULL, NULL, NULL, 0, &res);
    packaging = 0;
    if (rc || cb_snapshot_assets(dir, assets)) return -1;
    char *path = xfmt("%s/binary/windows.txt", dir);
    char *version = xfmt("%s %s\n", res.code_hash, assets);
    if (write_file(path, version, strlen(version))) {
        diag((Loc){ 0 }, "cannot write %s", path);
        return -1;
    }
    return 0;
}

/* The old holder may still be running an 8 MiB game thread. Never send
 * it a cached build that needs one of the new, larger stacks. */
static long stack_limit(int holder_level) {
    return holder_level && holder_level < CB_LARGE_STACK_LEVEL ? 6L << 20 : CB_THREAD_STACK - (4L << 20);
}

static char **files;
static int nfiles;
static const char *unsupported_c;
static CfBuild *cfiles;         /* the program's C files, or NULL */

static int cmp_str(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }

static void scan_dir(const char *dir, int depth) {
    if (!depth) unsupported_c = NULL;
#ifdef _WIN32
    CbDir *d = cb_opendir(dir);
    if (!d) { diag((Loc){ 0 }, "cannot read source directory %s", dir); return; }
    const char *name;
    while ((name = cb_readdir(d))) {
        if (name[0] == '.' || cb_dir_islink(d)) continue;
        char *path = xfmt("%s/%s", dir, name);
        int directory = cb_dir_isdir(d);
#else
    DIR *d = opendir(dir);
    if (!d) { diag((Loc){ 0 }, "cannot read source directory %s: %s", dir, strerror(errno)); return; }
    struct dirent *de;
    /* A partial scan looks like a deletion, which would drop live state. */
    for (;;) {
        errno = 0;
        de = readdir(d);
        if (!de) break;
        if (de->d_name[0] == '.') continue;
        char *path = xfmt("%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st)) { diag((Loc){ 0 }, "cannot inspect %s: %s", path, strerror(errno)); continue; }
        const char *name = de->d_name;
        int directory = S_ISDIR(st.st_mode);
#endif
        if (directory) { if (strcmp(name, "assets") || depth) scan_dir(path, depth + 1); }
        else {
            size_t n = strlen(path);
            if (cb_target_windows() && n > 2 && !strcmp(path + n - 2, ".c")) unsupported_c = path;
            if (n > 6 && !strcmp(path + n - 6, ".cbang")) PUSH(files, nfiles, path);
        }
    }
    if (errno) diag((Loc){ 0 }, "cannot finish reading source directory %s", dir);
#ifdef _WIN32
    cb_closedir(d);
#else
    closedir(d);
#endif
}

/* the C compiler while it runs, so a holder closed during its first compile can stop it (holder.c);
 * with cb_cc_group set it runs in a process group of its own, which is then stopped whole */
volatile pid_t cb_cc_pid;
int cb_cc_group;

/* One file for the C compiler. */
typedef struct {
    Buf text;                   /* what to compile: written to `c` when it is; empty if `c` is there already */
    char *c, *o, *su, *err;     /* its files; c is not deleted if there is no text */
    char *cached_su;            /* a hit needs only its object on disk; check its stack report in memory */
    char *cmd;
    const char **argv;          /* MinGW, native or cross: no shell */
    char key[65];               /* its place among what was compiled before (cccache.c); "" for none */
    enum { CC_WAITS, CC_RUNS, CC_DONE, CC_FAILED } state;
#ifdef _WIN32
    HANDLE process;
#else
    pid_t pid;
#endif
    int slot;
    int retried;              /* a late cache hit can still have files from the killed attempt */
} CcJob;

/* MinGW tools do not all read Unicode paths. On Windows run them inside
 * binary/ with only the generated ASCII file names. On a cross build they
 * take the usual paths. */
static const char *cc_path(const char *path) {
#ifdef _WIN32
    return strrchr(path, '/') + 1;
#else
    return path;
#endif
}

static void mingw_args(CcJob *job, const char *cc, const char *flags, const char *input, const char *output) {
    int n = 0;
    PUSH(job->argv, n, cc);
    char *save;
    for (char *s = strtok_r(xstrdup(flags), " ", &save); s; s = strtok_r(NULL, " ", &save)) PUSH(job->argv, n, s);
    PUSH(job->argv, n, input);
    PUSH(job->argv, n, "-o");
    PUSH(job->argv, n, cc_path(output));
    PUSH(job->argv, n, NULL);
    job->cmd = xfmt("%s %s %s -o %s", cc, flags, input, cc_path(output));
}

#ifdef _WIN32
/* Use PATH explicitly: the program directory must not select gcc.exe. The
 * override names an executable, so even a path with spaces needs no quotes. */
static char *windows_cc(void) {
    const wchar_t *name = _wgetenv(L"CBANG_CC"), *path = _wgetenv(L"PATH");
    if (!name || !*name) name = L"gcc.exe";
    if (wcspbrk(name, L"\\/:")) {
        char *file = cb_utf8(name);
        char *cc = file ? cb_abspath(file) : NULL;
        free(file);
        return cc;
    }
    if (!path || !*path) return NULL;
    DWORD cap = SearchPathW(path, name, L".exe", 0, NULL, NULL);
    if (!cap) return NULL;
    wchar_t *found = xalloc(cap * sizeof *found);
    DWORD n = SearchPathW(path, name, L".exe", cap, found, NULL);
    char *cc = n && n < cap ? cb_utf8(found) : NULL;
    free(found);
    return cc;
}

/* Even with a long-path-aware manifest a child process cannot always
 * start in a long current directory. Stage just the compiler's own files
 * under TEMP then, leaving publication to write_file on the original drive. */
static const char *cc_directory(const char *bin, const char *me) {
    char *full = cb_abspath(bin);
    if (!full) return NULL;
    int fits = strlen(full) + 64 < MAX_PATH;   /* room for a generated file name */
    free(full);
    if (fits) return bin;
    wchar_t path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n >= MAX_PATH) return NULL;
    char *temp = cb_utf8(path);
    if (!temp) return NULL;
    char *dir = xfmt("%scbang-%s", temp, me);
    free(temp);
    return cb_mkdir(dir) ? NULL : dir;
}

static int publish_dll(const char *dest, const char *from) {
    size_t n;
    char *bytes = read_file(from, &n);
    int rc = bytes && n ? write_file(dest, bytes, n) : -1;
    free(bytes);
    return rc;
}

typedef struct { HANDLE job; char *cwd; } CcGroup;

static void begin_cc(CcJob *job, CcGroup *group) {
    job->state = CC_FAILED;
    if (job->text.n && write_file(job->c, job->text.p, job->text.n)) return;
    wchar_t *path = cb_wpath(job->err);
    if (!path) return;
    HANDLE err = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    free(path);
    if (err == INVALID_HANDLE_VALUE) return;
    job->process = cb_spawn(job->argv[0], job->argv, group->cwd, NULL, err, group->job);
    CloseHandle(err);
    if (job->process) job->state = CC_RUNS;
}
#else
/* With cb_cc_group set, all that run at one time share a process group, the
 * first one's, which cb_cc_pid names while they run. */
static pid_t start_cc(const CcJob *job, pid_t *group) {
    extern char **environ;
    if (job->argv) {
        posix_spawn_file_actions_t io;
        pid_t pid;
        if (posix_spawn_file_actions_init(&io)) return 0;
        int failed = posix_spawn_file_actions_addopen(&io, STDERR_FILENO, job->err, O_WRONLY | O_CREAT | O_TRUNC, 0600)
                  || posix_spawnp(&pid, job->argv[0], &io, NULL, (char *const *)job->argv, environ);
        posix_spawn_file_actions_destroy(&io);
        return failed ? 0 : pid;
    }
    char *argv[] = { "sh", "-c", xfmt("%s 2> '%s'", job->cmd, job->err), NULL };
    pid_t pid = 0;
    for (int try = 0; try < 2 && !pid; try++) {
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        if (cb_cc_group) {
            posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
            posix_spawnattr_setpgroup(&attr, try ? 0 : *group);   /* the first's group may already be gone */
        }
        if (posix_spawn(&pid, "/bin/sh", NULL, &attr, argv, environ)) pid = 0;
        posix_spawnattr_destroy(&attr);
    }
    if (pid && !*group) {
        *group = pid;
        __atomic_store_n(&cb_cc_pid, pid, __ATOMIC_RELAXED);
    }
    return pid;
}

/* Is it compiled already? Else starts it, unless another process is compiling the same just now. */
static void begin_cc(CcJob *job, pid_t *group) {
    if (job->key[0]) {
        if ((job->cached_su = cb_cache_get(job->key, job->o))) { job->state = CC_DONE; return; }
        if (cb_cache_lock(job->key)) return;
        if ((job->cached_su = cb_cache_get(job->key, job->o))) { cb_cache_unlock(job->key); job->state = CC_DONE; return; }
    }
    if (job->o && (job->slot = cb_cache_slot()) < 0) {
        if (job->key[0]) cb_cache_unlock(job->key);
        return;
    }
    job->state = CC_RUNS;
    job->pid = 0;
    if (!job->text.n || !write_file(job->c, job->text.p, job->text.n)) job->pid = start_cc(job, group);
    if (!job->pid) { cb_cache_release(job->slot); job->state = CC_FAILED; if (job->key[0]) cb_cache_unlock(job->key); }
}

#endif

#ifdef __linux__
static int memory_value(const char *dir, const char *file, unsigned long long *out) {
    char path[4160];
    snprintf(path, sizeof path, "/sys/fs/cgroup%s/memory.%s", dir, file);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = fscanf(f, "%llu", out) == 1;  /* "max" means no limit */
    fclose(f);
    return ok;
}

/* memory.current charges cached files too. The kernel can reclaim both
 * file lists when compiler processes need those pages. */
static unsigned long long memory_cache(const char *dir) {
    char path[4160], line[256];
    snprintf(path, sizeof path, "/sys/fs/cgroup%s/memory.stat", dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    unsigned long long bytes, cached = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "inactive_file %llu", &bytes) == 1 ||
            sscanf(line, "active_file %llu", &bytes) == 1) cached += bytes;
    }
    fclose(f);
    return cached;
}

/* The host can have plenty of room while this build is in a smaller
 * cgroup. Check its ancestors too (a slice may have the limit). */
static uint64_t memory_room(void) {
    unsigned long long kb, limit, used;
    uint64_t room = UINT64_MAX;
    char line[4096];
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        while (fgets(line, sizeof line, fp))
            if (sscanf(line, "MemAvailable: %llu", &kb) == 1) { room = kb * 1024; break; }
        fclose(fp);
    }
    fp = fopen("/proc/self/cgroup", "r");
    if (!fp) return room;
    while (fgets(line, sizeof line, fp)) {
        if (strncmp(line, "0::/", 4) || !strchr(line, '\n')) continue;
        line[strcspn(line, "\n")] = 0;
        char *dir = line + 3;
        if (strstr(dir, "/..")) break;
        while (*dir) {
            if (memory_value(dir, "max", &limit) && memory_value(dir, "current", &used)) {
                unsigned long long cache = memory_cache(dir);
                used = used > cache ? used - cache : 0;
                uint64_t left = used < limit ? limit - used : 0;
                if (left < room) room = left;
            }
            *strrchr(dir, '/') = 0;
        }
        break;
    }
    fclose(fp);
    return room;
}

/* The shell can report 128 + SIGKILL, or GCC can survive its own
 * compiler child and return an ordinary error with the cause on stderr. */
static int cc_killed(int st, const char *path) {
    if (WIFSIGNALED(st)) return WTERMSIG(st) == SIGKILL;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 128 + SIGKILL) return 1;
    char *err = read_file(path, NULL);
    int killed = err && (strstr(err, "fatal error: Killed signal terminated program") ||
                         strstr(err, "unable to execute command: Killed"));
    free(err);
    return killed;
}
#endif

/* Compiles all that is not compiled yet, `most` at once. */
static int run_cc_jobs(CcJob *jobs, int n, int most, const char *bin, int optional) {
#ifdef _WIN32
    CcGroup group = { cb_job(), cb_abspath(bin) };
    if (!group.job || !group.cwd) {
        if (group.job) CloseHandle(group.job);
        diag((Loc){ 0 }, "cannot start a Windows compiler job");
        return -1;
    }
#else
    (void)bin;
    pid_t group = 0;
#endif
    int running = 0, failed = -1, killed = -1;
    for (;;) {
        int waiting = 0, news = 0, full = 0;
        for (int i = 0; i < n; i++) {
            CcJob *job = &jobs[i];
            if (job->state == CC_WAITS && failed < 0 && !full && running < most) {
                job->slot = 0;
                begin_cc(job, &group);
                full = job->slot < 0;
                if (job->state == CC_RUNS) running++;
                if (job->state != CC_WAITS) news = 1;
            } else if (job->state == CC_RUNS) {
#ifdef _WIN32
                DWORD status = 0, ready = WaitForSingleObject(job->process, 0);
                if (ready == WAIT_TIMEOUT) continue;
                job->state = !ready && GetExitCodeProcess(job->process, &status) && !status ? CC_DONE : CC_FAILED;
                CloseHandle(job->process);
                running--;
                news = 1;
#else
                int st = -1;
                pid_t r = waitpid(job->pid, &st, WNOHANG);
                if (!r || (r < 0 && errno == EINTR)) continue;
                news = 1;
                cb_cache_release(job->slot);
                job->state = r > 0 && WIFEXITED(st) && !WEXITSTATUS(st) ? CC_DONE : CC_FAILED;
                if (job->key[0]) {
                    if (job->state == CC_DONE) cb_cache_put(job->key, job->o, job->su);
                    cb_cache_unlock(job->key);
                }
#ifdef __linux__
                if (r > 0 && job->state == CC_FAILED && !job->argv && job->o && cc_killed(st, job->err)) {
                    if (!job->retried) {
                        job->retried = 1;
                        job->state = CC_WAITS;
                        most = 1;  /* drain the others, then retry alone */
                    } else if (failed < 0) killed = i;
                }
#endif
                if (!--running) {       /* the group ends with its last process */
                    group = 0;
                    __atomic_store_n(&cb_cc_pid, 0, __ATOMIC_RELAXED);
                }
#endif
            }
            if (job->state == CC_FAILED && failed < 0) failed = i;
            if (job->state == CC_WAITS) waiting++;
        }
        if (!running && (!waiting || failed >= 0)) break;
#ifdef _WIN32
        if (!news) {
            HANDLE wait[64];
            int count = 0;
            for (int i = 0; i < n; i++) if (jobs[i].state == CC_RUNS) wait[count++] = jobs[i].process;
            WaitForMultipleObjects((DWORD)count, wait, FALSE, INFINITE);
        }
#else
        if (!news) usleep(running ? 3000 : 30000);
#endif
    }
#ifdef _WIN32
    CloseHandle(group.job);
    free(group.cwd);
#endif
    if (failed >= 0) {
        if (optional && failed != killed) return -1;
        char *err = read_file(jobs[failed].err, NULL);
        Loc none = { 0 };
        if (failed == killed) {
            diag(none, "the C compiler was killed twice, likely out of memory. Free some memory and try again.\n%.2000s", err ? err : "");
            return -CB_CC_KILLED;
        }
        if (jobs[failed].argv) {
            diag(none, "Windows C compiler failed: %s\n%.2000s", jobs[failed].cmd,
                 err && *err ? err : "check that x86-64 MinGW-w64 GCC is installed and on PATH");
            return -1;
        }
        diag(none, "the C compiler rejected the generated code (this is a cbang bug):\n%s\n%.2000s", jobs[failed].cmd, err ? err : "");
        return -1;
    }
    return 0;
}

#ifndef _WIN32
/* Starting many compilers cold, parse rt.h once. The extra compiler
 * runs before the others, so it needs several misses per worker to pay
 * for itself. A wrapper may compile elsewhere without the local files. */
static int want_header(const char *cc, CcJob *jobs, int n, int workers) {
    const char *name = strrchr(cc, '/');
    name = name ? name + 1 : cc;
    if (strcmp(name, "cc") && strcmp(name, "gcc") && strcmp(name, "clang")) return 0;
    int need = 8 * workers;
    if (need < 16) need = 16;
    for (int k = 0; k <= n - need; k++)
        if (cb_cache_missing(jobs[k].key) && !--need) return 1;
    return 0;
}

/* -include reads the very same guarded header as the first line of
 * every light piece. Only this build sees its .gch, even if it stops
 * part way through. The compiler, flags and rt.h are in the object key.
 * A compiler that cannot make or use the header gets ordinary commands. */
static int with_header(CcJob *jobs, int n, int workers, const char *cc, const char *flags,
                       char *header, char *err) {
    char *gch = xfmt("%s.gch", header);
    CcJob pch = { .c = header, .o = gch, .err = err, .text = { .p = (char *)cb_rt_h, .n = cb_rt_h_len },
                  .cmd = xfmt("%s%s -c -x c-header '%s' -o '%s'", cc, flags, header, gch) };
    int rc = run_cc_jobs(&pch, 1, 1, NULL, 1);
    if (pch.retried) workers = 1;
    if (!rc) {
        for (int k = 0; k < n; k++)
            jobs[k].cmd = xfmt("%s%s -include '%s' -c '%s' -o '%s'", cc, flags, header, jobs[k].c, jobs[k].o);
        rc = run_cc_jobs(jobs, n, workers, NULL, 1);
        if (rc == -1) for (int k = 0; k < n; k++) {
            CcJob *u = &jobs[k];
            if (u->retried) workers = 1;
            if (u->state == CC_DONE) continue;
            /* The retry may hit the cache and never write its own C file. */
            if (u->state == CC_FAILED) { unlink(u->c); unlink(u->o); unlink(u->su); unlink(u->err); }
            u->state = CC_WAITS;
            u->pid = 0;
            u->cmd = xfmt("%s%s -c '%s' -o '%s'", cc, flags, u->c, u->o);
        }
    }
    unlink(gch);
    unlink(xfmt("%s.su", header));     /* GCC writes an empty report for the header. */
    /* An unsupported header can fall back. A second kill must reach the caller. */
    return rc == -1 ? run_cc_jobs(jobs, n, workers, NULL, 0) : rc;
}

static int link_generated(const char *cc, const char *output, const char *objects, char *errfile, int large_light) {
    char *args = xfmt(" -shared -o '%s'%s -lm", output, objects);
#ifdef __linux__
    /* Linking hundreds of cached objects can take longer than compiling
     * the edit. Try the same lld as for C files, on one core. Leave explicit
     * compilers and wrappers alone. Older drivers may not support it. */
    if (large_light && !getenv("CBANG_CC") && !strcmp(cc, "cc")) {
        const char *lld = cfb_lld();
        if (*lld) {
            CcJob fast = { .cmd = xfmt("%s%s -Wl,--threads=1%s", cc, lld, args), .err = errfile };
            if (!run_cc_jobs(&fast, 1, 1, NULL, 1)) return 0;
            unlink(output);
        }
    }
#else
    (void)large_light;
#endif
    CcJob job = { .cmd = xfmt("%s%s", cc, args), .err = errfile };
    return run_cc_jobs(&job, 1, 1, NULL, 0);
}

static int run_cc_quiet(const char *cmd, const char *errfile, const char *outfile) {
    int st = system(xfmt("%s 2> '%s' > '%s'", cmd, errfile, outfile));
    return st == -1 || !WIFEXITED(st) || WEXITSTATUS(st) ? -1 : 0;
}

/* a program with C files may well name something that is nowhere: said once each, not as our bug */
static void say_link_errors(const Program *p, const char *errfile) {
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
            const Func *here = NULL;
            for (int i = 0; i < p->nfuncs; i++) if (p->funcs[i]->is_export && !p->funcs[i]->c && !strcmp(cinc_short(p->funcs[i]->name), name)) here = p->funcs[i];
            if (k < 2 && here) diag(here->loc, "%s is used in another file, which needs a declaration of it in a header that this file includes: without one it is this file's own, as a static is in C", name);
            else diag(none, k < 2 ? "%s is used but is nowhere: not in the program, nor in a library it names with `link`" : "%s is there twice", !strncmp(name, "cbv..", 5) ? name + 5 : name);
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

#endif

/* How many pieces to compile at once: CBANG_JOBS, else one for each core,
 * with a target of at least UNIT_MIN bytes of C per piece. cb_emit_units
 * can split further when there is enough work and many cores to spare. */
#define UNIT_MIN (256 * 1024)
static int cc_jobs(size_t *unit_min) {
    const char *env = getenv("CBANG_JOBS");
    long n = env ? atol(env) : 0;
#ifdef _WIN32
    if (n < 1) n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    if (n < 1) n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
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

/* CBANG_LIGHT=1: a build for a program that is changed and tried over and over.
 * Its C is in many small pieces that name only what they use (cb_emit_light),
 * so that most are found compiled already, and is compiled with -O1. It does
 * the same as any build, more slowly, and has a hash of its own. */
int cb_light_build(void) {
    const char *env = getenv("CBANG_LIGHT");
    return env && *env && strcmp(env, "0");
}
/* What CBANG_PROVE makes is other code too (prove.c), and must not find the usual build, nor leave its own for it */
static uint64_t build_kind(uint64_t h) {
    const char *prove = getenv("CBANG_PROVE");
    if (cb_target_windows()) h = fnv1a("win64", 5, h);
    if (cb_light_build()) h = fnv1a("light", 5, h);
    return prove && *prove && strcmp(prove, "say") ? fnv1a(prove, strlen(prove), h) : h;
}

static const char *suffix(void) { return cb_target_windows() ? ".dll" : ".so"; }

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
#ifndef _WIN32
    if (cb_target_windows()) return "Windows-x86_64";
    static char name[160];
    struct utsname u;
    if (!name[0]) {
        if (uname(&u)) snprintf(name, sizeof name, "unknown");
        else snprintf(name, sizeof name, "%s-%s", u.sysname, u.machine);
    }
    return name;
#else
    return "Windows-x86_64";
#endif
}

static char *const *mains;      /* cb_compile_main */
static int nmains;
static const char *main_flags;

/* The cached start and the compiler must both count C headers even without
 * a .c file. A comment can separate tokens just as whitespace can. */
static int knows_c(const char *src) {
    for (const char *p = src; (p = strstr(p, "include")); ) {
        p += 7;
        while (isspace((unsigned char)*p)) p++;
        if (*p == '"' || *p == '/') return 1;
    }
    for (const char *p = src; (p = strstr(p, "export")); ) {
        p += 6;
        if (isspace((unsigned char)*p) || *p == '/') return 1;
    }
    return 0;
}

static uint64_t source_seed(void) {
    uint64_t h = fnv1a(CB_VERSION, strlen(CB_VERSION), FNV_SEED);
    h = fnv1a(CB_GEN_FLAGS, strlen(CB_GEN_FLAGS), h);
    h = fnv1a(cb_rt_h, cb_rt_h_len, h);
    if (cb_target_windows()) h = fnv1a(cb_rt_win_h, strlen((const char *)cb_rt_win_h), h);
    h = fnv1a(cb_scheduler, strlen((const char *)cb_scheduler), h);
    return h;
}

/* The lexer stops at a zero byte. Never let a partial file become a
 * complete change, dropping everything that came after it. */
static char *read_source(const char *path, size_t *len) {
    char *src = read_file(path, len);
    if (!src) diag((Loc){ 0 }, "cannot read %s", path);
    else if (memchr(src, 0, *len)) {
        diag((Loc){ 0 }, "%s contains a zero byte", path);
        free(src);
        return NULL;
    }
    return src;
}

static Program *load_program(const char *dir, const char *from_text, char **main_path, char **migration, uint64_t *src_hash) {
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
    uint64_t h = source_seed();
    *migration = NULL;
    int may = 0;
    for (int i = 0; i < nfiles; i++) {
        if (!strcmp(files[i], migrate_path)) { *migration = migrate_path; continue; }
        size_t len;
        char *src = read_source(files[i], &len);
        if (!src) continue;
        const char *name = !strcmp(files[i], *main_path) ? *main_path : files[i];
        h = fnv1a(files[i] + strlen(changeable), strlen(files[i]) - strlen(changeable), h);
        h = fnv1a(src, len + 1, h);
        may |= knows_c(src);
        cb_parse(p, name, src);
    }
    if (p->use_scheduler) cb_parse(p, "(scheduler)", (const char *)cb_scheduler);
    if (cb_target_windows()) {
        if (unsupported_c) diag(none, "C files are not supported on Windows: %s", unsupported_c);
        if (p->nincs || nmains) diag(none, "C headers, exports and --main are not supported on Windows");
        if (cb_nerrors) return NULL;
    }
#ifndef _WIN32
    cfiles = cb_target_windows() ? NULL : cfb_open(changeable, may || nmains);
    if (cfiles) h ^= cfb_hash(cfiles);
    if (cfiles && !cfb_units(cfiles) && !p->nincs && !nmains) cfiles = NULL;
    if (cfiles) p->has_c = p->uses_unsafe = 1;
#endif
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

/* of a fresh start; 0: there is no such program */
static uint64_t source_hash(const char *dir, int also) {
    char *changeable = xfmt("%s/changeable", dir);
    char *main_path = xfmt("%s/main.cbang", changeable), *migrate_path = xfmt("%s/migrate.cbang", changeable);
    if (!file_exists(main_path)) return 0;
    files = NULL;
    nfiles = 0;
    int before = cb_nerrors;
    scan_dir(changeable, 0);
    if (cb_nerrors != before) return 0;
    if (nfiles > 1) qsort(files, (size_t)nfiles, sizeof *files, cmp_str);
    uint64_t h = source_seed();
    int may = 0;
    for (int i = 0; i < nfiles; i++) {
        if (!strcmp(files[i], migrate_path)) continue;
        size_t len;
        char *src = read_file(files[i], &len);
        if (!src || memchr(src, 0, len)) { free(src); return 0; }
        h = fnv1a(files[i] + strlen(changeable), strlen(files[i]) - strlen(changeable), h);
        h = fnv1a(src, len + 1, h);
        may |= knows_c(src);
        free(src);
    }
    if (unsupported_c) return 0;
#ifndef _WIN32
    cfiles = cb_target_windows() ? NULL : cfb_open(changeable, may || also);
    if (cfiles) h ^= cfb_hash(cfiles);
#else
    (void)also;
#endif
    return h;
}

/* A fresh start's library, if it is already built, found without parsing or
 * checking anything. On a fresh start the code hash is the source hash (of a
 * light build, made from it): this cbang's version, rt.h, and the name and bytes of every source file except
 * migrate.cbang, hashed exactly as load_program does. A library under that
 * hash is what cb_compile would return after checking the same bytes, so this
 * cannot give older code than the source. Returns 0 if found; the source's
 * hash is there either way. */
int cb_compile_cached(const char *dir, CompileResult *res) {
    memset(res, 0, sizeof *res);
    uint64_t h = source_hash(dir, 0);
    if (!h) return -1;
    char hash[17];
    hash_hex(h, res->source_hash);
    hash_hex(build_kind(h), hash);
    char *bin = xfmt("%s/binary", dir);
    char *meta = read_file(xfmt("%s/%s.meta", bin, hash), NULL);
    char schema[64], from[64], built_for[160], stack[64];
    if (!meta || !meta_get(meta, "platform", built_for, sizeof built_for) || strcmp(built_for, platform()) || !meta_get(meta, "schema", schema, sizeof schema) ||
        strlen(schema) != 16 || (meta_get(meta, "from", from, sizeof from) && from[0]))
        return -1;
    if (snprintf(res->lib_path, sizeof res->lib_path, "%s/%s%s", bin, hash, suffix()) >= (int)sizeof res->lib_path) return -1;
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

/* what the files of this build are called; a build for one run has names of its own */
static const char *file_name(const CompileResult *res) { return nmains ? xfmt("%s-%s", res->code_hash, process_name()) : res->code_hash; }

int cb_compile_main(const char *dir, int n, char *const *of, const char *flags, CompileResult *res) {
#ifdef _WIN32
    (void)dir; (void)n; (void)of; (void)flags; (void)res;
    diag((Loc){ 0 }, "--main is not supported on Windows");
    return -1;
#else
    const char *bin = xfmt("%s/binary", dir), *cc = getenv("CBANG_CC");
    char slot[17];
    int keeps = !getenv("CBANG_KEEP_C");
    mains = of;
    nmains = n;
    main_flags = flags;
    memset(res, 0, sizeof *res);
    uint64_t s = fnv1a(dir, strlen(dir) + 1, FNV_SEED), now = source_hash(dir, 1);
    for (int i = 0; i < n; i++) s = fnv1a(of[i], strlen(of[i]) + 1, s);
    s = fnv1a(flags, strlen(flags) + 1, s);
    s = fnv1a(cc ? cc : "", cc ? strlen(cc) : 0, s);
    hash_hex(s, slot);
    res->lib_fd = keeps && now ? cfb_kept(bin, slot, now, res->lib_path, sizeof res->lib_path, &res->tls) : -1;
    if (res->lib_fd >= 0) return 0;
    int turn = keeps && now ? cfb_turn(bin, slot) : -1;
    if (turn >= 0 && (res->lib_fd = cfb_kept(bin, slot, now, res->lib_path, sizeof res->lib_path, &res->tls)) >= 0) { close(turn); return 0; }
    int rc = cb_compile(dir, NULL, NULL, NULL, NULL, 0, res);
    unlink(xfmt("%s/%s.c", bin, file_name(res)));
    unlink(xfmt("%s/c/%s.link", bin, process_name()));
    res->lib_fd = rc ? -1 : open(res->lib_path, O_RDONLY);
    CfBuild *b = cfiles;
    if (!rc) res->once = !keeps || source_hash(dir, 1) != now || cfb_keep(b, bin, slot, now, res->lib_path, sizeof res->lib_path, res->tls);
    if (turn >= 0) close(turn);
    return rc;
#endif
}

int cb_compile(const char *dir, const char *from_code, const char *from_source, const char *from_schema, const char *from_text, int holder_level, CompileResult *res) {
    memset(res, 0, sizeof *res);
    diag_reset();
    Loc none = { 0 };
    char *main_path, *migration;
    uint64_t h;
    if (!from_schema || !from_text) from_schema = from_text = NULL;
    Program *p = load_program(dir, from_text, &main_path, &migration, &h);
    if (!p) return -1;

    /* The schema is needed before the migrate file can be judged, so check once
     * without it; if the layout changed, parse it and check again. */
    char *migrate_src = NULL;
    /* The game must also compile after the one-shot helpers disappear.
     * Defer comparison with the running schema to the second pass. */
    if (migration) p->old = NULL;
    p->from_state = from_code ? xfmt("%s/binary/%s.cstate", dir, from_code) : NULL;
    cb_check(p, main_path);
    if (cb_nerrors) return -1;
    char *schema = cb_schema_text(p);
    char schema_hash[17] = "";
    if (schema) hash_hex(fnv1a(schema, strlen(schema), FNV_SEED), schema_hash);
    /* A migration is a part of the change also where the layout stays: what a value means may be all that
     * changes. Not if the program has this source already, as a copy that was changed before the others. */
    int changed = from_schema && schema && strcmp(schema_hash, from_schema);
    if (from_schema && schema && !changed && migration && from_source) {
        char now[17];
        hash_hex(h, now);
        changed = strcmp(now, from_source) != 0;
    }
    if (changed && migration) {
        diag_reset();
        uint64_t checked = h;
        p = load_program(dir, from_text, &main_path, &migration, &h);
        if (!p || !migration || h != checked) { diag(none, "migration source changed during compilation; retry"); return -1; }
        size_t len;
        migrate_src = read_source(migration, &len);
        if (!migrate_src) return -1;
        int globals = p->nglobals, structs = p->nstructs, enums = p->nenums;
        p->migration_file = migration;
        cb_parse(p, p->migration_file, migrate_src);
        if (cb_target_windows() && p->nincs) diag(none, "C headers and exports are not supported on Windows");
        if (globals != p->nglobals || structs != p->nstructs || enums != p->nenums)
            diag(none, "migrate.cbang cannot add globals or types: it is removed after the swap");
        if (cb_nerrors) return -1;
        p->from_state = from_code ? xfmt("%s/binary/%s.cstate", dir, from_code) : NULL;
        cb_check(p, main_path);
        if (!cb_nerrors) {
            schema = cb_schema_text(p);
            hash_hex(fnv1a(schema, strlen(schema), FNV_SEED), schema_hash);
        }
    }
    if (cb_nerrors) return -1;
    if (packaging && p->uses_unsafe) {
        diag(none, "build-windows cannot bundle unsafe code");
        return -1;
    }
    if (holder_level && p->floor_needed > holder_level) {
        diag(none, "%s needs a newer cbang than the one running this game, which was started before it existed. "
                   "Everything else can still be applied; use cbang upgrade with a compatible holder or restart the game", p->floor_needed_by);
        return -1;
    }
    if (!changed) p->old = NULL;    /* same layout: nothing to migrate */

    hash_hex(h, res->source_hash);
    h = build_kind(h);
    if (p->own_layout) h = fnv1a(schema_hash, 16, h);       /* the same source with other places is other code */
    if (changed) {
        h = fnv1a(from_schema, strlen(from_schema), h);
        if (migrate_src) h = fnv1a(migrate_src, strlen(migrate_src) + 1, h);
    }
    /* what C files are built to depends on what the running program has in memory */
    if (cfiles && from_code) h = fnv1a(from_code, strlen(from_code), h);
    res->has_c = cfiles != NULL;
    if (nmains) h = fnv1a("main", 4, h);
    hash_hex(h, res->code_hash);
    strcpy(res->schema_hash, schema_hash);
    res->schema_changed = changed;
    if (migrate_src && (p->nmigrates || p->nrenames)) res->used_migrate = migrate_src;
    res->same_layout = changed && !strcmp(schema_hash, from_schema);
    res->migration_v2 = p->migration_v2;

    if (cfiles && from_code && from_source && !strcmp(from_source, res->source_hash)) {       /* it runs already */
        res->cached = res->ok = 1;
        return 0;
    }

    char *bin = xfmt("%s/binary", dir);
#ifdef _WIN32
    cb_mkdir(bin);
#else
    mkdir(bin, 0755);
#endif
    char *lib_name = nmains ? xfmt("c/%s%s.tmp", file_name(res), suffix()) : xfmt("%s%s", res->code_hash, suffix());
    if (snprintf(res->lib_path, sizeof res->lib_path, "%s/%s", bin, lib_name) >= (int)sizeof res->lib_path) {
        diag(none, "program path too long: %s", dir);
        return -1;
    }
    char *meta_path = xfmt("%s/%s.meta", bin, res->code_hash);
    char *schema_path = xfmt("%s/schema-%s.cbang", bin, schema_hash);
    if (!file_exists(schema_path) && write_file(schema_path, schema, strlen(schema)) && cb_target_windows()) {
        diag(none, "cannot write %s", schema_path);
        return -1;
    }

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
    int jobs = cc_jobs(&unit_min), retry_whole, light = cb_light_build() && !p->nincs;      /* C's headers are read once for a whole file */
#ifndef _WIN32
    char *c_link = "", *notes = NULL;
#endif
    /* Compiled in pieces, a function inlined in one file can be left out of line
     * (it is called from another piece), and the stack bound counts its frame
     * again; in a recursion, times its depth limit (AnyCraft, Nov 2026, Apple
     * clang: 4.6 MB in one file, 5.7 MB in pieces, 10.7 MB with a variant). A
     * build in pieces over the limit is made again in one file, as cbang
     * always built, so what built before still builds. */
again:
    retry_whole = 0;
    cb_prove(p);
#ifdef _WIN32
    const char *cc = windows_cc();
    if (!cc) {
        diag(none, "cannot find the C compiler: add x86-64 MinGW-w64 GCC to PATH or set CBANG_CC to its executable");
        return -1;
    }
#else
    const char *cc = getenv(cb_target_windows() ? "CBANG_WINDOWS_CC" : "CBANG_CC");
    if (cb_target_windows() && (!cc || !*cc)) cc = "x86_64-w64-mingw32-gcc-posix";
    if (!cc) {
        /* A personal compiler wrapper can distribute generated C without
         * changing the compiler on other machines or in the program. */
        const char *home = getenv("HOME");
        cc = !cfiles && home && *home == '/' && !access(xfmt("%s" CB_USER_CC_PATH, home), X_OK)
             ? CB_USER_CC : "cc";
    }
#endif
    /* the compiler's own files are this process's: two builds of one version at once (a start and
     * `cbang build`) each make their own, and the library is moved into place whole */
    const char *me = process_name();
    const char *work = bin;
#ifdef _WIN32
    work = cc_directory(bin, me);
    if (!work) { diag(none, "cannot create a compiler directory for %s: check TEMP", bin); return -1; }
#else
    /* MinGW records the DLL basename in the export table and the C file
     * names in its symbols. Put the unique part in a private directory. */
    if (packaging) {
        work = mkdtemp(xfmt("%s/.win-XXXXXX", bin));
        if (!work) { diag(none, "cannot create a compiler directory in %s", bin); return -1; }
        me = "win";
    }
#endif
    char *err_path = xfmt("%s/%s.%s.err", work, res->code_hash, me);
    char *tmp_lib = packaging && work != bin ? xfmt("%s/%s.dll", work, res->code_hash)
                                            : xfmt("%s/%s%s.tmp%s", work, res->code_hash, suffix(), me);
    char *rt_path = xfmt("%s/rt.h", bin);
    char *head_path = xfmt("%s/%s.%s.h", work, res->code_hash, me);
    const char *target = "-D_WIN32_WINNT=0x0a00 -c", *extra = "";
#ifndef _WIN32
    if (!cb_target_windows()) { target = "-fPIC"; extra = cb_cc_no_crc(cc); }
#endif
    const char *flags = xfmt(" -std=gnu11 %s -falign-functions=64 %s -w" CB_GEN_FLAGS "%s",
                             light ? "-O1" : "-O2", target, extra);
    int nobj = 1, bad = write_file(rt_path, (const char *)cb_rt_h, cb_rt_h_len);
    if (cb_target_windows()) bad |= write_file(xfmt("%s/rt_win.h", bin), (const char *)cb_rt_win_h, strlen((const char *)cb_rt_win_h));
    if (work != bin) {
        bad |= write_file(xfmt("%s/rt.h", work), (const char *)cb_rt_h, cb_rt_h_len);
        bad |= write_file(xfmt("%s/rt_win.h", work), (const char *)cb_rt_win_h, strlen((const char *)cb_rt_win_h));
    }
    CcJob *cj = NULL;
    Span head = { 0 };
    if (light) {
        char **pieces = cb_emit_light(p, res->code_hash, res->source_hash, schema_hash, changed ? from_schema : "", &nobj);
        cj = xalloc(sizeof *cj * (size_t)nobj);
        for (int k = 0; k < nobj; k++) cj[k].text = (Buf){ .p = pieces[k], .n = strlen(pieces[k]) };
    } else {
        /* The whole file is kept as the program's C; what is compiled is that file
         * cut into one piece for each core, compiled at once (a large game is
         * hundreds of thousands of lines, a minute for one compiler). */
        char *c_src = cb_emit_units(p, res->code_hash, res->source_hash, schema_hash, changed ? from_schema : "", jobs, unit_min);
        char *c_path = xfmt("%s/%s.c", bin, file_name(res));
        bad |= write_file(c_path, c_src, strlen(c_src));
        Span *pcs = NULL;
        nobj = split_units(c_src, &head, &pcs);
        if (nobj < 2) nobj = 1;         /* one piece: the whole file is compiled as it is */
        cj = xalloc(sizeof *cj * (size_t)nobj);
        if (nobj == 1) {
            if (work == bin) cj[0].c = c_path;
            else cj[0].text = (Buf){ .p = c_src, .n = strlen(c_src) };
            head = (Span){ c_src, strlen(c_src) };
        } else {
            for (int k = 0; k < nobj; k++) {
                char *piece = cb_piece_file(pcs[k].p, pcs[k].n, k);
                if (piece) {
                    cj[k].text = (Buf){ .p = piece, .n = strlen(piece) };
                    head = (Span){ 0 };
                } else {
                    if (!k) bad |= write_file(head_path, head.p, head.n);
                    buf_printf(&cj[k].text, "#include \"%s.%s.h\"\n", res->code_hash, me);
                    buf_putn(&cj[k].text, pcs[k].p, pcs[k].n);
                }
            }
            free(pcs);
            if (!head.p) free(c_src);
        }
    }
#ifndef _WIN32
    if (cfiles && !*c_link) {
        for (int i = 0; i < p->nincs; i++) if (p->incs[i]->text.n && cfb_add(cfiles, p->incs[i]->path, p->incs[i]->text.p, (Loc){ p->incs[i]->file, 1, 1 })) { unlink(head_path); return -1; }
        for (int i = 0; i < nfiles; i++) cfb_cbang(cfiles, files[i] + strlen(dir) + strlen("/changeable/"));
        for (int i = 0; i < p->state->nfields; i++) {
            const Field *f = p->state->fields[i];
            if (f->loc.file && strstr(f->loc.file, "/changeable/")) cfb_global(cfiles, f->loc.file + strlen(dir) + strlen("/changeable/"), cinc_short(f->name), f->type, i);
        }
        for (int i = 0; i < p->ctags.cap; i++) if (p->ctags.keys[i]) cfb_ours(cfiles, p->ctags.vals[i]);
        for (int i = 0; i < nmains; i++) cfb_main(cfiles, mains[i], main_flags);
        if (cb_nerrors || cfb_build(cfiles, bin, res->code_hash, from_code, jobs, &c_link, &notes)) { unlink(head_path); return -1; }
        if (notes && *notes) res->notes = notes;
    }
    const char *identity = bad || cb_target_windows() ? NULL : cb_cc_identity(cc, flags, rt_path);
    /* Every piece has the same key up through its shared header. */
    CbSha prefix;
    if (identity) {
        cb_sha_begin(&prefix);
        cb_sha_add(&prefix, identity, strlen(identity));
        cb_sha_add(&prefix, flags, strlen(flags));
        cb_sha_add(&prefix, cb_rt_h, cb_rt_h_len);
        cb_sha_add(&prefix, head.p ? head.p : "", head.n);
    }
#endif
    for (int k = 0; k < nobj; k++) {
        CcJob *u = &cj[k];
        if (!u->c) u->c = xfmt("%s/%s.%s.u%d.c", work, res->code_hash, me, k);
        u->o = xfmt("%s/%s.%s.u%d.o", work, res->code_hash, me, k);
        u->su = xfmt("%s/%s.%s.u%d.su", work, res->code_hash, me, k);
        u->err = xfmt("%s/%s.%s.u%d.err", work, res->code_hash, me, k);
        if (cb_target_windows()) {
            mingw_args(u, cc, flags, cc_path(u->c), u->o);
            continue;
        }
#ifndef _WIN32
        u->cmd = xfmt("%s%s -c '%s' -o '%s'", cc, flags, u->c, u->o);
        if (!identity) continue;
        CbSha sha = prefix;
        size_t first = head.n && u->text.n ? strcspn(u->text.p, "\n") : 0;     /* the line that names the head, by this process's number */
        cb_sha_add(&sha, u->text.p ? u->text.p + first : "", u->text.n - first);
        cb_sha_end(&sha, u->key);
#endif
    }
    if (bad) diag(none, "cannot write into %s", bin);
    int parallel = jobs;
    if (light && !getenv("CBANG_JOBS") && jobs > 1) parallel = (jobs + 1) / 2;
#ifdef __linux__
    /* Change only how many compilers run together, not how the code is
     * split or cached. GCC -O2 took up to ~75 bytes per byte of generated
     * C on large game units. Allow for the compiler itself as well. */
    if (!bad && nobj > 1 && parallel > 1 && unit_min && !cb_target_windows()) {
        size_t largest = 0;
        for (int k = 0; k < nobj; k++) if (cj[k].text.n > largest) largest = cj[k].text.n;
        uint64_t fit = memory_room() / (32 * 1024 * 1024 + 80ULL * (largest + head.n));
        if (fit < (unsigned)parallel) parallel = fit ? (int)fit : 1;
    }
#endif
    if (!bad) {
#ifndef _WIN32
        if (light && !cb_target_windows() && want_header(cc, cj, nobj, parallel))
            bad = with_header(cj, nobj, parallel, cc, flags, head_path, err_path);
        else
#endif
            bad = run_cc_jobs(cj, nobj, parallel, work, 0);
    }
    if (!bad) {
        Buf objs = { 0 };
        buf_puts(&objs, "");
        for (int k = 0; k < nobj; k++) {
            /* GCC response files also quote backslashes and quote characters. */
            if (!cb_target_windows()) { buf_printf(&objs, " '%s'", cj[k].o); continue; }
            buf_puts(&objs, " \"");
            for (const char *s = cc_path(cj[k].o); *s; s++) {
                if (*s == '\\' || *s == '"') buf_puts(&objs, "\\");
                buf_putn(&objs, s, 1);
            }
            buf_puts(&objs, "\"");
        }
        for (int k = 0; k < p->nlinks; k++) buf_printf(&objs, " -l%s", p->links[k]);
        /* in a file: one argument of a command, as sh has them all, is limited to 128 KB on Linux */
        const char *list = xfmt("%s/%s.%s.objs", work, res->code_hash, me);
#ifndef _WIN32
        const char *from_list = xfmt(" '@%s'", list);
#endif
        if (write_file(list, objs.p, objs.n)) { diag(none, "cannot write into %s", bin); bad = 1; }
        else if (cb_target_windows()) {
            CcJob link = { .err = err_path };
            /* The automatic preferred image base depends on the full output
             * path. Use the normal DLL base instead. ASLR stays enabled. */
            const char *flags = packaging ? "-shared -static-libgcc -lm -Wl,--no-insert-timestamp,--disable-auto-image-base"
                                          : "-shared -static-libgcc -lm";
            mingw_args(&link, cc, flags, xfmt("@%s", cc_path(list)), tmp_lib);
            bad = run_cc_jobs(&link, 1, 1, work, 0);
        }
#ifndef _WIN32
        else if (cfiles) {
            const char *own = getenv("CBANG_LDFLAGS");      /* where this machine has its libraries */
            const char *trace = xfmt("%s.trace", err_path);
            bad = run_cc_quiet(xfmt("%s -shared -Wl,-t -o '%s'%s %s%s -lm -lpthread", cc, tmp_lib, c_link, own ? own : "", from_list), err_path, trace);
            if (bad) say_link_errors(p, err_path);
            else bad = say_static_libs(trace);
            unlink(trace);
        } else bad = link_generated(cc, tmp_lib, from_list, err_path, light && nobj >= 64 && !p->uses_unsafe && !p->nlinks);
#endif
        unlink(list);
        free(objs.p);
    }
    if (!bad) {
        Buf su = { 0 };
        int have_su = 1;
        buf_puts(&su, "");
        for (int k = 0; k < nobj && have_su; k++) {
            char *one = cj[k].cached_su ? cj[k].cached_su : read_file(cj[k].su, NULL);
            if (one) buf_puts(&su, one);
            else have_su = 0;
            if (!cj[k].cached_su) free(one);
        }
#ifndef _WIN32
        if (cfiles) buf_puts(&su, cfb_stack(cfiles));
#endif
        res->stack_bound = have_su ? cb_stack_bound(p, su.p) : -1;
        free(su.p);
        if (nobj > 1 && (!have_su || !su.n)) {
            /* Clang can eliminate a whole split unit and omit its .su.
             * Retry as one unit and require a complete report there. */
            retry_whole = 1;
            bad = 1;
        } else if (!have_su || !su.n) {
            diag(none, "the C compiler did not report stack usage; cannot check this build");
            bad = 1;
        } else if (res->stack_bound > stack_limit(holder_level) && nobj > 1) {
            retry_whole = 1;
            bad = 1;
        } else if (res->stack_bound > stack_limit(holder_level)) {
            diag(none, "this program can need up to %ld KB of stack, more than the %ld KB available: lower a `depth(...)` limit or move large locals into globals or pooled structs",
                 res->stack_bound / 1024, stack_limit(holder_level) / 1024);
            bad = 1;
        } else {
#ifdef _WIN32
            if (work != bin) bad = publish_dll(res->lib_path, tmp_lib);
            else
#endif
            bad = rename(tmp_lib, res->lib_path);
            if (bad) diag(none, "cannot write %s", res->lib_path);
        }
    }
    for (int k = 0; k < nobj; k++) {
        if (!cj[k].cached_su || cj[k].retried) {
            if (cj[k].text.n) unlink(cj[k].c);
            unlink(cj[k].su);
            unlink(cj[k].err);
        }
        free(cj[k].cached_su);
        free(cj[k].text.p);
        unlink(cj[k].o);
    }
    unlink(head_path);
    unlink(err_path);
    unlink(tmp_lib);
    if (work != bin) {
        unlink(xfmt("%s/rt.h", work));
        unlink(xfmt("%s/rt_win.h", work));
#ifdef _WIN32
        wchar_t *dir = cb_wpath(work);
        if (dir) RemoveDirectoryW(dir);
        free(dir);
#else
        rmdir(work);
#endif
    }
    if (retry_whole && (light || jobs > 1)) {
        if (!light) jobs = 1;
        light = 0;
        goto again;
    }
    if (bad) return bad == -CB_CC_KILLED ? bad : -1;
    char *of_c = "";
#ifndef _WIN32
    if (cfiles) {
        res->tls = cfb_tls(res->lib_path);
        of_c = xfmt("cfiles=1\ntls=%ld\n", res->tls);
        if (nmains) { res->has_c = res->ok = 1; return 0; }
        if (cfb_built(cfiles, bin, res->code_hash)) { diag(none, "cannot write into %s", bin); return -1; }
    }
#endif
    char *meta = xfmt("schema=%s\nfrom=%s\nstack=%ld\nplatform=%s\n%s%s", schema_hash, changed ? from_schema : "", res->stack_bound, platform(), p->uses_unsafe ? "unsafe=1\n" : "", of_c);
    if (write_file(meta_path, meta, strlen(meta)) && cb_target_windows()) {
        diag(none, "cannot write %s", meta_path);
        return -1;
    }
    res->ok = 1;
    return 0;
}

char *cb_emit_only(const char *dir) {
    diag_reset();
    char *main_path, *migration;
    uint64_t h;
    Program *p = load_program(dir, NULL, &main_path, &migration, &h);
    if (!p) return NULL;
    cb_check(p, main_path);
    if (cb_nerrors) return NULL;
    cb_prove(p);
    return cb_emit(p, "debug", "debug", "debug", "");
}
