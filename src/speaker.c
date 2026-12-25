/* Sound output where the system can say when a sample is heard: PulseAudio (or
 * PipeWire, which speaks its protocol) and CoreAudio. SDL plays sound as well,
 * but keeps to itself how much waits on the way, and a pair of wireless
 * headphones can be a quarter of a second away. */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "speaker.h"

#define RATE 48000
#define GUESS 1024      /* frames on the way, before anything is known */
#define SILENT 3000     /* ms in which it asks for more, if it still plays */

static int64_t clock_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* ---- what is known of the delay ---- */

#if defined(CB_PULSE) || defined(__APPLE__)
static int up;                  /* atomic: it is open */
#endif
static int64_t last_heard;      /* when the last sample handed over is heard; 0: none was since the device was opened */
static int64_t usual = GUESS * 1000000000LL / RATE;     /* the delay of late, for when nothing is open */

void speaker_handed(int64_t heard_at) {
    int64_t delay = heard_at - clock_ns(), was = __atomic_load_n(&usual, __ATOMIC_RELAXED);
    if (delay < 0) delay = 0;
    __atomic_store_n(&usual, was + (delay - was) / 8, __ATOMIC_RELAXED);
    __atomic_store_n(&last_heard, heard_at, __ATOMIC_RELEASE);
}

int64_t speaker_delay_ns(void) {
    int64_t at = __atomic_load_n(&last_heard, __ATOMIC_ACQUIRE);
    if (!at) return __atomic_load_n(&usual, __ATOMIC_RELAXED);
    at -= clock_ns();
    return at > 0 ? at : 0;
}

#if defined(CB_PULSE)
/* ---- Linux ---- */
#include <dlfcn.h>
#include <sys/time.h>
#include <pulse/pulseaudio.h>

/* Named through a table: the library is loaded with the first sound. */
#define PA_CALLS(X) X(pa_threaded_mainloop_new) X(pa_threaded_mainloop_free) X(pa_threaded_mainloop_start) X(pa_threaded_mainloop_stop) \
    X(pa_threaded_mainloop_lock) X(pa_threaded_mainloop_unlock) X(pa_threaded_mainloop_wait) X(pa_threaded_mainloop_signal) \
    X(pa_threaded_mainloop_get_api) X(pa_context_new) X(pa_context_unref) X(pa_context_connect) X(pa_context_disconnect) \
    X(pa_context_get_state) X(pa_context_set_state_callback) X(pa_context_rttime_new) X(pa_stream_new_with_proplist) X(pa_proplist_new) X(pa_proplist_sets) X(pa_proplist_free) X(pa_stream_unref) X(pa_stream_connect_playback) \
    X(pa_stream_disconnect) X(pa_stream_get_state) X(pa_stream_set_state_callback) X(pa_stream_set_write_callback) \
    X(pa_stream_set_underflow_callback) X(pa_stream_begin_write) X(pa_stream_write) X(pa_stream_update_timing_info) X(pa_stream_get_timing_info) X(pa_operation_unref) X(pa_rtclock_now)
static struct {
#define X(f) __typeof__(&f) f;
    PA_CALLS(X)
#undef X
    int ok;
} pa;

static pa_threaded_mainloop *loop;
static pa_context *context;
static pa_stream *stream;
static void (*fill)(float *, uint32_t);
static int broken, late;        /* `late`: connecting has taken too long */

/* Where the ear is in what was written, less the clock (ns): it hardly changes while sound plays. An answer of the
 * server can be old by as much as it takes from the device at a time, so that the ear is further than it says, never
 * less far: the furthest of the last answers is right. (The library's own estimate, pa_stream_get_latency(), wanders
 * by 20 ms and more.) */
#define ANSWERS 16
static int64_t answer[ANSWERS];
static uint32_t answers;
static int64_t written;         /* frames, since the stream was opened */
static int asked;               /* the writes since the server was asked; -1: it has not answered yet */

static int pa_load(void) {
    static int tried;
    if (tried) return pa.ok;
    tried = 1;
    void *so = dlopen("libpulse.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!so) return 0;
#define X(f) if (!(pa.f = (__typeof__(pa.f))dlsym(so, #f))) return 0;
    PA_CALLS(X)
#undef X
    return pa.ok = 1;
}

static void on_context(pa_context *c, void *user) {
    (void)user;
    if (!PA_CONTEXT_IS_GOOD(pa.pa_context_get_state(c))) __atomic_store_n(&broken, 1, __ATOMIC_RELAXED);
    pa.pa_threaded_mainloop_signal(loop, 0);
}

static void on_stream(pa_stream *s, void *user) {
    (void)user;
    if (!PA_STREAM_IS_GOOD(pa.pa_stream_get_state(s))) __atomic_store_n(&broken, 1, __ATOMIC_RELAXED);
    pa.pa_threaded_mainloop_signal(loop, 0);
}

static void on_late(pa_mainloop_api *api, pa_time_event *e, const struct timeval *tv, void *user) {
    (void)api, (void)e, (void)tv, (void)user;
    late = 1;
    pa.pa_threaded_mainloop_signal(loop, 0);
}

static void on_empty(pa_stream *s, void *user) { (void)s, (void)user; answers = 0; }

static void on_answer(pa_stream *s, int ok, void *user) {
    (void)user;
    asked = 0;
    const pa_timing_info *t = ok ? pa.pa_stream_get_timing_info(s) : NULL;
    if (!t || t->read_index_corrupt || !t->playing) return;
    struct timeval now;
    gettimeofday(&now, NULL);
    int64_t age = ((int64_t)(now.tv_sec - t->timestamp.tv_sec) * 1000000 + now.tv_usec - t->timestamp.tv_usec) * 1000;
    if (age < 0 || age > 1000000000) return;
    answer[answers++ % ANSWERS] = t->read_index / 8 * 1000000000 / RATE - (int64_t)t->sink_usec * 1000 - (clock_ns() - age);
}

static int64_t ear(void) {      /* only with an answer */
    int64_t most = answer[0];
    for (uint32_t i = 1; i < answers && i < ANSWERS; i++) if (answer[i] > most) most = answer[i];
    return most;
}

/* The server wants so many bytes. Silence is sent when there is nothing, so that the delay stays what it is. */
static void on_write(pa_stream *s, size_t bytes, void *user) {
    (void)user;
    /* it ran out of sound, and what was known of its clock is from before that */
    if (answers && written * 1000000000 / RATE - ear() < clock_ns()) answers = 0;
    while (bytes >= 8) {
        void *to = NULL;
        size_t n = bytes;
        if (pa.pa_stream_begin_write(s, &to, &n) < 0 || !to || n < 8) return;
        if (n > bytes) n = bytes;
        n &= ~(size_t)7;
        fill(to, (uint32_t)(n / 8));
        if (pa.pa_stream_write(s, to, n, NULL, 0, PA_SEEK_RELATIVE) < 0) return;
        bytes -= n;
        written += (int64_t)(n / 8);
    }
    if (answers) speaker_handed(written * 1000000000 / RATE - ear());
    else __atomic_store_n(&last_heard, 0, __ATOMIC_RELEASE);     /* the usual, until it answers */
    if (asked >= 0 && (++asked >= 4 || answers < ANSWERS)) {
        pa_operation *o = pa.pa_stream_update_timing_info(s, on_answer, NULL);
        if (o) { asked = -1; pa.pa_operation_unref(o); }
    }
}

int speaker_open(void (*what)(float *, uint32_t), const char *name, const char *role) {
    if (!pa_load()) return 0;
    fill = what;
    broken = late = asked = 0;
    answers = 0;
    written = 0;
    if (!(loop = pa.pa_threaded_mainloop_new())) return 0;
    if (pa.pa_threaded_mainloop_start(loop) < 0) { pa.pa_threaded_mainloop_free(loop); loop = NULL; return 0; }
    pa.pa_threaded_mainloop_lock(loop);
    pa_mainloop_api *api = pa.pa_threaded_mainloop_get_api(loop);
    int ok = 0;
    if ((context = pa.pa_context_new(api, name))) {
        pa.pa_context_set_state_callback(context, on_context, NULL);
        pa_time_event *timer = pa.pa_context_rttime_new(context, pa.pa_rtclock_now() + 3 * PA_USEC_PER_SEC, on_late, NULL);
        if (pa.pa_context_connect(context, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) >= 0)
            while (!broken && !late && pa.pa_context_get_state(context) != PA_CONTEXT_READY) pa.pa_threaded_mainloop_wait(loop);
        if (pa.pa_context_get_state(context) == PA_CONTEXT_READY) {
            pa_sample_spec spec = { .format = PA_SAMPLE_FLOAT32NE, .rate = RATE, .channels = 2 };
            pa_buffer_attr attr = { .maxlength = (uint32_t)-1, .tlength = 2 * 1024 * 8, .prebuf = (uint32_t)-1, .minreq = (uint32_t)-1, .fragsize = (uint32_t)-1 };
            pa_proplist *known = pa.pa_proplist_new();
            if (known && *role) pa.pa_proplist_sets(known, PA_PROP_MEDIA_ROLE, role);
            stream = pa.pa_stream_new_with_proplist(context, "sound", &spec, NULL, known);
            if (known) pa.pa_proplist_free(known);
            if (stream) {
                pa.pa_stream_set_state_callback(stream, on_stream, NULL);
                pa.pa_stream_set_write_callback(stream, on_write, NULL);
                pa.pa_stream_set_underflow_callback(stream, on_empty, NULL);
                if (pa.pa_stream_connect_playback(stream, NULL, &attr, PA_STREAM_ADJUST_LATENCY, NULL, NULL) >= 0)
                    while (!broken && !late && pa.pa_stream_get_state(stream) != PA_STREAM_READY) pa.pa_threaded_mainloop_wait(loop);
                ok = pa.pa_stream_get_state(stream) == PA_STREAM_READY;
            }
        }
        if (timer) api->time_free(timer);
    }
    pa.pa_threaded_mainloop_unlock(loop);
    if (!ok) speaker_close();
    __atomic_store_n(&up, ok, __ATOMIC_RELEASE);
    return ok;
}

void speaker_close(void) {
    __atomic_store_n(&up, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&last_heard, 0, __ATOMIC_RELEASE);
    if (!loop) return;
    pa.pa_threaded_mainloop_lock(loop);
    if (stream) {
        pa.pa_stream_set_state_callback(stream, NULL, NULL);
        pa.pa_stream_set_write_callback(stream, NULL, NULL);
        pa.pa_stream_set_underflow_callback(stream, NULL, NULL);
        pa.pa_stream_disconnect(stream);
        pa.pa_stream_unref(stream);
    }
    if (context) {
        pa.pa_context_set_state_callback(context, NULL, NULL);
        pa.pa_context_disconnect(context);
        pa.pa_context_unref(context);
    }
    stream = NULL;
    context = NULL;
    pa.pa_threaded_mainloop_unlock(loop);
    pa.pa_threaded_mainloop_stop(loop);
    pa.pa_threaded_mainloop_free(loop);
    loop = NULL;
    __atomic_store_n(&last_heard, 0, __ATOMIC_RELEASE);     /* it may have been written once more meanwhile */
}

static int is_open(void) { return __atomic_load_n(&up, __ATOMIC_ACQUIRE) && !__atomic_load_n(&broken, __ATOMIC_RELAXED); }
#define NAME "PulseAudio"

#elif defined(__APPLE__)
/* ---- macOS ---- */
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>

static AudioUnit unit;
static void (*fill)(float *, uint32_t);
static int64_t beyond;          /* from when the device takes a sample until it is heard, as the device says (ns) */
static mach_timebase_info_data_t base;

static UInt32 ask(AudioObjectID id, AudioObjectPropertySelector what, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = { what, scope, kAudioObjectPropertyElementMain };
    UInt32 v = 0, size = sizeof v;
    return AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &v) ? 0 : v;
}

/* The unit goes to another device by itself when the user chooses one. */
static void measure(void) {
    AudioDeviceID dev = 0;
    UInt32 size = sizeof dev;
    if (AudioUnitGetProperty(unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &dev, &size) || !dev) return;
    AudioObjectPropertyAddress a = { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    Float64 rate = 0, own = 0;
    size = sizeof rate;
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &size, &rate) || rate < 1) rate = RATE;
    UInt32 frames = ask(dev, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput);
    AudioStreamID streams[16];
    AudioObjectPropertyAddress s = { kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain };
    size = sizeof streams;
    if (!AudioObjectGetPropertyData(dev, &s, 0, NULL, &size, streams) && size >= sizeof streams[0])
        frames += ask(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
    size = sizeof own;
    if (AudioUnitGetProperty(unit, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &own, &size)) own = 0;
    __atomic_store_n(&beyond, (int64_t)((frames / rate + own) * 1e9), __ATOMIC_RELAXED);
}

static void on_device(void *user, AudioUnit u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element) {
    (void)user, (void)u, (void)id, (void)scope, (void)element;
    measure();
}

static OSStatus on_render(void *user, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *when, UInt32 bus, UInt32 frames, AudioBufferList *list) {
    (void)user, (void)flags, (void)bus;
    fill(list->mBuffers[0].mData, frames);
    /* the time given is when the device takes the first of them: its buffer and what it keeps for safety are in it */
    if (when->mFlags & kAudioTimeStampHostTimeValid) {
        int64_t ahead = (int64_t)(when->mHostTime - mach_absolute_time()) * base.numer / base.denom;
        speaker_handed(clock_ns() + ahead + (int64_t)frames * 1000000000 / RATE + __atomic_load_n(&beyond, __ATOMIC_RELAXED));
    }
    return noErr;
}

int speaker_open(void (*what)(float *, uint32_t), const char *name, const char *role) {
    (void)name, (void)role;
    AudioComponentDescription d = { .componentType = kAudioUnitType_Output, .componentSubType = kAudioUnitSubType_DefaultOutput,
                                    .componentManufacturer = kAudioUnitManufacturer_Apple };
    AudioComponent c = AudioComponentFindNext(NULL, &d);
    if (!c || AudioComponentInstanceNew(c, &unit)) { unit = NULL; return 0; }
    fill = what;
    if (!base.denom) mach_timebase_info(&base);
    AudioStreamBasicDescription f = { .mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagsNativeEndian,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32 };
    AURenderCallbackStruct cb = { on_render, NULL };
    AudioDeviceID dev = 0;
    UInt32 size = sizeof dev;
    if (AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) ||
        AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) ||
        AudioUnitInitialize(unit) ||
        AudioUnitGetProperty(unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &dev, &size) || !dev) { speaker_close(); return 0; }
    AudioUnitAddPropertyListener(unit, kAudioOutputUnitProperty_CurrentDevice, on_device, NULL);
    measure();
    if (AudioOutputUnitStart(unit)) { speaker_close(); return 0; }
    __atomic_store_n(&up, 1, __ATOMIC_RELEASE);
    return 1;
}

void speaker_close(void) {
    __atomic_store_n(&up, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&last_heard, 0, __ATOMIC_RELEASE);
    if (!unit) return;
    AudioOutputUnitStop(unit);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    unit = NULL;
    __atomic_store_n(&last_heard, 0, __ATOMIC_RELEASE);
}

static int is_open(void) { return __atomic_load_n(&up, __ATOMIC_ACQUIRE); }
#define NAME "CoreAudio"

#else
int speaker_open(void (*fill)(float *, uint32_t), const char *name, const char *role) { (void)fill, (void)name, (void)role; return 0; }
void speaker_close(void) { __atomic_store_n(&last_heard, 0, __ATOMIC_RELEASE); }
static int is_open(void) { return 0; }
#define NAME ""
#endif

int speaker_there(int64_t last) { return is_open() && clock_ns() / 1000000 - last < SILENT; }
const char *speaker_name(void) { return is_open() ? "playing on the sound device (" NAME ")" : "playing on the sound device (SDL)"; }
