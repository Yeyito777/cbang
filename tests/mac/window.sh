#!/bin/sh
# Runs games in real windows on macOS and checks that frames reach them and
# that a hidden window does not slow the game. Not part of `make test`: it
# needs a display.
#
#   sh tests/mac/window.sh
#
# LAUNCH is put in front of each game's command line. Set it to whatever opens
# a window where it will not be in the way and gives the process normal
# priority, e.g. LAUNCH="fg-run aerospace spawn --workspace test --".
CB="${CBANG:-$(pwd)/cbang}"
T="$(mktemp -d /tmp/cbang-window.XXXXXX)"
PASS=0
FAIL=0
trap 'for d in "$T"/*/; do "$CB" quit "$d" >/dev/null 2>&1; done; rm -rf "$T"' EXIT
touch "$T/started"
ok() { PASS=$((PASS + 1)); }
bad() { FAIL=$((FAIL + 1)); echo "FAIL: $1"; [ -n "$2" ] && echo "$2" | sed 's/^/    /'; }
# finish DIR: quits the game and checks that it ended by itself, not by crashing on the way out
finish() {
    "$CB" quit "$1" >/dev/null
    i=0; while [ $i -lt 50 ]; do grep -q "stopped at tick" "${1%/}.log" 2>/dev/null && { ok; return; }; sleep 0.1; i=$((i + 1)); done
    bad "$(basename "$1"): did not end cleanly after quit" "$(tail -5 "${1%/}.log")"
}
num() { echo "$1" | sed -n "s/.*$2.*/\\1/p" | head -1; }

# run NAME [ENV=VALUE]: copies examples/NAME and starts it in a window
run() {
    mkdir -p "$T/$1"
    cp -R "examples/$1/changeable" "$T/$1/"
    # silent: a test must never be heard
    $LAUNCH /usr/bin/env SDL_AUDIODRIVER=dummy $2 "$CB" "$T/$1" >"$T/$1.log" 2>&1 &
    i=0; while [ $i -lt 100 ]; do "$CB" status "$T/$1" >/dev/null 2>&1 && return 0; sleep 0.1; i=$((i + 1)); done
    bad "could not start $1" "$(cat "$T/$1.log")"; return 1
}

# shown DIR: frames the GPU has put on the window
shown() { num "$("$CB" gpu "$1")" 'shown straight from the GPU: \([0-9]*\) frames'; }
# ticks DIR
ticks() { num "$("$CB" status "$1")" 'tick=\([0-9]*\)'; }
# worst DIR ROW: the max column of a row of `cbang perf`, as whole milliseconds
worst() { "$CB" perf "$1" | awk -v row="$2" '$1 == row { for (i = 1; i < NF; i++) if ($i == "max") { print int($(i + 1)); exit } }'; }

# a window on a dark or locked screen is shown no frames, by design: nothing here could pass
if cc -o "$T/display" tests/mac/display.c -framework CoreGraphics -framework CoreFoundation 2>/dev/null; then
    why=$("$T/display") || { echo "cannot run now: $why, so no window can be seen"; exit 2; }
fi

for game in dodge swarm galaxy; do
    echo "== $game"
    run "$game" || continue
    d="$T/$game"
    sleep 3
    a=$(shown "$d"); sleep 2; b=$(shown "$d")
    [ -n "$a" ] && [ "$((b - a))" -gt 60 ] && ok || bad "$game: frames are not reaching the window" "$("$CB" gpu "$d")"

    # hidden: the game keeps its pace and nothing is shown
    "$CB" window "$d" hide >/dev/null; sleep 1
    "$CB" perf "$d" reset >/dev/null
    t0=$(ticks "$d"); a=$(shown "$d"); sleep 3; t1=$(ticks "$d"); b=$(shown "$d")
    [ "$((t1 - t0))" -gt 150 ] && ok || bad "$game: the game slowed down while hidden: $((t1 - t0)) ticks in 3 s"
    [ "$((b - a))" -lt 5 ] && ok || bad "$game: frames were shown to a hidden window"
    w=$(worst "$d" "handover")
    [ -n "$w" ] && [ "$w" -lt 20 ] && ok || bad "$game: the game thread was held up while hidden" "$("$CB" perf "$d")"

    "$CB" window "$d" show >/dev/null; sleep 1
    a=$(shown "$d"); sleep 2; b=$(shown "$d")
    [ "$((b - a))" -gt 60 ] && ok || bad "$game: frames did not come back after the window did"
    has_err=$("$CB" errors "$d")
    echo "$has_err" | grep -q "no uncaught Errors" && ok || bad "$game: Errors" "$has_err"
    finish "$d"
done

# With a window, two canvases take turns. A program that never clears must
# still see everything it painted, plain and antialiased, and the picture must
# be the one a windowless run gives.
echo "== paint: frames that keep the picture before them"
pixel() {
    dims=$(sed -n 2p "$1"); w=${dims% *}; head=$((3 + ${#dims} + 1 + 4))
    od -An -tu1 -j $((head + ($3 * w + $2) * 3)) -N3 "$1" | tr -s ' ' | sed 's/^ //'
}
for kind in plain smooth bare; do
    mkdir -p "$T/paint-$kind"
    cp -R tests/paint/changeable "$T/paint-$kind/"
done
$LAUNCH /usr/bin/env SDL_AUDIODRIVER=dummy "$CB" "$T/paint-plain" --paused >"$T/paint-plain.log" 2>&1 &
$LAUNCH /usr/bin/env SDL_AUDIODRIVER=dummy PAINT_SMOOTH=1 "$CB" "$T/paint-smooth" --paused >"$T/paint-smooth.log" 2>&1 &
"$CB" "$T/paint-bare" --headless --paused >"$T/paint-bare.log" 2>&1 &
sleep 4
for kind in plain smooth bare; do
    d="$T/paint-$kind"
    # one tick at a time, so the window is given every frame and the canvases really change places
    i=0; while [ $i -lt 22 ]; do "$CB" step "$d" 1 >/dev/null; i=$((i + 1)); done
    "$CB" shot "$d" "$d/s.ppm" >/dev/null
    [ "$(pixel "$d/s.ppm" 8 8)" = "51 255 0 " ] && [ "$(pixel "$d/s.ppm" 24 8)" = "64 255 255 " ] && [ "$(pixel "$d/s.ppm" 40 56)" = "229 255 0 " ] &&
        [ "$(pixel "$d/s.ppm" 56 56)" = "242 255 255 " ] && ok || bad "paint ($kind): squares are missing from the picture" "$(pixel "$d/s.ppm" 8 8)/ $(pixel "$d/s.ppm" 24 8)/ $(pixel "$d/s.ppm" 40 56)/ $(pixel "$d/s.ppm" 56 56)"
    echo "$("$CB" errors "$d")" | grep -q "no uncaught Errors" && ok || bad "paint ($kind): Errors" "$("$CB" errors "$d")"
done
a=$(shown "$T/paint-plain")
[ -n "$a" ] && [ "$a" -gt 10 ] && ok || bad "paint: the window was not given the frames" "$("$CB" gpu "$T/paint-plain")"
cmp -s "$T/paint-plain/s.ppm" "$T/paint-bare/s.ppm" && ok || bad "paint: the picture with a window differs from the one without"
for kind in plain smooth bare; do finish "$T/paint-$kind"; done

# the presenter keeps offering frames to a window that cannot take them: the
# game thread must not feel it
echo "== swarm, offered to a hidden window"
rm -rf "$T/swarm"
run swarm CBANG_TEST_SHOW_HIDDEN=1 && {
    d="$T/swarm"
    sleep 3
    "$CB" window "$d" hide >/dev/null; sleep 1
    "$CB" perf "$d" reset >/dev/null
    t0=$(ticks "$d"); sleep 4; t1=$(ticks "$d")
    [ "$((t1 - t0))" -gt 200 ] && ok || bad "the game slowed down: $((t1 - t0)) ticks in 4 s"
    w=$(worst "$d" "handover")
    [ -n "$w" ] && [ "$w" -lt 20 ] && ok || bad "the game thread was held up" "$("$CB" perf "$d")"
    w=$(worst "$d" "tick()")
    [ -n "$w" ] && [ "$w" -lt 30 ] && ok || bad "a tick was held up" "$("$CB" perf "$d")"
    finish "$d"
}

# a crash while a game closes shows nowhere above but in the system's crash reports
sleep 3
reports=$(find "$HOME/Library/Logs/DiagnosticReports" -name 'cbang*' -newer "$T/started" 2>/dev/null)
[ -z "$reports" ] && ok || bad "cbang crashed during these tests" "$reports"

echo
echo "$PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
