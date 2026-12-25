/* Included by holder.c. A dump is one instant between ticks. Pack only
 * what will be printed, in schema order. Never copy an entire pool or a
 * large array just to show its first few entries. The worker gets this
 * private stream and the immutable schema, never a pointer into the game. */
enum { DUMP_SLOTS = 4, DUMP_ARRAY = 16, DUMP_OBJECTS = 100 };

typedef struct {
    const CbModule *module;
    Pin *pin;                       /* game thread only, set at a swap */
    int done, fd, selected;
    Buf data;
    size_t pos;
    long tick;
    size_t kb;
} Dump;
static Dump dumps[DUMP_SLOTS];

static void dump_poll(void) {
    for (int i = 0; i < DUMP_SLOTS; i++) {
        Dump *d = &dumps[i];
        if (!d->module || !__atomic_load_n(&d->done, __ATOMIC_ACQUIRE)) continue;
        if (d->pin && !--d->pin->refs) dlclose(d->pin->dl);
        d->pin = NULL;
        d->module = NULL;
    }
}

/* A large world can have hundreds of thousands of short fields. Keep
 * their appends inline, with no string terminator between binary values. */
static inline void pack_bytes(Dump *d, const void *p, size_t n) {
    Buf *b = &d->data;
    if (n >= b->cap - b->n) { buf_putn(b, p, n); return; }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

static void pack_count(Dump *d, uint32_t n) {
    pack_bytes(d, &n, sizeof n);
}

/* A printable byte array with a zero tail is shown in full. */
static uint32_t text_length(const uint8_t *q, uint32_t count) {
    uint32_t n = 0;
    while (n < count && q[n]) {
        if (q[n] < 32 || q[n] > 126 || q[n] == '"') return 0;
        n++;
    }
    if (!n) return 0;
    for (uint32_t k = n; k < count; k++) if (q[k]) return 0;
    return n;
}

static void pack_field(Dump *d, const CbField *f, const uint8_t *q) {
    if (!f->count && f->kind != CB_K_STRUCT && f->kind != CB_K_HANDLE) {
        if (f->elem_size == 4) pack_bytes(d, q, 4);
        else if (f->elem_size == 1) pack_bytes(d, q, 1);
        else pack_bytes(d, q, f->elem_size);
        return;
    }
    if (f->count && f->kind == CB_K_BYTE) {
        uint32_t n = text_length(q, f->count);
        pack_count(d, n);
        if (n) { pack_bytes(d, q, n); return; }
    }
    uint32_t n = !f->count ? 1 : f->count < DUMP_ARRAY ? f->count : DUMP_ARRAY;
    if (f->kind != CB_K_STRUCT && f->kind != CB_K_HANDLE) {
        pack_bytes(d, q, n * (size_t)f->elem_size);
        return;
    }
    for (uint32_t i = 0; i < n; i++, q += f->elem_size) {
        if (f->kind == CB_K_HANDLE) {
            CbHandle h;
            memcpy(&h, q, sizeof h);
            /* Resolve now, before a free, reuse or swap can change the answer. */
            if (h.gen || h.idx) h.gen = cb_alive(&ctx, f->ref, h) ? 1 : 2;
            pack_bytes(d, &h, sizeof h);
        } else {
            const CbType *t = &d->module->types[f->ref];
            for (int j = 0; j < t->nfields; j++)
                pack_field(d, &t->fields[j], q + t->fields[j].offset);
        }
    }
}

static void pack_global(Dump *d, int i) {
    const CbModule *m = d->module;
    const CbField *f = &m->types[m->state_type].fields[i];
    pack_count(d, i);
    for (int j = m->state_type + 1; j < m->ntypes; j++) {
        const CbType *t = &m->types[j];
        if (strncmp(t->name, "!vec_", 5) || strcmp(t->name + 5, f->name)) continue;
        CbPool *p = &ctx.pools[j];
        pack_count(d, j);
        pack_count(d, p->hi);
        for (uint32_t k = 0; k < p->hi && k < DUMP_ARRAY; k++)
            pack_field(d, t->fields, pool_slot(p, k));
        return;
    }
    pack_count(d, 0);
    pack_field(d, f, (const uint8_t *)ctx.state + f->offset);
}

static void pack_pools(Dump *d) {
    const CbModule *m = d->module;
    for (int i = 0; i < m->ntypes; i++) {
        const CbType *t = &m->types[i];
        if (i == m->state_type || t->name[0] == '!') continue;
        CbPool *p = &ctx.pools[i];
        pack_count(d, p->live);
        uint32_t shown = 0;
        for (uint32_t s = 0; s < p->hi && shown < p->live && shown < DUMP_OBJECTS; s++) {
            if (!(p->gens[s] & 1u)) continue;
            pack_count(d, s);
            const uint8_t *q = pool_slot(p, s);
            for (int j = 0; j < t->nfields; j++)
                pack_field(d, &t->fields[j], q + t->fields[j].offset);
            shown++;
        }
    }
}

/* From here on the worker reads its packed copy. Values are unaligned. */
static const char *take_data(Dump *d, size_t n) {
    const char *p = d->data.p + d->pos;
    d->pos += n;
    return p;
}

static uint32_t take_count(Dump *d) {
    uint32_t n;
    memcpy(&n, take_data(d, sizeof n), sizeof n);
    return n;
}

/* Most entries are small integers. Avoid two printf passes per element. */
static void dump_int(Buf *b, int64_t v) {
    char text[24], *end = text + sizeof text, *p = end;
    uint64_t n = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    do { *--p = '0' + n % 10; n /= 10; } while (n);
    if (v < 0) *--p = '-';
    buf_putn(b, p, (size_t)(end - p));
}

static void dump_field(Dump *d, Buf *b, const CbField *f);

static void dump_fields(Dump *d, Buf *b, const CbType *t, int row) {
    for (int i = 0; i < t->nfields; i++) {
        const CbField *f = &t->fields[i];
        if (!row) {
            if (i) buf_puts(b, ", ");
            buf_puts(b, f->name);
            buf_puts(b, " = ");
        }
        dump_field(d, b, f);
    }
}

static void dump_value(Dump *d, Buf *b, const CbField *f) {
    const CbModule *m = d->module;
    if (f->kind == CB_K_STRUCT) {
        const CbType *t = &m->types[f->ref];
        int row = !strncmp(t->name, "!row", 4);
        if (!row) buf_puts(b, "{ ");
        dump_fields(d, b, t, row);
        if (!row) buf_puts(b, " }");
        return;
    }
    const char *q = take_data(d, f->elem_size);
    switch (f->kind) {
    case CB_K_INT: { int32_t v; memcpy(&v, q, 4); dump_int(b, v); break; }
    case CB_K_LONG: { int64_t v; memcpy(&v, q, 8); dump_int(b, v); break; }
    case CB_K_ULONG: { uint64_t v; memcpy(&v, q, 8); buf_printf(b, "%llu", (unsigned long long)v); break; }
    case CB_K_UINT: { uint32_t v; memcpy(&v, q, 4); dump_int(b, v); break; }
    case CB_K_SHORT: { int16_t v; memcpy(&v, q, 2); dump_int(b, v); break; }
    case CB_K_USHORT: { uint16_t v; memcpy(&v, q, 2); dump_int(b, v); break; }
    case CB_K_SBYTE: dump_int(b, (int8_t)*q); break;
    case CB_K_DOUBLE: { double v; memcpy(&v, q, 8); buf_printf(b, "%.17g", v); break; }
    case CB_K_FLOAT: {
        float v;
        memcpy(&v, q, 4);
        if (v == 0) { buf_puts(b, signbit(v) ? "-0.0" : "0.0"); break; }
        if (v == 1) { buf_puts(b, "1.0"); break; }
        char tmp[48];
        snprintf(tmp, sizeof tmp, "%g", (double)v);
        if (!strpbrk(tmp, ".einf")) strcat(tmp, ".0");
        buf_puts(b, tmp);
        break;
    }
    case CB_K_BOOL: buf_puts(b, *q ? "true" : "false"); break;
    case CB_K_BYTE: dump_int(b, (uint8_t)*q); break;
    case CB_K_ERR: { int32_t v; memcpy(&v, q, 4); buf_puts(b, v ? err_name(m, v) : "none"); break; }
    case CB_K_ENUM: {
        int32_t v;
        memcpy(&v, q, 4);
        const CbEnum *e = &m->enums[f->ref];
        if (v >= 0 && v < e->n) buf_puts(b, e->members[v]);
        else dump_int(b, v);
        break;
    }
    case CB_K_PTR: { uint64_t v; memcpy(&v, q, 8); if (v) buf_printf(b, "0x%llx", (unsigned long long)v); else buf_puts(b, "null"); break; }
    case CB_K_HANDLE: {
        CbHandle h;
        memcpy(&h, q, sizeof h);
        if (!h.gen) buf_puts(b, "null");
        else {
            buf_puts(b, m->types[f->ref].name);
            buf_puts(b, "#");
            dump_int(b, h.idx);
            if (h.gen == 2) buf_puts(b, "(stale)");
        }
        break;
    }
    default: buf_puts(b, "?"); break;
    }
}

static void dump_tail(Buf *b, uint32_t n) {
    if (n > DUMP_ARRAY) {
        buf_puts(b, ", ... (");
        dump_int(b, n);
        buf_puts(b, " total)");
    }
    buf_puts(b, "]");
}

static void dump_field(Dump *d, Buf *b, const CbField *f) {
    if (!f->count) { dump_value(d, b, f); return; }
    if (f->kind == CB_K_BYTE) {
        uint32_t n = take_count(d);
        if (n) {
            buf_puts(b, "\"");
            buf_putn(b, take_data(d, n), n);
            buf_puts(b, "\"");
            return;
        }
    }
    buf_puts(b, "[");
    for (uint32_t k = 0; k < f->count && k < DUMP_ARRAY; k++) {
        if (k) buf_puts(b, ", ");
        dump_value(d, b, f);
    }
    dump_tail(b, f->count);
}

static void *dump_main(void *arg) {
    Dump *d = arg;
    const CbModule *m = d->module;
    Buf out = { 0 };
    if (!d->selected)
        buf_printf(&out, "tick %ld, code %s, memory %zu KB in pools\nglobals:\n", d->tick, m->code_hash, d->kb);
    for (;;) {
        uint32_t i = take_count(d);
        if (i == UINT32_MAX) break;
        const CbField *f = &m->types[m->state_type].fields[i];
        buf_puts(&out, "  ");
        buf_puts(&out, f->name);
        buf_puts(&out, " = ");
        uint32_t vec = take_count(d);
        if (vec) {
            uint32_t n = take_count(d);
            buf_puts(&out, "[");
            for (uint32_t k = 0; k < n && k < DUMP_ARRAY; k++) {
                if (k) buf_puts(&out, ", ");
                dump_field(d, &out, m->types[vec].fields);
            }
            dump_tail(&out, n);
        } else dump_field(d, &out, f);
        buf_puts(&out, "\n");
    }
    for (int i = 0; !d->selected && i < m->ntypes; i++) {
        const CbType *t = &m->types[i];
        if (i == m->state_type || t->name[0] == '!') continue;
        uint32_t live = take_count(d);
        buf_printf(&out, "%s: %u alive\n", t->name, live);
        for (uint32_t j = 0; j < live && j < DUMP_OBJECTS; j++) {
            buf_puts(&out, "  #");
            dump_int(&out, take_count(d));
            buf_puts(&out, ": ");
            dump_fields(d, &out, t, 0);
            buf_puts(&out, "\n");
        }
        if (live > DUMP_OBJECTS) buf_printf(&out, "  ... and %u more\n", live - DUMP_OBJECTS);
    }
    /* Reuse scratch between requests, but release exceptionally big snapshots. */
    if (d->data.cap > (4u << 20)) { free(d->data.p); d->data = (Buf){ 0 }; }
    send_reply(d->fd, &out);
    __atomic_store_n(&d->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void dump_begin(int fd, char *names) {
    dump_poll();
    Dump *d = NULL;
    Buf error = { 0 };
    for (int i = 0; i < DUMP_SLOTS; i++)
        if (!dumps[i].module) { d = &dumps[i]; break; }
    if (!d) {
        buf_puts(&error, "failed: too many dumps in progress\n");
        send_reply(fd, &error);
        return;
    }
    d->fd = fd;
    d->tick = tick_no;
    d->kb = mem_used / 1024;
    d->module = cur.m;
    d->done = 0;
    d->pos = d->data.n = 0;
    d->selected = names != NULL;
    const CbType *t = &cur.m->types[cur.m->state_type];
    if (names) {
        char *save;
        for (char *name = strtok_r(names, " ", &save); name; name = strtok_r(NULL, " ", &save)) {
            int i = 0;
            while (i < t->nfields && strcmp(name, t->fields[i].name)) i++;
            if (i == t->nfields) {
                buf_printf(&error, "failed: unknown global %s\n", name);
                goto fail;
            }
            pack_global(d, i);
        }
    } else {
        for (int i = 0; i < t->nfields; i++) pack_global(d, i);
    }
    pack_count(d, UINT32_MAX);
    if (!names) pack_pools(d);
    pthread_t thread;
    pthread_attr_t attr;
    if (!pthread_attr_init(&attr)) {
        int failed = pthread_attr_setstacksize(&attr, CB_THREAD_STACK)
                  || pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)
                  || pthread_create(&thread, &attr, dump_main, d);
        pthread_attr_destroy(&attr);
        if (!failed) return;
    }
    buf_puts(&error, "failed: could not start dump worker\n");
fail:
    d->module = NULL;
    send_reply(fd, &error);
}
