#!/bin/sh
# gpu_begin_over with { GPU_SCREEN }: the screen begun over the depth an earlier pass left, then a pipeline that has no
# depth in the same pass, and the pass gone on with after it was ended. The picture is a frame's own: nothing of the one
# before comes through.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-screen.XXXXXXXX")
trap '"$cb" quit "$d" >/dev/null 2>&1 || true; rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int slab; int flat; int pic; int deep; int verts; int frames; int none; int wrong;
void quad(float[] v, int at, float x0, float x1, float z, float r, float g) {
    float xs[] = { x0, x1, x0, x1, x1, x0 }; float ys[] = { 1.0, 1.0, -1.0, 1.0, -1.0, -1.0 };
    for (int i = 0; i < 6; i++) {
        int k = at + i * 6;
        try v[k] = try xs[i]; try v[k+1] = try ys[i]; try v[k+2] = z; try v[k+3] = r; try v[k+4] = g; try v[k+5] = 0.0;
    }
}
void init() {
    if (!gpu_ok()) { none = 1; return; }
    int s = try gpu_shader("struct V { @builtin(position) p: vec4f, @location(0) c: vec3f } @vertex fn vs_main(@location(0) p: vec3f, @location(1) c: vec3f) -> V { return V(vec4f(p, 1.0), c); } @fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.c, 1.0); }");
    int o[] = { GPU_ATTRS, 3, 3, GPU_DEPTH_TEST, GPU_DEPTH_LESS };
    slab = try gpu_pipeline_with(s, o);
    int q[] = { GPU_ATTRS, 3, 3 };
    flat = try gpu_pipeline_with(s, q);
    try gpu_resize(64, 64);
    pic = try gpu_texture_with(64, 64, GPU_RGBA8, 0); deep = try gpu_texture_with(64, 64, GPU_DEPTH, 0);
    float v[108];
    try quad(v, 0, -1.0, 0.0, 0.2, 1.0, 0.0);       // near, the left half: only its depth is on the screen
    try quad(v, 36, -0.5, 0.5, 0.8, 0.0, 1.0);      // behind it, green
    try quad(v, 72, 0.75, 1.0, 0.9, 1.0, 1.0);      // yellow, without depth
    verts = try gpu_buffer(432, GPU_VERTEX); try gpu_write_floats(verts, 0, v);
    int two[] = { GPU_SCREEN, pic };
    gpu_begin_over(two, deep, 0) catch (e) { if (e == OutOfBounds) { wrong += 1; } }
    int one[] = { GPU_SCREEN };
    gpu_begin_targets(one, deep, 0) catch (e) { if (e == OutOfBounds) { wrong += 1; } }
}
void tick() {
    if (none == 1 || gpu_busy()) { return; }
    try gpu_begin_depth(pic, deep, 0);
    try gpu_draw(slab, 0, verts, 0, 6);
    try gpu_end();
    int glass[] = { GPU_SCREEN };
    try gpu_begin_over(glass, deep, frames % 2 == 0 ? 0xFF0000FF : 0xFFFF0000);
    try gpu_draw(slab, 0, verts, 6, 6);
    if (frames % 3 == 0) { try gpu_end(); try gpu_resume_depth(GPU_SCREEN, deep); }
    try gpu_forget(deep);
    try gpu_draw(flat, 0, verts, 12, 6);
    try gpu_end();
    frames += 1;
}
GAME
"$cb" "$d" --headless --paused >"$d/log" 2>&1 &
i=0; while ! "$cb" status "$d" >/dev/null 2>&1; do i=$((i+1)); [ $i -lt 100 ] || { cat "$d/log"; exit 1; }; sleep 0.1; done
pixels() { "$cb" shot "$d" "$d/s.ppm" >/dev/null; python3 - "$d/s.ppm" <<'P'
import sys
b=open(sys.argv[1],'rb').read(); px=b[-64*64*3:]
print(*['%d,%d,%d'%tuple(px[(32*64+x)*3:(32*64+x)*3+3]) for x in (4,24,40,52,62)])
P
}
"$cb" step "$d" 1 >/dev/null
if "$cb" dump "$d" | grep -q "none = 1"; then echo "gpu-screen-over: no GPU here, skipped"; exit 0; fi
for n in 1 2 3 4 5 6 7; do
    if [ $((n % 2)) = 1 ]; then back=0,0,255; else back=255,0,0; fi
    got=$(pixels); want="$back $back 0,255,0 $back 255,255,0"
    [ "$got" = "$want" ] || { echo "gpu-screen-over: frame $n is $got, not $want"; "$cb" errors "$d"; exit 1; }
    "$cb" step "$d" 1 >/dev/null
done
"$cb" dump "$d" | grep -q "wrong = 2" || { echo "gpu-screen-over: a screen among several targets was let through"; exit 1; }
"$cb" errors "$d" | grep -q "no uncaught Errors" || { "$cb" errors "$d"; exit 1; }
echo "gpu-screen-over: the screen over an old depth passed"
