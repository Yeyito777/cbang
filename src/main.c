#include "cbang.h"
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>

static void usage(void) {
    fputs(
        "cbang runs a C! program and lets you change it while it runs.\n"
        "\n"
        "  cbang DIR [options]    compile DIR/changeable and run it\n"
        "      --headless         no window (the pixel buffer still exists)\n"
        "      --paused           tick only when told to with `cbang step`\n"
        "      --ticks N          stop after N ticks\n"
        "      --fps N            ticks per second (default 60; 0 = as fast as possible)\n"
        "      --size WxH         pixel buffer size (default 320x240)\n"
        "      --scale N          window pixels per buffer pixel (default 3)\n"
        "  cbang apply DIR        swap the running program to the current source, then report\n"
        "                         whether the new code is returning Errors (--quick: do not wait)\n"
        "  cbang upgrade DIR      hand running memory to this cbang (see UPGRADE.md)\n"
        "  cbang check DIR        compile only, report errors\n"
        "  cbang build DIR        build what a fresh start of DIR runs, so that it starts without compiling\n"
        "  cbang status DIR       source and build ids, layout id and tick of the running program\n"
        "  cbang dump DIR [NAME ...]  print live memory or just the named globals\n"
        "  cbang errors DIR       uncaught Errors since the last swap\n"
        "  cbang perf DIR [reset] how long ticks, frames and swaps take\n"
        "  cbang step DIR N       run N ticks (with --paused)\n"
        "  cbang shot DIR FILE    write the pixel buffer to FILE as PPM\n"
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
        "  cbang record DIR FILE  start a Metal canvas and stereo sound recording (MP4)\n"
        "  cbang record-stop DIR  finish the current recording\n"
#endif
        "  cbang audio DIR        how much sound was pushed, its peak and rms\n"
        "  cbang gpu DIR          the GPU canvas, frames, draws and live objects\n"
        "  cbang net DIR          sockets, connections and traffic\n"
        "  cbang wav DIR FILE     write the last 4 seconds of sound to FILE\n"
        "  cbang key DIR KEY 0|1  press (1) or release (0) a key, e.g. KEY_LEFT, KEY_A, KEY_F5\n"
        "  cbang mouse DIR X Y    move the pointer, in buffer pixels\n"
        "  cbang button DIR B 0|1 press or release MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT, ...\n"
        "  cbang wheel DIR DX DY  turn the scroll wheel\n"
        "  cbang type DIR TEXT    type text, as text_input sees it\n"
        "  cbang quit DIR         stop the running program\n"
        "  cbang emit DIR         print the generated C\n",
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

static int running_migration_v2, running_prewarm;
static int running_floor = 5;       /* what the running game's holder offers; holders older than level 6 do not say */

static int running_version(const char *dir, char source[17], char schema[17], char assets[17]) {
    char *reply = NULL;
    if (cb_client(dir, "status", 1, &reply)) return 0;
    char *c = strstr(reply, "source="), *s = strstr(reply, "schema="), *a = strstr(reply, "assets="), *f = strstr(reply, "floor=");
    if (!c || !s || !a) return 0;
    running_prewarm = strstr(reply, " prewarm=1") != NULL;
    running_migration_v2 = strstr(reply, " migration=2") != NULL;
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
static void report_after_swap(const char *dir, const char *swap_reply, int quick) {
    const char *at = strstr(swap_reply, "at tick ");
    long swapped = at ? atol(at + 8) : -1, now = swapped;
    if (quick || swapped < 0) return;
    for (int waited = 0; waited < 1500; waited += 50) {
        usleep(50000);
        now = running_tick(dir);
        if (now < 0) { printf("the program stopped right after the change\n"); return; }
        if (now - swapped >= 30) break;
        if (waited >= 150 && now == swapped) break;         /* not ticking: paused, nothing to wait for */
    }
    char *errors = NULL;
    if (cb_client(dir, "errors", 1, &errors)) return;
    if (!strncmp(errors, "no uncaught", 11)) {
        if (now > swapped) printf("after %ld ticks of the new code: no Errors\n", now - swapped);
    } else {
        printf("after %ld ticks of the new code, tick is returning Errors (the game keeps running; whatever follows the failing call in tick is skipped):\n%s",
               now - swapped, errors);
    }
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
    mkdir(bin, 0755);
    int lock = open(xfmt("%s/build.lock", bin), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock >= 0) flock(lock, LOCK_EX);
    int rc = 0;
    if (!cb_compile_cached(dir, &res)) {
        if (say) printf("already built (version %s), by another build that finished %.1f s after this one began\n", res.code_hash, secs() - t0);
    } else if (cb_compile(dir, NULL, NULL, 0, &res)) {
        if (say) {
            fputs(cb_diag.p ? cb_diag.p : "", stderr);
            fprintf(stderr, "cbang: does not compile\n");
        }
        rc = 1;
    } else if (say) {
        printf("%s (version %s) in %.1f s\n", res.cached ? "already built" : "built", res.code_hash, secs() - t0);
    }
    if (lock >= 0) close(lock);     /* lets go of the lock */
    return rc;
}

/* After a change that moved the memory's layout, the running code is a build
 * for migrating, not the one a fresh start loads. That one is built here, in a
 * process of its own at the lowest priority (on a Mac, on the cores the game is
 * not using), after the swap and its report, and with nothing tied to this
 * command's output, so nothing waits for it. */
static void build_fresh_later(const char *dir) {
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
}

static int cmd_apply(const char *dir, int check_only, int quick) {
    char code[17], schema[17], assets_now[17], assets_new[17] = "";
    int running = running_version(dir, code, schema, assets_now);
    CompileResult res;
    char *layout = NULL;
    if (running && cb_client(dir, "schema", 1, &layout)) running = 0;
    if (cb_compile(dir, running ? schema : NULL, layout, running ? running_floor : 0, &res)) {
        fputs(cb_diag.p ? cb_diag.p : "", stderr);
        fprintf(stderr, running && !check_only ? "cbang: not applied; the running program is unchanged\n" : "cbang: does not compile\n");
        return 1;
    }
    if (running && res.migration_v2 && !running_migration_v2) {
        fprintf(stderr, "cbang: renames, graph access and recursive migration helpers require a newer holder; the running program is unchanged\n");
        return 1;
    }
    char *migrate_path = xfmt("%s/changeable/migrate.cbang", dir);
    if (check_only || !running) {
        printf("ok: compiles (version %s)%s\n", res.code_hash, running ? "" : "; not running, start it with `cbang DIR`");
        return 0;
    }
    /* assets are part of the change: snapshot them now so both switch on one tick */
    if (cb_snapshot_assets(dir, assets_new)) {
        fputs(cb_diag.p ? cb_diag.p : "", stderr);
        fprintf(stderr, "cbang: not applied; the running program is unchanged\n");
        return 1;
    }
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
    if (!running_prewarm && (strcmp(res.source_hash, code) || strcmp(assets_new, assets_now)))
        cb_prewarm_legacy(dir, res.lib_path, assets_new);
#endif
    if (!strcmp(res.source_hash, code) && !strcmp(assets_new, assets_now)) {
        printf("ok: nothing changed\n");
        return 0;
    }
    char *reply = NULL;
    if (cb_client(dir, xfmt("swap %s %s", !strcmp(res.source_hash, code) ? "0000000000000000" : res.code_hash, assets_new), 1, &reply)) {
        fprintf(stderr, "cbang: the program stopped before the change could be applied\n");
        return 1;
    }
    fputs(reply, stdout);
    if (strncmp(reply, "ok", 2)) return 1;
    report_after_swap(dir, reply, quick);
    if (res.used_migrate) {
        /* a migration runs once; keep a copy and clear the way for the next change */
        char *mdir = xfmt("%s/binary/migrations", dir);
        mkdir(mdir, 0755);
        char *dest = xfmt("%s/%s.cbang", mdir, res.code_hash);
        if (rename(migrate_path, dest) == 0) printf("migrate.cbang was used and moved to %s\n", dest);
    } else if (file_exists(migrate_path)) {
        printf("note: migrate.cbang was not needed for this change and was left in place\n");
    }
    if (res.schema_changed && !getenv("CBANG_NO_BACKGROUND_BUILD")) {
        printf("a fresh start's build of this version is being made in the background, at low priority\n");
        fflush(stdout);
        build_fresh_later(dir);
    }
    return 0;
}

int main(int argc, char **argv) {
    struct timespec began;
    clock_gettime(CLOCK_MONOTONIC, &began);
    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) { usage(); return argc < 2; }
    const char *cmd = argv[1];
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
    static const char *simple[] = { "status", "errors", "quit", "perf", "audio", "gpu", "net", NULL };
    for (int i = 0; simple[i]; i++) {
        if (strcmp(cmd, simple[i])) continue;
        if (argc != 3) { usage(); return 1; }
        if (cb_client(argv[2], cmd, 0, NULL)) { fprintf(stderr, "cbang: %s is not running\n", argv[2]); return 1; }
        return 0;
    }
    if (!strcmp(cmd, "apply") || !strcmp(cmd, "check")) {
        int quick = argc == 4 && !strcmp(argv[3], "--quick");
        if (argc != 3 && !quick) { usage(); return 1; }
        return cmd_apply(argv[2], !strcmp(cmd, "check"), quick);
    }
    if (!strcmp(cmd, "upgrade")) {
        if (argc != 3) { usage(); return 1; }
        return cb_upgrade(argv[2], -1);
    }
    if (!strcmp(cmd, "--receive-upgrade") && argc == 4 && atoi(argv[3]) >= 3)
        return cb_upgrade(argv[2], atoi(argv[3]));
    if (!strcmp(cmd, "build")) {
        if (argc != 3) { usage(); return 1; }
        return build_fresh(argv[2], 1);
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
        char abs[4096];
        if (strcmp(cmd, "step") && arg[0] != '/') {
            char cwd[2048];
            if (!getcwd(cwd, sizeof cwd)) return 1;
            snprintf(abs, sizeof abs, "%s/%s", cwd, arg);
            arg = abs;
        }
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
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless")) o.headless = 1;
        else if (!strcmp(a, "--paused")) o.paused = 1;
        else if (!strcmp(a, "--ticks") && i + 1 < argc) o.ticks = atol(argv[++i]);
        else if (!strcmp(a, "--fps") && i + 1 < argc) o.fps = atoi(argv[++i]);
        else if (!strcmp(a, "--scale") && i + 1 < argc) o.scale = atoi(argv[++i]);
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &o.width, &o.height) != 2) { usage(); return 1; }
        } else if (a[0] == '-') { fprintf(stderr, "cbang: unknown option %s\n", a); usage(); return 1; }
        else if (!dir) dir = a;
        else { usage(); return 1; }
    }
    if (!dir) { usage(); return 1; }
    if (o.width < 1 || o.height < 1 || o.width > 8192 || o.height > 8192 || o.scale < 1 || o.scale > 32 || o.fps < 0) {
        fprintf(stderr, "cbang: size, scale or fps out of range\n");
        return 1;
    }
    return cb_run(dir, &o);
}
