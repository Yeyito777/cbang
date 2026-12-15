#!/bin/sh
# Run from the repo root. No CUDA SDK or device required.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-cuda.XXXXXX")
pid=
cleanup() {
    "$cb" quit "$d" >/dev/null 2>&1 || :
    if [ -n "$pid" ]; then wait "$pid" || :; fi
    rm -rf "$d"
}
trap cleanup EXIT
cc=${CBANG_CC:-${CC:-cc}}
$cc -std=gnu11 -O1 -g -Isrc src/gpu_cuda.c tests/cuda.c -o "$d/contract" -lm -ldl -lpthread
contract=$("$d/contract")
echo "$contract"
if [ "$(uname -s)" = Linux ]; then
    $cc -std=gnu11 -O1 -g -fPIC -shared tests/cuda_mock.c -o "$d/libcuda.so.1" -lm
    mock_path="$d${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    LD_LIBRARY_PATH="$mock_path" CB_CUDA_TEST_ABSENT=1 "$d/contract"
    LD_LIBRARY_PATH="$mock_path" "$d/contract" mock
    # Exercise the Cbang program on hardware when present.
    if [ "$contract" != "CUDA hardware passed" ]; then export LD_LIBRARY_PATH="$mock_path"; fi
fi

# Frustum culling followed by a stable list of visible object IDs. The
# third sphere touches the right clipping plane and must remain visible.
mkdir "$d/changeable"
cat > "$d/changeable/main.cbang" <<'GAME'
float spheres[16]; float planes[24]; int ids[4]; int visible[5];
int output; int passed; int restored;

// Dispatch one partial final workgroup with two outputs. Element 257
// lies outside the dispatch and must retain its prior zero.
int programmed; int refused; int resultA; int resultB;
int bindings[3]; float data[258]; float first[258]; float second[258];
void custom() {
    int k = cuda_kernel("@group(0) @binding(0) var<storage,read> input:array<f32>; @group(0) @binding(1) var<storage,read_write> a:array<f32>; @group(0) @binding(2) var<storage,read_write> b:array<f32>; @compute @workgroup_size(256) fn cs_main(@builtin(global_invocation_id) id:vec3u) { a[id.x]=input[id.x]*input[id.x]+3.0; b[id.x]=input[id.x]-2.0; }") catch (e) {
        if (e == NoGpu) { programmed = -1; return; }
        fail GpuError;
    }
    int invalid = cuda_kernel("@compute @workgroup_size(256) fn cs_main(@builtin(global_invocation_id) id:vec3u) { loop {} }") catch (e) {
        if (e == GpuError) { refused += 1; }
    }
    int source = try cuda_buffer(1032);
    resultA = try cuda_buffer(1032);
    resultB = try cuda_buffer(1032);
    bindings[0] = source; bindings[1] = resultA; bindings[2] = resultA;
    cuda_dispatch(k, bindings, 257) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    bindings[2] = resultB;
    cuda_dispatch(k, bindings, 259) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    cuda_dispatch(k, ids, 257) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    cuda_dispatch(source, bindings, 257) catch (e) { if (e == BadHandle) { refused += 1; } }
    bindings[0] = k;
    cuda_dispatch(k, bindings, 257) catch (e) { if (e == BadHandle) { refused += 1; } }
    bindings[0] = source;
    data[0] = -3.0; data[256] = 5.0;
    try cuda_write_floats(source, 0, data);
    try cuda_dispatch(k, bindings, 257);
    try cuda_free(k);
    cuda_dispatch(k, bindings, 257) catch (e) { if (e == BadHandle) { refused += 1; } }
    try cuda_free(source);
    try cuda_read_request(resultA);
    try cuda_read_request(resultB);
    programmed = 1;
}

void cull() {
    int bounds = try cuda_buffer(64);
    int camera = try cuda_buffer(96);
    int objects = try cuda_buffer(16);
    int flags = try cuda_buffer(16);
    output = try cuda_buffer(20);
    try cuda_write_floats(bounds, 0, spheres);
    try cuda_write_floats(camera, 0, planes);
    try cuda_write_ints(objects, 0, ids);
    try cuda_run(CUDA_FRUSTUM_F32, flags, bounds, camera, 4);
    try cuda_run(CUDA_COMPACT_U32, output, objects, flags, 4);
    try cuda_read_request(output);
    try cuda_free(bounds); try cuda_free(camera);
    try cuda_free(objects); try cuda_free(flags);
}

void init() {
    if (!cuda_ok()) {
        int missing = cuda_buffer(4) catch (e) { if (e == NoGpu) { passed = -1; } }
        return;
    }
    planes[0] = 1.0; planes[4] = -1.0;
    planes[9] = 1.0; planes[13] = -1.0;
    planes[18] = 1.0; planes[22] = -1.0;
    planes[3] = 1.0; planes[7] = 1.0; planes[11] = 1.0;
    planes[15] = 1.0; planes[19] = 1.0; planes[23] = 1.0;
    spheres[3] = 0.125;
    spheres[5] = -4.0; spheres[7] = 0.5;
    spheres[8] = 1.25; spheres[11] = 0.25;
    spheres[14] = 2.0; spheres[15] = 0.1;
    ids[0] = 17; ids[1] = 31; ids[2] = 23; ids[3] = 91;
    try cull();
    try custom();
}

bool cbang_restore() {
    int stale = output;
    passed = 0; refused = 0; programmed = 0;
    try cull();
    try custom();
    cuda_free(stale) catch (e) { if (e == BadHandle) { restored = 1; } }
    return restored == 1;
}

void tick() {
    if (passed != 0 || cuda_busy()) { return; }
    if (programmed == 1) {
        if (refused != 7 || cuda_read_floats(resultA, 0, first) != 258 || cuda_read_floats(resultB, 0, second) != 258) { return; }
        if (first[0] != 12.0 || first[256] != 28.0 || first[257] != 0.0) { return; }
        if (second[0] != -5.0 || second[256] != 3.0 || second[257] != 0.0) { return; }
    }
    if (cuda_read_ints(output, 0, visible) == 5 && visible[0] == 2 && visible[1] == 17 && visible[2] == 23) {
        passed = 1;
    }
}
GAME
"$cb" check "$d"
"$cb" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
i=0
until "$cb" status "$d" >/dev/null 2>&1; do
    i=$((i+1))
    if [ "$i" -ge 500 ] || ! kill -0 "$pid"; then cat "$d/log"; exit 1; fi
    sleep .02
done
check_result() {
    i=0
    until "$cb" dump "$d" | grep -q "passed = $1"; do
        "$cb" step "$d" 1 >/dev/null
        i=$((i+1))
        if [ "$i" -ge 100 ]; then cat "$d/log"; "$cb" errors "$d"; "$cb" dump "$d"; exit 1; fi
    done
    "$cb" errors "$d" | grep -q "no uncaught"
}
if [ "$(uname -s)" = Linux ]; then
    check_result 1
    if nm "$cb" 2>/dev/null | grep -q ' cb_shader_ptx$'; then
        "$cb" dump "$d" | grep -q "programmed = 1"
        echo "CUDA WGSL dispatch passed"
    fi
    "$cb" upgrade "$d"
    wait "$pid"
    pid=
    "$cb" dump "$d" | grep -q "restored = 1"
    check_result 1
else
    check_result -1
fi
echo 'cuda passed'
