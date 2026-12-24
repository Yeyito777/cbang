/* spare.h: copies of a program started ahead of need (--spare). Part of holder.c.
 *
 * Most of what a start takes is the window, the GPU and the program's own init. With --spare a copy that
 * waits has done all of that, hidden. The next start with the same options takes it: the copy gets that
 * start's arguments, environment, directory, input and output, and is the program from then on, its window
 * shown. The start stays until the program ends, as if it were the program: it returns what it returned, and
 * a signal to it ends the program. It also starts the copy that waits next.
 *
 * Which copy waits is in one small file. On Linux there is one for each display and cgroup: a window can't move
 * to another display, and what ends or limits all that somebody started (a service) must not reach the window
 * of somebody else. A start in a service or scope of its own has none: no other start could take it. Whoever takes it renames that file first, so nobody else can. */

typedef struct { char stamp[64], options[17], source[17], assets[17]; } SpareKind;      /* a start and a copy have to agree on these */

static SpareKind spare_kind;
static int spare_waits;                 /* this copy waits to be taken */
static int taken_by = -1;               /* the connection to the start that took this copy */
static int tell_shown;                  /* it waits to hear of the first picture on the window */
static double spare_looked;
static char **own_options;              /* cbang's own arguments of this start, without the directory and the program's */

static void cgroup_read(char *out, size_t n) {
    int fd = open("/proc/self/cgroup", O_RDONLY | O_CLOEXEC);
    ssize_t got = fd < 0 ? 0 : read(fd, out, n - 1);
    if (fd >= 0) close(fd);
    out[got > 0 ? got : 0] = 0;
}

/* whether other starts come from where this one does: a login's session, or no systemd at all */
static int spare_shared(void) {
    char text[4096];
    cgroup_read(text, sizeof text);
    return getenv("CBANG_TEST_SPARE") || (!strstr(text, ".service") && (!strstr(text, ".scope") || strstr(text, "/session-")));    /* test hook: wherever it runs */
}

static void spare_slot(char *out, size_t n) {
    sock_name(prog_dir, 1, out, n);
    char *end = strrchr(out, '.'), place[18] = "";
#ifdef __linux__
    static const char *const names[] = { "DISPLAY", "WAYLAND_DISPLAY" };
    uint64_t h = FNV_SEED;
    char text[4096];
    for (int i = 0; i < 2; i++) {
        const char *v = getenv(names[i]);
        h = fnv1a(v ? v : "", v ? strlen(v) + 1 : 1, h);
    }
    cgroup_read(text, sizeof text);
    h = fnv1a(text, strlen(text), h);
    *place = '-';
    hash_hex(h, place + 1);
#endif
    if (end) snprintf(end, n - (size_t)(end - out), "%s.spare", place);
}

/* the copy and the process a slot names; 0 if it is not there, or not ours */
static int slot_read(const char *path, int *copy, int *pid) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    char text[64] = { 0 };
    int ok = fd >= 0 && !fstat(fd, &st) && st.st_uid == getuid() && read(fd, text, sizeof text - 1) > 0 && sscanf(text, "%d %d", copy, pid) == 2 && *copy >= 1 && *copy <= CB_MAX_COPIES && *pid > 1;
    if (fd >= 0) close(fd);
    return ok;
}

static int spare_connect(int copy) {
    char path[108];
    struct stat st;
    sock_name(prog_dir, copy, path, sizeof path);
    return stat(path, &st) || st.st_uid != getuid() ? -1 : sock_connect(path);
}

/* puts this copy's name into the slot; 0 if another that is alive has it */
static int slot_take(void) {
    char slot[108], mine[128], text[64];
    int copy, pid;
    spare_slot(slot, sizeof slot);
    snprintf(mine, sizeof mine, "%s.%d", slot, (int)getpid());
    int fd = open(mine, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600), n = snprintf(text, sizeof text, "%d %d\n", copy_no, (int)getpid()), ok = 0;
    if (fd < 0) return 0;
    if (write(fd, text, (size_t)n) == n)
        for (int i = 0; i < 3 && !ok; i++) {
            if (!link(mine, slot)) { ok = 1; break; }
            if (errno != EEXIST) break;
            if (slot_read(slot, &copy, &pid) && !kill(pid, 0)) break;
            unlink(slot);                       /* of one that is gone */
        }
    close(fd);
    unlink(mine);
    return ok;
}

static int slot_mine(void) {
    char slot[108];
    int copy, pid;
    spare_slot(slot, sizeof slot);
    return slot_read(slot, &copy, &pid) && copy == copy_no && pid == (int)getpid();
}

/* this very cbang, as a file: a copy started by an older one is not taken */
static void exe_stamp(char *out, size_t n) {
    struct stat st;
    if (stat(self_path(), &st)) { snprintf(out, n, "gone"); return; }
    snprintf(out, n, "%llu:%lld:%lld", (unsigned long long)st.st_ino, (long long)st.st_mtime, (long long)st.st_size);
}

static void spare_know(char **options, int n) {
    uint64_t h = FNV_SEED;
    for (int i = 0; i < n; i++)
        if (strcmp(options[i], "--spare") && strcmp(options[i], "--spare-waits")) h = fnv1a(options[i], strlen(options[i]) + 1, h);
    hash_hex(h, spare_kind.options);
    exe_stamp(spare_kind.stamp, sizeof spare_kind.stamp);
}

/* The process that will be the next to wait is told of in SLOT.next, until it does. A start that finds none waiting
 * is served sooner by one that is on its way than by starting from nothing. One start can have it. */
static void spare_coming(pid_t pid) {
    char slot[108], path[128], text[32];
    spare_slot(slot, sizeof slot);
    snprintf(path, sizeof path, "%s.next", slot);
    if (!pid) { unlink(path); return; }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600), n = snprintf(text, sizeof text, "1 %d\n", (int)pid);
    if (fd < 0) return;
    if (write(fd, text, (size_t)n) != n) unlink(path);
    close(fd);
}

/* waits for one on its way; whether there may be one now */
static int spare_await(const char *slot) {
    char path[128], mine[144];
    int copy, pid, there = 0;
    struct stat st;
    snprintf(path, sizeof path, "%s.next", slot);
    snprintf(mine, sizeof mine, "%s.%d", path, (int)getpid());
    if (rename(path, mine)) return 0;
    if (slot_read(mine, &copy, &pid) && !stat(mine, &st) && time(NULL) - st.st_mtime < 5)
        for (double until = now_ms() + 3000; !(there = !stat(slot, &st)) && now_ms() < until && !kill(pid, 0); ) {
            struct timespec d = { 0, 2000000 };
            nanosleep(&d, NULL);
        }
    unlink(mine);
    return there;
}

/* starts the copy that waits next: with a session, input and output of its own, in no hurry */
static void spare_start(void) {
    char *argv[80], *log = xfmt("%s/binary/spare.log", prog_dir);
    int n = 0;
    argv[n++] = (char *)self_path();
    argv[n++] = "--cbang";
    argv[n++] = (char *)prog_dir;
    for (int i = 0; own_options[i] && n < 78; i++) argv[n++] = !strcmp(own_options[i], "--spare") ? "--spare-waits" : own_options[i];
    argv[n] = NULL;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    sigset_t none, usual;
    sigemptyset(&none);
    sigemptyset(&usual);
    sigaddset(&usual, SIGPIPE);
    sigaddset(&usual, SIGINT);
    sigaddset(&usual, SIGTERM);
    sigaddset(&usual, SIGHUP);
    sigaddset(&usual, SIGCHLD);                         /* spare_use() ignores it: the copy would never learn how a program in a pty ended */
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_init(&at);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &usual);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    pid_t pid;
    if (posix_spawn(&pid, self_path(), &fa, &at, argv, environ)) fprintf(stderr, "cbang: cannot start a copy of %s to wait\n", prog_dir);
    else spare_coming(pid);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    free(log);
}

/* The program has started. A copy that is to wait says so; a start that asked for one and found none has it made now. */
static void spare_ready(void) {
    if (run_opts->spare == 1) { spare_start(); return; }
    if (run_opts->spare != 2) return;
    const char *slow = getenv("CBANG_TEST_SPARE_SLOW_MS");      /* test hook: one that takes its time to start */
    if (slow) usleep((useconds_t)atoi(slow) * 1000);
    if (!slot_take()) { fprintf(stderr, "cbang: another copy of %s waits already\n", prog_dir); spare_waits = 0; set_quit(); return; }
    spare_coming(0);
    spare_looked = now_ms();
}

/* ---- the copy that waits ---- */

static int read_all(int fd, void *p, size_t n) {
    for (size_t at = 0; at < n; ) {
        ssize_t r = read(fd, (char *)p + at, n - at);
        if (r <= 0) return -1;
        at += (size_t)r;
    }
    return 0;
}

/* three descriptors, with one byte */
static int fds_recv(int fd, int fds[3]) {
    char byte;
    struct iovec io = { &byte, 1 };
    union { char room[CMSG_SPACE(3 * sizeof(int))]; struct cmsghdr align; } u;
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = u.room, .msg_controllen = sizeof u.room };
    if (recvmsg(fd, &m, 0) != 1) return -1;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if (!c || c->cmsg_type != SCM_RIGHTS || c->cmsg_len != CMSG_LEN(3 * sizeof(int))) return -1;
    memcpy(fds, CMSG_DATA(c), 3 * sizeof(int));
    return 0;
}

static int fds_send(int fd) {
    char byte = 'f';
    int fds[3];
    int null = open("/dev/null", O_RDWR | O_CLOEXEC);
    for (int i = 0; i < 3; i++) fds[i] = fcntl(i, F_GETFD) < 0 ? null : i;
    struct iovec io = { &byte, 1 };
    union { char room[CMSG_SPACE(3 * sizeof(int))]; struct cmsghdr align; } u;
    memset(&u, 0, sizeof u);
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = u.room, .msg_controllen = sizeof u.room };
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(3 * sizeof(int));
    memcpy(CMSG_DATA(c), fds, 3 * sizeof(int));
    ssize_t r = sendmsg(fd, &m, 0);
    if (null >= 0) close(null);
    return r == 1 ? 0 : -1;
}

/* A start asks for this copy: `take` and what it is, then its input and output, then N arguments, its
 * directory and its environment, each ended by a zero byte. Returns 1 if the connection stays open. */
static int spare_taken(int fd, const char *line) {
    SpareKind k;
    long size;
    int nargs;
    unsigned mask;
    const char *no = NULL;
    if (sscanf(line, "take %63s %16s %16s %16s %d %o %ld", k.stamp, k.options, k.source, k.assets, &nargs, &mask, &size) != 7 || size < 1 || size > 1 << 26 || nargs < 0 || nargs > 1 << 16) no = "failed: what?\n";
    else if (!spare_waits) no = "failed: it does not wait\n";
    else if (strcmp(k.options, spare_kind.options)) no = "other\n";
    else if (strcmp(k.stamp, spare_kind.stamp) || strcmp(k.source, cur.m->source_hash) || strcmp(k.assets, assets ? assets->id : "none")) no = "old\n";
    if (no) {
        if (write(fd, no, strlen(no)) < 0) { }
        if (*no == 'o') {               /* it waits on for a start that wants it, or makes room for a newer one */
            if (no[1] == 'l' || !slot_take()) { spare_waits = 0; set_quit(); }
        }
        return 0;
    }
    int in[3];
    char *p = malloc((size_t)size + 1);
    if (!p || fds_recv(fd, in) || read_all(fd, p, (size_t)size)) { free(p); spare_waits = 0; set_quit(); return 0; }      /* that start is gone, and the slot with it */
    p[size] = 0;
    /* p stays: the arguments and the environment are in it */
    int texts = 0, at = 0;
    for (long i = 0; i < size; i++) texts += !p[i];
    char **v = calloc((size_t)texts + 2, sizeof *v);
    if (!v || texts < nargs + 1) { free(v); free(p); spare_waits = 0; set_quit(); return 0; }
    for (long i = 0; i < size && at < texts; i += (long)strlen(p + i) + 1) v[at++] = p + i;
    char *dir = v[nargs], **env = calloc((size_t)(texts - nargs), sizeof *env);
    v[nargs] = NULL;
    if (!env) { free(v); free(p); spare_waits = 0; set_quit(); return 0; }
    memcpy(env, v + nargs + 1, (size_t)(texts - nargs - 1) * sizeof *env);
    environ = env;                      /* another thread may be looking at the old one, which stays */
    umask((mode_t)(mask & 0777));
    if (chdir(dir) && getenv("HOME") && chdir(getenv("HOME"))) { }
    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < 3; i++) { dup2(in[i], i); if (in[i] > 2) close(in[i]); }
    run_opts->argc = nargs;
    run_opts->argv = v;
    desk_args(nargs, v);
    spare_waits = 0;
    taken_by = fd;
#ifdef __linux__
    struct ucred who;
    socklen_t len = sizeof who;
    if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &len)) desk_started_by(who.pid);
#endif
    char ok[32];
    int n = snprintf(ok, sizeof ok, "ok %d\n", copy_no);
    if (write(fd, ok, (size_t)n) < 0) { }
    __atomic_store_n(&tell_shown, 1, __ATOMIC_SEQ_CST);
    if (!run_opts->hidden) floor_window_show(1);
    cb_notify();
    return 1;
}

/* once a minute: a copy that the slot no longer names will never be taken */
static void spare_look(void) {
    if (!spare_waits || now_ms() - spare_looked < 60000) return;
    spare_looked = now_ms();
    if (!slot_mine()) { spare_waits = 0; set_quit(); }
}

/* called when a picture of the program's own is on the window (floor.c) */
void cb_pictured(void) {
    if (__atomic_load_n(&tell_shown, __ATOMIC_RELAXED) && __atomic_exchange_n(&tell_shown, 0, __ATOMIC_SEQ_CST) &&
        write(taken_by, "shown\n", 6) < 0) { }
}

static void spare_ended(int status) {
    if (taken_by >= 0) {
        char text[32];
        int n = snprintf(text, sizeof text, "exit %d\n", status);
        if (write(taken_by, text, (size_t)n) < 0) { }
        close(taken_by);
    }
    if (run_opts->spare == 2 && slot_mine()) {
        char slot[108];
        spare_slot(slot, sizeof slot);
        unlink(slot);
    }
}

/* ---- the start that takes it ---- */

static volatile sig_atomic_t told_to_end;
static void end_it(int sig) { (void)sig; told_to_end = 1; }

static int send_all(int fd, const char *p, size_t n) {
    for (size_t at = 0; at < n; ) {
        ssize_t r = write(fd, p + at, n - at);
        if (r <= 0) return -1;
        at += (size_t)r;
    }
    return 0;
}

/* 0 to 255, what the program returned, if a waiting copy was taken; -1 if this start has to do it all itself */
static int spare_use(RunOpts *o) {
    char slot[108], claim[128];
    int copy, pid;
    spare_slot(slot, sizeof slot);
    snprintf(claim, sizeof claim, "%s.%d", slot, (int)getpid());
    if (rename(slot, claim) && (!spare_await(slot) || rename(slot, claim))) return -1;
    int there = slot_read(claim, &copy, &pid);
    unlink(claim);
    int fd = there ? spare_connect(copy) : -1;
    if (fd < 0) return -1;
    CompileResult now;
    char assets_id[17] = "none", cwd[4096];
    if (cb_compile_cached(prog_dir, &now) && !now.source_hash[0]) snprintf(now.source_hash, sizeof now.source_hash, "none");
    if (cb_snapshot_assets(prog_dir, assets_id)) snprintf(assets_id, sizeof assets_id, "none");
    Buf b = { 0 };
    for (int i = 0; i < o->argc; i++) buf_putn(&b, o->argv[i], strlen(o->argv[i]) + 1);
    const char *dir = getcwd(cwd, sizeof cwd) ? cwd : "/";
    buf_putn(&b, dir, strlen(dir) + 1);
    for (char **e = environ; *e; e++) if (**e) buf_putn(&b, *e, strlen(*e) + 1);
    mode_t mask = umask(0);
    umask(mask);
    char *head = xfmt("take %s %s %s %s %d %o %ld\n", spare_kind.stamp, spare_kind.options, now.source_hash, assets_id, o->argc, (unsigned)mask, (long)b.n), answer[64];
    size_t n = 0;
    signal(SIGPIPE, SIG_IGN);
    /* it says no as soon as it has read the first line */
    int sent = !send_all(fd, head, strlen(head)) && !fds_send(fd) && !send_all(fd, b.p, b.n);
    free(b.p);
    while (n < sizeof answer - 1 && read(fd, answer + n, 1) == 1 && answer[n] != '\n') n++;
    answer[n] = 0;
    if (!sent || strncmp(answer, "ok ", 3)) {
        close(fd);
        if (!strcmp(answer, "other")) o->spare = 0;     /* it waits on, for others */
        return -1;
    }
    struct sigaction act;
    memset(&act, 0, sizeof act);
    act.sa_handler = end_it;
    static const int ends[] = { SIGINT, SIGTERM, SIGHUP };
    for (int i = 0; i < 3; i++) {
        struct sigaction was;
        if (!sigaction(ends[i], NULL, &was) && was.sa_handler != SIG_IGN) sigaction(ends[i], &act, NULL);
    }
    signal(SIGCHLD, SIG_IGN);                           /* nobody asks how the next one ended */
    const char *name = xfmt("%s@%d", prog_dir, copy);
    char left[32];
    int k = 0, next = 0, status = 1;                    /* 1: it went without a word */
    /* The next copy to wait is started once this one's first picture is on the screen, and a little after:
     * not while it still needs the machine. At the latest after a second. */
    double begins = now_ms() + 1000;
    for (;;) {
        if (told_to_end) { told_to_end = 0; cb_client(name, "quit", 1, NULL); }
        double wait = begins - now_ms();
        if (!next && wait <= 0) { spare_start(); next = 1; }
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, next ? -1 : (int)wait + 1) <= 0) continue;
        ssize_t r = read(fd, left + k, sizeof left - 1 - (size_t)k);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        k += (int)r;
        left[k] = 0;
        char *line = left, *end;
        for (; (end = strchr(line, '\n')); line = end + 1) {
            if (!strncmp(line, "shown", 5)) begins = fmin(begins, now_ms() + 40);
            sscanf(line, "exit %d", &status);
        }
        k = (int)strlen(line);
        memmove(left, line, (size_t)k + 1);
        if (k == sizeof left - 1) break;
    }
    if (!next) spare_start();
    return status;
}
