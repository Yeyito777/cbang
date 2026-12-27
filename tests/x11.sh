#!/bin/sh
# The SDL renderer may replace the X window. A program waiting for input
# should still have the right one, and leave it alone until it wakes.
set -eu
[ "$(uname -s)" = Linux ] && command -v Xvfb >/dev/null && command -v xprop >/dev/null &&
    command -v sdl2-config >/dev/null && pkg-config --exists x11 2>/dev/null ||
    { echo "X11: skipped (needs SDL, X11, Xvfb and xprop)"; exit 0; }
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-x11.XXXXXX")
pid= stopped=
cleanup() {
    if [ -n "$stopped" ]; then kill -CONT "$stopped" 2>/dev/null || :; fi
    if [ -n "$pid" ]; then
        touch "$d/release"
        "$cb" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
    fi
    kill "$server" 2>/dev/null || :
    wait "$server" || :
    rm -rf "$d"
}
# Let the server choose a free display even if other suites start together.
Xvfb -displayfd 3 -screen 0 800x600x24 -nolisten tcp -noreset 3>"$d/display" >"$d/xlog" 2>&1 &
server=$!
trap cleanup EXIT
i=0
until [ -s "$d/display" ]; do
    i=$((i+1))
    kill -0 "$server" 2>/dev/null && [ "$i" -lt 250 ] || { cat "$d/xlog"; echo "X11: skipped (Xvfb unavailable)"; exit 0; }
    sleep .02
done
DISPLAY=:$(cat "$d/display")
export DISPLAY XAUTHORITY="$d/auth"
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'CB'
int wid; int frames; int presses; int letters; int euro;
int width; int mx; int dx; int dy;
void init() { wid = window_id(); window_show(true); }
void tick() {
    width = window_width();
    int ev[9];
    while (input_next(ev)) {
        if (ev[0] == INPUT_MOUSE) {
            mx = mouse_inside() ? mouse_x() : -1;
            dx = (int)mouse_dx();
            dy = (int)mouse_dy();
        }
        if (ev[0] == INPUT_KEY && ev[1] == KEY_E && ev[8] == 0) { presses++; }
        if (ev[0] == INPUT_KEY && ev[6] == 0x20ac && (ev[3] & MOD_ALT) == 0) { euro++; }
        if (ev[0] == INPUT_TEXT) { letters = letters * 256 + ev[1]; }
    }
    clear(0xFF001100 + frames);
    if (key_pressed(KEY_A)) { frames = 1; }
    if (frames > 0 && frames < 8) { frames++; tick_wait_frame(); }
    else { tick_wait(-1); }
}
CB
"$cb" build "$d"
echo '<dead_acute> <e> : "é"' >"$d/Compose"
XCOMPOSEFILE="$d/Compose" LC_ALL=C.UTF-8 XMODIFIERS=@im=none SDL_VIDEODRIVER=x11 CBANG_PRESENT=copy LIBGL_ALWAYS_SOFTWARE=1 timeout 40 "$cb" "$d" --hidden --size 160x120 --scale 2 --class probe,Test >"$d/log" 2>&1 &
pid=$!
fail() {
    echo "X11: $*"
    cat "$d/log" "$d/xlog"
    "$cb" perf "$d" || :
    exit 1
}
shown() { "$cb" perf "$d" 2>/dev/null | awk '/^present /{print $3}'; }
value() { "$cb" dump "$d" "$1" 2>/dev/null | awk '/ = /{print $NF; exit}'; }
i=0
until [ "$(shown)" -gt 0 ] 2>/dev/null; do
    i=$((i+1)); kill -0 "$pid" && [ "$i" -lt 250 ] || fail "no picture"
    sleep .02
done
id=$(value wid)
[ -n "$id" ] && [ "$id" != 0 ] || fail "window_id missing"
class=$(xprop -id "$id" WM_CLASS) || fail "window_id $id is stale"
echo "$class" | grep -q '"probe", "Test"' || fail "wrong WM_CLASS on $id ($class)"
# Let the last exposes and the short wait for more refreshes pass.
i=0; quiet=0; last=$(shown)
while [ "$quiet" -lt 10 ]; do
    sleep .025
    n=$(shown)
    [ -n "$n" ] || fail "lost the window waiting for idle"
    if [ "$last" = "$n" ]; then quiet=$((quiet+1)); else quiet=0; last=$n; fi
    i=$((i+1)); [ "$i" -lt 80 ] || fail "still presenting the same picture ($n times)"
done
"$cb" key "$d" KEY_A 1 >/dev/null || fail "could not wake the program"
i=0
until [ "$(value frames)" = 8 ] && [ "$(shown)" -gt "$last" ] 2>/dev/null; do
    i=$((i+1)); [ "$i" -lt 100 ] || fail "no refreshes after waking"
    sleep .02
done
# Movement is in buffer pixels. A single spare pixel goes on the
# right, so the left edge is inside and the right bar is outside.
if command -v xdotool >/dev/null; then
    expect() {
        i=0
        until [ "$(value "$1")" = "$2" ]; do
            i=$((i+1)); [ "$i" -lt 100 ] || fail "$1 should be $2, got $(value "$1")"
            sleep .02
        done
    }
    xdotool mousemove --window "$id" 10 10
    expect mx 5
    xdotool mousemove --window "$id" 110 60
    expect mx 55
    expect dx 50
    expect dy 25
    xdotool windowsize "$id" 321 240
    expect width 321
    xdotool mousemove --window "$id" 0 10
    expect mx 0
    xdotool mousemove --window "$id" 320 10
    expect mx -1
fi
# Some SDL builds send the physical key even when XIM has taken it.
# Both builds should give one é, one e, and only one ordinary E press.
if command -v xdotool >/dev/null && command -v setxkbmap >/dev/null; then
    setxkbmap -layout es
    xdotool windowfocus --sync "$id" keydown dead_acute key e keyup dead_acute key e
    i=0
    until [ "$(value letters)" = "$((233 * 256 + 101))" ]; do
        i=$((i+1)); [ "$i" -lt 100 ] || fail "wrong committed text ($(value letters))"
        sleep .02
    done
    [ "$(value presses)" = 1 ] || fail "expected one unfiltered E press, got $(value presses)"
    xdotool key ISO_Level3_Shift+e
    i=0
    until [ "$(value euro)" = 1 ]; do
        i=$((i+1)); [ "$i" -lt 100 ] || fail "AltGr+E should give € without Alt"
        sleep .02
    done
fi
"$cb" quit "$d" >/dev/null && wait "$pid" || fail "the program did not exit cleanly"
pid=
echo "X11: window id, class, idle and wake passed"

# On a single queue SDL shows a copy of the GPU canvas. Hold the copy
# past the handover timeout, then let it finish while the program sleeps.
cat >"$d/changeable/main.cbang" <<'CB'
int wid; int ticks; int drawn; int mx; int my; int px; int py; int clicks; int wheel;
void init() {
    if (gpu_backend() != GPU_VULKAN || !gpu_ok()) { print("no Vulkan"); quit(); return; }
    wid = window_id(); window_show(true);
}
void tick() {
    ticks++;
    mx = mouse_x(); my = mouse_y();
    int ev[8];
    while (input_next(ev)) {
        if (ev[0] == INPUT_MOUSE) { px = ev[5]; py = ev[6]; }
        if (ev[0] == INPUT_BUTTON) { clicks = clicks * 1000 + ev[5]; }
        if (ev[0] == INPUT_WHEEL) { wheel = ev[5]; }
    }
    int color = 0;
    if (key_pressed(KEY_R)) { color = 0xff0000; }
    if (key_pressed(KEY_G)) { color = 0x00ff00; }
    if (key_pressed(KEY_B)) { color = 0x0000ff; }
    if (key_pressed(KEY_Y)) { color = 0xffff00; }
    if (key_pressed(KEY_M)) { try gpu_resize(96, 72); color = 0xff00ff; }
    if (key_pressed(KEY_W)) { try gpu_resize(160, 80); color = 0xffffff; }
    if (key_pressed(KEY_F)) { window_resize(240, 96); }
    if (drawn == 6 && window_width() == 240 && window_height() == 96) {
        try gpu_resize(window_width(), window_height());
        color = 0x00ffff;
    }
    if (key_pressed(KEY_P)) { clear(0xff8000); }
    if (color != 0) { try gpu_begin(GPU_SCREEN, color); try gpu_end(); drawn++; }
    else if (drawn == 0) { clear(0); }
    tick_wait(-1);
}
CB
"$cb" build "$d"
"$cb" "$d" --headless --ticks 1 >"$d/log" 2>&1
if grep -q 'no Vulkan' "$d/log"; then echo 'X11 GPU copy skipped (no Vulkan)'; exit 0; fi
cat >"$d/pixel.c" <<'C'
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    Display *d = XOpenDisplay(NULL);
    Window w = strtoul(argv[1], NULL, 0);
    int x = argc > 3 ? atoi(argv[3]) : 80;
    int y = argc > 4 ? atoi(argv[4]) : 60;
    if (argv[2][0] == 'w') {
        XWarpPointer(d, None, w, 0, 0, 0, 0, x, y);
        XSync(d, False);
        return 0;
    }
    unsigned long want = strtoul(argv[2], NULL, 16);
    for (int i = 0; i < 200; i++) {
        XImage *image = XGetImage(d, w, x, y, 1, 1, AllPlanes, ZPixmap);
        unsigned long rgb = XGetPixel(image, 0, 0);
        XDestroyImage(image);
        if (rgb == want) return 0;
        usleep(10000);
    }
    return 1;
}
C
${CC:-cc} -shared -fPIC "$(dirname "$0")/gpu-fences.c" -ldl -o "$d/fences.so"
${CC:-cc} "$d/pixel.c" -lX11 -o "$d/pixel"
asan=$(ldd "$cb" | awk '$1 ~ /^lib(asan|clang_rt\.asan-[^.]+)\.so/ {print $3 ":"}')
start_copy() {
    touch "$d/release"
    SDL_VIDEODRIVER=x11 CBANG_PRESENT=copy LIBGL_ALWAYS_SOFTWARE=1 CB_RELEASE="$d/release" \
        timeout 40 sh -c 'echo $$ >"$1"; shift; exec "$@"' sh "$d/pid" \
            env LD_PRELOAD="$asan$d/fences.so" "$cb" "$d" --hidden --size 160x120 --scale 1 "$@" >"$d/log" 2>&1 &
    pid=$!
    i=0
    until [ "$(shown)" -gt 0 ] 2>/dev/null; do
        i=$((i+1)); kill -0 "$pid" && [ "$i" -lt 250 ] || fail "no initial picture"
        sleep .02
    done
    id=$(value wid)
}
start_copy
draw() {
    rm -f "$d/release"
    "$cb" key "$d" "KEY_$1" 1 >/dev/null
    i=0
    until [ "$(value drawn)" = "$2" ]; do
        i=$((i+1)); [ "$i" -lt 100 ] || fail "did not draw $1"
        sleep .02
    done
}
check() {
    before=$(value ticks)
    touch "$d/release"
    "$d/pixel" "$id" "$1" || fail "last frame $1 never arrived"
    [ "$(value ticks)" = "$before" ] || fail "showing a late picture woke the program"
}
draw R 1
check ff0000
# The pending readback is green, but a newer frame has since been drawn.
draw G 2
draw B 3
check 0000ff
# A late copy of a canvas of the old size cannot be used even briefly.
draw Y 4
draw M 5
check ff00ff

# A wide canvas in a taller window has bars. A canvas resized to the
# window fills every pixel. Switching to the pixel buffer restores its shape.
position() {
    i=0
    until [ "$(value mx) $(value my) $(value px) $(value py)" = "$*" ]; do
        i=$((i+1)); [ "$i" -lt 100 ] || fail "wrong pointer position (buffer and window should be $*)"
        sleep .02
    done
}
draw W 6
check ffffff
"$d/pixel" "$id" 000000 80 8 || fail "the wide canvas was stretched"
"$cb" mouse "$d" 120 30 >/dev/null
position 120 30 120 40
"$cb" key "$d" KEY_F 1 >/dev/null
"$d/pixel" "$id" 00ffff 80 60 || fail "no frame after window resize"
"$d/pixel" "$id" 00ffff 4 4 || fail "a canvas the size of the window still has bars"
"$d/pixel" "$id" warp 180 24
position 120 30 180 24
# Queue all events together. Asking for the current pointer would put
# both clicks and the wheel at the last position.
if command -v xdotool >/dev/null; then
    stopped=$(cat "$d/pid")
    kill -STOP "$stopped"
    timeout 5 xdotool mousemove --window "$id" 37 10 click 1 mousemove --window "$id" 55 20 click 4 \
        mousemove --window "$id" 101 30 click 1 mousemove --window "$id" 150 40
    kill -CONT "$stopped"
    stopped=
    i=0
    until [ "$(value clicks) $(value wheel)" = "37101 55" ]; do
        i=$((i+1)); [ "$i" -lt 100 ] || fail "queued pointer events went to $(value clicks) and $(value wheel)"
        sleep .02
    done
fi
"$cb" key "$d" KEY_P 1 >/dev/null
"$d/pixel" "$id" ff8000 120 48 || fail "the pixel buffer did not come back"
"$d/pixel" "$id" 000000 4 4 || fail "the pixel buffer was stretched"
"$cb" quit "$d" >/dev/null && wait "$pid" || fail "the program did not exit cleanly"
pid=
# A paused program has no tick_wait loop. A late manual step still
# has to reach the window without stepping it a second time.
start_copy --paused
rm -f "$d/release"
"$cb" key "$d" KEY_R 1 >/dev/null
"$cb" step "$d" 1 >/dev/null
[ "$(value drawn)" = 1 ] || fail "step did not draw"
check ff0000
"$cb" quit "$d" >/dev/null && wait "$pid" || fail "the paused program did not exit cleanly"
pid=
echo "X11: late GPU copies, resized canvases and pointer positions passed"
