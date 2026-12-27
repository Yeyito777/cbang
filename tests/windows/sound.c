/* $CC $FLAGS -Isrc tests/windows/sound.c src/mic.c -lSDL2 -pthread -o sound.exe
 * Use SDL's dummy playback thread. Stand in for WASAPI reporting missing
 * endpoints and rejecting capture, without ever accessing real devices. */
#include <assert.h>
#include <SDL.h>
#include "floor.h"

static int no_input = 1, no_output = 1, denied;
static SDL_AudioDeviceID open_device(const char *name, int mic, const SDL_AudioSpec *want, SDL_AudioSpec *have, int changes) {
    assert(!strcmp(SDL_GetCurrentAudioDriver(), "dummy"));
    assert(!(mic ? no_input : no_output));
    if (mic) {
        denied++;
        SDL_SetError("WASAPI can't activate audio endpoint: Access is denied.");
        return 0;
    }
    return SDL_OpenAudioDevice(name, mic, want, have, changes);
}
#define SDL_GetCurrentAudioDriver() "wasapi"
#define SDL_GetNumAudioDevices(mic) ((mic) ? !no_input : !no_output)
#define SDL_OpenAudioDevice open_device
#include "../../src/sound.c"

void cb_notify(void) {}
int term_in_use(void) { return 0; }
int floor_has_sound(void) { return 1; }
void buf_printf(Buf *b, const char *fmt, ...) { (void)b; (void)fmt; }
void buf_puts(Buf *b, const char *s) { (void)b; (void)s; }

static CbHost host;
static CbCtx ctx;
static SDL_atomic_t callbacks;

static void silence(void *arg, Uint8 *stream, int len) {
    (void)arg;
    SDL_memset(stream, 0, len);
    SDL_AtomicIncRef(&callbacks);
}

static void try_mic(void) {
    assert(!host.mic_open(&ctx, cb_cstr("")));
    int64_t end = sound_ms() + 3000;
    while (host.mic_state(&ctx) == 1) {
        assert(sound_ms() < end);
        SDL_Delay(1);
    }
    assert(host.mic_state(&ctx) == 3 && !host.mic_queued(&ctx));
    host.mic_close(&ctx);
}

int main(void) {
    SDL_SetMainReady();
    assert(!SDL_setenv("SDL_AUDIODRIVER", "dummy", 1));
    assert(!SDL_Init(SDL_INIT_EVENTS));
    mic_fill_host(&host);
    assert(host.mic_open(&ctx, cb_cstr("")) == CB_E_NOTALLOWED);
    mic_allow(1);
    SDL_AudioSpec want = { .freq = 48000, .format = AUDIO_F32SYS, .channels = 2, .samples = 512, .callback = silence };
    SDL_AudioDeviceID dev = 0;
    try_mic();
    pthread_mutex_lock(&sound_mu);
    assert(sound_open(NULL, 0, &want, &dev) == SOUND_NONE);
    pthread_mutex_unlock(&sound_mu);
    no_output = 0;
    for (no_input = 1; no_input >= 0; no_input--) {
        try_mic();
        pthread_mutex_lock(&sound_mu);
        assert(sound_open(NULL, 0, &want, &dev) == SOUND_OPEN);
        pthread_mutex_unlock(&sound_mu);
        SDL_PauseAudioDevice(dev, 0);
        /* A new mic was plugged in. Failing to open it must not take
         * the working speaker down, even after the device has settled. */
        __atomic_store_n(&started, sound_ms() - SETTLE, __ATOMIC_RELEASE);
        SDL_Event added = { .adevice = { .type = SDL_AUDIODEVICEADDED, .iscapture = 1 } };
        assert(SDL_PushEvent(&added) == 1);
        int before = SDL_AtomicGet(&callbacks);
        for (int i = 0; i < 3; i++) {
            try_mic();
            pthread_mutex_lock(&sound_mu);
            assert(sound_there(dev, 0, sound_ms()) == SOUND_OPEN);
            pthread_mutex_unlock(&sound_mu);
        }
        assert(SDL_AtomicGet(&callbacks) > before);
        pthread_mutex_lock(&sound_mu);
        sound_close(dev);
        pthread_mutex_unlock(&sound_mu);
    }
    assert(denied == 4);
    assert(mic_shutdown());
    SDL_Quit();
    puts("Windows audio passed without endpoints and with microphone retries during playback");
    return 0;
}
