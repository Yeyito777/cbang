/* opus.c: Opus, the sound of calls, a packet at a time.
 *
 * Unlike the decoders of decode.c this works at once, on the thread that
 * calls: a packet takes tens of microseconds, and in a conversation waiting for
 * another thread would be the longer part. libopus does it, loaded when first
 * used, and on a Mac without it AudioToolbox. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#endif

#define MAX_OPUS 64
#define RATE 48000
#define STEP 120                /* the shortest packet, 2.5 ms; every length is a multiple of it */
#define LONGEST 5760            /* 120 ms */
#define FRAMES 960              /* what is encoded at a time, 20 ms */
#define PACKET 1276             /* no packet of that length is larger */

enum { VOICE = 1, MUSIC = 2 };

typedef struct {
    int32_t id;                 /* 0: free */
    int channels;               /* of an encoder; 0: a decoder */
    void *codec;
#ifdef __APPLE__
    struct Ear *ear;            /* of AudioToolbox's decoders */
#endif
} Opus;
static Opus all[MAX_OPUS + 1];  /* game thread only */

/* How many frames a packet holds (its first bytes say so), or 0 if it cannot be one. */
static int packet_frames(const uint8_t *p, int32_t n) {
    if (n < 1) return 0;
    int kind = p[0] >> 3, size, count = 1;
    if (kind >= 16) size = STEP << (kind & 3);
    else if (kind >= 12) size = kind & 1 ? 960 : 480;
    else size = (kind & 3) == 3 ? 2880 : 480 << (kind & 3);
    if ((p[0] & 3) == 3) {
        if (n < 2) return 0;
        count = p[1] & 63;
    } else if (p[0] & 3) count = 2;
    return size * count <= LONGEST ? size * count : 0;
}

/* ---- the codecs ----
 *
 * open     a decoder, or an encoder if it has channels; an error if there is none
 * decode   `n` bytes (0: a lost packet) into exactly `frames` stereo frames; 0 if they are damaged
 * encode   FRAMES frames into at most PACKET bytes; how many, 0 if it failed */
typedef struct {
    int (*open)(Opus *, int kind);
    int (*bitrate)(Opus *, int32_t bits);
    int (*decode)(Opus *, const uint8_t *p, int32_t n, float *dst, int frames);
    int (*encode)(Opus *, const float *src, uint8_t *dst);
    void (*reset)(Opus *);
    void (*close)(Opus *);
} Codec;

/* What is used of libopus, whose interface has not changed since 2012. Declared here, so a cbang built
 * where its headers are missing has Opus too. */
static struct {
    void *(*opus_decoder_create)(int32_t rate, int channels, int *error);
    int (*opus_decode_float)(void *, const unsigned char *data, int32_t n, float *dst, int frames, int fec);
    int (*opus_decoder_ctl)(void *, int request, ...);
    void (*opus_decoder_destroy)(void *);
    void *(*opus_encoder_create)(int32_t rate, int channels, int application, int *error);
    int32_t (*opus_encode_float)(void *, const float *src, int frames, unsigned char *dst, int32_t max);
    int (*opus_encoder_ctl)(void *, int request, ...);
    void (*opus_encoder_destroy)(void *);
} lib;

static int lib_load(void) {
    static int tried, ok;
    if (tried) return ok;
    tried = 1;
#ifdef __APPLE__
    const char *want = getenv("CBANG_OPUS");            /* "system": AudioToolbox all the same, for the tests */
    if (want && !strcmp(want, "system")) return 0;
    void *so = dlopen("/opt/homebrew/lib/libopus.0.dylib", RTLD_NOW | RTLD_LOCAL);
    if (!so) so = dlopen("/usr/local/lib/libopus.0.dylib", RTLD_NOW | RTLD_LOCAL);
#elif defined(_WIN32)
    /* The optional codec goes beside cbang.exe. Never look in a game's working directory. */
    HMODULE so = LoadLibraryExW(L"libopus-0.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
    void *so = dlopen("libopus.so.0", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!so) return 0;
#ifdef _WIN32
#define GET(f) if (!(lib.f = (__typeof__(lib.f))(void *)GetProcAddress(so, #f))) { FreeLibrary(so); return 0; }
#else
#define GET(f) if (!(lib.f = (__typeof__(lib.f))dlsym(so, #f))) return 0
#endif
    GET(opus_decoder_create); GET(opus_decode_float); GET(opus_decoder_ctl); GET(opus_decoder_destroy);
    GET(opus_encoder_create); GET(opus_encode_float); GET(opus_encoder_ctl); GET(opus_encoder_destroy);
#undef GET
    return ok = 1;
}

enum {
    SET_BITRATE = 4002, SET_BANDWIDTH = 4008, SET_COMPLEXITY = 4010, SET_VBR_CONSTRAINT = 4020, SET_SIGNAL = 4024, RESET = 4028,
    FULLBAND = 1105, FOR_VOICE = 2048, FOR_SOUND = 2049, SIGNAL_VOICE = 3001, SIGNAL_MUSIC = 3002
};

static int lib_open(Opus *o, int kind) {
    int e = 0;
    o->codec = o->channels ? lib.opus_encoder_create(RATE, o->channels, kind == VOICE ? FOR_VOICE : FOR_SOUND, &e) : lib.opus_decoder_create(RATE, 2, &e);
    if (!o->codec) return CB_E_NOMEM;
    if (o->channels) {          /* the rest is as a new one has it: it varies the rate, sends silence too, and nothing twice */
        lib.opus_encoder_ctl(o->codec, SET_COMPLEXITY, 10);
        lib.opus_encoder_ctl(o->codec, SET_VBR_CONSTRAINT, 0);
        lib.opus_encoder_ctl(o->codec, SET_BANDWIDTH, FULLBAND);
        lib.opus_encoder_ctl(o->codec, SET_SIGNAL, kind == VOICE ? SIGNAL_VOICE : SIGNAL_MUSIC);
    }
    return 0;
}

static int lib_bitrate(Opus *o, int32_t bits) { return !lib.opus_encoder_ctl(o->codec, SET_BITRATE, bits); }

static int lib_decode(Opus *o, const uint8_t *p, int32_t n, float *dst, int frames) {
    return lib.opus_decode_float(o->codec, n ? p : NULL, n, dst, frames, 0) == frames;
}

static int lib_encode(Opus *o, const float *src, uint8_t *dst) {
    int n = lib.opus_encode_float(o->codec, src, FRAMES, dst, PACKET);
    return n > 0 ? n : 0;
}

static void lib_reset(Opus *o) {
    if (o->channels) lib.opus_encoder_ctl(o->codec, RESET);
    else lib.opus_decoder_ctl(o->codec, RESET);
}

static void lib_close(Opus *o) {
    if (o->channels) lib.opus_encoder_destroy(o->codec);
    else lib.opus_decoder_destroy(o->codec);
}

static const Codec libopus = { lib_open, lib_bitrate, lib_decode, lib_encode, lib_reset, lib_close };

#ifdef __APPLE__

typedef struct { const void *p; UInt32 bytes, packets, channels; int given; AudioStreamPacketDescription desc; } Feed;

static OSStatus feed(AudioConverterRef c, UInt32 *packets, AudioBufferList *list, AudioStreamPacketDescription **desc, void *arg) {
    (void)c;
    Feed *f = arg;
    if (f->given) { *packets = 0; return 'more'; }
    f->given = 1;
    *packets = f->packets;
    list->mBuffers[0] = (AudioBuffer){ f->channels, f->bytes, (void *)(uintptr_t)f->p };
    if (desc) *desc = &f->desc;
    return 0;
}

/* ---- what AudioToolbox does not do ----
 *
 * It is silent for a lost packet, which is heard as chopping. So here the sound goes on as it was: its
 * last period again and again, softer after 60 ms and gone after 120. What comes then is blended in: it
 * leans on what the decoder heard last, which does not fit, and would be too soft for some milliseconds.
 * And of a new decoder's sound it leaves out the first 2.5 ms, in which it would begin softly. */
#define LONG 960                /* the longest period, 20 ms */
#define PAST (2 * LONG)
#define BLEND 480               /* 10 ms */
#define RISE 240
#define HOLD 2880
#define FADE 2880

typedef struct Ear {
    float past[PAST * 2];       /* the last that was heard */
    float wave[LONG * 2];       /* the period that is repeated */
    float step[2];              /* from the last sample to where the wave begins */
    int period, missing;        /* missing: frames made up since the last packet */
    int risen;                  /* frames since a new decoder's sound began, up to RISE */
    int heard;
} Ear;

static void remember(Ear *e, const float *src, int frames) {
    int n = frames < PAST ? frames : PAST;
    memmove(e->past, e->past + n * 2, sizeof(float) * 2 * (size_t)(PAST - n));
    memcpy(e->past + (PAST - n) * 2, src + (frames - n) * 2, sizeof(float) * 2 * (size_t)n);
    e->heard = 1;
}

/* How alike the last `n` pairs of s are to those `lag` before them, up to 1. */
static double alike(const float *s, int len, int n, int lag) {
    double ab = 0, aa = 1e-9, bb = 1e-9;
    for (int i = (len - n) * 2; i < len * 2; i++) {
        double a = s[i], b = s[i - lag * 2];
        ab += a * b; aa += a * a; bb += b * b;
    }
    return ab / sqrt(aa * bb);
}

static int find_period(const Ear *e) {
    float few[PAST / 4 * 2];    /* every four together: first about where, then exactly */
    for (int i = 0; i < PAST / 4; i++)
        for (int c = 0; c < 2; c++) few[i * 2 + c] = e->past[i * 8 + c] + e->past[i * 8 + 2 + c] + e->past[i * 8 + 4 + c] + e->past[i * 8 + 6 + c];
    int near = LONG / 4, best = LONG;
    double most = 0.5;          /* less is noise, in which a short period would be heard as a tone */
    for (int lag = STEP / 4; lag <= LONG / 4; lag++) {
        double q = alike(few, PAST / 4, LONG / 4, lag);
        if (q > most) { most = q; near = lag; }
    }
    if (most == 0.5) return LONG;
    most = -1;
    for (int lag = near * 4 - 4; lag <= near * 4 + 4; lag++) {
        if (lag < STEP || lag > LONG) continue;
        double q = alike(e->past, PAST, LONG, lag);
        if (q > most) { most = q; best = lag; }
    }
    return best;
}

/* The next of what is made up; onto: blended into what is there. */
static void make_up(Ear *e, float *dst, int frames, int onto) {
    if (!e->missing) {
        int n = e->period = find_period(e), join = n / 4;
        const float *last = e->past + (PAST - n) * 2;
        memcpy(e->wave, last, sizeof(float) * 2 * (size_t)n);
        for (int i = 0; i < join * 2; i++) {            /* its end leads to its beginning */
            float w = (float)(i / 2 + 1) / (float)join;
            int at = (n - join) * 2 + i;
            e->wave[at] += (last[at - n * 2] - last[at]) * w;
        }
        for (int c = 0; c < 2; c++) e->step[c] = e->past[(PAST - 1) * 2 + c] - last[c - 2];
    }
    for (int i = 0; i < frames; i++) {
        int k = e->missing + i;
        float loud = k < HOLD ? 1 : k < HOLD + FADE ? 1 - (float)(k - HOLD) / FADE : 0, w = onto ? 1 - (float)(i + 1) / (float)frames : 1;
        for (int c = 0; c < 2; c++) {
            float v = e->wave[k % e->period * 2 + c] * loud;
            if (k < STEP) v += e->step[c] * (1 - (float)(k + 1) / STEP);
            dst[i * 2 + c] = v * w + (onto ? dst[i * 2 + c] * (1 - w) : 0);
        }
    }
}

static int at_open(Opus *o, int kind) {
    (void)kind;                 /* it finds that out by listening */
    UInt32 ch = o->channels ? (UInt32)o->channels : 2;
    AudioStreamBasicDescription packets = { .mSampleRate = RATE, .mFormatID = kAudioFormatOpus, .mFramesPerPacket = o->channels ? FRAMES : 0, .mChannelsPerFrame = ch };
    AudioStreamBasicDescription plain = { .mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
                                          .mBytesPerPacket = 4 * ch, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * ch, .mChannelsPerFrame = ch, .mBitsPerChannel = 32 };
    AudioConverterRef made;
    if (o->channels ? AudioConverterNew(&plain, &packets, &made) : AudioConverterNew(&packets, &plain, &made)) return CB_E_NOTFOUND;
    if (!o->channels && !(o->ear = calloc(1, sizeof(Ear)))) { AudioConverterDispose(made); return CB_E_NOMEM; }
    o->codec = made;
    if (o->channels) {
        UInt32 vary = kAudioCodecBitRateControlMode_Variable, best = kAudioConverterQuality_Max;
        AudioConverterSetProperty(o->codec, kAudioCodecPropertyBitRateControlMode, sizeof vary, &vary);
        AudioConverterSetProperty(o->codec, kAudioConverterCodecQuality, sizeof best, &best);
    }
    return 0;
}

static int at_bitrate(Opus *o, int32_t bits) {
    UInt32 v = (UInt32)bits;    /* it takes the nearest of those it knows */
    return !AudioConverterSetProperty(o->codec, kAudioConverterEncodeBitRate, sizeof v, &v);
}

static int at_decode(Opus *o, const uint8_t *p, int32_t n, float *dst, int frames) {
    Ear *ear = o->ear;
    if (!n) {
        if (!ear->heard) { memset(dst, 0, sizeof(float) * 2 * (size_t)frames); return 1; }
        make_up(ear, dst, frames, 0);
        ear->missing = ear->missing + frames < HOLD + FADE ? ear->missing + frames : HOLD + FADE;
        remember(ear, dst, frames);
        return 1;
    }
    Feed f = { p, (UInt32)n, 1, 2, 0, { 0, (UInt32)frames, (UInt32)n } };
    UInt32 got = (UInt32)frames;
    AudioBufferList list = { 1, { { 2, got * 8, dst } } };
    OSStatus e = AudioConverterFillComplexBuffer(o->codec, feed, &f, &got, &list, NULL);
    if (e && e != 'more') return 0;
    int from = 0;
    if (got == (UInt32)frames - STEP) {                 /* the first of a new decoder */
        memmove(dst + 2 * STEP, dst, got * 8);
        memset(dst, 0, STEP * 8);
        got = (UInt32)frames;
        from = STEP;
        ear->risen = 0;
    }
    if (got != (UInt32)frames) return 0;
    for (int i = from; i < frames && ear->risen < RISE; i++) {
        float w = (float)++ear->risen / RISE;
        dst[i * 2] *= w;
        dst[i * 2 + 1] *= w;
    }
    if (ear->missing) make_up(ear, dst, frames < BLEND ? frames : BLEND, 1);
    ear->missing = 0;
    remember(ear, dst, frames);
    return 1;
}

static int at_encode(Opus *o, const float *src, uint8_t *dst) {
    Feed f = { src, (UInt32)(FRAMES * 4 * o->channels), FRAMES, (UInt32)o->channels, 0, { 0 } };
    UInt32 one = 1;
    AudioBufferList list = { 1, { { (UInt32)o->channels, PACKET, dst } } };
    AudioStreamPacketDescription desc = { 0 };
    OSStatus e = AudioConverterFillComplexBuffer(o->codec, feed, &f, &one, &list, &desc);
    return (e && e != 'more') || one != 1 ? 0 : (int)desc.mDataByteSize;
}

static void at_reset(Opus *o) {
    AudioConverterReset(o->codec);
    if (o->ear) *o->ear = (Ear){ .risen = RISE };
}

static void at_close(Opus *o) {
    AudioConverterDispose(o->codec);
    free(o->ear);
}

static const Codec toolbox = { at_open, at_bitrate, at_decode, at_encode, at_reset, at_close };
#endif

/* the same for as long as the process runs */
static const Codec *codec(void) {
    if (lib_load()) return &libopus;
#ifdef __APPLE__
    return &toolbox;
#else
    return NULL;
#endif
}

/* ---- what the program calls ---- */

static Opus *get(int32_t h) {
    uint32_t slot = (uint32_t)h & 0xFFF;
    return h > 0 && slot && slot <= MAX_OPUS && all[slot].id == h ? &all[slot] : NULL;
}
static Opus *decoder(int32_t h) { Opus *o = get(h); return o && !o->channels ? o : NULL; }
static Opus *encoder(int32_t h) { Opus *o = get(h); return o && o->channels ? o : NULL; }

static int open_one(CbCtx *c, int channels, int kind, int32_t *out) {
    int slot = 1;
    while (slot <= MAX_OPUS && all[slot].id) slot++;
    if (slot > MAX_OPUS) return CB_E_TOOMANY;
    c->budget -= 20000;
    if (!codec()) return CB_E_NOTFOUND;
    Opus o = { .channels = channels };
    int e = codec()->open(&o, kind);
    if (e) return e;
    o.id = (int32_t)(decode_next_serial() << 12 | (uint32_t)slot);
    all[slot] = o;
    *out = o.id;
    return 0;
}

static void close_one(Opus *o) {
    codec()->close(o);
    *o = (Opus){ 0 };
}

static int o_decoder(CbCtx *c, int32_t *out) { return open_one(c, 0, 0, out); }

static int o_bitrate(CbCtx *c, int32_t h, int32_t bits) {
    Opus *o = encoder(h);
    if (!o) return CB_E_BADHANDLE;
    c->budget -= 100;
    return codec()->bitrate(o, bits < 6000 ? 6000 : bits > 510000 ? 510000 : bits) ? 0 : CB_E_IO;
}

static int o_encoder(CbCtx *c, int32_t channels, int32_t kind, int32_t bits, int32_t *out) {
    if (channels < 1 || channels > 2 || (kind != VOICE && kind != MUSIC)) return CB_E_BOUNDS;
    int e = open_one(c, channels, kind, out);
    return e ? e : o_bitrate(c, *out, bits);
}

static int decode_into(CbCtx *c, Opus *o, const uint8_t *p, int32_t n, CbSlice dst, int frames, int32_t *out) {
    if (dst.n < (uint32_t)frames * 2) return CB_E_TOOBIG;
    c->budget -= frames * 20;
    if (!codec()->decode(o, p, n, dst.p, frames)) { memset(dst.p, 0, sizeof(float) * 2 * (size_t)frames); return CB_E_IO; }
    *out = frames;
    return 0;
}

static int o_decode(CbCtx *c, int32_t h, CbSlice data, int32_t at, int32_t n, CbSlice dst, int32_t *out) {
    Opus *o = decoder(h);
    if (!o) return CB_E_BADHANDLE;
    if (at < 0 || n < 0 || (int64_t)at + n > (int64_t)data.n) return CB_E_BOUNDS;
    const uint8_t *p = (const uint8_t *)data.p + at;
    int frames = packet_frames(p, n);
    return frames ? decode_into(c, o, p, n, dst, frames, out) : CB_E_IO;
}

static int o_lost(CbCtx *c, int32_t h, int32_t frames, CbSlice dst, int32_t *out) {
    Opus *o = decoder(h);
    if (!o) return CB_E_BADHANDLE;
    if (frames < STEP || frames > LONGEST || frames % STEP) return CB_E_BOUNDS;
    return decode_into(c, o, (const uint8_t *)"", 0, dst, frames, out);
}

static int o_encode(CbCtx *c, int32_t h, CbSlice samples, CbSlice dst, int32_t *out) {
    Opus *o = encoder(h);
    if (!o) return CB_E_BADHANDLE;
    uint32_t n = (uint32_t)(FRAMES * o->channels);
    if (samples.n < n) return CB_E_BOUNDS;
    if (dst.n < PACKET) return CB_E_TOOBIG;
    c->budget -= 100000;
    float src[FRAMES * 2];
    for (uint32_t i = 0; i < n; i++) {
        float v = ((const float *)samples.p)[i];
        src[i] = v > 1 ? 1 : v < -1 ? -1 : v == v ? v : 0;
    }
    int got = codec()->encode(o, src, dst.p);
    if (!got) return CB_E_IO;
    *out = got;
    return 0;
}

static int o_reset(CbCtx *c, int32_t h) {
    Opus *o = get(h);
    if (!o) return CB_E_BADHANDLE;
    c->budget -= 1000;
    codec()->reset(o);
    return 0;
}

static int o_close(CbCtx *c, int32_t h) {
    Opus *o = get(h);
    if (!o) return CB_E_BADHANDLE;
    c->budget -= 100;
    close_one(o);
    return 0;
}

static int count(int encoders) {
    int n = 0;
    for (int i = 1; i <= MAX_OPUS; i++) n += all[i].id && !all[i].channels == !encoders;
    return n;
}
int opus_live(void) { return count(0) + count(1); }

void opus_stats(Buf *b) {
    if (opus_live()) buf_printf(b, "opus: %d decoders, %d encoders, %s\n", count(0), count(1), codec() == &libopus ? "libopus" : "the system's");
}

void opus_restart(void) {
    for (int i = 1; i <= MAX_OPUS; i++)
        if (all[i].id) close_one(&all[i]);
}

void opus_fill_host(CbHost *h) {
    h->opus_decoder = o_decoder;
    h->opus_decode = o_decode;
    h->opus_lost = o_lost;
    h->opus_encoder = o_encoder;
    h->opus_encode = o_encode;
    h->opus_bitrate = o_bitrate;
    h->opus_reset = o_reset;
    h->opus_close = o_close;
}
