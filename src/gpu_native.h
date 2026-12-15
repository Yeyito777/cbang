#ifndef CB_GPU_NATIVE_H
#define CB_GPU_NATIVE_H
#include "gpu_shader.h"
int ngpu_resume_devices(DeviceState *d, int load);
void ngpu_fill_host(CbHost *h);
void ngpu_set_default_size(int w, int h);
void ngpu_tick_end(int patient);
void ngpu_warm(const char *old_hash, const char *new_hash, const void *text, size_t n);
const uint8_t *ngpu_capture(int *w, int *h, int wait_ms);
int ngpu_window_attach(int kind, void *a, void *b);
int ngpu_window_shown(void);
uint64_t ngpu_frame_count(void);
void ngpu_window_size(int w, int h);
int ngpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas);
void ngpu_picture_size(int show_canvas, int fbw, int fbh, int *w, int *h);
void ngpu_stats(Buf *b);
void ngpu_shutdown(void);
void ngpu_restart(void);
int ngpu_frame_us(void);
int ngpu_vendor(void); /* PCI vendor ID, 0 if unknown */
#endif
