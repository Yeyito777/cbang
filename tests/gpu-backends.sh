#!/bin/sh
# Exercise automatic selection and every built driver through the same floor.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-api.XXXXXXXX")
pid=
cleanup() {
    "$cb" quit "$d" >/dev/null 2>&1 || :
    if [ -n "$pid" ]; then wait "$pid" || :; fi
    rm -rf "$d"
}
trap cleanup EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int output;
int result[5];
bool reported;
void launch() {
    print("backend", gpu_backend(), gpu_vendor());
    if (gpu_backend() == 0) {
        if (gpu_ok()) { fail GpuError; }
        int missing = gpu_buffer(4,GPU_STORAGE) catch (e) {
            if (e == NoGpu) { print("no device"); return; }
        }
        fail GpuError;
    }
    if (!gpu_ok()) { print("no device"); return; }
    int sh = try gpu_shader("@group(0) @binding(0) var<storage,read_write> a:array<u32>; @compute @workgroup_size(8) fn cs_main(@builtin(global_invocation_id) id:vec3u) { let i = id.x; if (i < arrayLength(&a)) { a[i] = a[i]*3u+i; } }");
    int p = try gpu_compute(sh);
    output = try gpu_buffer(20,GPU_STORAGE);
    int input[] = { 1, 4, 9, 16, 25 };
    try gpu_write_ints(output,0,input);
    int r[] = { output };
    int b = try gpu_bind(p,r);
    try gpu_run(p,b,1,1,1);
    try gpu_read_request(output);
    try gpu_free(b); try gpu_free(p); try gpu_free(sh);
}
void init() { try launch(); }
bool cbang_restore() {
    int old = output;
    try launch();
    if (old == 0 || old == output) { fail BadHandle; }
    return true;
}
void tick() {
    if (!gpu_ok()) { return; }
    if (!gpu_busy()) {
        try gpu_begin(GPU_SCREEN, 0x334455);
        try gpu_end();
    }
    if (!reported && gpu_frame_us() > 0) {
        print("timed", gpu_frame_us());
        reported = true;
    }
    if (output == 0) { return; }
    if (gpu_read_ints(output,0,result) == 5) {
        print("words",result[0],result[1],result[2],result[3],result[4]);
        try gpu_free(output);
        output=0;
    }
}
GAME
"$cb" build "$d"
if CBANG_GPU=invalid "$cb" "$d" --headless --ticks 1 >"$d/log" 2>&1; then echo "unexpected backend accepted"; exit 1; fi
grep -q "backend 'invalid' is unavailable" "$d/log"
for b in auto native metal vulkan; do
    if ! CBANG_GPU=$b "$cb" "$d" --headless --ticks 32 --fps 120 >"$d/log" 2>&1; then
        if [ "$b" != auto ] && grep -q "backend '$b' is unavailable" "$d/log"; then continue; fi
        cat "$d/log"; exit 1
    fi
    case "$b" in
        auto) expected='[023]';;
        native) expected='[23]';;
        metal) expected=2;;
        vulkan) expected=3;;
    esac
    grep -q "backend $expected " "$d/log" || { cat "$d/log"; exit 1; }
    if grep -q 'no device' "$d/log"; then echo "$b unavailable on this host"; continue; fi
    grep -q 'words 3 13 29 51 79' "$d/log" || { cat "$d/log"; exit 1; }
    if grep -q 'timed ' "$d/log"; then
        echo "$b GPU frame timestamps available"
    fi
    echo "$b compute readback passed"

    # Resume with the first read still outstanding. The new holder must
    # bind the same driver that advanced the old handle generations.
    case "$b" in metal|vulkan) ;; *) continue ;; esac
    CBANG_GPU=$b "$cb" "$d" --headless --paused --fps 120 >"$d/log" 2>&1 &
    pid=$!
    i=0
    until "$cb" status "$d" >/dev/null 2>&1; do
        i=$((i+1))
        if [ "$i" -gt 500 ] || ! kill -0 "$pid"; then cat "$d/log"; exit 1; fi
        sleep .02
    done
    CBANG_GPU=$b "$cb" upgrade "$d" || { cat "$d"/binary/upgrade-*; exit 1; }
    wait "$pid"
    pid=
    "$cb" step "$d" 5
    "$cb" gpu "$d" | grep -q "graphics backend: $b"
    "$cb" quit "$d"
    grep -q 'words 3 13 29 51 79' "$d"/binary/upgrade-* || { cat "$d"/binary/upgrade-*; exit 1; }
    echo "$b upgrade readback passed"
done
