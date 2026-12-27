/* One checked translator and graphics device per holder. Open before
 * publishing the device. Close after both the game and loader have stopped. */
#ifndef CB_STAGE_CACHE_H
#define CB_STAGE_CACHE_H
#include "gpu_shader.h"
void cb_stage_open(const char *program, int backend, const void *device, size_t bytes);
void cb_stage_close(void);
const char *cb_stage_problem(void);     /* why nothing is kept between starts, or NULL */
/* An opaque Vulkan cache per device, under the same private directory.
 * The driver checks the inner header. The caller frees a returned blob. */
#define CB_PIPE_CACHE_LIMIT (64u * 1024u * 1024u)
int cb_pipe_cache_enabled(void);
void *cb_pipe_cache_read(size_t *bytes);
void cb_pipe_cache_write(const void *data, size_t bytes);
int cb_stage_validate(const void *text, size_t n, char *err, size_t cap);
int cb_stage_translate(const void *text, size_t n, int target, int stage, CbShader *out, char *err, size_t cap);
#endif
