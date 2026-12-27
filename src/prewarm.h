/* Included by holder.c with native graphics. Run a program's optional shader recipes
 * with private, default-initialized memory and the incoming asset snapshot.
 * The checker admits only these host calls in the entry and its callees. */

typedef struct {
    CbCtx c;                  /* first: callbacks receive this address */
    const CbModule *m;
    const Manifest *before, *after;
    const char *dir;
    size_t used;
    char *sources[256];
    int shaders, pipes;
} Warm;

static int warm_alloc(CbCtx *c, int pool, CbHandle *out) {
    Warm *w = (Warm *)c;
    return alloc_in(w->m, c, pool, out, &w->used);
}

static const char *warm_errname(CbCtx *c, int32_t code) {
    return code ? err_name(((Warm *)c)->m, code) : "none";
}

static int warm_read(CbCtx *c, CbSlice name, CbSlice dst, int32_t *out) {
    Warm *w = (Warm *)c;
    char rel[256], path[2400];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    const Asset *a = cb_manifest_find(w->after, rel);
    if (!a) return CB_E_NOTFOUND;
#ifdef _WIN32
    snprintf(path, sizeof path, "binary/assets/%s", a->hash);
#else
    snprintf(path, sizeof path, "%s/binary/assets/%s", w->dir, a->hash);
#endif
    return read_into(c, path, dst, out);
}

static int warm_size(CbCtx *c, CbSlice name, int32_t *out) {
    char rel[256];
    if (!take_name(name, rel)) return CB_E_BADNAME;
    const Asset *a = cb_manifest_find(((Warm *)c)->after, rel);
    if (!a) return CB_E_NOTFOUND;
    *out = (int32_t)a->size;
    return 0;
}

static int32_t warm_version(CbCtx *c, CbSlice name) {
    Warm *w = (Warm *)c;
    char rel[256];
    if (!take_name(name, rel)) return 0;
    const Asset *a = cb_manifest_find(w->after, rel), *b = cb_manifest_find(w->before, rel);
    return a && (!b || strcmp(a->hash, b->hash)) ? a->version : 0;
}

static int warm_shader(CbCtx *c, CbSlice src, int32_t *out) {
    Warm *w = (Warm *)c;
    if (!src.n || src.n > 1024 * 1024) return CB_E_BOUNDS;
    if (w->shaders == 256) return CB_E_TOOMANY;
    c->budget -= src.n / 4 + 1000;
#ifdef _WIN32
    char *s = malloc((size_t)src.n + 1);
    if (s) { memcpy(s, src.p, src.n); s[src.n] = 0; }
#else
    char *s = strndup(src.p, src.n);
#endif
    if (!s) return CB_E_NOMEM;
    w->sources[w->shaders++] = s;
    *out = w->shaders;
    return 0;
}

static int warm_free(CbCtx *c, int32_t h) {
    Warm *w = (Warm *)c;
    if (h > 256 && h <= 256 + w->pipes) return 0;
    if (h < 1 || h > w->shaders || !w->sources[h-1]) return CB_E_BADHANDLE;
    free(w->sources[h-1]);
    w->sources[h-1] = NULL;
    return 0;
}

/* An old holder knows how to prebuild a changed WGSL asset from its
 * predecessor's exact source hash. Give each generated source a stable
 * place in the snapshot so the loader can recover its live layout.
 * The client visits every recipe (before == NULL), including on the
 * first code-only apply, to seed those hashes for subsequent edits. */
static int warm_pipe(CbCtx *c, int32_t shader, const CbSlice *opt, int32_t *out) {
    Warm *w = (Warm *)c;
    if (shader < 1 || shader > w->shaders || !w->sources[shader-1]) return CB_E_BADHANDLE;
    if (w->pipes == 256) return CB_E_TOOMANY;
    c->budget -= 20000;
    const char *s = w->sources[shader-1];
    int i = ++w->pipes;
    *out = 256 + i;
    if (w->before) return gpu_prepare_pipeline(s, strlen(s), opt);
    return cb_add_warm_asset(w->dir, i, s) ? CB_E_IO : 0;
}

static int warm_draw(CbCtx *c, int32_t shader, CbSlice opt, int32_t *out) {
    return warm_pipe(c, shader, &opt, out);
}

static int warm_compute(CbCtx *c, int32_t shader, int32_t *out) {
    return warm_pipe(c, shader, NULL, out);
}

static int32_t warm_message(CbCtx *c, CbSlice dst) {
    (void)c;
    memset(dst.p, 0, dst.n);
    return 0;
}

#ifdef __APPLE__
#define warm_print h_print
#else
/* A diagnostic printed by a shared builder belongs to its live call. */
static void warm_print(CbCtx *c, const char *fmt, ...) {
    (void)fmt;
    c->budget -= 64;
}
#endif

static int run_warm(Lib lib, const char *dir, const Manifest *before, const Manifest *after) {
    int (*entry)(CbCtx *) = (int (*)(CbCtx *))dlsym(lib.dl, "cbang_prewarm_v1");
    if (!entry) return 0;
    CbHost h = { .alloc = warm_alloc, .free_ = h_free, .errname = warm_errname, .print = warm_print,
                 .asset_read = warm_read, .asset_size = warm_size, .asset_version = warm_version,
                 .gpu_backend = gpu_backend_code,
                 .gpu_shader = warm_shader, .gpu_pipeline_with = warm_draw, .gpu_compute = warm_compute,
                 .gpu_free = warm_free, .gpu_message = warm_message };
    Warm w = { .c = { .host = &h, .budget = 20000000 }, .m = lib.m, .dir = dir,
               .before = before, .after = after };
    if (reset_memory(w.m, &w.c, &w.used)) return 0;
#ifdef __APPLE__
    if (before) gpu_prepare_begin();
#endif
    int e = entry(&w.c);
    if (e) fprintf(stderr, "cbang: shader prewarm incomplete: %s in %s line %d\n",
                   err_name(w.m, e), w.c.err_fn ?: "cbang_prewarm", w.c.err_line);
    release_memory(w.m, &w.c, &w.used);
    for (int i = 0; i < w.shaders; i++) free(w.sources[i]);
    return w.pipes;
}

#ifdef __APPLE__
static void *legacy_warm(void *arg) {
    Warm *w = arg;
    w->pipes = run_warm(cur, w->dir, NULL, w->after);
    return NULL;
}

void cb_prewarm_legacy(const char *dir, const char *path, char id[17]) {
    Buf why = {0};
    unsafe_allowed = 1;     /* the entry itself never reaches unsafe code */
    if (lib_open(path, &cur, &why)) { free(why.p); return; }
    if (dlsym(cur.dl, "cbang_prewarm_v1")) {
        Manifest *now = cb_manifest_load(dir, id);
        Warm w = { .dir = dir, .after = now };
        pthread_t thread;
        if (now && !start_game_thread(&thread, legacy_warm, &w)) {
            pthread_join(thread, NULL);
            char enriched[17];
            if (w.pipes && !cb_finish_snapshot(dir, enriched)) memcpy(id, enriched, 17);
        }
        cb_manifest_free(now);
    }
    dlclose(cur.dl);
    cur = (Lib){0};
}
#endif
