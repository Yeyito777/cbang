#!/bin/sh
# The SDL renderer may replace the X window. A program waiting for input
# should still have the right one, and leave it alone until it wakes.
set -eu
[ "$(uname -s)" = Linux ] && command -v Xvfb >/dev/null && command -v xprop >/dev/null &&
    command -v sdl2-config >/dev/null && pkg-config --exists x11 2>/dev/null ||
    { echo "X11: skipped (needs SDL, X11, Xvfb and xprop)"; exit 0; }
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-x11.XXXXXX")
pid=
cleanup() {
    if [ -n "$pid" ]; then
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
int wid; int frames;
void init() { wid = window_id(); window_show(true); }
void tick() {
    clear(0xFF001100 + frames);
    if (key_pressed(KEY_A)) { frames = 1; }
    if (frames > 0 && frames < 8) { frames++; tick_wait_frame(); }
    else { tick_wait(-1); }
}
CB
"$cb" build "$d"
SDL_VIDEODRIVER=x11 CBANG_PRESENT=copy LIBGL_ALWAYS_SOFTWARE=1 timeout 40 "$cb" "$d" --hidden --size 160x120 --class probe,Test >"$d/log" 2>&1 &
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
"$cb" quit "$d" >/dev/null && wait "$pid" || fail "the program did not exit cleanly"
pid=
echo "X11: window id, class, idle and wake passed"
