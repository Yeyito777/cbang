/* Included by gpu_vulkan.c. One bounded list per device. The game thread
 * records it before init. Workers get owned source bytes and plain options,
 * never a program, asset snapshot, game handle, error buffer or command pool.
 * A swap or restart can still take an exact match from this list. */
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
static pthread_t builders[4];
static int nbuilders, stopping, remaining;

int gpu_prepare_pipeline(const char *text, size_t len, const CbSlice *options) {
    PipeDesc desc = { .ntargets = -1 };
    if (options && (read_options(*options, &desc) || desc_problem(&desc))) return CB_E_BOUNDS;
    if (!len || len > 1024 * 1024) return CB_E_BOUNDS;
    for (int i = 0; i < nprepared; i++)
        if (!memcmp(&prepared[i].desc, &desc, sizeof desc) && !strcmp(prepared[i].source, text)) return 0;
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
    (void)nice(5);
#endif
    pthread_mutex_lock(&prepare_mu);
    for (int i = 0; !stopping && !lost && i < nprepared; i++) {
        Prepared *job = &prepared[i];
        if (job->started) continue;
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
        if (!remaining && !stopping) {
            pthread_mutex_unlock(&prepare_mu);
            save_pipeline_cache();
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
    int cores = (int)sysconf(_SC_NPROCESSORS_ONLN);
#ifdef __linux__
    cpu_set_t set;
    if (!sched_getaffinity(0, sizeof set, &set)) cores = CPU_COUNT(&set);
#endif
    const char *limit = getenv("CBANG_THREADS");
    if (limit && atoi(limit) > 0 && atoi(limit) < cores) cores = atoi(limit);
    int n = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || cores < 2 ? 1 : cores - 1;
    const char *jobs = getenv("CBANG_GPU_JOBS");
    if (jobs && *jobs) n = atoi(jobs);
    remaining = nprepared;
    while (nbuilders < n && nbuilders < nprepared && nbuilders < 4) {
        if (pthread_create(&builders[nbuilders], NULL, prepare_worker, NULL)) break;
        nbuilders++;
    }
    if (!nbuilders) remaining = 0;
}

/* A requested recipe takes priority. If nobody has started it yet, claim
 * it here and build normally. Wait only for an exact in-flight match. A
 * failed speculative build gets the same retry and errors as a cache miss. */
static int take_prepared(Pipeline *out, const char *source) {
    if (!nbuilders) return 0;
    pthread_mutex_lock(&prepare_mu);
    int got = 0;
    for (int i = 0; i < nprepared; i++) {
        Prepared *job = &prepared[i];
        if (!job->source || memcmp(&job->desc, &out->desc, sizeof job->desc) || strcmp(job->source, source)) continue;
        if (!job->started) {
            job->started = 1;
            remaining--;
        } else {
            while (!job->done) pthread_cond_wait(&prepare_ready, &prepare_mu);
            if (job->ok) {
                *out = job->pipe;
                job->ok = 0;
                reused++;
                got = 1;
            }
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
