#!/bin/sh
# A private dummy Xorg with two outputs. Unplug the second while the
# window is fullscreen on it, then restore the window's original size.
set -eu
[ "$(uname -s)" = Linux ] || exit 0
[ "${CBANG_TEST_XORG:-}" = 1 ] || { echo "X11 unplug: skipped (set CBANG_TEST_XORG=1 to run dummy Xorg)"; exit 0; }
for tool in Xorg xrandr xauth mcookie openbox wmctrl; do
    command -v "$tool" >/dev/null || { echo "X11 unplug: skipped (needs $tool)"; exit 0; }
done
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-unplug.XXXXXXXX")
pid= wm= server=
cleanup() {
    for p in "$pid" "$wm" "$server"; do
        if [ -n "$p" ]; then kill "$p" 2>/dev/null || :; wait "$p" || :; fi
    done
    rm -rf "$d"
}
trap cleanup EXIT
unset DISPLAY WAYLAND_DISPLAY
export HOME=$d XAUTHORITY=$d/auth SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy
mkdir "$d/changeable"
echo 'void init() {} void tick() {}' >"$d/changeable/main.cbang"
cat >"$d/dummy.conf" <<'EOF'
Section "ServerFlags"
    Option "AutoAddDevices" "false"
    Option "AutoAddGPU" "false"
    Option "DontVTSwitch" "true"
EndSection
Section "Device"
    Identifier "dummy"
    Driver "dummy"
    VideoRam 64000
EndSection
Section "Monitor"
    Identifier "monitor"
    HorizSync 15-160
    VertRefresh 24-120
EndSection
Section "Screen"
    Identifier "screen"
    Device "dummy"
    Monitor "monitor"
    DefaultDepth 24
    SubSection "Display"
        Depth 24
        Virtual 2560 1024
    EndSubSection
EndSection
EOF
cookie=$(mcookie)
touch "$XAUTHORITY"
xauth add :0 . "$cookie"
Xorg -displayfd 3 -config "$d/dummy.conf" -novtswitch -sharevts -nolisten tcp -noreset -auth "$XAUTHORITY" \
    -logfile "$d/X.log" 3>"$d/display" >"$d/server" 2>&1 &
server=$!
i=0
while [ ! -s "$d/display" ]; do
    i=$((i+1))
    kill -0 "$server" 2>/dev/null && [ "$i" -lt 250 ] || { echo "X11 unplug: skipped (needs dummy Xorg)"; exit 0; }
    sleep .02
done
export DISPLAY=:$(cat "$d/display")
xauth add "$DISPLAY" . "$cookie"
xrandr --output DUMMY0 --mode 1024x768 --primary
xrandr --addmode DUMMY1 1280x1024
xrandr --output DUMMY1 --mode 1280x1024 --right-of DUMMY0
openbox --sm-disable >"$d/wm" 2>&1 &
wm=$!
fail() { echo "X11 unplug: $*"; wmctrl -lpG; exit 1; }
i=0
until wmctrl -m >/dev/null 2>&1; do
    i=$((i+1)); [ "$i" -lt 100 ] || fail "no window manager"; sleep .03
done
"$cb" "$d" --size 640x400 --scale 1 >"$d/log" 2>&1 &
pid=$!
# Wait for this window to appear in the given horizontal range, at the expected width.
placed() {
    i=0
    while :; do
        id=$(wmctrl -lpG | awk -v p="$pid" -v l="$1" -v r="$2" -v w="$3" \
            '$3 == p && $4 >= l && $4 < r && $6 == w {print $1; exit}')
        [ -z "$id" ] || return 0
        i=$((i+1)); kill -0 "$pid" && [ "$i" -lt 150 ] || fail "$4"; sleep .04
    done
}
placed 0 2304 640 "no window"
wmctrl -ir "$id" -e 0,1100,60,640,400
placed 1024 1664 640 "not on second monitor"
wmctrl -ir "$id" -b add,fullscreen
placed 1024 1025 1280 "not fullscreen"
xrandr --output DUMMY1 --off
placed 0 1 1024 "fullscreen window lost"
wmctrl -ir "$id" -b remove,fullscreen
placed 0 384 640 "restored window lost"
echo 'X11 restore after monitor removal passed'
