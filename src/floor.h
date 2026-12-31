#ifndef CBANG_FLOOR_H
#define CBANG_FLOOR_H
#include "cbang.h"
#include "rt.h"
#ifdef _WIN32
struct pollfd;
#else
#include <poll.h>
#endif
#include <pthread.h>

/* The numbers needed to resume without reusing a stale device handle. */
typedef struct {
    uint32_t random, capture, cursor, drawn;
    int64_t elapsed_ms;
    uint32_t gpu, width, height, aa;
    uint16_t resources[65536];
    uint32_t sockets[1024], addresses[4096];
} DeviceState;
uint32_t *floor_resume(DeviceState *d, int load);
int net_resume(DeviceState *d, int load);
int gpu_resume_devices(DeviceState *d, int load);
void floor_fill_host(CbHost *h);
int floor_init(RunOpts *o, const char *title);
#include <signal.h>
void floor_publish(void);
void floor_wake(void);
int cb_quitting(void);
void floor_window_loop(int *quit);
#ifdef _WIN32
int floor_win_wait(void *thread, uint32_t timeout);      /* its handle; 0 if it still runs after so many ms */
void floor_win_join(pthread_t thread, uint32_t timeout);
void cb_session_end(void);                               /* the last tick and its saves, now (holder.c) */
#endif
void floor_displayed(double begun, double at);           /* when the display showed a picture */
void floor_slide(double later, int steady);              /* seconds by which each refresh is told of later than the last one was, or QUEUE_HOME (queue.h); not steady: none */
int floor_headless(void);                                 /* there is no window */
int floor_wait_vblank(double timeout_ms);
int floor_refresh_new(void);
void floor_skip_refreshes(void);
double floor_refresh_at(void);
double floor_refresh_last(void);
void cb_refreshed(void);                /* the display refreshed (holder.c) */
void cb_pictured(void);                 /* a picture of the program's own is on the window (holder.c) */
void floor_window_stats(Buf *b, double frame);
void floor_window_stats_reset(void);
void floor_shutdown(int exiting);
void floor_restart(void);
void floor_set_key(int code, int down);
void floor_set_mouse(float x, float y);
void floor_set_button(int button, int down);
void floor_add_wheel(float dx, float dy);
void floor_add_text(const char *text);
void floor_input_tick(void);
void floor_set_virtual_ms(int64_t ms);
/* The callback owns the reply socket and may run on a worker. */
typedef void (*ShotReply)(int fd, const char *path, int failed);
#define SHOT_NO_PICTURE 2      /* why a screenshot failed: the GPU's picture did not come; any other: the file */
void floor_shot(const char *path, int fd, ShotReply reply);
double floor_refresh_ms(void);
int floor_mode_hz(void);
void floor_tick_rate(int hz);
void floor_ticks_begin(int by_display);
void floor_ticks_at(double ms);
void floor_set_behind(int n);
void floor_publish(void);
int floor_retry_picture(void);
int floor_has_sound(void);
void floor_audio_tick(void);
void floor_audio_stats(Buf *b);
int floor_audio_wav(const char *path);
void floor_after_tick(int patient);
void floor_show_gpu(int on);
int floor_window_show(int show);

/* sound.c: SDL's sound devices; mic: 0 for the speakers, 1 for the microphone; callers hold sound_mu */
enum { SOUND_NONE, SOUND_OPEN, SOUND_EARLY };           /* early: open it again, and soon */
struct SDL_AudioSpec;
extern pthread_mutex_t sound_mu;
int64_t sound_ms(void);
int sound_ready(void);
int sound_open(const char *name, int mic, const struct SDL_AudioSpec *want, uint32_t *dev);     /* NULL: the system's choice */
int sound_there(uint32_t dev, int mic, int64_t last);   /* last: when it last did something, ms; early: close it first */
void sound_close(uint32_t dev);

/* net.c */
void net_fill_host(CbHost *h);
void net_stats(Buf *b);
void net_shutdown(void);
void net_restart(void);

int net_poll(struct pollfd *p, int max, int *held);
#ifdef _WIN32
void *net_event(void);
#endif
void net_wakes(const struct pollfd *p, int n);
int cb_waiting(void);                   /* the program asked to sleep until something happens (holder.c) */
void floor_doze(int on);
void floor_link_rest(int on);
const char *floor_title(void);
int floor_hidden(void);
const char *floor_asked(int i);
void floor_ask_again(int i, const char *text);
void floor_uncovered(int on);           /* what desk.c hears of the window on X11 */
int floor_shape(void);
void floor_dress(const char *title, int shape);

/* pty.c */
void pty_allow(int on);
void pty_fill_host(CbHost *h);
int pty_live(void);
int pty_generations(uint32_t gen[64], int load);
void pty_stats(Buf *b);
void pty_shutdown(void);

/* term.c */
int term_open(const char *dir);
int term_in_use(void);
void term_stats(Buf *b);
void term_shutdown(void);
void term_fill_host(CbHost *h);

/* decode.c */
void decode_fill_host(CbHost *h);
int decode_live(void);
uint32_t decode_serial(uint32_t set);
void decode_stats(Buf *b);
void decode_restart(void);
void decode_shutdown(void);

uint32_t decode_next_serial(void);

/* opus.c */
void opus_fill_host(CbHost *h);
int opus_live(void);
void opus_stats(Buf *b);
void opus_restart(void);

/* mic.c */
void mic_allow(int on);
void mic_fill_host(CbHost *h);
int mic_live(void);
void mic_stats(Buf *b);
void mic_restart(void);
int mic_shutdown(void);

/* desk.c */
void desk_allow(int on);
void desk_start(int kind, unsigned long window);
#ifdef _WIN32
void desk_poll(void);
#endif
void desk_after_tick(void);
void desk_prop(char *arg, Buf *reply);
int desk_prop_at(int i, const char **name, const char **text);
void desk_prop_put(const char *name, const char *text, int version);
void desk_args(int n, char **v);
void desk_started_by(int pid);
extern unsigned long long cb_files_before;      /* net.c: the limit on open files that programs started from here get back; 0: not raised */
int desk_arg_count(void);
const char *desk_arg(int i);
void desk_restart(void);
void desk_shutdown(void);
void desk_fill_host(CbHost *h);

/* Graphics driver and CUDA */
int gpu_configure(void);
void gpu_fill_host(CbHost *h);
#ifdef CB_APP
int cb_bundle_graphics(CbHost *h);
#endif
int32_t gpu_backend_code(CbCtx *c);
void gpu_set_default_size(int w, int h);
void gpu_tick_end(int patient);
void gpu_prepare_begin(void);
int gpu_prepare_pipeline(const char *text, size_t len, const CbSlice *options);
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n);
/* Set *again if this copy is still in flight or a newer frame needs a copy. */
const uint8_t *gpu_capture(int *w, int *h, int wait_ms, int *again);
#ifdef CB_NATIVE_GPU
void movie_start(const char *path, int fd, ShotReply reply);
void movie_stop(int fd, ShotReply reply);
void movie_audio(const float *samples, uint32_t frames);
int movie_recording(void);
void movie_shutdown(void);
#if defined(__linux__) || defined(_WIN32)
#ifdef CB_SDL
void floor_movie_redraw(void);
#else
static inline void floor_movie_redraw(void) {}
#endif
int movie_overlay(int w, int h, int vw, int vh, uint32_t *px, int rgba, int *left, int *top);
#endif
#endif
#if defined(__APPLE__) && defined(CB_NATIVE_GPU)
void movie_poll(void);
/* On success, call back once on a worker with RGBA rows (NULL on GPU failure). */
int gpu_capture_async(void (^done)(const uint8_t *, int, int, size_t));
#endif
int gpu_window_attach(int kind, void *a, void *b, int hidden);
int floor_window_seen(void);            /* some of the window can be seen */
double gpu_window_early(void);          /* for how many ms yet the next picture should not go to the window */
int gpu_window_shown(void);
uint64_t gpu_frame_count(void);
void gpu_window_size(int w, int h);
int gpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas);
void gpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h);
void gpu_stats(Buf *b);
void gpu_shutdown(void);
void gpu_restart(void);

#endif
