/* pty.c: other programs, run on a terminal of their own.
 *
 * A pty is a child process whose keyboard and screen are two streams of bytes
 * the C! program holds the other end of. What the bytes mean (escape codes,
 * scrolling, colours) is the program's business. Nothing here waits: a thread
 * for each pty moves bytes between the system and two queues, and another
 * waits for the child to end.
 *
 * This is the one device that reaches outside the program without limit: a
 * child can do whatever the user can. It works only in a program started with
 * `--allow pty`, so code that arrives over the network cannot run commands on
 * the machine of someone who started a game. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#ifdef _WIN32

static int allowed;
void pty_allow(int on) { allowed = on; }
int pty_live(void) { return 0; }
void pty_shutdown(void) { }
void pty_stats(Buf *b) { buf_puts(b, "ptys: unavailable on Windows\n"); }

int pty_generations(uint32_t gen[64], int load) {
    static uint32_t saved[64];
    for (int i = 0; i < 64; i++) if (gen[i] >= (1u << 19)) return -1;
    if (load) memcpy(saved, gen, sizeof saved);
    else memcpy(gen, saved, sizeof saved);
    return 0;
}

static int p_open(CbCtx *c, CbSlice args, int32_t nargs, CbSlice env, int32_t nenv, CbSlice dir, int32_t cols, int32_t rows, int32_t *out) {
    (void)c; (void)args; (void)nargs; (void)env; (void)nenv; (void)dir; (void)cols; (void)rows; (void)out;
    return allowed ? CB_E_NOTFOUND : CB_E_NOTALLOWED;
}

static int p_read(CbCtx *c, int32_t h, CbSlice dst, int32_t *out) {
    (void)c; (void)h; (void)dst; (void)out;
    return CB_E_BADHANDLE;
}

static int p_write(CbCtx *c, int32_t h, CbSlice data, int32_t n, int32_t *out) {
    (void)c; (void)h; (void)data; (void)n; (void)out;
    return CB_E_BADHANDLE;
}

static int p_resize(CbCtx *c, int32_t h, int32_t cols, int32_t rows, int32_t xp, int32_t yp) {
    (void)c; (void)h; (void)cols; (void)rows; (void)xp; (void)yp;
    return CB_E_BADHANDLE;
}

static int32_t p_queued(CbCtx *c, int32_t h) { (void)c; (void)h; return 0; }
static int32_t p_state(CbCtx *c, int32_t h) { (void)c; (void)h; return 0; }
static int32_t p_status(CbCtx *c, int32_t h) { (void)c; (void)h; return -1; }
static int32_t p_pid(CbCtx *c, int32_t h) { (void)c; (void)h; return 0; }

static int32_t p_dir(CbCtx *c, int32_t h, CbSlice dst) {
    (void)c; (void)h;
    if (dst.n) memset(dst.p, 0, dst.n);
    return 0;
}

static int p_close(CbCtx *c, int32_t h) { (void)c; (void)h; return CB_E_BADHANDLE; }

#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <util.h>
#else
#include <pty.h>
#include <sys/syscall.h>
#include <utmp.h>
#endif

#define MAX_PTY 64
#define OUT_CAP (256u << 10)     /* what the child printed and the program has not read; the child waits when it is full. What a
                                 * key does is seen after all of it: with 4 MB that was 0.15 s later while much was printed */
#define IN_CAP (48u << 20)      /* what the program wrote and the child has not taken */
#define MAX_ARGS 256
#define MAX_ENV 256

typedef struct { uint8_t *p; size_t cap, at, n; } Ring;

typedef struct {
    int live;                   /* the program holds a handle to it: changed by the game thread, under slots_mu */
    uint32_t gen;               /* game thread only */
    int busy;                   /* its threads have not both ended: the slot cannot be reused */
    int fd, wake[2];
    pid_t pid;
    pthread_mutex_t mu;
    Ring out, in;               /* out: from the child; in: to it */
    int closing;                /* the program let go of it */
    int ended;                  /* nothing more will come from the child */
    int exited, status;
} Pty;

static Pty ptys[MAX_PTY];
static pthread_mutex_t slots_mu = PTHREAD_MUTEX_INITIALIZER;    /* guards busy */
static int allowed;
static uint64_t bytes_out, bytes_in, opened;

void pty_allow(int on) { allowed = on; }

/* ---- queues of bytes; callers hold the pty's lock ---- */
static size_t ring_put(Ring *r, const uint8_t *src, size_t n, size_t max) {
    if (n > max - r->n) n = max - r->n;
    if (r->n + n > r->cap) {
        size_t cap = r->cap ? r->cap : 65536;
        while (cap < r->n + n) cap *= 2;
        uint8_t *p = malloc(cap);
        if (!p) { n = r->cap - r->n; if (!n) return 0; }
        else {
            size_t first = r->cap - r->at < r->n ? r->cap - r->at : r->n;
            if (r->n) {
                memcpy(p, r->p + r->at, first);
                memcpy(p + first, r->p, r->n - first);
            }
            free(r->p);
            r->p = p;
            r->cap = cap;
            r->at = 0;
        }
    }
    if (!n) return 0;
    size_t to = (r->at + r->n) % r->cap, first = r->cap - to < n ? r->cap - to : n;
    memcpy(r->p + to, src, first);
    memcpy(r->p, src + first, n - first);
    r->n += n;
    return n;
}

static size_t ring_peek(const Ring *r, uint8_t *dst, size_t n) {
    if (n > r->n) n = r->n;
    if (!n) return 0;
    size_t first = r->cap - r->at < n ? r->cap - r->at : n;
    memcpy(dst, r->p + r->at, first);
    memcpy(dst + first, r->p, n - first);
    return n;
}

static void ring_drop(Ring *r, size_t n) {
    r->n -= n;
    r->at = r->n ? (r->at + n) % r->cap : 0;
}

/* ---- a pty's two threads ---- */
static void nudge(Pty *t) {
    char b = 0;
    while (write(t->wake[1], &b, 1) < 0 && errno == EINTR) { }       /* full is fine: it is awake already */
}

/* callers hold slots_mu */
static void free_rings(Pty *t) {
    free(t->out.p);
    free(t->in.p);
    memset(&t->out, 0, sizeof t->out);
    memset(&t->in, 0, sizeof t->in);
}

/* One of the two threads is done. The one that moved bytes takes the
 * terminal with it: a child that is still running finds it gone. What was
 * printed last stays until the program has closed the pty. */
static void leave(Pty *t, int hang_up) {
    pthread_mutex_lock(&slots_mu);
    if (hang_up) { close(t->fd); t->fd = -1; }
    if (--t->busy == 0) {
        close(t->wake[0]);
        close(t->wake[1]);
        if (!t->live) free_rings(t);
    }
    pthread_mutex_unlock(&slots_mu);
}

static void *wait_main(void *arg) {
    Pty *t = arg;
    int status = 0;
    siginfo_t info;
    /* noticed first and collected under the lock, so its number cannot have become another process's when
     * drop() sends it a signal */
    while (waitid(P_PID, (id_t)t->pid, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) { }
    pthread_mutex_lock(&t->mu);
    while (waitpid(t->pid, &status, 0) < 0 && errno == EINTR) { }
    t->status = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 0;
    t->exited = 1;
    pthread_mutex_unlock(&t->mu);
    nudge(t);
    cb_notify();
    leave(t, 0);
    return NULL;
}

static int64_t clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void *move_main(void *arg) {
    Pty *t = arg;
    uint8_t *buf = malloc(65536);
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    for (;;) {
        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        pthread_mutex_lock(&t->mu);
        int closing = t->closing || !buf, exited = t->exited;
        size_t room = t->out.n < OUT_CAP ? OUT_CAP - t->out.n : 0, waiting = t->in.n;
        pthread_mutex_unlock(&t->mu);
        if (closing) break;
        FD_SET(t->wake[0], &rd);
        if (room) FD_SET(t->fd, &rd);
        if (waiting) FD_SET(t->fd, &wr);
        int top = (t->fd > t->wake[0] ? t->fd : t->wake[0]) + 1;
        /* Once the child has ended, what it printed last is still taken, and then the pty is over, unless
         * something it left in the background goes on printing. */
        struct timeval soon = { 0, 50000 };
        int got = select(top, &rd, &wr, NULL, exited && room ? &soon : NULL);
        if (got < 0) { if (errno == EINTR) continue; break; }
        if (got == 0) break;
        if (FD_ISSET(t->wake[0], &rd)) while (read(t->wake[0], buf, 64) == 64) { }
        if (FD_ISSET(t->fd, &rd)) {
            ssize_t n = read(t->fd, buf, room < 65536 ? room : 65536);
            if (n > 0) {
                pthread_mutex_lock(&t->mu);
                int was_empty = t->out.n == 0;
                ring_put(&t->out, buf, (size_t)n, OUT_CAP);
                pthread_mutex_unlock(&t->mu);
                if (was_empty) cb_notify();
            } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) break;    /* the last holder of the other end is gone */
        }
        if (FD_ISSET(t->fd, &wr)) {
            pthread_mutex_lock(&t->mu);
            size_t n = ring_peek(&t->in, buf, 65536);
            pthread_mutex_unlock(&t->mu);
            ssize_t put = write(t->fd, buf, n);
            pthread_mutex_lock(&t->mu);
            if (put > 0) ring_drop(&t->in, (size_t)put);
            else if (put < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ring_drop(&t->in, t->in.n);
            pthread_mutex_unlock(&t->mu);
        }
    }
    /* The pty is over a moment before the child is: how it ended is known first, unless it lives on without one. */
    for (int64_t until = clock_ms() + 500, left; (left = until - clock_ms()) > 0; ) {
        pthread_mutex_lock(&t->mu);
        int known = t->exited || t->closing;
        pthread_mutex_unlock(&t->mu);
        if (known) break;
        struct pollfd p = { .fd = t->wake[0], .events = POLLIN };
        if (poll(&p, 1, (int)left) > 0 && read(t->wake[0], (char[64]){ 0 }, 64) < 0) {}
    }
    free(buf);
    pthread_mutex_lock(&t->mu);
    t->ended = 1;
    pthread_mutex_unlock(&t->mu);
    cb_notify();
    leave(t, 1);
    return NULL;
}

/* ---- starting a child ---- */
static int runnable(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

/* the file a command name means, looked for along PATH as a shell would */
static int find_program(const char *name, const char *path, char *out, size_t cap) {
    if (strchr(name, '/')) return (size_t)snprintf(out, cap, "%s", name) < cap && runnable(out);
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    while (*path) {
        size_t n = strcspn(path, ":");
        if ((size_t)snprintf(out, cap, "%.*s%s%s", (int)n, path, n ? "/" : "", name) < cap && runnable(out)) return 1;
        path += n;
        if (*path) path++;
    }
    return 0;
}

/* splits n bytes of zero-separated texts; -1 if there are too many */
static int split(char *text, size_t n, char **out, int max) {
    int k = 0;
    for (size_t i = 0; i < n; i += strlen(text + i) + 1) {
        if (k == max) return -1;
        out[k++] = text + i;
    }
    return k;
}

extern char **environ;

/* the holder's environment with the program's changes: NAME=value sets, NAME alone removes */
static char **make_env(char **changes, int n) {
    int count = 0;
    while (environ[count]) count++;
    char **env = malloc((size_t)(count + n + 1) * sizeof *env);
    int k = 0;
    if (!env) return NULL;
    for (int i = 0; i < count; i++) {
        size_t len = strcspn(environ[i], "=");
        int replaced = 0;
        for (int j = 0; j < n && !replaced; j++) replaced = strcspn(changes[j], "=") == len && !strncmp(changes[j], environ[i], len);
        if (!replaced) env[k++] = environ[i];
    }
    for (int j = 0; j < n; j++) {
        size_t len = strcspn(changes[j], "=");
        int later = 0;                  /* the last change to a name counts */
        for (int i = j + 1; i < n && !later; i++) later = strcspn(changes[i], "=") == len && !strncmp(changes[i], changes[j], len);
        if (!later && changes[j][len] == '=') env[k++] = changes[j];
    }
    env[k] = NULL;
    return env;
}

static const char *env_get(char **env, const char *name) {
    size_t n = strlen(name);
    for (; *env; env++)
        if (!strncmp(*env, name, n) && (*env)[n] == '=') return *env + n + 1;
    return NULL;
}

/* Between fork and exec only calls that are safe in a process whose other
 * threads have vanished: everything else was made ready before. */
static void run_child(int slave, const char *dir, const char *file, char **argv, char **env, int max_fd) {
    static const int back[] = { SIGCHLD, SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGALRM, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU, SIGUSR1, SIGUSR2 };
    for (size_t i = 0; i < sizeof back / sizeof *back; i++) signal(back[i], SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    struct rlimit files;
    if (cb_files_before && !getrlimit(RLIMIT_NOFILE, &files)) { files.rlim_cur = (rlim_t)cb_files_before; setrlimit(RLIMIT_NOFILE, &files); }
    setsid();
    if (ioctl(slave, TIOCSCTTY, 0) < 0) _exit(126);
    dup2(slave, 0);
    dup2(slave, 1);
    dup2(slave, 2);
    int closed = 0;
#if defined(__linux__) && defined(SYS_close_range)
    closed = syscall(SYS_close_range, 3u, ~0u, 0u) == 0;
#endif
    for (int fd = 3; !closed && fd < max_fd; fd++) close(fd);
    if (*dir && chdir(dir) < 0) {       /* one that is gone: at home, else where the program is */
        const char *home = env_get(env, "HOME");
        if (home && chdir(home) < 0) { }
    }
    execve(file, argv, env);
    static const char why[] = "cbang: cannot run this program\r\n";
    if (write(2, why, sizeof why - 1) < 0) { }
    _exit(127);
}

static Pty *get(int32_t h) {
    uint32_t i = (uint32_t)h & 0xFFF, gen = (uint32_t)h >> 12;
    return h > 0 && i > 0 && i < MAX_PTY && ptys[i].live && ptys[i].gen == gen ? &ptys[i] : NULL;
}

static int copy_text(CbSlice s, int32_t n, char **out) {
    if (n < 0 || (uint32_t)n > s.n) return CB_E_BOUNDS;
    if (n > 1 << 20) return CB_E_TOOBIG;
    *out = malloc((size_t)n + 1);
    if (!*out) return CB_E_NOMEM;
    memcpy(*out, s.p, (size_t)n);
    (*out)[n] = 0;
    return 0;
}

static struct winsize size_of(int32_t cols, int32_t rows, int32_t xp, int32_t yp) {
#define FIT(v) (unsigned short)((v) < 0 ? 0 : (v) > 65535 ? 65535 : (v))
    struct winsize w = { .ws_row = FIT(rows), .ws_col = FIT(cols), .ws_xpixel = FIT(xp), .ws_ypixel = FIT(yp) };
    return w;
}

static int start_child(Pty *t, char *args, size_t nargs, char *changes, size_t nchanges, const char *dir, int32_t cols, int32_t rows) {
    char *argv[MAX_ARGS + 1], *envs[MAX_ENV];
    int argc = split(args, nargs, argv, MAX_ARGS), nenv = split(changes, nchanges, envs, MAX_ENV);
    if (argc < 0 || nenv < 0) return CB_E_TOOMANY;
    char **env = make_env(envs, nenv);
    if (!env) return CB_E_NOMEM;
    if (!argc) {                        /* the user's own shell */
        const char *sh = env_get(env, "SHELL");
        struct passwd *pw = sh && *sh ? NULL : getpwuid(getuid());
        argv[argc++] = sh && *sh ? (char *)sh : pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
    }
    argv[argc] = NULL;
    char file[4096];
    if (!find_program(argv[0], env_get(env, "PATH"), file, sizeof file)) { free(env); return CB_E_NOTFOUND; }

    int master = -1, slave = -1, e = CB_E_IO;
    struct winsize ws = size_of(cols, rows, 0, 0);
    t->wake[0] = t->wake[1] = -1;
    if (openpty(&master, &slave, NULL, NULL, &ws)) { free(env); return CB_E_IO; }
    if (pipe(t->wake)) goto fail;
    if (master >= FD_SETSIZE || t->wake[0] >= FD_SETSIZE) { e = CB_E_TOOMANY; goto fail; }
    fcntl(master, F_SETFD, FD_CLOEXEC);
    fcntl(slave, F_SETFD, FD_CLOEXEC);
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
    for (int i = 0; i < 2; i++) {
        fcntl(t->wake[i], F_SETFD, FD_CLOEXEC);
        fcntl(t->wake[i], F_SETFL, fcntl(t->wake[i], F_GETFL) | O_NONBLOCK);
    }
#ifdef IUTF8
    struct termios tio;
    if (tcgetattr(slave, &tio) == 0) { tio.c_iflag |= IUTF8; tcsetattr(slave, TCSANOW, &tio); }     /* backspace erases whole characters */
#endif
    struct rlimit rl;
    int max_fd = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 65536 ? (int)rl.rlim_cur : 65536;
    pid_t pid = fork();
    if (pid == 0) run_child(slave, dir, file, argv, env, max_fd);
    if (pid < 0) goto fail;
    close(slave);
    free(env);
    t->fd = master;
    t->pid = pid;
    return 0;
fail:
    close(master);
    close(slave);
    if (t->wake[0] >= 0) { close(t->wake[0]); close(t->wake[1]); }
    free(env);
    return e;
}

static int p_open(CbCtx *c, CbSlice args, int32_t nargs, CbSlice env, int32_t nenv, CbSlice dir, int32_t cols, int32_t rows, int32_t *out) {
    if (!allowed) return CB_E_NOTALLOWED;
    if (cb_restoring()) return CB_E_BUSY;
    if (cols < 1 || rows < 1) return CB_E_BOUNDS;
    c->budget -= 5000;
    uint32_t slot = 0;
    pthread_mutex_lock(&slots_mu);
    for (uint32_t i = 1; i < MAX_PTY && !slot; i++)
        if (!ptys[i].live && !ptys[i].busy) slot = i;
    pthread_mutex_unlock(&slots_mu);
    if (!slot) return CB_E_TOOMANY;
    Pty *t = &ptys[slot];
    char *a = NULL, *v = NULL, where[4096];
    int nd = cb_textlen(dir), e = copy_text(args, nargs, &a);
    if (!e) e = copy_text(env, nenv, &v);
    if (!e && nd >= (int)sizeof where) e = CB_E_BADNAME;
    if (!e) {
        memcpy(where, dir.p, (size_t)nd);
        where[nd] = 0;
        t->closing = t->ended = t->exited = t->status = 0;
        e = start_child(t, a, (size_t)nargs, v, (size_t)nenv, where, cols, rows);
    }
    free(a);
    free(v);
    if (e) return e;
    if (!t->gen) pthread_mutex_init(&t->mu, NULL);
    t->gen = t->gen + 1 < (1u << 19) ? t->gen + 1 : 1;
    t->busy = 2;
    t->live = 1;
    pthread_t th;
    int no_wait = pthread_create(&th, NULL, wait_main, t) != 0;
    if (!no_wait) pthread_detach(th);
    int no_move = pthread_create(&th, NULL, move_main, t) != 0;
    if (!no_move) pthread_detach(th);
    if (no_wait || no_move) {
        kill(t->pid, SIGKILL);
        pthread_mutex_lock(&slots_mu);
        t->live = 0;
        pthread_mutex_unlock(&slots_mu);
        if (no_wait) { waitpid(t->pid, NULL, 0); leave(t, 0); }
        if (no_move) leave(t, 1);
        else { pthread_mutex_lock(&t->mu); t->closing = 1; pthread_mutex_unlock(&t->mu); nudge(t); }
        return CB_E_NOMEM;
    }
    opened++;
    *out = (int32_t)((t->gen << 12) | slot);
    return 0;
}

static int p_read(CbCtx *c, int32_t h, CbSlice dst, int32_t *out) {
    Pty *t = get(h);
    if (!t) return CB_E_BADHANDLE;
    pthread_mutex_lock(&t->mu);
    int was_full = t->out.n >= OUT_CAP;
    size_t n = ring_peek(&t->out, dst.p, dst.n);
    if (n) ring_drop(&t->out, n);
    int over = t->ended && !n && !t->out.n;
    pthread_mutex_unlock(&t->mu);
    if (was_full && n) nudge(t);
    c->budget -= (int64_t)n / 64 + 1;
    bytes_out += n;
    *out = over ? -1 : (int32_t)n;
    return 0;
}

static int p_write(CbCtx *c, int32_t h, CbSlice data, int32_t n, int32_t *out) {
    Pty *t = get(h);
    if (!t) return CB_E_BADHANDLE;
    if (n < 0 || (uint32_t)n > data.n) return CB_E_BOUNDS;
    pthread_mutex_lock(&t->mu);
    int ended = t->ended;
    size_t put = ended ? 0 : ring_put(&t->in, data.p, (size_t)n, IN_CAP);
    pthread_mutex_unlock(&t->mu);
    if (ended) return CB_E_IO;
    if (put) nudge(t);
    c->budget -= n / 64 + 1;
    bytes_in += put;
    *out = (int32_t)put;
    return 0;
}

static int p_resize(CbCtx *c, int32_t h, int32_t cols, int32_t rows, int32_t xp, int32_t yp) {
    Pty *t = get(h);
    if (!t) return CB_E_BADHANDLE;
    if (cols < 1 || rows < 1) return CB_E_BOUNDS;
    struct winsize w = size_of(cols, rows, xp, yp);
    c->budget -= 100;
    pthread_mutex_lock(&slots_mu);      /* its thread may be closing it */
    int e = t->fd >= 0 && ioctl(t->fd, TIOCSWINSZ, &w) < 0 ? CB_E_IO : 0;
    pthread_mutex_unlock(&slots_mu);
    return e;
}

/* how much of what was written the child has not taken yet */
static int32_t p_queued(CbCtx *c, int32_t h) {
    (void)c;
    Pty *t = get(h);
    if (!t) return 0;
    pthread_mutex_lock(&t->mu);
    size_t n = t->ended ? 0 : t->in.n;
    pthread_mutex_unlock(&t->mu);
    return (int32_t)n;
}

static int32_t p_state(CbCtx *c, int32_t h) {
    (void)c;
    Pty *t = get(h);
    if (!t) return 0;
    pthread_mutex_lock(&t->mu);
    int s = t->exited ? 2 : 1;
    pthread_mutex_unlock(&t->mu);
    return s;
}

static int32_t p_status(CbCtx *c, int32_t h) {
    (void)c;
    Pty *t = get(h);
    if (!t) return -1;
    pthread_mutex_lock(&t->mu);
    int s = t->exited ? t->status : -1;
    pthread_mutex_unlock(&t->mu);
    return s;
}

static int32_t p_pid(CbCtx *c, int32_t h) {
    (void)c;
    Pty *t = get(h);
    return t ? (int32_t)t->pid : 0;
}

/* the directory the child is in now; 0 if it cannot be told */
static int32_t p_dir(CbCtx *c, int32_t h, CbSlice dst) {
    Pty *t = get(h);
    char path[4096];
    ssize_t n = 0;
    c->budget -= 100;
    if (t && p_state(c, h) == 1) {
#ifdef __APPLE__
        struct proc_vnodepathinfo info;
        if (proc_pidinfo(t->pid, PROC_PIDVNODEPATHINFO, 0, &info, sizeof info) == (int)sizeof info)
            n = snprintf(path, sizeof path, "%s", info.pvi_cdir.vip_path);
#else
        char link[64];
        snprintf(link, sizeof link, "/proc/%d/cwd", (int)t->pid);
        n = readlink(link, path, sizeof path);
#endif
    }
    if (n < 0 || (size_t)n >= sizeof path || (size_t)n > dst.n) n = 0;
    memcpy(dst.p, path, (size_t)n);
    if ((size_t)n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - (size_t)n);
    return (int32_t)n;
}

/* lets go of it: a child still running is told its terminal is gone */
static void drop(Pty *t) {
    pthread_mutex_lock(&t->mu);
    t->closing = 1;
    if (!t->exited) kill(t->pid, SIGHUP);
    pthread_mutex_unlock(&t->mu);
    pthread_mutex_lock(&slots_mu);
    t->live = 0;
    if (t->busy) nudge(t);
    else free_rings(t);
    pthread_mutex_unlock(&slots_mu);
}

static int p_close(CbCtx *c, int32_t h) {
    Pty *t = get(h);
    if (!t) return CB_E_BADHANDLE;
    c->budget -= 100;
    drop(t);
    return 0;
}

int pty_live(void) {
    int n = 0;
    for (int i = 1; i < MAX_PTY; i++) n += ptys[i].live;
    return n;
}

/* the numbering of handles carries over a holder upgrade, so an old handle never means a new pty */
int pty_generations(uint32_t gen[64], int load) {
    for (int i = 0; i < MAX_PTY; i++) {
        if (ptys[i].live || gen[i] >= (1u << 19)) return -1;
        if (load && gen[i] && !ptys[i].gen) pthread_mutex_init(&ptys[i].mu, NULL);
        if (load) ptys[i].gen = gen[i];
        else gen[i] = ptys[i].gen;
    }
    return 0;
}

void pty_stats(Buf *b) {
    if (!allowed) { buf_puts(b, "ptys: not allowed (start the program with --allow pty)\n"); return; }
    buf_printf(b, "ptys: %d open, %llu opened in all; %llu KB read, %llu KB written\n", pty_live(), (unsigned long long)opened,
               (unsigned long long)(bytes_out / 1024), (unsigned long long)(bytes_in / 1024));
}

void pty_shutdown(void) {
    for (int i = 1; i < MAX_PTY; i++)
        if (ptys[i].live) drop(&ptys[i]);
}

#endif

void pty_fill_host(CbHost *h) {
    h->pty_queued = p_queued;
    h->pty_open = p_open;
    h->pty_read = p_read;
    h->pty_write = p_write;
    h->pty_resize = p_resize;
    h->pty_state = p_state;
    h->pty_status = p_status;
    h->pty_pid = p_pid;
    h->pty_dir = p_dir;
    h->pty_close = p_close;
}
