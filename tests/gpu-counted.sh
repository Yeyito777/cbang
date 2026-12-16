#!/bin/sh
# Check the rendered result, including writes made after recording a draw.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-counted.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int output;
int pixels[8];
int refused;
bool again;
void init() {
    if (gpu_backend() == 0) {
        gpu_draw_counted(0,0,0,0,0,3,1,0,0) catch (e) {
            if (e == NoGpu) { print("counted unsupported"); return; }
        }
        fail GpuError;
    }
    if (!gpu_ok()) { print("counted unavailable"); return; }
    byte flag[1];
    int n = file_read("again",flag) catch (e) {}
    again = n == 1;
    int sh = try gpu_shader("@vertex fn vs_main(@location(0) p:vec2f, @location(1) x:f32) -> @builtin(position) vec4f { return vec4f((p.x+x)*0.25-1.0,p.y,0.5,1.0); } @fragment fn fs_main() -> @location(0) vec4f { return vec4f(1.0); }");
    int options[] = { GPU_ATTRS, 2, GPU_INSTANCE_ATTRS, 1 };
    int p = try gpu_pipeline_with(sh,options);
    float quad[] = { 0.0,0.0, 0.0,-1.0, 1.0,-1.0, 0.0,1.0, 1.0,-1.0, 1.0,1.0, 0.0,1.0 };
    int v = try gpu_buffer(56,GPU_VERTEX);
    try gpu_write_floats(v,0,quad);
    float left[] = { 0.0,1.0,2.0,7.0 };
    float right[] = { 4.0,5.0,6.0,7.0 };
    int a = try gpu_buffer(16,GPU_VERTEX);
    int b = try gpu_buffer(16,GPU_VERTEX);
    try gpu_write_floats(a,0,left);
    try gpu_write_floats(b,0,right);
    int t = try gpu_texture(8,1,GPU_NEAREST);
    int counts = try gpu_buffer(12,GPU_STORAGE);
    int other = try gpu_buffer(4,GPU_STORAGE);
    int stale = try gpu_buffer(4,GPU_STORAGE);
    try gpu_free(stale);
    int cs = try gpu_shader("@group(0) @binding(0) var<storage,read_write> c:u32; @compute @workgroup_size(1) fn cs_main() { c = 0xffffffffu; }");
    int cp = try gpu_compute(cs);
    int sources[] = { other };
    int cb = try gpu_bind(cp,sources);
    try gpu_run(cp,cb,1,1,1);
    int initial[] = { 4,4,4 };
    try gpu_write_ints(counts,0,initial);
    gpu_draw_counted(p,0,v,a,1,6,4,counts,0) catch (e) { if (e == Busy) { refused += 1; } }
    try gpu_begin(t,0);
    gpu_draw_counted(p,0,v,a,1,6,4,stale,0) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,4,v,0) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,4,counts,2) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,4,counts,12) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,0,counts,0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,5,counts,0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,2,6,4,counts,0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,4,counts,-4) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw_counted(p,0,v,a,1,6,4,counts,2147483644) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    try gpu_draw_counted(p,0,v,a,1,6,4,counts,4);
    for (int i = 1; i < 127; i += 1) { try gpu_draw_counted(p,0,v,a,1,6,4,counts,0); }
    // The last record must also be clamped, including on devices with several workgroups.
    try gpu_draw_counted(p,0,v,b,1,6,3,other,0);
    gpu_draw_counted(p,0,v,a,1,6,4,counts,0) catch (e) { if (e == TooMany) { refused += 1; } }
    // Empty draws are still validated but do not need a private slot.
    try gpu_draw_counted(p,0,v,a,1,0,4,counts,4);
    try gpu_scissor(0,0,0,1);
    try gpu_draw_counted(p,0,v,a,1,6,4,counts,4);
    gpu_draw_counted(p,0,v,a,1,6,4,counts,12) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_free(counts) catch (e) { if (e == Busy) { refused += 1; } }
    int late[] = { 0,2,1 };
    try gpu_write_ints(counts,0,late);
    try gpu_end();
    try gpu_free(cb);
    try gpu_free(other);
    // Reuse slot zero in the same submission and draw column three.
    float middle[] = { 3.0 };
    int m = try gpu_buffer(4,GPU_VERTEX);
    try gpu_write_floats(m,0,middle);
    try gpu_resume(t);
    try gpu_draw_counted(p,0,v,m,1,6,1,counts,8);
    try gpu_end();
    try gpu_free(counts);
    output = try gpu_buffer(32,GPU_STORAGE);
    int readShader = try gpu_shader("@group(0) @binding(0) var t:texture_2d<f32>; @group(0) @binding(1) var<storage,read_write> dst:array<u32,8>; @compute @workgroup_size(8) fn cs_main(@builtin(global_invocation_id) id:vec3u) { dst[id.x] = u32(textureLoad(t,vec2i(i32(id.x),0),0).r); }");
    int readPipe = try gpu_compute(readShader);
    int resources[] = { GPU_NO_SAMPLER,t,output };
    int readSet = try gpu_bind(readPipe,resources);
    try gpu_run(readPipe,readSet,1,1,1);
    try gpu_read_request(output);
}
void tick() {
    if (output == 0) { return; }
    if (gpu_read_ints(output,0,pixels) != 8) { return; }
    output = 0;
    print("counted",refused,pixels[0],pixels[1],pixels[2],pixels[3],pixels[4],pixels[5],pixels[6],pixels[7]);
    if (!again) {
        byte flag[1];
        try file_write("again",flag,1);
        restart();
    }
}
GAME
"$cb" build "$d"
"$cb" "$d" --headless --ticks 32 --fps 60 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if ! grep -q 'counted [0-9]' "$d/log" && grep -Eq 'counted (unsupported|unavailable)' "$d/log"; then
    cat "$d/log"
    exit 0
fi
if [ "$(grep -c 'counted 13 1 1 0 1 1 1 1 0' "$d/log")" -ne 2 ]; then cat "$d/log"; exit 1; fi
echo "counted draws and restart passed"
