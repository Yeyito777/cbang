#include "cbang.h"
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#ifdef _WIN32
#include "winspawn.h"
#else
#include <sys/file.h>
#include <sys/resource.h>
#endif
#ifdef __APPLE__
#include <pthread/qos.h>
#include <spawn.h>
#endif

static void usage(void) {
    fputs(
        "cbang runs a C! program and lets you change it while it runs.\n"
        "\n"
        "  cbang DIR [options]    compile DIR/changeable and run it\n"
        "      --headless         no window (the pixel buffer still exists)\n"
#ifndef _WIN32
        "      --terminal         no window: the program has the terminal it is started in (term_read)\n"
#endif
        "      --paused           tick only when told to with `cbang step`\n"
        "      --ticks N          stop after N ticks\n"
        "      --fps N            ticks per second (default 60; 0 = as fast as possible)\n"
        "      --size WxH         pixel buffer size (default 320x240)\n"
        "      --scale N          window pixels per buffer pixel (default 3)\n"
        "      --quiet            say nothing about starting and stopping\n"
        "      --many             start even if DIR is running already, as another copy of it\n"
#ifdef _WIN32
        "      --allow WHAT       clipboard, files, microphone or unsafe (comma separated)\n"
#else
        "      --allow WHAT       let the program use what it cannot by itself: pty (start other\n"
        "                         programs), clipboard (read it), files (read any of yours),\n"
        "                         microphone (listen), unsafe (run its unsafe code and C, which can\n"
        "                         do anything you can); several with commas: pty,clipboard\n"
        "      --class NAME       the name window managers know the window's kind by (Linux);\n"
        "                         INSTANCE,CLASS for both of X11's\n"
#endif
        "      --hidden           do not show the window until the program does (window_show)\n"
        "      --bare             an ordinary window that is all picture, for what is not a game\n"
#ifndef _WIN32
        "      --spare            start by taking a copy that waits, all set up but for this; and\n"
        "                         leave another one waiting for next time (with --many)\n"
#endif
        "      -- ARG ...         arguments for the program itself (arg_read)\n"
        "  cbang apply DIR        swap the running program to the current source, then report\n"
        "                         whether the new code is returning Errors (--quick: do not wait)\n"
#ifndef _WIN32
        "  cbang upgrade DIR      hand running memory to this cbang (see UPGRADE.md)\n"
        "  cbang --main FILE.c DIR [-- ARGS]\n"
        "                         run main() of a C file with DIR's code beside it (tests, tools)\n"
#endif
        "  cbang check DIR        compile only, report errors\n"
#ifdef __linux__
        "  cbang build-windows DIR  build a Windows DLL and its asset snapshot\n"
#endif
        "  cbang build DIR        build what a fresh start of DIR runs, so that it starts without compiling\n"
        "  cbang status DIR       source and build ids, layout id and tick of the running program\n"
        "  cbang dump DIR [NAME ...]  print live memory or just the named globals\n"
        "  cbang errors DIR       uncaught Errors since the last swap\n"
        "  cbang perf DIR [reset] how long ticks, frames and swaps take\n"
        "  cbang step DIR N       run N ticks (with --paused)\n"
        "  cbang shot DIR FILE    write the pixel buffer to FILE as PPM\n"
#ifdef CB_NATIVE_GPU
        "  cbang record DIR FILE  start a GPU canvas and stereo sound recording (MP4)\n"
        "  cbang record-stop DIR  finish the current recording\n"
#endif
        "  cbang audio DIR        how much sound was pushed, its peak and rms; the microphone\n"
        "  cbang gpu DIR          the GPU canvas, frames, draws and live objects\n"
        "  cbang net DIR          sockets, connections and traffic\n"
        "  cbang pty DIR          the programs it runs in ptys\n"
        "  cbang decoder DIR      what it decodes, and how far each decoder is\n"
        "  cbang prop DIR NAME [TEXT]  read or set one of the window's properties (prop_read)\n"
        "  cbang wav DIR FILE     write the last 4 seconds of sound to FILE\n"
        "  cbang key DIR KEY 0|1  press (1) or release (0) a key, e.g. KEY_LEFT, KEY_A, KEY_F5\n"
        "  cbang mouse DIR X Y    move the pointer, in buffer pixels\n"
        "  cbang button DIR B 0|1 press or release MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT, ...\n"
        "  cbang wheel DIR DX DY  turn the scroll wheel\n"
        "  cbang type DIR TEXT    type text, as text_input sees it\n"
        "  cbang quit DIR         stop the running program\n"
        "  cbang emit DIR         print the generated C\n"
        "\n"
        "With several copies running (--many), status shows each and apply changes them all; the\n"
        "other commands take DIR@N, the Nth copy, as status names it.\n",
        stderr);
}

/* a key given as a number or as the name used in source (KEY_LEFT, KEY_A, KEY_F5); -1 if neither */
static int key_code(const char *s) {
    int k = cb_key_code(s);
    if (k >= 0) return k;
    char *end;
    long v = strtol(s, &end, 10);
    return *s && !*end && v >= 0 && v < CBK_COUNT ? (int)v : -1;
}

#ifdef _WIN32
static int setenv(const char *name, const char *value, int replace) {
    return !replace && getenv(name) ? 0 : _putenv_s(name, value);
}
#endif

/* A program can opt into light checks and headless tests. Never take the
 * choice away from an explicit CBANG_LIGHT or a profiling run. Set it
 * before spawning the compiler so startup and its cache agree. */
static void test_build(const char *dir) {
    if (!getenv("CBANG_LIGHT") && !getenv("CBANG_PROFILE_CLOCK") &&
        file_exists(xfmt("%s/changeable/.cbang-light-tests", dir)))
        setenv("CBANG_LIGHT", "1", 0);
}

static int running_migration_v2, running_same, running_prewarm, running_light;
static int running_floor = 5;       /* what the running game's holder offers; holders older than level 6 do not say */

static int running_version(const char *dir, char lib[17], char source[17], char schema[17], char assets[17]) {
    char *reply = NULL;
    if (cb_client(dir, "status", 1, &reply)) return 0;
    char *l = strstr(reply, "code="), *c = strstr(reply, "source="), *s = strstr(reply, "schema="), *a = strstr(reply, "assets="), *f = strstr(reply, "floor=");
    if (!l || !c || !s || !a) return 0;
    snprintf(lib, 17, "%.16s", l + 5);
    running_light = strstr(reply, " light-edits=1") != NULL;
    running_prewarm = strstr(reply, " prewarm=1") != NULL;
    running_migration_v2 = strstr(reply, " migration=2") != NULL;
    running_same = strstr(reply, " migrates-same=1") != NULL;
    running_floor = f ? atoi(f + 6) : 5;
    snprintf(source, 17, "%.16s", c + 7);
    snprintf(schema, 17, "%.16s", s + 7);
    snprintf(assets, 17, "%.16s", a + 7);
    return 1;
}

static long running_tick(const char *dir) {
    char *reply = NULL;
    if (cb_client(dir, "status", 1, &reply)) return -1;
    char *t = strstr(reply, "tick=");
    return t ? atol(t + 5) : -1;
}

/* A swap that went in is half the answer. This waits for the new code to run
 * for half a second and says whether it is returning Errors, so one command
 * tells the whole story. */
static void report_after_swap(const char *dir, const char *swap_reply, int quick, const char *who) {
    const char *at = strstr(swap_reply, "at tick ");
    long swapped = at ? atol(at + 8) : -1, now = swapped;
    if (quick || swapped < 0) return;
    for (int waited = 0, still = 0; waited < 1500; waited += 50) {
        usleep(50000);
        long was = now;
        now = running_tick(dir);
        if (now < 0) { printf("%sthe program stopped right after the change\n", who); return; }
        if (now - swapped >= 30) break;
        still = now == was ? still + 50 : 0;
        if (still >= (now == swapped ? 150 : 300)) break;       /* not ticking: paused or asleep, nothing to wait for */
    }
    char *errors = NULL;
    if (cb_client(dir, "errors", 1, &errors)) return;
    const char *ticks = now - swapped == 1 ? "tick" : "ticks";
    if (!strncmp(errors, "no uncaught", 11)) {
        if (now > swapped) printf("%safter %ld %s of the new code: no Errors\n", who, now - swapped, ticks);
    } else {
        printf("%safter %ld %s of the new code, tick is returning Errors (the game keeps running; whatever follows the failing call in tick is skipped):\n%s",
               who, now - swapped, ticks, errors);
    }
}

/* The one copy a command is for. DIR names it when only one runs; with more, the person has to say which. */
static const char *one(const char *dir) {
    int n, copies[CB_MAX_COPIES];
    char *plain = cb_plain_dir(dir, &n);
    if (n) return dir;
    n = cb_copies(plain, copies, CB_MAX_COPIES);
    if (n > 1)                          /* one that waits (--spare) is not meant while there are others */
        for (int i = 0; i < n; i++) {
            char *reply = NULL;
            if (cb_client(xfmt("%s@%d", plain, copies[i]), "status", 1, &reply) || !strstr(reply, " waits")) continue;
            memmove(copies + i, copies + i + 1, (size_t)(n - i - 1) * sizeof *copies);
            n--;
            break;
        }
    if (n == 1) return copies[0] == 1 ? dir : xfmt("%s@%d", dir, copies[0]);
    if (n > 1) {
        fprintf(stderr, "cbang: %d copies of %s are running; say which:", n, dir);
        for (int i = 0; i < n; i++) fprintf(stderr, " %s@%d", dir, copies[i]);
        fprintf(stderr, "\n");
        exit(1);
    }
    return dir;
}

static double secs(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Builds the library a fresh start of DIR loads, unless it is already built.
 * One build at a time per program (binary/build.lock): a second one waits,
 * then finds the work done. Returns 0 when it is built. */
static int build_fresh(const char *dir, int say) {
    double t0 = secs();
    CompileResult res;
    if (!cb_compile_cached(dir, &res)) {
        if (say) printf("already built (version %s)\n", res.code_hash);
        return 0;
    }
    char *bin = xfmt("%s/binary", dir);
#ifdef _WIN32
    cb_mkdir(bin);
    wchar_t *path = cb_wpath(xfmt("%s/build.lock", bin));
    HANDLE lock = path ? CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(path);
    OVERLAPPED at = { 0 };
    if (lock == INVALID_HANDLE_VALUE || !LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &at)) {
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        if (say) fprintf(stderr, "cbang: cannot lock %s/build.lock\n", bin);
        return 1;
    }
#else
    mkdir(bin, 0755);
    int lock = open(xfmt("%s/build.lock", bin), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock >= 0) flock(lock, LOCK_EX);
#endif
    int rc = 0;
    if (!cb_compile_cached(dir, &res)) {
        if (say) printf("already built (version %s), by another build that finished %.1f s after this one began\n", res.code_hash, secs() - t0);
    } else if (cb_compile(dir, NULL, NULL, NULL, NULL, 0, &res)) {
        if (say) {
            fputs(cb_diag.p ? cb_diag.p : "", stderr);
            fprintf(stderr, "cbang: does not compile\n");
        }
        rc = 1;
    } else if (say) {
        printf("%s (version %s) in %.1f s\n", res.cached ? "already built" : "built", res.code_hash, secs() - t0);
    }
#ifdef _WIN32
    CloseHandle(lock);
#else
    if (lock >= 0) close(lock);     /* lets go of the lock */
#endif
    return rc;
}

/* After a change that moved the memory's layout, the running code is a build
 * for migrating, not the one a fresh start loads. That one is built here, in a
 * process of its own at the lowest priority (on a Mac, on the cores the game is
 * not using), after the swap and its report, and with nothing tied to this
 * command's output, so nothing waits for it. */
static void build_fresh_later(const char *dir) {
#ifdef _WIN32
    const char *args[] = { self_path(), "--cbang", "build", dir, NULL };
    HANDLE child = cb_spawn(self_path(), args, NULL, NULL, NULL, NULL);
    if (child) {
        SetPriorityClass(child, IDLE_PRIORITY_CLASS);
        CloseHandle(child);
    }
#else
    pid_t pid = fork();
    if (pid != 0) return;
    setsid();
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); }
    for (int fd = 3; fd < 256; fd++) close(fd);
    setpriority(PRIO_PROCESS, 0, 19);
#ifdef __APPLE__
    setpriority(PRIO_DARWIN_PROCESS, 0, PRIO_DARWIN_BG);
#endif
    _exit(build_fresh(dir, 0));
#endif
}

/* a running copy of the program, as an apply goes along */
typedef struct {
    const char *dir;                    /* DIR, or DIR@N */
    const char *who;                    /* begins what is said about it, when there are several */
    char lib[17], code[17], schema[17], assets[17];       /* its library, and its source */
    int floor, migration, migrates_same, prewarm, failed;
    char *layout, *reply;
    CompileResult res;
    int built_as;                       /* the copy whose build it shares: one that ran the same version */
} Running;

/* DIR@N changes a single copy, but migrate.cbang belongs to them all.
 * Keep it until the last copy reaches the new source. */
static int other_copy_needs_migration(const char *dir, int number, const char *source) {
    int numbers[CB_MAX_COPIES], n = cb_copies(dir, numbers, CB_MAX_COPIES);
    for (int i = 0; i < n; i++) {
        if (numbers[i] == number) continue;
        char lib[17], code[17], schema[17], assets[17];
        if (!running_version(xfmt("%s@%d", dir, numbers[i]), lib, code, schema, assets) ||
            strcmp(code, source)) return 1;
    }
    return 0;
}

/* The editor may have saved the next migration while we were compiling.
 * Archive the conversion that ran, and leave any new work in place. */
static void archive_migration(const char *dir, const char *path, const CompileResult *used) {
    char *mdir = xfmt("%s/binary/migrations", dir);
    char *dest = xfmt("%s/%s.cbang", mdir, used->code_hash);
#ifdef _WIN32
    cb_mkdir(mdir);
#else
    mkdir(mdir, 0755);
#endif
    size_t len = strlen(used->used_migrate), n;
    char *current = read_file(path, &n);
    if (current && n == len && !memcmp(current, used->used_migrate, len)) {
#ifdef _WIN32
        int moved = !cb_rename(path, dest);
#else
        int moved = !rename(path, dest);
#endif
        if (moved) printf("migrate.cbang was used and moved to %s\n", dest);
        else fprintf(stderr, "warning: cannot move migrate.cbang to %s; remove it before the next change\n", dest);
    } else {
        if (write_file(dest, used->used_migrate, len))
            fprintf(stderr, "warning: cannot archive the migration in %s\n", dest);
        if (file_exists(path)) printf("note: migrate.cbang was left in place: it changed during apply\n");
    }
    free(current);
}

static int cmd_apply(const char *arg, int check_only, int quick) {
    static Running run[CB_MAX_COPIES];
    int numbers[CB_MAX_COPIES], number, n = 0, failed = 0;
    const char *dir = cb_plain_dir(arg, &number);
    int copies = number ? 1 : cb_copies(dir, numbers, CB_MAX_COPIES);
    int all_light = 1;
    if (number) numbers[0] = number;
    for (int i = 0; i < copies; i++) {
        Running *r = &run[n];
        r->dir = numbers[i] == 1 ? dir : xfmt("%s@%d", dir, numbers[i]);
        r->who = copies > 1 ? xfmt("%s@%d: ", dir, numbers[i]) : "";
        if (!running_version(r->dir, r->lib, r->code, r->schema, r->assets) || cb_client(r->dir, "schema", 1, &r->layout)) continue;
        all_light &= running_light;
        r->floor = running_floor;
        r->migration = running_migration_v2;
        r->migrates_same = running_same;
        r->prewarm = running_prewarm;
        r->built_as = n++;
    }
    if (check_only || !n) test_build(dir);
    else if (all_light) setenv("CBANG_LIGHT", "1", 0);
    if (check_only || !n) {
        Running *r = n ? &run[0] : NULL;
        CompileResult res;
        if (cb_compile(dir, r ? r->lib : NULL, r ? r->code : NULL, r ? r->schema : NULL, r ? r->layout : NULL, r ? r->floor : 0, &res)) {
            fputs(cb_diag.p ? cb_diag.p : "", stderr);
            fprintf(stderr, "cbang: does not compile\n");
            return 1;
        }
        printf("ok: compiles (version %s)%s\n", res.code_hash, r ? "" : "; not running, start it with `cbang DIR`");
        return 0;
    }
    char *migrate_path = xfmt("%s/changeable/migrate.cbang", dir), assets_new[17] = "";
    const CompileResult *used = NULL;
    int schema_changed = 0, swapped = 0, same = 0;
    for (int i = 0; i < n; i++) {
        Running *r = &run[i];
        for (int j = 0; j < i; j++)
            if (run[j].built_as == j && !strcmp(run[j].code, r->code) && !strcmp(run[j].schema, r->schema) && (!run[j].res.has_c || !strcmp(run[j].lib, r->lib)) && run[j].floor == r->floor) r->built_as = j;
        if (r->built_as != i) {
            r->res = run[r->built_as].res;
            r->failed = run[r->built_as].failed;
        } else if (cb_compile(dir, r->lib, r->code, r->schema, r->layout, r->floor, &r->res)) {
            fputs(cb_diag.p ? cb_diag.p : "", stderr);
            cb_diag.n = 0;
            r->failed = 1;
        }
        if (r->failed) {
            fprintf(stderr, "%scbang: not applied; the running program is unchanged\n", r->who);
            failed = 1;
            continue;
        }
        if (r->res.migration_v2 && !r->migration) {
            fprintf(stderr, "%scbang: renames, graph access and recursive migration helpers require a newer holder; the running program is unchanged\n", r->who);
            failed = r->failed = 1;
            continue;
        }
        if (r->res.same_layout && !r->migrates_same) {
            fprintf(stderr, "%scbang: migrate.cbang changes values and the layout stays, which the cbang running this program cannot do yet; "
                            "use cbang upgrade first, or give what changes its meaning a new name. The running program is unchanged\n", r->who);
            failed = r->failed = 1;
            continue;
        }
        /* assets are part of the change: snapshot them now so both switch on one tick */
        if (!assets_new[0] && cb_snapshot_assets(dir, assets_new)) {
            fputs(cb_diag.p ? cb_diag.p : "", stderr);
            fprintf(stderr, "cbang: not applied; the running program is unchanged\n");
            return 1;
        }
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
        if (!r->prewarm && (strcmp(r->res.source_hash, r->code) || strcmp(assets_new, r->assets)))
            cb_prewarm_legacy(dir, r->res.lib_path, assets_new);
#endif
        if (!strcmp(r->res.source_hash, r->code) && !strcmp(assets_new, r->assets)) { same++; continue; }
        if (cb_client(r->dir, xfmt("swap %s %s", !strcmp(r->res.source_hash, r->code) ? "0000000000000000" : r->res.code_hash, assets_new), 1, &r->reply)) {
            fprintf(stderr, "%scbang: the program stopped before the change could be applied\n", r->who);
            failed = 1;
            continue;
        }
        printf("%s%s", r->who, r->reply);
        if (r->res.notes && !strncmp(r->reply, "ok", 2)) printf("%s", r->res.notes);
        if (strncmp(r->reply, "ok", 2)) { failed = 1; r->reply = NULL; continue; }
        swapped++;
        if (r->res.used_migrate) used = &r->res;
        schema_changed |= r->res.schema_changed || r->res.has_c;
    }
    if (same == n) {
        printf("ok: nothing changed\n");
        if (file_exists(migrate_path)) printf("note: migrate.cbang was left in place: it runs with a change of the source\n");
        return 0;
    }
    if (!swapped) return 1;
    if (used && !failed && (!number || !other_copy_needs_migration(dir, number, used->source_hash))) {
        archive_migration(dir, migrate_path, used);
    } else if (used) {
        printf("note: migrate.cbang was left in place: not every copy has changed yet\n");
    } else if (file_exists(migrate_path)) {
        printf("note: migrate.cbang was not needed for this change and was left in place\n");
    }
    for (int i = 0; i < n; i++)
        if (run[i].reply) report_after_swap(run[i].dir, run[i].reply, quick, run[i].who);
    if (schema_changed && !getenv("CBANG_NO_BACKGROUND_BUILD")) {
        printf("a fresh start's build of this version is being made in the background, at low priority\n");
        fflush(stdout);
        build_fresh_later(dir);
    }
    return failed;
}

/* every running copy's answer, each after its name when there are several */
static int cmd_status(const char *arg) {
    int number, numbers[CB_MAX_COPIES];
    char *dir = cb_plain_dir(arg, &number);
    int n = number ? 0 : cb_copies(dir, numbers, CB_MAX_COPIES), told = 0;
    if (n < 2) {
        if (n == 1 && numbers[0] != 1) printf("%s@%d: ", dir, numbers[0]);
        return cb_client(n == 1 && numbers[0] != 1 ? xfmt("%s@%d", dir, numbers[0]) : arg, "status", 0, NULL) ? -1 : 0;
    }
    for (int i = 0; i < n; i++) {
        char *reply = NULL;
        if (cb_client(xfmt("%s@%d", dir, numbers[i]), "status", 1, &reply)) continue;
        printf("%s@%d: %s", dir, numbers[i], reply);
        told++;
    }
    return told ? 0 : -1;
}

/* --allow pty,clipboard,files,microphone,unsafe */
static int allowed(const char *list) {
    int all = 0;
    while (*list) {
        size_t n = strcspn(list, ",");
        if (n == 3 && !strncmp(list, "pty", 3)) all |= CB_ALLOW_PTY;
        else if (n == 9 && !strncmp(list, "clipboard", 9)) all |= CB_ALLOW_CLIPBOARD;
        else if (n == 5 && !strncmp(list, "files", 5)) all |= CB_ALLOW_FILES;
        else if (n == 10 && !strncmp(list, "microphone", 10)) all |= CB_ALLOW_MICROPHONE;
        else if (n == 6 && !strncmp(list, "unsafe", 6)) all |= CB_ALLOW_UNSAFE;
        else return -1;
        list += n;
        if (*list == ',') list++;
    }
    return all ? all : -1;
}

/* A copy of cbang that is some program's own, under that program's name: with NAME.start beside it (in
 * Resources, for an application on macOS), what is in that file, an argument on each line, comes before what
 * it is given. `--cbang` first makes it cbang all the same. */
static void own_start(int *argc, char ***argv) {
    if (*argc > 1 && !strcmp((*argv)[1], "--cbang")) {
        (*argv)[1] = (*argv)[0];
        (*argc)--;
        (*argv)++;
        return;
    }
    const char *self = self_path(), *slash = strrchr(self, '/');
#ifdef _WIN32
    if (cb_bundle()) return;
    FILE *f = cb_fopen(xfmt("%s.start", self), "r");
#else
    FILE *f = fopen(xfmt("%s.start", self), "r");
#endif
#ifdef __APPLE__
    if (!f && slash) f = fopen(xfmt("%.*s/../Resources/%s.start", (int)(slash - self), self, slash + 1), "r");
#endif
    (void)slash;
    if (!f) return;
    char line[4096];
    char **all = xalloc(((size_t)*argc + 66) * sizeof *all);
    int n = 0;
    all[n++] = (*argv)[0];
    const char *home = getenv("HOME");
    while (n < 65 && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) all[n++] = home && !strncmp(line, "~/", 2) ? xfmt("%s%s", home, line + 1) : xstrdup(line);
    }
    fclose(f);
    for (int i = 1; i < *argc; i++) all[n++] = (*argv)[i];
    all[n] = NULL;
    *argc = n;
    *argv = all;
}

#ifdef __APPLE__
extern char **environ;
int posix_spawnattr_setprocesstype_np(posix_spawnattr_t *, const int);      /* libsystem's, declared nowhere public */

/* What a background service starts is a background process too, and so is all that one starts: slow threads and
 * late timers for as long as it lives. A program with a window begins again in place, as an application. */
static void be_an_app(int argc, char **argv) {
    static const char *mark = "CBANG_LEFT_BACKGROUND";
    int again = getenv(mark) != NULL;
    unsetenv(mark);
    if (again || qos_class_self() > QOS_CLASS_UTILITY) return;
    char **all = xalloc(((size_t)argc + 2) * sizeof *all);
    all[0] = argv[0];
    all[1] = "--cbang";
    memcpy(all + 2, argv + 1, (size_t)argc * sizeof *all);      /* with the NULL */
    setenv(mark, "1", 1);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETEXEC);
    posix_spawnattr_setprocesstype_np(&at, 0x100);              /* POSIX_SPAWN_PROC_TYPE_APP_DEFAULT */
    posix_spawn(NULL, self_path(), NULL, &at, all, environ);
    posix_spawnattr_destroy(&at);                               /* it cannot: go on as this is */
    unsetenv(mark);
    free(all);
}
#endif

#ifdef __linux__
#include <sys/prctl.h>
#endif
#ifndef _WIN32
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
/* cbang --main FILE.c... DIR [-- ARGS]: DIR's code with the main() of a C file that is no part of it, for tests
 * and tools. Other files stand in for what the program defines. A process of its own runs it. */
static int cmd_main(int argc, char **argv) {
    char **files = NULL;
    int n = 0, i = 2;
    for (; i < argc; i++) {
        size_t len = strlen(argv[i]);
        if (len < 3 || strcmp(argv[i] + len - 2, ".c")) break;
        char *whole = realpath(argv[i], NULL);
        if (!whole) { fprintf(stderr, "cbang: there is no %s\n", argv[i]); return 126; }
        PUSH(files, n, whole);
    }
    if (!n || i >= argc || (i + 1 < argc && strcmp(argv[i + 1], "--"))) { fprintf(stderr, "usage: cbang --main FILE.c [MORE.c ...] DIR [-- ARGS]\n"); return 126; }
    const char *dir = argv[i], *said = getenv("CBANG_MAIN_FLAGS");
    Buf flags = { 0 };
    buf_puts(&flags, "");
    char here[4096], *save, *list = xstrdup(said ? said : "");
    if (!getcwd(here, sizeof here)) return 126;
    for (char *w = strtok_r(list, " \t\n", &save); w; w = strtok_r(NULL, " \t\n", &save)) {        /* -I from here, not from changeable/ */
        if (!strncmp(w, "-I", 2) && w[2] && w[2] != '/') buf_printf(&flags, " '-I%s/%s'", here, w + 2);
        else buf_printf(&flags, " %s", w);
    }
    CompileResult res;
    memset(&res, 0, sizeof res);
    if (cb_compile_main(dir, n, files, flags.p, &res)) {
        fputs(cb_diag.p ? cb_diag.p : "", stderr);
        fprintf(stderr, "cbang: %s does not compile with %s\n", argv[2], dir);
        return 126;
    }
    fflush(NULL);
    pid_t me = getpid(), pid = fork();
    if (!pid) {
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        if (getppid() != me) _exit(126);
        if (res.tls) {
            const char *was = getenv("GLIBC_TUNABLES");
            setenv("GLIBC_TUNABLES", xfmt("%s%sglibc.rtld.optional_static_tls=%ld", was ? was : "", was && *was ? ":" : "", res.tls + 16384), 1);
        }
        char **to = NULL;
        int k = 0;
        PUSH(to, k, "cbang");
        PUSH(to, k, "--cbang");
        PUSH(to, k, "--run-main");
        PUSH(to, k, res.lib_path);
        PUSH(to, k, xfmt("%d", res.lib_fd));
        PUSH(to, k, (char *)dir);
        PUSH(to, k, argv[2]);
        for (int a = i + 2; a < argc; a++) PUSH(to, k, argv[a]);
        PUSH(to, k, NULL);
        execv(self_path(), to);
        _exit(126);
    }
    signal(SIGINT, SIG_IGN);            /* its to act on; this waits for it */
    signal(SIGQUIT, SIG_IGN);
    int st = 126 << 8;
    if (pid > 0) while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    if (res.once) unlink(res.lib_path);
    if (WIFSIGNALED(st)) {
        fprintf(stderr, "cbang: %s: %s\n", argv[2], strsignal(WTERMSIG(st)));
        return 128 + WTERMSIG(st);
    }
    return WEXITSTATUS(st);
}

int main(int argc, char **argv) {
#else
int cb_main(int argc, char **argv) {
#endif
    struct timespec began;
    clock_gettime(CLOCK_MONOTONIC, &began);
    own_start(&argc, &argv);
    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) { usage(); return argc < 2; }
    const char *cmd = argv[1];
    /* these are about one running copy */
    static const char *about[] = { "errors", "quit", "perf", "audio", "gpu", "net", "pty", "decoder", "prop", "dump", "step", "shot", "wav", "record", "record-stop",
                                   "key", "mouse", "wheel", "button", "window", "type", NULL };
    for (int i = 0; about[i] && argc > 2; i++)
        if (!strcmp(cmd, about[i])) argv[2] = (char *)one(argv[2]);
    if (!strcmp(cmd, "status")) {
        if (argc != 3) { usage(); return 1; }
        if (cmd_status(argv[2])) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }
    if (!strcmp(cmd, "prop")) {
        if (argc != 4 && argc != 5) { usage(); return 1; }
        char *reply = NULL;
        if (cb_client(argv[2], argc == 5 ? xfmt("prop %s %s", argv[3], argv[4]) : xfmt("prop %s", argv[3]), 0, &reply)) {
            fprintf(stderr, "cbang: %s is not running\n", argv[2]);
            return 1;
        }
        return !strncmp(reply, "failed:", 7);
    }
    if (!strcmp(cmd, "perf") && argc == 4 && !strcmp(argv[3], "reset")) {
        if (cb_client(argv[2], "perf reset", 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }
    if (!strcmp(cmd, "dump")) {
        if (argc < 3) { usage(); return 1; }
        Buf request = { 0 };
        buf_puts(&request, argc == 3 ? "dump" : "globals");
        for (int i = 3; i < argc; i++) {
            if (!*argv[i] || strpbrk(argv[i], " \t\n\r") || request.n + 1 + strlen(argv[i]) >= 2047) {
                fprintf(stderr, "cbang: invalid or too long list of globals\n");
                return 1;
            }
            buf_puts(&request, " ");
            buf_puts(&request, argv[i]);
        }
        char *reply = NULL;
        if (cb_client(argv[2], request.p, 1, &reply)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        int failed = !reply[0] || !strncmp(reply, "failed:", 7);
        fputs(reply, failed ? stderr : stdout);
        free(reply);
        free(request.p);
        return failed;
    }
    static const char *simple[] = { "errors", "quit", "perf", "audio", "gpu", "net", "pty", "decoder", NULL };
    for (int i = 0; simple[i]; i++) {
        if (strcmp(cmd, simple[i])) continue;
        if (argc != 3) { usage(); return 1; }
        if (cb_client(argv[2], cmd, 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }
#ifdef _WIN32
    if (!strcmp(cmd, "--main") || !strcmp(cmd, "--run-main") || !strcmp(cmd, "upgrade") ||
        !strcmp(cmd, "--receive-upgrade")) {
        fprintf(stderr, "cbang: %s is unavailable on Windows\n", cmd);
        return 1;
    }
#else
    if (!strcmp(cmd, "--main")) return cmd_main(argc, argv);
    if (!strcmp(cmd, "--run-main") && argc >= 6) return cb_run_main(argv[2], atoi(argv[3]), argv[4], argc - 5, argv + 5);
#endif
    if (!strcmp(cmd, "apply") || !strcmp(cmd, "check")) {
        int quick = argc == 4 && !strcmp(argv[3], "--quick");
        if (argc != 3 && !quick) { usage(); return 1; }
        return cmd_apply(argv[2], !strcmp(cmd, "check"), quick);
    }
#ifndef _WIN32
    if (!strcmp(cmd, "upgrade")) {
        if (argc != 3) { usage(); return 1; }
        return cb_upgrade(argv[2], -1);
    }
    if (!strcmp(cmd, "--receive-upgrade") && argc == 4 && atoi(argv[3]) >= 3)
        return cb_upgrade(argv[2], atoi(argv[3]));
#endif
#ifdef __linux__
    if (!strcmp(cmd, "build-windows")) {
        if (argc != 3) { usage(); return 1; }
        if (!cb_build_windows(argv[2])) return 0;
        fputs(cb_diag.p ? cb_diag.p : "cbang: Windows build failed\n", stderr);
        return 1;
    }
#endif
    if (!strcmp(cmd, "build")) {
        if (argc != 3) { usage(); return 1; }
        return build_fresh(argv[2], 1);
    }
    if (!strcmp(cmd, "compile") && argc == 3) {         /* for a start (holder.c), which says what is wrong itself */
        CompileResult res;
        int rc = cb_compile(argv[2], NULL, NULL, NULL, NULL, 0, &res);
        if (rc == -CB_CC_KILLED) {
            fputs(cb_diag.p, stderr);
            return CB_CC_KILLED;
        }
        return rc != 0;
    }
    if (!strcmp(cmd, "emit")) {
        if (argc != 3) { usage(); return 1; }
        char *c = cb_emit_only(argv[2]);
        if (!c) { fputs(cb_diag.p ? cb_diag.p : "", stderr); return 1; }
        fputs(c, stdout);
        return 0;
    }
    if (!strcmp(cmd, "record-stop")) {
        if (argc != 3) { usage(); return 1; }
        char *reply = NULL;
        if (cb_client(argv[2], cmd, 0, &reply)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return strncmp(reply, "ok", 2) != 0;
    }
    if (!strcmp(cmd, "step") || !strcmp(cmd, "shot") || !strcmp(cmd, "wav") || !strcmp(cmd, "record")) {
        if (argc != 4) { usage(); return 1; }
        const char *arg = argv[3];
#ifdef _WIN32
        if (strcmp(cmd, "step") && !(arg = cb_abspath(arg))) return 1;
#else
        char abs[4096];
        if (strcmp(cmd, "step") && arg[0] != '/') {
            char cwd[2048];
            if (!getcwd(cwd, sizeof cwd)) return 1;
            snprintf(abs, sizeof abs, "%s/%s", cwd, arg);
            arg = abs;
        }
#endif
        char *reply = NULL;
        if (cb_client(argv[2], xfmt("%s %s", cmd, arg), 0, &reply)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return strncmp(reply, "ok", 2) != 0;
    }
    if (!strcmp(cmd, "key")) {
        if (argc != 5) { usage(); return 1; }
        int code = key_code(argv[3]);
        if (code < 0 || (strcmp(argv[4], "0") && strcmp(argv[4], "1"))) {
            fprintf(stderr, "cbang: usage: cbang key DIR KEY 0|1, where KEY is a name such as KEY_LEFT or KEY_A\n");
            return 1;
        }
        if (cb_client(argv[2], xfmt("key %d %s", code, argv[4]), 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }

    if (!strcmp(cmd, "mouse") || !strcmp(cmd, "wheel") || !strcmp(cmd, "button")) {
        if (argc != 5) { usage(); return 1; }
        const char *a = argv[3];
        if (!strcmp(cmd, "button")) {
            static const char *names[] = { "", "MOUSE_LEFT", "MOUSE_MIDDLE", "MOUSE_RIGHT", "MOUSE_BACK", "MOUSE_FORWARD" };
            for (int i = 1; i <= 5; i++)
                if (!strcmp(a, names[i])) a = xfmt("%d", i);
        }
        if (cb_client(argv[2], xfmt("%s %s %s", cmd, a, argv[4]), 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }
    if (!strcmp(cmd, "window")) {       /* for tests: `cbang window DIR hide|show` takes the window off the screen and back */
        if (argc != 4) { usage(); return 1; }
        if (cb_client(argv[2], xfmt("window %s", argv[3]), 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }
    if (!strcmp(cmd, "type")) {
        if (argc != 4) { usage(); return 1; }
        if (cb_client(argv[2], xfmt("type %s", argv[3]), 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }

    RunOpts o = { 0 };
    o.started_ms = (double)began.tv_sec * 1000.0 + (double)began.tv_nsec / 1e6;
    o.fps = 60;
    o.width = 320;
    o.height = 240;
    o.scale = 3;
    const char *dir = NULL;
    o.own = calloc((size_t)argc + 1, sizeof *o.own);
    if (!o.own) return 1;
    for (int i = 1, n = 0; i < argc; i++) {
        const char *a = argv[i];
        int first = i;
        if (!strcmp(a, "--headless")) o.headless = 1;
        else if (!strcmp(a, "--terminal")) o.headless = o.terminal = 1;
        else if (!strcmp(a, "--paused")) o.paused = 1;
        else if (!strcmp(a, "--ticks") && i + 1 < argc) o.ticks = atol(argv[++i]);
        else if (!strcmp(a, "--fps") && i + 1 < argc) o.fps = atoi(argv[++i]);
        else if (!strcmp(a, "--scale") && i + 1 < argc) o.scale = atoi(argv[++i]);
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &o.width, &o.height) != 2) { usage(); return 1; }
        } else if (!strcmp(a, "--many")) o.many = 1;
        else if (!strcmp(a, "--spare")) o.spare = 1;
        else if (!strcmp(a, "--spare-waits")) o.spare = 2;      /* what --spare starts */
        else if (!strcmp(a, "--bare")) o.bare = 1;
        else if (!strcmp(a, "--quiet")) o.quiet = 1;
        else if (!strcmp(a, "--hidden")) o.hidden = 1;
        else if (!strcmp(a, "--allow") && i + 1 < argc) {
            int what = allowed(argv[++i]);
            if (what < 0) { fprintf(stderr, "cbang: --allow takes pty, clipboard, files, microphone or unsafe, or several with commas between\n"); return 1; }
            o.allow |= what;
        } else if (!strcmp(a, "--class") && i + 1 < argc) {
            o.class = argv[++i];
            if (!*o.class || strlen(o.class) > 63 || strpbrk(o.class, " \t\n\r")) { fprintf(stderr, "cbang: --class takes a name without spaces, or two with a comma between\n"); return 1; }
        } else if (!strcmp(a, "--")) {
            o.argc = argc - i - 1;
            o.argv = argv + i + 1;
            break;
        } else if (a[0] == '-') { fprintf(stderr, "cbang: unknown option %s\n", a); usage(); return 1; }
        else if (!dir) { dir = a; continue; }
        else { usage(); return 1; }
        for (; first <= i; first++) o.own[n++] = argv[first];
    }
#ifdef _WIN32
    if (o.terminal || o.spare || (o.allow & CB_ALLOW_PTY)) {
        fputs("cbang: --terminal, --allow pty and --spare are unavailable on Windows\n", stderr);
        return 1;
    }
#endif
    if (o.spare && (!o.many || o.terminal || o.paused || o.ticks)) { fprintf(stderr, "cbang: --spare goes with --many, and not with --terminal, --paused or --ticks\n"); return 1; }
    if (!dir) { usage(); return 1; }
    if (o.width < 1 || o.height < 1 || o.width > 8192 || o.height > 8192 || o.scale < 1 || o.scale > 32 || o.fps < 0) {
        fprintf(stderr, "cbang: size, scale or fps out of range\n");
        return 1;
    }
#ifdef __APPLE__
    if (!o.headless) be_an_app(argc, argv);
#endif
#ifdef _WIN32
    if (!cb_bundle())
#endif
    if (o.headless && !o.terminal) test_build(dir);
    return cb_run(dir, &o);
}
