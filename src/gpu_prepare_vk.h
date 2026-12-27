/* Included by gpu_vulkan.c. One bounded list per device. The game thread
 * records it before init. Workers get owned source bytes and plain options,
 * never a program, asset snapshot, game handle, error buffer or command pool.
 * A swap or restart can still take an exact match from this list. */
#ifdef __GLIBC__
#include <malloc.h>
#endif

typedef struct {
    char *source;
    PipeDesc desc;
    Pipeline pipe;
    int started, done, ok;
} Prepared;

static Prepared prepared[MAX_RECIPES];
static int nprepared, reused;
static size_t source_bytes;
static pthread_mutex_t prepare_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t prepare_ready = PTHREAD_COND_INITIALIZER;
enum { MAX_BUILDERS = 16 };
static pthread_t builders[MAX_BUILDERS];
static int nbuilders, stopping, remaining;
static Prepared *requested;

int gpu_prepare_pipeline(const char *text, size_t len, const CbSlice *options) {
    PipeDesc desc = { .ntargets = -1 };
    if (options && (read_options(*options, &desc) || desc_problem(&desc))) return CB_E_BOUNDS;
    if (!len || len > 1024 * 1024) return CB_E_BOUNDS;
    /* Equal recipes are distinct requests (for example, menu and HUD). */
    if (nprepared == MAX_RECIPES || source_bytes + len > 32 * 1024 * 1024) return CB_E_TOOMANY;
    char *copy = strdup(text);
    if (!copy) return CB_E_NOMEM;
    source_bytes += len;
    prepared[nprepared++] = (Prepared){ .source = copy, .desc = desc };
    return 0;
}

static void *prepare_worker(void *unused) {
    (void)unused;
#ifdef __linux__
    /* nice applies to this thread on Linux. Leave the game responsive. */
    int priority = nice(5);
    (void)priority;
#elif defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    pthread_mutex_lock(&prepare_mu);
    int i = 0;
    while (!stopping && !lost) {
        Prepared *job = requested;
        requested = NULL;
        if (!job) {
            /* The holder can still be draining files, sound and a last
             * closing tick before gpu_shutdown. Stop issuing work now. */
            if (cb_quitting()) break;
            while (i < nprepared && prepared[i].started) i++;
            if (i == nprepared) break;
            job = &prepared[i++];
        }
        job->started = 1;
        pthread_mutex_unlock(&prepare_mu);

        char err[1024];
        size_t len = strlen(job->source);
        job->pipe.desc = job->desc;
        int ok = cb_stage_validate(job->source, len, err, sizeof err) &&
                 compile_pipeline(&job->pipe, job->source, len, job->desc.ntargets < 0, 0, err);
        if (!ok) free_pipeline(&job->pipe);

        pthread_mutex_lock(&prepare_mu);
        job->done = 1;
        job->ok = ok;
        remaining--;
        pthread_cond_broadcast(&prepare_ready);
        if (!remaining && !stopping && !cb_quitting()) {
            pthread_mutex_unlock(&prepare_mu);
            save_pipeline_cache();
#ifdef __GLIBC__
            /* A cold shader build can leave hundreds of MiB free in the
             * driver's malloc arenas. Return idle pages once, off the tick. */
            malloc_trim(0);
#endif
            return NULL;
        }
    }
    pthread_mutex_unlock(&prepare_mu);
    return NULL;
}

/* The window may already have opened the device. In headless mode
 * gpu_start calls us when the program first asks for one. */
void gpu_prepare_begin(void) {
    if (!nprepared || state != 1 || lost || nbuilders) return;
#ifdef _WIN32
    int cores = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    int cores = (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
#ifdef __linux__
    cpu_set_t set;
    if (!sched_getaffinity(0, sizeof set, &set)) cores = CPU_COUNT(&set);
#endif
    const char *limit = getenv("CBANG_THREADS");
    if (limit && atoi(limit) > 0 && atoi(limit) < cores) cores = atoi(limit);
    /* Reserve a CPU for the game and presenter. A software Vulkan
     * device also needs room for rasterization on a small machine. */
    int n = cores < 2 ? 1 : cores - 1;
    if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && cores <= 4) n = 1;
    const char *jobs = getenv("CBANG_GPU_JOBS");
    if (jobs && *jobs) n = atoi(jobs);
    remaining = nprepared;
    while (nbuilders < n && nbuilders < nprepared && nbuilders < MAX_BUILDERS) {
        if (pthread_create(&builders[nbuilders], NULL, prepare_worker, NULL)) break;
        nbuilders++;
    }
    if (!nbuilders) remaining = 0;
}

/* Polls never open a device or wait for a driver or a cache write. */
static int32_t g_preparing(CbCtx *c) {
    (void)c;
    if (!nbuilders || lost) return 0;
    pthread_mutex_lock(&prepare_mu);
    int busy = remaining;
    pthread_mutex_unlock(&prepare_mu);
    return busy;
}

/* The game thread requests one at a time. A queued match goes to the
 * next available worker. An in-flight match waits for just that build.
 * Speculative failure still gets the ordinary retry and diagnostics. */
static int take_prepared(Pipeline *out, const char *source) {
    if (!nbuilders) return 0;
    pthread_mutex_lock(&prepare_mu);
    int got = 0;
    for (int i = 0; i < nprepared; i++) {
        Prepared *job = &prepared[i];
        if (!job->source || memcmp(&job->desc, &out->desc, sizeof job->desc) || strcmp(job->source, source)) continue;
        if (!job->started) {
            if (cb_quitting()) break;
            requested = job;
        }
        while (!job->done && !lost) pthread_cond_wait(&prepare_ready, &prepare_mu);
        if (!job->done) break;
        if (job->ok) {
            *out = job->pipe;
            job->ok = 0;
            reused++;
            got = 1;
        }
        free(job->source);
        job->source = NULL;
        break;
    }
    pthread_mutex_unlock(&prepare_mu);
    return got;
}

/* Stop handing out work. Only calls already inside the driver must finish
 * before the cache and device can close. */
static void stop_preparing(void) {
    pthread_mutex_lock(&prepare_mu);
    stopping = 1;
    pthread_mutex_unlock(&prepare_mu);
    for (int i = 0; i < nbuilders; i++) pthread_join(builders[i], NULL);
    for (int i = 0; i < nprepared; i++) {
        if (prepared[i].ok) free_pipeline(&prepared[i].pipe);
        free(prepared[i].source);
    }
}
