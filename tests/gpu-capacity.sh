#!/bin/sh
# Standalone GPU test for devices with 48 sampled images and 16 storage
# buffers per compute stage. Set CBANG_TEST_GPU_3G=1 to fill the GPU budget.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-capacity.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
decl= sum=0u i=0
while [ "$i" -lt 48 ]; do
    decl="$decl @group(0) @binding($i) var t$i:texture_2d<f32>;"
    sum="$sum + textureDimensions(t$i).x"
    i=$((i+1))
done
while [ "$i" -lt 63 ]; do
    decl="$decl @group(0) @binding($i) var<storage,read> b$i:array<u32>;"
    sum="$sum + b$i[0]"
    i=$((i+1))
done
cat >"$d/changeable/main.cbang" <<GAME
int output;
int got[1];
void init() {
    if (${CBANG_TEST_GPU_3G:-0} == 1) {
        int blocks[12];
        for (int i=0; i<12; i++) { try blocks[i] = try gpu_buffer(268435456,GPU_STORAGE); }
        bool full = false;
        int extra = gpu_buffer(4,GPU_STORAGE) catch (e) { if (e == OutOfMemory) { full = true; } }
        if (!full) { fail GpuError; }
        for (int i=0; i<12; i++) { try gpu_free(try blocks[i]); }
    }
    int s = try gpu_shader("$decl @group(0) @binding(63) var<storage,read_write> dst:array<u32>; @compute @workgroup_size(1) fn cs_main(){ dst[0]=$sum; }");
    int p = try gpu_compute(s);
    int t = try gpu_texture(2,1,GPU_NEAREST);
    int src = try gpu_buffer(4,GPU_STORAGE);
    int words[] = { 3 };
    try gpu_write_ints(src,0,words);
    output = try gpu_buffer(4,GPU_STORAGE);
    int r[113];
    for (int i=0; i<96; i+=2) { try r[i]=GPU_NO_SAMPLER; try r[i+1]=t; }
    for (int i=96; i<111; i++) { try r[i]=src; }
    int refused=0;
    int tooBig = gpu_buffer(268435457,GPU_STORAGE) catch (e) { if (e==OutOfBounds) { refused+=1; } }
    r[111]=src;
    int aliasSet = gpu_bind(p,r) catch (e) { if (e==GpuError) { refused+=1; } }
    r[111]=t;
    int samplerOver = gpu_bind(p,r) catch (e) { if (e==OutOfBounds) { refused+=1; } }
    r[111]=output;
    r[112]=src;
    int bufferOver = gpu_bind(p,r) catch (e) { if (e==OutOfBounds) { refused+=1; } }
    if (refused != 4) { fail GpuError; }
    r[112]=0;
    int b = try gpu_bind(p,r);
    try gpu_run(p,b,1,1,1);
    try gpu_read_request(output);
    try gpu_begin(GPU_SCREEN,0);
    try gpu_end();
}
void tick() {
    if (output!=0 && gpu_read_ints(output,0,got)==1) { print("capacity",got[0]); output=0; }
}
GAME
"$cb" build "$d"
CBANG_BUDGET=100000000 "$cb" "$d" --headless --ticks 120 --fps 240 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
grep -q 'capacity 141' "$d/log" || { cat "$d/log"; exit 1; }
