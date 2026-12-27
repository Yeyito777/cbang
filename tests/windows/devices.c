/* Run with or without libopus-0.dll beside the test. From the source root:
 * gcc -D_WIN32_WINNT=0x0A00 -std=gnu11 -Isrc tests/windows/devices.c \
 *     src/net.c src/term.c src/pty.c src/decode.c src/opus.c src/mic.c src/sound.c \
 *     -lws2_32 -static -lpthread -o devices.exe
 * For capture with the dummy driver, also give -DSDL_MAIN_HANDLED -DCB_SDL
 * and the SDL2 flags. No microphone, Internet access or game is needed. */
#include <winsock2.h>
#include "floor.h"
#ifdef CB_SDL
#include <SDL.h>
#endif

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #test); exit(1); } } while (0)
#define SLICE(a) ((CbSlice){ a, sizeof(a) / sizeof((a)[0]) })

static CbHost h;
static CbCtx c;
static HANDLE news;

int cb_restoring(void) { return 0; }
void cb_notify(void) { SetEvent(news); }
int floor_has_sound(void) { return 1; }
void buf_printf(Buf *b, const char *fmt, ...) { (void)b; (void)fmt; }
void buf_puts(Buf *b, const char *s) { (void)b; (void)s; }

#define woke(event) CHECK(WaitForSingleObject(event, 3000) == WAIT_OBJECT_0)

static int address(const char *host, int32_t sock) {
    int32_t a, port = h.net_port(&c, sock);
    CHECK(port > 0);
    CHECK(!h.net_resolve(&c, cb_cstr(host), port, &a));
    return a;
}

static void packets(void) {
    int32_t a, b, n;
    char buf[3], text[64];
    CHECK(!h.udp_open(&c, 0, &a));
    CHECK(!h.udp_open(&c, 0, &b));
    CHECK(!h.udp_recv(&c, b, SLICE(buf), &n) && n == -1);
    int32_t to = address("localhost", b), from = address("127.0.0.1", a);
    int32_t v6;
    CHECK(!h.net_resolve(&c, cb_cstr("::1"), 4567, &v6));
    CHECK(h.net_address(&c, v6, SLICE(text)) == 10 && !strcmp(text, "[::1]:4567"));
    /* Only lower-case localhost is handled directly, so exercise the
     * background resolver without going off the machine. */
    int rc = h.net_resolve(&c, cb_cstr("LOCALHOST"), 4567, &n);
    CHECK(rc == CB_E_BUSY);
    ULONGLONG end = GetTickCount64() + 3000;
    while (rc == CB_E_BUSY && GetTickCount64() < end) {
        WaitForSingleObject(news, 1);
        rc = h.net_resolve(&c, cb_cstr("LOCALHOST"), 4567, &n);
    }
    CHECK(!rc && n > 0);
    CHECK(to == address("127.0.0.1", b));
    CHECK(h.net_address(&c, to, SLICE(text)) > 10 && !strncmp(text, "127.0.0.1:", 10));

    /* Arrives after the poll, then visible until taken, even if the event
     * has been reset. Reading must rearm the wakeup for the next packet. */
    struct pollfd p[2];
    for (int i = 0; i < 3; i++) {
        HANDLE event = net_event();
        CHECK(net_poll(p, 2, NULL) == 2 && !WSAPoll(p, 2, 0));
        CHECK(!h.udp_send(&c, a, to, cb_cstr("hello"), 5));
        woke(event);
        net_event();
        CHECK(WSAPoll(p, 2, 0) == 1 && (p[1].revents & POLLIN));
        net_wakes(p, 2);
        int held = 0;
        CHECK(net_poll(p, 2, &held) == 1 && held);
        CHECK(!h.udp_recv(&c, b, SLICE(buf), &n) && n == 3 && !memcmp(buf, "hel", 3));
        CHECK(h.udp_from(&c, b) == from);
        CHECK(!h.udp_recv(&c, b, SLICE(buf), &n) && n == -1);
    }
    HANDLE event = net_event();
    CHECK(!h.udp_send(&c, b, from, cb_cstr(""), 0));
    woke(event);
    CHECK(!h.udp_recv(&c, a, SLICE(buf), &n) && !n && h.udp_from(&c, a) == to);
    net_restart();
    CHECK(h.net_close(&c, a) == CB_E_BADHANDLE && !h.net_address(&c, to, SLICE(text)));
}

static void stream(void) {
    int32_t listener, server, client, n;
    char buf[8];
    CHECK(!h.tcp_listen(&c, 0, &listener));
    CHECK(h.tcp_listen(&c, h.net_port(&c, listener), &server) == CB_E_IO);
    CHECK(!h.tcp_accept(&c, listener, &server) && !server);
    int32_t to = address("127.0.0.1", listener);
    HANDLE event = net_event();
    CHECK(!h.tcp_connect(&c, to, &client));
    woke(event);
    ULONGLONG end = GetTickCount64() + 3000;
    do {
        event = net_event();
        if (!server) CHECK(!h.tcp_accept(&c, listener, &server));
        if (h.tcp_state(&c, client) == 1 && server) break;
        CHECK(GetTickCount64() < end);
        woke(event);
    } while (1);
    CHECK(h.tcp_peer(&c, client) == to && h.tcp_peer(&c, server) == address("127.0.0.1", client));
    CHECK(!h.tcp_recv(&c, server, SLICE(buf), &n) && !n);
    event = net_event();
    CHECK(!h.tcp_send(&c, client, cb_cstr("x"), 1, &n) && n == 1);
    woke(event);
    CHECK(!h.tcp_recv(&c, server, SLICE(buf), &n) && n == 1 && buf[0] == 'x');
    event = net_event();
    CHECK(!h.net_close(&c, client));
    woke(event);
    CHECK(!h.tcp_recv(&c, server, SLICE(buf), &n) && n == -1 && h.tcp_state(&c, server) == 2);
    CHECK(h.tcp_send(&c, server, cb_cstr("x"), 1, &n) == CB_E_IO);
    net_shutdown();

    /* No listener now. A failed connect must not stay connecting forever. */
    event = net_event();
    ResetEvent(news);
    int rc = h.tcp_connect(&c, to, &client);
    if (!rc) {
        struct pollfd p;
        CHECK(WaitForSingleObject(event, 10000) == WAIT_OBJECT_0);
        CHECK(!net_poll(&p, 1, NULL));
        woke(news);
        CHECK(h.tcp_state(&c, client) == 2);
        CHECK(!h.net_close(&c, client));
    } else CHECK(rc == CB_E_IO);
}

static void devices(void) {
    int32_t n;
    CbSlice empty = cb_cstr("");
    char value[32];
    CHECK(SetEnvironmentVariableW(L"CBANG_TEST_\u03c0", L"\u65e5\u672c \u00e9"));
    CHECK(h.env_read(&c, cb_cstr("CBANG_TEST_π"), SLICE(value)) == 9 && !strcmp(value, "日本 é"));
    CHECK(h.env_read(&c, cb_cstr("CBANG_TEST_π"), (CbSlice){ value, 3 }) == 3 && !memcmp(value, "日", 3));
    CHECK(h.local_listen(&c, empty, &n) == CB_E_NOTFOUND);
    CHECK(h.local_connect(&c, empty, &n) == CB_E_NOTFOUND);
    CHECK(!h.term_ok(&c) && !h.term_cols(&c) && h.term_read(&c, empty, &n) == CB_E_BADHANDLE);
    CHECK(h.pty_open(&c, empty, 0, empty, 0, empty, 80, 25, &n) == CB_E_NOTALLOWED);
    pty_allow(1);
    CHECK(h.pty_open(&c, empty, 0, empty, 0, empty, 80, 25, &n) == CB_E_NOTFOUND);
    CHECK(h.decoder_open(&c, 1, empty, 0, &n) == CB_E_NOTFOUND);
    CHECK(h.decoder_open(&c, 2, empty, 0, &n) == CB_E_NOTFOUND);
    int32_t decoder, encoder;
    int err = h.opus_decoder(&c, &decoder);
    if (err == CB_E_NOTFOUND) {
        CHECK(h.opus_encoder(&c, 1, 1, 32000, &encoder) == CB_E_NOTFOUND);
        puts("Opus unavailable");
    } else {
        float samples[1920] = { 0 };
        unsigned char packet[1276];
        CHECK(!err && !h.opus_encoder(&c, 1, 1, 32000, &encoder));
        CHECK(!h.opus_encode(&c, encoder, SLICE(samples), SLICE(packet), &n) && n > 0);
        CHECK(!h.opus_decode(&c, decoder, SLICE(packet), 0, n, SLICE(samples), &n) && n == 960);
        opus_restart();
        CHECK(!opus_live());
        puts("Opus round trip");
    }
    CHECK(h.mic_open(&c, empty) == CB_E_NOTALLOWED);
#ifdef CB_SDL
    SDL_SetMainReady();
    CHECK(!SDL_setenv("SDL_AUDIODRIVER", "dummy", 1));
    mic_allow(1);
    CHECK(!h.mic_open(&c, empty));
    ULONGLONG end = GetTickCount64() + 3000;
    while (!h.mic_queued(&c)) {
        CHECK(GetTickCount64() < end);
        woke(news);
    }
    float samples[480];
    CHECK(!h.mic_read(&c, SLICE(samples), &n) && n > 0);
    mic_restart();
    CHECK(!mic_live() && mic_shutdown());
    SDL_Quit();
#endif
}

int main(void) {
    news = CreateEventW(NULL, FALSE, FALSE, NULL);
    CHECK(news);
    net_fill_host(&h);
    term_fill_host(&h);
    pty_fill_host(&h);
    decode_fill_host(&h);
    opus_fill_host(&h);
    mic_fill_host(&h);
    packets();
    stream();
    devices();
    CloseHandle(news);
    puts("Windows devices OK");
    return 0;
}
