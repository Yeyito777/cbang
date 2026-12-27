/* In a throwaway Windows desktop (or under xvfb-run with Wine). Brings up
 * SDL's real window, with a presenter that stands in for the GPU. Build in
 * the repo root with the Windows compiler and SDL2 flags from the Makefile:
 *
 *   $CC $FLAGS -Isrc tests/windows/floor.c src/{desk,sound,speaker,keys}.c \
 *       -lSDL2 -lbcrypt -ldxgi -ldxguid -ldwmapi -luser32 -lcomctl32 -pthread -o floor.exe
 *
 * SDL's dummy audio output still runs the device callback. Also set
 * CBANG_TEST_REFRESH=1 on a display that supports DXGI WaitForVBlank.
 * Run again with CBANG_PRESENT=copy to test SDL's fallback renderer.
 * CBANG_TEST_PAD=1 attaches a virtual controller during the input checks.
 * CBANG_TEST_CLIPBOARD=1 overwrites this desktop's clipboard.
 * CBANG_TEST_AUDIO=1 tries the actual audio output with silence. */
#include <assert.h>
#include <SDL.h>
static int hold_upload, uploading, canvas_width;
static uint8_t canvas_pixels[64 * 16 * 4];
static int SDLCALL upload(SDL_Texture *t, const SDL_Rect *r, const void *p, int pitch) {
    if (__atomic_load_n(&hold_upload, __ATOMIC_ACQUIRE)) {
        /* A slow driver upload must not block the game's next frame. */
        uint8_t first = *(const uint8_t *)p;
        __atomic_store_n(&uploading, 1, __ATOMIC_RELEASE);
        Uint32 start = SDL_GetTicks();
        while (__atomic_load_n(&hold_upload, __ATOMIC_ACQUIRE)) {
            assert(SDL_GetTicks() - start < 2000);
            SDL_Delay(1);
        }
        assert(*(const uint8_t *)p == first);
    }
    return SDL_UpdateTexture(t, r, p, pitch);
}
#define SDL_UpdateTexture upload
static int slow_present;
static void SDLCALL present(SDL_Renderer *r) {
    if (__atomic_exchange_n(&slow_present, 0, __ATOMIC_ACQUIRE)) SDL_Delay(120);
    SDL_RenderPresent(r);
}
#define SDL_RenderPresent present
const char *cb_bundle(void) { return "Window test"; }
#include "../../src/floor.c"

static HWND window;
static SDL_GameController *pad;
static int shown, quit;
static int closing;
void cb_notify(void) {}
void cb_refreshed(void) {}
void cb_pictured(void) { __atomic_add_fetch(&shown, 1, __ATOMIC_RELEASE); }
void cb_leave_game_group(void) {}
static int sessions;
void cb_session_end(void) { __atomic_add_fetch(&sessions, 1, __ATOMIC_RELAXED); }
int cb_waiting(void) { return 0; }
int term_in_use(void) { return 0; }
int mic_shutdown(void) { return 1; }
void buf_printf(Buf *b, const char *fmt, ...) {
    va_list args;
    char buf[160];
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    assert(n > 0 && n < (int)sizeof buf);
    b->p = realloc(b->p, b->n + n + 1);
    memcpy(b->p + b->n, buf, n + 1);
    b->n += n;
}
void buf_puts(Buf *b, const char *s) { (void)b; (void)s; }
char *xstrdup(const char *s) { return strdup(s); }
int cb_load_bundle(const char *dir, CompileResult *res, char id[17]) {
    (void)dir; (void)res; strcpy(id, "0000000000000000"); return 0;
}
Manifest *cb_manifest_load(const char *dir, const char *id) {
    static Manifest m;
    (void)dir; assert(!strcmp(id, "0000000000000000")); return &m;
}
void cb_manifest_free(Manifest *m) { (void)m; }
const Asset *cb_manifest_find(const Manifest *m, const char *name) {
    static Asset boot = { .hash = "123456789abcdef0123456789abcdef0" };
    assert(m && !strcmp(name, "boot.ppm")); return &boot;
}
char *xfmt(const char *s, ...) {
    va_list args;
    char buf[128];
    va_start(args, s);
    vsnprintf(buf, sizeof buf, s, args);
    va_end(args);
    return strdup(buf);
}
char *read_file(const char *path, size_t *n) {
    assert(!strcmp(path, "./binary/assets/123456789abcdef0123456789abcdef0"));
    char *ppm = strdup("P6\n1 1\n255\nABC");
    *n = strlen(ppm);
    return ppm;
}
FILE *cb_fopen(const char *path, const char *mode) { (void)path; (void)mode; return NULL; }
void gpu_set_default_size(int w, int h) { (void)w; (void)h; }
void gpu_fill_host(CbHost *h) { (void)h; }
void gpu_shutdown(void) {}
void gpu_restart(void) {}
void gpu_tick_end(int patient) { (void)patient; }
uint64_t gpu_frame_count(void) { return 0; }
const uint8_t *gpu_capture(int *w, int *h, int wait_ms, int *again) {
    (void)wait_ms; (void)again; *w = canvas_width; *h = 16;
    memset(canvas_pixels, *w, sizeof canvas_pixels);
    return canvas_pixels;
}
void gpu_window_size(int w, int h) { (void)w; (void)h; }
void gpu_picture_size(int canvas, int w, int h, int *pw, int *ph) { (void)canvas; *pw = w; *ph = h; }
int gpu_window_attach(int kind, void *instance, void *hwnd, int hidden) {
    assert(kind == 4 && instance && IsWindow(hwnd) && !hidden);
    window = hwnd;
    return 1;
}
int gpu_window_present(const uint32_t *p, int w, int h, int canvas) {
    assert(p && w > 0 && h > 0 && !canvas);
    if (__atomic_exchange_n(&closing, 0, __ATOMIC_ACQ_REL)) {
        /* As if the driver were about to send a window message when the
         * user closes the window. A plain join would deadlock. */
        assert(PostMessageW(window, WM_CLOSE, 0, 0));
        while (!__atomic_load_n(&quit, __ATOMIC_RELAXED)) SDL_Delay(1);
        assert(SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_BLOCK, 2000, NULL));
    }
    return 1;
}

#define WAIT(ok) do { int64_t end = sound_ms() + 5000; \
    while (!(ok)) { if (sound_ms() > end) { fprintf(stderr, "Timed out: %s\n", #ok); exit(1); } SDL_Delay(1); } } while (0)

static void enter(int down, int repeat, int mods) {
    SDL_Event e = { .key = { .type = down ? SDL_KEYDOWN : SDL_KEYUP, .repeat = (Uint8)repeat,
                              .keysym = { SDL_SCANCODE_RETURN, SDLK_RETURN, (Uint16)mods } } };
    assert(SDL_PushEvent(&e) == 1);
}

#define BYTES(s) ((CbSlice){(void *)(s), sizeof(s) - 1})
static void clipboard(CbCtx *c) {
    CbHost h = {0};
    desk_fill_host(&h);
    assert(h.clip_request(c, 0, BYTES("text/plain")) == CB_E_NOTALLOWED);
    desk_allow(1);
    CbSlice types[] = { BYTES("text/plain"), BYTES("text/html"), BYTES("application/test") };
    CbSlice values[] = { BYTES("á\n世界"), BYTES("<b>✓</b>"), BYTES("a\0b\0c") };
    int before = h.clip_version(c);
    for (int i = 0; i < 3; i++) assert(!h.clip_write(c, 0, types[i], values[i], values[i].n));
    desk_after_tick();
    WAIT(h.clip_version(c) != before);
    for (int i = 0; i < 4; i++) {
        assert(!h.clip_request(c, 0, i == 3 ? BYTES("") : types[i]));
        WAIT(h.clip_state(c) != 1);
        assert(h.clip_state(c) == 2);
        char bytes[128] = {0};
        int n = h.clip_read(c, 0, (CbSlice){bytes, sizeof bytes});
        if (i == 3) {
            assert(strstr(bytes, "text/plain") && strstr(bytes, "text/html") && strstr(bytes, "application/test"));
        } else assert(n == (int)values[i].n && !memcmp(bytes, values[i].p, n));
    }
    assert(IsClipboardFormatAvailable(CF_UNICODETEXT));
    assert(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"HTML Format")));
}

/* SDL centers the client on the whole display. A taskbar can cover the
 * bottom of the window even if there is room for the frame above it. */
static void taskbar(void) {
    SDL_Rect display;
    RECT frame, after;
    assert(!SDL_GetDisplayBounds(0, &display));
    assert(GetWindowRect(window, &frame));
    if (frame.top < display.y + 16) return;
    char work[80];
    snprintf(work, sizeof work, "%d,%d,%d,%ld", display.x, display.y, display.w, frame.bottom - display.y - 16);
    assert(SDL_SetHint(SDL_HINT_DISPLAY_USABLE_BOUNDS, work));
    fit_window();
    assert(GetWindowRect(window, &after));
    assert(after.top >= display.y && after.bottom <= frame.bottom - 16);
    assert(after.bottom - after.top == frame.bottom - frame.top && after.right - after.left == frame.right - frame.left);
    SDL_ResetHint(SDL_HINT_DISPLAY_USABLE_BOUNDS);
}

/* Ask the window for the size it would request when dragged to 125% and
 * 150%. Only the non-client frame should change. No OS settings change. */
static void dpi_sizes(void) {
    DWORD style = GetWindowLongW(window, GWL_STYLE);
    RECT client, frame;
    assert(GetClientRect(window, &client) && GetWindowRect(window, &frame));
    assert(client.right == win_pw && client.bottom == win_ph);
    float x, y;
    window_to_picture(client.right / 4, client.bottom / 2, &x, &y);
    assert(x == fbw / 4 && y == fbh / 2);
    printf("current DPI %u, client %ldx%ld\n", GetDpiForWindow(window), client.right, client.bottom);
    for (int dpi = 120; dpi <= 144; dpi += 24) {
        SIZE size = {frame.right - frame.left, frame.bottom - frame.top};
        assert(SendMessageW(window, WM_GETDPISCALEDSIZE, dpi, (LPARAM)&size));
        RECT expected = client;
        assert(AdjustWindowRectExForDpi(&expected, style, FALSE, 0, dpi));
        printf("at %d DPI: frame %ldx%ld\n", dpi, size.cx, size.cy);
        assert(size.cx == expected.right - expected.left && size.cy == expected.bottom - expected.top);
    }
}

static BOOL CALLBACK check_display(HMONITOR monitor, HDC dc, RECT *r, LPARAM arg) {
    (void)dc;
    CbCtx *c = (CbCtx *)arg;
    int w = 640, h = 400;
    if (r->right - r->left <= w || r->bottom - r->top <= h) return TRUE;
    int primary = 0;
    uint32_t period = dxgi_period(monitor, &primary);
    MONITORINFOEXW info = { .cbSize = sizeof info };
    DEVMODEW mode = { .dmSize = sizeof mode };
    assert(GetMonitorInfoW(monitor, (MONITORINFO *)&info));
    EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    DWM_TIMING_INFO timing = { .cbSize = sizeof timing };
    DwmGetCompositionTimingInfo(NULL, &timing);
    printf("monitor (%ld,%ld) %ldx%ld%s: settings %lu Hz, period %.3f ms, DWM %.3f ms\n", r->left, r->top,
           r->right-r->left, r->bottom-r->top, primary ? " primary" : "", mode.dmDisplayFrequency,
           period / 1e3, timing.qpcRefreshPeriod * 1000.0 / frequency.QuadPart);
    f_window_move(c, r->left + (r->right-r->left-w)/2, r->top + (r->bottom-r->top-h)/2);
    WAIT(MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == monitor);
    if (link_on) WAIT(__atomic_load_n(&dxgi_want, __ATOMIC_RELAXED) == monitor);
    int64_t deadline = sound_ms() + 1500;
    while (link_on && !floor_refresh_ms() && sound_ms() < deadline) SDL_Delay(1);
    if (floor_refresh_ms() > 0) {
        floor_skip_refreshes();
        assert(floor_wait_vblank(100));
        double t = floor_refresh_at();
        int n = 0;
        while (n < 60) {
            int frames = floor_wait_vblank(100);
            assert(frames > 0);
            n += frames;
        }
        double interval = (floor_refresh_at() - t) / n;
        printf("refresh measured %.3f ms, mode %.3f ms\n", interval, floor_refresh_ms());
        assert(!period || fabs(period / 1e3 - floor_refresh_ms()) < 0.1);
        assert(fabs(interval - floor_refresh_ms()) < floor_refresh_ms() * 0.05);
        floor_link_rest(1);
        floor_skip_refreshes();
        assert(floor_wait_vblank(100) < 3);
        floor_link_rest(0);
        assert(floor_wait_vblank(100));
    } else {
        puts("No vblank available, using timer");
        assert(!getenv("CBANG_TEST_REFRESH"));
    }
    MONITORINFO m = { .cbSize = sizeof m };
    assert(GetMonitorInfoW(monitor, &m));
    enter(1, 0, KMOD_LALT);
    enter(1, 1, KMOD_LALT);
    enter(0, 0, 0);
    WAIT(__atomic_load_n(&win_pw, __ATOMIC_RELAXED) == m.rcMonitor.right - m.rcMonitor.left &&
         __atomic_load_n(&win_ph, __ATOMIC_RELAXED) == m.rcMonitor.bottom - m.rcMonitor.top);
    floor_input_tick();
    assert(!f_key_pressed(c, 13) && !f_key_released(c, 13));
    enter(1, 0, KMOD_LALT);
    enter(0, 0, 0);
    WAIT(__atomic_load_n(&win_pw, __ATOMIC_RELAXED) == w && __atomic_load_n(&win_ph, __ATOMIC_RELAXED) == h);
    return TRUE;
}

static int raw_mouse(void) {
    RAWINPUTDEVICE devices[32];
    UINT n = 32;
    UINT count = GetRegisteredRawInputDevices(devices, &n, sizeof devices[0]);
    assert(count <= 32);
    for (UINT i = 0; i < count; i++)
        if (devices[i].usUsagePage == 1 && devices[i].usUsage == 2) return 1;
    return 0;
}

static void *game(void *arg) {
    (void)arg;
    CbCtx c = {0};
    f_clear(&c, 0x112233);
    floor_publish();
    WAIT(__atomic_load_n(&shown, __ATOMIC_ACQUIRE));
    WAIT((floor_input_tick(), f_window_focused(&c)));
    float samples[4096] = {0};
    assert(f_audio_push(&c, (CbSlice){ samples, 4096 }) == 2048);
    WAIT(!f_audio_queued(&c));
    if (__atomic_load_n(&au_state, __ATOMIC_ACQUIRE) == AU_OPEN) printf("audio: %s\n", SDL_GetCurrentAudioDriver());
    else { assert(getenv("CBANG_TEST_AUDIO")); puts("no default audio output, drained virtually"); }
    assert(f_audio_rate(&c) == 48000);
    if (getenv("CBANG_TEST_CLIPBOARD")) clipboard(&c);
    if (!direct) {
        int before = __atomic_load_n(&shown, __ATOMIC_ACQUIRE);
        assert(!floor_wait_vblank(100) || floor_refresh_ms() > 0);
        assert(__atomic_load_n(&shown, __ATOMIC_ACQUIRE) - before < 3);
        for (int gpu = 0; gpu < 2; gpu++) {
            before = __atomic_load_n(&shown, __ATOMIC_ACQUIRE);
            floor_show_gpu(gpu);
            canvas_width = 32;
            __atomic_store_n(&uploading, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&hold_upload, 1, __ATOMIC_RELEASE);
            floor_publish();
            WAIT(__atomic_load_n(&uploading, __ATOMIC_ACQUIRE));
            if (gpu) canvas_width = 64;
            else f_clear(&c, 0x332211);
            floor_publish();
            /* Force the display holdoff. The second picture must still
             * reach the window if the game draws nothing more. */
            __atomic_store_n(&slow_present, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&hold_upload, 0, __ATOMIC_RELEASE);
            WAIT(__atomic_load_n(&shown, __ATOMIC_ACQUIRE) >= before + 2);
        }
    }
    int w = __atomic_load_n(&win_pw, __ATOMIC_RELAXED), h = __atomic_load_n(&win_ph, __ATOMIC_RELAXED);
    printf("window %dx%d, desktop %dx%d, refresh %.3f ms\n", w, h, f_screen_width(&c), f_screen_height(&c), floor_refresh_ms());
    assert(f_screen_width(&c) == GetSystemMetrics(SM_CXVIRTUALSCREEN));
    assert(f_screen_height(&c) == GetSystemMetrics(SM_CYVIRTUALSCREEN));
    assert(w == 640 && h == 400);
    assert(EnumDisplayMonitors(NULL, NULL, check_display, (LPARAM)&c));
    enter(1, 0, 0);
    WAIT((floor_input_tick(), f_key(&c, 13)));
    f_mouse_capture(&c, 1);
    WAIT(SDL_GetRelativeMouseMode());
    /* SetRelativeMouseMode flushes motion on the way out. Let the
     * window finish that call before supplying a movement. */
    enter(0, 0, 0);
    WAIT((floor_input_tick(), f_key_released(&c, 13)));
    enter(1, 0, 0);
    WAIT((floor_input_tick(), f_key(&c, 13)));
    assert(raw_mouse());
    if (pad) {
        SDL_Joystick *stick = SDL_GameControllerGetJoystick(pad);
        assert(!SDL_JoystickSetVirtualAxis(stick, SDL_CONTROLLER_AXIS_LEFTX, 16384));
        assert(!SDL_JoystickSetVirtualButton(stick, SDL_CONTROLLER_BUTTON_A, 1));
        WAIT(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX) == 16384);
        WAIT(SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_A));
        floor_input_tick();
        assert(f_key(&c, 13) && !f_mouse_down(&c) && SDL_GetRelativeMouseMode() && raw_mouse());
        puts("virtual controller active during raw mouse capture");
    }
    SDL_Event move = { .motion = { .type = SDL_MOUSEMOTION, .xrel = 19, .yrel = -9 } };
    assert(SDL_PushEvent(&move) == 1);
    WAIT((floor_input_tick(), f_mouse_dx(&c) == 19 && f_mouse_dy(&c) == -9));
    floor_set_button(1, 1);
    floor_input_tick();
    assert(f_mouse_down(&c));
    assert(!floor_window_show(0));
    WAIT((floor_input_tick(), !f_window_focused(&c) && !f_window_visible(&c)));
    assert(!f_key(&c, 13) && !f_mouse_down(&c));
    WAIT(!SDL_GetRelativeMouseMode());
    assert(!floor_window_show(1));
    WAIT((floor_input_tick(), f_window_focused(&c) && f_window_visible(&c)));
    WAIT(SDL_GetRelativeMouseMode());
    f_mouse_capture(&c, 0);
    WAIT(!SDL_GetRelativeMouseMode());
    assert(PostMessageW(window, WM_SYSCOMMAND, SC_MINIMIZE, 0));
    WAIT(IsIconic(window) && !f_window_visible(&c));
    assert(!floor_window_show(1));
    WAIT(!IsIconic(window) && f_window_visible(&c) && GetForegroundWindow() == window);
    f_window_min_size(&c, 240, 160);
    f_window_steps(&c, 16, 12);
    f_window_resize(&c, 480, 320); /* only sizing by hand is stepped */
    WAIT(__atomic_load_n(&win_pw, __ATOMIC_RELAXED) == 480 && __atomic_load_n(&win_ph, __ATOMIC_RELAXED) == 320);
    RECT was;
    assert(GetWindowRect(window, &was));
    RECT drag = was;
    drag.left -= 37;
    drag.top -= 21;
    SendMessageW(window, WM_SIZING, WMSZ_TOPLEFT, (LPARAM)&drag);
    assert(drag.left == was.left - 32 && drag.top == was.top - 20);
    assert(drag.right == was.right && drag.bottom == was.bottom);
    assert(SendMessageW(window, WM_QUERYENDSESSION, 0, 0));
    SendMessageW(window, WM_ENDSESSION, FALSE, 0);
    assert(!__atomic_load_n(&sessions, __ATOMIC_RELAXED));
    SendMessageW(window, WM_ENDSESSION, TRUE, 0);
    assert(__atomic_load_n(&sessions, __ATOMIC_RELAXED) == 1);
    if (direct) {
        __atomic_store_n(&closing, 1, __ATOMIC_RELEASE);
        floor_publish();
    } else assert(PostMessageW(window, WM_CLOSE, 0, 0));
    return NULL;
}

static void *watchdog(void *arg) {
    (void)arg;
    Sleep(30000);
    fputs("Timed out in Windows floor\n", stderr);
    _Exit(124);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    pthread_t timeout;
    assert(!pthread_create(&timeout, NULL, watchdog, NULL));
    pthread_detach(timeout);
    if (!getenv("CBANG_TEST_AUDIO")) SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    RunOpts o = { .width = 320, .height = 200, .scale = 2, .fps = 120 };
    assert(!floor_init(&o, "."));
    if (VkKeyScanW(L'!') == ('1' | 0x100)) {    /* US keyboard */
        SDL_KeyboardEvent k = { .keysym = { SDL_SCANCODE_1, SDLK_1, KMOD_LSHIFT | KMOD_LCTRL } };
        int plain, typed;
        key_types(&k, &plain, &typed);
        assert(plain == '1' && typed == '!');
    }
    if (!window) {
        assert(!direct && getenv("CBANG_PRESENT") && !strcmp(getenv("CBANG_PRESENT"), "copy"));
        window = LongToHandle(f_window_id(NULL));
        assert(IsWindow(window));
    }
    assert(boot_w == 1 && boot_h == 1 && boot_px[0] == 0xff414243u);
    dpi_sizes();
    taskbar();
    assert(!SDL_WasInit(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC));
    int index = -1;
    if (getenv("CBANG_TEST_PAD")) {
        assert(!SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER));
        index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
        assert(index >= 0 && SDL_JoystickIsVirtual(index));
        pad = SDL_GameControllerOpen(index);
        assert(pad);
    }
    pthread_t th;
    assert(!pthread_create(&th, NULL, game, NULL));
    floor_window_loop(&quit);
    pthread_join(th, NULL);
    if (pad) {
        SDL_GameControllerClose(pad);
        assert(!SDL_JoystickDetachVirtual(index));
    }
    floor_shutdown(1);
    puts("Windows floor passed");
    return 0;
}
