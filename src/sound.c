/* sound.c: SDL's sound devices, for the speakers (floor.c) and the microphone (mic.c).
 *
 * Each of the two has a thread of its own that opens and closes its device, as either can take a while.
 * What they share is here: they take turns with SDL, learn that a device is gone, and have SDL started
 * anew where it has lost the system's sound. Callers hold sound_mu. */
#include "cbang.h"
#include "floor.h"
#ifdef CB_SDL
#include <SDL.h>
#include <time.h>

#define SETTLE 1000                     /* ms from a device being plugged in to opening it */
#define SILENT 3000                     /* ms in which an open device gives a sign of life */

pthread_mutex_t sound_mu = PTHREAD_MUTEX_INITIALIZER;
static int ready, users;                /* SDL's sound has been started; the devices open */
static int lost;                        /* SDL has lost the system's sound and is to be started anew, once no device is open */
static int by_choice[2];                /* the speakers and the microphone: opened as the system's choice, not by name */
/* atomic, and written wherever SDL's events are asked for: */
static int64_t started;                 /* when, ms */
static int pipewire;                    /* it is PipeWire that SDL uses */
static int64_t plugged[2];              /* when the last one was plugged in, ms */
static SDL_AudioDeviceID unplugged[2];  /* the last open one that the system said is gone */
static int doubt[2];                    /* some device is gone: SDL may take a dead one for the system's choice */

int64_t sound_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Of an open device that is gone this is told with its number, and of any, open or not, with 0. */
static int SDLCALL device_event(void *arg, SDL_Event *e) {
    (void)arg;
    if (e->type != SDL_AUDIODEVICEADDED && e->type != SDL_AUDIODEVICEREMOVED) return 0;
    int mic = !!e->adevice.iscapture;
    if (e->type == SDL_AUDIODEVICEADDED) {
        /* those that were there all along are told of as well, at the start */
        if (sound_ms() - __atomic_load_n(&started, __ATOMIC_ACQUIRE) >= SETTLE) __atomic_store_n(&plugged[mic], sound_ms(), __ATOMIC_RELEASE);
    } else if (e->adevice.which) __atomic_store_n(&unplugged[mic], e->adevice.which, __ATOMIC_RELEASE);
    /* A device that was the system's choice and is gone lives on in SDL (3.4.4), and swallows what is played,
     * until SDL hears of the next choice. With PipeWire it can miss that. */
    else if (__atomic_load_n(&pipewire, __ATOMIC_ACQUIRE)) __atomic_store_n(&doubt[mic], 1, __ATOMIC_RELEASE);
    return 0;
}

/* SDL finds out what was plugged in or out when its events are asked for. The window's thread does that. */
static void hear_events(void) {
    if (!term_in_use()) return;
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
}

int sound_ready(void) {
    static int before;
    if (ready && !lost) hear_events();
    if (lost && !users) { SDL_QuitSubSystem(SDL_INIT_AUDIO); ready = lost = 0; }
    if (ready || SDL_InitSubSystem(SDL_INIT_AUDIO)) return ready;
    ready = 1;
    const char *driver = SDL_GetCurrentAudioDriver();
    __atomic_store_n(&pipewire, driver && !strcmp(driver, "pipewire"), __ATOMIC_RELEASE);
    int64_t now = sound_ms();
    __atomic_store_n(&started, now, __ATOMIC_RELEASE);
    for (int i = 0; i < 2; i++) {
        /* what there is after a new start may have come just now */
        __atomic_store_n(&plugged[i], before ? now : -SETTLE, __ATOMIC_RELEASE);
        __atomic_store_n(&doubt[i], 0, __ATOMIC_RELEASE);
    }
    before = 1;
    SDL_DelEventWatch(device_event, NULL);
    SDL_AddEventWatch(device_event, NULL);
    hear_events();
    return 1;
}

int sound_open(const char *name, int mic, const SDL_AudioSpec *want, SDL_AudioDeviceID *dev) {
    if (!sound_ready()) return SOUND_NONE;
    if (!name && __atomic_load_n(&doubt[mic], __ATOMIC_ACQUIRE)) lost = 1;
    if (lost) return SOUND_EARLY;
    /* PipeWire turns a program away from a device its session manager does not know yet, and SDL (3.4.4)
     * can miss that and wait for ever, with a lock that every other device needs too. */
    if (sound_ms() - __atomic_load_n(&plugged[mic], __ATOMIC_ACQUIRE) < SETTLE) return SOUND_EARLY;
    __atomic_store_n(&unplugged[mic], 0, __ATOMIC_RELEASE);
    SDL_AudioSpec have;
#ifdef _WIN32
    /* With no endpoint at all, SDL's WASAPI open waits eight seconds
     * for one to appear. Keep listening for device notifications. */
    const char *driver = SDL_GetCurrentAudioDriver();
    int wasapi = driver && !strcmp(driver, "wasapi");
    if (wasapi && !name && SDL_GetNumAudioDevices(mic) == 0) { *dev = 0; return SOUND_NONE; }
#endif
    *dev = SDL_OpenAudioDevice(name, mic, want, &have, 0);
    if (*dev) { users++; by_choice[mic] = !name; return SOUND_OPEN; }
#ifdef _WIN32
    /* Windows can deny capture while playback works. Restarting SDL
     * would interrupt the speakers or delay their first open by SETTLE. */
    if (wasapi && mic) return SOUND_NONE;
#endif
    /* SDL does not notice when the system's sound is started, or started again. And it says there is no
     * choice when it missed that one was made of what was plugged in since it started. */
    if (!users || (!name && __atomic_load_n(&plugged[mic], __ATOMIC_ACQUIRE) > __atomic_load_n(&started, __ATOMIC_ACQUIRE))) lost = 1;
    return SOUND_NONE;
}

int sound_there(SDL_AudioDeviceID dev, int mic, int64_t last) {
    /* PipeWire moves a playing program to another device by itself, and SDL only gets in the way when it
     * hears of it. For a microphone it has to: a program is to know that it hears another one. */
    if (mic) hear_events();
    if (sound_ms() - last > SILENT) { lost = 1; return SOUND_NONE; }
    if (__atomic_load_n(&unplugged[mic], __ATOMIC_ACQUIRE) == dev || SDL_GetAudioDeviceStatus(dev) != SDL_AUDIO_PLAYING) return SOUND_NONE;
    if (by_choice[mic] && __atomic_load_n(&doubt[mic], __ATOMIC_ACQUIRE)) lost = 1;
    return lost ? SOUND_EARLY : SOUND_OPEN;
}

void sound_close(SDL_AudioDeviceID dev) {
    SDL_CloseAudioDevice(dev);
    users--;
}
#endif
