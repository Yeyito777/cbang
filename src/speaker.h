#ifndef CB_SPEAKER_H
#define CB_SPEAKER_H
#include <stdint.h>

/* The way out for sound: 48000 stereo floats a second, asked for as they are
 * needed. All of it is called by one thread, but for speaker_delay_ns(). */

/* Opens the system's own output, which can say how far away the ear is. `fill`
 * is called on a thread of the system's and must not wait. 0 if there is none
 * here (floor.c then tries SDL's). `name` and `role` are what mixers know it
 * by (PulseAudio's application.name and media.role; "": no role). */
int speaker_open(void (*fill)(float *out, uint32_t frames), const char *name, const char *role);
void speaker_close(void);
/* 0 if it is not open, or went away; `last`: when it last asked for sound (sound_ms()) */
int speaker_there(int64_t last);
/* what it is, for people */
const char *speaker_name(void);

/* When the last of what was handed over is heard, on CLOCK_MONOTONIC (ns). */
void speaker_handed(int64_t heard_at);
/* From now until the last of what was handed over is heard; without a device
 * open, what it was when there was one. */
int64_t speaker_delay_ns(void);

#endif
