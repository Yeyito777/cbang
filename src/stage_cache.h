/* One checked translator and graphics device per holder. Open before
 * publishing the device. Close after both the game and loader have stopped. */
#ifndef CB_STAGE_CACHE_H
#define CB_STAGE_CACHE_H
#include "gpu_shader.h"
void cb_stage_open(const char *program, int backend, const void *device, size_t bytes);
void cb_stage_close(void);
int cb_stage_validate(const void *text, size_t n, char *err, size_t cap);
int cb_stage_translate(const void *text, size_t n, int target, int stage, CbShader *out, char *err, size_t cap);
#endif
