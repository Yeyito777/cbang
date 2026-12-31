/* holder.c: the process that owns a running program's memory. It loads the
 * compiled code, calls tick, and swaps code between ticks. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include "pacing.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include "winfs.h"
#include "winspawn.h"
#else
#include <dirent.h>
#include <strings.h>
#ifdef __linux__
#include <sys/vfs.h>
#include <linux/magic.h>
#ifndef EXFAT_SUPER_MAGIC
#define EXFAT_SUPER_MAGIC 0x2011BAB0
#endif
#endif
#include <dlfcn.h>
#include <poll.h>
#include <pwd.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/event.h>
#include <os/workgroup.h>
#include <AudioToolbox/AudioWorkInterval.h>
#endif
#include <signal.h>
#ifndef _WIN32
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/un.h>
#endif
#include <time.h>
#include <unistd.h>

typedef struct {
    void *dl;
    const CbModule *m;
    const CbPlaces *places;         /* only with CB_ABI_POINTERS */
    const struct CbCFiles *cfiles;  /* what it says of its C files, or NULL (native.h) */
} Lib;

static Lib cur;
static int report_fd = -1;
static CbCtx ctx;
static CbHost host;
static const char *prog_dir;
const char *cb_program_dir(void) { return prog_dir; }
static long tick_no;
static int64_t tick_budget = 20000000;
static size_t mem_used, mem_limit = (size_t)1 << 30;
static int want_quit;         /* set by a signal, a command, the window closing or the game ending; read by both threads */
#define quitting() __atomic_load_n(&want_quit, __ATOMIC_RELAXED)
#define set_quit() (__atomic_store_n(&want_quit, 1, __ATOMIC_RELAXED), wake_poke())
int cb_quitting(void) { return quitting(); }
static void wake_poke(void);
static int paused;
static long pending_steps;
static int stepped;             /* ticks were run by hand since the last frame was handed over */

/* ---------- timing ---------- */
typedef struct { uint64_t n, over; double sum, max; float recent[1024]; } Stat;
typedef struct { long tick; double load_ms, migrate_ms, total_ms; int migrated; } SwapRec;
static Stat st_tick, st_interval, st_command, st_oversleep, st_handover;

/* which floor functions this holder has; a test can pretend to be an older cbang */
static int floor_level(void) {
    const char *t = getenv("CBANG_TEST_FLOOR");
    return t ? atoi(t) : CB_FLOOR_LEVEL;
}
static SwapRec swaps[8];
static int nswaps;
static double frame_ms = 1000.0 / 60;
static uint64_t par_runs, par_chunks, par_chunks_elsewhere;
static int par_threads = -1;
static double display_ms;          /* display refresh period while presenting waits for it, else 0 */
static uint64_t ticks_per_frame[4];

/* ---------- waking a program that sleeps ----------
 * tick_wait: the program would rather sleep until something happens than tick
 * on. Whoever has something for it says so with cb_notify, from any thread;
 * a byte in the pipe is only spent when the game's thread is in there. */
#ifdef _WIN32
static HANDLE wake_event, game_timer;
static int wake_ready(void) { return wake_event != NULL; }
#else
static int wake_pipe[2] = { -1, -1 };
static int wake_ready(void) { return wake_pipe[0] >= 0; }
#endif
static int news, dozing;                /* something happened that no tick has seen; the game's thread sleeps */
static int wait_asked, wait_frame;      /* by the tick under way; the second: until the display's next refresh */
static double wait_len;                 /* in ms; for ever if below 0 */
static double stirred = -1e9;           /* when the program was last woken by something that happened, not by the clock */
#define STIRRED 250.0                   /* ms from then on in which its waits are exact */
static int came_early;                  /* the tick under way came before the time the last one asked for */
static double frame_base;               /* when the last frame's time began, to go on from by the clock where no display says */
static int base_by_clock;
static double frame_due;                /* when the clock says the frame began that the tick under way is for; 0 if it does not say */
static int link_quiet;                  /* the display let a refresh go by without a word: go by the clock until it speaks again */
static int first_word;                  /* it has not been heard since it is listened to again, which on a Mac can take it more than a refresh and a half */
static int link_rests;                  /* nobody listens to the display */
static double frame_slept;              /* when the program last woke from sleeping until a refresh, or did not sleep */
static int sleeper;                     /* the program sleeps between ticks (floor_doze) */
static int waiting;                     /* as of the last tick (read by the presenter): 1 it sleeps until something happens, 2 until a refresh */
static double asleep_ms;                /* in all, and how many times, for `cbang perf` */
static uint64_t sleeps;
static double slept_ms;                 /* without a window: what sleeping has added to the program's clock */
static double sleeping_since;           /* a counted sleep still in progress during a command */

#ifdef _WIN32
static HANDLE tick_timer_new(void) {
    /* High-resolution waitable timers arrived in Windows 10 1803. */
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    return timer ? timer : CreateWaitableTimerW(NULL, FALSE, NULL);
}

/* The caller leaves room for the timer at the end. The game and each
 * island have their own, so they cannot change one another's deadlines. */
static void wait_ms(HANDLE timer, double ms, HANDLE *events, DWORD n) {
    if (ms <= 0) return;
    if (ms > 3600000) ms = 3600000;
    LARGE_INTEGER due = { .QuadPart = -(LONGLONG)ceil(ms * 10000) };
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
        events[n++] = timer;
        WaitForMultipleObjects(n, events, FALSE, INFINITE);
    } else if (n) WaitForMultipleObjects(n, events, FALSE, (DWORD)ceil(ms));
    else Sleep((DWORD)ceil(ms));
}

static void wake_open(void) {
    wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    game_timer = tick_timer_new();
}

static void wake_poke(void) {
    if (__atomic_load_n(&dozing, __ATOMIC_SEQ_CST)) SetEvent(wake_event);
}
#else
static void wake_open(void) {
    if (pipe(wake_pipe)) { wake_pipe[0] = wake_pipe[1] = -1; return; }
    for (int i = 0; i < 2; i++) {
        fcntl(wake_pipe[i], F_SETFD, FD_CLOEXEC);
        fcntl(wake_pipe[i], F_SETFL, fcntl(wake_pipe[i], F_GETFL) | O_NONBLOCK);
    }
}

static void wake_poke(void) {           /* also from a signal handler */
    if (__atomic_load_n(&dozing, __ATOMIC_SEQ_CST) && write(wake_pipe[1], "", 1) < 0) { }
}

#endif

void cb_notify(void) {
    if (!__atomic_exchange_n(&news, 1, __ATOMIC_SEQ_CST)) wake_poke();
}

int cb_waiting(void) { return __atomic_load_n(&waiting, __ATOMIC_RELAXED); }

static int copy_no = 1;
static int32_t h_copy_number(CbCtx *c) { (void)c; return copy_no; }

static void h_tick_wait(CbCtx *c, int32_t ms) { (void)c; wait_asked = 1; wait_frame = 0; wait_len = ms; }
static void h_tick_wait_us(CbCtx *c, int32_t us) { (void)c; wait_asked = 1; wait_frame = 0; wait_len = us / 1000.0; }
static void h_tick_wait_frame(CbCtx *c) { (void)c; wait_asked = wait_frame = 1; }
/* a descriptor of the program's own C code, an epoll's perhaps: it wakes the program while it has something to read */
static int watched = -1;
static void h_tick_wait_fd(CbCtx *c, int32_t fd) { (void)c; watched = fd < 0 ? -1 : fd; }
static int32_t h_tick_early(CbCtx *c) { (void)c; return came_early; }

/* the time between two of the display's refreshes, or what stands in for it where no display says */
static double refresh_period(void) {
    double d = floor_refresh_ms();
    return d > 0 ? d : frame_ms;
}
static int32_t h_refresh_us(CbCtx *c) { (void)c; return (int32_t)(refresh_period() * 1000 + 0.5); }

/* called by whoever hears the display refresh (floor.c): a program waiting for that is woken by it */
static int frame_dozing;
void cb_refreshed(void) { if (__atomic_load_n(&frame_dozing, __ATOMIC_SEQ_CST)) wake_poke(); }

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

/* A step or upgrade may run from inside doze, before it charges this sleep. */
static double clock_sleep_ms(void) {
    return slept_ms + (sleeping_since ? now_ms() - sleeping_since : 0);
}

static void stat_add(Stat *s, double ms, double limit) {
    s->recent[s->n % 1024] = (float)ms;
    s->n++;
    s->sum += ms;
    if (ms > s->max) s->max = ms;
    if (ms > limit) s->over++;
}

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static double stat_pct(const Stat *s, double p) {
    float tmp[1024];
    int n = s->n < 1024 ? (int)s->n : 1024;
    if (!n) return 0;
    memcpy(tmp, s->recent, sizeof(float) * (size_t)n);
    qsort(tmp, (size_t)n, sizeof(float), cmp_float);
    return tmp[(int)((n - 1) * p)];
}

static void do_perf(Buf *b, const char *arg) {
    if (arg && !strcmp(arg, "reset")) {
        memset(&st_tick, 0, sizeof st_tick);
        memset(&st_interval, 0, sizeof st_interval);
        memset(&st_command, 0, sizeof st_command);
        floor_window_stats_reset();
        memset(&st_oversleep, 0, sizeof st_oversleep);
        memset(&st_handover, 0, sizeof st_handover);
        memset(ticks_per_frame, 0, sizeof ticks_per_frame);
        nswaps = 0;
        asleep_ms = 0;
        sleeps = 0;
        buf_puts(b, "ok: timing reset\n");
        return;
    }
    const struct { const char *name; Stat *s; const char *over; } rows[] = {
        { "tick()  ", &st_tick, "longer than one frame" },
        { "handover", &st_handover, "longer than 2 ms (after a tick: sound, GPU upkeep, passing the frame on)" },
        { "frame   ", &st_interval, "late by more than half a frame" },
        { "commands", &st_command, "longer than 2 ms" },
        { "overslept", &st_oversleep, "by more than 2 ms" },
    };
    buf_printf(b, "one tick is %.2f ms; all times in ms; ", frame_ms);
    if (display_ms > 0) buf_printf(b, "frames follow the display at %.0f Hz\n", 1000.0 / display_ms);
    else buf_puts(b, "frames follow a timer\n");
    buf_printf(b, "ticks per frame: none %llu, one %llu, two %llu, more %llu\n", (unsigned long long)ticks_per_frame[0],
               (unsigned long long)ticks_per_frame[1], (unsigned long long)ticks_per_frame[2], (unsigned long long)ticks_per_frame[3]);
    for (int i = 0; i < 4; i++) {
        Stat *s = rows[i].s;
        if (!s->n) continue;
        buf_printf(b, "%s  n %-8llu avg %-7.3f median %-7.3f p99 %-7.3f max %-8.3f %llu %s\n", rows[i].name, (unsigned long long)s->n,
                   s->sum / (double)s->n, stat_pct(s, 0.5), stat_pct(s, 0.99), s->max, (unsigned long long)s->over, rows[i].over);
    }
    if (sleeps) buf_printf(b, "asleep    %llu times, %.1f s in all, waiting for something to happen (tick_wait)\n", (unsigned long long)sleeps, asleep_ms / 1000);
    floor_window_stats(b, frame_ms);
    if (par_runs)
        buf_printf(b, "parallel: %llu runs on %d threads, %llu chunks, %llu of them on other cores\n", (unsigned long long)par_runs, par_threads,
                   (unsigned long long)par_chunks, (unsigned long long)par_chunks_elsewhere);
    int n = nswaps < 8 ? nswaps : 8;
    for (int i = 0; i < n; i++) {
        SwapRec *r = &swaps[(nswaps - n + i) % 8];
        buf_printf(b, "swap at tick %-7ld paused the game %.3f (%s %.3f); loading took %.1f in the background\n", r->tick, r->total_ms,
                   r->migrated ? "migration" : "no migration", r->migrate_ms, r->load_ms);
    }
}

/* ---------- uncaught Errors ---------- */
typedef struct { int code; char name[48]; char fn[64]; int line; long count, first_tick, last_tick; char where[80]; } ErrEntry;
#define ERR_CAP 64
static ErrEntry errlog[ERR_CAP];
static int nerrlog;
static long err_total;

static const char *err_name(const CbModule *m, int code) {
    for (int i = 0; i < m->nerrors; i++)
        if (m->errors[i].code == code) return m->errors[i].name;
    return "Error";
}

/* They can come from any thread (h_export_error). */
static pthread_mutex_t errlog_lock = PTHREAD_MUTEX_INITIALIZER;
/* Every successful swap starts a new report, including an asset-only
 * fix. Change the module used for Error names under the same lock. */
static void begin_error_report(const Lib *next) {
    pthread_mutex_lock(&errlog_lock);
    if (next) cur = *next;
    nerrlog = 0;
    err_total = 0;
    pthread_mutex_unlock(&errlog_lock);
}

static void log_error(CbCtx *c, int code, const char *where) {
    err_total++;
    const char *fn = c->err_fn ? c->err_fn : "?";
    int line = c->err_code == code ? c->err_line : 0;
    for (int i = 0; i < nerrlog; i++) {
        ErrEntry *e = &errlog[i];
        if (e->code == code && e->line == line && !strcmp(e->fn, fn) && !strcmp(e->where, where)) {
            e->count++;
            e->last_tick = tick_no;
            return;
        }
    }
    if (nerrlog == ERR_CAP) {
        memmove(errlog, errlog + 1, sizeof(ErrEntry) * (ERR_CAP - 1));
        nerrlog--;
    }
    ErrEntry *e = &errlog[nerrlog++];
    memset(e, 0, sizeof *e);
    e->code = code;
    e->line = line;
    e->count = 1;
    e->first_tick = e->last_tick = tick_no;
    snprintf(e->name, sizeof e->name, "%s", err_name(cur.m, code));
    snprintf(e->fn, sizeof e->fn, "%s", fn);
    snprintf(e->where, sizeof e->where, "%s", where);
    fprintf(stderr, "cbang: %s returned Error %s, raised in %s at line %d (tick %ld)\n", where, e->name, e->fn, e->line, tick_no);
}

static void log_entry_error(CbCtx *c, int code, const char *where) {
    pthread_mutex_lock(&errlog_lock);
    log_error(c, code, where);
    pthread_mutex_unlock(&errlog_lock);
}
static void h_export_error(CbCtx *c, int32_t code, const char *name) {
    char where[80];
    snprintf(where, sizeof where, "%s (called from C)", name);
    log_entry_error(c, code, where);
}

/* Only the holder's tick entry may contain a phase. As for an uncaught
 * tick Error, copy both names before a swap can unload their library. */
static void h_phase_error(int32_t code, const char *phase) {
    char where[80];
    snprintf(where, sizeof where, "phase %s", phase);
    log_entry_error(&ctx, code, where);
}

/* A path for one call. Parallel reads can run on different workers. */
static const char *xfmt_tmp(const char *fmt, ...) {
    static _Thread_local char buf[2400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

/* ---------- memory ---------- */
/* compiled code has the same sum in cb_chunk_shift (rt.h): changing one changes the ABI */
static uint32_t pool_shift(uint32_t slot_size) {
    uint32_t shift = 10;
    while (shift > 0 && ((uint64_t)slot_size << shift) > (1u << 20)) shift--;
    return shift;
}

static void pool_setup(CbPool *p, uint32_t slot_size) {
    memset(p, 0, sizeof *p);
    p->slot_size = slot_size ? slot_size : 1;
    p->shift = pool_shift(p->slot_size);
}

/* make room for at least n slots; 0 on failure */
static int pool_reserve(CbPool *p, uint32_t n, int enforce_limit, size_t *used) {
    uint32_t per = 1u << p->shift;
    while (p->cap < n) {
        size_t bytes = (size_t)per * p->slot_size;
        if (enforce_limit && *used + bytes > mem_limit) return 0;
        if (p->cap > UINT32_MAX - per) return 0;
        uint32_t nchunks = p->cap >> p->shift;
        uint8_t **chunks = realloc(p->chunks, sizeof *chunks * (nchunks + 1));
        if (!chunks) return 0;
        p->chunks = chunks;
        uint32_t *gens = realloc(p->gens, sizeof *gens * ((size_t)p->cap + per));
        if (!gens) return 0;
        p->gens = gens;
        uint8_t *chunk = calloc(per, p->slot_size);
        if (!chunk) return 0;
        memset(p->gens + p->cap, 0, sizeof *gens * per);
        p->chunks[nchunks] = chunk;
        p->cap += per;
        *used += bytes;
    }
    return 1;
}

static void pool_destroy(CbPool *p, size_t *used) {
    uint32_t nchunks = p->cap >> p->shift;
    for (uint32_t i = 0; i < nchunks; i++) free(p->chunks[i]);
    *used -= (size_t)p->cap * p->slot_size <= *used ? (size_t)p->cap * p->slot_size : *used;
    free(p->chunks);
    free(p->gens);
    free(p->free_list);
    memset(p, 0, sizeof *p);
}

static uint8_t *pool_slot(CbPool *p, uint32_t idx) {
    return p->chunks[idx >> p->shift] + (size_t)(idx & ((1u << p->shift) - 1u)) * p->slot_size;
}

/* whether a value of this type is anything but zeros when it is new */
static int needs_init(const CbModule *m, const CbType *t) {
    for (int i = 0; i < t->nfields; i++) {
        const CbField *f = &t->fields[i];
        if (f->has_default || (f->kind == CB_K_STRUCT && needs_init(m, &m->types[f->ref]))) return 1;
    }
    return 0;
}

/* apply the defaults its schema declares to a value that is all zeros */
static void init_fields(const CbModule *m, const CbType *t, uint8_t *p) {
    for (int i = 0; i < t->nfields; i++) {
        const CbField *f = &t->fields[i];
        uint32_t n = f->count ? f->count : 1;
        if (f->kind == CB_K_STRUCT) {
            const CbType *ft = &m->types[f->ref];
            if (!needs_init(m, ft)) continue;
            for (uint32_t k = 0; k < n; k++) init_fields(m, ft, p + f->offset + (size_t)k * f->elem_size);
        } else if (f->has_default) {
            for (uint32_t k = 0; k < n; k++) {
                uint8_t *q = p + f->offset + (size_t)k * f->elem_size;
                if (f->kind == CB_K_BOOL) *q = f->def.i ? 1 : 0;
                else if (f->elem_size == 1) *q = (uint8_t)f->def.i;
                else if (f->elem_size == 2) memcpy(q, &(uint16_t){ (uint16_t)f->def.i }, 2);
                else if (f->elem_size == 8) memcpy(q, &m->wide_defaults[f->def.i], 8);
                else memcpy(q, &f->def, 4);
            }
        }
    }
}

/* zero a value and apply the defaults its schema declares */
static void init_value(const CbModule *m, const CbType *t, uint8_t *p) {
    memset(p, 0, t->size);
    init_fields(m, t, p);
}

static int alloc_in(const CbModule *m, CbCtx *c, int pool, CbHandle *out, size_t *used) {
    CbPool *p = &c->pools[pool];
    uint32_t cap = p->cap;
    uint32_t idx;
    if (p->nfree) idx = p->free_list[--p->nfree];
    else {
        if (p->hi == p->cap && !pool_reserve(p, p->cap + 1, 1, used)) return CB_E_NOMEM;
        idx = p->hi++;
    }
    p->gens[idx]++;
    p->live++;
    c->budget -= p->slot_size / 64 + 1;
    /* Only a chunk grown by this call is fresh from calloc. A free
     * slot or a slot in a previously reserved chunk still needs clearing. */
    if (p->cap != cap) init_fields(m, &m->types[pool], pool_slot(p, idx));
    else init_value(m, &m->types[pool], pool_slot(p, idx));
    out->idx = idx;
    out->gen = p->gens[idx];
    return 0;
}

static int h_alloc(CbCtx *c, int pool, CbHandle *out) {
    return alloc_in(cur.m, c, pool, out, &mem_used);
}

static int h_free(CbCtx *c, int pool, CbHandle h) {
    CbPool *p = &c->pools[pool];
    if (h.idx >= p->hi || !(h.gen & 1u) || p->gens[h.idx] != h.gen) return CB_E_STALE;
    p->gens[h.idx]++;
    p->live--;
    if (p->gens[h.idx] >= 0xFFFFFFF0u) return 0;    /* retire the slot before its generation can wrap */
    if (p->nfree == p->free_cap) {
        uint32_t cap = p->free_cap ? p->free_cap * 2 : 64;
        uint32_t *fl = realloc(p->free_list, sizeof *fl * cap);
        if (!fl) return 0;                          /* the slot is simply not reused */
        p->free_list = fl;
        p->free_cap = cap;
    }
    p->free_list[p->nfree++] = h.idx;
    return 0;
}

static void h_print(CbCtx *c, const char *fmt, ...) {
    c->budget -= 64;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static const char *h_errname(CbCtx *c, int32_t code) {
    (void)c;
    return code ? err_name(cur.m, code) : "none";
}

/* ---------- cores ----------
 * A parallel statement hands its jobs here as a range of indexes. The range is
 * cut into chunks that the calling thread and the workers claim until none are
 * left. Each thread runs with a private context (its own budget, recursion
 * counters and Error record); memory is shared, and the compiler has already
 * proved that no two jobs touch the same memory with one of them writing. */
typedef int (*ParBody)(CbCtx *, void *, int64_t, int64_t);
typedef struct {
    ParBody body;
    void *env;
    int64_t end, grain;
    int64_t next;               /* next unclaimed index */
    int stop;                   /* a job returned an Error */
    int tickets;                /* workers still welcome to join */
    int uncalled;               /* of those, the ones nobody has woken yet */
    uint64_t busy;              /* ns all its threads have spent on its pieces */
    CbCtx *parent;
    int64_t err_at, min_budget;
    int err_code, err_line;
    const char *err_fn;
} ParJob;

#define PAR_MAX 32
static pthread_mutex_t par_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t par_wake = PTHREAD_COND_INITIALIZER, par_idle = PTHREAD_COND_INITIALIZER;
static ParJob *par_job;
static int par_started, par_active;
static uint32_t *par_depth[PAR_MAX];
static int par_depth_n[PAR_MAX];

static uint64_t par_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* What the pieces of each parallel statement took together, of late (ns): the
 * next run of it most likely takes as long. Only the program's own thread looks. */
typedef struct { ParBody body; uint64_t busy; } ParSite;
static ParSite par_sites[1024];
enum { PAR_WORTH = 25000 };     /* ns of work that make waking one more thread at once worth it */

static ParSite *par_site(ParBody body) {
    ParSite *s = &par_sites[((uintptr_t)body >> 4) * 0x9e3779b1u >> 7 & 1023];
    if (s->body != body) { s->body = body; s->busy = 0; }
    return s;
}

static void par_work(ParJob *j, int who) {
    CbCtx w = *j->parent;
    w.in_parallel = 1;
    if (who) {
        /* a worker counts recursion from zero, on its own stack */
        int n = cur.m->ndepth ? cur.m->ndepth : 1;
        if (par_depth_n[who] < n) {
            uint32_t *d = realloc(par_depth[who], sizeof(uint32_t) * (size_t)n);
            if (!d) return;
            par_depth[who] = d;
            par_depth_n[who] = n;
        }
        memset(par_depth[who], 0, sizeof(uint32_t) * (size_t)n);
        w.depth = par_depth[who];
    }
    uint64_t done = 0, from = par_ns();
    for (;;) {
        if (__atomic_load_n(&j->stop, __ATOMIC_ACQUIRE)) break;
        int64_t b = __atomic_fetch_add(&j->next, j->grain, __ATOMIC_ACQ_REL);
        if (b >= j->end) break;
        int64_t e = b + j->grain > j->end ? j->end : b + j->grain;
        int code = j->body(&w, j->env, b, e);
        done++;
        if (code) {
            pthread_mutex_lock(&par_mu);
            if (!j->err_code || b < j->err_at) {
                j->err_code = code;
                j->err_at = b;
                j->err_line = w.err_code == code ? w.err_line : 0;
                j->err_fn = w.err_fn;
            }
            pthread_mutex_unlock(&par_mu);
            __atomic_store_n(&j->stop, 1, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_lock(&par_mu);
    if (w.budget < j->min_budget) j->min_budget = w.budget;
    if (done) j->busy += par_ns() - from;
    par_chunks += done;
    if (who) par_chunks_elsewhere += done;
    pthread_mutex_unlock(&par_mu);
}

/* Wake up to n workers while pieces are left (par_mu is held). The caller wakes
 * as many as the work this statement had last time is worth, at least one, and
 * every worker that joins wakes two more. So a short loop is over before more
 * than one or two have been woken, a long one has them all from the start, and
 * one that has grown long since soon has them too. Waking all of them each time
 * cost more than the work of a short loop.
 * One that is not asleep needs no waking: it looks at par_job before it waits.
 * Each is woken once: the calls hold up those on their way in. */
static void par_call(ParJob *j, int n) {
    if (n > j->uncalled) n = j->uncalled;
    if (!n) return;                     /* before looking at `next`, which every core at work is writing */
    if (__atomic_load_n(&j->next, __ATOMIC_ACQUIRE) >= j->end) return;
    j->uncalled -= n;
    if (n >= par_threads - 1) { pthread_cond_broadcast(&par_wake); return; }
    while (n-- > 0) pthread_cond_signal(&par_wake);
}

static void *par_worker(void *arg) {
    int who = (int)(intptr_t)arg;
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    cb_join_game_group();
#endif
    pthread_mutex_lock(&par_mu);
    for (;;) {
        while (!par_job || par_job->tickets <= 0) pthread_cond_wait(&par_wake, &par_mu);
        ParJob *j = par_job;
        j->tickets--;
        par_active++;
        par_call(j, 2);
        pthread_mutex_unlock(&par_mu);
        par_work(j, who);
        pthread_mutex_lock(&par_mu);
        if (--par_active == 0) pthread_cond_broadcast(&par_idle);
    }
    return NULL;
}

static int game_stack(pthread_attr_t *attr) {
#ifdef _WIN32
    /* winpthreads passes the size as the initial commit to _beginthreadex.
     * Prefer the executable's 64 MiB reserve, committed as the stack grows. */
    IMAGE_DOS_HEADER *exe = (IMAGE_DOS_HEADER *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((char *)exe + exe->e_lfanew);
    if (nt->OptionalHeader.SizeOfStackReserve >= CB_THREAD_STACK) return 0;
#endif
    return pthread_attr_setstacksize(attr, CB_THREAD_STACK);
}

static void par_start(void) {
    if (par_threads < 0) {
#ifdef _WIN32
        long n = (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
        long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
        const char *env = getenv("CBANG_THREADS");
        if (env && atoi(env) > 0) n = atoi(env);
        par_threads = n < 1 ? 1 : n > PAR_MAX ? PAR_MAX : (int)n;
    }
    if (par_started || par_threads <= 1) return;
    par_started = 1;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) { par_threads = 1; return; }
    if (game_stack(&attr) ||
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)) {
        pthread_attr_destroy(&attr);
        par_threads = 1;
        return;
    }
    int made = 1;
    for (int i = 1; i < par_threads; i++) {
        pthread_t t;
        if (pthread_create(&t, &attr, par_worker, (void *)(intptr_t)made) == 0) made++;
    }
    pthread_attr_destroy(&attr);
    par_threads = made;
}

static int h_par_run(CbCtx *c, int64_t begin, int64_t end, int64_t grain, ParBody body, void *env) {
    if (end <= begin) return 0;
    int64_t n = end - begin;
    par_start();
    if (c->in_parallel || par_threads <= 1) return body(c, env, begin, end);    /* already on a worker: run it here */
    if (grain <= 0) {
        /* Many pieces per core, so uneven work evens out; down to one item a
         * piece, because a short loop is as likely sixteen chunks of a world
         * to rebuild as sixteen numbers to add. */
        grain = n / ((int64_t)par_threads * 8);
        if (grain < 1) grain = 1;
    }
    if (n <= grain) return body(c, env, begin, end);
    ParJob j;
    memset(&j, 0, sizeof j);
    j.body = body;
    j.env = env;
    j.end = end;
    j.grain = grain;
    j.next = begin;
    j.parent = c;
    j.min_budget = c->budget;
    int64_t chunks = (n + grain - 1) / grain;
    j.tickets = chunks - 1 < par_threads - 1 ? (int)(chunks - 1) : par_threads - 1;
    j.uncalled = j.tickets;
    ParSite *site = par_site(body);
    uint64_t worth = site->busy / PAR_WORTH;
    pthread_mutex_lock(&par_mu);
    par_job = &j;
    par_runs++;
    par_call(&j, worth < 1 ? 1 : worth > PAR_MAX ? PAR_MAX : (int)worth);
    pthread_mutex_unlock(&par_mu);
    par_work(&j, 0);
    pthread_mutex_lock(&par_mu);
    j.tickets = 0;              /* nobody else may join */
    par_job = NULL;
    while (par_active) pthread_cond_wait(&par_idle, &par_mu);
    pthread_mutex_unlock(&par_mu);
    site->busy = (site->busy + j.busy) / 2;
    c->budget = j.min_budget;
    if (j.err_code) {
        c->err_code = j.err_code;
        c->err_line = j.err_line;
        c->err_fn = j.err_fn;
    }
    return j.err_code;
}

/* ---------- files and assets ---------- */
static Manifest *assets;

/* a name from the program becomes a path only if it cannot leave its directory */
static int take_name(CbSlice name, char out[256]) {
    int n = cb_textlen(name);
    if (n <= 0 || n > 200) return 0;
    memcpy(out, name.p, (size_t)n);
    out[n] = 0;
    return cb_name_ok(out);
}

/* Keep the relative part separate on Windows, so the floor can pin its
 * parents and refuse junctions before opening the file. */
static const char *file_path(const char *sub, const char *rel) {
#ifdef _WIN32
    return xfmt_tmp("%s/%s", sub, rel);
#else
    return xfmt_tmp("%s/%s/%s", prog_dir, sub, rel);
#endif
}

#ifdef _WIN32
#include "winspawn.h"
#include <io.h>

static const char *file_root(const char *path) {
    return cb_win_appdir() && !strncmp(path, "data/", 5) ? cb_win_appdir() : prog_dir;
}

static int game_read(CbCtx *c, const char *path, CbSlice *dst, int32_t *out) {
    int64_t size;
    int fd = cb_game_open(file_root(path), path, &size);
    if (fd < 0) return errno == ENOENT ? CB_E_NOTFOUND : CB_E_IO;
    int err = 0;
    if (size > INT32_MAX || (dst && size > dst->n)) err = CB_E_TOOBIG;
    else if (dst) {
        if (size && _read(fd, dst->p, (unsigned)size) != size) err = CB_E_IO;
        else c->budget -= size / 64 + 16;
    }
    _close(fd);
    if (!err) *out = (int32_t)size;
    return err;
}

static int size_of_file(const char *path, int32_t *out) { return game_read(NULL, path, NULL, out); }
static int read_into(CbCtx *c, const char *path, CbSlice dst, int32_t *out) { return game_read(c, path, &dst, out); }
static int remove_file(const char *path) { return cb_game_remove(file_root(path), path); }
#else
static int remove_file(const char *path) { return unlink(path); }
static int size_of_file(const char *path, int32_t *out) {
    struct stat st;
    if (stat(path, &st)) return errno == ENOENT ? CB_E_NOTFOUND : CB_E_IO;
    if (!S_ISREG(st.st_mode)) return CB_E_NOTFOUND;
    if (st.st_size > INT32_MAX) return CB_E_TOOBIG;
    *out = (int32_t)st.st_size;
    return 0;
}

/* The size belongs to the file that was opened. Another copy of the program
 * can put a new one in its place at any moment (put_file). */
static int read_into(CbCtx *c, const char *path, CbSlice dst, int32_t *out) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? CB_E_NOTFOUND : CB_E_IO;
    struct stat st;
    int e = 0;
    if (fstat(fd, &st)) e = CB_E_IO;
    else if (!S_ISREG(st.st_mode)) e = CB_E_NOTFOUND;
    else if ((uint64_t)st.st_size > dst.n || st.st_size > INT32_MAX) e = CB_E_TOOBIG;
    size_t size = e ? 0 : (size_t)st.st_size, got = 0;
    while (got < size) {
        ssize_t n = read(fd, (char *)dst.p + got, size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (e) return e;
    if (got != size) return CB_E_IO;
    c->budget -= (int64_t)size / 64 + 16;
    *out = (int32_t)size;
    return 0;
}

#endif

static void later_wait(const char *path);
static void later_settle(void) { later_wait(NULL); }
/* A snapshot of the bytes available to the caller on the volume used by
 * file_write. A new program need not have made its data directory yet. */
static int h_file_space(CbCtx *c, int64_t *out) {
    c->budget -= 100;
#ifdef _WIN32
    return cb_game_space(file_root("data/"), out) ? CB_E_IO : 0;
#else
    struct statvfs st;
    if (statvfs(xfmt_tmp("%s/data", prog_dir), &st) &&
        (errno != ENOENT || statvfs(prog_dir, &st))) return CB_E_IO;
    uint64_t blocks = st.f_bavail, unit = st.f_frsize ? st.f_frsize : st.f_bsize;
    if (!unit || blocks > st.f_blocks) return CB_E_IO;
    *out = blocks > INT64_MAX / unit ? INT64_MAX : (int64_t)(blocks * unit);
    return 0;
#endif
}

static int h_file_read(CbCtx *c, CbSlice name, CbSlice dst, int32_t *out) {
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    const char *path = file_path("data", rel);
    later_wait(path);
    return read_into(c, path, dst, out);
}

/* The names of the files in data/, one to a line. Returns the length of the whole list: more than dst
 * has room for means that it holds only the names that fit. */
typedef struct { uint8_t *p; size_t room, n; int64_t cost; int cut; } Names;
static void list_names(Names *l, const char *sub, int depth) {
#ifdef _WIN32
    CbDir *d = cb_game_dir(file_root("data/"), file_path("data", sub));
    const char *leaf;
    while (d && (leaf = cb_readdir(d))) {
        char rel[256];
        if (leaf[0] == '.' || cb_dir_islink(d) || snprintf(rel, sizeof rel, "%s%s", sub, leaf) > 200 || !cb_name_ok(rel)) continue;
        l->cost += 100;
        if (cb_dir_isdir(d)) {
#else
    DIR *d = opendir(file_path("data", sub));
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char rel[256], path[4096];
        struct stat st;
        if (e->d_name[0] == '.' || snprintf(rel, sizeof rel, "%s%s", sub, e->d_name) > 200) continue;
        if (!cb_name_ok(rel) || snprintf(path, sizeof path, "%s/data/%s", prog_dir, rel) >= (int)sizeof path || stat(path, &st)) continue;
        l->cost += 100;
        if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) continue;
        if (S_ISDIR(st.st_mode)) {
#endif
            strcat(rel, "/");
            if (depth < 8) list_names(l, rel, depth + 1);
            continue;
        }
        size_t len = strlen(rel);
        if (len > 4 && !strcmp(rel + len - 4, ".tmp")) continue;     /* the latter: being written */
        rel[len++] = '\n';
        if (!l->cut && l->n + len <= l->room) memcpy(l->p + l->n, rel, len);
        else {
            if (!l->cut) memset(l->p + l->n, 0, l->room - l->n);
            l->cut = 1;
        }
        l->n += len;
    }
#ifdef _WIN32
    if (d) cb_closedir(d);
#else
    if (d) closedir(d);
#endif
}

static int32_t h_file_names(CbCtx *c, CbSlice dst) {
    later_settle();
    Names l = { dst.p, dst.n, 0, 100, 0 };
    list_names(&l, "", 0);
    if (!l.cut) memset(l.p + l.n, 0, l.room - l.n);
    c->budget -= l.cost;
    return l.n > INT32_MAX ? INT32_MAX : (int32_t)l.n;
}

static int h_file_size(CbCtx *c, CbSlice name, int32_t *out) {
    (void)c;
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    const char *path = file_path("data", rel);
    later_wait(path);
    return size_of_file(path, out);
}

/* The files of whoever started the program, if they said it may read them. Only plain files: anything else might
 * make the game wait, or do something by being opened. */
static int files_allowed;

static int open_disk(CbSlice name, int64_t *size) {
    if (!files_allowed) return -CB_E_NOTALLOWED;
#ifdef _WIN32
    int n = cb_textlen(name);
    if (n <= 0 || n >= 32768 * 4) return -CB_E_BADNAME;
    char *path = xstrndup(name.p, (size_t)n);
    int fd = cb_disk_open(path, size);
    int err = errno;
    free(path);
    if (fd < 0) return err == ENOENT ? -CB_E_NOTFOUND : err == EINVAL || err == EILSEQ ? -CB_E_BADNAME : -CB_E_IO;
#else
    char path[4096];
    const uint8_t *p = name.p;
    int n = cb_textlen(name), home = n > 1 && p[0] == '~' && p[1] == '/';
    if (!n || (p[0] != '/' && !home)) return -CB_E_BADNAME;
    const char *start = "";
    if (home) {
        struct passwd *pw;
        start = getenv("HOME");
        if (!start || *start != '/') start = (pw = getpwuid(getuid())) && pw->pw_dir ? pw->pw_dir : "/";
    }
    if (snprintf(path, sizeof path, "%s%.*s", start, n - home, (const char *)p + home) >= (int)sizeof path) return -CB_E_BADNAME;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) return errno == ENOENT || errno == ENOTDIR ? -CB_E_NOTFOUND : -CB_E_IO;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return -CB_E_NOTFOUND; }
    *size = st.st_size;
#endif
    return fd;
}

static int h_disk_size(CbCtx *c, CbSlice name, int64_t *out) {
    c->budget -= 100;
    int fd = open_disk(name, out);
    if (fd < 0) return -fd;
    close(fd);
    return 0;
}

static int h_disk_read(CbCtx *c, CbSlice name, int64_t at, CbSlice dst, int32_t *out) {
    int64_t size;
    c->budget -= 100;
    if (at < 0) return CB_E_BOUNDS;
    int fd = open_disk(name, &size);
    if (fd < 0) return -fd;
    size_t want = dst.n > INT32_MAX ? INT32_MAX : dst.n, got = 0;
    ssize_t n = 0;
#ifdef _WIN32
    if (at >= size) want = 0;
    if (want && _lseeki64(fd, at, SEEK_SET) < 0) { close(fd); return CB_E_IO; }
    while (got < want && (n = _read(fd, (uint8_t *)dst.p + got, (unsigned)(want - got))) > 0) got += (size_t)n;
#else
    while (got < want && ((n = pread(fd, (uint8_t *)dst.p + got, want - got, (off_t)at + (off_t)got)) > 0 || (n < 0 && errno == EINTR)))
        if (n > 0) got += (size_t)n;
#endif
    close(fd);
    if (n < 0) return CB_E_IO;
    c->budget -= (int64_t)got / 64;
    *out = (int32_t)got;
    return 0;
}

#ifdef _WIN32
static int put_file(char *path, size_t root, const void *data, size_t n) {
    (void)root;
    return cb_game_put(file_root(path), path, data, n) ? CB_E_IO : 0;
}
#else
/* Locks and ordinary writes can create directories before the first save.
 * Remember where they added entries. Like writes to data/, these updates
 * are serialized with the writer. If full, sync the entire path instead. */
enum { MAX_PARENTS = 64 };
static char new_parents[MAX_PARENTS][256];
static int nparents;

static int parent_index(const char *name) {
    for (int i = 0; i < nparents; i++) if (!strcmp(name, new_parents[i])) return i;
    return -1;
}

/* The first `root` characters of the path are there already. */
static void make_parents(const char *file, size_t root) {
    // Queued names are also read by the program while the writer runs.
    char path[2048];
    strcpy(path, file);
    char *parent = path + root;
    for (char *p = path + root + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (!mkdir(path, 0755) && !strncmp(file + root, "/data/", 6) && nparents < MAX_PARENTS) {
            *parent = 0;
            if (parent_index(path + root) < 0) strcpy(new_parents[nparents++], path + root);
            *parent = '/';
        }
        *p = '/';
        parent = p;
    }
}

/* Writes the file whole, or not at all. */
static int put_file(char *path, size_t root, const void *data, size_t n) {
    char tmp[2100], *me = process_name();
    make_parents(path, root);
    snprintf(tmp, sizeof tmp, "%s.%s.tmp", path, me);      /* other copies of the program may be writing it too */
    free(me);
    FILE *f = fopen(tmp, "wb");
    if (!f) return CB_E_IO;
    size_t put = fwrite(data, 1, n, f);
    if (fclose(f) || put != n || rename(tmp, path)) { unlink(tmp); return CB_E_IO; }
    return 0;
}

#endif

/* Files written beside the program (file_write_later): copies of what they are to hold, in the order they were asked for.
 * A disk that others keep busy can take tens of milliseconds over a file that takes a third of one otherwise. */
typedef struct Later { struct Later *next; size_t n; int save; char path[2048]; uint8_t data[]; } Later;
enum { LATER_BYTES = 256 * 1024 * 1024 };
static pthread_mutex_t later_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t later_more = PTHREAD_COND_INITIALIZER, later_done = PTHREAD_COND_INITIALIZER;
static Later *later_first, **later_end = &later_first;
static size_t later_bytes;
static int later_left, later_failed, later_running;

#ifndef _WIN32
static int sync_save(int fd) {
#ifdef __APPLE__
    if (!fcntl(fd, F_FULLFSYNC)) return 0;
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) return -1;
#endif
    return fsync(fd);
}

static int sync_directory(const char *dir) {
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    // A searchable, writable directory need not be readable.
    if (fd < 0) return errno != EACCES;
    int failed = sync_save(fd) && errno != EINVAL && errno != ENOTSUP;
    close(fd);
    return failed;
}

enum { WRITE_BATCH = 64 };
typedef struct Staged { char tmp[2100]; int fd, old; } Staged;

static int stage_file(Staged *s, const char *dir, Later *l) {
    // A short name fits a single FAT entry. '~' cannot occur in a program's
    // own file names. Use the same creation mode and umask as file_write.
    int fd = -1;
    for (int i = 0; i < 16; i++) {
        unsigned id;
        if (getentropy(&id, sizeof id)) return -1;
        snprintf(s->tmp, sizeof s->tmp, "%s/~%07x.tmp", dir, id & 0xfffffff);
        fd = open(s->tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) return -1;
    for (size_t put = 0; put < l->n;) {
        ssize_t n = write(fd, l->data + put, l->n - put);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); unlink(s->tmp); return -1; }
        put += n;
    }
    return fd;
}

// Stage several files in one directory before asking for a flush. Journaling
// filesystems can then commit them together. Publish them in request order.
static int put_batch(Later *first, int count) {
    Staged files[WRITE_BATCH];
    char dir[2048];
    strcpy(dir, first->path);
    *strrchr(dir, '/') = 0;
    make_parents(first->path, strlen(prog_dir));
    int failed = 0;
    Later *l = first;
    for (int i = 0; i < count; i++) {
        if (i) l = l->next;
        Staged *s = &files[i];
        s->old = -1;
        s->fd = stage_file(s, dir, l);
#ifdef __linux__
        // Start data writeback for all of them before waiting on the first.
        if (s->fd >= 0 && count > 1) sync_file_range(s->fd, 0, 0, SYNC_FILE_RANGE_WRITE);
#endif
    }
    l = first;
    for (int i = 0; i < count; i++) {
        if (i) l = l->next;
        Staged *s = &files[i];
        if (s->fd < 0 || sync_save(s->fd)) { failed = 1; continue; }
#ifdef __linux__
        // FAT can free the old cluster chain before the directory points
        // at the new one. Keep the old inode alive through the directory sync.
        struct statfs fs;
        int fat = !fstatfs(s->fd, &fs) && (fs.f_type == MSDOS_SUPER_MAGIC || fs.f_type == EXFAT_SUPER_MAGIC);
        if (fat) {
            s->old = open(l->path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
            if (s->old < 0 && errno != ENOENT) { failed = 1; continue; }
        }
#endif
        if (rename(s->tmp, l->path)) { failed = 1; continue; }
        s->tmp[0] = 0;
#ifdef __linux__
        if (fat && sync_save(s->fd)) failed = 1; // FAT writes the directory entry through the inode
#endif
    }
    // Flush the renames, then any new directory entries on the way up.
    // Keep a failed sync pending for the next save.
    size_t root = strlen(prog_dir);
    for (int direct = 1;; direct = 0) {
        int i = parent_index(dir + root);
        if (direct || i >= 0 || nparents == MAX_PARENTS) {
            if (sync_directory(dir)) failed = 1;
            else if (i >= 0 && nparents < MAX_PARENTS) {
                nparents--;
                memmove(new_parents[i], new_parents[nparents], sizeof new_parents[i]);
            }
        }
        if (!nparents || !dir[root]) break;
        *strrchr(dir, '/') = 0;
    }
    for (int i = 0; i < count; i++) {
        Staged *s = &files[i];
        if (s->old >= 0) close(s->old);
        if (s->fd < 0) continue;
        if (close(s->fd)) failed = 1;
        if (s->tmp[0]) unlink(s->tmp);
    }
    return failed ? CB_E_IO : 0;
}
#endif

static void *later_main(void *arg) {
    (void)arg;
    pthread_mutex_lock(&later_mu);
    for (;;) {
        while (!later_first) pthread_cond_wait(&later_more, &later_mu);
        Later *l = later_first;
        int count = 1;
#ifndef _WIN32
        size_t prefix = (size_t)(strrchr(l->path, '/') - l->path) + 1;
        for (Later *p = l->next; l->save && p && p->save && count < WRITE_BATCH; p = p->next) {
            if (strncmp(p->path, l->path, prefix) || strchr(p->path + prefix, '/')) break;
            count++;
        }
#endif
        pthread_mutex_unlock(&later_mu);
        int e;
#ifndef _WIN32
        if (l->save) e = put_batch(l, count);
        else
#endif
            e = put_file(l->path, strlen(prog_dir), l->data, l->n);
        pthread_mutex_lock(&later_mu);
        if (e) later_failed = e;
        for (int i = 0; i < count; i++) {
            l = later_first;
            later_first = l->next;
            later_bytes -= l->n;
            free(l);
        }
        if (!later_first) later_end = &later_first;
        __atomic_sub_fetch(&later_left, count, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&later_done);
    }
    return NULL;
}

/* A read of one file need not wait for an unrelated save. Names from
 * the program are ASCII, even on filesystems that ignore their case.
 * A list, mutation, restart or exit still waits for the entire queue. */
static void later_wait(const char *path) {
    if (!__atomic_load_n(&later_left, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&later_mu);
    while (later_first) {
        if (path) {
            Later *l = later_first;
#ifdef _WIN32
            while (l && _stricmp(l->path, path)) l = l->next;
#else
            while (l && strcasecmp(l->path, path)) l = l->next;
#endif
            if (!l) break;
        }
        pthread_cond_wait(&later_done, &later_mu);
    }
    pthread_mutex_unlock(&later_mu);
}

static int write_name(const char *sub, CbSlice name, CbSlice src, int32_t n, char path[2048]) {
    if (cb_restoring()) return CB_E_BUSY;
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    if (n < 0 || (uint32_t)n > src.n) return CB_E_BOUNDS;
    if (n > 64 * 1024 * 1024) return CB_E_TOOBIG;
#ifdef _WIN32
    if (cb_bundle() && strcmp(sub, "data")) return CB_E_NOTALLOWED;
    snprintf(path, 2048, "%s/%s", sub, rel);
#else
    if (snprintf(path, 2048, "%s/%s/%s", prog_dir, sub, rel) >= 2048) return CB_E_BADNAME;
#endif
    return 0;
}

/* under one of the program's directories */
static int write_under(CbCtx *c, const char *sub, CbSlice name, CbSlice src, int32_t n) {
    char path[2048];
    int e = write_name(sub, name, src, n, path);
    if (!e) e = put_file(path, strlen(prog_dir), src.p, (size_t)n);
    if (!e) c->budget -= n / 64 + 16;
    return e;
}

static int h_file_write(CbCtx *c, CbSlice name, CbSlice src, int32_t n) { later_settle(); return write_under(c, "data", name, src, n); }

static int queue_file(CbCtx *c, CbSlice name, CbSlice src, int32_t n, int save) {
    char path[2048];
    int e = write_name("data", name, src, n, path);
    if (e) return e;
    pthread_mutex_lock(&later_mu);
    pthread_t t;
    if (!later_running && !pthread_create(&t, NULL, later_main, NULL)) { pthread_detach(t); later_running = 1; }
    int runs = later_running, full = later_bytes + (size_t)n > LATER_BYTES;
    pthread_mutex_unlock(&later_mu);
    if (!runs) return CB_E_IO;
    if (full) later_settle();
    Later *l = malloc(sizeof *l + (size_t)n);
    if (!l) return CB_E_NOMEM;
    l->next = NULL;
    l->n = (size_t)n;
    l->save = save;
    memcpy(l->path, path, sizeof l->path);
    memcpy(l->data, src.p, (size_t)n);
    pthread_mutex_lock(&later_mu);
    *later_end = l;
    later_end = &l->next;
    later_bytes += l->n;
    __atomic_add_fetch(&later_left, 1, __ATOMIC_RELEASE);
    pthread_cond_signal(&later_more);
    pthread_mutex_unlock(&later_mu);
    c->budget -= n / 64 + 16;
    return 0;
}

static int h_file_write_later(CbCtx *c, CbSlice name, CbSlice src, int32_t n) { return queue_file(c, name, src, n, 0); }
static int h_file_save_later(CbCtx *c, CbSlice name, CbSlice src, int32_t n) { return queue_file(c, name, src, n, 1); }

/* How many are not in place yet. Says once that one could not be written. */
static int h_file_writes_left(CbCtx *c, int32_t *out) {
    (void)c;
    pthread_mutex_lock(&later_mu);
    int e = later_failed;
    later_failed = 0;
    *out = later_left;
    pthread_mutex_unlock(&later_mu);
    return e;
}

static int h_file_remove(CbCtx *c, CbSlice name) {
    if (cb_restoring()) return CB_E_BUSY;
    later_settle();
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    c->budget -= 100;
    if (remove_file(file_path("data", rel))) return errno == ENOENT ? CB_E_NOTFOUND : CB_E_IO;
    return 0;
}

/* Independent advisory locks, kept across code changes. The original
 * file_lock and file_unlock always use slot zero. */
static int held_fd[2] = { -1, -1 };
static char held_name[2][256];

static void release_file(int slot) {
    if (held_fd[slot] >= 0) close(held_fd[slot]);
    held_fd[slot] = -1;
}

static int h_file_lock_at(CbCtx *c, int32_t slot, CbSlice name, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (slot < 0 || slot > 1) return CB_E_BOUNDS;
    char rel[256], path[2048];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    c->budget -= 100;
    if (held_fd[slot] >= 0) { *out = !strcmp(rel, held_name[slot]); return 0; }
    if (held_fd[1 - slot] >= 0 && !strcmp(rel, held_name[1 - slot])) { *out = 0; return 0; }
#ifdef _WIN32
    snprintf(path, sizeof path, "data/%s", rel);
    later_settle();
    int fd = cb_game_lock(file_root(path), path);
    if (fd < 0) {
        *out = 0;
        if (errno == EAGAIN) return 0;
        return errno == ENOTSUP ? CB_E_NOTALLOWED : CB_E_IO;
    }
#else
    if (snprintf(path, sizeof path, "%s/data/%s", prog_dir, rel) >= (int)sizeof path) return CB_E_BADNAME;
    later_settle();
    make_parents(path, strlen(prog_dir));
    char *slash = strrchr(path, '/');
    *slash = 0;
    int writable = !access(path, W_OK);
    *slash = '/';
    if (!writable) return CB_E_IO;
    int fd = open(path, O_RDWR | O_CREAT | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY, 0600);
    if (fd < 0) return CB_E_IO;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return CB_E_IO; }
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        int err = errno;
        close(fd);
        *out = 0;
        if (err == EWOULDBLOCK) return 0;
        if (err == ENOLCK || err == EOPNOTSUPP || err == ENOTSUP || err == ENOSYS) return CB_E_NOTALLOWED;
        return CB_E_IO;
    }
#endif
    held_fd[slot] = fd;
    strcpy(held_name[slot], rel);
    *out = 1;
    return 0;
}

static int h_file_unlock_at(CbCtx *c, int32_t slot) {
    if (cb_restoring()) return CB_E_BUSY;
    if (slot < 0 || slot > 1) return CB_E_BOUNDS;
    c->budget -= 100;
    later_settle();
    release_file(slot);
    return 0;
}

static int h_file_lock(CbCtx *c, CbSlice name, int32_t *out) {
    return h_file_lock_at(c, 0, name, out);
}

static int h_file_unlock(CbCtx *c) { return h_file_unlock_at(c, 0); }

/* ticks per second this program is run at; 0 if it runs as fast as it can */
static int tick_hz;
static int window_rate = -1;            /* -1: original --fps pacing, 0: follow the display */
static int valid_window_rate(int hz) { return hz == 0 || (hz >= 10 && hz <= 1000); }
static void h_window_tick_rate(CbCtx *c, int32_t hz) {
    (void)c;
    if (!floor_headless() && valid_window_rate(hz)) window_rate = hz;
}
static int32_t h_tick_rate(CbCtx *c) { (void)c; return tick_hz; }

/* the program asks to end, as if its window were closed: the tick under way finishes, and no other begins */
static int quit_itself;
static void h_quit(CbCtx *c) { (void)c; quit_itself = 1; set_quit(); }

/* A program that asks whether it is being closed gets one tick more when it is, to put its things away. */
static int asks_closing, is_closing;
static int32_t h_closing(CbCtx *c) { (void)c; asks_closing = 1; return is_closing; }

static int exit_code;
static void h_exit_status(CbCtx *c, int32_t n) { (void)c; exit_code = n & 255; }

/* whether copy N of this program is running (--many) */
static void sock_name(const char *dir, int copy, char *out, size_t n);
#ifdef _WIN32
static int pipe_exists(const char *path);
#else
static int sock_connect(const char *path);
#endif
static int32_t h_copy_running(CbCtx *c, int32_t n) {
    char path[108];
    c->budget -= 200;
    if (n == copy_no) return 1;
    if (n < 1 || n > CB_MAX_COPIES) return 0;
    sock_name(prog_dir, n, path, sizeof path);
#ifdef _WIN32
    return pipe_exists(path);
#else
    int fd = access(path, F_OK) ? -1 : sock_connect(path);
    if (fd >= 0) close(fd);
    return fd >= 0;
#endif
}

/* the program asks to start again: done after the tick under way (do_restart) */
static int want_restart;
static void do_restart(void);
static void h_restart(CbCtx *c) { (void)c; __atomic_store_n(&want_restart, 1, __ATOMIC_RELAXED); }

/* ---------- the program's own source ----------
 * A program can read and write the files it is made of, under changeable/,
 * and ask for them to be applied to itself: the same thing `cbang apply`
 * does, started from inside. What it does with that is its business; a
 * server handing new code to its clients is one use. The compiler runs as a
 * separate process, so a tick never waits for it. */
static int h_source_write(CbCtx *c, CbSlice name, CbSlice src, int32_t n) { return write_under(c, "changeable", name, src, n); }

static int h_source_read(CbCtx *c, CbSlice name, CbSlice dst, int32_t *out) {
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    return read_into(c, file_path("changeable", rel), dst, out);
}

static int h_source_size(CbCtx *c, CbSlice name, int32_t *out) {
    (void)c;
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    return size_of_file(file_path("changeable", rel), out);
}

static int h_source_remove(CbCtx *c, CbSlice name) {
    if (cb_restoring()) return CB_E_BUSY;
#ifdef _WIN32
    if (cb_bundle()) return CB_E_NOTALLOWED;
#endif
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    c->budget -= 100;
    if (remove_file(file_path("changeable", rel))) return errno == ENOENT ? CB_E_NOTFOUND : CB_E_IO;
    return 0;
}

#ifdef _WIN32
static HANDLE apply_process, apply_read, apply_job;
#else
static pid_t apply_pid;
static int apply_fd = -1;
#endif
static int apply_state;      /* 0 never asked, 1 under way, 2 applied, 3 refused */
static char apply_text[8192];
static size_t apply_len;

/* takes what the compiler has said so far, and notices when it is done */
static void apply_poll(void) {
    if (apply_state != 1) return;
#ifdef _WIN32
    /* Check for exit first so we do not drop output written during the poll. */
    DWORD wait = WaitForSingleObject(apply_process, 0);
#endif
    for (;;) {
        char buf[1024];
#ifdef _WIN32
        DWORD n, ready;
        if (!PeekNamedPipe(apply_read, NULL, 0, NULL, &ready, NULL) || !ready ||
            !ReadFile(apply_read, buf, sizeof buf, &n, NULL) || !n) break;
#else
        ssize_t n = read(apply_fd, buf, sizeof buf);
        if (n <= 0) break;
#endif
        size_t room = sizeof apply_text - 1 - apply_len;
        if ((size_t)n > room) n = (ssize_t)room;
        memcpy(apply_text + apply_len, buf, (size_t)n);
        apply_len += (size_t)n;
        apply_text[apply_len] = 0;
    }
#ifdef _WIN32
    if (wait == WAIT_TIMEOUT) return;
    DWORD code;
    apply_state = wait == WAIT_OBJECT_0 && GetExitCodeProcess(apply_process, &code) && code == 0 ? 2 : 3;
    CloseHandle(apply_read);
    CloseHandle(apply_process);
    CloseHandle(apply_job);
#else
    int status = 0;
    if (waitpid(apply_pid, &status, WNOHANG) != apply_pid) return;
    close(apply_fd);
    apply_fd = -1;
    apply_state = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 2 : 3;
#endif
}

#ifndef _WIN32
extern char **environ;
#endif
static int h_source_apply(CbCtx *c) {
    if (cb_restoring()) return CB_E_BUSY;
    apply_poll();
    if (apply_state == 1) return CB_E_BUSY;
    c->budget -= 5000;
#ifdef _WIN32
    if (cb_bundle()) return CB_E_NOTALLOWED;
    HANDLE writer;
    if (!CreatePipe(&apply_read, &writer, NULL, 0)) return CB_E_IO;
    const char *argv[] = { self_path(), "--cbang", "apply", prog_dir, "--quick", NULL };
    apply_job = cb_job();
    apply_process = apply_job ? cb_spawn(self_path(), argv, NULL, writer, writer, apply_job) : NULL;
    CloseHandle(writer);
    if (!apply_process) {
        CloseHandle(apply_read);
        if (apply_job) CloseHandle(apply_job);
        return CB_E_IO;
    }
#else
    int fds[2];
    if (pipe(fds)) return CB_E_IO;
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    char *argv[] = { (char *)self_path(), "--cbang", "apply", (char *)prog_dir, "--quick", NULL };
    int rc = posix_spawn(&apply_pid, self_path(), &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc) { close(fds[0]); return CB_E_IO; }
    apply_fd = fds[0];
#endif
    apply_len = 0;
    apply_text[0] = 0;
    apply_state = 1;
    return 0;
}

static int32_t h_source_state(CbCtx *c) { (void)c; apply_poll(); return apply_state; }

/* what the compiler said about the last apply: its errors, or its "ok" */
static int32_t h_source_message(CbCtx *c, CbSlice dst) {
    (void)c;
    apply_poll();
    size_t n = apply_len < dst.n ? apply_len : dst.n;
    memcpy(dst.p, apply_text, n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}

static int h_asset_read(CbCtx *c, CbSlice name, CbSlice dst, int32_t *out) {
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    const Asset *a = cb_manifest_find(assets, rel);
    if (!a) return CB_E_NOTFOUND;
    return read_into(c, file_path("binary/assets", a->hash), dst, out);
}

static int h_asset_size(CbCtx *c, CbSlice name, int32_t *out) {
    (void)c;
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    const Asset *a = cb_manifest_find(assets, rel);
    if (!a) return CB_E_NOTFOUND;
    *out = (int32_t)a->size;
    return 0;
}

/* a number that changes whenever the asset's content does; 0 if there is no such asset */
static int32_t h_asset_version(CbCtx *c, CbSlice name) {
    (void)c;
    char rel[256];
    if (!take_name(name, rel)) return 0;
    const Asset *a = cb_manifest_find(assets, rel);
    return a ? a->version : 0;
}

static int32_t h_assets_version(CbCtx *c) { (void)c; return assets ? assets->version : 0; }

/* ---------- loading ---------- */
static int unsafe_allowed;
#ifdef _WIN32
#define MODULE_SUFFIX ".dll"
static void dlclose(void *dl) { FreeLibrary((HMODULE)dl); }
static void *dlsym(void *dl, const char *name) { return (void *)GetProcAddress((HMODULE)dl, name); }
#else
#define MODULE_SUFFIX ".so"
#endif

/* said by the library's .meta, before loading it runs any of its code */
static int built_unsafe(const char *path) {
    size_t n = strlen(path);
    size_t suffix = sizeof MODULE_SUFFIX - 1;
    char *meta = n > suffix ? read_file(xfmt("%.*s.meta", (int)(n - suffix), path), NULL) : NULL;
#ifdef _WIN32
    if (cb_bundle() && (!meta || strncmp(meta, "schema=", 7))) { free(meta); return -1; }
#endif
    int is = meta && strstr(meta, "\nunsafe=1\n");
    free(meta);
    return is;
}

static int cfiles_open(Lib *l);
static int lib_open(const char *path, Lib *l, Buf *why) {
    static const char refused[] = "this program has unsafe code, which can do anything you can: start it with --allow unsafe if you trust it";
    if (!unsafe_allowed) {
        int unsafe = built_unsafe(path);
#ifdef _WIN32
        if (unsafe < 0) { buf_printf(why, "cannot read packaged metadata for %s", path); return -1; }
#endif
        if (unsafe) { buf_puts(why, refused); return -1; }
    }
#ifdef _WIN32
    wchar_t *absolute = cb_wpath(path);
    if (!absolute) { buf_printf(why, "invalid library path %s", path); return -1; }
    l->dl = LoadLibraryExW(absolute, NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    DWORD error = GetLastError();
    free(absolute);
    if (!l->dl) { buf_printf(why, "cannot load %s (Windows error %lu)", path, error); return -1; }
#else
    l->dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!l->dl) { buf_printf(why, "cannot load %s: %s", path, dlerror()); return -1; }
#endif
    const CbModule *(*get)(void) = (const CbModule *(*)(void))dlsym(l->dl, "cbang_module");
    if (!get) { buf_printf(why, "%s is not a cbang binary", path); dlclose(l->dl); return -1; }
    l->m = get();
    int abi = l->m->abi & ~(CB_ABI_UNSAFE | CB_ABI_KINDS | CB_ABI_POINTERS);
    if (l->m->abi & CB_ABI_UNSAFE && !unsafe_allowed) {
        buf_puts(why, refused);
        dlclose(l->dl);
        return -1;
    }
    if (abi != CB_ABI && !(abi == CB_ABI_WIDE && floor_level() >= CB_WIDE_LEVEL)) { buf_printf(why, "%s was built for a different cbang", path); dlclose(l->dl); return -1; }
    if (cfiles_open(l)) { buf_printf(why, "%s was built for a different cbang", path); dlclose(l->dl); return -1; }
    l->places = NULL;
    if (l->m->abi & CB_ABI_POINTERS) {
        l->places = dlsym(l->dl, "cbang_places_v1");
        /* what it says in memory may be text in the library: that stays, too */
#ifdef _WIN32
        HMODULE pinned;
        int keep = l->places && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                                   (LPCWSTR)l->dl, &pinned);
#else
        int keep = l->places && dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
#endif
        if (!keep) { buf_printf(why, "cannot keep %s loaded", path); dlclose(l->dl); return -1; }
    }
    return 0;
}

#include "native.h"

/* The globals. Where memory holds pointers they never move and take room as
 * they grow, so all the address space they may need is theirs from the start. */
static void *globals_new(const CbModule *m) {
    size_t size = m->types[m->state_type].size;
#ifdef _WIN32
    if (!size) size = 1;
    if (!(m->abi & CB_ABI_POINTERS)) return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    void *p = VirtualAlloc(NULL, CB_MAX_TYPE_BYTES, MEM_RESERVE, PAGE_READWRITE);
    if (p && !VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE)) { VirtualFree(p, 0, MEM_RELEASE); return NULL; }
    return p;
#else
    if (!(m->abi & CB_ABI_POINTERS)) return calloc(1, size ? size : 1);
    void *p = mmap(NULL, CB_MAX_TYPE_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

static void globals_free(const CbModule *m, void *p) {
#ifdef _WIN32
    (void)m;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
#else
    if (p && m->abi & CB_ABI_POINTERS) munmap(p, CB_MAX_TYPE_BYTES);
    else free(p);
#endif
}

static void release_memory(const CbModule *m, CbCtx *c, size_t *used) {
    if (c->pools)
        for (int i = 0; i < m->ntypes; i++) pool_destroy(&c->pools[i], used);
    free(c->pools);
    globals_free(m, c->state);
    free(c->depth);
}

/* the program's memory as a fresh start has it: every global at its default, every pool empty.
 * The old memory, if any, is let go only once the new is in place. */
static int reset_memory(const CbModule *m, CbCtx *c, size_t *used) {
    /* zeroed pages from the system: globals the program never writes take no memory */
    uint8_t *state = globals_new(m);
    CbPool *pools = calloc((size_t)m->ntypes, sizeof *pools);
    uint32_t *depth = calloc((size_t)(m->ndepth ? m->ndepth : 1), sizeof *depth);
    if (!state || !pools || !depth) { globals_free(m, state); free(pools); free(depth); return -1; }
    release_memory(m, c, used);
    c->state = state;
    c->pools = pools;
    c->depth = depth;
    if (c != &ctx || report_fd < 0) init_fields(m, &m->types[m->state_type], c->state);
    for (int i = 0; i < m->ntypes; i++) pool_setup(&c->pools[i], m->types[i].size);
    return 0;
}

static int fresh_memory(void) { return reset_memory(cur.m, &ctx, &mem_used); }

#include "islands.h"
static void send_reply(int fd, Buf *reply);
#include "dump.h"

/* Between ticks only. Each retired module still in use has at least one
 * island or dump slot. The current one either needs no pin or has a slot
 * that cannot belong to a retired module, so there is always room. */
static void retire_module(void *dl) {
    static Pin pins[ISLANDS + DUMP_SLOTS + 1];
    Pin *pin = pins;
    while (pin->refs) pin++;
    pin->dl = dl;
    islands_reset(pin);
    for (int i = 0; i < DUMP_SLOTS; i++) {
        Dump *d = &dumps[i];
        if (d->module && !d->pin) { d->pin = pin; pin->refs++; }
    }
    if (!pin->refs && !cfiles_stay) dlclose(dl);
}

static void run_entry(int (*fn)(CbCtx *), const char *where) {
    ctx.budget = tick_budget;
    ctx.err_code = 0;
    ctx.err_fn = NULL;
    if (cur.m->ndepth) memset(ctx.depth, 0, sizeof(uint32_t) * (size_t)cur.m->ndepth);
    int e = fn(&ctx);
    if (e) log_entry_error(&ctx, e, where);
}

/* ---------- migration ---------- */
/* What a migration knows before it copies anything, worked out once per type
 * rather than once per value: which old field each new field takes its value
 * from, how enum values map, and which types are laid out exactly as before.
 * A value of such a type is copied as its bytes, a pool of it is handed over
 * as it is, and an array of plain values is copied in one go: memory the size
 * of a large program migrates in the time it takes to copy, not to walk. */
typedef struct {
    const CbModule *om, *nm;
    const CbPlaces *op, *np;    /* both, where the program's memory held pointers and does so now: see layout.c */
    char *in_place;             /* new global -> 1 where it stays as it is, bytes and all */
    CbCtx mctx;
    Buf *why;
    int *old_of;                /* new type -> the old type of that name, or -1 */
    const CbField ***named;     /* new type, new field -> the old field of that name, or NULL */
    const CbField ***from;      /* the same where its value can be kept, else NULL */
    const CbMigrate **fn;       /* new type -> its migrate function, or NULL */
    signed char *same;          /* new type -> 1 laid out as the old one, 0 not, -1 not yet known */
    int32_t **emap;             /* new enum -> new value of each old value (-1 none), or NULL */
} Mig;

static const CbType *type_named(const CbModule *m, const char *name) {
    for (int i = 0; i < m->ntypes; i++)
        if (!strcmp(m->types[i].name, name)) return &m->types[i];
    return NULL;
}

static int cmp_field_name(const void *a, const void *b) { return strcmp((*(const CbField *const *)a)->name, (*(const CbField *const *)b)->name); }

static const CbMigrate *migrate_for(const CbModule *m, const char *type) {
    for (int i = 0; i < m->nmigrate; i++)
        if (!strcmp(m->migrate[i].type, type)) return &m->migrate[i];
    return NULL;
}

static int migration_v2(const CbModule *m) {
    return !strncmp(m->from_schema_hash, CB_MIG_V2, sizeof CB_MIG_V2 - 1);
}

static const char *old_name(const CbModule *m, int type, int field, const char *name) {
    if (migration_v2(m))
        for (const CbRename *r = m->renames; r->from; r++)
            if (r->type == type && r->field == field) return r->from;
    return name;
}

static int field_compat(Mig *g, const CbField *of, const CbField *nf) {
    if ((of->count == 0) != (nf->count == 0) || of->kind != nf->kind) return 0;
    if (of->kind == CB_K_STRUCT || of->kind == CB_K_HANDLE) return g->old_of[nf->ref] == of->ref;
    if (of->kind == CB_K_ENUM) return !strcmp(g->om->enums[of->ref].name, g->nm->enums[nf->ref].name);
    return 1;
}

/* every old value means the same; there may be new ones after them */
static int enum_same(Mig *g, int ne) {
    const int32_t *map = g->emap[ne];
    if (!map) return 0;
    for (int i = 0; i < g->om->nenums; i++) {
        const CbEnum *oe = &g->om->enums[i];
        if (strcmp(oe->name, g->nm->enums[ne].name)) continue;
        for (int32_t v = 0; v < oe->n; v++)
            if (map[v] != v) return 0;
        return 1;
    }
    return 0;
}

/* a struct that stays where it is, whatever was added to it: the compiler put that into its spare room */
static int type_stays(Mig *g, int ni) {
    return g->np && ni < g->nm->state_type && g->np->stays[ni] && g->old_of[ni] >= 0 && g->old_of[ni] < g->om->state_type && g->op->stays[g->old_of[ni]];
}

/* a value of new type ni has exactly the bytes of the old one: same size, the
 * same fields at the same places, nothing for a migrate function to do */
static int type_same(Mig *g, int ni) {
    if (g->same[ni] >= 0) return g->same[ni];
    g->same[ni] = 0;    /* a struct never contains itself by value; this only guards */
    int oi = g->old_of[ni];
    const CbType *nt = &g->nm->types[ni];
    if (type_stays(g, ni)) return g->same[ni] = 1;     /* mig_validate compares the two */
    if (oi < 0 || g->fn[ni]) return 0;
    const CbType *ot = &g->om->types[oi];
    if (ot->size != nt->size || ot->nfields != nt->nfields) return 0;
    for (int k = 0; k < nt->nfields; k++) {
        const CbField *of = &ot->fields[k], *nf = &nt->fields[k];
        if (g->from[ni][k] != of || of->offset != nf->offset || of->count != nf->count ||
            of->elem_size != nf->elem_size)
            return 0;
        if (nf->kind == CB_K_STRUCT && !type_same(g, nf->ref)) return 0;
        if (nf->kind == CB_K_ENUM && !enum_same(g, nf->ref)) return 0;
    }
    g->same[ni] = 1;
    return 1;
}

static void mig_free(Mig *g) {
    if (g->from)
        for (int i = 0; i < g->nm->ntypes; i++) free(g->from[i]);
    if (g->named)
        for (int i = 0; i < g->nm->ntypes; i++) free(g->named[i]);
    free(g->named);
    if (g->emap)
        for (int i = 0; i < g->nm->nenums; i++) free(g->emap[i]);
    free(g->old_of);
    free(g->from);
    free(g->fn);
    free(g->same);
    free(g->emap);
    free(g->in_place);
}

static int mig_plan(Mig *g) {
    int nt = g->nm->ntypes, ne = g->nm->nenums;
    g->old_of = calloc((size_t)nt, sizeof *g->old_of);
    g->from = calloc((size_t)nt, sizeof *g->from);
    g->named = calloc((size_t)nt, sizeof *g->named);
    g->fn = calloc((size_t)nt, sizeof *g->fn);
    g->same = calloc((size_t)nt, sizeof *g->same);
    g->emap = calloc((size_t)(ne ? ne : 1), sizeof *g->emap);
    if (!g->old_of || !g->from || !g->named || !g->fn || !g->same || !g->emap) return -1;
    for (int j = 0; j < ne; j++) {
        const CbEnum *e = &g->nm->enums[j];
        for (int i = 0; i < g->om->nenums; i++) {
            const CbEnum *oe = &g->om->enums[i];
            if (strcmp(oe->name, e->name)) continue;
            if (!(g->emap[j] = malloc(sizeof(int32_t) * (size_t)(oe->n > e->n ? oe->n : e->n) + 4))) return -1;
            for (int32_t v = 0; v < oe->n; v++) {
                g->emap[j][v] = -1;
                for (int32_t w = 0; w < e->n; w++)
                    if (!strcmp(e->members[w], oe->members[v])) { g->emap[j][v] = w; break; }
            }
            for (int32_t v = oe->n; v < e->n; v++) g->emap[j][v] = -1;
            break;
        }
    }
    for (int i = 0; i < nt; i++) {
        const char *name = old_name(g->nm, i, -1, g->nm->types[i].name);
        const CbType *ot = type_named(g->om, name);
        g->old_of[i] = ot ? (int)(ot - g->om->types) : -1;
    }
    for (int i = 0; i < nt; i++) {
        const CbType *t = &g->nm->types[i], *ot = g->old_of[i] < 0 ? NULL : &g->om->types[g->old_of[i]];
        g->fn[i] = migrate_for(g->nm, t->name);
        g->same[i] = -1;
        if (!(g->from[i] = calloc((size_t)(t->nfields ? t->nfields : 1), sizeof **g->from))) return -1;
        if (!(g->named[i] = calloc((size_t)(t->nfields ? t->nfields : 1), sizeof **g->named))) return -1;
        if (!ot || !ot->nfields) continue;
        /* the old fields by name: a program's globals are thousands of fields */
        const CbField **by = malloc(sizeof *by * (size_t)ot->nfields);
        if (!by) return -1;
        for (int k = 0; k < ot->nfields; k++) by[k] = &ot->fields[k];
        qsort(by, (size_t)ot->nfields, sizeof *by, cmp_field_name);
        for (int k = 0; k < t->nfields; k++) {
            const CbField *key = &t->fields[k];
            CbField lookup = { .name = old_name(g->nm, i, k, key->name) };
            const CbField *needle = &lookup, **hit = bsearch(&needle, by, (size_t)ot->nfields, sizeof *by, cmp_field_name);
            if (!hit) continue;
            g->named[i][k] = *hit;
            if (field_compat(g, *hit, key)) g->from[i][k] = *hit;
        }
        free(by);
    }
    for (int i = 0; i < nt; i++) type_same(g, i);
    return 0;
}

/* writes only what differs, so that memory never used stays unused */
static void copy_into(uint8_t *dst, const uint8_t *src, size_t n) {
    for (size_t at = 0; at < n; at += 4096) {
        size_t k = n - at < 4096 ? n - at : 4096;
        if (memcmp(dst + at, src + at, k)) memcpy(dst + at, src + at, k);
    }
}

/* copies into memory that is already zero, leaving out the blocks that are
 * zero in the old: a page of the new memory that only ever held zeros stays
 * unwritten, so it takes no memory and costs no time */
static void copy_into_zeros(uint8_t *dst, const uint8_t *src, size_t n) {
    static const uint8_t zeros[4096];
    size_t at = 0;
    while (at < n) {
        size_t k = sizeof zeros - ((uintptr_t)(dst + at) & (sizeof zeros - 1));     /* up to the end of the new memory's page */
        if (k > n - at) k = n - at;
        if (memcmp(src + at, zeros, k)) memcpy(dst + at, src + at, k);
        at += k;
    }
}

/* a number or a pointer, whose bytes are its value */
static int plain_kind(int kind) {
    return kind == CB_K_INT || kind == CB_K_FLOAT || kind == CB_K_BYTE || kind == CB_K_LONG || kind == CB_K_DOUBLE || (kind >= CB_K_SHORT && kind <= CB_K_PTR);
}

/* element by element, a new field has the bytes of the old one it comes from */
static int same_elements(Mig *g, const CbField *of, const CbField *nf) {
    return of->elem_size == nf->elem_size &&
        (plain_kind(nf->kind) || nf->kind == CB_K_BOOL || nf->kind == CB_K_ERR || nf->kind == CB_K_HANDLE ||
         (nf->kind == CB_K_STRUCT && g->same[nf->ref]) || (nf->kind == CB_K_ENUM && enum_same(g, nf->ref)));
}

/* fills a value of new type ni from the old one's bytes; np is new: zeros,
 * then its defaults */
static int conv_struct(Mig *g, int ni, const uint8_t *op, uint8_t *np) {
    const CbType *nt = &g->nm->types[ni];
    if (g->same[ni]) { memcpy(np, op, nt->size); return 0; }
    for (int i = 0; i < nt->nfields; i++) {
        const CbField *nf = &nt->fields[i];
        const CbField *of = g->from[ni][i];
        if (!of || (ni == g->nm->state_type && g->in_place && g->in_place[i])) continue;     /* keeps its default; a migrate function may set it */
        uint32_t on = of->count ? of->count : 1, nn = nf->count ? nf->count : 1;
        uint32_t n = on < nn ? on : nn;
        const uint8_t *oq0 = op + of->offset;
        uint8_t *nq0 = np + nf->offset;
        if (same_elements(g, of, nf)) {
            size_t bytes = (size_t)n * nf->elem_size;
            /* a plain field with no default is still all zeros in the new value */
            if (bytes >= 65536 && (nf->kind == CB_K_STRUCT ? !needs_init(g->nm, &g->nm->types[nf->ref]) : !nf->has_default)) copy_into_zeros(nq0, oq0, bytes);
            else memcpy(nq0, oq0, bytes);
            continue;
        }
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *oq = oq0 + (size_t)k * of->elem_size;
            uint8_t *nq = nq0 + (size_t)k * nf->elem_size;
            switch (nf->kind) {
            case CB_K_BOOL: *nq = *oq ? 1 : 0; break;
            case CB_K_ERR: memcpy(nq, oq, 4); break;
            case CB_K_HANDLE: memcpy(nq, oq, sizeof(CbHandle)); break;
            case CB_K_ENUM: {
                /* enum values are matched by member name */
                int32_t v;
                memcpy(&v, oq, 4);
                const int32_t *map = g->emap[nf->ref];
                if (map && v >= 0 && v < g->om->enums[of->ref].n && map[v] >= 0) memcpy(nq, &map[v], 4);
                break;
            }
            case CB_K_STRUCT: {
                int e = conv_struct(g, nf->ref, oq, nq);
                if (e) return e;
                break;
            }
            default: break;
            }
        }
    }
    const CbMigrate *mf = g->fn[ni];
    if (mf) {
        int e = mf->fn(&g->mctx, op, np);
        if (!e && g->mctx.budget < 0) e = CB_E_BUDGET;
        if (e) {
            buf_printf(g->why, "migrate %s returned Error %s at line %d", nt->name, err_name(g->nm, e), g->mctx.err_line);
            return e;
        }
    }
    return 0;
}

/* Something may point to a value of this type, so the compiler has to have left every field where it was. */
static int stays_validate(Mig *g, int ni) {
    const CbType *nt = &g->nm->types[ni], *ot = &g->om->types[g->old_of[ni]];
    int ok = nt->size == ot->size;
    for (int k = 0; ok && k < nt->nfields; k++) {
        const CbField *nf = &nt->fields[k], *of = g->named[ni][k];
        if (!of) continue;
        ok = g->from[ni][k] && of->offset == nf->offset && of->count == nf->count && same_elements(g, of, nf);
    }
    if (!ok) buf_printf(g->why, "%s structs cannot stay where they are", nt->name);
    return ok ? 0 : -1;
}

static int mig_validate(Mig *g) {
    for (int i = 0; i < g->nm->nold; i++) {
        const CbType *ot = type_named(g->om, g->nm->old_sizes[i].type);
        if (!ot || ot->size != g->nm->old_sizes[i].size ||
            (migration_v2(g->nm) && ot - g->om->types != i)) {
            buf_printf(g->why, "the new code's idea of the old %s does not match the running program", g->nm->old_sizes[i].type);
            return -1;
        }
    }
    for (int i = 0; i < g->nm->ntypes; i++) {
        const CbType *nt = &g->nm->types[i];
        if (type_stays(g, i) && stays_validate(g, i)) return -1;
        if (g->old_of[i] < 0 || g->fn[i]) continue;
        for (int k = 0; k < nt->nfields; k++) {
            if (g->named[i][k] && !g->from[i][k]) {
                buf_printf(g->why, "%s.%s changed type and there is no migrate %s", nt->name, nt->fields[k].name, nt->name);
                return -1;
            }
        }
    }
    /* Check the final pool footprint before allocating anything. A large
     * element added to a populated vector can multiply its size manyfold.
     * Count transferred pools once and round rebuilt pools to whole chunks. */
    uint64_t remaining = mem_limit;
    for (int i = 0; i < g->nm->ntypes; i++) {
        int oi = g->old_of[i];
        if (i == g->nm->state_type || oi < 0 || oi == g->om->state_type) continue;
        CbPool *old = &ctx.pools[oi];
        uint32_t size = g->nm->types[i].size;
        uint64_t per = 1u << pool_shift(size);
        uint64_t slots = g->same[i] ? old->cap : (old->hi + per - 1) / per * per;
        if (slots * size > remaining) {
            buf_puts(g->why, "migrated pools exceed the memory limit");
            return -1;
        }
        remaining -= slots * size;
    }
    return 0;
}

/* Builds the new memory beside the old one. The old memory is untouched until
 * everything has succeeded, so a failed migration changes nothing. A pool
 * whose type is laid out as before is not copied: it moves to the new memory
 * once nothing can fail any more. */
static void mark_in_place(Mig *g) {
    int st = g->nm->state_type;
    const CbType *t = &g->nm->types[st];
    if (g->fn[st]) return;      /* migrate state sees and may write everything */
    for (int k = 0; k < t->nfields; k++) {
        const CbField *nf = &t->fields[k], *of = g->from[st][k];
        g->in_place[k] = of && of->offset == nf->offset && of->count == nf->count && same_elements(g, of, nf);
    }
}

/* The globals stay in their block: what is not in place is written into it
 * from `made`. Nothing that stays is there, as the compiler gives a global
 * that is new or has moved a place that never was another's. */
static void globals_settle(Mig *g, const uint8_t *made) {
    const CbType *nt = &g->nm->types[g->nm->state_type], *ot = &g->om->types[g->om->state_type];
    uint8_t *at = ctx.state;
    char *stays = calloc((size_t)(ot->nfields ? ot->nfields : 1), 1);
    for (int k = 0; stays && k < nt->nfields; k++)
        if (g->in_place[k]) stays[g->from[g->nm->state_type][k] - ot->fields] = 1;
    for (int k = 0; stays && k < ot->nfields; k++) {
        const CbField *of = &ot->fields[k];
        if (!stays[k] && !g->op->pinned[k]) memset(at + of->offset, 0, (size_t)(of->count ? of->count : 1) * of->elem_size);
    }
    free(stays);
    for (int k = 0; k < nt->nfields; k++) {
        const CbField *nf = &nt->fields[k];
        if (!g->in_place[k]) copy_into(at + nf->offset, made + nf->offset, (size_t)(nf->count ? nf->count : 1) * nf->elem_size);
    }
}

static int migrate_memory(const Lib *nl, uint32_t *depth, void **out_state, CbPool **out_pools, Buf *why) {
    const CbModule *nm = nl->m;
    Mig g;
    memset(&g, 0, sizeof g);
    g.om = cur.m;
    g.nm = nm;
    if (cur.places && nl->places) {
        g.op = cur.places;
        g.np = nl->places;
    }
    g.why = why;
    g.mctx.budget = tick_budget > INT64_MAX / 50 ? INT64_MAX : tick_budget * 50;
    g.mctx.depth = depth;
    if (migration_v2(nm)) g.mctx.pools = ctx.pools;  /* checked read-only in migrate bodies */
    g.mctx.host = &host;
    if (mig_plan(&g)) { mig_free(&g); buf_puts(why, "out of memory while migrating"); return -1; }
    if (mig_validate(&g)) { mig_free(&g); return -1; }
    if (g.np) {
        if (!(g.in_place = calloc((size_t)nm->types[nm->state_type].nfields + 1, 1))) { mig_free(&g); buf_puts(why, "out of memory while migrating"); return -1; }
        mark_in_place(&g);
    }

    const CbType *nst = &nm->types[nm->state_type];
    /* zeroed pages from the system: only what the program has written is copied into them */
    uint8_t *state = g.np ? calloc(1, nst->size) : globals_new(nm);
    CbPool *pools = calloc((size_t)nm->ntypes, sizeof *pools);
    int ok = state && pools;
#ifdef _WIN32
    /* Committing an already committed page preserves all its data. A
     * failed growth must be known before we change anything in place. */
    if (ok && g.np && nst->size && !VirtualAlloc(ctx.state, nst->size, MEM_COMMIT, PAGE_READWRITE)) ok = 0;
#endif
    if (!ok) buf_puts(why, "out of memory while migrating");
    for (int i = 0; ok && i < nm->ntypes; i++) pool_setup(&pools[i], nm->types[i].size);
    if (ok) {
        init_fields(nm, nst, state);
        if (conv_struct(&g, nm->state_type, ctx.state, state)) ok = 0;
    }
    for (int i = 0; ok && i < nm->ntypes; i++) {
        if (i == nm->state_type || g.old_of[i] < 0 || g.old_of[i] == cur.m->state_type || g.same[i]) continue;
        const CbType *nt = &nm->types[i];
        CbPool *op = &ctx.pools[g.old_of[i]], *np = &pools[i];
        if (!pool_reserve(np, op->hi, 0, &mem_used)) { buf_puts(why, "out of memory while migrating"); ok = 0; break; }
        np->hi = op->hi;
        np->live = op->live;
        if (op->hi) memcpy(np->gens, op->gens, sizeof(uint32_t) * op->hi);
        if (op->nfree) {
            np->free_list = malloc(sizeof(uint32_t) * op->nfree);
            if (!np->free_list) { buf_puts(why, "out of memory while migrating"); ok = 0; break; }
            memcpy(np->free_list, op->free_list, sizeof(uint32_t) * op->nfree);
            np->nfree = np->free_cap = op->nfree;
        }
        for (uint32_t s = 0; s < op->hi; s++) {
            if (!(op->gens[s] & 1u)) continue;
            uint8_t *nq = pool_slot(np, s);
            init_value(nm, nt, nq);
            if (conv_struct(&g, i, pool_slot(op, s), nq)) { ok = 0; break; }
        }
    }
    if (!ok) {
        if (pools) for (int i = 0; i < nm->ntypes; i++) pool_destroy(&pools[i], &mem_used);
        free(pools);
        if (g.np) free(state);
        else globals_free(nm, state);
        mig_free(&g);
        return -1;
    }
    if (g.np) {
        globals_settle(&g, state);
        free(state);
        state = ctx.state;
    }
    for (int i = 0; i < nm->ntypes; i++) {
        if (i == nm->state_type || g.old_of[i] < 0 || g.old_of[i] == cur.m->state_type || !g.same[i]) continue;
        pools[i] = ctx.pools[g.old_of[i]];
        memset(&ctx.pools[g.old_of[i]], 0, sizeof *ctx.pools);     /* now the new memory's: destroying the old pools leaves it */
    }
    mig_free(&g);
    *out_state = state;
    *out_pools = pools;
    return 0;
}

/* A swap has two halves. Loading the new library can take the operating system
 * over 100 ms, so it happens on a thread while the game keeps ticking. The
 * switch itself runs between two ticks and costs only the migration. */
typedef struct {
    int active;         /* requested and not yet finished */
    int done;           /* the loader has finished; written by the loader thread */
    int threaded;
    int failed;
    int fd;             /* the client waiting for the outcome */
    char path[1200];
    int has_lib;        /* the code changed */
    Lib lib;
    char assets_id[17];
    Manifest *man;      /* the assets changed */
    Buf why;
    pthread_t thread;
    double t0, load_ms;
} Pending;
static Pending pend;

static int start_game_thread(pthread_t *game, void *(*entry)(void *), void *arg);
#ifdef CB_NATIVE_GPU
#include "prewarm.h"
#endif

static void *loader_main(void *arg) {
    (void)arg;
    if (pend.assets_id[0]) {
        pend.man = cb_manifest_load(prog_dir, pend.assets_id);
        if (!pend.man) { buf_printf(&pend.why, "cannot read the asset snapshot %s", pend.assets_id); pend.failed = 1; }
        /* a new or changed shader file: get the driver's slow work done here, not in a tick */
        for (int i = 0; pend.man && assets && i < pend.man->n; i++) {
            const Asset *now = &pend.man->items[i], *was = cb_manifest_find(assets, now->name);
            if ((was && !strcmp(was->hash, now->hash)) || now->size <= 0 || now->size > 1024 * 1024) continue;
            size_t len;
            char path[2400];
            snprintf(path, sizeof path, "%s/binary/assets/%s", prog_dir, now->hash);
            char *text = read_file(path, &len);
            if (!text) continue;
            gpu_warm(was ? was->hash : NULL, now->hash, text, len);     /* a new file is read for how it wants to be built */
            free(text);
        }
    }
    if (!pend.failed && pend.has_lib) pend.failed = lib_open(pend.path, &pend.lib, &pend.why);
    if (!pend.failed && pend.has_lib) cfiles_prepare(&pend.lib);
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
    if (!pend.failed && pend.man && assets && pend.threaded)
        run_warm(pend.has_lib ? pend.lib : cur, prog_dir, assets, pend.man);
#endif
    if (pend.failed && pend.man) { cb_manifest_free(pend.man); pend.man = NULL; }
    pend.load_ms = now_ms() - pend.t0;
    __atomic_store_n(&pend.done, 1, __ATOMIC_RELEASE);
    cb_notify();
    return NULL;
}

/* returns 1 if the answer will come later, from swap_poll */
static int swap_begin(char *arg, Buf *reply) {
    char *hash = arg, *aid = strchr(arg, ' ');
    if (aid) *aid++ = 0;
    if (strlen(hash) != 16 || strspn(hash, "0123456789abcdef") != 16 || (aid && (strlen(aid) != 16 || strspn(aid, "0123456789abcdef") != 16))) {
        buf_puts(reply, "refused: bad version id\n");
        return 0;
    }
    int code_changed = strcmp(hash, "0000000000000000") && strcmp(hash, cur.m->code_hash);     /* all zeros: keep the code */
    int assets_changed = aid && (!assets || strcmp(aid, assets->id));
    if (!code_changed && !assets_changed) { buf_puts(reply, "ok: already running this version\n"); return 0; }
    if (pend.active) { buf_puts(reply, "refused: another change is still being applied; run cbang apply again\n"); return 0; }
    memset(&pend, 0, sizeof pend);
    pend.has_lib = code_changed;
    if (assets_changed) snprintf(pend.assets_id, sizeof pend.assets_id, "%s", aid);
    if (snprintf(pend.path, sizeof pend.path, "%s/binary/%s" MODULE_SUFFIX, prog_dir, hash) >= (int)sizeof pend.path) {
        buf_puts(reply, "refused: program path too long\n");
        return 0;
    }
    buf_puts(&pend.why, "");
    pend.t0 = now_ms();
    pend.fd = -1;
    pend.active = 1;
    pend.threaded = 1;
    if (start_game_thread(&pend.thread, loader_main, NULL)) {
        pend.threaded = 0;
        loader_main(NULL);
    }
    return 1;
}

static void swap_finish(Lib nl, double load_ms, Buf *reply) {
    Buf why = { 0 };
    buf_puts(&why, "");
    double t0 = now_ms(), migrate_ms = 0;
    int migrated = 0;
    uint32_t *depth = calloc((size_t)(nl.m->ndepth ? nl.m->ndepth : 1), sizeof *depth);
    if (!depth) { dlclose(nl.dl); buf_puts(reply, "refused: out of memory\n"); return; }

    if (!cfiles_fits(&nl)) {
        dlclose(nl.dl);
        free(depth);
        buf_puts(reply, "refused: this build was made against a different running version; run cbang apply again\n");
        return;
    }
    cfiles_carry(&nl, cur.m, ctx.state, 1);
    const char *from = nl.m->from_schema_hash;
    if (migration_v2(nl.m)) from += sizeof CB_MIG_V2 - 1;
    int same = !strcmp(nl.m->schema_hash, cur.m->schema_hash);
    if (same && !*from) {
        buf_printf(reply, "ok: code swapped at tick %ld, memory untouched\n", tick_no);
    } else {
        if (strcmp(from, cur.m->schema_hash)) {
            dlclose(nl.dl);
            free(depth);
            buf_puts(reply, "refused: this build was made against a different running version; run cbang apply again\n");
            return;
        }
        void *state;
        CbPool *pools;
        if (migrate_memory(&nl, depth, &state, &pools, &why)) {
            dlclose(nl.dl);
            free(depth);
            buf_printf(reply, "refused: %s; nothing was changed\n", why.p);
            return;
        }
        for (int i = 0; i < cur.m->ntypes; i++) pool_destroy(&ctx.pools[i], &mem_used);
        free(ctx.pools);
        if (state != ctx.state) globals_free(cur.m, ctx.state);
        ctx.state = state;
        ctx.pools = pools;
        migrated = 1;
        migrate_ms = now_ms() - t0;
        buf_printf(reply, "ok: code swapped at tick %ld, memory migrated%s\n", tick_no, same ? ", its layout as before" : " to the new layout");
    }
    free(ctx.depth);
    ctx.depth = depth;
    cfiles_carry(&nl, nl.m, ctx.state, 0);
    cfiles_swap(&nl);
    retire_module(cur.dl);
    begin_error_report(&nl);
    SwapRec *r = &swaps[nswaps++ % 8];
    r->tick = tick_no;
    r->load_ms = load_ms;
    r->migrate_ms = migrate_ms;
    r->total_ms = now_ms() - t0;
    r->migrated = migrated;
}

#ifdef _WIN32
static void pipe_reply(int fd, const Buf *reply);
#endif
static void send_reply(int fd, Buf *reply) {
#ifdef _WIN32
    if (fd >= 0) pipe_reply(fd, reply);
#else
    size_t off = 0;
    while (fd >= 0 && off < reply->n) {
        ssize_t w = write(fd, reply->p + off, reply->n - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    if (fd >= 0) close(fd);
#endif
    free(reply->p);
    reply->p = NULL;
}

/* called between ticks: completes a swap whose library has finished loading */
static void swap_poll(int wait) {
    islands_poll();
    dump_poll();
    if (!pend.active) return;
    if (!wait && !__atomic_load_n(&pend.done, __ATOMIC_ACQUIRE)) return;
    if (pend.threaded) pthread_join(pend.thread, NULL);
    Buf reply = { 0 };
    buf_puts(&reply, "");
    if (pend.failed) buf_printf(&reply, "refused: %s\n", pend.why.p);
    else {
        if (pend.has_lib) swap_finish(pend.lib, pend.load_ms, &reply);
        /* code and assets are one change: a refused swap leaves both as they were */
        if (pend.man && (!pend.has_lib || !strncmp(reply.p, "ok", 2))) {
            cb_manifest_free(assets);
            assets = pend.man;
            pend.man = NULL;
            if (pend.has_lib) { reply.p[--reply.n] = 0; buf_puts(&reply, "; assets updated\n"); }
            else {
                begin_error_report(NULL);
                buf_printf(&reply, "ok: assets updated at tick %ld, code and memory untouched\n", tick_no);
            }
        }
        cb_manifest_free(pend.man);
    }
    send_reply(pend.fd, &reply);
    free(pend.why.p);
    pend.active = 0;
    cb_notify();                        /* a program that sleeps shows its new self at once */
}

static const char *kind_name(const CbModule *m, const CbField *f) {
    switch (f->kind) {
    case CB_K_INT: return "int";
    case CB_K_FLOAT: return "float";
    case CB_K_LONG: return "long";
    case CB_K_UINT: return "uint";
    case CB_K_ULONG: return "ulong";
    case CB_K_SHORT: return "short";
    case CB_K_USHORT: return "ushort";
    case CB_K_SBYTE: return "sbyte";
    case CB_K_DOUBLE: return "double";
    case CB_K_BOOL: return "bool";
    case CB_K_BYTE: return "byte";
    case CB_K_ERR: return "Error";
    case CB_K_ENUM: return m->enums[f->ref].name;
    case CB_K_STRUCT: return m->types[f->ref].name;
    case CB_K_HANDLE: return xfmt("%s@", m->types[f->ref].name);
    default: return "int";
    }
}

/* the running layout as C! declarations, in the form the compiler writes */
static void do_schema(Buf *b) {
    const CbModule *m = cur.m;
    if (cur.places) { buf_puts(b, cur.places->text); return; }
    for (int i = 0; i < m->nenums; i++) {
        buf_printf(b, "enum %s {", m->enums[i].name);
        for (int k = 0; k < m->enums[i].n; k++) buf_printf(b, "%s %s", k ? "," : "", m->enums[i].members[k]);
        buf_puts(b, " }\n");
    }
    for (int i = 0; i < m->ntypes; i++) {
        const CbType *t = &m->types[i];
        int is_state = i == m->state_type;
        if (!is_state) buf_printf(b, "struct %s {", t->name);
        for (int k = 0; k < t->nfields; k++) {
            const CbField *f = &t->fields[k];
            const char *sep = is_state ? "" : " ";
            if (f->count) buf_printf(b, "%s%s %s[%u];", sep, kind_name(m, f), f->name, f->count);
            else buf_printf(b, "%s%s %s;", sep, kind_name(m, f), f->name);
            if (is_state) buf_puts(b, "\n");
        }
        if (!is_state) buf_puts(b, " }\n");
    }
}

static void do_errors(Buf *b) {
    pthread_mutex_lock(&errlog_lock);
    if (!nerrlog) buf_puts(b, "no uncaught Errors since the last swap\n");
    else buf_printf(b, "%ld uncaught Errors since the last swap:\n", err_total);
    for (int i = 0; i < nerrlog; i++) {
        ErrEntry *e = &errlog[i];
        buf_printf(b, "  %s raised in %s at line %d, returned from %s: %ld times (ticks %ld to %ld)\n", e->name, e->fn, e->line, e->where,
                   e->count, e->first_tick, e->last_tick);
    }
    pthread_mutex_unlock(&errlog_lock);
}

/* ---------- control socket ---------- */
static RunOpts *run_opts;
static char sock_path[108];
#ifdef _WIN32
#include "wincontrol.h"
#else
static int srv = -1;
static void server_close(void) { close(srv); }
#endif

/* One program can run several times at once (--many): the first copy answers
 * to its directory's name, the others to DIR@2, DIR@3 and so on. */
static const char *copy_split(const char *dir, char out[4096], int *copy) {
    const char *at = strrchr(dir, '@');
    *copy = 1;
    if (!at || at == dir || !at[1] || strlen(at + 1) > 3 || strspn(at + 1, "0123456789") != strlen(at + 1) ||
        atoi(at + 1) < 1 || atoi(at + 1) > CB_MAX_COPIES) return dir;
#ifdef _WIN32
    if (cb_isdir(dir)) return dir;
#else
    struct stat st;
    if (stat(dir, &st) == 0) return dir;
#endif
    snprintf(out, 4096, "%.*s", (int)(at - dir), dir);
    *copy = atoi(at + 1);
    return out;
}

/* DIR of DIR@N; the caller's own copy */
char *cb_plain_dir(const char *dir, int *copy) {
    char plain[4096];
    int n;
    dir = copy_split(dir, plain, &n);
    if (copy) *copy = dir == plain ? n : 0;
    return xstrdup(dir);
}

#ifndef _WIN32
static void sock_name(const char *dir, int copy, char *out, size_t n) {
    char real[4096];
    if (!realpath(dir, real)) snprintf(real, sizeof real, "%s", dir);
    char hex[17];
    hash_hex(fnv1a(real, strlen(real), FNV_SEED), hex);
    if (copy > 1) snprintf(out, n, "/tmp/cbang-%s-%d.sock", hex, copy);
    else snprintf(out, n, "/tmp/cbang-%s.sock", hex);
}

#endif

void cb_sock_path(const char *dir, char *out, size_t n) {
    char plain[4096];
    int copy;
    dir = copy_split(dir, plain, &copy);
    sock_name(dir, copy, out, n);
}

#ifndef _WIN32
static int sock_connect(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr)) {
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}

/* the numbers of the copies of DIR that are running now, lowest first */
int cb_copies(const char *dir, int *numbers, int max) {
    char path[108];
    int n = 0;
    for (int i = 1; i <= CB_MAX_COPIES && n < max; i++) {
        sock_name(dir, i, path, sizeof path);
        if (!access(path, F_OK)) numbers[n++] = i;
    }
    if (n < 2) return n;                /* one, or its socket left behind: whoever connects next finds out which */
    int live = 0;
    for (int i = 0; i < n; i++) {
        sock_name(dir, numbers[i], path, sizeof path);
        int fd = sock_connect(path);
        if (fd < 0) continue;
        close(fd);
        numbers[live++] = numbers[i];
    }
    return live;
}

static int server_start(void) {
    /* Only one start at a time looks for a free place: two at once would take the same one. */
    int lock = open(prog_dir, O_RDONLY | O_CLOEXEC);
    if (lock >= 0) flock(lock, LOCK_EX);
    for (int i = 1; ; i++) {
        copy_no = i;
        if (i > CB_MAX_COPIES) { fprintf(stderr, "cbang: %d copies of %s are running already\n", CB_MAX_COPIES, prog_dir); close(lock); return -1; }
        sock_name(prog_dir, i, sock_path, sizeof sock_path);
        int fd = access(sock_path, F_OK) ? -1 : sock_connect(sock_path);
        if (fd < 0) break;
        close(fd);
        if (run_opts->many) continue;
        fprintf(stderr, "cbang: %s is already running; use `cbang apply %s` to change it\n", prog_dir, prog_dir);
        if (lock >= 0) close(lock);
        return -1;
    }
    unlink(sock_path);
    srv = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", sock_path);
    int failed = srv < 0 || bind(srv, (struct sockaddr *)&addr, sizeof addr) || listen(srv, 64);
    if (failed) fprintf(stderr, "cbang: cannot open control socket %s: %s\n", sock_path, strerror(errno));
    if (lock >= 0) close(lock);
    if (failed) return -1;
    chmod(sock_path, 0600);
    fcntl(srv, F_SETFD, FD_CLOEXEC);
    fcntl(srv, F_SETFL, fcntl(srv, F_GETFL) | O_NONBLOCK);
    return 0;
}

static int prepare(const char *dir);
#include "upgrade.h"
#include "spare.h"
#else
static const int spare_waits, retired;
static void spare_ready(void) { }
static void spare_look(void) { }
static void spare_ended(int status) { (void)status; }
void cb_pictured(void) { }
int cb_restoring(void) { return 0; }
int cb_upgrade(const char *dir, int report) {
    (void)dir; (void)report;
    fprintf(stderr, "cbang: upgrade is not supported on Windows\n");
    return 1;
}
#endif
static int32_t h_spare(CbCtx *c) { (void)c; return spare_waits; }
static int32_t h_process_id(CbCtx *c) { (void)c; return (int32_t)getpid(); }

static void shot_reply(int fd, const char *path, int failed) {
    Buf reply = { 0 };
    if (failed == SHOT_NO_PICTURE) buf_puts(&reply, "failed: no picture came back from the GPU\n");
    else buf_printf(&reply, failed ? "failed: cannot write %s\n" : "ok: wrote %s\n", path);
    send_reply(fd, &reply);
}

#ifdef CB_NATIVE_GPU
static void movie_reply(int fd, const char *path, int failed) {
    Buf reply = { 0 };
    buf_printf(&reply, failed ? "failed: cannot record %s\n" : "ok: %s\n", path);
    send_reply(fd, &reply);
}
#endif

/* returns 1 if the answer is deferred and the connection must stay open */
static int handle_command(char *line, Buf *reply) {
    char *arg = strchr(line, ' ');
    if (arg) *arg++ = 0;
    if (!strcmp(line, "status")) {
        buf_printf(reply, "running code=%s source=%s schema=%s assets=%s tick=%ld errors=%ld floor=%d migration=2 migrates-same=1"
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
                   " prewarm=1"
#endif
                   "%s%s\n", cur.m->code_hash, cur.m->source_hash,
                   cur.m->schema_hash, assets ? assets->id : "none", tick_no, err_total, floor_level(),
                   cb_light_build() ? " light-edits=1" : "", spare_waits ? " waits" : "");
    } else if (!strcmp(line, "swap") && arg) {
        return swap_begin(arg, reply);
    } else if (!strcmp(line, "schema")) {
        do_schema(reply);
    } else if (!strcmp(line, "perf")) {
        do_perf(reply, arg);
    } else if (!strcmp(line, "audio")) {
        floor_audio_stats(reply);
        mic_stats(reply);
    } else if (!strcmp(line, "net")) {
        net_stats(reply);
    } else if (!strcmp(line, "gpu")) {
        gpu_stats(reply);
    } else if (!strcmp(line, "pty")) {
        pty_stats(reply);
        term_stats(reply);
    } else if (!strcmp(line, "decoder")) {
        decode_stats(reply);
        opus_stats(reply);
    } else if (!strcmp(line, "prop") && arg) {
        desk_prop(arg, reply);
    } else if (!strcmp(line, "wav") && arg) {
        if (floor_audio_wav(arg)) buf_printf(reply, "failed: cannot write %s\n", arg);
        else buf_printf(reply, "ok: wrote %s\n", arg);
    } else if (!strcmp(line, "errors")) {
        do_errors(reply);
    } else if (!strcmp(line, "window") && arg) {
        if (floor_window_show(!strcmp(arg, "show"))) buf_puts(reply, "failed: there is no window\n");
        else buf_puts(reply, "ok\n");
    } else if (!strcmp(line, "key") && arg) {
        int code = 0, down = 0;
        if (sscanf(arg, "%d %d", &code, &down) == 2) { floor_set_key(code, down); buf_puts(reply, "ok\n"); }
        else buf_puts(reply, "failed: usage: key CODE 0|1\n");
    } else if (!strcmp(line, "mouse") && arg) {
        float x = 0, y = 0;
        if (sscanf(arg, "%f %f", &x, &y) == 2) { floor_set_mouse(x, y); buf_puts(reply, "ok\n"); }
        else buf_puts(reply, "failed: usage: mouse X Y\n");
    } else if (!strcmp(line, "button") && arg) {
        int b = 0, down = 0;
        if (sscanf(arg, "%d %d", &b, &down) == 2 && b >= 1 && b <= 5) { floor_set_button(b, down); buf_puts(reply, "ok\n"); }
        else buf_puts(reply, "failed: usage: button MOUSE_LEFT|MOUSE_MIDDLE|MOUSE_RIGHT|MOUSE_BACK|MOUSE_FORWARD 0|1\n");
    } else if (!strcmp(line, "wheel") && arg) {
        float x = 0, y = 0;
        if (sscanf(arg, "%f %f", &x, &y) == 2) { floor_add_wheel(x, y); buf_puts(reply, "ok\n"); }
        else buf_puts(reply, "failed: usage: wheel DX DY\n");
    } else if (!strcmp(line, "type") && arg) {
        floor_add_text(arg);
        buf_puts(reply, "ok\n");
    } else if (!strcmp(line, "step") && arg) {
        long n = atol(arg);
        if (n < 1 || n > 100000000) buf_puts(reply, "failed: step takes a tick count\n");
        else { pending_steps += n; buf_printf(reply, "ok: running %ld ticks\n", n); }
    } else if (!strcmp(line, "quit")) {
        set_quit();
        buf_puts(reply, "ok: quitting\n");
    } else {
        buf_puts(reply, "failed: unknown command\n");
    }
    return 0;
}

/* the program's clock where there is no window: it goes by ticks, and by what it slept */
/* without a window or a terminal, time is counted in ticks, so that the same steps give the same result */
static int counted_time(void) { return run_opts->headless && !run_opts->terminal; }
static int64_t program_ms(void) { return (int64_t)tick_no * 1000 / (tick_hz > 0 ? tick_hz : 60) + (int64_t)clock_sleep_ms(); }

static void run_tick(void) {
    /* what happened up to here, this tick sees; what happens from here on wakes it again */
    __atomic_store_n(&news, 0, __ATOMIC_SEQ_CST);
    wait_asked = 0;
    floor_input_tick();
    run_entry(cur.m->tick, "tick");
    __atomic_store_n(&waiting, wait_asked ? 1 + wait_frame : 0, __ATOMIC_RELAXED);
}

/* Apply a request between batches, before waiting at the new rate. A
 * manual step can itself be a batch, even inside an indefinite doze. */
static CbPacing pacing;
static double grid, last_pass;

static int update_rate(void) {
    double signal_ms = floor_refresh_ms();
    if (window_rate < 0) { display_ms = signal_ms; return 0; }
    int hz = pace_window(window_rate, run_opts->fps, floor_mode_hz(), &signal_ms);
    int changed = hz != tick_hz || (signal_ms > 0) != (display_ms > 0);
    if (changed) {
        tick_hz = hz;
        frame_ms = 1000.0 / (hz > 0 ? hz : 60);
        floor_tick_rate(hz);
        pacing = (CbPacing){0};
        /* Time at the old rate (including a wait before a monitor
         * change) cannot count as a backlog of ticks at the new one. */
        grid = last_pass = now_ms();
        if (signal_ms > 0 && !display_ms) floor_skip_refreshes();
    }
    display_ms = signal_ms;
    return changed;
}

static void server_poll(void) {
    for (;;) {
#ifdef _WIN32
        char *line;
        int fd = pipe_command(&line);
        if (fd < 0) return;
#else
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) return;
        fcntl(fd, F_SETFD, FD_CLOEXEC);         /* a program started in a pty must not keep a command waiting */
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        struct timeval tv = { 2, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        char line[2048];
        size_t n = 0;
        while (n < sizeof line - 1) {
            ssize_t r = read(fd, line + n, 1);
            if (r <= 0 || line[n] == '\n') break;
            n++;
        }
        line[n] = 0;
#endif
#ifdef CB_NATIVE_GPU
        if (!strncmp(line, "record ", 7)) { movie_start(line + 7, fd, movie_reply); continue; }
        if (!strcmp(line, "record-stop")) { movie_stop(fd, movie_reply); continue; }
#endif
        if (!strcmp(line, "dump") || !strncmp(line, "globals ", 8)) {
            double start = now_ms();
            dump_begin(fd, line[0] == 'g' ? line + 8 : NULL);
            stat_add(&st_command, now_ms() - start, 2.0);
            return;  /* at most one snapshot per frame */
        }
        if (!strncmp(line, "shot ", 5)) {
            double start = now_ms();
            floor_shot(line + 5, fd, shot_reply);
            stat_add(&st_command, now_ms() - start, 2.0);
            continue;  /* shot_reply closes fd, independently of any pending swap */
        }
        Buf reply = { 0 };
        buf_puts(&reply, "");
        int stepping = !strncmp(line, "step ", 5);
        double c0 = now_ms();
        int deferred = 0;
#ifdef _WIN32
        if (!strncmp(line, "upgrade", 7) || !strncmp(line, "take ", 5)) {
            buf_puts(&reply, "failed: upgrade and --spare are not supported on Windows\n");
#else
        if (!strncmp(line, "upgrade", 7) && spare_waits) {
            buf_puts(&reply, "failed: it waits to be used (--spare); `cbang quit` ends it, and the next start makes a new one\n");
        } else if (!strcmp(line, "upgrade-info")) {
            char info[512];
            upgrade_info(info);
            buf_puts(&reply, info);
        } else if (!strncmp(line, "take ", 5)) {
            free(reply.p);
            if (!spare_taken(fd, line)) close(fd);
            return;
        } else if (!strncmp(line, "upgrade ", 8)) {
            offer_upgrade(fd, line + 8, &reply);
            send_reply(fd, &reply);
            return;
#endif
        } else deferred = handle_command(line, &reply);
        if (!stepping) stat_add(&st_command, now_ms() - c0, 2.0);
        if (deferred) {
            pend.fd = fd;
            free(reply.p);
            continue;
        }
        if (stepping && pending_steps > 0) {
            /* run the requested ticks before answering, so the caller sees their effect */
            stepped = 1;
            if (window_rate >= 0) update_rate();
            while (pending_steps > 0 && !quitting()) {
                swap_poll(0);
                if (counted_time()) floor_set_virtual_ms(program_ms());
                floor_ticks_begin(0);       /* each tick stepped by hand has its whole time */
                floor_set_behind(0);
                came_early = 0;
                run_tick();
                floor_after_tick(1);
                tick_no++;
                pending_steps--;
                if (__atomic_load_n(&want_restart, __ATOMIC_RELAXED) && !quitting()) do_restart();
            }
            if (window_rate >= 0) update_rate();
        }
        send_reply(fd, &reply);
    }
}

int cb_client(const char *dir, const char *cmd, int quiet, char **reply) {
    char path[108];
    cb_sock_path(dir, path, sizeof path);
#ifdef _WIN32
    Buf b = { 0 };
    if (pipe_request(path, cmd, &b)) { free(b.p); return -1; }
#else
    int fd = sock_connect(path);
    if (fd < 0) return -1;
    char *msg = xfmt("%s\n", cmd);
    if (write(fd, msg, strlen(msg)) < 0) { close(fd); return -1; }
    Buf b = { 0 };
    buf_puts(&b, "");
    char tmp[4096];
    ssize_t r;
    while ((r = read(fd, tmp, sizeof tmp - 1)) > 0) {
        tmp[r] = 0;
        buf_puts(&b, tmp);
    }
    close(fd);
#endif
    if (!quiet) fputs(b.p, stdout);
    if (reply) *reply = b.p;
    else free(b.p);
    return 0;
}

/* ---------- main loop ---------- */
#ifdef _WIN32
static HANDLE stopped;
static BOOL WINAPI on_console(DWORD what) {
    set_quit();
    /* Windows ends a closing console's processes when their handler
     * returns. Give the last tick and pending writes time to finish. */
    if (what != CTRL_C_EVENT && what != CTRL_BREAK_EVENT && stopped)
        WaitForSingleObject(stopped, 4000);
    return TRUE;
}

/* On the window's thread, which the game's does not need for its last tick.
 * A game that hangs is left for Windows to end, after asking the user. */
static HANDLE game_thread;
void cb_session_end(void) {
    set_quit();
    if (game_thread && floor_win_wait(game_thread, 30000)) later_settle();
}
#else
static void on_signal(int sig) { (void)sig; set_quit(); }
#endif

#ifdef __APPLE__
/* A game's thread does a little work every tick and must not be late with it.
 * macOS takes such a thread for light duty: on an Apple silicon Mac it is run
 * on the efficiency cores at a low clock whenever the machine is otherwise
 * quiet, which for a game being played is most of the time. Neither the
 * highest priority class nor a real-time thread changes that (both were
 * tried). What does is a work interval: the game's threads join one, and each
 * tick is declared as work begun now and due a quarter of a tick from now. The
 * scheduler then gives them the cores and the clock that meet it. With the
 * deadline a whole tick away it slows them down to just meet that instead.
 *
 * A thread working 0.65 ms every 8.33 ms on an M4 Pro, as measured: without,
 * 1 to 17% of its time on performance cores and the work took 1.3 to 1.7 ms;
 * with, 100% and 0.65 ms, every time. AnyCraft being played, before: 3 to 9%
 * on performance cores, a tick 2.5 to 3 ms and two to four a second longer
 * than a frame.
 *
 * Only a game with a window and a tick rate: copies run without one, as tests
 * are, must not take the cores from the game being played. */
static os_workgroup_interval_t game_group;
static uint64_t game_due;               /* how long after a tick begins it is due, in the scheduler's units */

static void game_group_make(double tick_ms) {
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS || !tb.numer) return;
    game_due = (uint64_t)(tick_ms * 0.25 * 1e6 * (double)tb.denom / (double)tb.numer);
    if (__builtin_available(macOS 13.0, *)) game_group = AudioWorkIntervalCreate("cbang game", OS_CLOCK_MACH_ABSOLUTE_TIME, NULL);
}

/* called by each of the game's threads as it starts: the one that runs the ticks, those that share its
 * parallel work, the one that shows the frames */
static _Thread_local os_workgroup_join_token_s game_token;
static _Thread_local int game_joined;

void cb_join_game_group(void) {
    if (game_group && !game_joined && os_workgroup_join(game_group, &game_token) == 0) game_joined = 1;    /* refused: the thread stays as it was */
}

/* a thread must leave before it ends: one that ends while still joined is killed, and the process with it */
void cb_leave_game_group(void) {
    if (game_joined) { os_workgroup_leave(game_group, &game_token); game_joined = 0; }
}

/* Without a display clock, coalesced timers can wake several milliseconds
 * late on macOS. At high refresh rates the following tick then has little
 * time left. Ask for a precise timer on the same grid, without spinning.
 * This queue belongs to the game thread and is opened only on demand. */
enum { TIMER_UNOPENED = -1, TIMER_FALLBACK = -2 };

static int wait_tick(int fd, double deadline) {
    if (fd == TIMER_UNOPENED) {
        fd = kqueue();
        if (fd < 0) return TIMER_FALLBACK;
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) { close(fd); return TIMER_FALLBACK; }
    }
    double ms = deadline - now_ms();
    if (ms <= 0) return fd;
    struct kevent set, event;
    EV_SET(&set, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS | NOTE_CRITICAL,
           (intptr_t)(ms * 1e6) + 1, NULL);
    int ready = kevent(fd, &set, 1, &event, 1, NULL);
    if (ready == 1 && !(event.flags & EV_ERROR)) return fd;
    int interrupted = ready < 0 && errno == EINTR;
    close(fd);
    return interrupted ? TIMER_UNOPENED : TIMER_FALLBACK;
}

static void game_tick_begins(void) {
    if (!game_group) return;
    uint64_t now = mach_absolute_time();
    if (os_workgroup_interval_start(game_group, now, now + game_due, NULL)) { }
}

static void game_tick_ends(void) {
    if (game_group && os_workgroup_interval_finish(game_group, NULL)) { }
}
#else
void cb_join_game_group(void) { }
void cb_leave_game_group(void) { }
#endif

/* Sleeps until something happens that the program should have a tick for, or
 * the time it asked for is over. Commands are answered meanwhile, and a
 * change under way is seen through, without a tick. */
enum { MAX_WAITS = 1100 };

#ifndef _WIN32
/* poll(), but for a time that is not in whole milliseconds. macOS lets a short one run up to half as long again while the
 * program is not in front, to wake for several things at once; not one that must be exact. */
static int poll_ms(struct pollfd *p, int n, double ms, int exact) {
    if (ms > 3600000) ms = 3600000;
    if (ms < 0) ms = 0;
#ifdef __linux__
    (void)exact;
    struct timespec t = { (time_t)(ms / 1000), (long)(fmod(ms, 1000) * 1e6) };
    return ppoll(p, (nfds_t)n, &t, NULL);
#else
    (void)exact;
    int top = 0;
    for (int i = 0; i < n; i++) if (p[i].fd > top) top = p[i].fd;
    if (ms > 100 || top >= FD_SETSIZE) return poll(p, (nfds_t)n, (int)ceil(ms));
    fd_set rd, wr;
    FD_ZERO(&rd);
    FD_ZERO(&wr);
    for (int i = 0; i < n; i++) {
        p[i].revents = 0;
        if (p[i].fd < 0) continue;
        if (p[i].events & POLLIN) FD_SET(p[i].fd, &rd);
        if (p[i].events & POLLOUT) FD_SET(p[i].fd, &wr);
    }
    int most = ms > 0 ? (int)(ms * 1000) : 0;
#ifdef __APPLE__
    static int timer = -1;
    struct kevent at;
    if (exact && timer < 0 && (timer = kqueue()) >= 0) fcntl(timer, F_SETFD, FD_CLOEXEC);
    EV_SET(&at, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_USECONDS | NOTE_CRITICAL, most, NULL);
    int timed = exact && most > 0 && timer >= 0 && timer < FD_SETSIZE && kevent(timer, &at, 1, NULL, 0, NULL) == 0;
    if (timed) {
        FD_SET(timer, &rd);
        if (timer > top) top = timer;
    }
#endif
    struct timeval t = { 0, most };
    int got = select(top + 1, &rd, &wr, NULL, &t);
#ifdef __APPLE__
    if (got > 0 && timed && FD_ISSET(timer, &rd)) {
        got--;
        if (kevent(timer, NULL, 0, &at, 1, &(struct timespec){ 0, 0 }) < 0) { }      /* or it would be there still the next time */
    }
#endif
    for (int i = 0; got > 0 && i < n; i++) {
        if (p[i].fd < 0) continue;
        if (FD_ISSET(p[i].fd, &rd)) p[i].revents |= POLLIN;
        if (FD_ISSET(p[i].fd, &wr)) p[i].revents |= POLLOUT;
    }
    return got;
#endif
}

#endif

/* The display is listened to while the program goes by its refreshes, and a little longer:
 * every refresh heard for nobody is a thread woken for nothing. */
#define LINK_LINGERS 100
static void link_rest(int on) {
    if (link_rests == on) return;
    link_rests = on;
    link_quiet = 1;                     /* the display's own signal takes a moment to come back */
    floor_link_rest(on);
}

/* the program ticks on without sleeping, or sleeps from now on */
static void sleeps_between(int on) {
    if (sleeper == on) return;
    sleeper = on;
    floor_doze(on);
    if (!on) link_rest(0);
}

/* Returns how many of the display's refreshes the next tick is being told of: some, only if it was waiting for one. */
static int doze(void) {
    static struct pollfd p[MAX_WAITS];
    double begun = now_ms(), end = wait_len < 0 ? INFINITY : begun + wait_len, soonest = begun + frame_ms;
    int by_frame = wait_frame, refreshes = 0, copy_ms = 1;
    if (run_opts->headless && !by_frame) sleeping_since = begun;
    if (!sleeper) frame_slept = begun;
    sleeps_between(1);
    if (by_frame) {
        if (link_rests) {
            /* The clock goes on from the display's last refresh, so nothing jumps when it is heard again.
             * Where that is not known, the first word of it is waited for longer: up to a refresh more. */
            double last = floor_refresh_last(), period = refresh_period();
            int known = last > 0 && last <= begun;
            if (known) {
                frame_base = last + floor((begun - last) / period) * period;
                base_by_clock = 1;
            }
            link_rest(0);
            if (!known) { link_quiet = 0; first_word = 1; }
        }
        /* Until the display says so. In case it does not, the clock does: a little later than expected
         * once, and on time from then on until the display is heard again. */
        double period = refresh_period(), grace = floor_refresh_ms() > 0 && !link_quiet ? first_word ? period : period / 2 : 0;
        end = frame_base + period + grace;
        if (end < begun - period || end > begun + 2 * period) {
            /* The last tick at a refresh is long ago: it is counted from now, and from now on. Counted anew each time
             * the program is woken early, the wait would never end where something happens more often than that. */
            if (!floor_refresh_new()) { frame_base = begun; base_by_clock = 0; }
            end = begun + period + grace;
        }
    }
    came_early = 0;
    __atomic_store_n(&frame_dozing, by_frame, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dozing, 1, __ATOMIC_SEQ_CST);
    while (!quitting() && !__atomic_load_n(&want_restart, __ATOMIC_RELAXED)) {
#ifndef _WIN32
        char drain[64];
        while (read(wake_pipe[0], drain, sizeof drain) > 0) { }
#endif
        if (by_frame && floor_refresh_new()) {
            link_quiet = first_word = 0;
            refreshes = floor_wait_vblank(0);
            if (floor_refresh_at() > frame_base + (base_by_clock ? refresh_period() / 2 : 0)) break;
            refreshes = 0;                      /* late word of a refresh from before the last tick, or that the clock has given a tick */
        }
        if (__atomic_load_n(&news, __ATOMIC_SEQ_CST)) {
            swap_poll(0);                       /* the news may be of a change ready to go in */
            came_early = 1;
            stirred = now_ms();
            break;
        }
        int copying = floor_retry_picture();
        double now = now_ms();
        if (now >= end) {
            if (by_frame) {
                double period = refresh_period();
                link_quiet = 1;
                first_word = 0;
                frame_due = frame_base + period;
                if (now - frame_due > period || now < frame_due) frame_due = now;
            }
            break;
        }
        double left = end - now;
        if (!by_frame && !link_rests) {
            if (now - frame_slept >= LINK_LINGERS) link_rest(1);
            else left = fmin(left, frame_slept + LINK_LINGERS - now);
        }
        /* these have no way to say that they are done, or have work between ticks */
        if (copying) {
            left = fmin(left, copy_ms);
            if (copy_ms < 128) copy_ms *= 2;
        }
        if (apply_state == 1) left = fmin(left, 20);
        if (spare_waits) { left = fmin(left, 60000); spare_look(); }
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
        if (movie_recording()) left = fmin(left, 4);
#endif
#ifdef _WIN32
        /* Reset the event before looking: a socket may have been ready
         * already, or become ready between the poll and the wait. */
        HANDLE network = net_event();
        int held = 0, n = net_poll(p, MAX_WAITS, now < soonest ? &held : NULL);
        if (held) left = fmin(left, soonest - now);
        if (control.reading) left = fmin(left, control.deadline - now);
        if (n && WSAPoll(p, (ULONG)n, 0) > 0) {
            net_wakes(p, n);
            came_early = 1;
            stirred = now_ms();
            break;
        }
        HANDLE events[4] = { wake_event, control.io.hEvent, network };
        wait_ms(game_timer, left, events, network ? 3 : 2);
        server_poll();
#else
        p[0] = (struct pollfd){ .fd = srv, .events = POLLIN };
        p[1] = (struct pollfd){ .fd = wake_pipe[0], .events = POLLIN };
        p[2] = (struct pollfd){ .fd = watched, .events = POLLIN };
        /* A socket the program was woken for and has taken nothing from counts again when the next tick would
         * have been: a program that does not take what is there must not be woken for it without end. */
        int held = 0, n = 3 + net_poll(p + 3, MAX_WAITS - 3, now < soonest ? &held : NULL);
        if (held) left = fmin(left, soonest - now);
        /* only where somebody may be watching: the window can be seen, and something happened just now */
        int got = poll_ms(p, n, left, !by_frame && now - stirred < STIRRED && floor_window_seen());
        if (got > 0) {
            int ready = 0;
            if (p[2].revents & POLLNVAL) { watched = -1; p[2].revents = 0; }     /* it was closed */
            for (int i = 2; i < n; i++) ready |= p[i].revents;
            net_wakes(p + 3, n - 3);
            if (p[0].revents) server_poll();
            if (ready) { came_early = 1; stirred = now_ms(); break; }
        }
#endif
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
        movie_poll();
#endif
        if (pend.active) swap_poll(0);
        if (apply_state == 1) { apply_poll(); if (apply_state != 1) { came_early = 1; break; } }
    }
    __atomic_store_n(&dozing, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&frame_dozing, 0, __ATOMIC_SEQ_CST);
    if (by_frame) frame_slept = now_ms();
    /* A refresh that came while it slept is over: the next to wait for is one still to come. */
    if (!by_frame) floor_skip_refreshes();
    double slept = now_ms() - begun;
    asleep_ms += slept;
    sleeps++;
    if (sleeping_since) slept_ms += slept;     /* a frame's time is its tick's own */
    sleeping_since = 0;
    return refreshes;
}

/* The game: ticks, commands and swaps. Game time advances in fixed ticks of T
 * ms. The display paces the loop when there is one, and a timer on an absolute
 * grid does otherwise. Measured time is snapped to whole periods so jitter
 * cannot turn 1,1,1,1 ticks into 0,2,0,2. */
static void *game_main(void *arg) {
    (void)arg;
    RunOpts *o = run_opts;
#ifdef __APPLE__
    int tick_timer = TIMER_UNOPENED;
    if (!counted_time()) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    cb_join_game_group();
#endif
#ifndef _WIN32
    if (report_fd >= 0) {
        if (receive_upgrade()) {
            fprintf(stderr, "cbang: handoff refused or incomplete\n");
            _exit(1);
        }
    } else
#endif
    {
        cfiles_first();
#if defined(CB_NATIVE_GPU) && !defined(__APPLE__)
        /* Collect recipes before init, while this library and snapshot
         * are ours alone. The first actual GPU call starts the workers. */
        const char *jobs = getenv("CBANG_GPU_JOBS");
        if (!jobs || !*jobs || atoi(jobs) > 0) {
            Manifest empty = {0};
            run_warm(cur, prog_dir, &empty, assets);
            gpu_prepare_begin();
        }
#endif
        run_entry(cur.m->init, "init");
        floor_after_tick(0);
        spare_ready();
    }
    floor_publish();

    if (tick_hz > 0) frame_ms = 1000.0 / tick_hz;
    double timer_until = 0;
    grid = last_pass = now_ms();
    int misses = 0, woken = 1, woken_by = 0;            /* the first tick follows at once */
    while (!quitting() && (!o->ticks || tick_no < o->ticks)) {
        /* wait for the display's next refresh, if a display is pacing us */
        int by_display = woken_by;  /* how many refreshes the game is being told of now (one, unless it ran long) */
        woken_by = 0;
        update_rate();
        if (display_ms > 0 && !woken && now_ms() >= timer_until) {
            by_display = floor_wait_vblank(display_ms + 4.0);
            if (by_display) misses = 0;
            else if (++misses >= 3) { timer_until = now_ms() + 2000; misses = 0; }      /* no signal: use the timer for a while */
        }
        double loop0 = now_ms();

        server_poll();
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
        movie_poll();
#endif
        swap_poll(0);                       /* swaps happen here, between ticks, with an empty stack */
        apply_poll();
        if (__atomic_load_n(&want_restart, __ATOMIC_RELAXED) && !quitting()) do_restart();

        if (last_pass > loop0) {             /* a manual batch changed the rate after the wait */
            loop0 = last_pass;
            by_display = 0;
        }
        double T = tick_hz > 0 ? frame_ms : 0;
        double G = T;                       /* the period one pass should take */
        if (by_display && (G <= 0 || display_ms < G)) G = display_ms;
        double elapsed = loop0 - last_pass;
        last_pass = loop0;
        if (!paused && T > 0) {
            if (woken) grid = loop0;
            else stat_add(&st_interval, elapsed, G * 1.5);
        }
        int due = pace_due(&pacing, elapsed, T, loop0 >= timer_until ? display_ms : 0, by_display, paused, woken);
        if (!woken) came_early = 0;
        woken = 0;
        int by_clock = frame_due > 0;       /* where a refresh would have been */
        if (!came_early) {
            frame_base = by_display ? floor_refresh_at() : by_clock ? frame_due : loop0;
            base_by_clock = by_clock;
        }
        if (!paused) ticks_per_frame[due < 3 ? due : 3]++;
        double handover = 0;
        if (by_clock) floor_ticks_at(frame_due);
        else floor_ticks_begin(by_display);
        frame_due = 0;
        for (int i = 0; i < due && !quitting(); i++) {
            floor_set_behind(due - 1 - i);
            if (counted_time()) floor_set_virtual_ms(program_ms());
            double t0 = now_ms();
#ifdef __APPLE__
            game_tick_begins();
#endif
            run_tick();
            double t1 = now_ms();
            stat_add(&st_tick, t1 - t0, frame_ms);
            floor_after_tick(0);
#ifdef __APPLE__
            game_tick_ends();
#endif
            handover += now_ms() - t1;
            tick_no++;
            if (o->ticks && tick_no >= o->ticks) break;
            if (__atomic_load_n(&want_restart, __ATOMIC_RELAXED)) break;      /* the rest of the ticks due belong to the program after it */
            if (cb_waiting() && wake_ready()) break;       /* it wants no more of them */
        }
        if (due > 0 || stepped) {
            stepped = 0;
            double p0 = now_ms();
            floor_publish();
            if (due > 0) stat_add(&st_handover, handover + now_ms() - p0, 2.0);
        } else if (paused) {
            /* A manual step has no next tick or doze to collect a late copy. */
            floor_retry_picture();
        }
        int changed = due > 0 && window_rate >= 0 && update_rate();
        if (due > 0 && !paused && cb_waiting() && wake_ready()) {
            if (o->ticks && tick_no >= o->ticks) break;
            woken_by = doze();
            woken = 1;
            continue;
        }
        if (due > 0) sleeps_between(0);

        double n = now_ms();
        if (changed) {
            if (display_ms > 0 && n >= timer_until) continue;
            G = tick_hz > 0 ? frame_ms : 0;
        } else if (by_display) { grid = n; continue; }
        if (paused) G = 2.0;                /* stay responsive to commands */
        if (G <= 0) continue;
        grid += G;
        if (grid < n - G || grid > n + 2 * G) grid = n + G;     /* lost the grid: restart it from here */
        if (grid > n) {
#ifdef __APPLE__
            if (!paused && G < 1000.0 / 60 && tick_timer != TIMER_FALLBACK) {
                tick_timer = wait_tick(tick_timer, grid);
                n = now_ms();
            }
#endif
            if (grid > n) {
                double want = grid - n;
#ifdef _WIN32
                HANDLE events[1];
                wait_ms(game_timer, want, events, 0);
#else
                struct timespec d = { (time_t)(want / 1000.0), (long)(fmod(want, 1000.0) * 1e6) };
                nanosleep(&d, NULL);
#endif
            }
            stat_add(&st_oversleep, now_ms() - grid, 2.0);
        }
    }
#ifdef __APPLE__
    if (tick_timer >= 0) close(tick_timer);
#endif
    if (asks_closing && quitting() && !quit_itself && !retired) {
        is_closing = 1;
        came_early = 1;
        if (counted_time()) floor_set_virtual_ms(program_ms());
        floor_ticks_begin(0);
        floor_set_behind(0);
        run_tick();
        floor_after_tick(0);
        tick_no++;
    }
    set_quit();
    floor_wake();
    cb_leave_game_group();
    return NULL;
}

/* restart(): the program starts again as on a fresh start, with the code it has
 * now: new memory, and everything it held in the floor let go. Between ticks. */
static void do_restart(void) {
    later_settle();
    __atomic_store_n(&want_restart, 0, __ATOMIC_RELAXED);
    if (cfiles_stay) { fprintf(stderr, "cbang: restart() does nothing in a program with C files: their memory cannot be made new\n"); return; }
    if (fresh_memory()) { fprintf(stderr, "cbang: no memory to restart %s in; it carries on as it was\n", prog_dir); return; }
    release_file(0);
    release_file(1);
    islands_reset(NULL);
    net_restart();
    pty_shutdown();
    decode_restart();
    opus_restart();
    mic_restart();
    floor_restart();
    asks_closing = exit_code = 0;
    fprintf(stderr, "cbang: restarted %s at tick %ld\n", prog_dir, tick_no);
    run_entry(cur.m->init, "init");
    floor_after_tick(0);
    floor_publish();
}

static void fill_host(void) {
    memset(&host, 0, sizeof host);
    host.alloc = h_alloc;
    host.free_ = h_free;
    host.print = h_print;
    host.errname = h_errname;
    floor_fill_host(&host);
    host.file_read = h_file_read;
    host.file_write = h_file_write;
    host.file_write_later = h_file_write_later;
    host.file_save_later = h_file_save_later;
    host.file_writes_left = h_file_writes_left;
    host.file_remove = h_file_remove;
    host.file_space = h_file_space;
    host.file_lock = h_file_lock;
    host.file_unlock = h_file_unlock;
    host.file_lock_at = h_file_lock_at;
    host.file_unlock_at = h_file_unlock_at;
    host.tick_rate = h_tick_rate;
    host.window_tick_rate = h_window_tick_rate;
    host.source_write = h_source_write;
    host.source_read = h_source_read;
    host.source_size = h_source_size;
    host.source_remove = h_source_remove;
    host.source_apply = h_source_apply;
    host.source_state = h_source_state;
    host.source_message = h_source_message;
    net_fill_host(&host);
    pty_fill_host(&host);
    term_fill_host(&host);
    decode_fill_host(&host);
    opus_fill_host(&host);
    mic_fill_host(&host);
    host.tick_wait = h_tick_wait;
    host.tick_wait_us = h_tick_wait_us;
    host.tick_wait_frame = h_tick_wait_frame;
    host.tick_early = h_tick_early;
    host.tick_wait_fd = h_tick_wait_fd;
    host.export_error = h_export_error;
    host.refresh_us = h_refresh_us;
    host.closing = h_closing;
    host.exit_status = h_exit_status;
    host.copy_running = h_copy_running;
    host.spare = h_spare;
    host.process_id = h_process_id;
    host.file_names = h_file_names;
    host.copy_number = h_copy_number;
    host.file_size = h_file_size;
    host.disk_size = h_disk_size;
    host.disk_read = h_disk_read;
    host.asset_read = h_asset_read;
    host.asset_size = h_asset_size;
    host.asset_version = h_asset_version;
    host.assets_version = h_assets_version;
    host.par_run = h_par_run;
    host.quit = h_quit;
    host.restart = h_restart;
    host.island_start = h_island_start;
    host.island_send = h_island_send;
    host.island_recv = h_island_recv;
    host.island_stop = h_island_stop;
    host.phase_error = h_phase_error;

    memset(&ctx, 0, sizeof ctx);
    ctx.host = &host;
}

/* `cbang --main FILE.c DIR`: the program's code with the main() of a file beside it, and that is what runs,
 * on this thread. The program's globals are as before init. No window, no socket, no ticks. */
int cb_run_main(const char *lib, int fd, const char *dir, int argc, char **argv) {
#ifdef _WIN32
    (void)lib; (void)fd; (void)dir; (void)argc; (void)argv;
    fprintf(stderr, "cbang: --main is not supported on Windows\n");
    return 126;
#else
    cb_leaks_wanted = 1;
    Buf why = { 0 };
    buf_puts(&why, "");
    static RunOpts none;
    run_opts = &none;
    prog_dir = dir;
    unsafe_allowed = 1;
    if (fd >= 0 && access(lib, F_OK)) lib = xfmt("/proc/self/fd/%d", fd);       /* a newer one has just taken its place */
    if (lib_open(lib, &cur, &why)) { fprintf(stderr, "cbang: %s\n", why.p); return 126; }
    if (fd >= 0) close(fd);
    /* A call through a three-argument pointer is undefined for main(void)
     * and main(int, char **), even where spare arguments cost nothing. */
    const struct {
        union { int (*none)(void); int (*args)(int, char **); int (*env)(int, char **, char **); } fn;
        uint64_t nargs;
    } *entry = dlsym(cur.dl, "cbang_main");
    if (!entry) { fprintf(stderr, "cbang: %s has no main()\n", lib); return 126; }
    fill_host();
    ctx.budget = tick_budget;
    ctx.depth = calloc((size_t)(cur.m->ndepth ? cur.m->ndepth : 1), sizeof *ctx.depth);
    if (!ctx.depth || fresh_memory()) { fprintf(stderr, "cbang: no memory for %s\n", dir); return 126; }
    cfiles_first();
    free(why.p);
    if (!entry->nargs) return entry->fn.none();
    if (entry->nargs == 2) return entry->fn.args(argc, argv);
    return entry->fn.env(argc, argv, environ);
#endif
}

static int prepare_code(const char *dir, CompileResult *res) {
    int cached = !cb_compile_cached(dir, res);
    if (!cached) {                      /* by a process of its own: what the compiler takes, 60 MB and more, is not given back */
#ifdef _WIN32
        const char *argv[] = { self_path(), "--cbang", "compile", dir, NULL };
        HANDLE job = cb_job();
        HANDLE child = job ? cb_spawn(self_path(), argv, NULL, NULL, NULL, job) : NULL;
        if (child) {
            WaitForSingleObject(child, INFINITE);
            CloseHandle(child);
            cached = !cb_compile_cached(dir, res);
        }
        if (job) CloseHandle(job);
#else
        char *argv[] = { (char *)self_path(), "--cbang", "compile", (char *)dir, NULL };
        pid_t pid;
        if (!posix_spawn(&pid, self_path(), NULL, NULL, argv, environ)) {
            int status = 0;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
            /* It already retried alone and reported the failure. */
            if (WIFEXITED(status) && WEXITSTATUS(status) == CB_CC_KILLED) return 1;
            cached = !cb_compile_cached(dir, res);
        }
#endif
    }
    if (!cached && cb_compile(dir, NULL, NULL, NULL, NULL, 0, res)) {        /* here, where it says what is wrong */
        fputs(cb_diag.p ? cb_diag.p : "", stderr);
        fprintf(stderr, "cbang: %s does not compile\n", dir);
        return 1;
    }
    return 0;
}

/* Before opening a window when headless, otherwise after opening it.
 * A standalone app comes with both the library and its asset snapshot. */
static int prepare(const char *dir) {
    CompileResult res;
    char assets_id[17];
    int failed;
#ifdef _WIN32
    if (cb_bundle()) failed = cb_load_bundle(dir, &res, assets_id);
    else
#endif
    {
        if (prepare_code(dir, &res)) return 1;
        failed = cb_snapshot_assets(dir, assets_id);
    }
    if (failed || !(assets = cb_manifest_load(dir, assets_id))) {
        fputs(cb_diag.p ? cb_diag.p : "", stderr);
#ifdef _WIN32
        if (cb_bundle()) fprintf(stderr, "cbang: cannot load the bundle in %s\n", dir);
        else
#endif
        fprintf(stderr, "cbang: cannot snapshot %s/changeable/assets\n", dir);
        return 1;
    }
    Buf why = { 0 };
    buf_puts(&why, "");
    if (lib_open(res.lib_path, &cur, &why)) { fprintf(stderr, "cbang: %s\n", why.p); return 1; }

    fill_host();
    if (fresh_memory()) { fprintf(stderr, "cbang: out of memory\n"); return 1; }
#ifdef CB_APP
    if (cb_bundle() && !run_opts->headless && cb_bundle_graphics(&host)) return 1;
#endif
    return 0;
}

/* With a window, the game's thread first compiles the program, while the
 * window is already up showing the boot picture and the main thread answers
 * the OS. Until the program starts, closing the window ends the process at
 * once (boot_end): nothing of the program exists yet, and the compiler's
 * files are written whole or not at all. */
static pthread_mutex_t boot_mu = PTHREAD_MUTEX_INITIALIZER;
static int boot_state;          /* 0 compiling, 1 the program is running, 2 it could not be started, 3 closed before it started */

static void *boot_main(void *arg) {
    (void)arg;
#ifndef _WIN32
    cb_cc_group = 1;
#endif
    int failed = report_fd < 0 && prepare(prog_dir);
#ifndef _WIN32
    cb_cc_group = 0;
#endif
    pthread_mutex_lock(&boot_mu);
    int go = !failed && !quitting();
    boot_state = failed ? 2 : go ? 1 : 3;
    pthread_mutex_unlock(&boot_mu);
    if (!go) {
        set_quit();
        floor_wake();
        return NULL;
    }
    if (!run_opts->quiet) fprintf(stderr, "cbang: running %s (code %s)%s\n", prog_dir, cur.m->code_hash, paused ? ", paused: advance with `cbang step`" : "");
    return game_main(NULL);
}

/* the window closed: if the program never started, there is nothing to keep and nothing to wait for */
static void boot_end(void) {
    pthread_mutex_lock(&boot_mu);
    if (boot_state != 0) { pthread_mutex_unlock(&boot_mu); return; }
#ifndef _WIN32
    pid_t cc = __atomic_load_n(&cb_cc_pid, __ATOMIC_RELAXED);
    if (cc > 0) kill(-cc, SIGTERM);       /* its process group: the shell and the compiler under it */
    if (report_fd < 0 && !retired) unlink(sock_path);
#endif
    fprintf(stderr, "cbang: closed before %s had started\n", prog_dir);
    _exit(0);
}

/* Headless and windowed programs must have the same checked capacity.
 * Reserve address space once so even a much larger swap needs no restart. */
static int start_game_thread(pthread_t *game, void *(*entry)(void *), void *arg) {
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) return -1;
    int rc = game_stack(&attr);
    if (!rc) rc = pthread_create(game, &attr, entry, arg);
    pthread_attr_destroy(&attr);
    return rc;
}

static void server_unlink(void) {
#ifndef _WIN32
    if (report_fd < 0 && !retired) unlink(sock_path);
#endif
}

int cb_run(const char *dir, RunOpts *o) {
    wake_open();
    pty_allow(o->allow & CB_ALLOW_PTY);
    files_allowed = o->allow & CB_ALLOW_FILES;
    unsafe_allowed = o->allow & CB_ALLOW_UNSAFE;
    desk_allow((o->allow & CB_ALLOW_CLIPBOARD) != 0);
    mic_allow((o->allow & CB_ALLOW_MICROPHONE) != 0);
    desk_args(o->argc, o->argv);
    prog_dir = dir;
    run_opts = o;
#ifdef _WIN32
    if (o->spare) { fprintf(stderr, "cbang: --spare is not supported on Windows\n"); return 1; }
#else
    int n;
    if (report_fd < 0 && unsafe_allowed && cfb_any(xfmt("%s/changeable", dir))) cfiles_begin(dir);
    if (o->spare == 1 && !spare_shared()) o->spare = 0;
    if (report_fd < 0 && o->spare) {
        char *whole = realpath(dir, NULL);
        if (whole) dir = prog_dir = whole;
        own_options = o->own;
        for (n = 0; own_options[n]; n++) { }
        spare_know(own_options, n);
        int copy, pid, status = o->spare == 1 ? spare_use(o) : -1;
        if (status >= 0) return status;
        char slot[108];
        spare_slot(slot, sizeof slot);
        if (o->spare == 2 && slot_read(slot, &copy, &pid) && !kill(pid, 0)) return 0;       /* one waits already */
        if (o->spare == 2) { spare_waits = 1; if (getenv("HOME") && chdir(getenv("HOME"))) { } }
    }
#endif
    if (report_fd < 0 && gpu_configure()) return 1;
    const char *env;
    if (report_fd < 0 && (env = getenv("CBANG_BUDGET")) && atoll(env) > 0) tick_budget = atoll(env);
    if (report_fd < 0 && (env = getenv("CBANG_MEM_MB")) && atoll(env) > 0) mem_limit = (size_t)atoll(env) << 20;
    paused = o->paused;
    tick_hz = o->fps > 0 ? o->fps : 0;
    if (report_fd < 0 && o->headless && prepare(dir)) return 1;

#ifdef _WIN32
    stopped = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(on_console, TRUE);
#else
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#endif
    if (report_fd < 0) {
        int rc = server_start();
        if (rc) return rc < 0;     /* positive: another launch showed its window */
    }
    if (floor_init(o, dir) || (o->terminal && term_open(prog_dir))) { server_unlink(); return 1; }
#ifndef _WIN32
    if (o->terminal) signal(SIGHUP, on_signal);
#endif
    if (o->headless) {
        if (counted_time()) floor_set_virtual_ms(0);
        if (!run_opts->quiet) fprintf(stderr, "cbang: running %s (code %s)%s\n", dir, cur.m->code_hash, paused ? ", paused: advance with `cbang step`" : "");
        pthread_t game;
        if (start_game_thread(&game, game_main, NULL)) {
            fprintf(stderr, "cbang: cannot start the game thread\n");
            server_close();
            server_unlink();
            floor_shutdown(0);
            return 1;
        }
        pthread_join(game, NULL);
    } else {
        /* the game gets its own thread; this one stays with the window system */
        pthread_t game;
#ifdef __APPLE__
        if (o->fps > 0) game_group_make(1000.0 / o->fps);      /* before any of the threads that join it */
#endif
        if (start_game_thread(&game, boot_main, NULL)) { fprintf(stderr, "cbang: cannot start the game thread\n"); server_unlink(); return 1; }
#ifdef _WIN32
        game_thread = pthread_gethandle(game);
#endif
        floor_window_loop(&want_quit);
        set_quit();
        boot_end();
        pthread_join(game, NULL);
#ifdef _WIN32
        game_thread = NULL;
#endif
        if (boot_state != 1) {
            server_close();
            server_unlink();
            floor_shutdown(0);
            return boot_state == 2;
        }
    }
    swap_poll(1);
    server_close();
    later_settle();
    release_file(0);
    release_file(1);
    server_unlink();
    net_shutdown();
    pty_shutdown();
    term_shutdown();
    decode_shutdown();
    floor_shutdown(!retired && report_fd < 0);
    if (!run_opts->quiet) fprintf(stderr, "cbang: stopped at tick %ld\n", tick_no);
#ifdef _WIN32
    if (stopped) SetEvent(stopped);
#endif
    spare_ended(exit_code);
    return exit_code;
}
