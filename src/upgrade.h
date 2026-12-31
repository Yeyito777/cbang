/* Included by holder.c. A live, one-use checkpoint, between holders on the
 * same machine. Only the candidate ever reads memory from a socket. The
 * original holder retains its library, pools, devices and listener until the
 * candidate has validated everything and acknowledged receipt of the listener. */
#include <limits.h>

static int retired, restoring;
static char expected[512];
int cb_restoring(void) { return restoring; }

static int exact(int fd, void *data, size_t n, int load) {
    char *p = data;
    while (n) {
        ssize_t r = load ? read(fd, p, n) : write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

typedef struct { int fd, load; uint64_t sum; } Stream;

static int transfer(Stream *s, void *data, size_t n) {
    if (exact(s->fd, data, n, s->load)) return -1;
    /* Same host, word at a time so large arrays cost one multiply per word. */
    uint8_t *p = data;
    while (n >= 8) {
        uint64_t word;
        memcpy(&word, p, 8);
        s->sum = (s->sum ^ word) * 1099511628211ULL;
        p += 8;
        n -= 8;
    }
    s->sum = fnv1a(p, n, s->sum);
    return 0;
}

/* Both ends know the allocation's exact size. Skip untouched regions, which
 * are also untouched zero pages in the recipient. */
static int pages(Stream *s, uint8_t *p, size_t n) {
    static const uint8_t zeros[65536];
    while (n) {
        size_t len = n < sizeof zeros ? n : sizeof zeros;
        uint8_t used = !s->load && memcmp(p, zeros, len);
        if (transfer(s, &used, 1) || used > 1 || (used && transfer(s, p, len))) return -1;
        p += len;
        n -= len;
    }
    return 0;
}

static int pool_transfer(Stream *s, CbPool *p) {
    uint32_t meta[] = {p->hi, p->live, p->nfree};
    if (transfer(s, meta, sizeof meta)) return -1;
    uint32_t hi = meta[0], live = meta[1], nf = meta[2];
    if (live > hi || nf > hi - live || hi > mem_limit / p->slot_size || hi == UINT32_MAX) return -1;
    if (!hi) return 0;
    if (s->load) {
        if (!pool_reserve(p, hi, 1, &mem_used)) return -1;
        p->hi = hi;
        p->live = live;
        if (nf) {
            p->free_cap = p->nfree = nf;
            p->free_list = malloc((size_t)nf * sizeof *p->free_list);
            if (!p->free_list) return -1;
        }
    }
    if (transfer(s, p->gens, (size_t)hi * sizeof *p->gens) ||
        (nf && transfer(s, p->free_list, (size_t)nf * sizeof *p->free_list))) return -1;
    if (s->load) {
        uint32_t count = 0;
        for (uint32_t i = 0; i < hi; i++) {
            if (!p->gens[i] || p->gens[i] > 0xfffffff0u) return -1;
            count += p->gens[i] & 1u;
        }
        if (count != live) return -1;
        /* Mark each reusable dead slot odd temporarily to reject duplicates.
         * Retired slots and dead slots lost to an allocation failure stay dead. */
        for (uint32_t i = 0; i < nf; i++) {
            uint32_t j = p->free_list[i];
            if (j >= hi || (p->gens[j] & 1u) || p->gens[j] >= 0xfffffff0u) return -1;
            p->gens[j]++;
        }
        for (uint32_t i = 0; i < nf; i++) p->gens[p->free_list[i]]--;
    }
    for (size_t i = 0; i < hi; ) {
        size_t slots = 1u << p->shift;
        if (slots > hi - i) slots = hi - i;
        if (pages(s, pool_slot(p, (uint32_t)i), slots * p->slot_size)) return -1;
        i += slots;
    }
    return 0;
}

/* Check the actual C layout too. cbang's schema alone doesn't describe
 * offsets, padding or pool order across compiler versions. */
static uint64_t layout_id(void) {
    const CbModule *m = cur.m;
    uint64_t h = fnv1a(m->schema_hash, strlen(m->schema_hash), FNV_SEED);
    for (int i = 0; i < m->ntypes; i++) {
        const CbType *t = &m->types[i];
        h = fnv1a(t->name, strlen(t->name) + 1, h);
        h = fnv1a(&t->size, sizeof t->size, h);
        for (int j = 0; j < t->nfields; j++) {
            const CbField *f = &t->fields[j];
            uint32_t desc[] = { f->offset, f->elem_size, f->count, f->kind, (uint32_t)f->ref };
            h = fnv1a(f->name, strlen(f->name) + 1, h);
            h = fnv1a(desc, sizeof desc, h);
        }
    }
    return h;
}

static int64_t program_ms(void);
static void upgrade_info(char out[512]) {
    RunOpts *o = run_opts;
    snprintf(out, 512, "v2 %d %d %ld %d %d %d %d %lld %zu %d %ld %s %s %s %016llx %d %d %.63s",
             o->headless, paused, o->ticks, tick_hz, o->width, o->height, o->scale,
             (long long)tick_budget, mem_limit, floor_level(), (long)getpid(),
             cur.m->code_hash, cur.m->schema_hash, assets->id, (unsigned long long)layout_id(),
             o->allow | (floor_hidden() ? 1 << 16 : 0) | (o->bare ? 1 << 17 : 0), o->many, o->class && *o->class ? o->class : "-");
}

/* What holders since protocol v2 pass on as well: the arguments, the title and
 * properties, the clock's sleeps and the generations of closed ptys. */
typedef struct { double slept; uint32_t ptys[64], shape, len; } Extra;
static int upgrade_v2;          /* as the original speaks */

static void put_text(Buf *b, const char *t) { buf_putn(b, t, strlen(t) + 1); }

static const char *take_text(char **at, const char *end) {
    char *t = *at, *z = t < end ? memchr(t, 0, (size_t)(end - t)) : NULL;
    if (!z) return NULL;
    *at = z + 1;
    return t;
}

static int extra_transfer(Stream *s) {
    Extra x = { 0 };
    Buf b = { 0 };
    buf_puts(&b, "");
    if (!s->load) {
        x.slept = clock_sleep_ms();
        x.shape = (uint32_t)floor_shape();
        if (pty_generations(x.ptys, 0)) return -1;
        x.ptys[0] = decode_serial(0);           /* there is no pty 0 */
        for (int i = 0; i < desk_arg_count(); i++) { put_text(&b, "arg"); put_text(&b, desk_arg(i)); }
        /* A paused program may be quit before its next call to closing(). */
        if (asks_closing) { put_text(&b, "closing"); put_text(&b, "1"); }
        /* upgrade-info carries the current rate. Following a different
         * display needs the request and the original --fps fallback too. */
        if (window_rate >= 0) {
            put_text(&b, "window-rate");
            put_text(&b, xfmt_tmp("%d/%d", window_rate, run_opts->fps));
        }
        if (floor_title()) { put_text(&b, "title"); put_text(&b, floor_title()); }
        if (floor_asked(0)) { put_text(&b, "class"); put_text(&b, floor_asked(0)); }
        if (floor_asked(1)) { put_text(&b, "window"); put_text(&b, floor_asked(1)); }
        if (floor_asked(2)) { put_text(&b, "sound"); put_text(&b, floor_asked(2)); }
        const char *name, *text;
        for (int i = 0, v; (v = desk_prop_at(i, &name, &text)) >= 0; i++) {
            put_text(&b, "prop");
            put_text(&b, xfmt_tmp("%d", v));
            put_text(&b, name);
            put_text(&b, text);
        }
        x.len = (uint32_t)b.n;
    }
    if (transfer(s, &x, sizeof x) || x.len > 16u << 20) return -1;
    if (s->load && !(b.p = realloc(b.p, x.len + 1))) return -1;
    if (transfer(s, b.p, x.len)) return -1;
    if (!s->load) { free(b.p); return 0; }
    decode_serial(x.ptys[0]);
    x.ptys[0] = 0;
    if (pty_generations(x.ptys, 1)) return -1;
    slept_ms = x.slept;
    char *at = b.p, *end = b.p + x.len;
    const char *kind, *title = NULL;
    char **argv = NULL;
    int argc = 0;
    while ((kind = take_text(&at, end))) {
        const char *a = take_text(&at, end);
        if (!a) return -1;
        if (!strcmp(kind, "arg")) {
            char **more = realloc(argv, (size_t)(argc + 1) * sizeof *argv);
            if (!more) return -1;
            argv = more;
            argv[argc++] = (char *)a;
        } else if (!strcmp(kind, "closing")) asks_closing = 1;
        else if (!strcmp(kind, "window-rate")) {
            int rate;
            long long fallback;
            if (run_opts->headless || sscanf(a, "%4d/%10lld", &rate, &fallback) != 2 ||
                !valid_window_rate(rate) || fallback < 0 || fallback > INT_MAX) return -1;
            window_rate = rate;
            run_opts->fps = (int)fallback;
        } else if (!strcmp(kind, "title")) title = a;
        else if (!strcmp(kind, "class")) floor_ask_again(0, a);
        else if (!strcmp(kind, "window")) floor_ask_again(1, a);
        else if (!strcmp(kind, "sound")) floor_ask_again(2, a);
        else if (!strcmp(kind, "prop")) {
            const char *name = take_text(&at, end), *text = take_text(&at, end);
            if (!name || !text) return -1;
            desk_prop_put(name, text, atoi(a));
        }
    }
    desk_args(argc, argv);              /* these point into b.p, which stays */
    floor_dress(title, (int)x.shape);
    return 0;
}

/* One descriptor, in one message. The receiver won't accept any connections
 * until the original confirms it has stopped accepting them. */
static int listener(int fd, int load) {
    union { struct cmsghdr align; char buf[CMSG_SPACE(sizeof(int))]; } control = {0};
    char byte = 'L';
    struct iovec iov = {&byte, 1};
    struct msghdr msg = {0};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof control.buf;
    if (load && (recvmsg(fd, &msg, 0) != 1 || byte != 'L' || (msg.msg_flags & MSG_CTRUNC))) return -1;
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    if (!c) return -1;
    if (load) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS || c->cmsg_len != CMSG_LEN(sizeof(int))) return -1;
        memcpy(&srv, CMSG_DATA(c), sizeof srv);
        struct sockaddr_un addr = {0};
        socklen_t len = sizeof addr;
        if (getsockname(srv, (struct sockaddr *)&addr, &len) || addr.sun_family != AF_UNIX ||
            strncmp(addr.sun_path, sock_path, sizeof addr.sun_path)) return -1;
        fcntl(srv, F_SETFD, FD_CLOEXEC);
        return 0;
    }
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof srv);
    memcpy(CMSG_DATA(c), &srv, sizeof srv);
    return sendmsg(fd, &msg, 0) == 1 ? 0 : -1;
}

/* Long enough for a busy machine to make a large game's textures and pipelines anew; one that dies is known of at once. */
static void upgrade_timeout(int fd) {
    struct timeval tv = { 45, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

static int checkpoint(int fd, DeviceState *d, int load) {
    Stream s = {fd, load, FNV_SEED};
    RunOpts *o = run_opts;
    uint64_t tick = tick_no;
    uint32_t *fb = load ? NULL : floor_resume(d, 0);
    if (transfer(&s, &tick, sizeof tick) || tick > LONG_MAX / 1000 ||
        transfer(&s, d, sizeof *d)) return -1;
    if (load) fb = floor_resume(d, 1);
    if (!fb || pages(&s, (uint8_t *)fb, (size_t)o->width * o->height * sizeof *fb) ||
        pages(&s, ctx.state, cur.m->types[cur.m->state_type].size)) return -1;
    for (int i = 0; i < cur.m->ntypes; i++)
        if (i != cur.m->state_type && pool_transfer(&s, &ctx.pools[i])) return -1;
    if ((!load || upgrade_v2) && extra_transfer(&s)) return -1;
    uint64_t checksum = s.sum;
    if (exact(fd, &checksum, sizeof checksum, load) || checksum != s.sum) return -1;
    if (load) tick_no = (long)tick;
    return 0;
}

static void offer_upgrade(int fd, char *arg, Buf *reply) {
    char actual[512];
    upgrade_info(actual);
    if (!arg || (arg[0] != '0' && arg[0] != '1') || strcmp(arg + 1, actual) ||
        pend.active || apply_state == 1 || quitting() || __atomic_load_n(&want_restart, __ATOMIC_RELAXED)) {
        buf_puts(reply, "refused: busy or changed since upgrade began\n");
        return;
    }
    if (held_fd[0] >= 0 || held_fd[1] >= 0) { buf_puts(reply, "refused: it holds a file lock\n"); return; }
    later_settle();
    DeviceState *d = calloc(1, sizeof *d);
    if (!d) { buf_puts(reply, "refused: out of memory\n"); return; }
    int live = gpu_resume_devices(d, 0);
    if (cfiles_stay) buf_puts(reply, "refused: it has C files, whose memory cannot go to another process\n");
    else if (cur.places) buf_puts(reply, "refused: its memory holds pointers, which mean nothing to another process\n");
    else if (term_in_use()) buf_puts(reply, "refused: it has a terminal, which only the process started there can keep\n");
    else if (pty_live()) buf_puts(reply, "refused: programs are running in its ptys\n");
    else if (decode_live() || opus_live()) buf_puts(reply, "refused: it has decoders open\n");
    else if (mic_live()) buf_puts(reply, "refused: it has the microphone open\n");
    else if (net_resume(d, 0)) buf_puts(reply, "refused: network sockets or addresses are in use\n");
    else if (live && *arg != '1') buf_puts(reply, "refused: live GPU objects require bool cbang_restore()\n");
    else {
        upgrade_timeout(fd);
        char ready;
        if (!exact(fd, "C", 1, 0) && !checkpoint(fd, d, 0) && !listener(fd, 0) &&
            !exact(fd, &ready, 1, 1) && ready == 'R' && !quitting() && !exact(fd, "G", 1, 0)) {
            retired = 1;
            set_quit();
        }
    }
    free(d);
}

typedef int (*Restore)(CbCtx *, uint8_t *);

static int restore_devices(Restore restore) {
    if (!restore) return 0;
    restoring = 1;
    for (int i = 0; i < 256 && !quitting(); i++) {
        uint8_t done = 0;
        ctx.budget = tick_budget;
        ctx.err_code = 0;
        ctx.err_fn = NULL;
        memset(ctx.depth, 0, (size_t)cur.m->ndepth * sizeof *ctx.depth);
        int e = restore(&ctx, &done);
        gpu_tick_end(0);
        if (e || quitting() || __atomic_load_n(&want_restart, __ATOMIC_RELAXED)) {
            if (e) {
                fprintf(stderr, "cbang: cbang_restore returned %s on call %d", err_name(cur.m, e), i + 1);
                if (ctx.err_fn) fprintf(stderr, " in %s at line %d", ctx.err_fn, ctx.err_line);
                fputc('\n', stderr);
            }
            return -1;
        }
        if (done) { restoring = 0; return 0; }
    }
    return -1;
}

/* Called by the candidate on its game thread, after the floor, library and
 * game stack are all available. No callback runs in the original holder. */
static int receive_upgrade(void) {
    Restore restore = (Restore)dlsym(cur.dl, "cbang_restore_v1");
    char command[600];
    snprintf(command, sizeof command, "upgrade %d%s\n", restore != NULL, expected);
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", sock_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr)) return -1;
    upgrade_timeout(fd);
    char answer = 0;
    if (exact(fd, command, strlen(command), 0) || exact(fd, &answer, 1, 1)) return -1;
    if (answer != 'C') {
        char why[256] = {0};
        if (read(fd, why, sizeof why - 1) > 0) fprintf(stderr, "%c%s", answer, why);
        return -1;
    }
    DeviceState *d = calloc(1, sizeof *d);
    if (!d || checkpoint(fd, d, 1) || listener(fd, 1) ||
        net_resume(d, 1) || gpu_resume_devices(d, 1)) return -1;
    free(d);
    if (run_opts->headless) floor_set_virtual_ms(program_ms());
    if (restore_devices(restore) || quitting() || exact(fd, "R", 1, 0) ||
        exact(fd, &answer, 1, 1) || answer != 'G') return -1;
    close(fd);
    exact(report_fd, "Y", 1, 0);
    close(report_fd);
    report_fd = -1;
    return 0;
}

int cb_upgrade(const char *dir, int report) {
    if (report < 0) {
        /* A new executable, not forked window-system state. Keep diagnostics in
         * a private log and wait only until handoff, even with captured stdout. */
        int fds[2];
        if (pipe(fds)) return 1;
        char *log = xfmt("%s/binary/upgrade-XXXXXX", cb_plain_dir(dir, NULL));
        int out = mkstemp(log);
        if (out < 0) { fprintf(stderr, "cbang: cannot open upgrade log in %s/binary\n", dir); return 1; }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addclose(&fa, fds[0]);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, out, 1);
        posix_spawn_file_actions_adddup2(&fa, out, 2);
        posix_spawn_file_actions_addclose(&fa, out);
        char *argv[] = {(char *)self_path(), "--cbang", "--receive-upgrade", (char *)dir, xfmt("%d", fds[1]), NULL};
        pid_t pid;
        int rc = posix_spawn(&pid, self_path(), &fa, NULL, argv, environ);
        posix_spawn_file_actions_destroy(&fa);
        close(fds[1]);
        char ok;
        if (rc || exact(fds[0], &ok, 1, 1) || ok != 'Y') {
            lseek(out, 0, SEEK_SET);
            char buf[4096];
            ssize_t n;
            while ((n = read(out, buf, sizeof buf)) > 0) fwrite(buf, 1, (size_t)n, stderr);
            fprintf(stderr, "cbang: upgrade failed (log %s)\n", log);
            return 1;
        }
        printf("ok: upgraded to pid %ld, log %s\n", (long)pid, log);
        return 0;
    }

    setsid();
    report_fd = report;
    fcntl(report, F_SETFD, FD_CLOEXEC);
    char *info = NULL;
    RunOpts o = {0};
    long long budget;
    long pid;
    int level;
    char code[17], schema[17], aid[17];
    unsigned long long layout;
    int version = 0;
    static char class[64];
    int got = cb_client(dir, "upgrade-info", 1, &info) || strlen(info) >= sizeof expected ? 0 :
        sscanf(info, "v%d %d %d %ld %d %d %d %d %lld %zu %d %ld %16s %16s %16s %llx %d %d %63s", &version,
               &o.headless, &o.paused, &o.ticks, &o.fps, &o.width, &o.height, &o.scale,
               &budget, &mem_limit, &level, &pid, code, schema, aid, &layout, &o.allow, &o.many, class);
    if (!(version == 1 && got >= 16) && !(version == 2 && got == 19)) got = 0;
    upgrade_v2 = version == 2;
    if (upgrade_v2 && strcmp(class, "-")) o.class = class;
    o.hidden = o.allow >> 16 & 1;
    o.bare = o.allow >> 17 & 1;
    o.allow &= 0xFFFF;
    if (!got ||
        o.width < 1 || o.width > 8192 || o.height < 1 || o.height > 8192 || o.scale < 1 ||
        o.scale > 32 || o.fps < 0 || budget <= 0 || level > floor_level()) {
        fprintf(stderr, "cbang: no compatible running holder (requires upgrade protocol v1 or v2 and equal or newer floor)\n");
        return 1;
    }
    strcpy(expected, info);
    tick_budget = budget;
    cb_sock_path(dir, sock_path, sizeof sock_path);
    dir = prog_dir = cb_plain_dir(dir, &copy_no);
    if (!copy_no) copy_no = 1;
    /* prepare installs driver-specific function pointers. They must
     * belong to the same driver that restores the handle generations. */
    unsafe_allowed = o.allow & CB_ALLOW_UNSAFE;
    if (gpu_configure() || prepare(dir)) return 1;
    if (cur.cfiles) { fprintf(stderr, "cbang: it has C files, whose memory cannot go to another process: it has to be started again\n"); return 1; }
    if (cur.places) { fprintf(stderr, "cbang: its memory holds pointers, which mean nothing to another process: it has to be started again\n"); return 1; }
    if (strcmp(schema, cur.m->schema_hash) || layout_id() != layout || strcmp(aid, assets->id)) {
        fprintf(stderr, "cbang: upgrade requires matching schema, layout and assets (apply edits separately)\n");
        return 1;
    }
    o.started_ms = now_ms();
    return cb_run(dir, &o);
}
