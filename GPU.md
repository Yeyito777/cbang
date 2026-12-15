# Native graphics and compute

A game keeps its WGSL and its existing [graphics calls](LANGUAGE.md#the-floor).
The holder selects one graphics driver on startup. It installs the driver's
functions directly in the game's host table. All drivers support the same
canvas, draw calls, compute passes, readbacks, live swaps and recovery hooks.

| Platform | Default native graphics and compute | Additional compute |
| --- | --- | --- |
| macOS | Metal, with WGSL translated to Metal Shading Language | |
| Linux with AMD or Intel | Vulkan, with WGSL translated to SPIR-V | |
| Linux with NVIDIA | Vulkan, with WGSL translated to SPIR-V | CUDA via the driver API, including checked WGSL translated to PTX |

Use `gpu_compute` and `gpu_run` for work whose results become draw inputs.
They operate on the same device buffers as graphics. CUDA has a separate
queue and address space. It is useful for independent jobs, for example
building and sorting a list for the simulation. Getting data from CUDA into
a draw requires readback and upload. A game that only uses the graphics
calls will never create a CUDA context.

## Build and select a backend

Run `make` with a C compiler. The native drivers also need Rust 1.87 or
later and Cargo. The first build downloads the crates pinned in
`native-shader/Cargo.lock`. macOS needs the Apple developer tools.
Linux needs pkg-config, Vulkan 1.3 headers and loader, and GNU binutils.
SDL2 adds window support. The Linux driver requires dynamic rendering,
robust buffer access and a combined graphics and compute queue.
Direct X11 or Wayland presentation also needs a separate presentation
queue and compatible surface. SDL can display a copied frame otherwise.

- `make NATIVE=1` requires the native build. By default, make detects
  its toolchain and Vulkan headers where applicable.
- `make deps` fetches the optional WebGPU library. Run `make` again
  to link it alongside the native driver. `make NATIVE=0` skips native
  graphics and the custom CUDA translator.
- `CBANG_GPU=auto` selects native graphics when built, otherwise WebGPU
  when built. It selects by build capabilities, so call `gpu_ok()` to test
  the device. An explicit unavailable build choice fails at startup.
- `CBANG_GPU=native`, `metal`, `vulkan`, `webgpu` or `wgpu` pins a driver.
  A running holder keeps its driver across game code swaps.
- `CBANG_PRESENT=copy` requests the SDL presentation path.
  `CBANG_METAL_MATH=precise` requests precise math for Metal shaders.

For example, compare a fixed scene in two otherwise identical launches.

```sh
CBANG_GPU=native ./cbang examples/galaxy --fps 120
CBANG_GPU=webgpu ./cbang examples/galaxy --fps 120
```

## Measure

Floor level 20 adds three infallible queries.

| Call | Result |
| --- | --- |
| `gpu_backend()` | `GPU_METAL`, `GPU_VULKAN`, `GPU_WEBGPU` or zero for a build without graphics |
| `gpu_vendor()` | PCI vendor such as `GPU_APPLE`, `GPU_AMD`, `GPU_INTEL` or `GPU_NVIDIA`. Zero for an unknown vendor or WebGPU |
| `gpu_frame_us()` | GPU elapsed microseconds for the most recent completed screen frame. Zero until timing is available, including on WebGPU |

Timing queries never wait. Metal measures the interval across overlapping
command buffers. Vulkan reads timestamp pairs after the submission fence
signals. The separate window presentation pass is outside the interval.
Samples can repeat. Smooth the measurements and check actual frame
refusals when deciding whether to reduce work.

Use `cbang gpu DIR` to check the backend, frames drawn and, where available,
frames shown. Compare two counts over elapsed wall time. `cbang perf DIR`
reports CPU timings. A tick can skip a draw, for example when `gpu_busy()`
is true. A headless benchmark can opt into real elapsed work budgets with
`CBANG_PROFILE_CLOCK=1`. This changes `tick_us()` while preserving virtual
`time_ms()`. Headless tests normally get zero from `tick_us()`.

## CUDA in C!

The Linux driver loads `libcuda.so.1` on first use. No CUDA SDK is needed
to build or run the floor. The initial probe creates a context and reserves
about 145 MiB of device storage and 16 MiB of pinned staging memory.
Probe during setup. Creating a custom kernel also compiles synchronously.
Subsequent launches and transfers go through a bounded worker queue.

| Call | Behavior |
| --- | --- |
| `cuda_ok()` | Probe the device once and report availability |
| `cuda_busy()` | Report outstanding commands |
| `cuda_message(dst)` | Copy the latest diagnostic to a byte slice and return its length in bytes copied |
| `cuda_buffer(bytes)` | Allocate a zeroed buffer with a positive size divisible by four |
| `cuda_free(handle)` | Retire a buffer or kernel after earlier commands |
| `cuda_write_ints(b, offset, src)`, `cuda_write_floats(b, offset, src)` | Queue an upload copied from the slice |
| `cuda_run(op, dst, src, aux, count)` | Queue a built-in operation over a positive element count |
| `cuda_kernel(wgsl)` | Validate and compile a checked compute shader and return a handle |
| `cuda_dispatch(kernel, buffers, count)` | Queue one invocation per element, with an integer slice of handles in binding order |
| `cuda_read_request(b)` | Queue a snapshot of a buffer |
| `cuda_read_ints(b, offset, dst)`, `cuda_read_floats(b, offset, dst)` | Copy the latest completed snapshot, returning the number of elements copied or zero when unavailable |

Offsets are byte offsets aligned to four. The limits are 16 MiB per
buffer, 128 MiB total, 256 buffers and 64 kernels. Keep CUDA handles in
their own variables. They are distinct from graphics handles. Recreate
device resources in `cbang_restore` after a holder upgrade. The status,
diagnostic and snapshot-copy calls are infallible. Other calls use
`try` or `catch`. A full queue or a second pending request can return
`Busy`. Retry the refused operation on a later tick. Handle `NoGpu`,
`BadHandle`, `GpuError`, `OutOfBounds` and `OutOfMemory` as for graphics.

| Operation | Inputs | Output |
| --- | --- | --- |
| `CUDA_ADD_I32`, `CUDA_MUL_I32` | Two integer arrays | Pairwise sum or product |
| `CUDA_ADD_F32`, `CUDA_MUL_F32` | Two float arrays | Pairwise sum or product |
| `CUDA_SCAN_U32` | Unsigned values, aux zero | Exclusive prefix sum |
| `CUDA_SORT_U32` | Unsigned values, aux zero | Ascending values |
| `CUDA_COMPACT_U32` | Values and nonzero selection flags | Count then selected values in order. Reserve count + 1 words |
| `CUDA_FRUSTUM_F32` | Spheres (x, y, z, radius) and six inward normalized planes (x, y, z, offset) | One visibility flag per sphere |

The built-in destination must differ from both inputs. The [custom kernel
contract](native-shader/CUDA.md) specifies the supported WGSL operations,
binding layout and bounds behavior. For example, the following program
squares three values. The queued work retains the input and kernel.

```
int outBuf;
float answer[3];
void init() {
    if (!cuda_ok()) { print("CUDA unavailable"); return; }
    int k = try cuda_kernel("@group(0) @binding(0) var<storage,read> a:array<f32>; @group(0) @binding(1) var<storage,read_write> b:array<f32>; @compute @workgroup_size(256) fn cs_main(@builtin(global_invocation_id) id:vec3u) { b[id.x] = a[id.x] * a[id.x]; }");
    int src = try cuda_buffer(12);
    outBuf = try cuda_buffer(12);
    float numbers[] = { 2.0, 3.0, 4.0 };
    int buffers[] = { src, outBuf };
    try cuda_write_floats(src, 0, numbers);
    try cuda_dispatch(k, buffers, 3);
    try cuda_free(k);
    try cuda_free(src);
    try cuda_read_request(outBuf);
}
void tick() {
    if (outBuf == 0 || cuda_read_floats(outBuf, 0, answer) != 3) { return; }
    print(answer[0], answer[1], answer[2]);
    try cuda_free(outBuf);
    outBuf = 0;
}
```

See [tests/cuda.sh](tests/cuda.sh) for frustum culling, compaction, a
partial final workgroup, two outputs and holder replacement. It runs on
an NVIDIA device when available and exercises a test driver on Linux
otherwise. The test driver checks the interface and the fixture kernels.
It cannot establish device performance.
