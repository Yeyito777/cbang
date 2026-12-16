#!/bin/sh
# Exercise partial uniform writes and pre-existing compute and render sets.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-uniform.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int u;
int tex;
int drawPipe;
int drawBind;
int computePipe;
int computeBind;
int output;
int stepNumber;
int result[3];
void init() {
    if (!gpu_ok()) { print("uniform unavailable"); return; }
    int drawShader = try gpu_shader("@group(0) @binding(0) var<uniform> u:vec4u; @vertex fn vs_main(@builtin(vertex_index) i:u32) -> @builtin(position) vec4f { return vec4f(f32(i&1u)*4.0-1.0, f32(i>>1u)*4.0-1.0,0.5,1.0); } @fragment fn fs_main() -> @location(0) vec4f { return vec4f(vec3f(u.xyz)/255.0,1.0); }");
    int options[] = { GPU_ATTRS,0 };
    drawPipe = try gpu_pipeline_with(drawShader,options);
    u = try gpu_buffer(16,GPU_UNIFORM);
    tex = try gpu_texture(1,1,GPU_NEAREST);
    int r[] = { u };
    drawBind = try gpu_bind(drawPipe,r);
    int cs = try gpu_shader("@group(0) @binding(0) var<uniform> u:vec4u; @group(0) @binding(1) var t:texture_2d<f32>; @group(0) @binding(2) var<storage,read_write> dst:array<u32,3>; @compute @workgroup_size(1) fn cs_main() { let p = vec3u(round(textureLoad(t,vec2i(0),0).xyz*255.0)); dst[u.w] = (p.x+10u*p.y+100u*p.z)*1000u+u.x+10u*u.y+100u*u.z; }");
    computePipe = try gpu_compute(cs);
    output = try gpu_buffer(12,GPU_STORAGE);
    int b[] = { u,GPU_NO_SAMPLER,tex,output };
    computeBind = try gpu_bind(computePipe,b);
    int initial[] = { 1,2,3,0 };
    try gpu_write_ints(u,0,initial);
}
void writeOne(int pos, int value) {
    int words[] = { value };
    try gpu_write_ints(u,pos,words);
}
void tick() {
    if (output == 0 || gpu_busy()) { return; }
    if (stepNumber == 1) {
        try writeOne(0,5);
        try writeOne(4,6);
        try gpu_begin(tex,0);
        try gpu_draw(drawPipe,drawBind,0,0,3);
        try writeOne(8,7);
        try gpu_end();
        try gpu_run(computePipe,computeBind,1,1,1);
        // A new pass this tick may change the uniform without changing
        // what the previous compute saw. The open pass sees late writes.
        try writeOne(12,1);
        try gpu_begin(tex,0);
        try gpu_draw(drawPipe,drawBind,0,0,3);
        try writeOne(4,8);
        try gpu_end();
        try gpu_run(computePipe,computeBind,1,1,1);
    }
    if (stepNumber == 2) {
        try writeOne(0,9);
        try writeOne(12,2);
        try gpu_run(computePipe,computeBind,1,1,1);
        try gpu_read_request(output);
        try gpu_free(drawBind);
        try gpu_free(u);
        try gpu_free(computeBind);
    }
    if (stepNumber > 2) {
        if (gpu_read_ints(output,0,result) == 3) {
            print("uniform",result[0],result[1],result[2]);
            output = 0;
        }
        return;
    }
    try gpu_begin(GPU_SCREEN,0);
    try gpu_end();
    stepNumber += 1;
}
GAME
"$cb" build "$d"
"$cb" "$d" --headless --ticks 32 --fps 60 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if grep -q "uniform unavailable" "$d/log"; then cat "$d/log"; exit 0; fi
grep -q "uniform 765765 785785 785789" "$d/log" || { cat "$d/log"; exit 1; }
echo "uniform visibility passed"
