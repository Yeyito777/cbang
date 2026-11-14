#ifndef CBANG_FLOOR_H
#define CBANG_FLOOR_H
#include "cbang.h"
#include "rt.h"

void floor_fill_host(CbHost *h);
int floor_init(RunOpts *o, const char *title);
#include <signal.h>
void floor_publish(void);
void floor_wake(void);
void floor_window_loop(int *quit);
int floor_wait_vblank(double timeout_ms);
void floor_window_stats(Buf *b, double frame);
void floor_window_stats_reset(void);
void floor_shutdown(void);
void floor_set_key(int code, int down);
void floor_set_mouse(float x, float y);
void floor_set_button(int button, int down);
void floor_add_wheel(float dx, float dy);
void floor_add_text(const char *text);
void floor_input_tick(void);
void floor_set_virtual_ms(int64_t ms);
int floor_shot(const char *path);
double floor_refresh_ms(void);
void floor_audio_tick(void);
void floor_audio_stats(Buf *b);
int floor_audio_wav(const char *path);
void floor_after_tick(int patient);
void floor_show_gpu(int on);

/* gpu.c */
void gpu_fill_host(CbHost *h);
void gpu_set_default_size(int w, int h);
void gpu_tick_end(void);
void gpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n);
const uint8_t *gpu_frame(int *w, int *h, int wait_ms);
void gpu_stats(Buf *b);
void gpu_shutdown(void);

#endif
