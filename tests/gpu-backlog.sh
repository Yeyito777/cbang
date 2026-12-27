#!/bin/sh
# Hold fences for a minute of 120 Hz uploads. Run those ticks at high
# speed, independently of how fast the device actually finishes the work.
set -eu
[ "$(uname -s)" = Linux ] || exit 0
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-backlog.XXXXXXXX")
pid=
trap 'if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || :; wait "$pid" || :; fi; rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int buf;
int written;
int result[7200];
int frames = 2;
void init() {
    if (gpu_backend() != 3 || !gpu_ok()) { print("no Vulkan"); quit(); return; }
    if (arg_count() > 0) { frames = 1; }
    buf = try gpu_buffer(7200 * 4, GPU_STORAGE);
}
void tick() {
    if (written < 7200) {
        int word[] = { written + 1 };
        gpu_write_ints(buf, written * 4, word) catch (e) {
            byte message[128]; gpu_message(message);
            print("upload failed", written, e, message);
            gpu_write_ints(buf, written * 4, word) catch { print("retry refused"); }
            quit(); return;
        }
        if (written < frames) { try gpu_begin(GPU_SCREEN, 0); try gpu_end(); }
        written++;
        if (written == 7200) {
            if (frames == 2 && !gpu_busy()) { fail GpuError; }
            byte marker[] = { 1 };
            try file_write("release", marker, 1);
            try gpu_read_request(buf);
        }
        return;
    }
    if (gpu_read_ints(buf, 0, result) != 7200) { return; }
    for (int i = 0; i < 7200; i++) { if (try result[i] != i + 1) { fail GpuError; } }
    print("all uploads arrived");
    quit();
}
GAME
"$cb" build "$d"
"$cb" "$d" --headless --ticks 1 >"$d/log" 2>&1
if grep -q 'no Vulkan' "$d/log"; then echo 'Vulkan backlog test skipped'; exit 0; fi
${CC:-cc} -shared -fPIC "$(dirname "$0")/gpu-fences.c" -ldl -o "$d/fences.so"
# Keep the sanitizer runtime first in the loader's list.
asan=$(ldd "$cb" | awk '$1 ~ /^lib(asan|clang_rt\.asan-[^.]+)\.so/ {print $3 ":"}')
CB_RELEASE="$d/data/release" LD_PRELOAD="$asan$d/fences.so" \
    "$cb" "$d" --headless --ticks 14500 --fps 7200 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
grep -q 'all uploads arrived' "$d/log" || { cat "$d/log"; exit 1; }
# A manual step waits up to half a second. Simulate a draw that takes
# longer, so even manual steps need to retain their writes in order.
rm "$d/data/release"
CB_RELEASE="$d/data/release" LD_PRELOAD="$asan$d/fences.so" \
    "$cb" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
tries=0
until "$cb" status "$d" >/dev/null 2>&1; do
    tries=$((tries + 1))
    [ "$tries" -le 100 ] && kill -0 "$pid" || { cat "$d/log"; exit 1; }
    sleep 0.05
done
"$cb" step "$d" 7210 >/dev/null || { cat "$d/log"; exit 1; }
"$cb" quit "$d" >/dev/null 2>&1 || :
wait "$pid" || { cat "$d/log"; exit 1; }
pid=
grep -q 'all uploads arrived' "$d/log" || { cat "$d/log"; exit 1; }
# With only one frame the driver submits more frequent batches. Make
# the oldest fence complete at the full-ring wait, then simulate a
# wedged device. A second write must not wait again on the same fence.
rm "$d/data/release"
CB_RELEASE="$d/data/release" CB_UNBLOCK=1 LD_PRELOAD="$asan$d/fences.so" \
    "$cb" "$d" --headless --ticks 14500 --fps 7200 -- single >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
[ "$(grep -c 'full queue wait' "$d/log")" = 1 ] && grep -q 'all uploads arrived' "$d/log" || { cat "$d/log"; exit 1; }
rm "$d/data/release"
CB_RELEASE="$d/data/release" LD_PRELOAD="$asan$d/fences.so" \
    "$cb" "$d" --headless --ticks 14500 --fps 7200 -- single >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
[ "$(grep -c 'full queue wait' "$d/log")" = 1 ] && grep -q 'retry refused' "$d/log" &&
    grep -q 'GpuError Vulkan upload queue full' "$d/log" || { cat "$d/log"; exit 1; }
echo 'Vulkan catch-up, stepped uploads and full-queue waits passed'

# Two pending frames, then 40 MiB of uploads. The small heap must drain
# early. An unexpected allocation failure must also wait and retry in
# place. Read back every tick's word to catch lost or reordered writes.
cat >"$d/changeable/main.cbang" <<'GAME'
int buf; int written;
int words[65536]; int result[65696];
void init() { buf = try gpu_buffer(65696 * 4, GPU_STORAGE); }
void tick() {
    if (written < 160) {
        words[0] = written + 1;
        try gpu_write_ints(buf, written * 4, words);
        if (written < 2) { try gpu_begin(GPU_SCREEN, 0); try gpu_end(); }
        written++;
        if (written == 160) {
            byte marker[] = { 1 };
            try file_write("release", marker, 1);
            try gpu_read_request(buf);
        }
        return;
    }
    if (gpu_read_ints(buf, 0, result) != 65696) { return; }
    for (int i = 0; i < 160; i++) { if (try result[i] != i + 1) { fail GpuError; } }
    print("all words arrived"); quit();
}
GAME
"$cb" build "$d"
for condition in CB_SMALL_HEAP CB_REFUSE_UPLOAD; do
    rm -f "$d/data/release"
    env "$condition=1" CB_RELEASE="$d/data/release" CB_UNBLOCK=1 LD_PRELOAD="$asan$d/fences.so" \
        "$cb" "$d" --headless --size 32x32 --ticks 1000 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
    [ "$(grep -c 'full queue wait' "$d/log")" = 1 ] && grep -q 'all words arrived' "$d/log" &&
        ! grep -q 'returned Error' "$d/log" || { cat "$d/log"; exit 1; }
done
grep -q 'staging allocation refused' "$d/log" || { cat "$d/log"; exit 1; }
echo 'Vulkan upload budget and staging allocation recovery passed'

# A resize replaces a picture dropped last tick, or earlier in the same
# tick. Its allocation is held until the corresponding fence signals.
cat >"$d/changeable/main.cbang" <<'GAME'
int made;
void init() {}
void picture() {
    int pic = try gpu_texture_with(512, 512, GPU_RGBA8, 0);
    try gpu_begin(pic, 0); try gpu_end();
    try gpu_free(pic);
    made++;
}
void tick() {
    try picture();
    if (arg_count() > 0) { try picture(); }
    if (made == 2) { print("picture replaced"); quit(); }
}
GAME
"$cb" build "$d"
for mode in '' same; do
    rm -f "$d/data/release"
    CB_ONE_IMAGE=1 CB_RELEASE="$d/data/release" CB_UNBLOCK=1 LD_PRELOAD="$asan$d/fences.so" \
        "$cb" "$d" --headless --size 32x32 --ticks 3 -- $mode >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
    [ "$(grep -c 'full queue wait' "$d/log")" = 1 ] && grep -q 'old image still allocated' "$d/log" &&
        grep -q 'picture replaced' "$d/log" && ! grep -q 'returned Error' "$d/log" || { cat "$d/log"; exit 1; }
done
echo 'Vulkan image replacement under memory pressure passed'
