/* floor.c: the fixed layer's devices. It exposes a pixel buffer, input and
 * time, never game concepts. Every call validates its arguments. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include "queue.h"
#include "speaker.h"
#include <math.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#undef MOD_SHIFT
#undef MOD_ALT
#include <bcrypt.h>
#ifdef CB_SDL
#include <commctrl.h>
#include <dxgi.h>
#include <dwmapi.h>
#endif
#include "winfs.h"
#else
#include <sys/random.h>          /* getentropy */
#endif
#ifdef CB_SDL
#include <SDL.h>
#include <SDL_syswm.h>
#endif
#if defined(CB_SDL) && defined(__APPLE__)
#include <CoreVideo/CoreVideo.h>
#define CB_DISPLAYLINK 1       /* the display tells us when it refreshes; presenting never waits */
#endif
#if defined(CB_SDL) && defined(__linux__) && defined(__has_include)
#if __has_include(<drm/drm.h>) && __has_include(<drm/drm_mode.h>)
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#define CB_DRMLINK 1           /* the kernel tells us when the display refreshes */
#endif
#endif
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <mach/mach_init.h>
#include <mach/thread_act.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#include <sys/event.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#ifdef CB_X11
#include <X11/Xutil.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#endif
#if defined(CB_SDL) && defined(__APPLE__)
#include <Carbon/Carbon.h>              /* what a key types in the current layout */
#include "menu_mac.h"
#endif

static uint32_t *fb;
static int fbw, fbh, fbscale;
static int headless;
static uint32_t rng = 0x9E3779B9u;
static int profile_clock;
static int64_t virtual_ms = -1;
static struct timespec t0;
static struct timespec tick_t0;         /* when the ticks being run were due to begin */

static int64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

#ifdef _WIN32
/* The driver or clipboard can be blocked in SendMessage on this very
 * thread. Keep servicing sent messages until it is out. At process exit
 * a desktop service that never comes back can be left behind. */
int floor_win_wait(void *thread, uint32_t timeout) {
    HANDLE th = thread;
    ULONGLONG start = GetTickCount64();
    while (th) {
        ULONGLONG elapsed = GetTickCount64() - start;
        DWORD remaining = timeout == INFINITE ? INFINITE : elapsed < timeout ? timeout - (DWORD)elapsed : 0;
        DWORD rc = MsgWaitForMultipleObjectsEx(1, &th, remaining, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        if (rc == WAIT_TIMEOUT) return 0;
        if (rc != WAIT_OBJECT_0 + 1) break;
        MSG msg;
        PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    return 1;
}

void floor_win_join(pthread_t thread, uint32_t timeout) {
    if (floor_win_wait(pthread_gethandle(thread), timeout)) pthread_join(thread, NULL);
    else pthread_detach(thread);
}
#endif

#ifdef CB_SDL
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex, *tex_gpu, *cur_tex;
static int tex_gpu_w, tex_gpu_h;
static Uint32 wake_event;
static int direct;                      /* the GPU draws onto the window itself; no SDL renderer */
static void *metal_view;
#ifdef CB_X11
static Display *present_x;
static Display *wait_x;                 /* the window thread waits on this connection itself, and for wake_fd */
static int wake_fd = -1;
#endif
static int win_visible = 1;
static int event_wait = 50;             /* how long the window thread and the presenter sleep with nothing to do; longer while the program sleeps */
#ifdef __APPLE__
static void *nswindow;
#endif
static void update_display_period(void);
static void update_window_pixels(void);
#ifdef __APPLE__
static void watch_wheel(void);
#endif
#ifdef CB_DRMLINK
static void start_drm_link(void);
#endif
#ifdef _WIN32
static void start_dxgi_link(HWND hwnd);
#endif
#ifdef __APPLE__
static void start_display_link(void);
static void stop_display_link(void);
#endif
#endif

#ifdef CB_SDL
static int vsync_on;
#ifndef __APPLE__
static int copy_rest;                   /* the SDL renderer need not present just to hear the refresh */
static int link_on;                     /* a thread of its own hears the display's refreshes; presenting then never paces */
#endif
#endif

/* macOS slows the timers of a process whose window is not visible ("App Nap"),
 * which would make a hidden game stutter. Declare the loop latency-critical. */
static void keep_awake(void) {
#ifdef __APPLE__
    /* a game started from a background job would inherit coarse timers */
    setpriority(PRIO_DARWIN_PROCESS, 0, 0);
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    Class cls = objc_getClass("NSProcessInfo");
    if (!cls) return;
    id info = ((id (*)(Class, SEL))objc_msgSend)(cls, sel_registerName("processInfo"));
    if (!info) return;
    uint64_t user_initiated_allowing_sleep = 0x00FFFFFFULL & ~(1ULL << 20), latency_critical = 0xFF00000000ULL;
    id token = ((id (*)(id, SEL, uint64_t, CFStringRef))objc_msgSend)(info, sel_registerName("beginActivityWithOptions:reason:"),
                                                                      user_initiated_allowing_sleep | latency_critical,
                                                                      CFSTR("running a game loop"));
    if (token) ((id (*)(id, SEL))objc_msgSend)(token, sel_registerName("retain"));
#endif
}

/* ---- two threads ----
 * With a window, the game (ticks, sound, GPU work, commands) runs on its own
 * thread. The main thread belongs to the window system: it sits in the event
 * loop, where it can answer the OS at once, and shows the frames the game
 * hands over. Nothing the window system does, from a slow redraw to a window
 * manager rearranging windows, can then stall the game or its sound. */
#ifdef CB_SDL
static pthread_mutex_t shown_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t shown_cv = PTHREAD_COND_INITIALIZER;
static uint32_t *shown_fb;              /* the frame handed over: pixel buffer ... */
static uint8_t *shown_gpu;              /* ... or GPU canvas */
static int shown_gw, shown_gh, shown_is_gpu;
static size_t shown_gpu_cap;
#ifdef _WIN32
static int copy_pending;               /* a fresh frame, as distinct from a redraw of an existing texture */
static uint32_t *upload_fb;
static uint8_t *upload_gpu;
static size_t upload_gpu_cap;
#endif
static int shown_kind;                  /* 1 while the picture on the window is the GPU's; read by the window thread */
static int win_pw, win_ph;              /* the window in real pixels, kept by the window thread */
static uint64_t pictures;               /* of the presents: a boot picture, or one the program drew; not the empty window */
static uint64_t shown_at;               /* the refresh count as the last frame was shown */
#endif
static int shown_dirty;
static int shown_boot;                  /* the window shows the boot picture: the program has not drawn a frame yet */
static int no_boot;                     /* started hidden: the program shows the window itself, with a picture of its own */
static int booting;                     /* the program has not drawn a frame since it started: the window keeps what it shows */
static uint64_t booting_frames;         /* GPU frames finished before it started */
static int mode_hz;                     /* even without a working vblank signal */
int floor_mode_hz(void) { return __atomic_load_n(&mode_hz, __ATOMIC_RELAXED); }
static uint32_t display_us;             /* refresh period of the display that paces us in microseconds, or 0 */
static pthread_mutex_t stats_mu = PTHREAD_MUTEX_INITIALIZER;
static double started_ms, window_at, boot_at, first_at;     /* start-up: the process began; the window opened; the boot picture, the first frame were shown */
static uint64_t presents, slow_presents, skipped_presents;
static uint64_t missed_refreshes;       /* refreshes that went by without a new frame */
static double present_sum, present_max, window_busy_max;
/* what the display itself says of the pictures it was given (floor_displayed) */
static uint64_t displayed, repeated, replaced, never_shown;     /* replaced: by the next one, before the window could take it */
static unsigned displayed_after[256];   /* from the start of its tick to the display, in quarters of a ms */
static double displayed_at;

#ifdef CB_DISPLAYLINK
static int64_t told_later;              /* how long after the refresh the game is told of it, in ns */
#endif

/* the display's refreshes, as a signal the game thread can wait for */
static pthread_mutex_t vb_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vb_cv = PTHREAD_COND_INITIALIZER;
static uint64_t vb_count, vb_seen;
static struct timespec vb_time;         /* when the last one came */

#ifdef CB_SDL
/* The system tells of a refresh by its own clock, evenly, though the news of it may arrive late on a busy
 * machine. The time it gives is that of the picture, somewhat after the news: how much is learnt from the last
 * few, of which most were neither early nor late, and taken off, so that a refresh is when it is usually heard of. */
static int64_t vb_ahead[32], vb_lead;  /* the last: what was taken off last */
static unsigned vb_told;

static int later_first(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x > y ? -1 : x < y;
}

/* when the refresh was that the system says is at `at` (0 if it does not say), as heard of now */
static int64_t vblank_when(int64_t at, int64_t now) {
    if (at) {
        int64_t sorted[32];
        vb_ahead[vb_told++ % 32] = at - now;
        unsigned have = vb_told < 32 ? vb_told : 32;
        memcpy(sorted, vb_ahead, have * sizeof *sorted);
        qsort(sorted, have, sizeof *sorted, later_first);
        vb_lead = sorted[have / 4];
        at -= vb_lead;
    }
    return !at || now - at > 1000000000 || at - now > 1000000000 ? now : at;
}

/* the game is told that n refreshes have passed, the last at `at` */
static void vblank_tell(int n, int64_t at) {
    pthread_mutex_lock(&vb_mu);
    vb_count += (uint64_t)n;
    vb_time = (struct timespec){ (time_t)(at / 1000000000), (long)(at % 1000000000) };
    pthread_cond_broadcast(&vb_cv);
    pthread_mutex_unlock(&vb_mu);
    cb_refreshed();
}

#ifndef CB_DISPLAYLINK
/* n refreshes have passed, the last at `at` by the system's word (0 if it gives none), as of `now` */
static void vblank_signal(int n, int64_t at, int64_t now) { vblank_tell(n, vblank_when(at, now)); }
#endif
#endif

/* whether there was a refresh the game has not been told of */
int floor_refresh_new(void) {
    pthread_mutex_lock(&vb_mu);
    int yes = vb_count != vb_seen;
    pthread_mutex_unlock(&vb_mu);
    return yes;
}

/* A picture of the program's came on the display at `at` (0: never), of the ticks that were due to begin at `begun`, both
 * in seconds by the same clock. Called from a thread of the system's. */
void floor_displayed(double begun, double at) {
    double period = __atomic_load_n(&display_us, __ATOMIC_RELAXED) / 1e6;
    pthread_mutex_lock(&stats_mu);
    if (at <= 0) never_shown++;
    else {
        displayed++;
        double n = period > 0 && displayed_at > 0 && at > displayed_at ? floor((at - displayed_at) / period + 0.5) : 0;
        if (n > 1 && n < 60 && !cb_waiting()) repeated += (uint64_t)n - 1;
        if (at > displayed_at) displayed_at = at;
        int q = (int)((at - begun) * 4000);
        displayed_after[q < 0 ? 0 : q > 255 ? 255 : q]++;
    }
    pthread_mutex_unlock(&stats_mu);
}

/* the time within which `part` of the pictures came on the display, in ms */
static double displayed_within(double part) {
    uint64_t left = (uint64_t)ceil(displayed * part);
    int q = 0;
    while (q < 255 && left > displayed_after[q]) left -= displayed_after[q++];
    return (q + 1) / 4.0;
}

void floor_skip_refreshes(void) {
    pthread_mutex_lock(&vb_mu);
    vb_seen = vb_count;
    pthread_mutex_unlock(&vb_mu);
}

/* when the refresh the game was last told of came, in ms by the clock */
double floor_refresh_at(void) { return (double)tick_t0.tv_sec * 1000.0 + (double)tick_t0.tv_nsec / 1e6; }

/* Waits for a refresh the game has not been told of yet, and returns how many
 * there were since the last call: more than none at once, if one came while
 * the game was still busy (a tick that ran long must not cost the refresh
 * after it as well). 0 if none came within timeout_ms. */
int floor_wait_vblank(double timeout_ms) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    long ns = until.tv_nsec + (long)(timeout_ms * 1e6);
    until.tv_sec += ns / 1000000000L;
    until.tv_nsec = ns % 1000000000L;
    pthread_mutex_lock(&vb_mu);
    int rc = 0;
    while (vb_count == vb_seen && rc == 0) rc = pthread_cond_timedwait(&vb_cv, &vb_mu, &until);
    uint64_t got = vb_count - vb_seen;
    vb_seen = vb_count;
    if (got) tick_t0 = vb_time;         /* the ticks about to run belong to this refresh (floor_ticks_begin) */
    pthread_mutex_unlock(&vb_mu);
    return got > 1000 ? 1000 : (int)got;
}

/* the refresh period of the display pacing the game, or 0 when a timer must */
int floor_headless(void) { return headless; }
double floor_refresh_ms(void) { return headless ? 0 : __atomic_load_n(&display_us, __ATOMIC_RELAXED) / 1000.0; }

void floor_window_stats(Buf *b, double frame) {
    pthread_mutex_lock(&stats_mu);
    if (!presents) { pthread_mutex_unlock(&stats_mu); return; }
    buf_printf(b, "present   n %-8llu avg %-7.3f max %-8.3f %llu longer than one frame, %llu skipped while hidden or stalled\n", (unsigned long long)presents,
               present_sum / (double)presents, present_max, (unsigned long long)slow_presents, (unsigned long long)skipped_presents);
    if (display_us) buf_printf(b, "display   %llu of its refreshes went by without a new frame\n", (unsigned long long)missed_refreshes);
    if (displayed) buf_printf(b, "on it     %llu pictures shown, %llu refreshes repeated one, %llu pictures never came on (%llu replaced by the next); shown after their tick began: p50 %.1f, p99 %.1f ms (%.1f and %.1f refreshes)\n",
                              (unsigned long long)displayed, (unsigned long long)repeated, (unsigned long long)(never_shown + replaced), (unsigned long long)replaced,
                              displayed_within(0.5), displayed_within(0.99), display_us ? displayed_within(0.5) * 1000 / display_us : 0, display_us ? displayed_within(0.99) * 1000 / display_us : 0);
#ifdef CB_DISPLAYLINK
    if (told_later) buf_printf(b, "          the ticks begin %.1f ms after the news of a refresh, for a picture to wait no longer than it must\n", told_later / 1e6);
#endif
    buf_printf(b, "window    the longest the window thread was away from the OS event loop: %.3f\n", window_busy_max);
    if (window_at > 0)
        buf_printf(b, "start     after the process began: window open at %.0f ms, boot picture shown at %.0f ms, the program's first frame at %.0f ms\n",
                   window_at - started_ms, boot_at > 0 ? boot_at - started_ms : 0.0, first_at > 0 ? first_at - started_ms : 0.0);
#ifdef CB_SDL
    buf_printf(b, "          %s\n", direct ? "frames are drawn onto the window by the GPU, on a thread of their own" : "frames are copied to the window");
#endif
    pthread_mutex_unlock(&stats_mu);
    (void)frame;
}

void floor_window_stats_reset(void) {
    pthread_mutex_lock(&stats_mu);
    presents = slow_presents = skipped_presents = 0;
    displayed = repeated = replaced = never_shown = 0;
    memset(displayed_after, 0, sizeof displayed_after);
    missed_refreshes = 0;
    present_sum = present_max = window_busy_max = 0;
    pthread_mutex_unlock(&stats_mu);
}

/* which picture the next frame shows: the pixel buffer, or the GPU canvas */
static int show_gpu;
static int fb_drawn;                    /* the program has drawn into the pixel buffer: until it has, or has finished a GPU frame, the boot picture stays */
void floor_show_gpu(int on) { show_gpu = on; }

static int32_t f_width(CbCtx *c) { (void)c; return fbw; }
static int32_t f_height(CbCtx *c) { (void)c; return fbh; }

static void f_clear(CbCtx *c, int32_t color) {
    show_gpu = 0;
    fb_drawn = 1;
    c->budget -= (int64_t)fbw * fbh / 32 + 1;
    uint32_t px = 0xFF000000u | ((uint32_t)color & 0xFFFFFFu);
    for (int i = 0; i < fbw * fbh; i++) fb[i] = px;
}

static void f_pixel(CbCtx *c, int32_t x, int32_t y, int32_t color) {
    show_gpu = 0;
    fb_drawn = 1;
    (void)c;
    if (x < 0 || y < 0 || x >= fbw || y >= fbh) return;
    fb[y * fbw + x] = 0xFF000000u | ((uint32_t)color & 0xFFFFFFu);
}

static void f_rect(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h, int32_t color) {
    show_gpu = 0;
    fb_drawn = 1;
    int64_t x0 = x, y0 = y, x1 = (int64_t)x + w, y1 = (int64_t)y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fbw) x1 = fbw;
    if (y1 > fbh) y1 = fbh;
    if (x1 > x0 && y1 > y0) c->budget -= (x1 - x0) * (y1 - y0) / 32 + 1;
    uint32_t px = 0xFF000000u | ((uint32_t)color & 0xFFFFFFu);
    for (int64_t yy = y0; yy < y1; yy++)
        for (int64_t xx = x0; xx < x1; xx++) fb[yy * fbw + xx] = px;
}

/* copies a w x h block of 0xRRGGBB pixels to (x, y), clipped to the buffer */
static int f_blit(CbCtx *c, CbSlice px, int32_t w, int32_t h, int32_t x, int32_t y) {
    if (w < 0 || h < 0 || (int64_t)w * h > (int64_t)px.n) return CB_E_BOUNDS;
    show_gpu = 0;
    fb_drawn = 1;
    c->budget -= (int64_t)w * h / 32 + 1;
    const int32_t *src = px.p;
    int64_t x0 = x < 0 ? -(int64_t)x : 0, x1 = (int64_t)x + w > fbw ? (int64_t)fbw - x : w;
    for (int64_t row = 0; row < h; row++) {
        int64_t yy = (int64_t)y + row;
        if (yy < 0 || yy >= fbh) continue;
        for (int64_t col = x0; col < x1; col++) fb[yy * fbw + x + col] = 0xFF000000u | ((uint32_t)src[row * w + col] & 0xFFFFFFu);
    }
    return 0;
}

/* ---- audio: the program pushes stereo float samples; the device drains them ---- */
#define AU_RATE 48000
#define AU_CAP (1u << 16)               /* frames the queue can hold, about 1.4 s */
#define AU_KEEP (AU_RATE * 4)           /* frames remembered for `cbang wav` */
static float au_ring[AU_CAP * 2];
static uint32_t au_w, au_r;             /* frames written and read; they only grow */
static float *au_keep;
static uint64_t au_pushed, au_underruns;
static float au_peak;
static double au_sumsq;
enum { AU_NONE, AU_OPEN, AU_ABSENT, AU_CLOSED };
static int au_state;                    /* the sound device: not asked for yet; open; there is none; closed until there is something to play */
static int au_hz = 60;                  /* ticks per second, for a queue that drains by the tick */
void floor_tick_rate(int hz) { au_hz = hz > 0 ? hz : 60; }
static int64_t au_clock;                /* atomic: how far a queue without a device has been drained, by the clock (ns) */

static uint32_t au_left(void) { return __atomic_load_n(&au_w, __ATOMIC_SEQ_CST) - __atomic_load_n(&au_r, __ATOMIC_SEQ_CST); }

#ifdef CB_SDL
static SDL_AudioDeviceID au_dev;        /* 0: the system's own output is used (speaker.c) */
static int64_t au_beat;                 /* atomic: when it last asked for sound, ms */

static void au_fill(float *out, uint32_t frames) {
    __atomic_store_n(&au_beat, sound_ms(), __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(&au_r, __ATOMIC_ACQUIRE), n;
    /* they are its own from here on, and no longer to be taken back (audio_unqueue) */
    do {
        n = __atomic_load_n(&au_w, __ATOMIC_ACQUIRE) - r;
        if (n > frames) n = frames;
    } while (!__atomic_compare_exchange_n(&au_r, &r, r + n, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE));
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = (r + i) & (AU_CAP - 1);
        out[i * 2] = au_ring[at * 2];
        out[i * 2 + 1] = au_ring[at * 2 + 1];
    }
    memset(out + n * 2, 0, (frames - n) * 2 * sizeof(float));
#ifdef CB_NATIVE_GPU
    movie_audio(out, frames);
#endif
    if (n < frames && r + n) __atomic_add_fetch(&au_underruns, 1, __ATOMIC_RELAXED);
}

/* SDL does not say what lies behind it: about another buffer is taken for that. */
static void au_callback(void *user, Uint8 *stream, int len) {
    (void)user;
    uint32_t frames = (uint32_t)len / (2 * sizeof(float));
    au_fill((float *)stream, frames);
    speaker_handed(mono_ns() + 2 * (int64_t)frames * 1000000000 / AU_RATE);
}

/* The device is opened and closed on a thread of its own, for either can take a while. It is closed once
 * the program has slept for some time with nothing queued, or it would wake the machine a hundred times a
 * second for silence. One that ticks on keeps it, so that its next sound comes at once.
 * While there is none it is tried again for as long as there is something to play: headphones come back,
 * and the system's sound is started again. */
#define AU_AGAIN 2000                   /* ms */
static pthread_mutex_t au_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t au_cv = PTHREAD_COND_INITIALIZER;
static int au_running, au_stop, au_wanted;      /* under au_mu; wanted: something was pushed since the last try */
static char au_name[64] = "cbang", au_role[64] = "game";       /* under au_mu: what mixers know the sound by */
static int au_renamed;                  /* under au_mu: since the device was opened */
#define AU_OWN 10000                    /* ms */
static int64_t au_own = -AU_OWN;        /* when cbang's own output last worked; the sound's thread only */

static void au_close(void) {
    pthread_mutex_lock(&sound_mu);
    if (au_dev) sound_close(au_dev);
    au_dev = 0;
    pthread_mutex_unlock(&sound_mu);
    speaker_close();
}

static int au_open(void) {
    char name[sizeof au_name], role[sizeof au_role];
    pthread_mutex_lock(&au_mu);
    strcpy(name, au_name);
    strcpy(role, au_role);
    au_renamed = 0;
    pthread_mutex_unlock(&au_mu);
    const char *how = getenv("CBANG_SOUND");            /* "sdl": by SDL, as where there is no other way */
    if (!(how && !strcmp(how, "sdl")) && !getenv("SDL_AUDIODRIVER") && speaker_open(au_fill, name, role)) {
        __atomic_store_n(&au_beat, au_own = sound_ms(), __ATOMIC_RELAXED);
        __atomic_store_n(&au_state, AU_OPEN, __ATOMIC_SEQ_CST);
        return SOUND_OPEN;
    }
    /* The sound server is going down, or up: SDL (3.4.4) waits for ever for a PipeWire that goes away while it
     * says hello, and PulseAudio's end of it goes first. */
    if (sound_ms() - au_own < AU_OWN) return SOUND_NONE;
    SDL_SetHint("SDL_AUDIO_DEVICE_APP_NAME", name);
    SDL_SetHint("SDL_AUDIO_DEVICE_STREAM_ROLE", role);
    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = AU_RATE;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 512;
    want.callback = au_callback;
    pthread_mutex_lock(&sound_mu);
    int is = sound_open(NULL, 0, &want, &au_dev);
    pthread_mutex_unlock(&sound_mu);
    if (is != SOUND_OPEN) return is;
    __atomic_store_n(&au_beat, sound_ms(), __ATOMIC_RELAXED);
    __atomic_store_n(&au_state, AU_OPEN, __ATOMIC_SEQ_CST);     /* from here on only the device drains the queue */
    SDL_PauseAudioDevice(au_dev, 0);
    return is;
}

static int au_there(void) {
    if (!au_dev) {
        int there = speaker_there(__atomic_load_n(&au_beat, __ATOMIC_RELAXED));
        if (there) au_own = sound_ms();
        return there;
    }
    pthread_mutex_lock(&sound_mu);
    int there = sound_there(au_dev, 0, __atomic_load_n(&au_beat, __ATOMIC_RELAXED));
    pthread_mutex_unlock(&sound_mu);
    return there == SOUND_OPEN;
}

/* the queue drains by itself */
static void au_absent(void) {
    __atomic_store_n(&au_clock, mono_ns(), __ATOMIC_RELAXED);
    __atomic_store_n(&au_state, AU_ABSENT, __ATOMIC_SEQ_CST);
}

static int au_needed(void) {
#ifdef CB_NATIVE_GPU
    if (movie_recording()) return 1;
#endif
    return au_left() || !cb_waiting();
}

/* callers hold au_mu */
static void au_wait(int ms) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += ms * 1000000;
    if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
    pthread_cond_timedwait(&au_cv, &au_mu, &until);
}

static void *au_main(void *arg) {
    (void)arg;
    int still = 0;
    int64_t next = 0;                   /* not to be tried before, ms */
    pthread_mutex_lock(&au_mu);
    while (!au_stop) {
        int state = __atomic_load_n(&au_state, __ATOMIC_SEQ_CST);
        if (state != AU_OPEN) {
            if (state == AU_ABSENT ? !au_wanted : !au_left()) { au_wanted = 0; pthread_cond_wait(&au_cv, &au_mu); continue; }
            if (sound_ms() < next) { au_wait(100); continue; }
            au_wanted = 0;
            pthread_mutex_unlock(&au_mu);
            int is = au_open();
            if (is == SOUND_NONE && state != AU_ABSENT) au_absent();
            pthread_mutex_lock(&au_mu);
            if (is == SOUND_EARLY) au_wanted = 1;
            next = sound_ms() + (is == SOUND_EARLY ? 100 : is == SOUND_NONE ? AU_AGAIN : 0);
            still = 0;
            continue;
        }
        au_wait(500);
        if (au_stop) break;
        int renamed = au_renamed;
        pthread_mutex_unlock(&au_mu);
        int there = au_there();
        still = au_needed() ? 0 : still + 1;
        int done = still >= 5 || renamed;
        if (there && done) __atomic_store_n(&au_state, AU_CLOSED, __ATOMIC_SEQ_CST);     /* what is pushed from here on opens it again */
        if (!there || done) au_close();
        if (!there) au_absent();
        pthread_mutex_lock(&au_mu);
        if (!there) au_wanted = 1;
    }
    au_running = 0;
    pthread_mutex_unlock(&au_mu);
    return NULL;
}

/* The process is about to end. 0 if the thread is stuck in the system's sound. */
static int au_shutdown(void) {
    pthread_mutex_lock(&au_mu);
    au_stop = 1;
    pthread_cond_signal(&au_cv);
    int still = au_running;
    pthread_mutex_unlock(&au_mu);
    for (int i = 0; still && i < 1000; i++) {
        nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
        pthread_mutex_lock(&au_mu);
        still = au_running;
        pthread_mutex_unlock(&au_mu);
    }
    return !still;
}
#endif

/* a program in a terminal has sound; one with neither window nor terminal has none */
int floor_has_sound(void) { return !headless || term_in_use(); }

/* something is queued: see that it is played */
static void au_begin(void) {
    int s = __atomic_load_n(&au_state, __ATOMIC_SEQ_CST);
    if (s == AU_OPEN) return;
#ifdef CB_SDL
    if (floor_has_sound()) {
        pthread_mutex_lock(&au_mu);
        if (!au_running) {
            pthread_t th;
            au_running = pthread_create(&th, NULL, au_main, NULL) == 0;
            if (au_running) pthread_detach(th);
        } else if (!au_wanted) pthread_cond_signal(&au_cv);
        au_wanted = 1;
        int ok = au_running;
        pthread_mutex_unlock(&au_mu);
        if (ok) return;
    }
#endif
    if (s == AU_ABSENT) return;
    __atomic_store_n(&au_clock, mono_ns(), __ATOMIC_RELAXED);
    __atomic_store_n(&au_state, AU_ABSENT, __ATOMIC_SEQ_CST);
}

/* Without a device the queue drains as if there were one: as time goes by, or where that is counted in
 * ticks, by the tick and what was slept. */
static void au_drain(uint32_t take) {
    uint32_t r = __atomic_load_n(&au_r, __ATOMIC_ACQUIRE), n;
    do n = take > au_w - r ? au_w - r : take;           /* a device may just have been opened, and take them itself */
    while (!__atomic_compare_exchange_n(&au_r, &r, r + n, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE));
    if (n < take && au_w) __atomic_add_fetch(&au_underruns, 1, __ATOMIC_RELAXED);
}

static void au_elapse(void) {
    if (virtual_ms >= 0 || __atomic_load_n(&au_state, __ATOMIC_SEQ_CST) != AU_ABSENT) return;
    int64_t now = mono_ns(), was = __atomic_load_n(&au_clock, __ATOMIC_RELAXED), take = (now - was) * AU_RATE / 1000000000;
    if (take <= 0) return;
    /* the next sound begins when it is pushed */
    __atomic_store_n(&au_clock, au_left() ? was + take * 1000000000 / AU_RATE : now, __ATOMIC_RELAXED);
    if (!au_left()) return;
    au_drain(take > AU_CAP ? AU_CAP : (uint32_t)take);
}

static int32_t f_audio_rate(CbCtx *c) { (void)c; return AU_RATE; }

static int32_t f_audio_queued(CbCtx *c) {
    (void)c;
    au_elapse();
    return (int32_t)au_left();
}

/* takes back what was pushed and is not with the device yet; returns the frames */
static int32_t f_audio_unqueue(CbCtx *c) {
    (void)c;
    au_elapse();
    return (int32_t)(au_w - __atomic_exchange_n(&au_r, au_w, __ATOMIC_SEQ_CST));
}

/* what mixers show the sound as and keep its volume by; the device is opened again for it */
static int name_audio(const char *text) {
    size_t n = strcspn(text, "\n"), k = text[n] ? strlen(text + n + 1) : 64;
    if (n < 1 || n > 63 || k > 63) return CB_E_BADNAME;
    for (const char *p = text; *p; p++) if (((uint8_t)*p < 32 && p != text + n) || *p == 127) return CB_E_BADNAME;
#ifdef CB_SDL
    pthread_mutex_lock(&au_mu);
    if (strncmp(au_name, text, n) || au_name[n] || strcmp(au_role, text + n + 1)) {
        snprintf(au_name, sizeof au_name, "%.*s", (int)n, text);
        strcpy(au_role, text + n + 1);
        au_renamed = 1;
    }
    pthread_mutex_unlock(&au_mu);
#endif
    return 0;
}

static int f_audio_name(CbCtx *c, CbSlice name, CbSlice role) {
    (void)c;
    char both[160];
    int n = cb_textlen(name), k = cb_textlen(role);
    if (n < 1 || n > 63 || k > 63 || memchr(name.p, '\n', (size_t)n)) return CB_E_BADNAME;
    snprintf(both, sizeof both, "%.*s\n%.*s", n, (const char *)name.p, k, (const char *)role.p);
    return name_audio(both);
}

/* from now until the last sample the device took is heard, in microseconds */
static int32_t f_audio_delay_us(CbCtx *c) {
    (void)c;
    if (virtual_ms >= 0 || (headless && !term_in_use()) || __atomic_load_n(&au_state, __ATOMIC_SEQ_CST) == AU_ABSENT) return 0;
    return (int32_t)(speaker_delay_ns() / 1000);
}

/* queues interleaved left/right samples; returns the frames accepted */
static int32_t f_audio_push(CbCtx *c, CbSlice samples) {
    au_elapse();
    const float *src = samples.p;
    uint32_t frames = samples.n / 2;
    uint32_t r = __atomic_load_n(&au_r, __ATOMIC_ACQUIRE), w = au_w;
    uint32_t space = AU_CAP - 4096 - (w - r);           /* the rest may still be on its way out */
    if (frames > space) frames = space;
    c->budget -= frames / 8 + 1;
    for (uint32_t i = 0; i < frames * 2; i++) {
        float v = src[i];
        if (!(v == v)) v = 0;
        if (v > 1) v = 1;
        if (v < -1) v = -1;
        uint32_t at = ((w + i / 2) & (AU_CAP - 1)) * 2 + (i & 1);
        au_ring[at] = v;
        if (au_keep) au_keep[((au_pushed + i / 2) % AU_KEEP) * 2 + (i & 1)] = v;
        float a = v < 0 ? -v : v;
        if (a > au_peak) au_peak = a;
        au_sumsq += (double)v * v;
    }
    au_pushed += frames;
    __atomic_store_n(&au_w, w + frames, __ATOMIC_SEQ_CST);
    if (frames) au_begin();
    return (int32_t)frames;
}

/* after each tick */
void floor_audio_tick(void) {
    if (virtual_ms < 0) { au_elapse(); return; }
    if (__atomic_load_n(&au_state, __ATOMIC_SEQ_CST) == AU_ABSENT) au_drain((uint32_t)(AU_RATE / au_hz));
}

void floor_audio_stats(Buf *b) {
    double secs = (double)au_pushed / AU_RATE;
    int state = __atomic_load_n(&au_state, __ATOMIC_SEQ_CST);
    buf_printf(b, "%llu frames pushed (%.2f s at %d Hz), %d queued, peak %.3f, rms %.3f, %llu underruns, %s\n", (unsigned long long)au_pushed, secs,
               AU_RATE, (int)(au_w - __atomic_load_n(&au_r, __ATOMIC_ACQUIRE)), (double)au_peak, au_pushed ? sqrt(au_sumsq / (double)(au_pushed * 2)) : 0.0,
               (unsigned long long)__atomic_load_n(&au_underruns, __ATOMIC_RELAXED),
               state == AU_OPEN ? speaker_name() : state == AU_ABSENT ? "no sound device, draining virtually" :
               state == AU_CLOSED ? "the sound device is closed until there is something to play" : au_pushed ? "opening the sound device" : "nothing pushed yet");
}

/* writes the last few seconds that were pushed as a 16-bit WAV */
int floor_audio_wav(const char *path) {
#ifdef _WIN32
    FILE *f = cb_fopen(path, "wb");
#else
    FILE *f = fopen(path, "wb");
#endif
    if (!f || !au_keep) { if (f) fclose(f); return -1; }
    uint64_t n = au_pushed < AU_KEEP ? au_pushed : AU_KEEP, first = au_pushed - n;
    uint32_t bytes = (uint32_t)n * 4, u32;
    uint16_t u16;
    fwrite("RIFF", 1, 4, f); u32 = 36 + bytes; fwrite(&u32, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); u32 = 16; fwrite(&u32, 4, 1, f);
    u16 = 1; fwrite(&u16, 2, 1, f); u16 = 2; fwrite(&u16, 2, 1, f);
    u32 = AU_RATE; fwrite(&u32, 4, 1, f); u32 = AU_RATE * 4; fwrite(&u32, 4, 1, f);
    u16 = 4; fwrite(&u16, 2, 1, f); u16 = 16; fwrite(&u16, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
    for (uint64_t i = 0; i < n * 2; i++) {
        int16_t s = (int16_t)(au_keep[((first + i / 2) % AU_KEEP) * 2 + (i & 1)] * 32767.0f);
        fwrite(&s, 2, 1, f);
    }
    fclose(f);
    return 0;
}

/* ---- keyboard and mouse ----
 * The window thread records what happens as it happens. Just before each tick
 * the game thread takes a snapshot, so a tick sees one consistent state and
 * nothing that happened between two ticks is lost: a key tapped and released
 * within one tick still reads as pressed, and as held for that tick.
 *
 * Every key is known twice: by the symbol it produces in the user's layout
 * (which[0], for "press I for the inventory") and by where it sits on a US
 * keyboard (which[1], for WASD-style movement on any layout). */
#define NBUTTONS 8
typedef struct {
    uint8_t held[2][CBK_COUNT], pressed[2][CBK_COUNT], released[2][CBK_COUNT], typed[2][CBK_COUNT];
    uint8_t btn[NBUTTONS], btn_pressed[NBUTTONS], btn_released[NBUTTONS];
    float x, y;                 /* the pointer, in buffer pixels */
    float dx, dy;               /* how far it moved */
    float wheel_x, wheel_y;
    int inside, focused;
    char text[256];             /* what was typed, as UTF-8 */
    int ntext;
    char compose[256];          /* what an input method is still putting together */
    int ncompose, compose_at;
} Input;
static Input pending = { .focused = 1 }, in = { .focused = 1 };
static pthread_mutex_t in_mu = PTHREAD_MUTEX_INITIALIZER;
static int want_capture, want_cursor = 1;       /* asked for by the game, applied by the window thread */

static void bump(uint8_t *n) { if (*n < 255) (*n)++; }

/* The same input again as a list, for programs to which the order matters
 * (input_next): what came before the tick, oldest first. A tick has all of
 * its own events or none of the older ones: what it does not take is gone at
 * the next, like every other kind of input. */
enum { EV_KEY = 1, EV_KEY_UP, EV_TEXT, EV_MOUSE, EV_BUTTON, EV_BUTTON_UP, EV_WHEEL, EV_FOCUS, EV_LOST };
enum { MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4, MOD_CMD = 8, MOD_CAPS = 16, MOD_NUM = 32 };
enum { WHEEL_STEPS, WHEEL_TOUCH, WHEEL_GLIDE, WHEEL_END };
#define MAX_EVENTS 4096
typedef struct { int32_t v[9]; } Event;
static Event coming[MAX_EVENTS], events[MAX_EVENTS];    /* being gathered (in_mu); this tick's (game thread) */
static int ncoming, nlost, nevents, event_at;
static int now_mods;                    /* held right now, by the events seen so far (in_mu) */
static int32_t at_x, at_y;              /* the pointer, in window pixels (in_mu) */
static int takes_events, takes_text;    /* the program has called input_next, text_input */
static int32_t f_time_ms(CbCtx *c);

/* callers hold in_mu */
static Event *in_event(int kind, int a, int b, int mods, int d, int e, int f) {
    if (ncoming == MAX_EVENTS) { nlost++; return NULL; }
    Event *ev = &coming[ncoming++];
    *ev = (Event){ { kind, a, b, mods, d, e, f, f_time_ms(NULL) } };
    return ev;
}

/* typed text, one event for each character; bytes that are not UTF-8 are passed over */
static void in_event_text(const char *s, int mods) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int n = *p < 0x80 ? 0 : *p >= 0xC2 && *p < 0xE0 ? 1 : *p >= 0xE0 && *p < 0xF0 ? 2 : *p >= 0xF0 && *p < 0xF5 ? 3 : -1;
        if (n < 0) { p++; continue; }
        int32_t u = n == 0 ? *p : *p & (0x3F >> n);
        p++;
        int bad = 0;
        for (int i = 0; i < n; i++) {
            if ((*p & 0xC0) != 0x80) { bad = 1; break; }
            u = u << 6 | (*p++ & 0x3F);
        }
        if (bad || (n == 2 && (u < 0x800 || (u >= 0xD800 && u < 0xE000))) || (n == 3 && (u < 0x10000 || u > 0x10FFFF))) continue;
        in_event(EV_TEXT, u, 0, mods, 0, u, u);
    }
}

/* the next event of this tick: its numbers in ev, or false when there are no more */
static int32_t f_input_next(CbCtx *c, CbSlice ev) {
    if (!__atomic_load_n(&takes_events, __ATOMIC_RELAXED)) {
        __atomic_store_n(&takes_events, 1, __ATOMIC_RELAXED);
        floor_wake();                   /* the window thread sees to what only these events need */
    }
    if (event_at >= nevents) return 0;
    c->budget -= 1;
    const Event *e = &events[event_at++];
    uint32_t n = ev.n < 9 ? ev.n : 9;
    memcpy(ev.p, e->v, n * sizeof(int32_t));
    if (ev.n > n) memset((int32_t *)ev.p + n, 0, (ev.n - n) * sizeof(int32_t));
    return 1;
}

/* callers hold in_mu */
static void in_key(int which, int code, int down, int repeat) {
    if (code < 0 || code >= CBK_COUNT) return;
    if (down) {
        if (!repeat) {
            pending.held[which][code] = 1;
            bump(&pending.pressed[which][code]);
        }
        bump(&pending.typed[which][code]);
    } else {
        if (pending.held[which][code]) bump(&pending.released[which][code]);
        pending.held[which][code] = 0;
    }
}

static void in_text(const char *s) {
    size_t n = strlen(s), room = sizeof pending.text - (size_t)pending.ntext;
    if (n > room) n = room;
    memcpy(pending.text + pending.ntext, s, n);
    pending.ntext += (int)n;
}

static void in_button(int b, int down) {
    if (b < 1 || b >= NBUTTONS) return;
    if (down && !pending.btn[b]) bump(&pending.btn_pressed[b]);
    if (!down && pending.btn[b]) bump(&pending.btn_released[b]);
    pending.btn[b] = (uint8_t)(down != 0);
}

static void in_move(float x, float y, float dx, float dy) {
    pending.x = x;
    pending.y = y;
    pending.dx += dx;
    pending.dy += dy;
}

/* the game thread, just before a tick */
/* The game's loop is about to run the ticks that are due: one, or more when it
 * is catching up. Their time counts from the display's refresh they belong to
 * (floor_wait_vblank has noted it), or from now when a timer paces the game. */
void floor_ticks_begin(int by_display) { if (!by_display) clock_gettime(CLOCK_MONOTONIC, &tick_t0); }
void floor_ticks_at(double ms) { tick_t0 = (struct timespec){ (time_t)(ms / 1000), (long)(fmod(ms, 1000) * 1e6) }; }

static int ticks_behind;
void floor_set_behind(int n) { ticks_behind = n; }
static int32_t f_ticks_behind(CbCtx *c) { (void)c; return ticks_behind; }

void floor_input_tick(void) {
    pthread_mutex_lock(&in_mu);
    in = pending;
    nevents = ncoming;
    event_at = 0;
    memcpy(events, coming, (size_t)ncoming * sizeof *events);
    if (nlost) {                        /* the list was full: the last thing in it says how much is missing */
        events[nevents - 1] = (Event){ { EV_LOST, nlost + 1, 0, now_mods, 0, 0, 0, events[nevents - 1].v[7] } };
        nlost = 0;
    }
    ncoming = 0;
    memset(pending.pressed, 0, sizeof pending.pressed);
    memset(pending.released, 0, sizeof pending.released);
    memset(pending.typed, 0, sizeof pending.typed);
    memset(pending.btn_pressed, 0, sizeof pending.btn_pressed);
    memset(pending.btn_released, 0, sizeof pending.btn_released);
    pending.dx = pending.dy = pending.wheel_x = pending.wheel_y = 0;
    pending.ntext = 0;
    pthread_mutex_unlock(&in_mu);
    for (int w = 0; w < 2; w++)
        for (int k = 0; k < CBK_COUNT; k++)
            if (in.pressed[w][k]) in.held[w][k] = 1;
    for (int b = 0; b < NBUTTONS; b++)
        if (in.btn_pressed[b]) in.btn[b] = 1;
}

/* KEY_SHIFT and its kind mean "either side" */
static int key_query(uint8_t table[2][CBK_COUNT], int which, int32_t code) {
    if (code >= CBK_SHIFT && code <= CBK_CMD) {
        int left = CBK_LSHIFT + (code - CBK_SHIFT) * 2;
        return table[which][left] || table[which][left + 1];
    }
    return code >= 0 && code < CBK_COUNT ? table[which][code] != 0 : 0;
}

static int32_t f_key(CbCtx *c, int32_t code) { (void)c; return key_query(in.held, 0, code); }
static int32_t f_key_pressed(CbCtx *c, int32_t code) { (void)c; return key_query(in.pressed, 0, code); }
static int32_t f_key_released(CbCtx *c, int32_t code) { (void)c; return key_query(in.released, 0, code); }
static int32_t f_key_typed(CbCtx *c, int32_t code) { (void)c; return key_query(in.typed, 0, code); }
static int32_t f_key_pos(CbCtx *c, int32_t code) { (void)c; return key_query(in.held, 1, code); }
static int32_t f_key_pos_pressed(CbCtx *c, int32_t code) { (void)c; return key_query(in.pressed, 1, code); }
static int32_t f_key_pos_released(CbCtx *c, int32_t code) { (void)c; return key_query(in.released, 1, code); }

static int32_t f_text_input(CbCtx *c, CbSlice dst) {
    (void)c;
    __atomic_store_n(&takes_text, 1, __ATOMIC_RELAXED);
    uint32_t n = (uint32_t)in.ntext < dst.n ? (uint32_t)in.ntext : dst.n;
    memcpy(dst.p, in.text, n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}

/* the text an input method is still putting together, to be shown at the cursor but not taken yet */
static int32_t f_compose_text(CbCtx *c, CbSlice dst) {
    (void)c;
    uint32_t n = (uint32_t)in.ncompose < dst.n ? (uint32_t)in.ncompose : dst.n;
    memcpy(dst.p, in.compose, n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}
static int32_t f_compose_cursor(CbCtx *c) { (void)c; return in.compose_at; }

static int32_t f_mouse_x(CbCtx *c) { (void)c; return (int32_t)floorf(in.x); }
static int32_t f_mouse_y(CbCtx *c) { (void)c; return (int32_t)floorf(in.y); }
static int32_t f_mouse_down(CbCtx *c) { (void)c; return in.btn[1]; }
static int32_t f_mouse_button(CbCtx *c, int32_t b) { (void)c; return b >= 1 && b < NBUTTONS ? in.btn[b] : 0; }
static int32_t f_mouse_pressed(CbCtx *c, int32_t b) { (void)c; return b >= 1 && b < NBUTTONS ? in.btn_pressed[b] != 0 : 0; }
static int32_t f_mouse_released(CbCtx *c, int32_t b) { (void)c; return b >= 1 && b < NBUTTONS ? in.btn_released[b] != 0 : 0; }
static float f_mouse_u(CbCtx *c) { (void)c; return in.x / (float)fbw; }
static float f_mouse_v(CbCtx *c) { (void)c; return in.y / (float)fbh; }
static int32_t f_mouse_inside(CbCtx *c) { (void)c; return in.inside; }
static float f_mouse_dx(CbCtx *c) { (void)c; return in.dx; }
static float f_mouse_dy(CbCtx *c) { (void)c; return in.dy; }
static float f_wheel_x(CbCtx *c) { (void)c; return in.wheel_x; }
static float f_wheel_y(CbCtx *c) { (void)c; return in.wheel_y; }
static int32_t f_window_focused(CbCtx *c) { (void)c; return in.focused; }

static void f_mouse_capture(CbCtx *c, int32_t on) {
    (void)c;
    if (__atomic_exchange_n(&want_capture, on != 0, __ATOMIC_RELAXED) != (on != 0)) floor_wake();
}

static void f_mouse_show(CbCtx *c, int32_t on) {
    (void)c;
    if (__atomic_exchange_n(&want_cursor, on != 0, __ATOMIC_RELAXED) != (on != 0)) floor_wake();
}

/* ---- the window's title, the pointer's shape, asking for attention ----
 * Asked for by the game, done by the window thread. */
static pthread_mutex_t title_mu = PTHREAD_MUTEX_INITIALIZER;
static char *title_text;                /* the newest title not yet on the window */
static int title_new, want_shape, want_attention;
static int32_t window_scale = 1000;     /* window pixels per point, in thousandths */

static void f_window_title(CbCtx *c, CbSlice text) {
    int n = cb_textlen(text);
    if (n > 4096) n = 4096;
    c->budget -= 100;
    char *t = malloc((size_t)n + 1);
    if (!t) return;
    memcpy(t, text.p, (size_t)n);
    t[n] = 0;
    pthread_mutex_lock(&title_mu);
    int same = title_text && !strcmp(title_text, t);
    char *old = same ? t : title_text;
    if (!same) { title_text = t; title_new = 1; }
    pthread_mutex_unlock(&title_mu);
    free(old);
    if (!same) floor_wake();
}

/* for a handover to another holder (upgrade.h) */
const char *floor_title(void) { return title_text; }
int floor_shape(void) { return want_shape; }
void floor_dress(const char *title, int shape) {
    CbCtx c = { 0 };
    if (title) f_window_title(&c, (CbSlice){ (void *)title, (uint32_t)strlen(title) });
    want_shape = shape < 0 || shape > 2 ? 0 : shape;
}

/* 0 the arrow, 1 the bar over text, 2 the hand over a link */
static void f_mouse_shape(CbCtx *c, int32_t shape) {
    (void)c;
    if (shape < 0 || shape > 2) shape = 0;
    if (__atomic_exchange_n(&want_shape, shape, __ATOMIC_RELAXED) != shape) floor_wake();
}

/* the window asks to be looked at, until it is; nothing if it has the focus already */
static void f_window_attention(CbCtx *c) {
    (void)c;
    __atomic_store_n(&want_attention, 1, __ATOMIC_RELAXED);
    floor_wake();
}

/* ---- the window's place and kind ----
 * Sizes and places are in the display's real pixels, as window_width gives them. */
enum { ASK_SIZE = 1, ASK_MOVE = 2, ASK_FIXED = 4, ASK_MIN = 8, ASK_CLASS = 16, ASK_AREA = 32, ASK_OPTION = 64, ASK_OPACITY = 128, ASK_STEPS = 256, ASK_FULLSCREEN = 512 };
typedef struct { int what, w, h, x, y, fixed, min_w, min_h, step_w, step_h, option, clear, fullscreen; int32_t area[4]; char instance[64], kind[64]; } Asks;
static Asks asks;                       /* guarded by title_mu; `what` says which the window thread has yet to do */
static int want_shown = 1;
#if defined(CB_SDL) && defined(_WIN32)
static int want_raise;
#endif
static int in_fullscreen;               /* last reported by the window thread */
static int seen = 1;                    /* whether any of the window can be seen, as far as the window system says */

static void ask(int what, void (*set)(Asks *, const int32_t *), const int32_t *v) {
    pthread_mutex_lock(&title_mu);
    set(&asks, v);
    asks.what |= what;
    pthread_mutex_unlock(&title_mu);
    floor_wake();
}
static void ask_size(Asks *a, const int32_t *v) { a->w = v[0]; a->h = v[1]; }
static void ask_move(Asks *a, const int32_t *v) { a->x = v[0]; a->y = v[1]; }
static void ask_min(Asks *a, const int32_t *v) { a->min_w = v[0]; a->min_h = v[1]; }
static void ask_steps(Asks *a, const int32_t *v) { a->step_w = v[0]; a->step_h = v[1]; }
static void ask_fullscreen(Asks *a, const int32_t *v) { a->fullscreen = v[0]; }
static void ask_fixed(Asks *a, const int32_t *v) { a->fixed = v[0]; }
static void ask_option(Asks *a, const int32_t *v) { a->option = v[0]; }
static void ask_opacity(Asks *a, const int32_t *v) { a->clear = v[0]; }
static void ask_area(Asks *a, const int32_t *v) { memcpy(a->area, v, sizeof a->area); }

static int within(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void f_window_resize(CbCtx *c, int32_t w, int32_t h) { (void)c; ask(ASK_SIZE, ask_size, (int32_t[]){ within(w, 1, 16384), within(h, 1, 16384) }); }
static void f_window_move(CbCtx *c, int32_t x, int32_t y) { (void)c; ask(ASK_MOVE, ask_move, (int32_t[]){ within(x, -32768, 32767), within(y, -32768, 32767) }); }
static void f_window_min_size(CbCtx *c, int32_t w, int32_t h) { (void)c; ask(ASK_MIN, ask_min, (int32_t[]){ within(w, 1, 16384), within(h, 1, 16384) }); }
static void f_window_steps(CbCtx *c, int32_t w, int32_t h) { (void)c; ask(ASK_STEPS, ask_steps, (int32_t[]){ within(w, 1, 16384), within(h, 1, 16384) }); }
static void f_window_resizable(CbCtx *c, int32_t on) { (void)c; ask(ASK_FIXED, ask_fixed, (int32_t[]){ !on }); }
static void f_option_is_alt(CbCtx *c, int32_t on) { (void)c; ask(ASK_OPTION, ask_option, (int32_t[]){ on != 0 }); }
static void f_window_opacity(CbCtx *c, float a) { (void)c; ask(ASK_OPACITY, ask_opacity, (int32_t[]){ 1000 - (a > 0 ? a < 1 ? (int32_t)(a * 1000 + 0.5f) : 1000 : 0) }); }
static void f_window_text_area(CbCtx *c, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c;
    int32_t v[4] = { x, y, w, h };
    pthread_mutex_lock(&title_mu);
    int same = !memcmp(asks.area, v, sizeof v);         /* a program says so whenever its cursor may have moved */
    pthread_mutex_unlock(&title_mu);
    if (same) return;
    /* While text runs by, the window thread is not woken for each: it hears of the last with whatever wakes it next. */
    static double told;
    double now = (double)mono_ns() / 1e6;
    pthread_mutex_lock(&title_mu);
    ask_area(&asks, v);
    asks.what |= ASK_AREA;
    pthread_mutex_unlock(&title_mu);
    if (now - told > 50) { told = now; floor_wake(); }
}

static void f_window_fullscreen(CbCtx *c, int32_t on) {
    (void)c;
    if (!headless) ask(ASK_FULLSCREEN, ask_fullscreen, (int32_t[]){ on != 0 });
}

static int32_t f_window_is_fullscreen(CbCtx *c) {
    (void)c;
    return __atomic_load_n(&in_fullscreen, __ATOMIC_RELAXED);
}

static void f_window_show(CbCtx *c, int32_t on) {
    (void)c;
    if (__atomic_exchange_n(&want_shown, on != 0, __ATOMIC_RELAXED) != (on != 0)) floor_wake();
}

static int32_t screen_w, screen_h;      /* all displays together, in real pixels */
static int32_t f_screen_width(CbCtx *c) { (void)c; return __atomic_load_n(&screen_w, __ATOMIC_RELAXED); }
static int32_t f_screen_height(CbCtx *c) { (void)c; return __atomic_load_n(&screen_h, __ATOMIC_RELAXED); }

int floor_window_seen(void) { return !headless && __atomic_load_n(&seen, __ATOMIC_RELAXED); }
static int32_t f_window_visible(CbCtx *c) { (void)c; return headless || __atomic_load_n(&seen, __ATOMIC_RELAXED); }

/* what window managers know the window by (X11's WM_CLASS) */
static int f_window_class(CbCtx *c, CbSlice instance, CbSlice kind) {
    (void)c;
    CbSlice both[2] = { instance, kind };
    char name[2][64];
    for (int i = 0; i < 2; i++) {
        int n = cb_textlen(both[i]);
        const uint8_t *p = both[i].p;
        if (n < 1 || n > 63) return CB_E_BADNAME;
        for (int j = 0; j < n; j++) if (p[j] < 32 || p[j] == 127) return CB_E_BADNAME;
        memcpy(name[i], p, (size_t)n);
        name[i][n] = 0;
    }
    pthread_mutex_lock(&title_mu);
    memcpy(asks.instance, name[0], 64);
    memcpy(asks.kind, name[1], 64);
    asks.what |= ASK_CLASS;
    pthread_mutex_unlock(&title_mu);
    floor_wake();
    return 0;
}

/* for a handover to another holder (upgrade.h): all of it as text, which the other end asks for again */
int floor_hidden(void) { return !headless && !__atomic_load_n(&want_shown, __ATOMIC_RELAXED); }
const char *floor_asked(int i) {
    static char out[160];
    pthread_mutex_lock(&title_mu);
    Asks a = asks;
    pthread_mutex_unlock(&title_mu);
    *out = 0;
    if (i == 0 && *a.kind) snprintf(out, sizeof out, "%s\n%s", a.instance, a.kind);
    if (i == 1) snprintf(out, sizeof out, "%d %d %d %d %d", a.min_w, a.min_h, a.fixed, a.option,
                         a.what & ASK_FULLSCREEN ? a.fullscreen : f_window_is_fullscreen(NULL));
#ifdef CB_SDL
    pthread_mutex_lock(&au_mu);
    if (i == 2) snprintf(out, sizeof out, "%s\n%s", au_name, au_role);
    pthread_mutex_unlock(&au_mu);
#endif
    return *out ? out : NULL;
}
void floor_ask_again(int i, const char *text) {
    if (i == 0) {
        size_t n = strcspn(text, "\n");
        if (text[n]) f_window_class(NULL, (CbSlice){ (void *)text, (uint32_t)n }, (CbSlice){ (void *)(text + n + 1), (uint32_t)strlen(text + n + 1) });
        return;
    }
    if (i == 2) { name_audio(text); return; }
    int w = 0, h = 0, fixed = 0, option = 0, full = 0;
    if (sscanf(text, "%d %d %d %d %d", &w, &h, &fixed, &option, &full) < 4) return;
    if (full) f_window_fullscreen(NULL, 1);
    if (w > 0) f_window_min_size(NULL, w, h);
    if (fixed) f_window_resizable(NULL, 0);
    if (option) f_option_is_alt(NULL, 1);
}

/* the number other programs know the window by (X11, macOS, Windows); 0 if there is none */
static int32_t window_number;
static int32_t f_window_id(CbCtx *c) { (void)c; return window_number; }

static float f_window_scale(CbCtx *c) { (void)c; return (float)__atomic_load_n(&window_scale, __ATOMIC_RELAXED) / 1000.0f; }

/* input from outside the window: `cbang key`, `cbang mouse`, ... */
static int mod_bit(int code) {
    return code == CBK_LSHIFT || code == CBK_RSHIFT ? MOD_SHIFT : code == CBK_LCTRL || code == CBK_RCTRL ? MOD_CTRL :
           code == CBK_LALT || code == CBK_RALT ? MOD_ALT : code == CBK_LCMD || code == CBK_RCMD ? MOD_CMD : 0;
}

void floor_set_key(int code, int down) {
    pthread_mutex_lock(&in_mu);
    int repeat = down && code >= 0 && code < CBK_COUNT && pending.held[0][code];
    in_key(0, code, down, 0);
    in_key(1, code, down, 0);
    int bit = mod_bit(code);
    if (bit && down) now_mods |= bit;
    if (bit && !down && !pending.held[0][code ^ 1]) now_mods &= ~bit;       /* the other side may still be down */
    int plain = code >= 'A' && code <= 'Z' ? code + 32 : code >= 32 && code < 127 ? code : 0;
    int typed = code >= 'A' && code <= 'Z' && (now_mods & MOD_SHIFT) ? code : plain;
    in_event(down ? EV_KEY : EV_KEY_UP, code, code, now_mods, repeat, plain, typed);
    pthread_mutex_unlock(&in_mu);
    cb_notify();
}

/* buffer pixels to the window's */
static void picture_to_window(float x, float y, int32_t *px, int32_t *py);

void floor_set_mouse(float x, float y) {
    int32_t px, py;
    picture_to_window(x, y, &px, &py);
    pthread_mutex_lock(&in_mu);
    in_move(x, y, x - pending.x, y - pending.y);
    pending.inside = x >= 0 && y >= 0 && x < (float)fbw && y < (float)fbh;
    in_event(EV_MOUSE, px - at_x, py - at_y, now_mods, 0, px, py);
    at_x = px;
    at_y = py;
    pthread_mutex_unlock(&in_mu);
    cb_notify();
}

void floor_set_button(int button, int down) {
    pthread_mutex_lock(&in_mu);
    static int last, clicks, x, y, at;
    if (down) {
        int now = f_time_ms(NULL);
        clicks = button == last && now - at < 500 && abs(at_x - x) < 6 && abs(at_y - y) < 6 ? clicks + 1 : 1;
        last = button;
        x = at_x;
        y = at_y;
        at = now;
    }
    in_button(button, down);
    in_event(down ? EV_BUTTON : EV_BUTTON_UP, button, 0, now_mods, clicks, at_x, at_y);
    pthread_mutex_unlock(&in_mu);
    cb_notify();
}

static int thousandths(double v) { return v > 2e6 ? 2000000000 : v < -2e6 ? -2000000000 : (int)lround(v * 1000); }

void floor_add_wheel(float dx, float dy) {
    pthread_mutex_lock(&in_mu);
    pending.wheel_x += dx;
    pending.wheel_y += dy;
    in_event(EV_WHEEL, thousandths(dx), thousandths(dy), now_mods, WHEEL_STEPS, at_x, at_y);
    pthread_mutex_unlock(&in_mu);
    cb_notify();
}

void floor_add_text(const char *text) {
    pthread_mutex_lock(&in_mu);
    in_text(text);
    in_event_text(text, now_mods);
    pthread_mutex_unlock(&in_mu);
    cb_notify();
}

/* Microseconds since this tick was due to begin: since the display's refresh
 * it belongs to (or the timer's beat the game's loop woke on). For work that
 * must fit in what is left of the tick. A tick that begins late, because the
 * one before it ran long, finds that much of its time already gone, and so
 * the game is back in step a tick later. 0 where ticks are not timed (no
 * window: the clock stands still within a tick there, so the same steps
 * always give the same result, unless CBANG_PROFILE_CLOCK is set to 1). */
static int32_t f_tick_us(CbCtx *c) {
    (void)c;
    if ((virtual_ms >= 0 && !profile_clock) || !tick_t0.tv_sec) return 0;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t us = (int64_t)(now.tv_sec - tick_t0.tv_sec) * 1000000 + (now.tv_nsec - tick_t0.tv_nsec) / 1000;
    return us < 0 ? 0 : us > 2000000000 ? 2000000000 : (int32_t)us;
}

static int64_t f_time_us(CbCtx *c);

/* The refresh this tick belongs to, on time_us's clock. News of one that came sooner than usual is no reason
 * to move its time: it may lie a little ahead. */
static int64_t f_frame_us(CbCtx *c) {
    if ((virtual_ms >= 0 && !profile_clock) || !tick_t0.tv_sec) return f_time_us(c);
    return (int64_t)(tick_t0.tv_sec - t0.tv_sec) * 1000000 + (tick_t0.tv_nsec - t0.tv_nsec) / 1000;
}

static int32_t f_time_ms(CbCtx *c) {
    (void)c;
    if (virtual_ms >= 0) return (int32_t)virtual_ms;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int32_t)((now.tv_sec - t0.tv_sec) * 1000 + (now.tv_nsec - t0.tv_nsec) / 1000000);
}

/* microseconds since the program started, for measuring; unlike time_ms it does not run over after some weeks */
static int64_t f_time_us(CbCtx *c) {
    (void)c;
    if (virtual_ms >= 0 && !profile_clock) return virtual_ms * 1000;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)(now.tv_sec - t0.tv_sec) * 1000000 + (now.tv_nsec - t0.tv_nsec) / 1000;
}

static int32_t f_rand(CbCtx *c) {
    (void)c;
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return (int32_t)(rng & 0x7FFFFFFFu);
}

/* ---- the boot picture ----
 * From the moment the window opens until the program's first frame, while the
 * program is still being compiled and while its first ticks draw nothing, the
 * window shows changeable/assets/boot.ppm (a binary PPM, P6, 8 bits), or black.
 * It covers the window, keeping its shape: what does not fit is cut off
 * equally on both sides. It is read from the live directory, not the asset
 * snapshot, which does not exist yet when the window opens. */
static uint32_t *boot_px;               /* the picture as read, 0xFFRRGGBB */
static int boot_w, boot_h;
static int boot_tell = -1;              /* test hook: say when each was, on stderr */

static double mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

#ifdef CB_SDL
/* the presenter put the boot picture (first) or one of the program's frames on the window */
static void boot_shown(int is_boot) {
    double now = mono_ms(), *at = is_boot ? &boot_at : &first_at;
    pthread_mutex_lock(&stats_mu);
    int first = *at == 0;
    if (first) *at = now;
    pthread_mutex_unlock(&stats_mu);
    if (first && boot_tell > 0) fprintf(stderr, "cbang: %s on the window %.0f ms after start\n", is_boot ? "boot picture" : "first frame", now - started_ms);
}
#endif

static int ppm_number(const unsigned char *d, size_t n, size_t *at) {
    for (;;) {                          /* whitespace and # comments */
        while (*at < n && (d[*at] == ' ' || d[*at] == '\t' || d[*at] == '\n' || d[*at] == '\r')) (*at)++;
        if (*at < n && d[*at] == '#') { while (*at < n && d[*at] != '\n') (*at)++; continue; }
        break;
    }
    long v = 0;
    int digits = 0;
    while (*at < n && d[*at] >= '0' && d[*at] <= '9' && digits < 6) v = v * 10 + (d[(*at)++] - '0'), digits++;
    return digits && (*at >= n || !(d[*at] >= '0' && d[*at] <= '9')) ? (int)v : -1;
}

static char *boot_path(const char *dir) {
#ifdef _WIN32
    if (cb_bundle()) {
        CompileResult res = { 0 };
        char id[17];
        if (cb_load_bundle(dir, &res, id)) return NULL;
        Manifest *m = cb_manifest_load(dir, id);
        const Asset *a = cb_manifest_find(m, "boot.ppm");
        char *path = a && strspn(a->hash, "0123456789abcdef") == 32 ? xfmt("%s/binary/assets/%s", dir, a->hash) : NULL;
        cb_manifest_free(m);
        return path;
    }
#endif
    return xfmt("%s/changeable/assets/boot.ppm", dir);
}

static void boot_load(const char *dir) {
    char *path = boot_path(dir);
    if (!path) return;
    size_t n = 0;
    unsigned char *d = (unsigned char *)read_file(path, &n);
    if (!d) { free(path); return; }
    size_t at = 2;
    int w = -1, h = -1, max = -1;
    if (n > 2 && d[0] == 'P' && d[1] == '6') {
        w = ppm_number(d, n, &at);
        h = ppm_number(d, n, &at);
        max = ppm_number(d, n, &at);
    }
    at++;                               /* the one whitespace character before the pixels */
    if (w < 1 || h < 1 || w > 8192 || h > 8192 || max != 255 || at > n || n - at < (size_t)w * (size_t)h * 3) {
        fprintf(stderr, "cbang: %s is not a binary 8-bit PPM (P6, 255) of at most 8192x8192; the window stays black until the first frame\n", path);
        free(path);
        free(d);
        return;
    }
    free(path);
    boot_px = malloc((size_t)w * (size_t)h * sizeof *boot_px);
    if (boot_px) {
        const unsigned char *p = d + at;
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++, p += 3) boot_px[i] = 0xFF000000u | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        boot_w = w;
        boot_h = h;
    }
    free(d);
}

#ifdef CB_SDL
/* The boot picture made exactly w x h, covering, each pixel the nearest of
 * the picture's (pixel art at a whole multiple stays exact). Into *out (grown
 * as needed); the presenter's only. */
static void boot_cover(int w, int h, uint32_t **out, size_t *cap) {
    size_t need = (size_t)w * (size_t)h;
    if (need > *cap) {
        uint32_t *p = realloc(*out, need * sizeof *p);
        if (!p) return;
        *out = p;
        *cap = need;
    }
    uint32_t *dst = *out;
    double s = (double)w / boot_w > (double)h / boot_h ? (double)w / boot_w : (double)h / boot_h;
    double ox = (boot_w - w / s) * 0.5, oy = (boot_h - h / s) * 0.5;
    int *col = malloc((size_t)w * sizeof *col);
    if (!col) return;
    for (int x = 0; x < w; x++) {
        int sx = (int)floor(ox + (x + 0.5) / s);
        col[x] = sx < 0 ? 0 : sx >= boot_w ? boot_w - 1 : sx;
    }
    for (int y = 0; y < h; y++) {
        int sy = (int)floor(oy + (y + 0.5) / s);
        if (sy < 0) sy = 0;
        if (sy >= boot_h) sy = boot_h - 1;
        const uint32_t *row = boot_px + (size_t)sy * boot_w;
        uint32_t *o = dst + (size_t)y * w;
        for (int x = 0; x < w; x++) o[x] = row[col[x]];
    }
    free(col);
}
#endif

/* the wall clock in the machine's time zone: year, month 1-12, day 1-31, hour, minute, second, as many as dst holds */
static void f_local_time(CbCtx *c, CbSlice dst) {
    (void)c;
    time_t now = time(NULL);
    struct tm t;
    memset(&t, 0, sizeof t);
#ifdef _WIN32
    if (localtime_s(&t, &now)) memset(&t, 0, sizeof t);
#else
    if (!localtime_r(&now, &t)) memset(&t, 0, sizeof t);
#endif
    int32_t v[6] = { t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec };
    int32_t *out = dst.p;
    for (uint32_t i = 0; i < dst.n && i < 6; i++) out[i] = v[i];
}

/* milliseconds since 1970 in UTC, for dates that other machines wrote: certificates, messages */
static int64_t f_utc_ms(CbCtx *c) {
    (void)c;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* the system's secure random bytes. All of dst or an Error: never something weaker in their place */
static int f_random_bytes(CbCtx *c, CbSlice dst) {
    uint8_t *p = dst.p;
    c->budget -= dst.n / 64 + 20;
#ifdef _WIN32
    if (dst.n && BCryptGenRandom(NULL, p, dst.n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        memset(p, 0, dst.n);
        return CB_E_IO;
    }
#else
    for (uint32_t at = 0; at < dst.n; ) {
        size_t n = dst.n - at < 256 ? dst.n - at : 256;     /* what getentropy gives at once */
        if (getentropy(p + at, n)) {
            memset(p, 0, dst.n);
            return CB_E_IO;
        }
        at += (uint32_t)n;
    }
#endif
    return 0;
}

void floor_fill_host(CbHost *h) {
    h->width = f_width;
    h->height = f_height;
    h->clear = f_clear;
    h->pixel = f_pixel;
    h->rect = f_rect;
    h->key = f_key;
    h->mouse_x = f_mouse_x;
    h->mouse_y = f_mouse_y;
    h->mouse_down = f_mouse_down;
    h->key_pressed = f_key_pressed;
    h->key_released = f_key_released;
    h->key_typed = f_key_typed;
    h->key_pos = f_key_pos;
    h->key_pos_pressed = f_key_pos_pressed;
    h->key_pos_released = f_key_pos_released;
    h->text_input = f_text_input;
    h->mouse_button = f_mouse_button;
    h->mouse_pressed = f_mouse_pressed;
    h->mouse_released = f_mouse_released;
    h->mouse_u = f_mouse_u;
    h->mouse_v = f_mouse_v;
    h->mouse_inside = f_mouse_inside;
    h->mouse_dx = f_mouse_dx;
    h->mouse_dy = f_mouse_dy;
    h->wheel_x = f_wheel_x;
    h->wheel_y = f_wheel_y;
    h->mouse_capture = f_mouse_capture;
    h->mouse_show = f_mouse_show;
    h->window_focused = f_window_focused;
    h->time_ms = f_time_ms;
    h->tick_us = f_tick_us;
    h->ticks_behind = f_ticks_behind;
    h->rand = f_rand;
    h->blit = f_blit;
    h->audio_rate = f_audio_rate;
    h->audio_queued = f_audio_queued;
    h->audio_push = f_audio_push;
    h->audio_unqueue = f_audio_unqueue;
    h->audio_name = f_audio_name;
    h->audio_delay_us = f_audio_delay_us;
    h->local_time = f_local_time;
    h->input_next = f_input_next;
    h->window_title = f_window_title;
    h->mouse_shape = f_mouse_shape;
    h->window_attention = f_window_attention;
    h->window_scale = f_window_scale;
    h->window_id = f_window_id;
    h->window_show = f_window_show;
    h->window_fullscreen = f_window_fullscreen;
    h->window_is_fullscreen = f_window_is_fullscreen;
    h->window_opacity = f_window_opacity;
    h->window_steps = f_window_steps;
    h->screen_width = f_screen_width;
    h->screen_height = f_screen_height;
    h->window_visible = f_window_visible;
    h->window_resize = f_window_resize;
    h->window_move = f_window_move;
    h->window_resizable = f_window_resizable;
    h->window_min_size = f_window_min_size;
    h->window_class = f_window_class;
    h->window_text_area = f_window_text_area;
    h->compose_text = f_compose_text;
    h->compose_cursor = f_compose_cursor;
    h->option_is_alt = f_option_is_alt;
    h->time_us = f_time_us;
    h->frame_us = f_frame_us;
    h->random_bytes = f_random_bytes;
    h->utc_ms = f_utc_ms;
    gpu_fill_host(h);
    desk_fill_host(h);
}

#if defined(CB_SDL) && defined(__APPLE__)
/* --bare: the picture has the whole window, with nothing of the system's over it */
static void dress_nswindow(id w, int bare, int width, int height) {
    if (!w || !bare) return;
#define TELL(type, name, value) ((void (*)(id, SEL, type))objc_msgSend)(w, sel_registerName(name), value)
    unsigned long style = ((unsigned long (*)(id, SEL))objc_msgSend)(w, sel_registerName("styleMask"));
    TELL(unsigned long, "setStyleMask:", style | 1ul << 15);    /* NSWindowStyleMaskFullSizeContentView */
    TELL(BOOL, "setTitlebarAppearsTransparent:", YES);
    TELL(long, "setTitleVisibility:", 1);                       /* NSWindowTitleHidden */
    TELL(BOOL, "setMovable:", YES);
    TELL(long, "setTabbingMode:", 2);                           /* NSWindowTabbingModeDisallowed */
    TELL(long, "setAnimationBehavior:", 2);                     /* NSWindowAnimationBehaviorNone */
    for (long b = 0; b < 3; b++) {
        id button = ((id (*)(id, SEL, long))objc_msgSend)(w, sel_registerName("standardWindowButton:"), b);
        if (button) ((void (*)(id, SEL, BOOL))objc_msgSend)(button, sel_registerName("setHidden:"), YES);
    }
#undef TELL
    SDL_SetWindowSize(win, width, height);
    SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

/* chosen in the menu bar: as if typed with cmd */
static void menu_key(int letter) {
    for (int down = 1; down >= 0; down--) {
        SDL_Event ev;
        SDL_zero(ev);
        ev.type = down ? SDL_KEYDOWN : SDL_KEYUP;
        ev.key.state = down ? SDL_PRESSED : SDL_RELEASED;
        ev.key.keysym.sym = letter;
        ev.key.keysym.scancode = (SDL_Scancode)(SDL_SCANCODE_A + letter - 'a');
        ev.key.keysym.mod = down ? KMOD_LGUI : KMOD_NONE;
        SDL_PushEvent(&ev);
    }
}

/* the window thread looks whether the window can be seen when the system says that may have changed */
static void on_occlusion(CFNotificationCenterRef center, void *us, CFNotificationName name, const void *of, CFDictionaryRef info) {
    (void)center; (void)us; (void)name; (void)of; (void)info;
    floor_wake();
}

/* a window started hidden belongs to an application nobody knows of: now it is one like any other */
static void step_forward(int focus) {
    id app = ((id (*)(Class, SEL))objc_msgSend)(objc_getClass("NSApplication"), sel_registerName("sharedApplication"));
    ((BOOL (*)(id, SEL, long))objc_msgSend)(app, sel_registerName("setActivationPolicy:"), 0);
    if (focus) ((void (*)(id, SEL, BOOL))objc_msgSend)(app, sel_registerName("activateIgnoringOtherApps:"), YES);
}
#endif

#ifdef CB_SDL
static void window_asks(const Asks *a);
#ifdef _WIN32
/* A bundle has a default size, which can be larger than the desktop. Keep
 * the title bar and all of the picture in the work area, in real pixels. */
static void fit_window(void) {
    int w, h, t, l, b, r;
    SDL_Rect work;
    SDL_GetWindowSize(win, &w, &h);
    if (SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(win), &work) ||
        SDL_GetWindowBordersSize(win, &t, &l, &b, &r) || w < 1 || h < 1) return;
    /* SDL centers the client on the whole display, including the taskbar.
     * The frame may need moving even when it needn't shrink. */
    int x, y;
    SDL_GetWindowPosition(win, &x, &y);
    if (x - l >= work.x && y - t >= work.y && x + w + r <= work.x + work.w && y + h + b <= work.y + work.h) return;
    double scale = fmin((double)(work.w - l - r) / w, (double)(work.h - t - b) / h);
    if (scale <= 0) return;
    if (scale < 1) {
        w = (int)(scale * w);
        h = (int)(scale * h);
        SDL_SetWindowSize(win, w, h);
    }
    SDL_SetWindowPosition(win, work.x + l + (work.w - w - l - r) / 2, work.y + t + (work.h - h - t - b) / 2);
}
#endif

#ifdef _WIN32
/* Signing out, shutting down or restarting for an update never closes the
 * window: Windows ends the process once this message is answered. */
static LRESULT CALLBACK win_session(HWND hwnd, UINT msg, WPARAM ending, LPARAM data, UINT_PTR id, DWORD_PTR ref) {
    (void)ref;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, win_session, id);
    if (msg == WM_ENDSESSION && ending) { cb_session_end(); return 0; }
    return DefSubclassProc(hwnd, msg, ending, data);
}
#endif

static void open_window(int hidden) {
    if (!hidden) SDL_ShowWindow(win);
    SDL_PumpEvents();
    window_at = mono_ms();
    if (boot_tell > 0) fprintf(stderr, "cbang: window open %.0f ms after start\n", window_at - started_ms);
}
#endif

int floor_init(RunOpts *o, const char *title) {
    fbw = o->width;
    fbh = o->height;
    fbscale = o->scale;
    headless = o->headless;
    floor_tick_rate(o->fps);
    const char *profile = getenv("CBANG_PROFILE_CLOCK");
    profile_clock = headless && profile && !strcmp(profile,"1");
    fb = calloc((size_t)fbw * (size_t)fbh, sizeof *fb);
    au_keep = calloc((size_t)AU_KEEP * 2, sizeof *au_keep);
    if (!fb) return -1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    gpu_set_default_size(fbw * fbscale, fbh * fbscale);
    keep_awake();
    if (o->terminal) rng ^= (uint32_t)t0.tv_nsec | 1;
    if (!rng) rng = 1;
#ifdef CB_SDL
    const char *last = strrchr(title, '/') ? strrchr(title, '/') + 1 : title;
    snprintf(au_name, sizeof au_name, "%s", *last ? last : "cbang");
#endif
    if (headless) return 0;
    started_ms = o->started_ms > 0 ? o->started_ms : mono_ms();
    boot_tell = getenv("CBANG_TEST_BOOT") != NULL;
    boot_load(title);
    no_boot = o->hidden;
    booting = shown_boot = 1;
    shown_dirty = !no_boot;
    rng ^= (uint32_t)t0.tv_nsec;
    if (!rng) rng = 1;
#ifdef CB_SDL
    SDL_SetMainReady();
#ifdef _WIN32
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_SCALING, "0");   /* use real pixels even across monitors with different scale factors */
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_MODE_WARP, "0");
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SCALING, "0"); /* raw counts even with the copying renderer */
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    if (cb_bundle()) title = cb_bundle();
#else
    const char *comma = o->class ? strchr(o->class, ',') : NULL, *class = comma ? comma + 1 : o->class;
    if (class) setenv("SDL_VIDEO_X11_WMCLASS", class, 1), setenv("SDL_VIDEO_WAYLAND_WMCLASS", class, 1);
#endif
    if (o->bare) {                      /* what a game asks of the desktop, and an ordinary window does not */
        SDL_SetHint("SDL_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR", "0");
        SDL_SetHint("SDL_VIDEO_ALLOW_SCREENSAVER", "1");
    }
    int hidden = o->hidden || o->spare == 2;
    __atomic_store_n(&want_shown, !hidden, __ATOMIC_RELAXED);
    if (hidden) {
        win_visible = seen = 0;
#ifdef __APPLE__
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");  /* no place in the Dock, and the focus left where it is, until it is shown */
#endif
    }
    if (SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "cbang: SDL: %s\n", SDL_GetError()); return -1; }
#ifdef __APPLE__
    if (o->bare) menu_mac(menu_key);
    if (o->spare == 2) step_forward(0);                 /* known to window managers before it is needed; its window shows at once then */
#endif
    /* CBANG_PRESENT=copy has SDL show the frames, GPU frames being copied back
     * first (5 ms a frame at 1920x1080); otherwise the GPU draws them onto the
     * window itself. */
    const char *how = getenv("CBANG_PRESENT");
    int want_direct = !(how && !strcmp(how, "copy"));
    Uint32 flags = SDL_WINDOW_RESIZABLE;
    if (want_direct) flags |= SDL_WINDOW_ALLOW_HIGHDPI;
#ifdef __APPLE__
    if (want_direct) flags |= SDL_WINDOW_METAL;
#endif
#ifdef CB_X11
    if (!strcmp(SDL_GetCurrentVideoDriver(), "x11")) {
        /* On a server where nobody has used this name yet, SDL makes the window a dialog of the whole screen. */
        Display *d = XOpenDisplay(NULL);
        if (d) { XInternAtom(d, "_MOTIF_WM_HINTS", False); XCloseDisplay(d); }
    }
#endif
    win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, fbw * fbscale, fbh * fbscale, flags | SDL_WINDOW_HIDDEN);
    if (!win) { fprintf(stderr, "cbang: SDL: %s\n", SDL_GetError()); return -1; }
#ifndef _WIN32
    if (class) unsetenv("SDL_VIDEO_X11_WMCLASS"), unsetenv("SDL_VIDEO_WAYLAND_WMCLASS");        /* not for the programs it starts */
#endif
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    int have_wm = SDL_GetWindowWMInfo(win, &wm) == SDL_TRUE, x11 = 0;
#ifdef _WIN32
    if (cb_bundle()) fit_window();
#endif
#ifdef CB_X11
    if (have_wm && wm.subsystem == SDL_SYSWM_X11) {
        x11 = 1;
        /* sdl2-compat has SDL 3 wait for the window manager after each change, in steps of 10 ms, two of them when it is shown */
        SDL_SetHint("SDL_VIDEO_SYNC_WINDOW_OPERATIONS", "0");
    }
#endif
#ifdef __APPLE__
    if (have_wm && wm.subsystem == SDL_SYSWM_COCOA) dress_nswindow((id)wm.info.cocoa.window, o->bare, fbw * fbscale, fbh * fbscale);
#endif
    if (!x11) open_window(hidden);
    const char *novsync = getenv("CBANG_VSYNC");
    int want_pacing = !(novsync && !strcmp(novsync, "0"));
#ifdef __APPLE__
    if (have_wm && wm.subsystem == SDL_SYSWM_COCOA) nswindow = (void *)wm.info.cocoa.window;
    if (nswindow) {                     /* black, not the system's window colour, for the moment before anything is drawn */
        Class color = objc_getClass("NSColor");
        id black = color ? ((id (*)(Class, SEL))objc_msgSend)(color, sel_registerName("blackColor")) : NULL;
        if (black) ((void (*)(id, SEL, id))objc_msgSend)((id)nswindow, sel_registerName("setBackgroundColor:"), black);
    }
    if (want_direct) {
        metal_view = SDL_Metal_CreateView(win);
        void *layer = metal_view ? SDL_Metal_GetLayer(metal_view) : NULL;
        direct = layer && gpu_window_attach(1, layer, NULL, hidden);
        if (!direct && metal_view) { SDL_Metal_DestroyView(metal_view); metal_view = NULL; }
    }
#else
    if (want_direct && have_wm) {
#ifdef _WIN32
        if (wm.subsystem == SDL_SYSWM_WINDOWS) direct = gpu_window_attach(4, wm.info.win.hinstance, wm.info.win.window, hidden);
#endif
#if defined(SDL_VIDEO_DRIVER_X11)
        if (wm.subsystem == SDL_SYSWM_X11) {
            void *d = wm.info.x11.display;
#ifdef CB_X11
            /* over a connection of its own: what the server tells the driver about each frame would wake the window's thread */
            XSync(d, False);
            present_x = XOpenDisplay(DisplayString(d));
            if (present_x) d = present_x;
#endif
            direct = gpu_window_attach(2, d, (void *)(uintptr_t)wm.info.x11.window, hidden);
        }
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
        if (wm.subsystem == SDL_SYSWM_WAYLAND) direct = gpu_window_attach(3, wm.info.wl.display, wm.info.wl.surface, hidden);
#endif
        /* The display's refreshes pace the game where the kernel reports them. Where it does not, the
         * game's timer does: the present call does not wait for the display, so it cannot say when one was. */
#ifdef CB_DRMLINK
        if (direct && want_pacing) start_drm_link();
#endif
    }
#endif
    if (!direct) {
#if defined(CB_DISPLAYLINK) || defined(_WIN32)
        /* presenting must return at once, so the main thread stays in the event loop */
        ren = SDL_CreateRenderer(win, -1, 0);
#else
        if (want_pacing) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC);
        SDL_RendererInfo info;
        if (ren && SDL_GetRendererInfo(ren, &info) == 0) vsync_on = (info.flags & SDL_RENDERER_PRESENTVSYNC) != 0;
        if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
#endif
        if (!ren) { fprintf(stderr, "cbang: SDL: %s\n", SDL_GetError()); return -1; }
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, fbw, fbh);
        if (!tex) { fprintf(stderr, "cbang: SDL: %s\n", SDL_GetError()); return -1; }
        cur_tex = tex;
    }
#ifdef CB_X11
    if (x11) {
        /* SDL_CreateRenderer can replace the X window. Give only the final one its
         * class and property listener, before the window manager sees it. */
        if (!direct && !SDL_GetWindowWMInfo(win, &wm)) { fprintf(stderr, "cbang: SDL: %s\n", SDL_GetError()); return -1; }
        window_number = (int32_t)wm.info.x11.window;
        if (comma) {
            CbSlice instance = { (void *)o->class, (uint32_t)(comma - o->class) }, kind = { (void *)class, (uint32_t)strlen(class) };
            if (!f_window_class(NULL, instance, kind)) window_asks(&asks), asks.what = 0;
        }
        desk_start(1, wm.info.x11.window);      /* before it is on the screen: it hears from the first whether it can be seen */
        open_window(hidden);
    }
#endif
    shown_fb = calloc((size_t)fbw * (size_t)fbh, sizeof *shown_fb);
    if (!shown_fb) return -1;
#ifdef _WIN32
    if (!direct && !(upload_fb = malloc((size_t)fbw * fbh * sizeof *upload_fb))) return -1;
    /* A copying renderer may have recreated the window. */
    if (SDL_GetWindowWMInfo(win, &wm) && wm.subsystem == SDL_SYSWM_WINDOWS) {
        window_number = HandleToLong(wm.info.win.window);
        desk_start(3, HandleToULong(wm.info.win.window));
        SetWindowSubclass(wm.info.win.window, win_session, 2, 0);
        if (want_pacing) start_dxgi_link(wm.info.win.window);
    }
#endif
#ifdef __APPLE__
    if (nswindow) {
        CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), &win, on_occlusion, CFSTR("NSWindowDidChangeOcclusionStateNotification"), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
        window_number = (int32_t)((long (*)(id, SEL))objc_msgSend)((id)nswindow, sel_registerName("windowNumber"));
        desk_start(2, 0);
        watch_wheel();
    }
#endif
    update_window_pixels();
    wake_event = SDL_RegisterEvents(1);
#ifdef CB_X11
    if (direct && have_wm && wm.subsystem == SDL_SYSWM_X11 && (wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) >= 0) wait_x = wm.info.x11.display;
#endif
#ifdef CB_DISPLAYLINK
    if (want_pacing) start_display_link();
#endif
    update_display_period();
    return 0;
#else
    (void)title;
    fprintf(stderr, "cbang: built without SDL2, so there is no window; run with --headless\n");
    return -1;
#endif
}

#ifdef CB_SDL
/* named keys are the same key whichever way they are looked up */
static int map_named(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return CBK_F1 + (int)(sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_F13 && sc <= SDL_SCANCODE_F24) return CBK_F1 + 12 + (int)(sc - SDL_SCANCODE_F13);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return CBK_KP_0 + 1 + (int)(sc - SDL_SCANCODE_KP_1);
    switch (sc) {
    case SDL_SCANCODE_SPACE: return ' ';
    case SDL_SCANCODE_RETURN: return 13;
    case SDL_SCANCODE_ESCAPE: return 27;
    case SDL_SCANCODE_TAB: return 9;
    case SDL_SCANCODE_BACKSPACE: return 8;
    case SDL_SCANCODE_DELETE: return 127;
    case SDL_SCANCODE_LEFT: return CBK_LEFT;
    case SDL_SCANCODE_RIGHT: return CBK_RIGHT;
    case SDL_SCANCODE_UP: return CBK_UP;
    case SDL_SCANCODE_DOWN: return CBK_DOWN;
    case SDL_SCANCODE_INSERT: return CBK_INSERT;
    case SDL_SCANCODE_HOME: return CBK_HOME;
    case SDL_SCANCODE_END: return CBK_END;
    case SDL_SCANCODE_PAGEUP: return CBK_PAGEUP;
    case SDL_SCANCODE_PAGEDOWN: return CBK_PAGEDOWN;
    case SDL_SCANCODE_CAPSLOCK: return CBK_CAPSLOCK;
    case SDL_SCANCODE_LSHIFT: return CBK_LSHIFT;
    case SDL_SCANCODE_RSHIFT: return CBK_RSHIFT;
    case SDL_SCANCODE_LCTRL: return CBK_LCTRL;
    case SDL_SCANCODE_RCTRL: return CBK_RCTRL;
    case SDL_SCANCODE_LALT: return CBK_LALT;
    case SDL_SCANCODE_RALT: return CBK_RALT;
    case SDL_SCANCODE_LGUI: return CBK_LCMD;
    case SDL_SCANCODE_RGUI: return CBK_RCMD;
    case SDL_SCANCODE_KP_0: return CBK_KP_0;
    case SDL_SCANCODE_KP_PERIOD: return CBK_KP_PERIOD;
    case SDL_SCANCODE_KP_ENTER: return CBK_KP_ENTER;
    case SDL_SCANCODE_KP_PLUS: return CBK_KP_PLUS;
    case SDL_SCANCODE_KP_MINUS: return CBK_KP_MINUS;
    case SDL_SCANCODE_KP_MULTIPLY: return CBK_KP_MULTIPLY;
    case SDL_SCANCODE_KP_DIVIDE: return CBK_KP_DIVIDE;
    case SDL_SCANCODE_KP_EQUALS: return CBK_KP_EQUALS;
    case SDL_SCANCODE_PRINTSCREEN: return CBK_PRINTSCREEN;
    case SDL_SCANCODE_SCROLLLOCK: return CBK_SCROLLLOCK;
    case SDL_SCANCODE_PAUSE: return CBK_PAUSE;
    case SDL_SCANCODE_APPLICATION: return CBK_MENU;
    case SDL_SCANCODE_NUMLOCKCLEAR: return CBK_NUMLOCK;
    default: return -1;
    }
}

/* by the symbol the key produces in the user's layout */
static int map_symbol(SDL_Keysym key) {
    int named = map_named(key.scancode);
    if (named >= 0) return named;
    SDL_Keycode k = key.sym;
    if (k >= 'a' && k <= 'z') return k - 'a' + 'A';
    if (k >= 33 && k <= 126) return (int)k;
    return -1;
}

/* by where the key sits on a US keyboard */
static int map_position(SDL_Scancode sc) {
    int named = map_named(sc);
    if (named >= 0) return named;
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 'A' + (int)(sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return '1' + (int)(sc - SDL_SCANCODE_1);
    switch (sc) {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_MINUS: return '-';
    case SDL_SCANCODE_EQUALS: return '=';
    case SDL_SCANCODE_LEFTBRACKET: return '[';
    case SDL_SCANCODE_RIGHTBRACKET: return ']';
    case SDL_SCANCODE_BACKSLASH: return '\\';
    case SDL_SCANCODE_SEMICOLON: return ';';
    case SDL_SCANCODE_APOSTROPHE: return '\'';
    case SDL_SCANCODE_GRAVE: return '`';
    case SDL_SCANCODE_COMMA: return ',';
    case SDL_SCANCODE_PERIOD: return '.';
    case SDL_SCANCODE_SLASH: return '/';
    default: return -1;
    }
}

#ifdef CB_DISPLAYLINK
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static CVDisplayLinkRef display_link;
static int display_link_on;

/* A program's pictures may be seen sooner if its ticks begin some time after the news of a refresh (queue.h says how much,
 * a little at a time). The news then goes through this thread, which keeps it until then. Once that is a whole refresh,
 * the ticks begin with the news again, of the refresh after: one is not told of, and no tick begins out of step. */
static pthread_mutex_t later_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t later_cv = PTHREAD_COND_INITIALIZER;
static int telling;                     /* the news goes through the thread */
static uint64_t later_news;
static int64_t later_at;                /* when the refresh last heard of was */
static double later_by, later_step;     /* ns: how long the news is kept; how much longer each time than the last */
static int later_whole, later_home;     /* refreshes not told of on the way there; whether it goes back to no delay */
static double later_word;               /* when that was last said, in ms */

static void sleep_to(int64_t at) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    int64_t left = at - mono_ns();
    if (left > 0) mach_wait_until(mach_absolute_time() + (uint64_t)left * base.denom / base.numer);
}

/* The same for a thread that has asked the system for nothing: it would be woken up to half as late again as it asked
 * while the program is not in front, which is right only where nobody looks. For one thread only. */
static void nap(double ms) {
    static int timer = -1;
    struct kevent at;
    if (timer < 0 && (timer = kqueue()) >= 0) fcntl(timer, F_SETFD, FD_CLOEXEC);
    EV_SET(&at, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_USECONDS | NOTE_CRITICAL, (int64_t)(ms * 1000) + 1, NULL);
    struct timespec most = { (time_t)(ms / 1000), (long)(fmod(ms, 1000) * 1e6) };
    if (!floor_window_seen() || timer < 0 || kevent(timer, &at, 1, &at, 1, &most) < 0) nanosleep(&most, NULL);
}

static void *tell_main(void *arg) {
    (void)arg;
    pthread_setname_np("cbang refreshes");
    /* as the system's own thread for this: woken when it asks to be, for next to no work */
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    double ms = 1e6 * base.denom / base.numer;
    thread_time_constraint_policy_data_t when = { (uint32_t)(8 * ms), (uint32_t)(0.1 * ms), (uint32_t)(0.5 * ms), 1 };
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&when, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    uint64_t seen = 0;
    pthread_mutex_lock(&later_mu);
    for (;;) {
        while (!telling || later_news == seen) {
            if (!telling) seen = later_news;
            pthread_cond_wait(&later_cv, &later_mu);
        }
        int n = later_news - seen < 100 ? (int)(later_news - seen) : 1;
        seen = later_news;
        int64_t at = later_at, period = (int64_t)__atomic_load_n(&display_us, __ATOMIC_RELAXED) * 1000;
        int again = 0;
        if (period <= 0 || mono_ms() - later_word > 500) {
            /* nothing is shown any more, or not one picture a refresh: the news goes straight to the game again */
            telling = 0;
            later_by = later_step = 0;
            later_whole = later_home = 0;
            __atomic_store_n(&told_later, 0, __ATOMIC_RELAXED);
        } else {
            later_by += later_home ? -1e6 : later_step;     /* back within some refreshes: a tick a millisecond sooner is still in time */
            if (later_by >= period) {               /* this one's time has just been told of, as that of the one before */
                later_by -= period;
                later_whole++;
                if (!--n) continue;
            } else if (later_by < 0) {
                if (later_whole > 0) { later_by += period; later_whole--; again = 1; }  /* told of now, and the next one before it is heard of */
                else later_by = later_home = 0;
            }
            __atomic_store_n(&told_later, (int64_t)later_by, __ATOMIC_RELAXED);
        }
        int64_t by = (int64_t)later_by;
        pthread_mutex_unlock(&later_mu);
        if (again) vblank_tell(1, at);
        sleep_to(at + by);
        vblank_tell(n, at + by);
        pthread_mutex_lock(&later_mu);
    }
    return NULL;
}

void floor_slide(double later, int steady) {
    static int off = -1, started;
    static pthread_t thread;
    pthread_mutex_lock(&later_mu);
    if (off < 0) off = getenv("CBANG_TEST_KEEP_QUEUE") != NULL;
    if (steady && !off && (telling || later > 0)) {
        if (!started && !pthread_create(&thread, NULL, tell_main, NULL)) started = 1;
        if (started && !telling) { telling = 1; later_by = 0; }
        if (later <= QUEUE_HOME) {
            int longer = (int)(QUEUE_HOME - later + 0.5);       /* the queue is by itself */
            later_whole = later_whole > longer ? later_whole - longer : 0;
            later_home = 1;
        }
        later_step = later > QUEUE_HOME ? later * 1e9 : 0;
        later_word = mono_ms();
    } else if (telling) later_step = 0;
    pthread_mutex_unlock(&later_mu);
}

static CVReturn on_refresh(CVDisplayLinkRef link, const CVTimeStamp *now, const CVTimeStamp *out, CVOptionFlags in, CVOptionFlags *flags, void *user) {
    (void)link; (void)now; (void)in; (void)flags; (void)user;
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    int64_t now_ns = mono_ns(), ahead = out ? (int64_t)(out->hostTime - mach_absolute_time()) * base.numer / base.denom : 0;
    int64_t at = vblank_when(ahead > -1000000000 && ahead < 1000000000 ? now_ns + ahead : 0, now_ns);
    pthread_mutex_lock(&later_mu);
    int hand = telling;
    if (hand) {
        later_at = at;
        later_news++;
        pthread_cond_signal(&later_cv);
    }
    pthread_mutex_unlock(&later_mu);
    if (!hand) vblank_tell(1, at);
    return kCVReturnSuccess;
}

static void start_display_link(void) {
    if (CVDisplayLinkCreateWithActiveCGDisplays(&display_link) != kCVReturnSuccess) return;
    CVDisplayLinkSetOutputCallback(display_link, on_refresh, NULL);
    display_link_on = CVDisplayLinkStart(display_link) == kCVReturnSuccess;
}

static void stop_display_link(void) {
    if (display_link) CVDisplayLinkStop(display_link);
}
#pragma clang diagnostic pop
#endif

#ifdef CB_DRMLINK
/* Linux: the kernel's graphics device reports each refresh of a display to
 * anyone who asks, whatever draws the window (X11 or Wayland, any GPU
 * library). The thread below waits for each one and passes it on, so the game
 * is paced by the display itself and the presenter never has to wait for it.
 * While no display answers (asleep, switching modes), display_us is 0 and the
 * game's own timer paces it. */
static pthread_t drm_thread;
static int drm_started, drm_stop, drm_rest;
static int drm_want_x, drm_want_y;      /* where the window's display begins, to tell displays apart */

/* the display at x,y of the first graphics device that has one (else its first lit display); its period in microseconds */
static int drm_find(int x, int y, int *pipe, uint32_t *us) {
    for (int card = 0; card < 8; card++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", card);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        uint32_t ids[32];
        struct drm_mode_card_res res;
        memset(&res, 0, sizeof res);
        res.crtc_id_ptr = (uint64_t)(uintptr_t)ids;
        res.count_crtcs = 32;
        int found = -1;
        uint32_t found_us = 0;
        if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0) {
            int n = res.count_crtcs > 32 ? 32 : (int)res.count_crtcs;
            for (int i = 0; i < n; i++) {
                struct drm_mode_crtc c;
                memset(&c, 0, sizeof c);
                c.crtc_id = ids[i];
                if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) || !c.mode_valid || !c.mode.clock || !c.mode.htotal || !c.mode.vtotal) continue;
                int here = (int)c.x == x && (int)c.y == y;
                if (found >= 0 && !here) continue;
                found = i;
                found_us = (uint32_t)((uint64_t)c.mode.htotal * c.mode.vtotal * 1000 / c.mode.clock);
                if (here) break;
            }
        }
        if (found >= 0 && found_us > 0) { *pipe = found; *us = found_us; return fd; }
        close(fd);
    }
    return -1;
}

static void *drm_main(void *arg) {
    (void)arg;
    int fd = -1, pipe = 0, n = 0, x = 0, y = 0;
    unsigned before = 0;
    while (!__atomic_load_n(&drm_stop, __ATOMIC_RELAXED)) {
        if (__atomic_load_n(&drm_rest, __ATOMIC_RELAXED)) {     /* nobody listens (floor_link_rest) */
            pthread_mutex_lock(&vb_mu);
            while (__atomic_load_n(&drm_rest, __ATOMIC_RELAXED) && !__atomic_load_n(&drm_stop, __ATOMIC_RELAXED)) pthread_cond_wait(&vb_cv, &vb_mu);
            pthread_mutex_unlock(&vb_mu);
            continue;
        }
        int wx = __atomic_load_n(&drm_want_x, __ATOMIC_RELAXED), wy = __atomic_load_n(&drm_want_y, __ATOMIC_RELAXED);
        if (fd < 0 || n >= 240 || wx != x || wy != y) {        /* look again every few seconds: the mode or the display may have changed */
            if (fd >= 0) close(fd);
            uint32_t us = 0;
            x = wx;
            y = wy;
            n = 0;
            fd = drm_find(x, y, &pipe, &us);
            __atomic_store_n(&display_us, fd >= 0 ? us : 0, __ATOMIC_RELAXED);
            if (fd < 0) { SDL_Delay(200); continue; }
        }
        union drm_wait_vblank v;
        memset(&v, 0, sizeof v);
        v.request.type = _DRM_VBLANK_RELATIVE | (((uint32_t)pipe << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK);
        v.request.sequence = 1;
        if (ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &v)) {
            if (errno == EINTR) continue;
            close(fd);                  /* the display stopped answering: the timer paces the game until one does again */
            fd = -1;
            __atomic_store_n(&display_us, 0, __ATOMIC_RELAXED);
            SDL_Delay(200);
            continue;
        }
        n++;
        unsigned passed = v.reply.sequence - before;
        before = v.reply.sequence;
        vblank_signal(passed > 0 && passed < 1000 && n > 1 ? (int)passed : 1, (int64_t)v.reply.tval_sec * 1000000000 + (int64_t)v.reply.tval_usec * 1000, mono_ns());
    }
    if (fd >= 0) close(fd);
    return NULL;
}

static void start_drm_link(void) {
    int pipe;
    uint32_t us;
    int fd = drm_find(0, 0, &pipe, &us);
    if (fd < 0) return;
    close(fd);
    drm_started = pthread_create(&drm_thread, NULL, drm_main, NULL) == 0;
    link_on = drm_started;
}

static void stop_drm_link(void) {
    if (!drm_started) return;
    pthread_mutex_lock(&vb_mu);
    __atomic_store_n(&drm_stop, 1, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&vb_cv);
    pthread_mutex_unlock(&vb_mu);
    pthread_join(drm_thread, NULL);
    drm_started = 0;
}
#endif

#ifdef _WIN32
/* DXGI can wait for a particular monitor, independently of drawing or
 * presenting anything to it. Everything that may wait on the driver stays
 * on this thread. The window thread tells it which monitor to follow. */
static pthread_t dxgi_thread;
static HWND dxgi_window;
static HMONITOR dxgi_want;
static int dxgi_stop, dxgi_rest;

static IDXGIOutput *dxgi_output(HMONITOR monitor) {
    IDXGIFactory1 *factory;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory))) return NULL;
    IDXGIOutput *match = NULL;
    IDXGIAdapter1 *adapter;
    for (UINT i = 0; !match && SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, i, &adapter)); i++) {
        IDXGIOutput *out;
        for (UINT j = 0; SUCCEEDED(IDXGIAdapter1_EnumOutputs(adapter, j, &out)); j++) {
            DXGI_OUTPUT_DESC desc;
            if (SUCCEEDED(IDXGIOutput_GetDesc(out, &desc)) && desc.Monitor == monitor) { match = out; break; }
            IDXGIOutput_Release(out);
        }
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    return match;
}

/* EnumDisplaySettings rounds 59.94 Hz to 59. Use the target's ratio when
 * available, including on monitors DWM gives no timing information for. */
static uint32_t dxgi_period(HMONITOR monitor, int *primary) {
    MONITORINFOEXW info = { .cbSize = sizeof info };
    if (!GetMonitorInfoW(monitor, (MONITORINFO *)&info)) return 0;
    *primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    UINT32 np, nm;
    uint32_t us = 0;
    if (!GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm)) {
        DISPLAYCONFIG_PATH_INFO *paths = calloc(np, sizeof *paths);
        DISPLAYCONFIG_MODE_INFO *modes = calloc(nm, sizeof *modes);
        if (paths && modes && !QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL)) {
            for (UINT32 i = 0; i < np; i++) {
                DISPLAYCONFIG_PATH_SOURCE_INFO s = paths[i].sourceInfo;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src = { .header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof src, s.adapterId, s.id } };
                if (DisplayConfigGetDeviceInfo(&src.header) || wcscmp(src.viewGdiDeviceName, info.szDevice)) continue;
                DISPLAYCONFIG_RATIONAL hz = paths[i].targetInfo.refreshRate;
                double period = hz.Numerator ? 1e6 * hz.Denominator / hz.Numerator : 0;
                if (period >= 1000 && period <= 100000) us = (uint32_t)llround(period);
                break;
            }
        }
        free(paths);
        free(modes);
    }
    DEVMODEW mode = { .dmSize = sizeof mode };
    if (!us && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency >= 10)
        us = (1000000u + mode.dmDisplayFrequency / 2) / mode.dmDisplayFrequency;
    return us;
}

/* DWM's time stamp belongs to the desktop, not the individual window.
 * Use it on the primary display only, on the same clock as the game.
 * Where there is none use the return from WaitForVBlank, as for SDL. */
static int64_t dxgi_stamp(int64_t frequency, uint32_t *us) {
    DWM_TIMING_INFO t = { .cbSize = sizeof t };
    if (FAILED(DwmGetCompositionTimingInfo(NULL, &t)) || !t.qpcVBlank) return 0;
    int64_t period = (int64_t)t.qpcRefreshPeriod;
    if (period < frequency / 1000 || period > frequency / 10) return 0;
    /* On a mixed-adapter desktop even the primary can have a different
     * rate from DWM. Never drive a 60 Hz output with a 64 Hz clock. */
    uint32_t dwm_us = (uint32_t)llround((double)period * 1e6 / frequency);
    if (*us && abs((int)*us - (int)dwm_us) > (int)*us / 50) return 0;
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    int64_t now = mono_ns(), delta = qpc.QuadPart - (int64_t)t.qpcVBlank;
    if (delta < -period || delta > 2 * period) return 0;
    if (!*us) *us = dwm_us;
    /* The stamp can refer to an adjacent refresh. */
    delta -= llround((double)delta / period) * period;
    return now - (int64_t)((double)delta * 1e9 / frequency);
}

static void *dxgi_main(void *arg) {
    (void)arg;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    HMONITOR current = NULL;
    IDXGIOutput *out = NULL;
    int primary = 0, n = 0;
    int64_t last = 0;
    uint32_t us = 0;
    for (;;) {
        pthread_mutex_lock(&vb_mu);
        while (dxgi_rest && !dxgi_stop) { last = 0; pthread_cond_wait(&vb_cv, &vb_mu); }
        int stop = dxgi_stop;
        pthread_mutex_unlock(&vb_mu);
        if (stop) break;
        HMONITOR want = __atomic_load_n(&dxgi_want, __ATOMIC_RELAXED);
        if (current != want || !out || n >= 120) {
            n = 0;
            us = dxgi_period(want, &primary);
            if (current != want || !out) {
                if (out) IDXGIOutput_Release(out);
                out = dxgi_output(current = want);
                last = 0;
            }
        }
        HRESULT result = out ? IDXGIOutput_WaitForVBlank(out) : E_FAIL;
        if (__atomic_load_n(&dxgi_stop, __ATOMIC_RELAXED)) break;
        int ok = SUCCEEDED(result);
        int64_t at = ok && primary ? dxgi_stamp(frequency.QuadPart, &us) : 0;
        int64_t now = mono_ns();
        if (!at) at = now;
        /* Remote desktops and virtual outputs may return at once. Leave
         * pacing to the clock instead of spinning or making the game run fast. */
        if (!ok || !us || (last && at - last < (int64_t)us * 250)) {
            if (out) IDXGIOutput_Release(out);
            out = NULL;
            __atomic_store_n(&display_us, 0, __ATOMIC_RELAXED);
            if (result == E_NOTIMPL) break;
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec++;
            pthread_mutex_lock(&vb_mu);
            if (!dxgi_stop && !dxgi_rest) pthread_cond_timedwait(&vb_cv, &vb_mu, &until);
            pthread_mutex_unlock(&vb_mu);
            continue;
        }
        if (!last && !n) { last = at; continue; }    /* check one interval before offering refreshes */
        n++;
        __atomic_store_n(&display_us, us, __ATOMIC_RELAXED);
        int64_t passed = (at - last + us * 500) / (us * 1000);
        vblank_signal(last && passed > 0 && passed < 1000 ? (int)passed : 1, at, now);
        last = at;
    }
    if (out) IDXGIOutput_Release(out);
    return NULL;
}

static void start_dxgi_link(HWND hwnd) {
    dxgi_window = hwnd;
    dxgi_want = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    link_on = pthread_create(&dxgi_thread, NULL, dxgi_main, NULL) == 0;
}

static void stop_dxgi_link(void) {
    if (!link_on) return;
    pthread_mutex_lock(&vb_mu);
    __atomic_store_n(&dxgi_stop, 1, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&vb_cv);
    pthread_mutex_unlock(&vb_mu);
    floor_win_join(dxgi_thread, 1000);
}
#endif

#endif

/* When the display last refreshed, in ms by the clock, for a program that has not listened for a while; 0 if nobody
 * knows (macOS says nothing before the first refresh it tells of, and some change how often they refresh meanwhile). */
double floor_refresh_last(void) {
    double at = 0;
#ifdef CB_DRMLINK
    /* the kernel says at once, by a file of this thread's own */
    static int fd = -1, pipe, x, y;
    int wx = __atomic_load_n(&drm_want_x, __ATOMIC_RELAXED), wy = __atomic_load_n(&drm_want_y, __ATOMIC_RELAXED);
    if (!link_on) return 0;
    if (fd >= 0 && (wx != x || wy != y)) { close(fd); fd = -1; }
    if (fd < 0) {
        uint32_t us;
        x = wx;
        y = wy;
        if ((fd = drm_find(x, y, &pipe, &us)) < 0) return 0;
    }
    union drm_wait_vblank v;
    memset(&v, 0, sizeof v);
    v.request.type = _DRM_VBLANK_RELATIVE | (((uint32_t)pipe << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK);
    if (ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &v)) { close(fd); fd = -1; return 0; }
    pthread_mutex_lock(&vb_mu);
    at = (double)v.reply.tval_sec * 1000.0 + (double)v.reply.tval_usec / 1000.0 - (double)vb_lead / 1e6;
    pthread_mutex_unlock(&vb_mu);
#endif
    return at;
}

/* The program sleeps between ticks (tick_wait), or no longer does: meanwhile
 * the threads that look around now and then do so less often. */
void floor_doze(int on) {
#ifdef CB_SDL
    __atomic_store_n(&event_wait, on ? 1000 : 50, __ATOMIC_RELAXED);
#else
    (void)on;
#endif
}

/* Nobody listens for the display's refreshes, or somebody does again. */
void floor_link_rest(int on) {
#ifdef CB_SDL
    if (headless) return;
#ifdef _WIN32
    pthread_mutex_lock(&vb_mu);
    dxgi_rest = on;
    pthread_cond_broadcast(&vb_cv);
    pthread_mutex_unlock(&vb_mu);
#endif
#ifdef CB_DISPLAYLINK
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (display_link && on) CVDisplayLinkStop(display_link);
    else if (display_link) CVDisplayLinkStart(display_link);
#pragma clang diagnostic pop
#else
    if (!direct) {
        __atomic_store_n(&copy_rest, on, __ATOMIC_RELEASE);
        if (!on) floor_wake();
    }
#endif
#ifdef CB_DRMLINK
    pthread_mutex_lock(&vb_mu);
    __atomic_store_n(&drm_rest, on, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&vb_cv);
    pthread_mutex_unlock(&vb_mu);
#endif
#else
    (void)on;
#endif
}

#ifdef CB_SDL
static void update_display_period(void) {
    SDL_DisplayMode mode;
    int display = SDL_GetWindowDisplayIndex(win);
    int hz = display >= 0 && SDL_GetCurrentDisplayMode(display, &mode) == 0 ? mode.refresh_rate : 0;
    __atomic_store_n(&mode_hz, hz, __ATOMIC_RELAXED);
#ifdef _WIN32
    if (link_on) {
        __atomic_store_n(&dxgi_want, MonitorFromWindow(dxgi_window, MONITOR_DEFAULTTONEAREST), __ATOMIC_RELAXED);
        return;
    }
#endif
#ifdef CB_DRMLINK
    if (link_on) {      /* the link's thread keeps the period itself; tell it which display the window is on */
        SDL_Rect r;
        if (display >= 0 && SDL_GetDisplayBounds(display, &r) == 0) {
            __atomic_store_n(&drm_want_x, r.x, __ATOMIC_RELAXED);
            __atomic_store_n(&drm_want_y, r.y, __ATOMIC_RELAXED);
        }
        return;
    }
#endif
    int paced = vsync_on;
#ifdef CB_DISPLAYLINK
    paced = display_link_on;
#endif
    uint32_t us = paced && hz > 0 ? (uint32_t)(1000000 / hz) : 0;
    __atomic_store_n(&display_us, us, __ATOMIC_RELAXED);
}

/* X11 has its own word for a window that others cover, or that lies outside the screen: desk.c hears it.
 * Only the program is told. Frames are shown all the same, for a compositor may be drawing it somewhere. */
static int uncovered = 1;
void floor_uncovered(int on) { if (__atomic_exchange_n(&uncovered, on, __ATOMIC_RELAXED) != on) floor_wake(); }

/* On macOS a window comes in sight with its first picture, not black before it (veiled: until then, or for
 * lack of one). `solid` is how opaque the program wants it. */
static int veiled;
#ifdef __APPLE__
static float solid = 1;
static uint64_t veil_shown;
static double veil_until;
#endif

/* whether anything of the window can be seen; drawing into one that cannot is wasted and can stall */
static int window_shows(void) {
    if (SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) return 0;
#ifdef __APPLE__
    if (nswindow) {
        unsigned long occlusion = ((unsigned long (*)(id, SEL))objc_msgSend)((id)nswindow, sel_registerName("occlusionState"));
        if (!(occlusion & 2) && !veiled && solid > 0) return 0;     /* NSWindowOcclusionStateVisible */
    }
#endif
    return 1;
}

static int window_visible(void) {
    static int ignore = -1;         /* test hook: offer frames to a window even when it cannot be seen */
    if (ignore < 0) ignore = getenv("CBANG_TEST_SHOW_HIDDEN") != NULL;
    int shows = window_shows(), sees = shows && __atomic_load_n(&uncovered, __ATOMIC_RELAXED);
    if (__atomic_exchange_n(&seen, sees, __ATOMIC_RELAXED) != sees) cb_notify();
    return ignore || shows;
}

/* tells the GPU floor how many real pixels the window has */
static void update_window_pixels(void) {
    int w = 0, h = 0;
#ifdef __APPLE__
    if (metal_view) SDL_Metal_GetDrawableSize(win, &w, &h);
#endif
    if (w < 1 && ren) SDL_GetRendererOutputSize(ren, &w, &h);
#if SDL_VERSION_ATLEAST(2, 26, 0)
    if (w < 1) SDL_GetWindowSizeInPixels(win, &w, &h);
#endif
    if (w < 1) SDL_GetWindowSize(win, &w, &h);
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    int changed = __atomic_exchange_n(&win_pw, w, __ATOMIC_RELAXED) != w;
    changed |= __atomic_exchange_n(&win_ph, h, __ATOMIC_RELAXED) != h;
    int full = (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0;
    changed |= __atomic_exchange_n(&in_fullscreen, full, __ATOMIC_RELAXED) != full;
    if (ww > 0 && w > 0) __atomic_store_n(&window_scale, (int32_t)((int64_t)w * 1000 / ww), __ATOMIC_RELAXED);
#ifdef _WIN32
    /* The virtual screen includes displays to the left of or above the primary. */
    __atomic_store_n(&screen_w, GetSystemMetrics(SM_CXVIRTUALSCREEN), __ATOMIC_RELAXED);
    __atomic_store_n(&screen_h, GetSystemMetrics(SM_CYVIRTUALSCREEN), __ATOMIC_RELAXED);
#else
    int right = 0, bottom = 0;
    for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {
        SDL_Rect r;
        if (SDL_GetDisplayBounds(i, &r)) continue;
        if (r.x + r.w > right) right = r.x + r.w;
        if (r.y + r.h > bottom) bottom = r.y + r.h;
    }
    int32_t scale = __atomic_load_n(&window_scale, __ATOMIC_RELAXED);
    __atomic_store_n(&screen_w, (int32_t)((int64_t)right * scale / 1000), __ATOMIC_RELAXED);
    __atomic_store_n(&screen_h, (int32_t)((int64_t)bottom * scale / 1000), __ATOMIC_RELAXED);
#endif
    gpu_window_size(w, h);
    if (changed) cb_notify();
}

/* a point of the window as the OS counts it, in the window's real pixels */
static void window_pixel(double wx, double wy, int32_t *px, int32_t *py) {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    double w = __atomic_load_n(&win_pw, __ATOMIC_RELAXED), h = __atomic_load_n(&win_ph, __ATOMIC_RELAXED);
    *px = (int32_t)floor(ww > 0 ? wx * w / ww : wx);
    *py = (int32_t)floor(wh > 0 ? wy * h / wh : wy);
}

static int mods_of(int k) {
    return (k & KMOD_SHIFT ? MOD_SHIFT : 0) | (k & KMOD_CTRL ? MOD_CTRL : 0) | (k & KMOD_ALT ? MOD_ALT : 0) |
           (k & KMOD_GUI ? MOD_CMD : 0) | (k & KMOD_CAPS ? MOD_CAPS : 0) | (k & KMOD_NUM ? MOD_NUM : 0);
}

/* What a key types in the user's layout: as it is, and with the shift, caps
 * lock and alt gr held now, but whatever ctrl, alt and cmd would make of it.
 * 0 where it types nothing. The window system only says so by its own means;
 * elsewhere the second is guessed from the first. */
#ifdef CB_X11
static int x_native, x_press;
static KeySym x_sym;                    /* SDL forwards the X11 key right before its own event */
static int x_altgr;                     /* which of SDL's Alt bits are really level switches */

/* On leaving fullscreen a window manager can restore the old position
 * on a removed monitor. SDL2 may still list it or already have dropped
 * it. Only move a window wholly beyond the X desktop. */
static void check_x_display(int changed) {
    int x, y;
    SDL_GetWindowPosition(win, &x, &y);
    if (!changed) {
        /* Avoid a round trip on ordinary resizes. */
        SDL_Rect r;
        if (SDL_GetDisplayBounds(SDL_GetWindowDisplayIndex(win), &r) == 0 && x < r.x + r.w && y < r.y + r.h) return;
    }
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (!SDL_GetWindowWMInfo(win, &wm) || wm.subsystem != SDL_SYSWM_X11) return;
    Display *d = wm.info.x11.display;
    XWindowAttributes root;
    if (!XGetWindowAttributes(d, DefaultRootWindow(d), &root)) return;
    if (x >= root.width || y >= root.height) {
        XMoveWindow(d, wm.info.x11.window, 0, 0);
        XFlush(d);
    }
}

static int keysym_char(KeySym k) {
    /* Latin-1 and the legacy EuroSign have their Unicode values directly. */
    if ((k >= 0x20 && k < 0x7F) || (k >= 0xA0 && k <= 0xFF) || k == XK_EuroSign) return (int)k;
    if (k >= 0x01000100 && k <= 0x0110FFFF) return (int)(k - 0x01000000);
    return 0;
}

static void see_x_event(const SDL_Event *ev) {
    if (!ev->syswm.msg || ev->syswm.msg->subsystem != SDL_SYSWM_X11) return;
    const XEvent *x = &ev->syswm.msg->msg.x11.event;
    x_native = 1;
    x_press = 0;
    x_sym = NoSymbol;
    if ((x->type != KeyPress && x->type != KeyRelease) || !x->xkey.keycode) return;
    x_press = x->type == KeyPress;
    XKeyEvent k = x->xkey;
    k.state &= ~(unsigned)(ControlMask | Mod1Mask | Mod4Mask);
    char buf[32];
    XLookupString(&k, buf, sizeof buf, &x_sym, NULL);
}

/* Classic SDL2 calls both Alt and AltGr Alt by position. Keep an actual
 * Alt on either side, even when both keys are held together. */
static void x_keymods(SDL_Keysym *key) {
    if (x_sym == XK_ISO_Level3_Shift) {
        if (key->scancode == SDL_SCANCODE_RALT) x_altgr |= KMOD_RALT;
        if (key->scancode == SDL_SCANCODE_LALT) x_altgr |= KMOD_LALT;
    }
    x_altgr &= key->mod;
    key->mod &= ~x_altgr;
}
#endif

#ifdef __APPLE__
/* the virtual key codes of the keys that type something, by where they sit on a US keyboard */
static int mac_key(SDL_Scancode sc) {
    static const uint8_t letters[26] = { 0, 11, 8, 2, 14, 3, 5, 4, 34, 38, 40, 37, 46, 45, 31, 35, 12, 15, 1, 17, 32, 9, 13, 7, 16, 6 };
    static const uint8_t digits[10] = { 18, 19, 20, 21, 23, 22, 26, 28, 25, 29 };
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return letters[sc - SDL_SCANCODE_A];
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) return digits[sc - SDL_SCANCODE_1];
    switch (sc) {
    case SDL_SCANCODE_MINUS: return 27;
    case SDL_SCANCODE_EQUALS: return 24;
    case SDL_SCANCODE_LEFTBRACKET: return 33;
    case SDL_SCANCODE_RIGHTBRACKET: return 30;
    case SDL_SCANCODE_BACKSLASH: return 42;
    case SDL_SCANCODE_SEMICOLON: return 41;
    case SDL_SCANCODE_APOSTROPHE: return 39;
    case SDL_SCANCODE_GRAVE: return 50;
    case SDL_SCANCODE_COMMA: return 43;
    case SDL_SCANCODE_PERIOD: return 47;
    case SDL_SCANCODE_SLASH: return 44;
    case SDL_SCANCODE_NONUSBACKSLASH: return 10;
    case SDL_SCANCODE_SPACE: return 49;
    default: return -1;
    }
}

static int mac_types(SDL_Scancode sc, int mod) {
    int key = mac_key(sc);
    TISInputSourceRef src = key >= 0 ? TISCopyCurrentKeyboardLayoutInputSource() : NULL;
    if (!src) return 0;
    CFDataRef data = TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData);
    UInt32 dead = 0;
    UniChar out[4] = { 0 };
    UniCharCount n = 0;
    UInt32 held = ((mod & KMOD_SHIFT ? shiftKey : 0) | (mod & KMOD_CAPS ? alphaLock : 0)) >> 8;
    if (data) UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(data), (UInt16)key, kUCKeyActionDown, held, LMGetKbdType(),
                             kUCKeyTranslateNoDeadKeysMask, &dead, 4, &n, out);
    CFRelease(src);
    return n == 1 && out[0] >= 32 && out[0] != 127 && (out[0] < 0xD800 || out[0] > 0xDFFF) ? out[0] : 0;
}
#endif

static void key_types(const SDL_KeyboardEvent *k, int *plain, int *typed) {
    int sym = k->keysym.sym;
    *plain = sym >= 32 && sym != 127 && sym < 0x110000 ? sym : 0;
#ifdef _WIN32
    if (*plain && *plain <= 0xffff) {
        HKL layout = GetKeyboardLayout(0);
        SHORT key = VkKeyScanExW((wchar_t)*plain, layout);
        if (key != -1) {
            UINT vk = LOBYTE(key), scan = MapVirtualKeyExW(vk, MAPVK_VK_TO_VSC, layout);
            int mods = k->keysym.mod;
            BYTE state[256] = { 0 };
            if (mods & KMOD_SHIFT) state[VK_SHIFT] = 0x80;
            if (mods & KMOD_CAPS) state[VK_CAPITAL] = 1;
            if (mods & KMOD_RALT) state[VK_CONTROL] = state[VK_MENU] = 0x80; /* AltGr */
            /* Flag 4 leaves the keyboard's dead-key state to SDL's text input. */
            WCHAR w[4];
            int n = ToUnicodeEx(vk, scan, state, w, 4, 4, layout);
            *typed = n > 0 ? w[0] : 0;
            if (n >= 2 && IS_SURROGATE_PAIR(w[0], w[1])) *typed = 0x10000 + (w[0] - 0xd800) * 1024 + w[1] - 0xdc00;
            return;
        }
    }
#endif
#ifdef __APPLE__
    *typed = mac_types(k->keysym.scancode, k->keysym.mod);
    if (*typed || mac_key(k->keysym.scancode) >= 0) return;
#endif
#ifdef CB_X11
    if (x_sym != NoSymbol) {
        *typed = keysym_char(x_sym);
        x_sym = NoSymbol;
        if (*typed) return;
    }
#endif
    int upper = !(k->keysym.mod & KMOD_SHIFT) != !(k->keysym.mod & KMOD_CAPS);
    *typed = upper && *plain >= 'a' && *plain <= 'z' ? *plain - 32 : *plain;
}

#ifdef __APPLE__
/* SDL's wheel events have lost what a touchpad says: how far in pixels, and
 * whether fingers are on it, or it glides on by itself, or it has stopped. */
static int wheel_watched;

static void watch_wheel(void) {
    Class cls = objc_getClass("NSEvent");
    if (!cls) return;
    id (^see)(id) = ^id(id e) {
        id its = ((id (*)(id, SEL))objc_msgSend)(e, sel_registerName("window"));
        if (its != (id)nswindow) return e;
        double dx = ((double (*)(id, SEL))objc_msgSend)(e, sel_registerName("scrollingDeltaX"));
        double dy = ((double (*)(id, SEL))objc_msgSend)(e, sel_registerName("scrollingDeltaY"));
        int fine = ((BOOL (*)(id, SEL))objc_msgSend)(e, sel_registerName("hasPreciseScrollingDeltas"));
        unsigned long phase = ((unsigned long (*)(id, SEL))objc_msgSend)(e, sel_registerName("phase"));
        unsigned long glide = ((unsigned long (*)(id, SEL))objc_msgSend)(e, sel_registerName("momentumPhase"));
        unsigned long flags = ((unsigned long (*)(id, SEL))objc_msgSend)(e, sel_registerName("modifierFlags"));
        enum { ENDED = 8, CANCELLED = 16, MAY_BEGIN = 32 };
        int over = (glide & (ENDED | CANCELLED)) || (!glide && (phase & (ENDED | CANCELLED)));
        int how = !fine ? WHEEL_STEPS : over ? WHEEL_END : glide ? WHEEL_GLIDE : WHEEL_TOUCH;
        double scale = fine ? __atomic_load_n(&window_scale, __ATOMIC_RELAXED) / 1000.0 : 1;
        int mods = (flags & 1ul << 17 ? MOD_SHIFT : 0) | (flags & 1ul << 18 ? MOD_CTRL : 0) | (flags & 1ul << 19 ? MOD_ALT : 0) |
                   (flags & 1ul << 20 ? MOD_CMD : 0) | (flags & 1ul << 16 ? MOD_CAPS : 0);
        if (dx == 0 && dy == 0 && how != WHEEL_END && !(phase & MAY_BEGIN)) return e;
        /* the place is the event's own: a move just before it may still be in SDL's queue */
        CGPoint at = ((CGPoint (*)(id, SEL))objc_msgSend)(e, sel_registerName("locationInWindow"));
        int ww, wh, relative = SDL_GetRelativeMouseMode();
        SDL_GetWindowSize(win, &ww, &wh);
        pthread_mutex_lock(&in_mu);
        if (!relative) window_pixel(at.x, wh - at.y, &at_x, &at_y);
        in_event(EV_WHEEL, thousandths(-dx * scale), thousandths(dy * scale), mods, how, at_x, at_y);
        pthread_mutex_unlock(&in_mu);
        cb_notify();
        return glide ? NULL : e;            /* wheel_y() counts what fingers do */
    };
    /* SDL turns momentum off for the whole program: the system would then not even show it here */
    CFStringRef key = CFSTR("AppleMomentumScrollSupported");
    CFTypeRef on = kCFBooleanTrue;
    CFDictionaryRef yes = CFDictionaryCreate(NULL, (const void **)&key, (const void **)&on, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    id defaults = ((id (*)(Class, SEL))objc_msgSend)(objc_getClass("NSUserDefaults"), sel_registerName("standardUserDefaults"));
    if (yes && defaults) ((void (*)(id, SEL, CFDictionaryRef))objc_msgSend)(defaults, sel_registerName("registerDefaults:"), yes);
    if (yes) CFRelease(yes);
    id token = ((id (*)(Class, SEL, unsigned long long, id))objc_msgSend)(cls, sel_registerName("addLocalMonitorForEventsMatchingMask:handler:"),
                                                                         1ull << 22, (id)see);      /* NSEventMaskScrollWheel */
    wheel_watched = token != NULL;
}

/* option_is_alt: a key pressed with option types what it does without, instead of the signs and accents the
 * layout keeps under option. The event is swapped for one that says so, before the system reads it. */
static int option_alt;
static void watch_option(void) {
    static id token;
    Class cls = objc_getClass("NSEvent");
    if (!cls || token) return;
    id (^see)(id) = ^id(id e) {
#define ASK(type, name) ((type (*)(id, SEL))objc_msgSend)(e, sel_registerName(name))
        unsigned long flags = ASK(unsigned long, "modifierFlags");
        if (!option_alt || !(flags & 1ul << 19) || (flags & (1ul << 18 | 1ul << 20)) || ASK(id, "window") != (id)nswindow) return e;
        id plain = ASK(id, "charactersIgnoringModifiers");
        id other = ((id (*)(Class, SEL, unsigned long, CGPoint, unsigned long, double, long, id, id, id, BOOL, unsigned short))objc_msgSend)(
            cls, sel_registerName("keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:charactersIgnoringModifiers:isARepeat:keyCode:"),
            ASK(unsigned long, "type"), ASK(CGPoint, "locationInWindow"), flags, ASK(double, "timestamp"), ASK(long, "windowNumber"), (id)NULL,
            plain, plain, ASK(BOOL, "isARepeat"), ASK(unsigned short, "keyCode"));
        return other ? other : e;
#undef ASK
    };
    token = ((id (*)(Class, SEL, unsigned long long, id))objc_msgSend)(cls, sel_registerName("addLocalMonitorForEventsMatchingMask:handler:"),
                                                                       1ull << 10 | 1ull << 11, (id)see);        /* key down, key up */
    if (token) ((id (*)(id, SEL))objc_msgSend)(token, sel_registerName("retain"));
}
#endif

/* The copied texture and the pointer must agree which side gets an
 * odd spare pixel. Use the same integer rectangle for both. */
static SDL_Rect texture_fit(int w, int h) {
    int pw = fbw, ph = fbh;
    if (tex_gpu && cur_tex == tex_gpu && tex_gpu_w > 0 && tex_gpu_h > 0) {
        pw = tex_gpu_w;
        ph = tex_gpu_h;
    }
    double scale = fmin((double)w / pw, (double)h / ph);
    int vw = (int)round(pw * scale), vh = (int)round(ph * scale);
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    return (SDL_Rect){ (w - vw) / 2, (h - vh) / 2, vw, vh };
}

/* Where a point of the window falls on the picture, in pixel-buffer
 * units. Return the factors for scaling SDL's motion as well. */
static SDL_FPoint window_to_picture(int wx, int wy, float *lx, float *ly) {
    int ww = 0, wh = 0, pw = fbw, ph = fbh;
    SDL_GetWindowSize(win, &ww, &wh);
    if (ww < 1 || wh < 1) { *lx = *ly = -1; return (SDL_FPoint){ 1, 1 }; }
    if (ren) {
        int w = __atomic_load_n(&win_pw, __ATOMIC_RELAXED), h = __atomic_load_n(&win_ph, __ATOMIC_RELAXED);
        SDL_Rect fit = texture_fit(w, h);
        double sx = (double)w / ww, sy = (double)h / wh;
        *lx = (float)((wx * sx - fit.x) * fbw / fit.w);
        *ly = (float)((wy * sy - fit.y) * fbh / fit.h);
        return (SDL_FPoint){ (float)(sx * fbw / fit.w), (float)(sy * fbh / fit.h) };
    }
    gpu_picture_size(__atomic_load_n(&shown_kind, __ATOMIC_RELAXED), fbw, fbh, &pw, &ph);
    if (pw < 1 || ph < 1) { *lx = *ly = -1; return (SDL_FPoint){ 1, 1 }; }
    float scale = (float)ww / (float)pw < (float)wh / (float)ph ? (float)ww / (float)pw : (float)wh / (float)ph;
    float vw = (float)pw * scale, vh = (float)ph * scale;
    *lx = ((float)wx - ((float)ww - vw) * 0.5f) / vw * (float)fbw;
    *ly = ((float)wy - ((float)wh - vh) * 0.5f) / vh * (float)fbh;
    return (SDL_FPoint){ 1, 1 };
}

#endif

/* where a point of the picture falls on the window, in the window's pixels */
static void picture_to_window(float x, float y, int32_t *px, int32_t *py) {
    int w = 0, h = 0, pw = fbw, ph = fbh;
#ifdef CB_SDL
    w = __atomic_load_n(&win_pw, __ATOMIC_RELAXED);
    h = __atomic_load_n(&win_ph, __ATOMIC_RELAXED);
    if (!headless) gpu_picture_size(__atomic_load_n(&shown_kind, __ATOMIC_RELAXED), fbw, fbh, &pw, &ph);
#endif
    if (headless || w < 1 || h < 1 || pw < 1 || ph < 1) { w = fbw * fbscale; h = fbh * fbscale; pw = fbw; ph = fbh; }
    double scale = fmin((double)w / pw, (double)h / ph), vw = pw * scale, vh = ph * scale;
    *px = (int32_t)floor(fmax(-1e6, fmin(1e6, (w - vw) * 0.5 + x / fbw * vw)));
    *py = (int32_t)floor(fmax(-1e6, fmin(1e6, (h - vh) * 0.5 + y / fbh * vh)));
}

#ifdef CB_SDL
/* asks for the last picture to be drawn again, as after the window changed size */
static void show_again(void) {
    pthread_mutex_lock(&shown_mu);
    if (!shown_boot || !no_boot) shown_dirty = 1;
    pthread_cond_signal(&shown_cv);
    pthread_mutex_unlock(&shown_mu);
}

#if (defined(__linux__) || defined(_WIN32)) && defined(CB_NATIVE_GPU)
/* Refresh the timer even when a paused game keeps the same canvas. */
void floor_movie_redraw(void) {
    show_again();
    if (!direct) floor_wake();
}
#endif

/* what an input method is putting together, with its cursor after that many characters; callers hold in_mu */
static void in_compose(const char *text, int at) {
    size_t n = strlen(text);
    if (n >= sizeof pending.compose) for (n = sizeof pending.compose - 1; n && (text[n] & 0xC0) == 0x80; n--) { }
    memcpy(pending.compose, text, n);
    pending.ncompose = (int)n;
    int i = 0;
    while (i < (int)n && (at > 0 || (text[i] & 0xC0) == 0x80)) { i++; if ((text[i] & 0xC0) != 0x80) at--; }
    pending.compose_at = i;
}

static void handle_event(SDL_Event *ev, int *quit) {
    if (ev->type == SDL_QUIT) { __atomic_store_n(quit, 1, __ATOMIC_RELAXED); return; }
#ifdef _WIN32
    if (ev->type == SDL_CLIPBOARDUPDATE) { cb_notify(); return; }
    /* On a bundled game Alt+Enter belongs to the window. Consume the key
     * through release even if Alt comes up first (Enter can submit a form). */
    static int fullscreen_key;
    if (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST) fullscreen_key = 0;
    if ((ev->type == SDL_KEYDOWN || ev->type == SDL_KEYUP) && ev->key.keysym.sym == SDLK_RETURN && cb_bundle()) {
        if (ev->type == SDL_KEYDOWN && !ev->key.repeat) {
            fullscreen_key = (ev->key.keysym.mod & KMOD_ALT) != 0;
            if (fullscreen_key) SDL_SetWindowFullscreen(win, SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        }
        if (fullscreen_key) {
            if (ev->type == SDL_KEYUP) fullscreen_key = 0;
            return;
        }
    }
    if (ev->type == SDL_DISPLAYEVENT || (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED)) {
        update_display_period();
        update_window_pixels();
    }
#endif
    if (ev->type == SDL_WINDOWEVENT && (ev->window.event == SDL_WINDOWEVENT_SIZE_CHANGED || ev->window.event == SDL_WINDOWEVENT_EXPOSED)) {
        update_window_pixels();
        show_again();
    }
#ifdef CB_X11
    if (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) check_x_display(0);
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) check_x_display(1);
#endif
    if (ev->type == SDL_SYSWMEVENT) { see_x_event(ev); return; }
    if (ev->type == SDL_KEYDOWN || ev->type == SDL_KEYUP) x_keymods(&ev->key.keysym);
#endif
    /* ctrl+V or cmd+V: the clipboard comes as typed text, in the same tick as the key. Fetched before the
     * lock, since the program that holds it may be slow to answer. Not for a program that only takes
     * events: it asks for the clipboard itself, if it was given leave to. */
    char *clip = NULL;
    if (ev->type == SDL_KEYDOWN && ev->key.keysym.sym == SDLK_v &&
        (ev->key.keysym.mod & (KMOD_CTRL | KMOD_GUI)) && !(ev->key.keysym.mod & KMOD_ALT) &&
        (__atomic_load_n(&takes_text, __ATOMIC_RELAXED) || !__atomic_load_n(&takes_events, __ATOMIC_RELAXED)))
        clip = SDL_GetClipboardText();
    int plain = 0, typed = 0, seen = 1;
    if (ev->type == SDL_KEYDOWN || ev->type == SDL_KEYUP) key_types(&ev->key, &plain, &typed);
    pthread_mutex_lock(&in_mu);
    switch (ev->type) {
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        int down = ev->type == SDL_KEYDOWN, symbol = map_symbol(ev->key.keysym), place = map_position(ev->key.keysym.scancode);
        in_key(0, symbol, down, ev->key.repeat);
        in_key(1, place, down, ev->key.repeat);
        now_mods = mods_of(ev->key.keysym.mod);
        Event *key = in_event(down ? EV_KEY : EV_KEY_UP, symbol, place, now_mods, ev->key.repeat, plain, typed);
#ifdef CB_X11
        /* SDL2 sends the physical press even when XFilterEvent consumed it,
         * before the X event could be forwarded. Only infer that once we
         * have seen native X events from this driver. */
        if (key && down && x_native && !x_press) key->v[8] = 1;
        x_press = 0;
#else
        (void)key;
#endif
        if (clip) in_text(clip);
        break;
    }
    case SDL_TEXTINPUT: {
        in_text(ev->text.text);
        in_event_text(ev->text.text, now_mods);
        break;
    }
    case SDL_TEXTEDITING:
        in_compose(ev->edit.text, ev->edit.start);
        break;
#if SDL_VERSION_ATLEAST(2, 0, 22)
    case SDL_TEXTEDITING_EXT:
        in_compose(ev->editExt.text, ev->editExt.start);
        SDL_free(ev->editExt.text);
        break;
#endif
    case SDL_MOUSEMOTION: {
#ifdef _WIN32
        /* Motion outside capture can be an absolute move to or from another
         * application. Do not turn that into a look around on refocusing. */
        if (__atomic_load_n(&want_capture, __ATOMIC_RELAXED) && (!pending.focused || !SDL_GetRelativeMouseMode())) break;
#endif
        int wx, wy;
        float lx, ly;
        SDL_GetMouseState(&wx, &wy);
        SDL_FPoint scale = window_to_picture(wx, wy, &lx, &ly);
        /* Captured motion is raw input, independent of window size. */
        if (SDL_GetRelativeMouseMode()) scale = (SDL_FPoint){ 1, 1 };
        in_move(lx, ly, ev->motion.xrel * scale.x, ev->motion.yrel * scale.y);
        pending.inside = lx >= 0 && ly >= 0 && lx < (float)fbw && ly < (float)fbh;
        int32_t px, py;
        window_pixel(ev->motion.x, ev->motion.y, &px, &py);
        in_event(EV_MOUSE, ev->motion.xrel, ev->motion.yrel, now_mods, 0, px, py);
        at_x = px;
        at_y = py;
        break;
    }
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        in_button(ev->button.button, ev->type == SDL_MOUSEBUTTONDOWN);
        window_pixel(ev->button.x, ev->button.y, &at_x, &at_y);
        in_event(ev->type == SDL_MOUSEBUTTONDOWN ? EV_BUTTON : EV_BUTTON_UP, ev->button.button, 0, now_mods, ev->button.clicks, at_x, at_y);
        break;
    case SDL_MOUSEWHEEL: {
        float flip = ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        pending.wheel_x += ev->wheel.preciseX * flip;
        pending.wheel_y += ev->wheel.preciseY * flip;
#ifdef __APPLE__
        if (wheel_watched) break;
#endif
        in_event(EV_WHEEL, thousandths(ev->wheel.preciseX * flip), thousandths(ev->wheel.preciseY * flip), now_mods, WHEEL_STEPS, at_x, at_y);
        break;
    }
    case SDL_WINDOWEVENT:
        if (ev->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            pending.focused = 1;
            now_mods = mods_of(SDL_GetModState());
            in_event(EV_FOCUS, 1, 0, now_mods, 0, at_x, at_y);
        } else if (ev->window.event == SDL_WINDOWEVENT_LEAVE) pending.inside = 0;
        else if (ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            /* key-ups that happen elsewhere never reach us: let everything go */
            pending.focused = 0;
#ifdef _WIN32
            pending.dx = pending.dy = 0;
            pending.ncompose = pending.compose_at = 0;
#endif
            for (int w = 0; w < 2; w++)
                for (int k = 0; k < CBK_COUNT; k++)
                    if (pending.held[w][k]) in_key(w, k, 0, 0);
            for (int b = 1; b < NBUTTONS; b++) in_button(b, 0);
            now_mods = 0;
            in_event(EV_FOCUS, 0, 0, 0, 0, at_x, at_y);
        } else seen = 0;
        break;
    default: seen = 0; break;
    }
    pthread_mutex_unlock(&in_mu);
    if (seen) cb_notify();
    if (clip) SDL_free(clip);
}

/* real pixels in the units the OS measures windows in: as many as it takes */
static int points(int px) {
    int s = __atomic_load_n(&window_scale, __ATOMIC_RELAXED);
    return s <= 1000 ? px : (int)(((int64_t)px * 1000 + (px < 0 ? 0 : s - 1)) / s);
}

#ifdef CB_X11
static void size_hints(Display *d, Window w, const Asks *a) {
    XSizeHints *hints = XAllocSizeHints();
    long told;
    if (!hints) return;
    XGetWMNormalHints(d, w, hints, &told);
    if (a->what & ASK_MIN) {
        hints->flags |= PMinSize;
        hints->min_width = a->min_w;
        hints->min_height = a->min_h;
    }
    if (a->step_w && a->what & (ASK_STEPS | ASK_MIN)) {     /* counted from the least size */
        hints->flags |= PResizeInc | PBaseSize;
        hints->width_inc = a->step_w;
        hints->height_inc = a->step_h;
        hints->base_width = a->min_w > a->step_w ? a->min_w - a->step_w : 0;
        hints->base_height = a->min_h > a->step_h ? a->min_h - a->step_h : 0;
    }
    XSetWMNormalHints(d, w, hints);
    XFree(hints);
}

/* SDL would wait each time for the window manager to have its say, 10 ms or more; it hears of the changes by their
 * events. A window that is not on the screen is no window manager's business yet, and changes at once.
 * Returns what of it is done. */
static int asks_x11(const Asks *a) {
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    int what = a->what & (ASK_MIN | ASK_STEPS | ASK_SIZE | ASK_MOVE), sw = 0, sh = 0;
    if (!what || !SDL_GetWindowWMInfo(win, &wm) || wm.subsystem != SDL_SYSWM_X11) return 0;
    Display *d = wm.info.x11.display;
    Window w = wm.info.x11.window;
    XWindowAttributes is;
    XWindowChanges to;
    unsigned mask = 0;
    if (!XGetWindowAttributes(d, w, &is)) return 0;
    int unseen = is.map_state == IsUnmapped;
    if (!unseen) what &= ~ASK_MOVE;     /* where its frame goes: SDL knows */
    if (what & (ASK_MIN | ASK_STEPS)) size_hints(d, w, a);
    sw = is.width;
    sh = is.height;
    if (what & ASK_SIZE) sw = points(a->w), sh = points(a->h);
    if (what & (ASK_SIZE | ASK_MIN)) {
        if (a->min_w > sw) sw = a->min_w;
        if (a->min_h > sh) sh = a->min_h;
    }
    if (sw != is.width || sh != is.height) mask |= CWWidth | CWHeight, to.width = sw, to.height = sh;
    if (what & ASK_MOVE) mask |= CWX | CWY, to.x = points(a->x), to.y = points(a->y);
    if (mask && !unseen) {
        XConfigureWindow(d, w, mask, &to);
        XFlush(d);
    } else if (mask) {
        XSetWindowAttributes ours = { .override_redirect = True }, theirs = { .override_redirect = False };
        XChangeWindowAttributes(d, w, CWOverrideRedirect, &ours);
        XConfigureWindow(d, w, mask, &to);
        XChangeWindowAttributes(d, w, CWOverrideRedirect, &theirs);
        XSync(d, False);
        SDL_PumpEvents();
        update_window_pixels();
        show_again();
    }
    return what;
}
#endif

/* Puts the window on the screen. SDL would wait until the window manager is done with it, in steps of 10 ms;
 * the window thread has better to do, and SDL hears of it when it has happened. */
static void show_window(void) {
#ifdef CB_X11
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (SDL_GetWindowWMInfo(win, &wm) && wm.subsystem == SDL_SYSWM_X11) {
        XMapRaised(wm.info.x11.display, wm.info.x11.window);
        XFlush(wm.info.x11.display);
        return;
    }
#endif
    SDL_ShowWindow(win);
}

#ifdef _WIN32
/* SDL reports a drag when it is over. Windows asks first, in WM_SIZING,
 * which lets us adjust just the edges being dragged. Rectangles include
 * the window frame, increments are counted in client pixels. */
static int stepped(int n, int base, int step) {
    int count = n > base ? (n - base + step / 2) / step : 0;
    return base || count ? base + count * step : step;
}

static LRESULT CALLBACK win_sizing(HWND hwnd, UINT msg, WPARAM edge, LPARAM data, UINT_PTR id, DWORD_PTR ref) {
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, win_sizing, id);
    if (msg == WM_SIZING) {
        const Asks *a = (const Asks *)ref;
        RECT frame, client, *r = (RECT *)data;
        if (r && GetWindowRect(hwnd, &frame) && GetClientRect(hwnd, &client)) {
            int bx = frame.right - frame.left - client.right, by = frame.bottom - frame.top - client.bottom;
            int w = bx + stepped(r->right - r->left - bx, a->min_w, a->step_w);
            int h = by + stepped(r->bottom - r->top - by, a->min_h, a->step_h);
            if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) r->left = r->right - w;
            if (edge == WMSZ_RIGHT || edge == WMSZ_TOPRIGHT || edge == WMSZ_BOTTOMRIGHT) r->right = r->left + w;
            if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r->top = r->bottom - h;
            if (edge == WMSZ_BOTTOM || edge == WMSZ_BOTTOMLEFT || edge == WMSZ_BOTTOMRIGHT) r->bottom = r->top + h;
            return TRUE;
        }
    }
    return DefSubclassProc(hwnd, msg, edge, data);
}
#endif

static void window_asks(const Asks *all) {
    Asks left = *all, *a = &left;
#ifdef CB_X11
    a->what &= ~asks_x11(a);
#endif
    if (a->what & ASK_CLASS) {
#ifdef CB_X11
        SDL_SysWMinfo wm;
        SDL_VERSION(&wm.version);
        if (SDL_GetWindowWMInfo(win, &wm) && wm.subsystem == SDL_SYSWM_X11) {
            XClassHint hint = { (char *)a->instance, (char *)a->kind };
            XSetClassHint(wm.info.x11.display, wm.info.x11.window, &hint);
            XFlush(wm.info.x11.display);
        }
#endif
    }
    if (a->what & ASK_MIN) SDL_SetWindowMinimumSize(win, points(a->min_w), points(a->min_h));
    if (a->step_w && a->what & (ASK_STEPS | ASK_MIN)) {     /* counted from the least size */
#ifdef _WIN32
        static Asks sizing;             /* only the window thread reads or writes this */
        sizing = *a;
        if (window_number) SetWindowSubclass(LongToHandle(window_number), win_sizing, 1, (DWORD_PTR)&sizing);
#endif
#ifdef CB_X11
        SDL_SysWMinfo wm;
        SDL_VERSION(&wm.version);
        if (SDL_GetWindowWMInfo(win, &wm) && wm.subsystem == SDL_SYSWM_X11) size_hints(wm.info.x11.display, wm.info.x11.window, a);
#endif
#ifdef __APPLE__
        if (nswindow) ((void (*)(id, SEL, CGSize))objc_msgSend)((id)nswindow, sel_registerName("setContentResizeIncrements:"), CGSizeMake(points(a->step_w), points(a->step_h)));
#endif
    }
    if (a->what & ASK_OPACITY) {
#ifdef __APPLE__
        solid = (float)(1000 - a->clear) / 1000.0f;
        if (!veiled)
#endif
        SDL_SetWindowOpacity(win, (float)(1000 - a->clear) / 1000.0f);
    }
    if (a->what & ASK_FIXED) SDL_SetWindowResizable(win, a->fixed ? SDL_FALSE : SDL_TRUE);
    if (a->what & ASK_SIZE) {
        SDL_SetWindowSize(win, points(a->w), points(a->h));
        update_window_pixels();
        show_again();
    }
    if (a->what & ASK_MOVE) SDL_SetWindowPosition(win, points(a->x), points(a->y));
    if (a->what & ASK_FULLSCREEN) {
        /* Desktop fullscreen keeps the display's mode. SDL restores the
         * windowed dimensions, including when changing displays. */
        SDL_SetWindowFullscreen(win, a->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
        update_window_pixels();
        show_again();
    }
    if (a->what & ASK_AREA) {
        SDL_Rect r = { points(a->area[0]), points(a->area[1]), points(a->area[2]), points(a->area[3]) };
        SDL_SetTextInputRect(&r);
    }
#ifdef __APPLE__
    if (a->what & ASK_OPTION) { option_alt = a->option; watch_option(); }
#endif
}

static void title_put(const char *t) {
    SDL_SetWindowTitle(win, t);
#ifdef CB_X11
    /* SDL leaves the title as it was if the C library's locale can't say a character of it */
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (!SDL_GetWindowWMInfo(win, &wm) || wm.subsystem != SDL_SYSWM_X11) return;
    Display *d = wm.info.x11.display;
    Atom utf8 = XInternAtom(d, "UTF8_STRING", False), names[] = { XInternAtom(d, "_NET_WM_NAME", False), XA_WM_NAME };
    for (int i = 0; i < 2; i++) XChangeProperty(d, wm.info.x11.window, names[i], utf8, 8, PropModeReplace, (const unsigned char *)t, (int)strlen(t));
    XFlush(d);
#endif
}

/* what the program asked of the window since the last look (window thread) */
static void window_wishes(void) {
    static int have_shape, x_events;
    static SDL_Cursor *shapes[3];
    pthread_mutex_lock(&title_mu);
    char *t = title_new && title_text ? xstrdup(title_text) : NULL;
    title_new = 0;
    pthread_mutex_unlock(&title_mu);
    if (t) title_put(t);
    free(t);
    int shape = __atomic_load_n(&want_shape, __ATOMIC_RELAXED);
    if (shape != have_shape) {
        static const SDL_SystemCursor kinds[3] = { SDL_SYSTEM_CURSOR_ARROW, SDL_SYSTEM_CURSOR_IBEAM, SDL_SYSTEM_CURSOR_HAND };
        if (!shapes[shape]) shapes[shape] = SDL_CreateSystemCursor(kinds[shape]);
        if (shapes[shape]) SDL_SetCursor(shapes[shape]);
        have_shape = shape;
    }
    pthread_mutex_lock(&title_mu);
    Asks a = asks;
    asks.what = 0;
    pthread_mutex_unlock(&title_mu);
    if (a.what) window_asks(&a);
    if (__atomic_exchange_n(&want_attention, 0, __ATOMIC_RELAXED) && !(SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS)) {
#if SDL_VERSION_ATLEAST(2, 0, 16)
        SDL_FlashWindow(win, SDL_FLASH_UNTIL_FOCUSED);
#endif
    }
#ifdef CB_X11
    if (!x_events && __atomic_load_n(&takes_events, __ATOMIC_RELAXED)) SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE), x_events = 1;
#endif
    (void)x_events;
}

static double wall_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}
#endif

static int copy_late;                   /* game thread only: SDL still needs the last GPU picture */

/* The game thread hands over the picture it just finished. */
static void publish(int wait_ms) {
    copy_late = 0;
    (void)wait_ms;
    if (headless) return;
#ifdef CB_SDL
    if (booting) {
        /* nothing drawn yet: the boot picture stays up */
        if (show_gpu ? gpu_frame_count() <= booting_frames : !fb_drawn) return;
        booting = 0;
    }
    __atomic_store_n(&shown_kind, show_gpu, __ATOMIC_RELAXED);
    if (direct) {
        /* a GPU frame is already where the presenter will find it; one that was shown
         * as soon as it was drawn (gpu_show) is not shown again at the tick's end */
        static uint64_t published;
        if (show_gpu) {
            uint64_t n = gpu_frame_count();
            if (n == published) return;
            published = n;
        }
        pthread_mutex_lock(&shown_mu);
        int late = shown_dirty && !shown_boot;
        if (!show_gpu) memcpy(shown_fb, fb, (size_t)fbw * (size_t)fbh * sizeof *fb);
        shown_is_gpu = show_gpu;
        shown_boot = 0;
        shown_dirty = 1;
        pthread_cond_signal(&shown_cv);
        pthread_mutex_unlock(&shown_mu);
        if (late) { pthread_mutex_lock(&stats_mu); replaced++; pthread_mutex_unlock(&stats_mu); }
        return;
    }
    int gw = 0, gh = 0;
    const uint8_t *g = show_gpu ? gpu_capture(&gw, &gh, wait_ms, &copy_late) : NULL;
    if (show_gpu && !g) return;         /* not back from the GPU yet: the last picture stays up */
    pthread_mutex_lock(&shown_mu);
    if (g) {
        size_t need = (size_t)gw * (size_t)gh * 4;
        if (need > shown_gpu_cap) {
            uint8_t *p = realloc(shown_gpu, need);
            if (p) { shown_gpu = p; shown_gpu_cap = need; }
        }
        if (need <= shown_gpu_cap) {
            memcpy(shown_gpu, g, need);
            shown_gw = gw;
            shown_gh = gh;
            shown_is_gpu = 1;
        }
#ifdef _WIN32
        else { pthread_mutex_unlock(&shown_mu); return; }
#endif
    } else {
        memcpy(shown_fb, fb, (size_t)fbw * (size_t)fbh * sizeof *fb);
        shown_is_gpu = 0;
    }
    shown_boot = 0;
    int was_dirty = shown_dirty;
#ifdef _WIN32
    copy_pending = 1;
#endif
    shown_dirty = 1;
    pthread_mutex_unlock(&shown_mu);
    if (!was_dirty) floor_wake();
#endif
}

void floor_publish(void) { publish(6); }

/* A sleeping program may never draw again. Collect a late copy without
 * waiting on the GPU or making the program take another tick. */
int floor_retry_picture(void) {
    if (copy_late) publish(0);
    return copy_late;
}

/* for tests: asks the window thread to take the window off the screen, or put it back */
int floor_window_show(int show) {
#ifdef CB_SDL
    if (headless || !win) return -1;
    __atomic_store_n(&want_shown, show, __ATOMIC_RELAXED);
#ifdef _WIN32
    /* A second launch of a bundle asks its first window to come forward,
     * even if it was never hidden with window_show. */
    __atomic_store_n(&want_raise, show, __ATOMIC_RELEASE);
#endif
    floor_wake();
    return 0;
#else
    (void)show;
    return -1;
#endif
}

/* wakes the window thread out of its wait */
void floor_wake(void) {
#ifdef CB_SDL
    if (headless || !wake_event) return;
#ifdef CB_X11
    if (wait_x) { if (write(wake_fd, &(uint64_t){ 1 }, 8) < 0) {} return; }
#endif
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = wake_event;
    SDL_PushEvent(&ev);
#endif
}

#ifdef CB_SDL
/* The presenter: a thread whose whole job is to put each finished frame on
 * the window. It is the only one that ever waits for the display, so a
 * display that stops taking frames (a hidden window, a busy window manager)
 * holds up nothing else. */
static void *present_main(void *arg) {
    int *quit = arg;
#ifdef __APPLE__
    pthread_setname_np("cbang presenter");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    cb_join_game_group();
#endif
    uint32_t *mine = malloc((size_t)fbw * (size_t)fbh * sizeof *mine);
    uint32_t *boot = NULL, black = 0xFF000000u;
    size_t boot_cap = 0;
    int boot_made_w = 0, boot_made_h = 0;
    double holdoff = 0;
    int again_ms = 0, owed = 0;         /* owed: a frame was not taken while the program was still busy */
    /* test hook: pretend the first frames each take this long to show */
    const char *env = getenv("CBANG_TEST_PRESENT_STALL_MS");
    int stall_ms = env ? atoi(env) : 0, stalls = 4;
    while (mine && !__atomic_load_n(quit, __ATOMIC_RELAXED)) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += __atomic_load_n(&event_wait, __ATOMIC_RELAXED) * 1000000L;
        while (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
        pthread_mutex_lock(&shown_mu);
        if (!shown_dirty && !(owed && cb_waiting())) pthread_cond_timedwait(&shown_cv, &shown_mu, &until);
        if (owed && cb_waiting()) shown_dirty = 1;
#ifdef CB_DISPLAYLINK
        /* The next picture may come too soon after the last. It waits here, and what is newest goes then. */
        double early = shown_dirty && shown_is_gpu && !shown_boot ? gpu_window_early() : 0;
        if (early > 0) {
            pthread_mutex_unlock(&shown_mu);
            nap(early);
            pthread_mutex_lock(&shown_mu);
        }
#endif
        int dirty = shown_dirty, is_gpu = shown_is_gpu, is_boot = shown_boot;
        if (dirty && !is_gpu && !is_boot) memcpy(mine, shown_fb, (size_t)fbw * (size_t)fbh * sizeof *mine);
        shown_dirty = 0;
        pthread_mutex_unlock(&shown_mu);
        if (!dirty) continue;
        double p0 = wall_ms();
        int shown = 0;
        if (is_boot) {
            /* made at the window's own size, so that it covers it exactly */
            int w = __atomic_load_n(&win_pw, __ATOMIC_RELAXED), h = __atomic_load_n(&win_ph, __ATOMIC_RELAXED);
            if (w > 8192) w = 8192;
            if (h > 8192) h = 8192;
            if (boot_px && w > 0 && h > 0 && (w != boot_made_w || h != boot_made_h)) {
                boot_cover(w, h, &boot, &boot_cap);
                if (boot && boot_cap >= (size_t)w * (size_t)h) { boot_made_w = w; boot_made_h = h; }
            }
            int ready = boot && boot_made_w > 0;
            if (p0 >= holdoff && __atomic_load_n(&win_visible, __ATOMIC_RELAXED))
                shown = ready ? gpu_window_present(boot, boot_made_w, boot_made_h, 0) : gpu_window_present(&black, 1, 1, 0);
            if (shown) boot_shown(1);
            else if (__atomic_load_n(&win_visible, __ATOMIC_RELAXED)) {
                /* not taken (a window not on the screen yet takes nothing): offer it again shortly */
                pthread_mutex_lock(&shown_mu);
                if (shown_boot) shown_dirty = 1;
                pthread_mutex_unlock(&shown_mu);
                struct timespec d = { 0, 8000000L };
                nanosleep(&d, NULL);
            }
        } else if (p0 >= holdoff && __atomic_load_n(&win_visible, __ATOMIC_RELAXED)) {
            shown = gpu_window_present(mine, fbw, fbh, is_gpu);
            if (shown) boot_shown(0);
        }
        if (shown && stall_ms > 0 && stalls > 0) { SDL_Delay((Uint32)stall_ms); stalls--; }
        double took = wall_ms() - p0;           /* before the pause below, which is no sign of a slow display */
        owed = !shown && !is_boot && __atomic_load_n(&win_visible, __ATOMIC_RELAXED);
        /* A program that sleeps until something happens draws no other frame soon, so one the window
         * did not take must be offered again. An invisible window is offered it when it is seen again. */
        if (shown) again_ms = 0;
        else if (!is_boot && cb_waiting() && __atomic_load_n(&win_visible, __ATOMIC_RELAXED)) {
            again_ms = again_ms ? again_ms < 200 ? again_ms * 2 : 200 : 4;
            struct timespec d = { 0, again_ms * 1000000L };
            nanosleep(&d, NULL);
            pthread_mutex_lock(&shown_mu);
            shown_dirty = 1;
            pthread_mutex_unlock(&shown_mu);
        }
        pthread_mutex_lock(&vb_mu);
        uint64_t vb_now = vb_count;
        pthread_mutex_unlock(&vb_mu);
        pthread_mutex_lock(&stats_mu);
        if (shown) {
            presents++;
            pictures += !is_boot || boot_px;
            present_sum += took;
            if (took > present_max) present_max = took;
            if (took > 1000.0 / 60) slow_presents++;
            /* shown in one refresh, and the next frame not until two or more later: the display repeated a picture */
            if (shown_at && !cb_waiting() && vb_now > shown_at + 1 && vb_now < shown_at + 60) missed_refreshes += vb_now - shown_at - 1;
            shown_at = vb_now;
        } else skipped_presents++;
        pthread_mutex_unlock(&stats_mu);
        if (shown && !is_boot) cb_pictured();
        if (shown && __atomic_load_n(&veiled, __ATOMIC_RELAXED)) floor_wake();
        if (!shown && took > 100) holdoff = p0 + took + 300;    /* the display is not taking frames: stop offering for a moment */
#ifndef CB_DISPLAYLINK
        if (shown && vsync_on && !link_on) vblank_signal(1, 0, mono_ns());
#endif
    }
    free(mine);
    free(boot);
    cb_leave_game_group();
    return NULL;
}

/* the boot picture through SDL's renderer, covering the window; frames are copied to the window (no GPU drawing onto it) */
static void boot_render(void) {
    static SDL_Texture *t;
    if (!boot_px) return;
    if (!t) {
        t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, boot_w, boot_h);
        if (!t) return;
        SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
        SDL_UpdateTexture(t, NULL, boot_px, boot_w * (int)sizeof *boot_px);
    }
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(ren, &w, &h) || w < 1 || h < 1) return;
    double s = (double)w / boot_w > (double)h / boot_h ? (double)w / boot_w : (double)h / boot_h;
    SDL_Rect src;
    src.w = (int)(w / s + 0.5);
    src.h = (int)(h / s + 0.5);
    if (src.w > boot_w) src.w = boot_w;
    if (src.h > boot_h) src.h = boot_h;
    src.x = (boot_w - src.w) / 2;
    src.y = (boot_h - src.h) / 2;
    SDL_RenderCopy(ren, t, &src, NULL);
}

static inline void upload_picture(int canvas, int w, int h, const uint8_t *rgba, const uint32_t *pixels) {
    if (canvas) {
        if (!tex_gpu || w != tex_gpu_w || h != tex_gpu_h) {
            if (tex_gpu) SDL_DestroyTexture(tex_gpu);
            tex_gpu = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, w, h);
            tex_gpu_w = w;
            tex_gpu_h = h;
        }
        if (tex_gpu) { SDL_UpdateTexture(tex_gpu, NULL, rgba, w * 4); cur_tex = tex_gpu; }
        else cur_tex = tex;
    } else {
        SDL_UpdateTexture(tex, NULL, pixels, fbw * (int)sizeof *pixels);
        cur_tex = tex;
    }
}

/* The window thread's wait. SDL's wakes itself through the X server for every event it finds while waiting, so that
 * each key makes it go round twice. */
static int wait_event(SDL_Event *ev, int ms) {
#ifdef CB_X11
    if (wait_x) {
        if (!XEventsQueued(wait_x, QueuedAfterFlush) && !SDL_HasEvents(SDL_FIRSTEVENT, SDL_LASTEVENT)) {
            struct pollfd p[2] = { { .fd = ConnectionNumber(wait_x), .events = POLLIN }, { .fd = wake_fd, .events = POLLIN } };
            if (poll(p, 2, ms) > 0 && p[1].revents) { uint64_t n; if (read(wake_fd, &n, 8) < 0) {} }
        }
        return SDL_PollEvent(ev);
    }
#endif
    return SDL_WaitEventTimeout(ev, ms);
}
#endif

/* The main thread's whole job while a game runs: wait in the OS event loop,
 * take input, and show each frame the game hands over (or, when the GPU
 * draws onto the window itself, leave that to the presenter). */
void floor_window_loop(int *quit) {
#ifdef CB_SDL
    double holdoff = 0, checked = 0, stalled = 0;
    int retry = 0;
    int have_capture = 0, have_cursor = 1, have_shown = !(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN);
    pthread_t present_thread;
    int presenting = direct && pthread_create(&present_thread, NULL, present_main, quit) == 0;
    SDL_StartTextInput();
    /* a window opened in the background was never given the focus, and no event says so */
    pthread_mutex_lock(&in_mu);
    pending.focused = (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) != 0;
    pthread_mutex_unlock(&in_mu);
    /* test hook: pretend the window system holds this thread for a while every second */
    const char *env = getenv("CBANG_TEST_WINDOW_STALL_MS");
    int stall_ms = env ? atoi(env) : 0;
    while (!__atomic_load_n(quit, __ATOMIC_RELAXED)) {
        SDL_Event ev;
        if (stall_ms > 0 && wall_ms() - stalled > 1000) {
            SDL_Delay((Uint32)stall_ms);
            stalled = wall_ms();
        }
#if defined(CB_DISPLAYLINK) || defined(_WIN32)
        int ms = veiled ? 20 : __atomic_load_n(&event_wait, __ATOMIC_RELAXED);
        if (retry) ms = (int)fmax(0, fmin(ms, ceil(holdoff - wall_ms())));
        int got = wait_event(&ev, ms);
#else
        int resting = !direct && !retry && __atomic_load_n(&copy_rest, __ATOMIC_ACQUIRE);
        int got = direct || resting ? wait_event(&ev, __atomic_load_n(&event_wait, __ATOMIC_RELAXED)) : SDL_PollEvent(&ev);
#endif
        double busy0 = wall_ms();
        while (got) {
            handle_event(&ev, quit);
            got = SDL_PollEvent(&ev);
        }
        if (busy0 - checked > 1000) {
            update_display_period();
            update_window_pixels();
#ifdef _WIN32
            desk_poll();
#endif
            checked = busy0;
        }
#ifdef _WIN32
        int raise_now = __atomic_exchange_n(&want_raise, 0, __ATOMIC_ACQUIRE);
#endif
        int shown_now = __atomic_load_n(&want_shown, __ATOMIC_RELAXED);
        window_wishes();                /* before it is shown: window managers look then */
        /* one asked for but not on the screen yet cannot be taken off it: when it is */
        if (shown_now != have_shown && (shown_now || !(SDL_GetWindowFlags(win) & SDL_WINDOW_HIDDEN))) {
#ifdef __APPLE__
            static int forward;
            if (shown_now && !forward++) step_forward(solid > 0);
            SDL_SetHint("SDL_WINDOW_ACTIVATE_WHEN_SHOWN", solid > 0 ? "1" : "0");
            if (shown_now) {
                pthread_mutex_lock(&stats_mu);
                veil_shown = pictures;
                pthread_mutex_unlock(&stats_mu);
                veil_until = wall_ms() + 300;
                __atomic_store_n(&veiled, 1, __ATOMIC_RELAXED);
                SDL_SetWindowOpacity(win, 0);
            }
#endif
            if (shown_now) show_window(); else SDL_HideWindow(win);
#ifdef __APPLE__
            /* the window of an application that is not in front would go behind the others */
            if (shown_now && nswindow && solid <= 0) ((void (*)(id, SEL))objc_msgSend)((id)nswindow, sel_registerName("orderFrontRegardless"));
#endif
            have_shown = shown_now;
        }
#ifdef _WIN32
        if (raise_now && shown_now) {
            if (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(win);
            SDL_RaiseWindow(win);
        }
#endif
#ifdef __APPLE__
        if (veiled) {
            pthread_mutex_lock(&stats_mu);
            uint64_t n = pictures;
            pthread_mutex_unlock(&stats_mu);
            if (n != veil_shown || wall_ms() > veil_until) {
                __atomic_store_n(&veiled, 0, __ATOMIC_RELAXED);
                SDL_SetWindowOpacity(win, solid);
            }
        }
#endif
        int visible = window_visible(), was = __atomic_exchange_n(&win_visible, visible, __ATOMIC_RELAXED);
        if (visible && !was) show_again();      /* what was drawn meanwhile was not shown */
        int capture = __atomic_load_n(&want_capture, __ATOMIC_RELAXED), cursor = __atomic_load_n(&want_cursor, __ATOMIC_RELAXED);
#ifdef _WIN32
        if (!visible || SDL_GetKeyboardFocus() != win) { capture = 0; cursor = 1; }
#endif
        if (capture != have_capture) { SDL_SetRelativeMouseMode(capture ? SDL_TRUE : SDL_FALSE); have_capture = capture; }
        if (cursor != have_cursor) { SDL_ShowCursor(cursor ? SDL_ENABLE : SDL_DISABLE); have_cursor = cursor; }
        if (direct) {
            double away = wall_ms() - busy0;
            pthread_mutex_lock(&stats_mu);
            if (away > window_busy_max) window_busy_max = away;
            pthread_mutex_unlock(&stats_mu);
            continue;
        }

        pthread_mutex_lock(&shown_mu);
        int dirty = shown_dirty, is_boot = shown_boot;
#ifdef _WIN32
        /* Even a texture upload can wait on the display driver. Trade
         * buffers with the game and drop its lock before touching SDL. */
        int fresh = copy_pending, canvas = shown_is_gpu, w = shown_gw, h = shown_gh;
        if (fresh && canvas) {
            uint8_t *p = upload_gpu;
            size_t n = upload_gpu_cap;
            upload_gpu = shown_gpu;
            upload_gpu_cap = shown_gpu_cap;
            shown_gpu = p;
            shown_gpu_cap = n;
        } else if (fresh) {
            uint32_t *p = upload_fb;
            upload_fb = shown_fb;
            shown_fb = p;
        }
        copy_pending = 0;
#else
        if (dirty && !is_boot) upload_picture(shown_is_gpu, shown_gw, shown_gh, shown_gpu, shown_fb);
#endif
        shown_dirty = 0;
        pthread_mutex_unlock(&shown_mu);
#ifdef _WIN32
        if (fresh) upload_picture(canvas, w, h, upload_gpu, upload_fb);
#endif

        int presented = 0;
#if defined(CB_DISPLAYLINK) || defined(_WIN32)
        int want = dirty || retry;      /* nothing new, nothing to show */
#else
        int want = dirty || !resting;   /* presenting is also how we learn the display refreshed */
#endif
        if (want) {
            double p0 = wall_ms();
            retry = visible && p0 < holdoff;    /* even if the program sleeps before we can show this picture */
            if (p0 < holdoff || !visible) {
                pthread_mutex_lock(&stats_mu);
                skipped_presents++;
                pthread_mutex_unlock(&stats_mu);
            } else {
                /* Fit the texture here. SDL_RenderSetLogicalSize would also
                 * change the coordinates in every queued mouse event. */
                int ww = __atomic_load_n(&win_pw, __ATOMIC_RELAXED), wh = __atomic_load_n(&win_ph, __ATOMIC_RELAXED);
                SDL_Rect fit = texture_fit(ww, wh);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                SDL_RenderClear(ren);
                if (is_boot) boot_render();
                else SDL_RenderCopy(ren, cur_tex, NULL, &fit);
#if (defined(__linux__) || defined(_WIN32)) && defined(CB_NATIVE_GPU)
                if (movie_recording()) {
                    static SDL_Texture *badge;
                    uint32_t px[62 * 15];
                    int x, y, scale = movie_overlay(ww, wh, fit.w, fit.h, px, 0, &x, &y);
                    if (!badge) badge = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 62, 15);
                    if (scale && badge) {
                        SDL_UpdateTexture(badge, NULL, px, 62 * 4);
                        SDL_RenderCopy(ren, badge, NULL, &(SDL_Rect){ x, y, 62 * scale, 15 * scale });
                    }
                }
#endif
                SDL_RenderPresent(ren);
                boot_shown(is_boot);
                double took = wall_ms() - p0;
                if (!is_boot) cb_pictured();
                pthread_mutex_lock(&stats_mu);
                presents++;
                pictures += !is_boot || boot_px;
                present_sum += took;
                if (took > present_max) present_max = took;
                if (took > 1000.0 / 60) slow_presents++;
                pthread_mutex_unlock(&stats_mu);
                if (took > 100) holdoff = p0 + took + 300;     /* the display is not taking frames: stop offering for a moment */
                presented = 1;
            }
        }
#if !defined(CB_DISPLAYLINK) && !defined(_WIN32)
        if (presented && vsync_on) vblank_signal(1, 0, mono_ns());
        if (!resting && wall_ms() - busy0 < 2) SDL_Delay(presented ? 2 : 8);    /* presenting did not wait: do not spin */
#else
        (void)presented;
#endif
        double busy = wall_ms() - busy0;
        pthread_mutex_lock(&stats_mu);
        if (busy > window_busy_max) window_busy_max = busy;
        pthread_mutex_unlock(&stats_mu);
    }
    if (presenting) {
        show_again();
#ifdef _WIN32
        floor_win_join(present_thread, INFINITE);
#else
        pthread_join(present_thread, NULL);
#endif
    }
#else
    (void)quit;
#endif
}

/* runs after every tick, with or without a window */
uint32_t *floor_resume(DeviceState *d, int load) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (load) {
        if (!d->random || d->elapsed_ms < 0 || d->elapsed_ms > INT64_MAX / 1000) return NULL;
        rng = d->random;
        t0.tv_sec = now.tv_sec - d->elapsed_ms / 1000;
        t0.tv_nsec = now.tv_nsec - d->elapsed_ms % 1000 * 1000000;
        if (t0.tv_nsec < 0) { t0.tv_sec--; t0.tv_nsec += 1000000000; }
        fb_drawn = d->drawn != 0;
        f_mouse_capture(NULL, d->capture != 0);
        f_mouse_show(NULL, d->cursor != 0);
    } else {
        d->random = rng;
        d->elapsed_ms = (now.tv_sec - t0.tv_sec) * 1000 + (now.tv_nsec - t0.tv_nsec) / 1000000;
        d->drawn = fb_drawn;
        d->capture = __atomic_load_n(&want_capture, __ATOMIC_RELAXED);
        d->cursor = __atomic_load_n(&want_cursor, __ATOMIC_RELAXED);
    }
    return fb;
}

void floor_after_tick(int patient) {
    gpu_tick_end(patient);
    floor_audio_tick();
    desk_after_tick();
}

void floor_shutdown(int exiting) {
    /* The game and its pending writes have finished. The driver may
     * still be compiling, but the window no longer answers input. */
#ifdef CB_SDL
    if (exiting && !headless && win) SDL_HideWindow(win);
#else
    (void)exiting;
#endif
#if defined(_WIN32) && defined(CB_SDL)
    stop_dxgi_link();
#endif
    desk_shutdown();
#ifdef CB_NATIVE_GPU
    movie_shutdown();
#endif
    gpu_shutdown();
#ifdef CB_X11
    if (present_x) XCloseDisplay(present_x);
    present_x = NULL;
#endif
#ifdef CB_SDL
    if (!mic_shutdown() || !au_shutdown()) return;      /* stuck in the system's sound, where the rest would get stuck too */
    au_close();
#ifdef CB_DISPLAYLINK
    stop_display_link();
#endif
#ifdef CB_DRMLINK
    stop_drm_link();
#endif
    if (!headless) {
        if (tex) SDL_DestroyTexture(tex);
        if (ren) SDL_DestroyRenderer(ren);
        if (metal_view) SDL_Metal_DestroyView(metal_view);
        if (win) SDL_DestroyWindow(win);
        SDL_Quit();
#ifdef _WIN32
        free(upload_fb);
        free(upload_gpu);
        free(shown_fb);
        free(shown_gpu);
#endif
    }
#endif
    free(fb);
    fb = NULL;
}

/* The program starts again (restart()), in the same window: what it drew and
 * asked of the window is undone, and the window keeps its last picture until
 * the program draws again, as the boot picture stays at a start. */
void floor_restart(void) {
    memset(fb, 0, (size_t)fbw * (size_t)fbh * sizeof *fb);
    fb_drawn = 0;
    show_gpu = 0;
    __atomic_store_n(&want_capture, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&want_cursor, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&want_shape, 0, __ATOMIC_RELAXED);
    desk_restart();
    gpu_restart();
    booting_frames = gpu_frame_count();
    booting = !headless;
    floor_wake();
}

/* before each tick, where time is counted in them */
void floor_set_virtual_ms(int64_t ms) {
    int64_t slept = ms - virtual_ms - (1000 + au_hz - 1) / au_hz;       /* beyond the last tick itself */
    if (virtual_ms >= 0 && slept > 0 && __atomic_load_n(&au_state, __ATOMIC_SEQ_CST) == AU_ABSENT) au_drain(slept > 1000 ? AU_CAP : (uint32_t)(slept * AU_RATE / 1000));
    virtual_ms = ms;
}

/* Pack RGB a row at a time. Metal supplies padded RGBA rows. Software
 * frames are 0xAARRGGBB words and are only read on the game thread. */
static int write_ppm(const char *path, int w, int h, const uint8_t *rgba, size_t stride, const uint32_t *words) {
#ifdef _WIN32
    FILE *f = cb_fopen(path, "wb");
#else
    FILE *f = fopen(path, "wb");
#endif
    if (!f) return -1;
    size_t bytes = (size_t)w * 3;
    uint8_t *row = malloc(bytes);
    int bad = !row || fprintf(f, "P6\n%d %d\n255\n", w, h) < 0;
    for (int y = 0; !bad && y < h; y++) {
        if (rgba) {
            const uint8_t *src = rgba + y * stride;
            for (int x = 0; x < w; x++) memcpy(row + x*3, src + x*4, 3);
        } else {
            for (int x = 0; x < w; x++) {
                uint32_t c = *words++;
                row[x*3] = c >> 16;
                row[x*3+1] = c >> 8;
                row[x*3+2] = c;
            }
        }
        bad = fwrite(row, 1, bytes, f) != bytes;
    }
    free(row);
    return fclose(f) || bad;
}

void floor_shot(const char *path, int fd, ShotReply reply) {
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
    if (show_gpu) {
        /* One full canvas at most, even if a client writes to a slow pipe.
         * Copy the path out of the command buffer before returning. */
        static _Atomic int busy;
        if (busy) { reply(fd, path, SHOT_NO_PICTURE); return; }
        busy = 1;
        char *file = xstrdup(path);
        if (gpu_capture_async(^(const uint8_t *px, int w, int h, size_t stride) {
            int failed = px ? write_ppm(file, w, h, px, stride, NULL) : SHOT_NO_PICTURE;
            busy = 0;
            reply(fd, file, failed);
            free(file);
        })) return;
        free(file);
        busy = 0;
        reply(fd, path, SHOT_NO_PICTURE);
        return;
    }
#endif
    if (show_gpu) {
        /* A software driver can take seconds over a large picture. The first
         * one back may be a copy of an older frame that was still on its way. */
        const uint8_t *g = NULL;
        int w = 0, h = 0, old = 1;
        for (int i = 0; i < 2 && old; i++) {
            old = 0;
            g = gpu_capture(&w, &h, 30000, &old);
        }
        reply(fd, path, g && !old ? write_ppm(path, w, h, g, (size_t)w * 4, NULL) : SHOT_NO_PICTURE);
        return;
    }
    reply(fd, path, write_ppm(path, fbw, fbh, NULL, 0, fb));
}
