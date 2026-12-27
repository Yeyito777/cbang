/* term.c: the terminal cbang was started in, as a device of the program.
 *
 * `cbang --terminal DIR` has no window: what the user types arrives as the
 * bytes the terminal sends, and what the program writes goes to it as is. What
 * the bytes mean (escape codes, keys, pictures) is the program's business. The
 * terminal is raw while the program has it: nothing is echoed or edited, and
 * Ctrl+C is a byte like any other.
 *
 * Nothing here waits: one thread reads and one writes, so a terminal at the
 * end of a slow connection holds up neither the program nor its input. What
 * cbang and print() have to say would land in the middle of the picture, so it
 * goes to binary/terminal.log instead.
 *
 * However the process ends, short of being killed outright, the terminal gets
 * its modes back and the bytes the program left for that moment
 * (term_at_end). */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#ifdef _WIN32

/* No raw terminal here. A program without --terminal sees the same answers
 * as on a machine where the terminal belongs to the shell. */
int term_open(const char *dir) {
    (void)dir;
    fprintf(stderr, "cbang: --terminal is unavailable on Windows\n");
    return -1;
}

int term_in_use(void) { return 0; }
void term_shutdown(void) { }
void term_stats(Buf *b) { buf_puts(b, "terminal: unavailable on Windows\n"); }

static int32_t t_ok(CbCtx *c) { (void)c; return 0; }
static int32_t t_cols(CbCtx *c) { (void)c; return 0; }
static int32_t t_rows(CbCtx *c) { (void)c; return 0; }
static int32_t t_width(CbCtx *c) { (void)c; return 0; }
static int32_t t_height(CbCtx *c) { (void)c; return 0; }
static int32_t t_queued(CbCtx *c) { (void)c; return 0; }
static int32_t t_resumes(CbCtx *c) { (void)c; return 0; }
static void t_suspend(CbCtx *c) { (void)c; }

static int t_read(CbCtx *c, CbSlice dst, int32_t *out) {
    (void)c; (void)dst; (void)out;
    return CB_E_BADHANDLE;
}

static int t_write(CbCtx *c, CbSlice data, int32_t n, int32_t *out) {
    (void)c; (void)data; (void)n; (void)out;
    return CB_E_BADHANDLE;
}

static int t_at_end(CbCtx *c, CbSlice data, int32_t n) {
    (void)c; (void)data; (void)n;
    return CB_E_BADHANDLE;
}

#else
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define READ_CAP (4u << 20)     /* typed and not read by the program yet; the terminal waits when it is full */
#define WRITE_CAP (48u << 20)
#define END_CAP 4096

typedef struct { uint8_t *p; size_t cap, at, n; } Queue;    /* the bytes are p[at .. at + n) */

static int on, in_fd = -1, out_fd = -1, wake[2] = { -1, -1 };
static struct termios before, raw;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;      /* guards the queues and the two flags after them */
static pthread_cond_t more = PTHREAD_COND_INITIALIZER, drained = PTHREAD_COND_INITIALIZER;
static Queue typed, shown;
static int gone, writing;       /* the terminal has hung up; the writer has bytes of `shown` in hand */
static uint8_t end_text[END_CAP];
static volatile sig_atomic_t end_n;
static int restored;
static uint64_t bytes_in, bytes_out;
static int held;                /* under mu: the shell has the terminal, nothing is written */
static int32_t resumes;
static pthread_mutex_t stopping = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t stop_wanted, continued;

static size_t queue_put(Queue *q, const uint8_t *src, size_t n, size_t max) {
    if (n > max - q->n) n = max - q->n;
    if (q->at + q->n + n > q->cap) {
        if (q->n) memmove(q->p, q->p + q->at, q->n);
        q->at = 0;
        size_t cap = q->cap ? q->cap : 65536;
        while (cap < q->n + n) cap *= 2;
        if (cap > q->cap) {
            uint8_t *p = realloc(q->p, cap);
            if (p) { q->p = p; q->cap = cap; }
            else if (n > q->cap - q->n) n = q->cap - q->n;
        }
    }
    if (n) memcpy(q->p + q->at + q->n, src, n);
    q->n += n;
    return n;
}

static void queue_drop(Queue *q, size_t n) {
    q->n -= n;
    q->at = q->n ? q->at + n : 0;
}

/* ---- giving it back ---- */

/* Everything here is allowed in a signal handler. */
static void leave(void) {
    for (int at = 0; at < end_n; ) {
        ssize_t n = write(out_fd, end_text + at, (size_t)(end_n - at));
        if (n > 0) at += (int)n;
        else if (n == 0 || errno != EINTR) break;
    }
    tcsetattr(in_fd, TCSANOW, &before);
}

static void give_back(void) {
    if (!__atomic_exchange_n(&restored, 1, __ATOMIC_SEQ_CST)) leave();
}

static void on_crash(int sig) {
    give_back();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void on_resize(int sig) {
    (void)sig;
    int e = errno;
    if (write(wake[1], "", 1) < 0) { }
    errno = e;
}

static void on_stop(int sig) { stop_wanted = 1; on_resize(sig); }
static void on_continue(int sig) { continued = 1; on_resize(sig); }

static void handle(int sig, void (*fn)(int)) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = fn;
    sa.sa_flags = SA_RESTART;
    sigaction(sig, &sa, NULL);
}

/* what the program has written is on the terminal, or a second has passed; with mu held */
static void drain(void) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 1;
    while ((shown.n || writing) && !gone)
        if (pthread_cond_timedwait(&drained, &mu, &until)) break;
}

/* It is the program's again. What it wrote for the screen it no longer has is dropped: it draws anew. */
static void take(void) {
    struct termios now;
    continued = 0;
    /* what the shell has made of it meanwhile (`stty sane`) is what it gets back, not what it was at the start */
    if (!tcgetattr(in_fd, &now) && now.c_lflag & ICANON) before = now;
    tcsetattr(in_fd, TCSANOW, &raw);
    pthread_mutex_lock(&mu);
    shown.n = shown.at = 0;
    held = 0;
    resumes++;
    pthread_cond_signal(&more);
    pthread_mutex_unlock(&mu);
    cb_notify();
}

/* The shell gets the terminal as if the program had ended, and the program
 * stops, with whatever started it, until the shell lets it go on. */
static void suspend(void) {
    pthread_mutex_lock(&stopping);
    pthread_mutex_lock(&mu);
    drain();
    held = 1;
    pthread_mutex_unlock(&mu);
    leave();
    handle(SIGTSTP, SIG_DFL);
    continued = 0;
    kill(0, SIGTSTP);
    /* The signal may take a moment to arrive. It never does where no shell could continue the program: then it just goes on. */
    for (int i = 0; i < 50 && !continued; i++) nanosleep(&(struct timespec){ 0, 10000000 }, NULL);
    handle(SIGTSTP, on_stop);
    stop_wanted = 0;
    take();
    pthread_mutex_unlock(&stopping);
}

/* ---- its two threads ---- */

static void hung_up(void) {
    pthread_mutex_lock(&mu);
    int first = !gone;
    gone = 1;
    shown.n = shown.at = 0;
    pthread_cond_broadcast(&drained);
    pthread_mutex_unlock(&mu);
    if (first) raise(SIGHUP);           /* nobody can see or stop the program now: it ends as if its window had been closed */
    cb_notify();
}

static void *read_main(void *arg) {
    (void)arg;
    static uint8_t buf[65536];
    for (;;) {
        pthread_mutex_lock(&mu);
        size_t room = READ_CAP - typed.n;
        pthread_mutex_unlock(&mu);
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(wake[0], &rd);
        if (room) FD_SET(in_fd, &rd);
        if (select((in_fd > wake[0] ? in_fd : wake[0]) + 1, &rd, NULL, NULL, NULL) < 0) { if (errno == EINTR) continue; break; }
        if (FD_ISSET(wake[0], &rd)) {
            while (read(wake[0], buf, 64) == 64) { }
            if (stop_wanted) suspend();
            else if (continued && !pthread_mutex_trylock(&stopping)) {      /* stopped by SIGSTOP: the shell may have changed its modes */
                if (continued) take();
                pthread_mutex_unlock(&stopping);
            }
            cb_notify();                /* a new size; or room to read again, which wakes nobody who sleeps */
        }
        if (!FD_ISSET(in_fd, &rd)) continue;
        ssize_t n = read(in_fd, buf, room < sizeof buf ? room : sizeof buf);
        if (n > 0) {
            pthread_mutex_lock(&mu);
            queue_put(&typed, buf, (size_t)n, READ_CAP);
            pthread_mutex_unlock(&mu);
            cb_notify();
        } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) break;
    }
    hung_up();
    return NULL;
}

static void *write_main(void *arg) {
    (void)arg;
    static uint8_t buf[65536];
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!shown.n || held) { pthread_cond_broadcast(&drained); pthread_cond_wait(&more, &mu); }
        size_t n = shown.n < sizeof buf ? shown.n : sizeof buf;
        int full = shown.n > sizeof buf;
        memcpy(buf, shown.p + shown.at, n);
        queue_drop(&shown, n);
        writing = (int)n;
        pthread_mutex_unlock(&mu);
        for (size_t at = 0; at < n; ) {
            ssize_t put = write(out_fd, buf + at, n - at);
            if (put > 0) at += (size_t)put;
            else if (put < 0 && errno == EAGAIN) {          /* someone else made the terminal non-blocking */
                fd_set wr;
                FD_ZERO(&wr);
                FD_SET(out_fd, &wr);
                select(out_fd + 1, NULL, &wr, NULL, NULL);
            } else if (put == 0 || errno != EINTR) { hung_up(); break; }
        }
        pthread_mutex_lock(&mu);
        writing = 0;
        if (full && !shown.n) cb_notify();                  /* a program that held a frame back can go on */
    }
    return NULL;
}

/* ---- taking it ---- */

/* Called once the program has compiled, so that errors are seen as ever. */
int term_open(const char *dir) {
    char log[4096];
    int fd, serious[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    if (!isatty(0) || !isatty(1) || tcgetattr(0, &before)) {
        fprintf(stderr, "cbang: --terminal needs a terminal to run in\n");
        return -1;
    }
    in_fd = fcntl(0, F_DUPFD_CLOEXEC, 10);
    out_fd = fcntl(1, F_DUPFD_CLOEXEC, 10);
    if (in_fd < 0 || out_fd < 0 || pipe(wake)) { fprintf(stderr, "cbang: cannot use this terminal: %s\n", strerror(errno)); return -1; }
    for (int i = 0; i < 2; i++) {
        fcntl(wake[i], F_SETFD, FD_CLOEXEC);
        fcntl(wake[i], F_SETFL, fcntl(wake[i], F_GETFL) | O_NONBLOCK);
    }
    snprintf(log, sizeof log, "%s/binary/terminal.log", dir);
    struct stat st;
    fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | (stat(log, &st) == 0 && st.st_size > 4 << 20 ? O_TRUNC : 0), 0600);
    if (fd < 0) { fprintf(stderr, "cbang: cannot write %s: %s\n", log, strerror(errno)); return -1; }
    fflush(stdout);
    dup2(fd, 1);
    dup2(fd, 2);
    close(fd);
    on = 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_crash;
    for (size_t i = 0; i < sizeof serious / sizeof *serious; i++) sigaction(serious[i], &sa, NULL);
    handle(SIGWINCH, on_resize);
    handle(SIGTSTP, on_stop);
    handle(SIGCONT, on_continue);
    raw = before;
    raw.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    raw.c_oflag &= ~(tcflag_t)OPOST;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    raw.c_cflag = (raw.c_cflag & ~(tcflag_t)(CSIZE | PARENB)) | CS8;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(in_fd, TCSANOW, &raw);
    pthread_t th;
    if (pthread_create(&th, NULL, read_main, NULL)) return -1;
    pthread_detach(th);
    if (pthread_create(&th, NULL, write_main, NULL)) return -1;
    pthread_detach(th);
    return 0;
}

/* The program has ended: what it wrote last still goes out, for a second at
 * most, then the terminal is the shell's again. */
void term_shutdown(void) {
    if (!on) return;
    pthread_mutex_lock(&mu);
    drain();
    shown.n = shown.at = 0;
    pthread_mutex_unlock(&mu);
    give_back();
    tcflush(in_fd, TCIFLUSH);           /* answers still on their way are not for the shell */
}

/* ---- what the program calls ---- */

static int32_t t_ok(CbCtx *c) { (void)c; return on; }

static int32_t size_part(int which) {
    struct winsize w;
    if (!on || ioctl(out_fd, TIOCGWINSZ, &w) < 0) return 0;
    return which == 0 ? w.ws_col : which == 1 ? w.ws_row : which == 2 ? w.ws_xpixel : w.ws_ypixel;
}

static int32_t t_cols(CbCtx *c) { c->budget -= 10; return size_part(0); }
static int32_t t_rows(CbCtx *c) { c->budget -= 10; return size_part(1); }
static int32_t t_width(CbCtx *c) { c->budget -= 10; return size_part(2); }
static int32_t t_height(CbCtx *c) { c->budget -= 10; return size_part(3); }

static int t_read(CbCtx *c, CbSlice dst, int32_t *out) {
    if (!on) return CB_E_BADHANDLE;
    pthread_mutex_lock(&mu);
    int was_full = typed.n == READ_CAP, over = gone && !typed.n;
    size_t n = typed.n < dst.n ? typed.n : dst.n;
    if (n) {
        memcpy(dst.p, typed.p + typed.at, n);
        queue_drop(&typed, n);
    }
    pthread_mutex_unlock(&mu);
    if (was_full && n && write(wake[1], "", 1) < 0) { }
    c->budget -= (int64_t)n / 64 + 1;
    bytes_in += n;
    *out = over ? -1 : (int32_t)n;
    return 0;
}

static int t_write(CbCtx *c, CbSlice data, int32_t n, int32_t *out) {
    if (!on) return CB_E_BADHANDLE;
    if (n < 0 || (uint32_t)n > data.n) return CB_E_BOUNDS;
    pthread_mutex_lock(&mu);
    int over = gone;
    size_t put = over ? 0 : queue_put(&shown, data.p, (size_t)n, WRITE_CAP);
    if (put) pthread_cond_signal(&more);
    pthread_mutex_unlock(&mu);
    if (over) return CB_E_IO;
    c->budget -= n / 64 + 1;
    bytes_out += put;
    *out = (int32_t)put;
    return 0;
}

static int32_t t_queued(CbCtx *c) {
    (void)c;
    pthread_mutex_lock(&mu);
    int32_t n = (int32_t)shown.n + writing;
    pthread_mutex_unlock(&mu);
    return n;
}

static int t_at_end(CbCtx *c, CbSlice data, int32_t n) {
    if (!on) return CB_E_BADHANDLE;
    if (n < 0 || (uint32_t)n > data.n) return CB_E_BOUNDS;
    if (n > END_CAP) return CB_E_TOOBIG;
    c->budget -= n / 64 + 1;
    end_n = 0;                          /* a crash in between leaves nothing rather than half of it */
    memcpy(end_text, data.p, (size_t)n);
    end_n = n;
    return 0;
}

static void t_suspend(CbCtx *c) { (void)c; if (on) suspend(); }

static int32_t t_resumes(CbCtx *c) {
    (void)c;
    pthread_mutex_lock(&mu);
    int32_t n = resumes;
    pthread_mutex_unlock(&mu);
    return n;
}

int term_in_use(void) { return on; }

void term_stats(Buf *b) {
    if (!on) { buf_puts(b, "terminal: none (start the program with --terminal)\n"); return; }
    buf_printf(b, "terminal: %dx%d cells, %dx%d pixels; %llu KB read, %llu KB written, %d bytes waiting\n", size_part(0), size_part(1),
               size_part(2), size_part(3), (unsigned long long)(bytes_in / 1024), (unsigned long long)(bytes_out / 1024), t_queued(NULL));
}

#endif

void term_fill_host(CbHost *h) {
    h->term_ok = t_ok;
    h->term_cols = t_cols;
    h->term_rows = t_rows;
    h->term_width = t_width;
    h->term_height = t_height;
    h->term_read = t_read;
    h->term_write = t_write;
    h->term_queued = t_queued;
    h->term_at_end = t_at_end;
    h->term_suspend = t_suspend;
    h->term_resumes = t_resumes;
}
