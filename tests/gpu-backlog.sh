#!/bin/sh
# A slow first draw can hold up several hundred ticks of uploads. Delay
# recognition of signalled fences without depending on the speed of the GPU.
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
int result[512];
void init() {
    if (gpu_backend() != 3 || !gpu_ok()) { print("no Vulkan"); quit(); return; }
    buf = try gpu_buffer(512 * 4, GPU_STORAGE);
}
void tick() {
    if (written < 512) {
        int word[] = { written + 1 };
        gpu_write_ints(buf, written * 4, word) catch (e) {
            byte message[128]; gpu_message(message);
            print("upload failed", written, e, message);
            quit(); return;
        }
        if (written < 2) { try gpu_begin(GPU_SCREEN, 0); try gpu_end(); }
        written++;
        if (written == 512) {
            if (!gpu_busy()) { fail GpuError; }
            byte marker[] = { 1 };
            try file_write("release", marker, 1);
            try gpu_read_request(buf);
        }
        return;
    }
    if (gpu_read_ints(buf, 0, result) != 512) { return; }
    for (int i = 0; i < 512; i++) { if (try result[i] != i + 1) { fail GpuError; } }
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
#include <stdlib.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
VkResult vkGetFenceStatus(VkDevice dev, VkFence fence) {
    if (access(getenv("CB_RELEASE"), F_OK)) return VK_NOT_READY;
    PFN_vkGetFenceStatus next = dlsym(RTLD_NEXT, "vkGetFenceStatus");
    return next(dev, fence);
}
VkResult vkWaitForFences(VkDevice dev, uint32_t count, const VkFence *fences,
                         VkBool32 all, uint64_t timeout) {
    if (timeout != UINT64_MAX && access(getenv("CB_RELEASE"), F_OK)) return VK_TIMEOUT;
    PFN_vkWaitForFences next = dlsym(RTLD_NEXT, "vkWaitForFences");
    return next(dev, count, fences, all, timeout);
}
C
${CC:-cc} -shared -fPIC "$d/fences.c" -ldl -o "$d/fences.so"
# Keep the sanitizer runtime first in the loader's list.
asan=$(ldd "$cb" | awk '/libasan\.so/ {print $3 ":"}')
CB_RELEASE="$d/data/release" LD_PRELOAD="$asan$d/fences.so" \
    "$cb" "$d" --headless --ticks 1600 --fps 1200 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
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
"$cb" step "$d" 520 >/dev/null || { cat "$d/log"; exit 1; }
"$cb" quit "$d" >/dev/null 2>&1 || :
wait "$pid" || { cat "$d/log"; exit 1; }
pid=
grep -q 'all uploads arrived' "$d/log" || { cat "$d/log"; exit 1; }
echo 'Vulkan catch-up and stepped uploads passed'
