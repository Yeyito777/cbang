/* Media Foundation probe without a window or Vulkan. Run on Windows with
 * a fresh output path. Expect a two-second MP4, red over blue with a moving
 * white bar and a 1 kHz stereo test tone, followed by refusal to overwrite.
 * x86_64-w64-mingw32-gcc -O2 -std=gnu11 -D_WIN32_WINNT=0x0A00 -Isrc \
 *     -municode -static tests/windows/movie.c -lole32 -lmfuuid -o movie.exe */
#include <windows.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <math.h>

#define NSEC_PER_SEC 1000000000ULL
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
static uint64_t movie_now(void) {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return (uint64_t)(count.QuadPart * 1e9 / frequency.QuadPart);
}
#include "movie_common.h"

static struct {
    struct { void *map; } pixels;
    void (*start_reply)(int, const char *, int);
    int start_fd;
    const char *path;
    uint64_t end;
} movie;
static int count, replies;
static void floor_movie_redraw(void) { (void)movie_badge(1280, 720, 1280, 720); }
static void started(int fd, const char *path, int failed) {
    (void)fd; (void)path;
    if (!failed) replies++;
}

static int movie_capture(void) {
    uint64_t elapsed = movie_now() - movie_start_ns;
    int bar = elapsed * movie_w / (2 * NSEC_PER_SEC);
    for (int y = 0; y < movie_h; y++) {
        uint32_t *row = (uint32_t *)movie.pixels.map + y * movie_w;
        for (int x = 0; x < movie_w; x++)
            row[x] = abs(x - bar) < 8 ? 0xffffffff : y < movie_h/2 ? 0xff0000ff : 0xffff0000;
    }
    float samples[800 * 2];
    for (int i = 0; i < 800; i++) {
        samples[2*i] = .25 * sin((800*count+i) * 6.283185307179586 / 48);
        samples[2*i+1] = -samples[2*i];
    }
    movie_audio(samples, 800);
    count++;
    if (elapsed >= 2 * NSEC_PER_SEC) { movie.end = movie_now(); movie_active = 0; }
    return 1;
}

#include "movie_win.h"

int wmain(int argc, wchar_t **argv) {
    if (argc != 2) { fputs("usage: movie.exe NEW.mp4\n", stderr); return 1; }
    wchar_t path[32768] = L"\\\\?\\";
    DWORD n = GetFullPathNameW(argv[1], 32764, path + 4, NULL);
    if (!n || n >= 32764) return 1;
    movie_size(1920, 1200);
    movie.pixels.map = malloc(movie_w * movie_h * 4);
    if (!movie.pixels.map) return 1;
    movie.start_reply = started;
    movie_active = 1;
    int ok = movie_windows(path);
    printf("recorded=%d frames=%d starts=%d audio=%lld\n", ok, count, replies, (long long)audio_cursor);
    if (!ok || replies != 1 || count < 2 || movie_badge_ns || audio_cursor < 96000) return 1;
    WIN32_FILE_ATTRIBUTE_DATA before, after;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &before) || !before.nFileSizeLow) return 1;
    movie.start_reply = started;
    movie_active = 1;
    if (movie_windows(path) || !GetFileAttributesExW(path, GetFileExInfoStandard, &after) ||
        before.nFileSizeLow != after.nFileSizeLow || replies != 1) return 1;
    free(movie.pixels.map);
    puts("movie: ok");
    return 0;
}
