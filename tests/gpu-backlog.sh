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
cat >"$d/fences.c" <<'C'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
static int released;
VkResult vkGetFenceStatus(VkDevice dev, VkFence fence) {
    if (!released && access(getenv("CB_RELEASE"), F_OK)) return VK_NOT_READY;
    PFN_vkGetFenceStatus next = dlsym(RTLD_NEXT, "vkGetFenceStatus");
    return next(dev, fence);
}
VkResult vkWaitForFences(VkDevice dev, uint32_t count, const VkFence *fences,
                         VkBool32 all, uint64_t timeout) {
    if (!released && timeout != UINT64_MAX && access(getenv("CB_RELEASE"), F_OK)) {
        if (timeout <= 500000000ULL) return VK_TIMEOUT;
        fprintf(stderr, "full queue wait\n");
        if (!getenv("CB_UNBLOCK")) return VK_TIMEOUT;
        released = 1;
    }
    PFN_vkWaitForFences next = dlsym(RTLD_NEXT, "vkWaitForFences");
    return next(dev, count, fences, all, timeout);
}
C
${CC:-cc} -shared -fPIC "$d/fences.c" -ldl -o "$d/fences.so"
# Keep the sanitizer runtime first in the loader's list.
asan=$(ldd "$cb" | awk '/libasan\.so/ {print $3 ":"}')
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
