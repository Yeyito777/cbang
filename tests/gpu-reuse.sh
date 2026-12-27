#!/bin/sh
# The memory that writes go through is used again: every dispatch must still see the words written for it, tick after tick
# with several frames in flight.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-reuse.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int u; int big; int state; int one; int two; int slow; int oneBind; int twoBind; int slowBind;
int frames; int asked; int groups = 2048; int busy;
int words[40000];
int result[4];
void init() {
    if (!gpu_ok()) { print("reuse unavailable"); quit(); return; }
    // state: the frame the GPU has come to, wrong uniforms, wrong uploads, dispatches checked
    int a = try gpu_shader("@group(0) @binding(0) var<uniform> u:vec4u; @group(0) @binding(1) var<storage,read_write> s:array<u32,4>; @compute @workgroup_size(1) fn cs_main() { if (u.y != s[3]-s[0]*60u || u.x != s[0]*100u+u.y || u.z != u.x*7u+3u) { s[1] += 1u; } s[3] += 1u; }");
    one = try gpu_compute(a);
    int b = try gpu_shader("@group(0) @binding(0) var<storage,read> w:array<u32>; @group(0) @binding(1) var<storage,read_write> s:array<u32,4>; @compute @workgroup_size(1) fn cs_main() { var bad = 0u; for (var i = 0u; i < 40000u; i += 1u) { if (w[i] != s[0]*50000u+i) { bad += 1u; } } s[2] += bad; s[0] += 1u; }");
    two = try gpu_compute(b);
    // work that keeps the GPU some frames behind
    int c = try gpu_shader("@group(0) @binding(0) var<storage,read_write> x:array<u32>; @compute @workgroup_size(64) fn cs_main(@builtin(global_invocation_id) g:vec3u) { var h = g.x+x[g.x]; for (var i = 0u; i < 3000u; i += 1u) { h = h*1664525u+1013904223u; h ^= h>>13u; } x[g.x] = h; }");
    slow = try gpu_compute(c);
    int heap = try gpu_buffer(524288, GPU_STORAGE);
    int r0[] = { heap }; slowBind = try gpu_bind(slow, r0);
    u = try gpu_buffer(16, GPU_UNIFORM);
    big = try gpu_buffer(160000, GPU_STORAGE);
    state = try gpu_buffer(16, GPU_STORAGE);
    int zero[] = { 0, 0, 0, 0 };
    try gpu_write_ints(state, 0, zero);
    int r1[] = { u, state }; oneBind = try gpu_bind(one, r1);
    int r2[] = { big, state }; twoBind = try gpu_bind(two, r2);
}
void tick() {
    if (asked == 1) {
        if (gpu_read_ints(state, 0, result) == 4) { print("reuse", result[0], result[1], result[2], result[3]); quit(); }
        return;
    }
    // Enough extra work to leave frames in flight, even on a fast GPU.
    // On a software device it can take hundreds of ticks. Trim only the
    // extra work, never the uploads or the dispatches checking them.
    if (gpu_busy()) {
        busy++;
        if (busy == 4 && groups > 1) { groups /= 2; }
        return;
    }
    busy = 0;
    if (frames == 400) { try gpu_read_request(state); asked = 1; try gpu_begin(GPU_SCREEN, 0); try gpu_end(); return; }
    try gpu_run(slow, slowBind, groups, 1, 1);
    for (int k = 0; k < 60; k++) {
        int x = frames * 100 + k;
        int v[] = { x, k, x * 7 + 3, 0 };
        try gpu_write_ints(u, 0, v);
        try gpu_run(one, oneBind, 1, 1, 1);
    }
    for (int i = 0; i < 40000; i++) { try words[i] = frames * 50000 + i; }
    try gpu_write_ints(big, 0, words);
    try gpu_run(two, twoBind, 1, 1, 1);
    try gpu_begin(GPU_SCREEN, 0);
    try gpu_end();
    frames += 1;
}
GAME
"$cb" build "$d"
# A slow software Vulkan device spends many ticks busy. Quit when the
# readback arrives and keep a limit only to catch a stall.
"$cb" "$d" --headless --ticks 14400 --fps 480 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if grep -q "reuse unavailable" "$d/log"; then cat "$d/log"; exit 0; fi
grep -q "reuse 400 0 0 24000" "$d/log" || { cat "$d/log"; exit 1; }
echo "reused uploads passed"
