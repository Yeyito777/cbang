/* opus.c: Opus, the sound of calls, a packet at a time.
 *
 * Unlike the decoders of decode.c this works at once, on the thread that
 * calls: a packet takes tens of microseconds, and in a conversation waiting for
 * another thread would be the longer part. Linux does it with libopus, loaded
 * when first used, macOS with AudioToolbox. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#else
#include <dlfcn.h>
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
#ifdef __APPLE__
    AudioConverterRef codec;
#else
    void *codec;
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

/* ---- the systems' codecs ----
 *
 * codec_open    a decoder, or an encoder if it has channels; an error if there is none
 * codec_decode  `n` bytes (0: a lost packet) into exactly `frames` stereo frames; 0 if they are damaged
 * codec_encode  FRAMES frames into at most PACKET bytes; how many, 0 if it failed */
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

static int codec_open(Opus *o, int kind) {
    (void)kind;                 /* it finds that out by listening */
    UInt32 ch = o->channels ? (UInt32)o->channels : 2;
    AudioStreamBasicDescription packets = { .mSampleRate = RATE, .mFormatID = kAudioFormatOpus, .mFramesPerPacket = o->channels ? FRAMES : 0, .mChannelsPerFrame = ch };
    AudioStreamBasicDescription plain = { .mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
                                          .mBytesPerPacket = 4 * ch, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * ch, .mChannelsPerFrame = ch, .mBitsPerChannel = 32 };
    if (o->channels ? AudioConverterNew(&plain, &packets, &o->codec) : AudioConverterNew(&packets, &plain, &o->codec)) return CB_E_NOTFOUND;
    if (o->channels) {
        UInt32 vary = kAudioCodecBitRateControlMode_Variable, best = kAudioConverterQuality_Max;
        AudioConverterSetProperty(o->codec, kAudioCodecPropertyBitRateControlMode, sizeof vary, &vary);
        AudioConverterSetProperty(o->codec, kAudioConverterCodecQuality, sizeof best, &best);
    }
    return 0;
}

static int codec_bitrate(Opus *o, int32_t bits) {
    UInt32 v = (UInt32)bits;    /* it takes the nearest of those it knows */
    return !AudioConverterSetProperty(o->codec, kAudioConverterEncodeBitRate, sizeof v, &v);
}

static int codec_decode(Opus *o, const uint8_t *p, int32_t n, float *dst, int frames) {
    Feed f = { p, (UInt32)n, 1, 2, 0, { 0, (UInt32)frames, (UInt32)n } };
    UInt32 got = (UInt32)frames;
    AudioBufferList list = { 1, { { 2, got * 8, dst } } };
    OSStatus e = AudioConverterFillComplexBuffer(o->codec, feed, &f, &got, &list, NULL);
    if (e && e != 'more') return 0;
    /* a new decoder keeps the first 2.5 ms to itself */
    if (got == (UInt32)frames - STEP) {
        memmove(dst + 2 * STEP, dst, got * 8);
        memset(dst, 0, STEP * 8);
        got = (UInt32)frames;
    }
    return got == (UInt32)frames;
}

static int codec_encode(Opus *o, const float *src, uint8_t *dst) {
    Feed f = { src, (UInt32)(FRAMES * 4 * o->channels), FRAMES, (UInt32)o->channels, 0, { 0 } };
    UInt32 one = 1;
    AudioBufferList list = { 1, { { (UInt32)o->channels, PACKET, dst } } };
    AudioStreamPacketDescription desc = { 0 };
    OSStatus e = AudioConverterFillComplexBuffer(o->codec, feed, &f, &one, &list, &desc);
    return (e && e != 'more') || one != 1 ? 0 : (int)desc.mDataByteSize;
}

static void codec_reset(Opus *o) { AudioConverterReset(o->codec); }
static void codec_close(Opus *o) { AudioConverterDispose(o->codec); }

#else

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
    void *so = dlopen("libopus.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!so) return 0;
#define GET(f) if (!(lib.f = (__typeof__(lib.f))dlsym(so, #f))) return 0
    GET(opus_decoder_create); GET(opus_decode_float); GET(opus_decoder_ctl); GET(opus_decoder_destroy);
    GET(opus_encoder_create); GET(opus_encode_float); GET(opus_encoder_ctl); GET(opus_encoder_destroy);
#undef GET
    return ok = 1;
}

enum {
    SET_BITRATE = 4002, SET_BANDWIDTH = 4008, SET_COMPLEXITY = 4010, SET_VBR_CONSTRAINT = 4020, SET_SIGNAL = 4024, RESET = 4028,
    FULLBAND = 1105, FOR_VOICE = 2048, FOR_SOUND = 2049, SIGNAL_VOICE = 3001, SIGNAL_MUSIC = 3002
};

static int codec_open(Opus *o, int kind) {
    int e = 0;
    if (!lib_load()) return CB_E_NOTFOUND;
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

static int codec_bitrate(Opus *o, int32_t bits) { return !lib.opus_encoder_ctl(o->codec, SET_BITRATE, bits); }

static int codec_decode(Opus *o, const uint8_t *p, int32_t n, float *dst, int frames) {
    return lib.opus_decode_float(o->codec, n ? p : NULL, n, dst, frames, 0) == frames;
}

static int codec_encode(Opus *o, const float *src, uint8_t *dst) {
    int n = lib.opus_encode_float(o->codec, src, FRAMES, dst, PACKET);
    return n > 0 ? n : 0;
}

static void codec_reset(Opus *o) {
    if (o->channels) lib.opus_encoder_ctl(o->codec, RESET);
    else lib.opus_decoder_ctl(o->codec, RESET);
}

static void codec_close(Opus *o) {
    if (o->channels) lib.opus_encoder_destroy(o->codec);
    else lib.opus_decoder_destroy(o->codec);
}

#endif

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
    Opus o = { .channels = channels };
    int e = codec_open(&o, kind);
    if (e) return e;
    o.id = (int32_t)(decode_next_serial() << 12 | (uint32_t)slot);
    all[slot] = o;
    *out = o.id;
    return 0;
}

static void close_one(Opus *o) {
    codec_close(o);
    *o = (Opus){ 0 };
}

static int o_decoder(CbCtx *c, int32_t *out) { return open_one(c, 0, 0, out); }

static int o_bitrate(CbCtx *c, int32_t h, int32_t bits) {
    Opus *o = encoder(h);
    if (!o) return CB_E_BADHANDLE;
    c->budget -= 100;
    return codec_bitrate(o, bits < 6000 ? 6000 : bits > 510000 ? 510000 : bits) ? 0 : CB_E_IO;
}

static int o_encoder(CbCtx *c, int32_t channels, int32_t kind, int32_t bits, int32_t *out) {
    if (channels < 1 || channels > 2 || (kind != VOICE && kind != MUSIC)) return CB_E_BOUNDS;
    int e = open_one(c, channels, kind, out);
    return e ? e : o_bitrate(c, *out, bits);
}

static int decode_into(CbCtx *c, Opus *o, const uint8_t *p, int32_t n, CbSlice dst, int frames, int32_t *out) {
    if (dst.n < (uint32_t)frames * 2) return CB_E_TOOBIG;
    c->budget -= frames * 20;
    if (!codec_decode(o, p, n, dst.p, frames)) { memset(dst.p, 0, sizeof(float) * 2 * (size_t)frames); return CB_E_IO; }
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
    int got = codec_encode(o, src, dst.p);
    if (!got) return CB_E_IO;
    *out = got;
    return 0;
}

static int o_reset(CbCtx *c, int32_t h) {
    Opus *o = get(h);
    if (!o) return CB_E_BADHANDLE;
    c->budget -= 1000;
    codec_reset(o);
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
    if (opus_live()) buf_printf(b, "opus: %d decoders, %d encoders\n", count(0), count(1));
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
