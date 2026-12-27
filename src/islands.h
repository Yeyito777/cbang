/* Included by holder.c. An island runs the same checked module on a private
 * stack, context, pools and globals. Only the immutable module and two
 * single-producer/single-consumer queues cross the thread boundary. */
#define ISLANDS 4
#define PACKETS 8
#define WORDS 32768

typedef struct {
    uint32_t read, write;
    struct { uint32_t n; int32_t data[WORDS]; } slot[PACKETS];
} Mailbox;

/* Game thread only. Every pinned library has at least one unreaped slot. */
typedef struct { void *dl; int refs; } Pin;

typedef struct {
    CbCtx c;                          /* first: worker floor calls receive &c */
    const CbModule *module;
    int (*tick)(CbCtx *);
    int hz;
    size_t used;
    double start, due;
    Mailbox in, out;
    int stop, done;                   /* release/acquire */
    int error;                        /* published with done */
    Pin *pin;                         /* game thread only */
} Island;
static Island islands[ISLANDS];
static const CbHost worker_host;

static Island *endpoint(CbCtx *c, int32_t id) {
    if (c->host == &worker_host) return id == 0 ? (Island *)c : NULL;
    if (c != &ctx || id < 1 || id > ISLANDS) return NULL;
    Island *w = &islands[id - 1];
    if (!w->tick || __atomic_load_n(&w->stop, __ATOMIC_RELAXED)) return NULL;
    return w;
}

static int h_island_send(CbCtx *c, int32_t id, CbSlice src) {
    Island *w = endpoint(c, id);
    if (!w) return CB_E_BADHANDLE;
    if (src.n > WORDS) return CB_E_TOOBIG;
    Mailbox *q = id ? &w->in : &w->out;
    uint32_t i = __atomic_load_n(&q->write, __ATOMIC_RELAXED);
    if (i - __atomic_load_n(&q->read, __ATOMIC_ACQUIRE) == PACKETS) return CB_E_BUSY;
    c->budget -= 1 + src.n / 16;
    q->slot[i % PACKETS].n = src.n;
    memcpy(q->slot[i % PACKETS].data, src.p, sizeof(int32_t) * src.n);
    __atomic_store_n(&q->write, i + 1, __ATOMIC_RELEASE);
    if (!id) cb_notify();
    return 0;
}

static int h_island_recv(CbCtx *c, int32_t id, CbSlice dst, int32_t *out) {
    Island *w = endpoint(c, id);
    if (!w) return CB_E_BADHANDLE;
    Mailbox *q = id ? &w->out : &w->in;
    uint32_t i = __atomic_load_n(&q->read, __ATOMIC_RELAXED);
    if (i == __atomic_load_n(&q->write, __ATOMIC_ACQUIRE)) return CB_E_BUSY;
    uint32_t n = q->slot[i % PACKETS].n;
    if (dst.n < n) return CB_E_TOOBIG;
    c->budget -= 1 + n / 16;
    memcpy(dst.p, q->slot[i % PACKETS].data, sizeof(int32_t) * n);
    *out = (int32_t)n;
    __atomic_store_n(&q->read, i + 1, __ATOMIC_RELEASE);
    return 0;
}

static int32_t worker_rate(CbCtx *c) { return ((Island *)c)->hz; }
static int32_t worker_time(CbCtx *c) { return (int32_t)(uint64_t)(now_ms() - ((Island *)c)->start); }
static int32_t worker_elapsed(CbCtx *c) { return (int32_t)fmin(INT32_MAX, (now_ms() - ((Island *)c)->due) * 1000); }
static int worker_alloc(CbCtx *c, int pool, CbHandle *out) {
    Island *w = (Island *)c;
    return alloc_in(w->module, c, pool, out, &w->used);
}

static const CbHost worker_host = {
    .alloc = worker_alloc, .free_ = h_free, .tick_rate = worker_rate,
    .time_ms = worker_time, .tick_us = worker_elapsed,
    .island_send = h_island_send, .island_recv = h_island_recv
};

static void *island_main(void *arg) {
    Island *w = arg;
    const CbModule *m = w->module;
    CbCtx *c = &w->c;
    w->used = 0;
    if (reset_memory(m, c, &w->used)) w->error = CB_E_NOMEM;
#ifdef _WIN32
    HANDLE timer = tick_timer_new();
#endif
    w->due = w->start = now_ms();
    while (!w->error && !__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) {
        double now = now_ms();
        if (now < w->due) {
            /* Sleep only here, never on the game thread. Check cancellation
             * even at 1 Hz. Drop missed periods instead of building debt. */
#ifdef _WIN32
            HANDLE events[1];
            wait_ms(timer, fmin(5, w->due - now), events, 0);
#else
            struct timespec ts = { 0, (long)(fmin(5, w->due - now) * 1e6) };
            nanosleep(&ts, NULL);
#endif
            continue;
        }
        w->due = now;
        c->err_code = 0;
        c->err_fn = NULL;
        c->budget = tick_budget;
        memset(c->depth, 0, sizeof(uint32_t) * (size_t)m->ndepth);
        w->error = w->tick(c);
        w->due += 1000.0 / w->hz;
    }
#ifdef _WIN32
    if (timer) CloseHandle(timer);
#endif
    release_memory(m, c, &w->used);
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);  /* last access, even to the library */
    cb_notify();
    return NULL;
}

static void islands_poll(void) {
    for (int i = 0; i < ISLANDS; i++) {
        Island *w = &islands[i];
        if (!w->tick || !__atomic_load_n(&w->done, __ATOMIC_ACQUIRE)) continue;
        if (!__atomic_load_n(&w->stop, __ATOMIC_RELAXED) && w->error)
            log_entry_error(&w->c, w->error, "island");
        if (w->pin && !--w->pin->refs) dlclose(w->pin->dl);
        w->pin = NULL;
        w->tick = NULL;
    }
}

/* A successful swap retires the workers without ever waiting for a tick.
 * Transfer the old dlopen reference to their slots until the final return.
 * A restart keeps the current library but retires the same queues. */
static void islands_reset(Pin *pin) {
    for (int i = 0; i < ISLANDS; i++) {
        Island *w = &islands[i];
        if (!w->tick || w->pin) continue;
        __atomic_store_n(&w->stop, 1, __ATOMIC_RELEASE);
        if (!pin) continue;
        w->pin = pin;
        pin->refs++;
    }
}

static int h_island_start(CbCtx *c, int32_t id, int (*tick)(CbCtx *), int32_t hz, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (c != &ctx || id < 1 || id > ISLANDS || hz < 1 || hz > 1000) return CB_E_BOUNDS;
    Island *w = &islands[id - 1];
    if (w->tick) {
        if (__atomic_load_n(&w->stop, __ATOMIC_RELAXED)) return CB_E_BUSY;
        if (w->tick != tick || w->hz != hz) return CB_E_BADHANDLE;
        *out = 0;
        return 0;
    }
    /* Only the producer's published lengths and bytes are ever read. */
    w->in.read = w->in.write = w->out.read = w->out.write = 0;
    w->c = (CbCtx){ .host = &worker_host };
    w->module = cur.m;
    w->hz = hz;
    w->stop = w->done = w->error = 0;
    pthread_t thread;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) return CB_E_NOMEM;
    w->tick = tick;
    int failed = game_stack(&attr)
              || pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)
              || pthread_create(&thread, &attr, island_main, w);
    pthread_attr_destroy(&attr);
    if (failed) { w->tick = NULL; return CB_E_NOMEM; }
    *out = 1;
    return 0;
}

static int h_island_stop(CbCtx *c, int32_t id) {
    Island *w = endpoint(c, id);
    if (!w || !id) return CB_E_BADHANDLE;
    __atomic_store_n(&w->stop, 1, __ATOMIC_RELEASE);
    return 0;
}
