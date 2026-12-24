#!/bin/sh
# var<workgroup>: the threads of a group see each other's values, in memory of its own for every variable.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-group.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int pipe; int out; int bind; int asked; int over;
int got[4];
void init() {
    if (!gpu_ok()) { print("workgroup unavailable"); over = 1; return; }
    int s = try gpu_shader("var<workgroup> a:array<u32,64>; var<workgroup> n:atomic<u32>; @group(0) @binding(0) var<storage,read_write> o:array<atomic<u32>,4>; @compute @workgroup_size(64) fn cs_main(@builtin(local_invocation_index) l:u32, @builtin(workgroup_id) g:vec3u) { a[l] = l+g.x; atomicAdd(&n, l); workgroupBarrier(); atomicAdd(&o[0], a[63u-l]); if (l == 0u) { atomicAdd(&o[1], atomicLoad(&n)); } if (a[(l+1u)%64u] != (l+1u)%64u+g.x) { atomicAdd(&o[2], 1u); } atomicAdd(&o[3], 1u); }");
    pipe = try gpu_compute(s);
    out = try gpu_buffer(16, GPU_STORAGE);
    int zero[] = { 0, 0, 0, 0 };
    try gpu_write_ints(out, 0, zero);
    int r[] = { out }; bind = try gpu_bind(pipe, r);
}
void tick() {
    if (over == 1) { return; }
    if (asked == 0) {
        if (gpu_busy()) { return; }
        try gpu_run(pipe, bind, 10, 1, 1);
        try gpu_read_request(out);
        try gpu_begin(GPU_SCREEN, 0);
        try gpu_end();
        asked = 1;
        return;
    }
    if (gpu_read_ints(out, 0, got) == 4) { print("workgroup", got[0], got[1], got[2], got[3]); over = 1; }
}
GAME
"$cb" build "$d"
"$cb" "$d" --headless --ticks 600 --fps 480 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if grep -q "workgroup unavailable" "$d/log"; then cat "$d/log"; exit 0; fi
# ten groups: the sum of 0..63 is 2016, and 64 threads of group g add g each
grep -q "workgroup 23040 20160 0 640" "$d/log" || { cat "$d/log"; exit 1; }
