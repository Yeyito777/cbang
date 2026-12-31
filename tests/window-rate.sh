#!/bin/sh
# Exercise window pacing without a real display. Each holder sees its own
# display mode, including a monitor whose rate SDL cannot tell us.
set -eu
cb=${CBANG:-$PWD/cbang}
[ "$(uname -s)" = Linux ] && command -v sdl2-config >/dev/null && ldd "$cb" | grep -q libSDL2 ||
    { echo "window rate: skipped (needs Linux and SDL2)"; exit 0; }
root=$(mktemp -d "${TMPDIR:-/tmp}/cbang-rate.XXXXXX")
cleanup() {
    "$cb" quit "$d" >/dev/null 2>&1 || :
    rm -rf "$root"
}
trap cleanup EXIT
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software CBANG_PRESENT=copy CBANG_VSYNC=0
export CBANG_NO_BACKGROUND_BUILD=1 CBANG_GPU_JOBS=0
d=$root/follow
mkdir -p "$d/changeable"
cat >"$d/mode.c" <<'C'
#include <SDL.h>
#include <stdlib.h>
int SDL_GetCurrentDisplayMode(int index, SDL_DisplayMode *mode) {
    *mode = (SDL_DisplayMode){ .refresh_rate = atoi(getenv("MODE_HZ")) };
    return 0;
}
C
cc -shared -fPIC $(sdl2-config --cflags) -o "$d/mode.so" "$d/mode.c"
asan=$(ldd "$cb" | awk '$1 ~ /^lib(asan|clang_rt\.asan-[^.]+)\.so/ {print $3 ":"}')
mode() { hz=$1; shift; MODE_HZ=$hz LD_PRELOAD="$asan$d/mode.so" "$cb" "$@"; }
ready() {
    i=0
    until "$cb" status "$d" 2>/dev/null | grep -q "tick=$1 "; do
        i=$((i+1))
        if [ "$i" -gt 300 ] || ! kill -0 "$pid"; then cat "$d/log"; exit 1; fi
        sleep .02
    done
}
step() {
    "$cb" step "$d" "$1" >/dev/null
    out=$("$cb" dump "$d" rate)
    echo "$out" | grep -q "rate = $2$" || { echo "expected $2 Hz, got $out"; exit 1; }
}

# Follow across upgrade, with no second init, even via an unknown display.
cat >"$d/changeable/main.cbang" <<'CB'
int rate; int n;
void init() { window_tick_rate(0); }
void tick() {
    n++;
    if (n == 3) { window_tick_rate(240); }
    if (n == 4) { window_tick_rate(0); }
    rate = tick_rate();
}
CB
mode 120 "$d" --size 64x64 --hidden --paused --fps 73 >"$d/log" 2>&1 &
pid=$!
ready 0
step 1 120
mode 0 upgrade "$d"
wait "$pid"
step 1 73
mode 144 upgrade "$d"
step 1 144
# A fixed request must survive too, without changing the launch fallback.
mode 0 upgrade "$d"
step 1 240
step 1 73
"$cb" quit "$d" >/dev/null

# A manual batch while asleep uses the previous batch's request throughout.
d=$root/sleep
mkdir -p "$d/changeable"
cat >"$d/changeable/main.cbang" <<'CB'
int n; int rate;
void init() { window_tick_rate(100); }
void tick() {
    n++;
    rate = tick_rate();
    window_tick_rate(100 + n);
    tick_wait(-1);
}
CB
"$cb" "$d" --size 64x64 --hidden >"$d/log" 2>&1 &
pid=$!
ready 1
step 3 101
step 1 104
"$cb" quit "$d" >/dev/null
wait "$pid"

# Switching from one tick per second must not sleep the old interval.
d=$root/fast
mkdir -p "$d/changeable"
cat >"$d/changeable/main.cbang" <<'CB'
int n; int start;
void init() { }
void tick() {
    n++;
    if (n == 1) { start = time_ms(); window_tick_rate(240); }
    if (n == 2) { print("fast", tick_rate(), time_ms() - start); }
}
CB
"$cb" "$d" --size 64x64 --hidden --fps 1 --ticks 2 >"$d/log" 2>&1
awk '/^fast 240 / && $3 < 750 { ok = 1 } END { exit !ok }' "$d/log" || { cat "$d/log"; exit 1; }
echo 'window rate passed'
