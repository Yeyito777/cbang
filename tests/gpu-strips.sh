#!/bin/sh
# Instances of a short strip give the same picture as plain lists of
# triangles, however they are drawn: every pixel holds the instance, vertex
# and attributes its shader saw, and order and winding decide which ones.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-strips.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
# shader INPUTS OWN CORNER: the same vertices, numbered along a strip or listed as triangles
shader() {
    printf '%s' "@group(0) @binding(0) var<storage,read> shift: array<vec2f>; struct V { @builtin(position) at: vec4f, @location(0) @interpolate(flat) id: u32, @location(1) k: vec3f }; @vertex fn vs_main($1 @builtin(vertex_index) i: u32, @builtin(instance_index) n: u32) -> V { $2 $3 let c = vec2f(f32(v / 2u), f32(v & 1u)) * 9.0; let q = select(c, c.yx, turn != 0) + p + shift[id % 5u]; return V(vec4f(q.x / 32.0 - 1.0, 1.0 - q.y / 32.0, 0.5, 1.0), id, vec3f(f32(n), f32(v), p.x)); } @fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(f32(v.id), v.k); }"
}
inputs='@location(0) id: u32, @location(1) p: vec2f, @location(2) turn: i32,'
own='let id = n; let p = vec2f(f32(n % 61u), f32(n % 47u)); let turn = i32(n % 7u) - 6;'
strip='let v = i % 32u;'
list='let t = (i % 100u) / 3u; let j = (i % 100u) % 3u; let v = (i / 100u) % 32u + t + select(j, (3u - j) % 3u, (t & 1u) == 1u);'
cat >"$d/changeable/main.cbang" <<GAME
int made(int k) {
    if (k == 0) { return try pipe("$(shader "$inputs" "" "$strip")", true, true); }
    if (k == 1) { return try pipe("$(shader "$inputs" "" "$list")", false, true); }
    if (k == 2) { return try pipe("$(shader "" "$own" "$strip")", true, false); }
    return try pipe("$(shader "" "$own" "$list")", false, false);
}
GAME
cat >>"$d/changeable/main.cbang" <<'GAME'
const int MANY = 300000;                // more than one stretch of a strip's indices
const int CASES = 7;
const int SIDE = 64;
int output;
int waited;
int results[14];
int words[1200000];

int pipe(const byte[] wgsl, bool strip, bool attributes) {
    int sh = try gpu_shader(wgsl);
    if (attributes) {
        int o[] = { GPU_INSTANCE_ATTRS, GPU_U32, 2, GPU_I32, GPU_TOPOLOGY, strip ? GPU_TRIANGLE_STRIP : GPU_TRIANGLES, GPU_CULL, GPU_CULL_BACK, GPU_TARGETS, GPU_RGBA32F };
        return try gpu_pipeline_with(sh, o);
    }
    int o[] = { GPU_TOPOLOGY, strip ? GPU_TRIANGLE_STRIP : GPU_TRIANGLES, GPU_CULL, GPU_CULL_BACK, GPU_TARGETS, GPU_RGBA32F };
    return try gpu_pipeline_with(sh, o);
}

void init() {
    if (gpu_backend() == 0 || !gpu_ok()) { print("strips unavailable"); quit(); return; }
    for (int i = 0; i < MANY; i++) {
        try words[i * 4] = i * 7 + 1;
        try words[i * 4 + 1] = float_bits((float)(i * 13 % 59) - 2.0);
        try words[i * 4 + 2] = float_bits((float)(i * 29 % 53) - 1.0);
        try words[i * 4 + 3] = i % 3 - 1;
    }
    int inst = try gpu_buffer(MANY * 16, GPU_STORAGE);
    try gpu_write_ints(inst, 0, words);
    float moves[] = { 0.0, 0.0, 0.3, 0.1, -0.2, 0.7, 1.4, -0.9, 0.6, 2.0 };
    int shift = try gpu_buffer(40, GPU_STORAGE);
    try gpu_write_floats(shift, 0, moves);
    int counts = try gpu_buffer(8, GPU_STORAGE);
    int n[] = { MANY - 1, 777 };
    try gpu_write_ints(counts, 0, n);
    int pipes[4]; int sets[4];
    int reads[] = { shift };
    for (int i = 0; i < 4; i++) { try pipes[i] = try made(i); try sets[i] = try gpu_bind(try pipes[i], reads); }
    output = try gpu_buffer(CASES * 8, GPU_STORAGE);
    int cs = try gpu_shader("@group(0) @binding(0) var a:texture_2d<f32>; @group(0) @binding(1) var b:texture_2d<f32>; @group(0) @binding(2) var<storage,read> at:vec2u; @group(0) @binding(3) var<storage,read_write> dst:array<atomic<u32>>; @compute @workgroup_size(8,8) fn cs_main(@builtin(global_invocation_id) id:vec3u) { let p = vec2i(id.xy); let x = textureLoad(a,p,0); if (any(x != textureLoad(b,p,0))) { atomicAdd(&dst[at.x],1u); } if (x.x != 0.0) { atomicAdd(&dst[at.x+1u],1u); } }");
    int cp = try gpu_compute(cs);
    for (int k = 0; k < CASES; k++) {
        int pics[2];
        for (int way = 0; way < 2; way++) {
            int t = try gpu_texture_with(SIDE, SIDE, GPU_RGBA32F, GPU_NEAREST);
            try pics[way] = t;
            int p = try pipes[k == 5 ? 2 + way : way]; int b = try sets[k == 5 ? 2 + way : way];
            bool s = way == 0;
            int four = s ? 4 : 6;                       // corners: a quad, and the strip of vertices 4..9
            int six = s ? 6 : 12; int from = s ? 4 : 400; int far = s ? 4096 : 409600;
            try gpu_begin(t, 0);
            if (k == 0) { try gpu_draw_instanced(p, b, 0, inst, 0, four, 1000); }
            else if (k == 1) { try gpu_draw_from(p, b, 0, inst, from, six, 17, 500); }
            else if (k == 2) { try gpu_draw_from(p, b, 0, inst, far, four, 3, MANY - 3); }
            else if (k == 3) { try gpu_draw_counted(p, b, 0, inst, 0, four, MANY, counts, 0); }
            else if (k == 4) { try gpu_draw_counted(p, b, 0, inst, from, six, 1000, counts, 4); try gpu_draw_counted(p, b, 0, inst, 0, four, 30, counts, 4); }
            else if (k == 5) { try gpu_draw_from(p, b, 0, 0, 0, four, 5, 900); try gpu_draw_counted(p, b, 0, 0, 0, four, 900, counts, 4); }
            else {
                // a strip too long for it, between two short ones
                int list[] = { 0, four, 5, 40, 0, s ? 20 : 54, 50, 9, from, six, 70, 20 };
                try gpu_draw_list(p, b, 0, inst, list, 3);
                try gpu_draw_counted(p, b, 0, inst, 0, s ? 20 : 54, 3, counts, 4);
            }
            try gpu_end();
        }
        int at = try gpu_buffer(8, GPU_STORAGE);
        int place[] = { k * 2, 0 };
        try gpu_write_ints(at, 0, place);
        int look[] = { GPU_NO_SAMPLER, try pics[0], GPU_NO_SAMPLER, try pics[1], at, output };
        int set = try gpu_bind(cp, look);
        try gpu_run(cp, set, SIDE / 8, SIDE / 8, 1);
    }
    try gpu_read_request(output);
}
void tick() {
    if (output == 0) { return; }
    if (gpu_read_ints(output, 0, results) != CASES * 2) { return; }
    output = 0;
    bool good = true;
    for (int k = 0; k < CASES; k++) {
        print("strips", k, try results[k * 2], try results[k * 2 + 1]);
        if (try results[k * 2] != 0 || try results[k * 2 + 1] < 500) { good = false; }
    }
    print(good ? "strips good" : "strips bad");
    quit();
}
GAME
"$cb" build "$d"
"$cb" "$d" --headless --ticks 1800 --fps 60 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if grep -q 'strips unavailable' "$d/log"; then cat "$d/log"; exit 0; fi
if ! grep -q 'strips good' "$d/log"; then cat "$d/log"; exit 1; fi
echo "strips passed"
