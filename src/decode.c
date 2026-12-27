/* decode.c: compressed pictures and sound, made plain.
 *
 * A decoder takes one piece of a compressed stream after another (a picture of
 * H.264, a frame of AAC) with the time each belongs to, and gives back pictures
 * and samples in the order they are to be seen and heard. When to show them,
 * and where, is the program's business: this file has no clock and knows
 * nothing of the GPU or the speakers.
 *
 * Each decoder is a thread. It stops when enough is waiting to be taken, so a
 * program that falls behind costs memory only up to a limit. macOS decodes
 * with VideoToolbox (the machine's video hardware) and AudioToolbox, Linux with
 * libavcodec, which is loaded when the first decoder opens. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#elif defined(CB_AVCODEC)
#include <dlfcn.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#endif

#define MAX_DEC 64
#define QUEUE_BYTES (64u << 20) /* sent and not decoded yet */
#define QUEUE_UNITS 8192
#define UNIT_BYTES (16 << 20)
#define PICTURES 16             /* decoded and not taken yet: this many, or PICTURE_BYTES of them if that is fewer */
#define PICTURE_BYTES (64u << 20)
#define PIECES 64
#define READY 128
#define MAX_SIDE 8192
#define MAX_PIXELS (4096 * 4096)
#define NSPS 32
#define NPPS 256
#define SOUND_RATE 48000

enum { H264 = 1, AAC = 2, H264_LIVE = 3 };
enum { ST_BUSY = 1, ST_IDLE, ST_FAILED, ST_TOO_BIG };

typedef struct Unit { struct Unit *next; int64_t us; size_t n; int end; uint8_t data[]; } Unit;

/* a picture (three planes, tightly packed, one after the other) or a piece of sound (stereo floats) */
typedef struct {
    int64_t us;
    int w, h, matrix, full;
    int frames, at;
    size_t cap;
    uint8_t *p;
} Out;

/* what a sequence parameter set says about the pictures that follow */
typedef struct { int id, w, h, matrix, full, reorder, vui; uint32_t refs, tail; } Sps;     /* `tail`: see sps_in_order */
typedef struct { uint8_t *p; size_t n; } Nal;

/* one sampling rate to another; `up` steps of the output are `down` of the input */
typedef struct {
    int rate, up, down, taps;
    float *bank;                /* `up` rows of `taps` weights */
    float *in;                  /* stereo */
    int nin, cap;
    int64_t pos;                /* where the next output lies, in 1/up of an input frame after in[0] */
    int64_t next;               /* the time the next input is expected at */
    int going;
} Rate;

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t more;
    /* under mu */
    Unit *head, *tail;
    size_t queued;
    int units;
    Out *ready[READY], *spare[4];
    int first, nready, nspare;
    size_t ready_bytes;
    uint32_t epoch;             /* counts the flushes */
    int working, failed, closing, errors;
    int hardware, w, h;
    uint64_t taken, made;
    /* set once */
    int codec, id, rate, channels, aot;
    int as_sent;                /* pictures are shown in the order they are sent in */
    /* the thread's own */
    uint32_t now;               /* the epoch it works in */
    int started, big;
    int64_t from, last;
    Nal sps[NSPS], pps[NPPS];
    Sps s;
    Rate r;
    uint8_t *setup;
    size_t nsetup;
#ifdef __APPLE__
    CMVideoFormatDescriptionRef format;
    VTDecompressionSessionRef session;
    AudioConverterRef converter;
    Out *held[READY];
    int nheld;
#elif defined(CB_AVCODEC)
    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
#endif
} Decoder;

static Decoder *decs[MAX_DEC + 1];      /* game thread only */
static uint32_t serial;                 /* so an old handle never means a new decoder; those of opus.c are counted with them */
static uint64_t opened;
static int threads;                     /* alive, some of them on their way out */

/* ---- H.264 as bytes: what the headers say ---- */

/* the next unit between start codes, 0 0 1 or 0 0 0 1; zeros at its end belong to the code after it */
static const uint8_t *next_nal(const uint8_t **at, const uint8_t *end, size_t *n) {
    const uint8_t *p = *at, *q;
    for (;; p++) {
        if (end - p < 4) return NULL;
        if (!p[0] && !p[1] && p[2] == 1) break;
    }
    p += 3;
    for (q = p; end - q >= 3; q++)
        if (!q[0] && !q[1] && q[2] <= 1) break;
    if (end - q < 3) q = end;
    *at = q;
    while (q > p && !q[-1]) q--;
    *n = (size_t)(q - p);
    return p;
}

typedef struct { uint8_t p[1024]; uint32_t n, at; } Bits;

static void bits_open(Bits *b, const uint8_t *nal, size_t n) {
    int zeros = 0;
    b->n = b->at = 0;
    for (size_t i = 1; i < n && b->n < sizeof b->p; i++) {
        if (zeros >= 2 && nal[i] == 3) { zeros = 0; continue; }         /* only there to keep start codes out */
        zeros = nal[i] ? 0 : zeros + 1;
        b->p[b->n++] = nal[i];
    }
}
static uint32_t get_bits(Bits *b, int n) {
    uint32_t v = 0;
    for (; n > 0; n--, b->at++) v = v << 1 | (b->at / 8 < b->n ? (b->p[b->at / 8] >> (7 - b->at % 8)) & 1u : 0);
    return v;
}
static uint32_t get_ue(Bits *b) {
    int z = 0;
    while (z < 31 && b->at / 8 < b->n && !get_bits(b, 1)) z++;
    return (1u << z) - 1 + get_bits(b, z);
}
static int32_t get_se(Bits *b) {
    uint32_t v = get_ue(b);
    return v & 1 ? (int32_t)(v / 2 + 1) : -(int32_t)(v / 2);
}
static void skip_hrd(Bits *b) {
    uint32_t n = get_ue(b) + 1;
    get_bits(b, 8);
    for (uint32_t i = 0; i < n && i < 32; i++) { get_ue(b); get_ue(b); get_bits(b, 1); }
    get_bits(b, 20);
}

/* How a picture's colours are to be worked out. Streams that do not say follow the custom of their size. */
static int matrix_of(int code, int h) {
    switch (code) {
    case 1: return 709;
    case 9: case 10: return 2020;
    case 4: case 5: case 6: return 601;
    default: return h > 576 ? 709 : 601;
    }
}

static int parse_sps(const uint8_t *nal, size_t n, Sps *s) {
    Bits b;
    bits_open(&b, nal, n);
    int profile = (int)get_bits(&b, 8), limits = (int)get_bits(&b, 8), level = (int)get_bits(&b, 8), chroma = 1, separate = 0;
    uint32_t id = get_ue(&b);
    if (id >= NSPS) return 0;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 ||
        profile == 118 || profile == 128 || profile == 134 || profile == 135 || profile == 138 || profile == 139) {
        chroma = (int)get_ue(&b);
        if (chroma > 3) return 0;
        if (chroma == 3) separate = (int)get_bits(&b, 1);
        get_ue(&b);
        get_ue(&b);
        get_bits(&b, 1);
        if (get_bits(&b, 1))
            for (int i = 0; i < (chroma == 3 ? 12 : 8); i++) {
                if (!get_bits(&b, 1)) continue;
                for (int j = 0, last = 8, next = 8; j < (i < 6 ? 16 : 64); j++) {
                    if (next) next = (int)(((unsigned)last + (unsigned)get_se(&b)) & 255);
                    if (next) last = next;
                }
            }
    }
    get_ue(&b);
    uint32_t order = get_ue(&b);
    if (order == 0) get_ue(&b);
    else if (order == 1) {
        get_bits(&b, 1);
        get_se(&b);
        get_se(&b);
        uint32_t k = get_ue(&b);
        for (uint32_t i = 0; i < k && i < 256; i++) get_se(&b);
    }
    uint32_t refs = get_ue(&b);
    get_bits(&b, 1);
    uint32_t mw = get_ue(&b) + 1, mh = get_ue(&b) + 1;
    int progressive = (int)get_bits(&b, 1);
    if (mw > 1u << 16 || mh > 1u << 16) return 0;
    if (!progressive) { mh *= 2; get_bits(&b, 1); }
    get_bits(&b, 1);
    uint32_t cut[4] = { 0 };
    if (get_bits(&b, 1))
        for (int i = 0; i < 4; i++) cut[i] = get_ue(&b);
    int cx = !separate && (chroma == 1 || chroma == 2) ? 2 : 1, cy = (!separate && chroma == 1 ? 2 : 1) * (progressive ? 1 : 2);
    int64_t w = (int64_t)mw * 16 - ((int64_t)cut[0] + cut[1]) * cx, h = (int64_t)mh * 16 - ((int64_t)cut[2] + cut[3]) * cy;
    if (w < 1 || h < 1 || b.at > b.n * 8) return 0;
    int matrix = 2, full = 0, reorder = -1, vui = 0;
    uint32_t tail = b.at;
    if (get_bits(&b, 1)) {
        vui = 1;
        if (get_bits(&b, 1) && get_bits(&b, 8) == 255) get_bits(&b, 32);
        if (get_bits(&b, 1)) get_bits(&b, 1);
        if (get_bits(&b, 1)) {
            get_bits(&b, 3);
            full = (int)get_bits(&b, 1);
            if (get_bits(&b, 1)) { get_bits(&b, 16); matrix = (int)get_bits(&b, 8); }
        }
        if (get_bits(&b, 1)) { get_ue(&b); get_ue(&b); }
        if (get_bits(&b, 1)) { get_bits(&b, 32); get_bits(&b, 32); get_bits(&b, 1); }
        int nal_hrd = (int)get_bits(&b, 1);
        if (nal_hrd) skip_hrd(&b);
        int vcl_hrd = (int)get_bits(&b, 1);
        if (vcl_hrd) skip_hrd(&b);
        if (nal_hrd || vcl_hrd) get_bits(&b, 1);
        get_bits(&b, 1);
        tail = b.at;
        if (get_bits(&b, 1)) {
            get_bits(&b, 1);
            for (int i = 0; i < 4; i++) get_ue(&b);
            reorder = (int)get_ue(&b);
            if (b.at > b.n * 8) reorder = -1;
        }
    }
    /* how many pictures can come before one that is shown earlier: it says so, or it cannot be any, or it is
     * as many as its level has room for */
    int intra = (limits & 0x10) && (profile == 44 || profile == 86 || profile == 100 || profile == 110 || profile == 122 || profile == 244);
    if (reorder < 0 && (profile == 66 || order == 2 || intra)) reorder = 0;
    if (reorder < 0) {
        static const struct { int level, blocks; } room[] = {
            { 10, 396 }, { 11, 900 }, { 20, 2376 }, { 21, 4752 }, { 30, 8100 }, { 31, 18000 }, { 32, 20480 }, { 41, 32768 }, { 42, 34816 },
            { 50, 110400 }, { 52, 184320 }, { 255, 696320 }
        };
        int i = 0;
        while (room[i].level < level) i++;
        reorder = (int)((uint32_t)room[i].blocks / mw / mh);
        if (refs < 16 && reorder > (int)refs) reorder = (int)refs;
    }
    *s = (Sps){ .id = (int)id, .w = w > 1 << 20 ? 1 << 20 : (int)w, .h = h > 1 << 20 ? 1 << 20 : (int)h,
                .matrix = matrix_of(matrix, h > 576 ? 577 : 576), .full = full, .reorder = reorder < 16 ? reorder : 16,
                .vui = vui, .refs = refs, .tail = tail };
    return 1;
}

typedef struct { uint8_t p[1600]; size_t n; uint32_t bits; int nbits, zeros; } BitsOut;

static void put_bits(BitsOut *o, uint32_t v, int n) {
    while (n-- > 0) {
        o->bits = o->bits << 1 | (v >> n & 1);
        if (++o->nbits < 8) continue;
        uint8_t c = (uint8_t)o->bits;
        if (o->zeros >= 2 && c <= 3) { o->p[o->n++] = 3; o->zeros = 0; }
        o->p[o->n++] = c;
        o->zeros = c ? 0 : o->zeros + 1;
        o->nbits = 0;
    }
}
static void put_ue(BitsOut *o, uint32_t v) {
    int z = 0;
    while ((v + 1) >> (z + 1)) z++;
    put_bits(o, v + 1, 2 * z + 1);
}

/* The same parameter set, but saying that no picture is shown before one sent earlier (max_num_reorder_frames is 0).
 * Without that word a decoder must keep as many back as there is room for. It is among the last things in the set,
 * and before `tail` nothing changes. 0 if it cannot be done. */
static int sps_in_order(const uint8_t *nal, size_t n, BitsOut *o) {
    Sps s;
    Bits b;
    if (n < 4 || n > sizeof b.p || !parse_sps(nal, n, &s) || !s.reorder) return 0;
    bits_open(&b, nal, n);
    if (s.tail > b.n * 8 || s.refs > 16) return 0;
    *o = (BitsOut){ .n = 1 };
    o->p[0] = nal[0];
    while (b.at < s.tail) put_bits(o, get_bits(&b, 1), 1);
    if (!s.vui) put_bits(o, 0x100, 9);  /* there is more, and of its first eight parts none */
    put_bits(o, 3, 2);                  /* the limits follow; motion may reach over the edges */
    put_ue(o, 0);
    put_ue(o, 0);
    put_ue(o, 15);
    put_ue(o, 15);
    put_ue(o, 0);
    put_ue(o, s.refs);
    put_bits(o, 1, 1);
    while (o->nbits) put_bits(o, 0, 1);
    return 1;
}

/* decoding can begin at this point: says one of the messages for the decoder */
static int recovery_point(const uint8_t *nal, size_t n) {
    for (size_t i = 1; i + 2 < n;) {
        unsigned type = 0, size = 0;
        while (i < n && nal[i] == 255) { type += 255; i++; }
        if (i < n) type += nal[i++];
        while (i < n && nal[i] == 255) { size += 255; i++; }
        if (i < n) size += nal[i++];
        if (type == 6) return 1;
        i += size;
    }
    return 0;
}

static int keep_nal(Nal *k, const uint8_t *p, size_t n) {
    if (k->n == n && n && !memcmp(k->p, p, n)) return 0;
    uint8_t *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, n);
    free(k->p);
    *k = (Nal){ q, n };
    return 1;
}

/* ---- what comes out ---- */

static void out_free(Out *o) {
    if (o) { free(o->p); free(o); }
}

/* room for `bytes`, from something already taken if there is one that fits */
static Out *out_new(Decoder *d, size_t bytes) {
    Out *o = NULL;
    pthread_mutex_lock(&d->mu);
    if (d->nspare) o = d->spare[--d->nspare];
    pthread_mutex_unlock(&d->mu);
    if (o && (o->cap < bytes || o->cap > bytes * 2 + 65536)) { out_free(o); o = NULL; }
    if (!o) {
        o = calloc(1, sizeof *o);
        if (!o || !(o->p = malloc(bytes))) { free(o); return NULL; }
        o->cap = bytes;
    }
    o->at = 0;
    return o;
}

/* callers hold mu */
static void out_done(Decoder *d, Out *o) {
    if (d->nspare < 4) d->spare[d->nspare++] = o;
    else out_free(o);
}

/* the program can have this one now, unless it has flushed since */
static void deliver(Decoder *d, Out *o) {
    pthread_mutex_lock(&d->mu);
    while (d->nready == READY && !d->closing && d->epoch == d->now) pthread_cond_wait(&d->more, &d->mu);
    int news = 0;
    if (d->closing || d->epoch != d->now) out_done(d, o);
    else {
        news = d->nready == 0;
        d->ready[(d->first + d->nready++) % READY] = o;
        d->ready_bytes += o->cap;
        d->made++;
        if (o->w) { d->w = o->w; d->h = o->h; }
    }
    pthread_mutex_unlock(&d->mu);
    if (news) cb_notify();
}

static void bad_unit(Decoder *d) {
    pthread_mutex_lock(&d->mu);
    if (d->epoch == d->now) d->errors++;
    pthread_mutex_unlock(&d->mu);
}

static void set_failed(Decoder *d, int why) {
    pthread_mutex_lock(&d->mu);
    int news = d->epoch == d->now && d->failed != why;
    if (d->epoch == d->now) d->failed = why;
    pthread_mutex_unlock(&d->mu);
    if (news) cb_notify();
}

/* A picture as the decoder made it. Where decoding began in the middle of a stream, pictures from before that point
 * have lost what they were made from. */
static void deliver_picture(Decoder *d, Out *o) {
    if (o->us < d->from) {
        pthread_mutex_lock(&d->mu);
        out_done(d, o);
        pthread_mutex_unlock(&d->mu);
    } else deliver(d, o);
}

static Out *picture_new(Decoder *d, int w, int h, int64_t us) {
    if (w < 1 || h < 1 || w > MAX_SIDE || h > MAX_SIDE || (int64_t)w * h > MAX_PIXELS) return NULL;
    size_t c = (size_t)((w + 1) / 2) * (size_t)((h + 1) / 2);
    Out *o = out_new(d, (size_t)w * (size_t)h + 2 * c);
    if (o) { o->w = w; o->h = h; o->us = us; o->frames = 0; }
    return o;
}

/* ---- sound at any rate, with any number of channels, as 48000 stereo ---- */

/* how loud a speaker is on either side; numbered as libavutil does */
enum { FL, FR, FC, LFE, BL, BR, FLC, FRC, BC, SL, SR, NSPEAKER };
static const float pans[NSPEAKER][2] = {
    { 1, 0 }, { 0, 1 }, { .7071f, .7071f }, { 0, 0 }, { .7071f, 0 }, { 0, .7071f }, { .9f, .3f }, { .3f, .9f }, { .5f, .5f }, { .7071f, 0 }, { 0, .7071f }
};

static double bessel(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; k++) { term *= x / 2 / k; sum += term * term; }
    return sum;
}

static int rate_set(Rate *r, int rate) {
    if (r->rate == rate) return 1;
    int a = SOUND_RATE, b = rate;
    while (b) { int t = a % b; a = b; b = t; }
    int up = SOUND_RATE / a, down = rate / a, taps = 64 * ((rate + SOUND_RATE - 1) / SOUND_RATE);
    float *bank = NULL;
    if (rate != SOUND_RATE) {
        bank = malloc(sizeof(float) * (size_t)up * (size_t)taps);
        if (!bank) return 0;
        double cut = .96 * (rate > SOUND_RATE ? (double)SOUND_RATE / rate : 1), edge = bessel(7);
        for (int i = 0; i < up; i++) {
            float *row = bank + (size_t)i * (size_t)taps;
            double sum = 0;
            for (int j = 0; j < taps; j++) {
                double x = j - (taps / 2 - 1) - (double)i / up, u = x / (taps / 2);
                double v = u <= -1 || u >= 1 ? 0 : bessel(7 * sqrt(1 - u * u)) / edge;
                v *= x == 0 ? cut : sin(M_PI * cut * x) / (M_PI * x);
                row[j] = (float)v;
                sum += v;
            }
            for (int j = 0; j < taps; j++) row[j] /= (float)sum;
        }
    }
    free(r->bank);
    r->bank = bank;
    r->rate = rate;
    r->up = up;
    r->down = down;
    r->taps = taps;
    r->going = 0;
    return 1;
}

static int rate_room(Rate *r, int n) {
    if (r->nin + n <= r->cap) return 1;
    int cap = r->nin + n + 4096;
    float *p = realloc(r->in, sizeof(float) * 2 * (size_t)cap);
    if (!p) return 0;
    r->in = p;
    r->cap = cap;
    return 1;
}

static void deliver_sound(Decoder *d, const float *src, int n, int64_t us) {
    Out *o = n > 0 ? out_new(d, sizeof(float) * 2 * (size_t)n) : NULL;
    if (!o) return;
    memcpy(o->p, src, sizeof(float) * 2 * (size_t)n);
    o->us = us;
    o->frames = n;
    o->w = o->h = 0;
    deliver(d, o);
}

/* everything there is input enough for; in[mark] belongs to the time `us` */
static void rate_run(Decoder *d, int mark, int64_t us) {
    Rate *r = &d->r;
    int half = r->taps / 2;
    float out[2 * 4096];
    int n = 0;
    double at = 0;
    for (;;) {
        int64_t i = r->pos / r->up;
        int more = i + half < r->nin;
        if (n == 4096 || (!more && n)) {
            deliver_sound(d, out, n, us + (int64_t)llrint(at));
            n = 0;
        }
        if (!more) break;
        if (!n) at = ((double)r->pos / r->up - mark) * 1e6 / r->rate;
        const float *w = r->bank + (size_t)(r->pos % r->up) * (size_t)r->taps, *x = r->in + 2 * (i - half + 1);
        float left = 0, right = 0;
        for (int j = 0; j < r->taps; j++) { left += w[j] * x[2 * j]; right += w[j] * x[2 * j + 1]; }
        out[2 * n] = left;
        out[2 * n + 1] = right;
        n++;
        r->pos += r->down;
    }
    int drop = (int)(r->pos / r->up) - (half - 1);
    if (drop > r->nin) drop = r->nin;
    if (drop > 0) {
        memmove(r->in, r->in + 2 * drop, sizeof(float) * 2 * (size_t)(r->nin - drop));
        r->nin -= drop;
        r->pos -= (int64_t)drop * r->up;
    }
}

/* the last of it: as if silence followed */
static void rate_end(Decoder *d) {
    Rate *r = &d->r;
    if (r->going && r->rate != SOUND_RATE && rate_room(r, r->taps / 2)) {
        int mark = r->nin;
        memset(r->in + 2 * mark, 0, sizeof(float) * (size_t)r->taps);
        r->nin += r->taps / 2;
        rate_run(d, mark, r->next);
    }
    r->going = 0;
}

/* n stereo frames that belong to the time `us`, at `rate` */
static void sound(Decoder *d, const float *src, int n, int rate, int64_t us) {
    Rate *r = &d->r;
    if (n < 1 || rate < 7350 || rate > 96000) { bad_unit(d); return; }
    /* a gap in time is not smoothed over; rounding of the times is no gap */
    if (r->going && (r->rate != rate || us - r->next > 10000 || r->next - us > 10000)) rate_end(d);
    if (!rate_set(r, rate)) return;
    if (rate == SOUND_RATE) deliver_sound(d, src, n, us);
    else {
        if (!r->going) {
            r->nin = 0;
            if (!rate_room(r, r->taps / 2 - 1)) return;
            r->nin = r->taps / 2 - 1;
            memset(r->in, 0, sizeof(float) * 2 * (size_t)r->nin);
            r->pos = (int64_t)r->nin * r->up;
        }
        if (!rate_room(r, n)) return;
        int mark = r->nin;
        memcpy(r->in + 2 * mark, src, sizeof(float) * 2 * (size_t)n);
        r->nin += n;
        rate_run(d, mark, us);
    }
    r->going = 1;
    r->next = us + (int64_t)n * 1000000 / rate;
}

/* An AudioSpecificConfig: what kind of AAC, how fast, how many channels (0: the stream describes them itself). */
static int parse_asc(const uint8_t *p, size_t n, int *aot, int *rate, int *channels) {
    static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    static const int counts[16] = { 0, 1, 2, 3, 4, 5, 6, 8, 0, 0, 0, 7, 8, 0, 8, 0 };
    if (n < 2 || n > 64) return 0;
    Bits b = { .n = (uint32_t)n };
    memcpy(b.p, p, n);
    *aot = (int)get_bits(&b, 5);
    if (*aot == 31) *aot = 32 + (int)get_bits(&b, 6);
    for (int again = 0;; again = 1) {
        int i = (int)get_bits(&b, 4);
        if (i == 13 || i == 14) return 0;
        *rate = i == 15 ? (int)get_bits(&b, 24) : rates[i];
        if (again) break;
        *channels = counts[get_bits(&b, 4)];
        if (*aot != 5 && *aot != 29) break;
    }
    if (*aot == 29) *channels = 2;
    return *aot && *rate >= 7350 && *rate <= 96000 && b.at <= b.n * 8;
}

/* ---- the systems' decoders ----
 *
 * begin       once, first thing; 0 if this machine cannot decode it
 * new_sets    the stream's parameter sets changed; `sized`: the pictures may have too
 * decode      one unit
 * drain       give up what is held back
 * reset       forget the past
 * finish      let go of everything */
#ifdef __APPLE__

static void release_held(Decoder *d, int keep) {
    while (d->nheld > keep) {
        Out *o = d->held[0];
        memmove(d->held, d->held + 1, sizeof d->held[0] * (size_t)--d->nheld);
        deliver_picture(d, o);
    }
}

static void picture(void *arg, void *ref, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime pts, CMTime len) {
    (void)ref; (void)flags; (void)len;
    Decoder *d = arg;
    if (status || !image) { if (status) bad_unit(d); return; }
    if (CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly)) return;
    int w = (int)CVPixelBufferGetWidth(image), h = (int)CVPixelBufferGetHeight(image), cw = (w + 1) / 2, ch = (h + 1) / 2;
    Out *o = CVPixelBufferGetPlaneCount(image) == 2 ? picture_new(d, w, h, pts.value) : NULL;
    if (o) {
        const uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(image, 0), *uv = CVPixelBufferGetBaseAddressOfPlane(image, 1);
        size_t ys = CVPixelBufferGetBytesPerRowOfPlane(image, 0), uvs = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
        uint8_t *to = o->p;
        for (int i = 0; i < h; i++, to += w) memcpy(to, y + (size_t)i * ys, (size_t)w);
        uint8_t *restrict u = to, *restrict v = to + (size_t)cw * (size_t)ch;
        for (int i = 0; i < ch; i++, u += cw, v += cw) {
            const uint8_t *s = uv + (size_t)i * uvs;
            for (int j = 0; j < cw; j++) { u[j] = s[2 * j]; v[j] = s[2 * j + 1]; }
        }
        o->matrix = d->s.matrix;
        o->full = CVPixelBufferGetPixelFormatType(image) == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
        int i = d->nheld++;
        for (; i > 0 && d->held[i - 1]->us > o->us; i--) d->held[i] = d->held[i - 1];
        d->held[i] = o;
    } else bad_unit(d);
    CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
}

static void end_session(Decoder *d) {
    if (!d->session) return;
    VTDecompressionSessionWaitForAsynchronousFrames(d->session);
    VTDecompressionSessionInvalidate(d->session);
    CFRelease(d->session);
    d->session = NULL;
}

static int begin_session(Decoder *d) {
    int kinds[2] = { kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange };
    if (d->s.full) { int t = kinds[0]; kinds[0] = kinds[1]; kinds[1] = t; }
    CFNumberRef n[2] = { CFNumberCreate(NULL, kCFNumberIntType, &kinds[0]), CFNumberCreate(NULL, kCFNumberIntType, &kinds[1]) };
    CFArrayRef list = CFArrayCreate(NULL, (const void **)n, 2, &kCFTypeArrayCallBacks);
    const void *key = kCVPixelBufferPixelFormatTypeKey, *value = list;
    CFDictionaryRef want = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    VTDecompressionOutputCallbackRecord call = { picture, d };
    OSStatus e = VTDecompressionSessionCreate(NULL, d->format, NULL, want, &call, &d->session);
    CFRelease(want);
    CFRelease(list);
    CFRelease(n[0]);
    CFRelease(n[1]);
    if (e || !d->session) { d->session = NULL; return 0; }
    CFBooleanRef hard = NULL;
    VTSessionCopyProperty(d->session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, NULL, &hard);
    pthread_mutex_lock(&d->mu);
    d->hardware = hard == kCFBooleanTrue;
    pthread_mutex_unlock(&d->mu);
    if (hard) CFRelease(hard);
    return 1;
}

static int new_sets(Decoder *d, int sized) {
    (void)sized;
    const uint8_t *p[NSPS + NPPS];
    size_t n[NSPS + NPPS], count = 0;
    for (int i = 0; i < NSPS; i++) if (d->sps[i].n) { p[count] = d->sps[i].p; n[count++] = d->sps[i].n; }
    size_t nsps = count;
    for (int i = 0; i < NPPS; i++) if (d->pps[i].n) { p[count] = d->pps[i].p; n[count++] = d->pps[i].n; }
    if (!nsps || count == nsps) return 1;       /* the rest is still to come */
    CMVideoFormatDescriptionRef f = NULL;
    if (CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, count, p, n, 4, &f) || !f) return 0;
    if (d->session && !VTDecompressionSessionCanAcceptFormatDescription(d->session, f)) end_session(d);
    if (d->format) CFRelease(d->format);
    d->format = f;
    return d->session || begin_session(d);
}

static void decode_picture(Decoder *d, const Unit *u, int idr) {
    if (!d->session) { bad_unit(d); return; }
    uint8_t *to = malloc(u->n + 64);
    size_t at = 0, n;
    if (!to) return;
    const uint8_t *p = u->data, *end = u->data + u->n, *nal;
    while ((nal = next_nal(&p, end, &n))) {     /* a length goes where the start code was; one of three bytes makes it longer */
        int type = n ? nal[0] & 31 : 0;
        if (!n || type == 7 || type == 8 || type == 9 || type == 12) continue;
        if (at + 4 + n > u->n + 64) {
            uint8_t *more = realloc(to, at + u->n + 4 * 65536);
            if (!more || at + 4 + n > at + u->n + 4 * 65536) { free(more ? more : to); return; }
            to = more;
        }
        to[at++] = (uint8_t)(n >> 24);
        to[at++] = (uint8_t)(n >> 16);
        to[at++] = (uint8_t)(n >> 8);
        to[at++] = (uint8_t)n;
        memcpy(to + at, nal, n);
        at += n;
    }
    CMBlockBufferRef block = NULL;
    CMSampleBufferRef sample = NULL;
    if (!at || CMBlockBufferCreateWithMemoryBlock(NULL, to, at, kCFAllocatorMalloc, NULL, 0, at, 0, &block)) { free(to); return; }
    CMSampleTimingInfo when = { .duration = kCMTimeInvalid, .presentationTimeStamp = CMTimeMake(u->us, 1000000), .decodeTimeStamp = kCMTimeInvalid };
    if (idr) release_held(d, 0);
    if (!CMSampleBufferCreateReady(NULL, block, d->format, 1, 1, &when, 1, &at, &sample)) {
        /* without the flag that lets it work ahead, the picture is there when this returns */
        OSStatus e = VTDecompressionSessionDecodeFrame(d->session, sample, 0, NULL, NULL);
        if (e == kVTInvalidSessionErr || e == kVTVideoDecoderMalfunctionErr) {
            end_session(d);                     /* the system took the hardware away: from the next place to begin, again */
            d->started = 0;
            begin_session(d);
        }
        CFRelease(sample);
    }
    CFRelease(block);
    release_held(d, d->s.reorder);
}

/* The converter asks for input until told there is none for now. */
typedef struct { const Unit *u; AudioStreamPacketDescription desc; int channels, given; } Feed;
static OSStatus feed(AudioConverterRef c, UInt32 *packets, AudioBufferList *list, AudioStreamPacketDescription **desc, void *arg) {
    (void)c;
    Feed *f = arg;
    if (f->given) { *packets = 0; return 'wait'; }
    f->given = 1;
    *packets = 1;
    list->mBuffers[0].mData = (void *)(uintptr_t)f->u->data;
    list->mBuffers[0].mDataByteSize = (UInt32)f->u->n;
    list->mBuffers[0].mNumberChannels = (UInt32)f->channels;
    f->desc = (AudioStreamPacketDescription){ 0, 0, (UInt32)f->u->n };
    if (desc) *desc = &f->desc;
    return 0;
}

static void decode_sound(Decoder *d, const Unit *u) {
    /* AAC's own order of channels, which the converter keeps */
    static const uint8_t order[9][8] = {
        { 0 }, { FC }, { FL, FR }, { FC, FL, FR }, { FC, FL, FR, BC }, { FC, FL, FR, BL, BR }, { FC, FL, FR, BL, BR, LFE },
        { FC, FL, FR, SL, SR, BC, LFE }, { FC, FLC, FRC, FL, FR, BL, BR, LFE }
    };
    static _Thread_local float raw[8 * 8192], two[2 * 8192];
    int ch = d->channels, total = 0;
    Feed f = { .u = u, .channels = ch };
    for (;;) {
        UInt32 n = (UInt32)(8192 - total);
        AudioBufferList list = { 1, { { (UInt32)ch, n * 4 * (UInt32)ch, raw + total * ch } } };
        OSStatus e = n ? AudioConverterFillComplexBuffer(d->converter, feed, &f, &n, &list, NULL) : 0;
        total += (int)n;
        if (e == 'wait' || (!e && (!n || total == 8192))) break;
        if (e) { bad_unit(d); AudioConverterReset(d->converter); break; }
    }
    if (!total) return;
    for (int i = 0; i < total; i++) {
        float l = 0, r = 0;
        if (ch == 1) l = r = raw[i];
        else
            for (int c = 0; c < ch; c++) { l += raw[i * ch + c] * pans[order[ch][c]][0]; r += raw[i * ch + c] * pans[order[ch][c]][1]; }
        two[2 * i] = l;
        two[2 * i + 1] = r;
    }
    sound(d, two, total, d->rate, u->us);
}

static void decode(Decoder *d, const Unit *u, int idr) {
    if (d->codec == H264) decode_picture(d, u, idr);
    else decode_sound(d, u);
}

static void drain(Decoder *d) { release_held(d, 0); }

static void reset(Decoder *d) {
    while (d->nheld) out_free(d->held[--d->nheld]);
    if (d->converter) AudioConverterReset(d->converter);
}

static int begin(Decoder *d) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    if (d->codec == H264) return 1;
    if (!d->channels || (d->aot != 2 && d->aot != 5 && d->aot != 29)) return 0;
    int hi = d->aot != 2;
    AudioStreamBasicDescription from = { .mSampleRate = d->rate, .mFormatID = d->aot == 2 ? kAudioFormatMPEG4AAC : d->aot == 5 ? kAudioFormatMPEG4AAC_HE : kAudioFormatMPEG4AAC_HE_V2,
                                         .mFramesPerPacket = hi ? 2048 : 1024, .mChannelsPerFrame = (UInt32)d->channels };
    AudioStreamBasicDescription to = { .mSampleRate = d->rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
                                       .mBytesPerPacket = 4 * (UInt32)d->channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * (UInt32)d->channels,
                                       .mChannelsPerFrame = (UInt32)d->channels, .mBitsPerChannel = 32 };
    if (AudioConverterNew(&from, &to, &d->converter)) { d->converter = NULL; return 0; }
    /* the setup, wrapped as an MP4 file would have it */
    uint8_t c[128], *p = c;
    size_t n = d->nsetup;
#define PART(tag, size) do { *p++ = (tag); *p++ = 0x80; *p++ = 0x80; *p++ = 0x80; *p++ = (uint8_t)(size); } while (0)
    PART(3, 3 + 5 + 13 + 5 + n);
    memset(p, 0, 3); p += 3;
    PART(4, 13 + 5 + n);
    *p++ = 0x40; *p++ = 0x15;
    memset(p, 0, 11); p += 11;
    PART(5, n);
#undef PART
    memcpy(p, d->setup, n);
    p += n;
    return !AudioConverterSetProperty(d->converter, kAudioConverterDecompressionMagicCookie, (UInt32)(p - c), c);
}

static void finish(Decoder *d) {
    reset(d);
    end_session(d);
    if (d->format) CFRelease(d->format);
    if (d->converter) AudioConverterDispose(d->converter);
}

#elif defined(CB_AVCODEC)

/* Named through a table so that nothing is loaded before a program decodes something: it pulls in a hundred libraries. */
#define AV_CALLS(X) X(codec, avcodec_find_decoder) X(codec, avcodec_alloc_context3) X(codec, avcodec_free_context) X(codec, avcodec_open2) \
    X(codec, avcodec_send_packet) X(codec, avcodec_receive_frame) X(codec, avcodec_flush_buffers) X(codec, av_packet_alloc) X(codec, av_packet_free) \
    X(util, av_frame_alloc) X(util, av_frame_free) X(util, av_frame_unref) X(util, av_mallocz) X(util, av_pix_fmt_desc_get) X(util, av_log_set_level) \
    X(util, av_channel_layout_channel_from_index)
static struct {
#define X(lib, f) __typeof__(&f) f;
    AV_CALLS(X)
#undef X
    int (*receive_flags)(AVCodecContext *, AVFrame *, unsigned);    /* newer libraries have it: avcodec_receive_frame_flags */
    int ok;
} av;

static void av_load(void) {
#define STR(x) #x
#define SO(name, major) "lib" name ".so." STR(major)
    void *codec = dlopen(SO("avcodec", LIBAVCODEC_VERSION_MAJOR), RTLD_NOW | RTLD_LOCAL);
    void *util = codec ? dlopen(SO("avutil", LIBAVUTIL_VERSION_MAJOR), RTLD_NOW | RTLD_LOCAL) : NULL;
    if (!util) return;
#define X(lib, f) if (!(av.f = (__typeof__(av.f))dlsym(lib, #f))) return;
    AV_CALLS(X)
#undef X
    av.receive_flags = (__typeof__(av.receive_flags))dlsym(codec, "avcodec_receive_frame_flags");
    av.av_log_set_level(AV_LOG_QUIET);
    av.ok = 1;
}

/* Several threads each decode a picture of their own, side by side. The library then keeps as many pictures back
 * until more is sent, unless it is told that nothing more is there yet (av_take); one that cannot be told has a
 * single thread for all but the largest, which one core may not keep up with. */
static int threads_for(const Decoder *d) {
    const char *test = getenv("CBANG_TEST_DECODE_THREADS");
    if (test && av.receive_flags) return atoi(test);
    int64_t px = (int64_t)d->s.w * d->s.h;
    if (px <= 640 * 480 || (!av.receive_flags && px <= 1920 * 1088)) return 1;
    long cores = sysconf(_SC_NPROCESSORS_ONLN), most = px > 1920 * 1088 ? 8 : 4;
    return cores < 1 ? 1 : cores < most ? (int)cores : (int)most;
}

static int open_codec(Decoder *d) {
    const AVCodec *codec = av.avcodec_find_decoder(d->codec == H264 ? AV_CODEC_ID_H264 : AV_CODEC_ID_AAC);
    AVCodecContext *c = codec ? av.avcodec_alloc_context3(codec) : NULL;
    if (!c) return 0;
    c->pkt_timebase = (AVRational){ 1, 1000000 };
    size_t n = d->nsetup;
    if (d->codec == H264) {
        n = 0;
        for (int i = 0; i < NSPS; i++) if (d->sps[i].n) n += 4 + d->sps[i].n;
        for (int i = 0; i < NPPS; i++) if (d->pps[i].n) n += 4 + d->pps[i].n;
    }
    if (n && !(c->extradata = av.av_mallocz(n + AV_INPUT_BUFFER_PADDING_SIZE))) { av.avcodec_free_context(&c); return 0; }
    c->extradata_size = (int)n;
    if (d->codec == H264) {
        uint8_t *p = c->extradata;
        for (int i = 0; i < NSPS + NPPS; i++) {
            const Nal *k = i < NSPS ? &d->sps[i] : &d->pps[i - NSPS];
            if (!k->n) continue;
            p[3] = 1;
            memcpy(p + 4, k->p, k->n);
            p += 4 + k->n;
        }
        c->thread_type = FF_THREAD_FRAME;
        c->thread_count = threads_for(d);
        c->max_pixels = MAX_PIXELS + 4096 * 64;     /* rows and columns that are cut off */
        c->has_b_frames = d->s.reorder;
    } else memcpy(c->extradata, d->setup, n);
    if (av.avcodec_open2(c, codec, NULL) < 0) { av.avcodec_free_context(&c); return 0; }
    d->ctx = c;
    return 1;
}

static void av_picture(Decoder *d, const AVFrame *f) {
    const AVPixFmtDescriptor *k = av.av_pix_fmt_desc_get(f->format);
    int64_t us = f->pts != AV_NOPTS_VALUE ? f->pts : f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : d->last + 1;
    int gray = k && k->nb_components < 3;
    d->last = us;
    if (!k || (k->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_PAL)) ||
        !((k->flags & AV_PIX_FMT_FLAG_PLANAR) || gray)) { bad_unit(d); return; }
    Out *o = picture_new(d, f->width, f->height, us);
    if (!o) { bad_unit(d); return; }
    o->matrix = matrix_of(f->colorspace, f->height);
    o->full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P || f->format == AV_PIX_FMT_YUVJ422P || f->format == AV_PIX_FMT_YUVJ444P;
    uint8_t *to = o->p;
    for (int i = 0; i < 3; i++) {
        int w = i ? (o->w + 1) / 2 : o->w, h = i ? (o->h + 1) / 2 : o->h;
        if (i && gray) { memset(to, 128, (size_t)w * (size_t)h); to += (size_t)w * (size_t)h; continue; }
        const AVComponentDescriptor *c = &k->comp[i];
        const uint8_t *src = f->data[c->plane];
        ptrdiff_t row = f->linesize[c->plane];
        int wide = c->depth > 8, cut = c->depth - 8 + c->shift;
        int sx = i ? !k->log2_chroma_w : 0, sy = i ? !k->log2_chroma_h : 0;     /* colour as fine as the light is halved */
        int sw = i && !sx ? w : o->w, sh = i && !sy ? h : o->h;
        for (int y = 0; y < h; y++, to += w) {
            const uint8_t *a = src + (y << sy) * row, *b = src + ((y << sy) + sy < sh ? (y << sy) + sy : sh - 1) * row;
            if (!wide && !sx && !sy) { memcpy(to, a, (size_t)w); continue; }
            for (int x = 0; x < w; x++) {
                int p = x << sx, q = p + sx < sw ? p + sx : sw - 1, v;
                if (wide) {
                    const uint16_t *m = (const uint16_t *)(const void *)a, *n = (const uint16_t *)(const void *)b;
                    v = (m[p] + m[q] + n[p] + n[q] + (2 << cut)) >> (2 + cut);
                } else v = (a[p] + a[q] + b[p] + b[q] + 2) >> 2;
                to[x] = (uint8_t)(v > 255 ? 255 : v);
            }
        }
    }
    deliver_picture(d, o);
}

static float sample(const AVFrame *f, int c, int i) {
    int n = f->ch_layout.nb_channels;
    switch (f->format) {
    case AV_SAMPLE_FMT_FLTP: return ((const float *)(const void *)f->extended_data[c])[i];
    case AV_SAMPLE_FMT_FLT: return ((const float *)(const void *)f->data[0])[i * n + c];
    case AV_SAMPLE_FMT_S16P: return ((const int16_t *)(const void *)f->extended_data[c])[i] / 32768.0f;
    case AV_SAMPLE_FMT_S16: return ((const int16_t *)(const void *)f->data[0])[i * n + c] / 32768.0f;
    default: return 0;
    }
}

static void av_sound(Decoder *d, const AVFrame *f) {
    int n = f->nb_samples, ch = f->ch_layout.nb_channels;
    if (n < 1 || ch < 1) return;
    float *two = calloc((size_t)n, 2 * sizeof(float));
    if (!two) return;
    for (int c = 0; c < ch; c++) {
        int id = (int)av.av_channel_layout_channel_from_index(&f->ch_layout, (unsigned)c);
        float l = ch == 1 ? 1 : id >= 0 && id < NSPEAKER ? pans[id][0] : 0, r = ch == 1 ? 1 : id >= 0 && id < NSPEAKER ? pans[id][1] : 0;
        for (int i = 0; i < n; i++) { float v = sample(f, c, i); two[2 * i] += l * v; two[2 * i + 1] += r * v; }
    }
    sound(d, two, n, f->sample_rate, f->pts != AV_NOPTS_VALUE ? f->pts : d->last);
    free(two);
    if (f->sample_rate > 0) d->last = (f->pts != AV_NOPTS_VALUE ? f->pts : d->last) + (int64_t)n * 1000000 / f->sample_rate;
}

/* The pictures that are done; `all`: those the threads are at as well, for nothing more is there to be sent. */
static void av_take(Decoder *d, int all) {
    int e, bad = 0;
    for (;;) {
        e = all && av.receive_flags ? av.receive_flags(d->ctx, d->frame, 1 /* AV_CODEC_RECEIVE_FRAME_FLAG_SYNCHRONOUS */)
                                    : av.avcodec_receive_frame(d->ctx, d->frame);
        if (e == AVERROR(EAGAIN) || e == AVERROR_EOF) break;
        /* with threads, the word of a damaged picture comes in the place of the picture, and others after it */
        if (e < 0) { bad_unit(d); if (++bad < d->ctx->thread_count) continue; break; }
        if (d->codec == H264) av_picture(d, d->frame);
        else av_sound(d, d->frame);
        av.av_frame_unref(d->frame);
    }
}

static void drain(Decoder *d) {
    if (!d->ctx) return;
    av.avcodec_send_packet(d->ctx, NULL);
    av_take(d, 0);
    av.avcodec_flush_buffers(d->ctx);
}

static void reset(Decoder *d) {
    if (d->ctx) av.avcodec_flush_buffers(d->ctx);
}

static int new_sets(Decoder *d, int sized) {
    if (!sized && d->ctx) return 1;     /* it finds them in the stream */
    drain(d);
    av.avcodec_free_context(&d->ctx);
    return open_codec(d);
}

static void decode(Decoder *d, const Unit *u, int idr) {
    (void)idr;
    if (!d->ctx) { bad_unit(d); return; }
    d->pkt->data = (uint8_t *)(uintptr_t)u->data;
    d->pkt->size = (int)u->n;
    d->pkt->pts = u->us;
    d->pkt->dts = AV_NOPTS_VALUE;
    int e = av.avcodec_send_packet(d->ctx, d->pkt);
    if (e < 0 && e != AVERROR_EOF) bad_unit(d);
    pthread_mutex_lock(&d->mu);
    int last = !d->head;
    pthread_mutex_unlock(&d->mu);
    av_take(d, last);
}

static int begin(Decoder *d) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, av_load);
    if (!av.ok || !(d->pkt = av.av_packet_alloc()) || !(d->frame = av.av_frame_alloc())) return 0;
    return d->codec == H264 || open_codec(d);
}

static void finish(Decoder *d) {
    if (!av.ok) return;
    av.avcodec_free_context(&d->ctx);
    av.av_packet_free(&d->pkt);
    av.av_frame_free(&d->frame);
}

#else

static int begin(Decoder *d) { (void)d; (void)rate_end; (void)sound; (void)deliver_picture; (void)picture_new; (void)pans; return 0; }
static int new_sets(Decoder *d, int sized) { (void)d; (void)sized; return 0; }
static void decode(Decoder *d, const Unit *u, int idr) { (void)d; (void)u; (void)idr; }
static void drain(Decoder *d) { (void)d; }
static void reset(Decoder *d) { (void)d; }
static void finish(Decoder *d) { (void)d; }

#endif

/* ---- a decoder's thread ---- */

/* the parameter sets in a run of H.264; `idr` and `key`: it holds a picture that needs none before it, or a place where
 * decoding may begin. 0 if nothing can be decoded with what it says. */
static int read_headers(Decoder *d, const uint8_t *p, size_t len, int *idr, int *key) {
    const uint8_t *end = p + len, *nal;
    size_t n;
    int changed = 0, sized = 0;
    *idr = *key = 0;
    while ((nal = next_nal(&p, end, &n))) {
        if (!n) continue;
        Bits b;
        Sps s;
        switch (nal[0] & 31) {
        case 5: *idr = *key = 1; break;
        case 6: *key |= recovery_point(nal, n); break;
        case 7:
            if (!parse_sps(nal, n, &s)) { bad_unit(d); break; }
            *key = 1;
            if (keep_nal(&d->sps[s.id], nal, n)) changed = sized = 1;
            else if (s.id != d->s.id) sized = 1;
            d->s = s;
            break;
        case 8: {
            bits_open(&b, nal, n < 16 ? n : 16);
            uint32_t id = get_ue(&b);
            if (id < NPPS && keep_nal(&d->pps[id], nal, n)) changed = 1;
            break;
        }
        }
    }
    if (sized) {
        int big = d->s.w > MAX_SIDE || d->s.h > MAX_SIDE || (int64_t)d->s.w * d->s.h > MAX_PIXELS;
        if (big != d->big) set_failed(d, big ? ST_TOO_BIG : 0);
        d->big = big;
    }
    if (d->big) return 0;
    return !(changed || sized) || new_sets(d, sized);
}

/* A unit with its parameter sets as sps_in_order() has them; NULL if they are so already. */
static Unit *in_order(const uint8_t *p, size_t len, int64_t us) {
    const uint8_t *at = p, *end = p + len, *nal;
    Unit *u = NULL;
    size_t k, done = 0;
    BitsOut o;
    while ((nal = next_nal(&at, end, &k))) {
        if (!k || (nal[0] & 31) != 7 || !sps_in_order(nal, k, &o)) continue;
        size_t before = (size_t)(nal - p) - done, used = u ? u->n : 0;
        Unit *more = realloc(u, sizeof *u + used + (len - done) + o.n + 64);
        if (!more) break;
        u = more;
        memcpy(u->data + used, p + done, before);
        memcpy(u->data + used + before, o.p, o.n);
        u->n = used + before + o.n;
        done += before + k;
    }
    if (!u) return NULL;
    memcpy(u->data + u->n, p + done, len - done);       /* there was room for it from the start */
    u->n += len - done;
    memset(u->data + u->n, 0, 64);
    u->next = NULL;
    u->us = us;
    u->end = 0;
    return u;
}

static void one_unit(Decoder *d, const Unit *u) {
    int idr = 0, key = 1;
    if (d->codec == H264) {
        int ok = read_headers(d, u->data, u->n, &idr, &key);
        if (d->big) { if (!d->failed) set_failed(d, ST_TOO_BIG); return; }
        if (!ok) { bad_unit(d); return; }
        if (!d->started && !key) return;
    }
    if (!d->started) { d->started = 1; d->from = d->last = u->us; }
    decode(d, u, idr);
}

static void start_over(Decoder *d) {
    reset(d);
    d->r.going = 0;
    d->started = 0;
}

static int full(const Decoder *d) {
    if (d->codec == AAC) return d->nready >= PIECES;
    return d->nready >= PICTURES || (d->nready >= 2 && d->ready_bytes >= PICTURE_BYTES);
}

static void *work(void *arg) {
    Decoder *d = arg;
    int ok = begin(d);
    if (ok && d->codec == H264 && d->nsetup) {
        int idr, key;
        Unit *v = d->as_sent ? in_order(d->setup, d->nsetup, 0) : NULL;
        if (!read_headers(d, v ? v->data : d->setup, v ? v->n : d->nsetup, &idr, &key) && !d->big) ok = 0;
        free(v);
    }
    if (!ok) set_failed(d, ST_FAILED);
    pthread_mutex_lock(&d->mu);
    while (!d->closing) {
        if (d->epoch != d->now) {               /* flushed */
            d->now = d->epoch;
            pthread_mutex_unlock(&d->mu);
            start_over(d);
            pthread_mutex_lock(&d->mu);
            if (!ok) d->failed = ST_FAILED;
            continue;
        }
        if (!d->head || full(d)) {
            int news = !d->head && d->working;
            if (!d->head) d->working = 0;
            if (news) {
                pthread_mutex_unlock(&d->mu);
                cb_notify();
                pthread_mutex_lock(&d->mu);
                if (d->head || d->closing || d->epoch != d->now) continue;
            }
            pthread_cond_wait(&d->more, &d->mu);
            continue;
        }
        Unit *u = d->head;
        d->head = u->next;
        if (!d->head) d->tail = NULL;
        d->queued -= u->n;
        d->units--;
        d->working = 1;
        pthread_mutex_unlock(&d->mu);
        if (u->end) {
            if (ok) { drain(d); rate_end(d); }
            start_over(d);
        } else if (ok) {
            Unit *v = d->as_sent ? in_order(u->data, u->n, u->us) : NULL;
            one_unit(d, v ? v : u);
            free(v);
        }
        free(u);
        pthread_mutex_lock(&d->mu);
    }
    pthread_mutex_unlock(&d->mu);
    finish(d);
    for (Unit *u = d->head, *next; u; u = next) { next = u->next; free(u); }
    for (int i = 0; i < d->nready; i++) out_free(d->ready[(d->first + i) % READY]);
    for (int i = 0; i < d->nspare; i++) out_free(d->spare[i]);
    for (int i = 0; i < NSPS; i++) free(d->sps[i].p);
    for (int i = 0; i < NPPS; i++) free(d->pps[i].p);
    free(d->r.bank);
    free(d->r.in);
    free(d->setup);
    pthread_cond_destroy(&d->more);
    pthread_mutex_destroy(&d->mu);
    free(d);
    __atomic_fetch_sub(&threads, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* ---- what the program calls ---- */

uint32_t decode_next_serial(void) { return serial = serial + 1 < (1u << 19) ? serial + 1 : 1; }

static Decoder *get(int32_t h) {
    uint32_t slot = (uint32_t)h & 0xFFF;
    return h > 0 && slot && slot <= MAX_DEC && decs[slot] && decs[slot]->id == h ? decs[slot] : NULL;
}

static int d_open(CbCtx *c, int32_t codec, CbSlice setup, int32_t n, int32_t *out) {
#if !defined(__APPLE__) && !defined(CB_AVCODEC)
    (void)c; (void)codec; (void)setup; (void)n; (void)out;
    return CB_E_NOTFOUND;
#endif
    if (n < 0 || (uint32_t)n > setup.n) return CB_E_BOUNDS;
    if (n > 1 << 20) return CB_E_TOOBIG;
    int as_sent = codec == H264_LIVE;
    if (as_sent) codec = H264;
    if (codec != H264 && codec != AAC) return CB_E_NOTFOUND;
    int slot = 1, aot = 0, rate = 0, channels = 0;
    if (codec == AAC && !parse_asc(setup.p, (size_t)n, &aot, &rate, &channels)) return CB_E_NOTFOUND;
    while (slot <= MAX_DEC && decs[slot]) slot++;
    if (slot > MAX_DEC || __atomic_load_n(&threads, __ATOMIC_ACQUIRE) >= 2 * MAX_DEC) return CB_E_TOOMANY;
    c->budget -= 5000;
    Decoder *d = calloc(1, sizeof *d);
    if (!d) return CB_E_NOMEM;
    d->setup = malloc((size_t)n + 1);
    if (!d->setup) { free(d); return CB_E_NOMEM; }
    memcpy(d->setup, setup.p, (size_t)n);
    d->nsetup = (size_t)n;
    d->codec = codec;
    d->as_sent = as_sent;
    d->aot = aot;
    d->rate = rate;
    d->channels = channels;
    d->s.id = -1;
    pthread_mutex_init(&d->mu, NULL);
    pthread_cond_init(&d->more, NULL);
    d->id = (int)(decode_next_serial() << 12 | (uint32_t)slot);
    pthread_t th;
    __atomic_fetch_add(&threads, 1, __ATOMIC_ACQ_REL);
    if (pthread_create(&th, NULL, work, d)) {
        __atomic_fetch_sub(&threads, 1, __ATOMIC_ACQ_REL);
        free(d->setup);
        free(d);
        return CB_E_NOMEM;
    }
    pthread_detach(th);
    decs[slot] = d;
    opened++;
    *out = d->id;
    return 0;
}

static int put(Decoder *d, const void *p, size_t n, int64_t us, int end) {
    Unit *u = malloc(sizeof *u + n + 64);       /* a decoder may read a little past the end */
    if (!u) return CB_E_NOMEM;
    u->next = NULL;
    u->us = us;
    u->n = n;
    u->end = end;
    if (n) memcpy(u->data, p, n);
    memset(u->data + n, 0, 64);
    pthread_mutex_lock(&d->mu);
    int busy = d->units >= QUEUE_UNITS || d->queued + n > QUEUE_BYTES;
    if (!busy) {
        if (d->tail) d->tail->next = u;
        else d->head = u;
        d->tail = u;
        d->queued += n;
        d->units++;
        d->taken += n;
        pthread_cond_signal(&d->more);
    }
    pthread_mutex_unlock(&d->mu);
    if (busy) free(u);
    return busy ? CB_E_BUSY : 0;
}

static int d_send(CbCtx *c, int32_t h, CbSlice data, int32_t at, int32_t n, int64_t us) {
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    if (at < 0 || n < 0 || (int64_t)at + n > (int64_t)data.n) return CB_E_BOUNDS;
    if (n > UNIT_BYTES) return CB_E_TOOBIG;
    c->budget -= n / 64 + 10;
    return n ? put(d, (const uint8_t *)data.p + at, (size_t)n, us, 0) : 0;
}

static int d_end(CbCtx *c, int32_t h) {
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    c->budget -= 10;
    return put(d, NULL, 0, 0, 1);
}

/* callers hold mu */
static void take(Decoder *d) {
    Out *o = d->ready[d->first];
    d->first = (d->first + 1) % READY;
    d->nready--;
    d->ready_bytes -= o->cap;
    out_done(d, o);
}

static int d_flush(CbCtx *c, int32_t h) {
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    c->budget -= 100;
    pthread_mutex_lock(&d->mu);
    d->epoch++;
    Unit *old = d->head;
    d->head = d->tail = NULL;
    d->queued = 0;
    d->units = 0;
    d->errors = 0;
    if (d->failed == ST_TOO_BIG) d->failed = 0;
    while (d->nready) take(d);
    pthread_cond_signal(&d->more);
    pthread_mutex_unlock(&d->mu);
    for (Unit *next; old; old = next) { next = old->next; free(old); }
    return 0;
}

static int32_t d_state(CbCtx *c, int32_t h) {
    (void)c;
    Decoder *d = get(h);
    if (!d) return 0;
    pthread_mutex_lock(&d->mu);
    int s = d->failed ? d->failed : d->head || d->working || d->epoch != d->now ? ST_BUSY : ST_IDLE;
    pthread_mutex_unlock(&d->mu);
    return s;
}

static int32_t d_errors(CbCtx *c, int32_t h) {
    (void)c;
    Decoder *d = get(h);
    if (!d) return 0;
    pthread_mutex_lock(&d->mu);
    int n = d->errors;
    pthread_mutex_unlock(&d->mu);
    return n;
}

static int32_t d_queued(CbCtx *c, int32_t h) {
    (void)c;
    Decoder *d = get(h);
    if (!d) return 0;
    pthread_mutex_lock(&d->mu);
    size_t n = d->queued;
    pthread_mutex_unlock(&d->mu);
    return (int32_t)n;
}

static int32_t d_ready(CbCtx *c, int32_t h) {
    (void)c;
    Decoder *d = get(h);
    if (!d) return 0;
    pthread_mutex_lock(&d->mu);
    int n = d->nready;
    pthread_mutex_unlock(&d->mu);
    return n;
}

/* The i-th that waits. Only the game thread takes them away, so it stays where it is once the lock is let go. */
static Out *waiting(Decoder *d, int32_t i) {
    pthread_mutex_lock(&d->mu);
    Out *o = i >= 0 && i < d->nready ? d->ready[(d->first + i) % READY] : NULL;
    pthread_mutex_unlock(&d->mu);
    return o;
}

static int d_time(CbCtx *c, int32_t h, int32_t i, int64_t *out) {
    (void)c;
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    Out *o = waiting(d, i);
    if (!o) return CB_E_BOUNDS;
    *out = o->us + (int64_t)o->at * 1000000 / SOUND_RATE;
    return 0;
}

static int d_picture(CbCtx *c, int32_t h, CbSlice dst) {
    (void)c;
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    Out *o = d->codec == H264 ? waiting(d, 0) : NULL;
    if (!o) return CB_E_BOUNDS;
    int32_t v[4] = { o->w, o->h, o->matrix, o->full };
    for (uint32_t i = 0; i < 4 && i < dst.n; i++) ((int32_t *)dst.p)[i] = v[i];
    return 0;
}

static int d_read(CbCtx *c, int32_t h, int32_t plane, CbSlice dst, int32_t *out) {
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    Out *o = d->codec == H264 ? waiting(d, 0) : NULL;
    if (!o || plane < 0 || plane > 2) return CB_E_BOUNDS;
    size_t y = (size_t)o->w * (size_t)o->h, uv = (size_t)((o->w + 1) / 2) * (size_t)((o->h + 1) / 2), n = plane ? uv : y;
    if (dst.n < n) return CB_E_TOOBIG;
    memcpy(dst.p, o->p + (plane ? y + (size_t)(plane - 1) * uv : 0), n);
    c->budget -= (int64_t)n / 64 + 10;
    *out = (int32_t)n;
    return 0;
}

static int d_sound(CbCtx *c, int32_t h, CbSlice dst, int32_t *out) {
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    float *to = dst.p;
    int room = (int)(dst.n / 2), n = 0;
    int64_t next = 0;
    while (d->codec == AAC && n < room) {
        Out *o = waiting(d, 0);
        if (!o) break;
        int64_t us = o->us + (int64_t)o->at * 1000000 / SOUND_RATE;
        if (n && (us - next > 10000 || next - us > 10000)) break;       /* it does not follow on */
        int k = o->frames - o->at < room - n ? o->frames - o->at : room - n;
        memcpy(to + 2 * n, (float *)(void *)o->p + 2 * o->at, sizeof(float) * 2 * (size_t)k);
        n += k;
        o->at += k;
        next = us + (int64_t)k * 1000000 / SOUND_RATE;
        if (o->at == o->frames) {
            pthread_mutex_lock(&d->mu);
            take(d);
            pthread_cond_signal(&d->more);
            pthread_mutex_unlock(&d->mu);
        }
    }
    if ((uint32_t)n * 2 < dst.n) memset(to + 2 * n, 0, sizeof(float) * (dst.n - (uint32_t)n * 2));
    c->budget -= dst.n / 64 + 10;
    *out = n;
    return 0;
}

static int d_drop(CbCtx *c, int32_t h, int32_t n) {
    Decoder *d = get(h);
    if (!d) return CB_E_BADHANDLE;
    c->budget -= 10;
    pthread_mutex_lock(&d->mu);
    for (; n > 0 && d->nready; n--) take(d);
    pthread_cond_signal(&d->more);
    pthread_mutex_unlock(&d->mu);
    return 0;
}

/* the thread frees it all, once it is done with what it is at */
static void let_go(int slot) {
    Decoder *d = decs[slot];
    decs[slot] = NULL;
    pthread_mutex_lock(&d->mu);
    d->closing = 1;
    pthread_cond_signal(&d->more);
    pthread_mutex_unlock(&d->mu);
}

static int d_close(CbCtx *c, int32_t h) {
    if (!get(h)) return CB_E_BADHANDLE;
    c->budget -= 100;
    let_go(h & 0xFFF);
    return 0;
}

int decode_live(void) {
    int n = 0;
    for (int i = 1; i <= MAX_DEC; i++) n += decs[i] != NULL;
    return n;
}

/* the numbering of handles carries over a holder upgrade */
uint32_t decode_serial(uint32_t set) {
    if (set && set < (1u << 19)) serial = set;
    return serial;
}

void decode_stats(Buf *b) {
#if defined(_WIN32) && !defined(CB_AVCODEC)
    buf_puts(b, "decoders: H.264 and AAC unavailable in this build\n");
    return;
#endif
    buf_printf(b, "decoders: %d open, %llu opened in all\n", decode_live(), (unsigned long long)opened);
    for (int i = 1; i <= MAX_DEC; i++) {
        Decoder *d = decs[i];
        if (!d) continue;
        int state = d_state(NULL, d->id);
        pthread_mutex_lock(&d->mu);
        if (d->codec == H264) buf_printf(b, "  %d: H.264 %dx%d%s", d->id, d->w, d->h, d->hardware ? ", in hardware" : "");
        else buf_printf(b, "  %d: AAC %d Hz, %d channels", d->id, d->rate, d->channels);
        buf_printf(b, ", %s; %llu KB sent, %zu KB of it waiting; %llu %s made, %d waiting; %d errors\n",
                   state == ST_BUSY ? "busy" : state == ST_IDLE ? "idle" : state == ST_TOO_BIG ? "pictures too big" : "failed",
                   (unsigned long long)(d->taken / 1024), d->queued / 1024, (unsigned long long)d->made, d->codec == H264 ? "pictures" : "pieces", d->nready, d->errors);
        pthread_mutex_unlock(&d->mu);
    }
}

void decode_restart(void) {
    for (int i = 1; i <= MAX_DEC; i++)
        if (decs[i]) let_go(i);
}

/* The process is about to end: the libraries must not be taken away under a thread that is in them. */
void decode_shutdown(void) {
    decode_restart();
    for (int i = 0; i < 1000 && __atomic_load_n(&threads, __ATOMIC_ACQUIRE); i++)
        nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
}

void decode_fill_host(CbHost *h) {
    h->decoder_open = d_open;
    h->decoder_send = d_send;
    h->decoder_end = d_end;
    h->decoder_flush = d_flush;
    h->decoder_state = d_state;
    h->decoder_errors = d_errors;
    h->decoder_queued = d_queued;
    h->decoder_ready = d_ready;
    h->decoder_time = d_time;
    h->decoder_picture = d_picture;
    h->decoder_read = d_read;
    h->decoder_sound = d_sound;
    h->decoder_drop = d_drop;
    h->decoder_close = d_close;
}
