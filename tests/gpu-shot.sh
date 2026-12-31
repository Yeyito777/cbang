#!/bin/sh
# A screenshot of a game that draws on the GPU is the last frame, however long
# the driver takes over it. If none comes back it fails and writes nothing.
set -eu
[ "$(uname -s)" = Linux ] || exit 0
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-shot.XXXXXXXX")
pid=
trap 'if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || :; wait "$pid" || :; fi; rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int frame;
void init() {
    if (gpu_backend() != 3 || !gpu_ok()) { print("no Vulkan"); return; }
    try gpu_resize(64, 48);
}
void tick() {
    if (gpu_backend() != 3 || !gpu_ok()) { return; }
    if (frame == 3) { try gpu_resize(48, 64); frame++; return; }
    int colours[] = { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF };
    try gpu_begin(GPU_SCREEN, try colours[frame % 3]);
    try gpu_end();
    frame++;
}
GAME
# A portable build needs no Vulkan headers. Check the backend before
# compiling the driver shim, as the backlog and preparation tests do.
"$cb" "$d" --headless --ticks 1 --size 320x200 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if grep -q 'no Vulkan' "$d/log"; then echo 'Vulkan screenshot test skipped'; exit 0; fi
${CC:-cc} -shared -fPIC "$(dirname "$0")/gpu-fences.c" -ldl -o "$d/fences.so"
# Keep the sanitizer runtime first in the loader's list.
asan=$(ldd "$cb" | awk '$1 ~ /^lib(asan|clang_rt\.asan-[^.]+)\.so/ {print $3 ":"}')
CB_RELEASE="$d/release" CB_PATIENT="$d/patient" LD_PRELOAD="$asan$d/fences.so" \
    "$cb" "$d" --headless --paused --size 320x200 >"$d/log" 2>&1 &
pid=$!
tries=0
until "$cb" status "$d" >/dev/null 2>&1; do
    tries=$((tries + 1))
    [ "$tries" -le 100 ] && kill -0 "$pid" || { cat "$d/log"; exit 1; }
    sleep 0.05
done
fail() { echo "$1"; cat "$d/reply" "$d/log"; exit 1; }
# is FILE a 64x48 picture of one colour, given in hexadecimal?
is() {
    [ "$(head -c 13 "$1" | tr '\n' ' ')" = 'P6 64 48 255 ' ] &&
        [ "$(tail -c +14 "$1" | od -An -v -tx1 -w3 | tr -d ' ' | sort -u)" = "$2" ]
}
"$cb" step "$d" 1 >/dev/null
if "$cb" shot "$d" "$d/none.ppm" >"$d/reply"; then fail 'a screenshot without a picture succeeded'; fi
grep -q 'no picture came back from the GPU' "$d/reply" || fail 'the reason is missing'
[ ! -e "$d/none.ppm" ] || fail 'a wrong picture was written'
# the red copy asked for above arrives now, but green is on the screen
"$cb" step "$d" 1 >/dev/null
: >"$d/release"
"$cb" shot "$d" "$d/green.ppm" >"$d/reply" || fail 'screenshot after a failed one'
is "$d/green.ppm" 00ff00 || fail 'the screenshot is of an older frame'
rm "$d/release"
: >"$d/patient"
"$cb" step "$d" 1 >/dev/null
"$cb" shot "$d" "$d/blue.ppm" >"$d/reply" &
shot=$!
sleep 2.5
: >"$d/release"
wait "$shot" || fail 'a slow screenshot failed'
is "$d/blue.ppm" 0000ff || fail 'a slow screenshot has the wrong picture'
# After a resize the new canvas has no frame yet.
"$cb" step "$d" 1 >/dev/null
if "$cb" shot "$d" "$d/empty.ppm" >"$d/reply"; then fail 'captured an undrawn canvas'; fi
[ ! -e "$d/empty.ppm" ] || fail 'wrote an undrawn canvas'
"$cb" quit "$d" >/dev/null 2>&1 || :
wait "$pid" || { cat "$d/log"; exit 1; }
pid=
echo 'Vulkan slow, missing and current screenshots passed'
