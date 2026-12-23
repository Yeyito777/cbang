/* mic.c: the microphone.
 *
 * Opening a sound device takes from a few to some hundred milliseconds, and as
 * long as it likes when something is wrong with the system's sound. So the
 * game never waits for it: a thread opens and closes the microphone, and while
 * it is open watches that it is still there. What is heard waits in a ring
 * until the program takes it. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include <pthread.h>
#include <time.h>
#ifdef CB_SDL
#include <SDL.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <libproc.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <unistd.h>
#endif
#endif

#define RATE 48000
#define PIECE 480               /* what is asked for at a time, 10 ms */
#define KEEP RATE               /* what waits at most, a second */
#define NAME 256
#define MAX_NAMES 64

enum { CLOSED, OPENING, OPEN, GONE, REFUSED };

static int allowed;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
/* under mu */
static int state;
static uint32_t wish;                   /* counts mic_open and mic_close: what the thread has done is for one of them */
static char wanted[NAME];               /* "": the system's choice */
static char names[MAX_NAMES][NAME];
static int nnames;
static float ring[KEEP];
static uint64_t heard, taken, dropped;  /* samples; those from `taken` to `heard` wait */

void mic_allow(int on) { allowed = on; }

#ifdef CB_SDL
/* ---- the thread ---- */

static pthread_cond_t more = PTHREAD_COND_INITIALIZER;
static int running, leaving, look;      /* under mu; look: at which devices there are */
static double last_piece;               /* under mu */
static SDL_AudioDeviceID unplugged;     /* atomic: the last device the system said is gone */

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000 + (double)t.tv_nsec / 1e6;
}

/* a piece from the microphone, on SDL's thread */
static void piece(void *mine, Uint8 *bytes, int len) {
    const float *src = (const float *)(const void *)bytes;
    uint32_t n = (uint32_t)len / sizeof(float);
    pthread_mutex_lock(&mu);
    int ok = state == OPEN && wish == (uint32_t)(uintptr_t)mine;
    if (ok) {
        for (uint32_t i = 0; i < n; i++) ring[(heard + i) % KEEP] = src[i];
        heard += n;
        if (heard - taken > KEEP) { dropped += heard - taken - KEEP; taken = heard - KEEP; }
    }
    last_piece = now_ms();
    pthread_mutex_unlock(&mu);
    if (ok) cb_notify();
}

/* It is told of twice: as the open device it was, and as 0, one that could be opened. */
static int SDLCALL device_event(void *arg, SDL_Event *e) {
    (void)arg;
    if (e->type == SDL_AUDIODEVICEREMOVED && e->adevice.iscapture && e->adevice.which) __atomic_store_n(&unplugged, e->adevice.which, __ATOMIC_RELEASE);
    return 0;
}

/* SDL finds out what was plugged in or out when its events are asked for. The window's thread does that. */
static void hear_events(void) {
    if (!term_in_use()) return;
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
}

/* callers hold sound_mu */
static int sdl_ready(void) {
    static int ok;
    if (!ok && !SDL_InitSubSystem(SDL_INIT_AUDIO)) { ok = 1; SDL_AddEventWatch(device_event, NULL); }
    return ok;
}

static void close_device(SDL_AudioDeviceID dev) {
    pthread_mutex_lock(&sound_mu);
    SDL_CloseAudioDevice(dev);
    pthread_mutex_unlock(&sound_mu);
}

/* May this process listen? 1 yes, 0 no, -1 the user is being asked, and `more` is signalled when they have answered. */
static int permission(void) {
#ifdef __APPLE__
    static int asked;
    if (strcmp(SDL_GetCurrentAudioDriver(), "coreaudio")) return 1;
    if (!dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY)) return 0;
    Class device = objc_getClass("AVCaptureDevice");
    if (!device) return 0;
    CFStringRef sound = CFSTR("soun");  /* AVMediaTypeAudio */
    long answer = ((long (*)(Class, SEL, CFStringRef))objc_msgSend)(device, sel_registerName("authorizationStatusForMediaType:"), sound);
    if (answer) return answer == 3;
    if (asked) return -1;
    /* The system asks in the name of the app this process belongs to, for a program in a terminal the
     * terminal, and ends a process that asks for an app which does not say what it wants to hear for. */
    pid_t (*belongs)(pid_t) = (pid_t (*)(pid_t))dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
    char path[PROC_PIDPATHINFO_MAXSIZE] = "";
    if (proc_pidpath(belongs ? belongs(getpid()) : getpid(), path, sizeof path) <= 0) return 0;
    char *app = strstr(path, ".app/");
    if (app) app[4] = 0;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), app != NULL);
    CFDictionaryRef info = url ? CFBundleCopyInfoDictionaryForURL(url) : NULL;
    int says = info && CFDictionaryContainsKey(info, CFSTR("NSMicrophoneUsageDescription"));
    if (info) CFRelease(info);
    if (url) CFRelease(url);
    if (!says) return 0;
    asked = 1;
    ((void (*)(Class, SEL, CFStringRef, void (^)(BOOL)))objc_msgSend)(device, sel_registerName("requestAccessForMediaType:completionHandler:"), sound, ^(BOOL yes) {
        (void)yes;
        pthread_mutex_lock(&mu);
        pthread_cond_signal(&more);
        pthread_mutex_unlock(&mu);
    });
    return -1;
#else
    return 1;
#endif
}

/* OPEN, or why not; OPENING if the user has yet to answer. Callers hold sound_mu. */
static int try_open(const char *name, uint32_t mine, SDL_AudioDeviceID *dev) {
    if (!sdl_ready()) return GONE;
    int may = permission();
    if (may <= 0) return may ? OPENING : REFUSED;
    hear_events();                      /* it may just have been plugged in */
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = RATE;
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = PIECE;
    want.callback = piece;
    want.userdata = (void *)(uintptr_t)mine;
    __atomic_store_n(&unplugged, 0, __ATOMIC_RELAXED);
    *dev = SDL_OpenAudioDevice(*name ? name : NULL, 1, &want, &have, 0);
    return *dev ? OPEN : GONE;
}

static int open_device(const char *name, uint32_t mine, SDL_AudioDeviceID *dev) {
    pthread_mutex_lock(&sound_mu);
    int is = try_open(name, mine, dev);
    pthread_mutex_unlock(&sound_mu);
    return is;
}

static int still_there(SDL_AudioDeviceID dev) {
    hear_events();
    pthread_mutex_lock(&mu);
    double silent = now_ms() - last_piece;
    pthread_mutex_unlock(&mu);
    return __atomic_load_n(&unplugged, __ATOMIC_ACQUIRE) != dev && SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PLAYING && silent < 3000;
}

/* says so if there are others than before */
static void look_around(void) {
    static char seen[MAX_NAMES][NAME];
    int n = 0;
    pthread_mutex_lock(&sound_mu);
    if (sdl_ready()) {
        hear_events();
        int all = SDL_GetNumAudioDevices(1);
        for (int i = 0; i < all && n < MAX_NAMES; i++) {
            const char *s = SDL_GetAudioDeviceName(i, 1);
            if (s && *s && strlen(s) < NAME) memcpy(seen[n++], s, strlen(s) + 1);
        }
    }
    pthread_mutex_unlock(&sound_mu);
    int same;
    pthread_mutex_lock(&mu);
    same = n == nnames;
    for (int i = 0; same && i < n; i++) same = !strcmp(seen[i], names[i]);
    nnames = n;
    memcpy(names, seen, (size_t)n * NAME);
    pthread_mutex_unlock(&mu);
    if (!same) cb_notify();
}

static void *work(void *arg) {
    (void)arg;
    SDL_AudioDeviceID dev = 0;
    uint32_t done = 0;                  /* the wish that `dev` answers */
    pthread_mutex_lock(&mu);
    while (!leaving) {
        if (look) {
            look = 0;
            pthread_mutex_unlock(&mu);
            look_around();
            pthread_mutex_lock(&mu);
        } else if (done != wish) {
            uint32_t mine = wish;
            char name[NAME];
            memcpy(name, wanted, NAME);
            int was = state == OPENING ? OPENING : CLOSED, is = was;
            pthread_mutex_unlock(&mu);
            if (dev) close_device(dev);
            dev = 0;
            if (was == OPENING) is = open_device(name, mine, &dev);
            pthread_mutex_lock(&mu);
            if (is == OPENING && mine == wish) {        /* the user is being asked */
                if (!look && !leaving) pthread_cond_wait(&more, &mu);
                continue;
            }
            done = mine;
            if (mine != wish || is == CLOSED) continue;
            state = is;
            last_piece = now_ms();
            pthread_mutex_unlock(&mu);
            if (dev) SDL_PauseAudioDevice(dev, 0);
            cb_notify();
            pthread_mutex_lock(&mu);
        } else if (dev) {
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_nsec += 100000000;
            if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; }
            pthread_cond_timedwait(&more, &mu, &t);
            if (look || done != wish || leaving) continue;
            pthread_mutex_unlock(&mu);
            int there = still_there(dev);
            if (!there) { close_device(dev); dev = 0; }
            pthread_mutex_lock(&mu);
            if (!there && done == wish) {
                state = GONE;
                pthread_mutex_unlock(&mu);
                cb_notify();
                pthread_mutex_lock(&mu);
            }
        } else pthread_cond_wait(&more, &mu);
    }
    pthread_mutex_unlock(&mu);
    if (dev) close_device(dev);
    pthread_mutex_lock(&mu);
    running = 0;
    pthread_mutex_unlock(&mu);
    return NULL;
}

/* callers hold mu; 0 if there can be no thread */
static int tell_thread(void) {
    if (!running) {
        pthread_t th;
        if (pthread_create(&th, NULL, work, NULL)) return 0;
        pthread_detach(th);
        running = 1;
    }
    pthread_cond_signal(&more);
    return 1;
}

/* The process is about to end. 0 if the thread is stuck in the system's sound, which is then best left alone. */
int mic_shutdown(void) {
    pthread_mutex_lock(&mu);
    leaving = 1;
    pthread_cond_signal(&more);
    int still = running;
    pthread_mutex_unlock(&mu);
    for (int i = 0; still && i < 1000; i++) {
        nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
        pthread_mutex_lock(&mu);
        still = running;
        pthread_mutex_unlock(&mu);
    }
    return !still;
}
#endif

/* ---- what the program calls ---- */

static int m_open(CbCtx *c, CbSlice name) {
    c->budget -= 100;
    if (!allowed) return CB_E_NOTALLOWED;
    int n = cb_textlen(name);
    if (n >= NAME) return CB_E_BADNAME;
    pthread_mutex_lock(&mu);
    wish++;
    memset(wanted, 0, sizeof wanted);
    memcpy(wanted, name.p, (size_t)n);
    taken = heard;
    state = GONE;
#ifdef CB_SDL
    if (floor_has_sound() && tell_thread()) state = OPENING;
#endif
    if (state == GONE) cb_notify();
    pthread_mutex_unlock(&mu);
    return 0;
}

static void m_close(CbCtx *c) {
    (void)c;
    pthread_mutex_lock(&mu);
    if (state != CLOSED) {
        wish++;
        state = CLOSED;
        taken = heard;
#ifdef CB_SDL
        if (running) tell_thread();
#endif
    }
    pthread_mutex_unlock(&mu);
}

static int32_t m_state(CbCtx *c) {
    (void)c;
    pthread_mutex_lock(&mu);
    int s = state;
    pthread_mutex_unlock(&mu);
    return s;
}

static int32_t m_queued(CbCtx *c) {
    (void)c;
    pthread_mutex_lock(&mu);
    int32_t n = (int32_t)(heard - taken);
    pthread_mutex_unlock(&mu);
    return n;
}

static int m_read(CbCtx *c, CbSlice dst, int32_t *out) {
    if (!allowed) return CB_E_NOTALLOWED;
    pthread_mutex_lock(&mu);
    uint32_t n = (uint32_t)(heard - taken);
    if (n > dst.n) n = dst.n;
    for (uint32_t i = 0; i < n; i++) ((float *)dst.p)[i] = ring[(taken + i) % KEEP];
    taken += n;
    pthread_mutex_unlock(&mu);
    c->budget -= n / 8 + 1;
    *out = (int32_t)n;
    return 0;
}

static int32_t m_count(CbCtx *c) {
    c->budget -= 100;
    pthread_mutex_lock(&mu);
#ifdef CB_SDL
    static double looked;
    double now = now_ms();
    if (floor_has_sound() && (!looked || now - looked >= 1000)) {
        looked = now;
        look = 1;
        tell_thread();
    }
#endif
    int n = nnames;
    pthread_mutex_unlock(&mu);
    return n;
}

static int m_name(CbCtx *c, int32_t i, CbSlice dst, int32_t *out) {
    char name[NAME];
    c->budget -= 10;
    pthread_mutex_lock(&mu);
    int ok = i >= 0 && i < nnames;
    if (ok) memcpy(name, names[i], NAME);
    pthread_mutex_unlock(&mu);
    if (!ok) return CB_E_BOUNDS;
    uint32_t n = (uint32_t)strlen(name);
    if (n > dst.n) return CB_E_TOOBIG;
    memcpy(dst.p, name, n);
    if (n < dst.n) ((uint8_t *)dst.p)[n] = 0;
    *out = (int32_t)n;
    return 0;
}

int mic_live(void) { return m_state(NULL) != CLOSED; }
void mic_restart(void) { m_close(NULL); }

void mic_stats(Buf *b) {
    static const char *is[] = { "closed", "opening", "open", "gone", "refused by the system" };
    if (!allowed) { buf_puts(b, "microphone: not allowed (start the program with --allow microphone)\n"); return; }
    pthread_mutex_lock(&mu);
    buf_printf(b, "microphone: %s%s%s, %llu samples heard, %d waiting, %llu dropped\n", is[state], state != CLOSED && *wanted ? ", " : "", state != CLOSED ? wanted : "",
               (unsigned long long)heard, (int)(heard - taken), (unsigned long long)dropped);
    pthread_mutex_unlock(&mu);
}

void mic_fill_host(CbHost *h) {
    h->mic_open = m_open;
    h->mic_state = m_state;
    h->mic_queued = m_queued;
    h->mic_read = m_read;
    h->mic_close = m_close;
    h->mic_count = m_count;
    h->mic_name = m_name;
}
