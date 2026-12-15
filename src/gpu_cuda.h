#ifndef CBANG_GPU_CUDA_H
#define CBANG_GPU_CUDA_H

#include "floor.h"

void cuda_fill_host(CbHost *h);
int cuda_available(void);
void cuda_stats(Buf *b);
void cuda_shutdown(void);
void cuda_restart(void);
/* Save after the graphics backend, load before it. */
int cuda_resume_devices(DeviceState *d, int load);

#endif
