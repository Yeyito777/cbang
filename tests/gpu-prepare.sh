#!/bin/sh
# Hold two driver calls open. A code swap must finish, a request for
# the first recipe must join its build, and quit must drop queued work.
set -eu
[ "$(uname -s)" = Linux ] || exit 0
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-prepare.XXXXXXXX")
pid=
trap 'touch "$d/allow"; if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || :; wait "$pid" || :; fi; rm -rf "$d"' EXIT
mkdir -p "$d/changeable/assets"
echo '@compute @workgroup_size(1) fn cs_main() {}' >"$d/changeable/assets/body"
cat >"$d/changeable/main.cbang" <<'GAME'
int number = 41;
int calls; int pending;
int pipe;
void build(int k) {
    byte source[256];
    try asset_read("body", source);
    try source[25] = (byte)('1'+k);
    int s = try gpu_shader(source);
    pipe = try gpu_compute(s);
    try gpu_free(s);
    calls++;
}
void cbang_prewarm() {
    number = 999;
    print("private");
    if (gpu_backend() == GPU_VULKAN && asset_version("body") != 0) {
        for (int i = 0; i < 8; i++) { try build(i); }
    }
}
void init() {
    if (gpu_backend() != GPU_VULKAN || !gpu_ok()) { print("no Vulkan"); quit(); }
}
void tick() {
    pending = gpu_preparing();
    byte mark[] = { 1 };
    try file_write("inside", mark, 1);
    try build(0);
    number += 1;
}
GAME
"$cb" build "$d"
CBANG_GPU_JOBS=0 "$cb" "$d" --headless --ticks 1 >"$d/log" 2>&1
if grep -q 'no Vulkan' "$d/log"; then echo 'Vulkan preparation test skipped'; exit 0; fi
cat >"$d/driver.c" <<'C'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#ifdef __GLIBC__
static _Thread_local int built;
int malloc_trim(size_t pad) {
    int (*next)(size_t) = dlsym(RTLD_NEXT, "malloc_trim");
    if (built) fprintf(stderr, "trim on builder\n");
    return next(pad);
}
#endif
VkResult vkCreateComputePipelines(VkDevice d, VkPipelineCache cache, uint32_t count,
    const VkComputePipelineCreateInfo *info, const VkAllocationCallbacks *alloc, VkPipeline *out) {
    PFN_vkCreateComputePipelines next = dlsym(RTLD_NEXT, "vkCreateComputePipelines");
#ifdef __GLIBC__
    built = 1;
#endif
    fprintf(stderr, "driver entered\n");
    for (int i = 0; access(getenv("ALLOW"), F_OK); i++) {
        if (i == 3000) _exit(41);
        usleep(10000);
    }
    return next(d, cache, count, info, alloc, out);
}
C
${CC:-cc} -shared -fPIC "$d/driver.c" -ldl -o "$d/driver.so"
asan=$(ldd "$cb" | awk '$1 ~ /^lib(asan|clang_rt\.asan-[^.]+)\.so/ {print $3 ":"}')
wait_for() {
    i=0
    until "$@"; do
        i=$((i+1))
        [ "$i" -lt 500 ] && kill -0 "$pid" || { cat "$d/log"; exit 1; }
        sleep 0.02
    done
}
both() { [ "$(grep -c '^driver entered' "$d/log")" = 2 ]; }
for mode in request quit; do
    rm -f "$d/data/inside" "$d/allow"
    CBANG_GPU_JOBS=2 ALLOW="$d/allow" LD_PRELOAD="$asan$d/driver.so" \
        "$cb" "$d" --headless --paused >"$d/log" 2>&1 &
    pid=$!
    wait_for both
    if [ "$mode" = request ]; then
        sed -i 's/number += 1/number += 2/' "$d/changeable/main.cbang"
        "$cb" apply "$d" --quick
        "$cb" step "$d" 1 >/dev/null &
        step=$!
        wait_for test -f "$d/data/inside"
        touch "$d/allow"
        wait "$step"
        "$cb" dump "$d" >"$d/state"
        grep -q 'number = 43' "$d/state"
        grep -q 'calls = 1' "$d/state"
        grep -q 'pending = 8' "$d/state"
        "$cb" gpu "$d" | grep -q '1 prepared pipelines reused'
        "$cb" quit "$d" >/dev/null
    else
        "$cb" quit "$d" >/dev/null
        touch "$d/allow"
    fi
    wait "$pid" || { cat "$d/log"; exit 1; }
    pid=
    [ "$mode" != quit ] || both || { cat "$d/log"; exit 1; }
    if grep -q 'private' "$d/log"; then cat "$d/log"; exit 1; fi
done
if [ -z "$asan" ] && getconf GNU_LIBC_VERSION >/dev/null 2>&1; then
    # All recipes finish while the game is paused. The final worker trims once.
    CBANG_GPU_JOBS=2 ALLOW="$d/allow" LD_PRELOAD="$d/driver.so" \
        "$cb" "$d" --headless --paused >"$d/log" 2>&1 &
    pid=$!
    wait_for grep -q '^trim on builder' "$d/log"
    "$cb" quit "$d" >/dev/null
    wait "$pid"
    pid=
    [ "$(grep -c '^driver entered' "$d/log")" = 8 ]
    [ "$(grep -c '^trim on builder' "$d/log")" = 1 ]
fi
echo 'Vulkan preparation, handoff and cancellation passed'
