# Native graphics and compute

A game keeps its WGSL and its existing [graphics calls](LANGUAGE.md#the-floor).
The holder selects one graphics driver on startup. It installs the driver's
functions directly in the game's host table. All drivers support the same
canvas, draw calls, compute passes, readbacks, live swaps and recovery hooks.

| Platform | Default native graphics and compute | Additional compute |
| --- | --- | --- |
| macOS | Metal, with WGSL translated to Metal Shading Language | |
| Windows x64 | Vulkan, with WGSL translated to SPIR-V | |
| Linux with AMD or Intel | Vulkan, with WGSL translated to SPIR-V | |
| Linux with NVIDIA | Vulkan, with WGSL translated to SPIR-V | CUDA via the driver API, including checked WGSL translated to PTX |

Use `gpu_compute` and `gpu_run` for work whose results become draw inputs.
They operate on the same device buffers as graphics. A compute shader can
write an instance count for [`gpu_draw_counted`](LANGUAGE.md#the-floor).
The holder validates the maximum draw and clamps the count on the device.

CUDA has a separate queue and address space. It is useful for independent
jobs, for example building and sorting a list for the simulation. Getting
data from CUDA into a draw requires readback and upload. A game that only
uses the graphics calls will never create a CUDA context.

## Build and select a backend

Run `make` with a C compiler. The native drivers also need Rust 1.87 or
later and Cargo. The first build downloads the crates pinned in
`native-shader/Cargo.lock`. macOS needs the Apple developer tools.
Linux needs pkg-config, Vulkan 1.3 headers and loader, and GNU binutils.
SDL2 adds window support. On Linux and Windows the GPU must support
Vulkan 1.3, dynamic rendering, robust buffer access and a combined graphics
and compute queue. Direct X11, Wayland or Win32 presentation also needs a
separate presentation queue and a compatible surface. SDL can display
a copied frame otherwise.

For `make windows` on Linux, install the Vulkan headers (Ubuntu
`libvulkan-dev`) and run `rustup target add x86_64-pc-windows-gnu`.
Set `VULKAN_INCLUDE` if the `vulkan` and `vk_video` header directories are
outside `/usr/include`. The Windows build loads `vulkan-1.dll` from the
system directory at first use. The graphics driver supplies it. There is
no SDK to install on the player's PC or loader to ship with the game.
Without Vulkan, the compiler and pixel-buffer programs still work.
Windows uses mailbox presentation when available, then FIFO. Both avoid
tearing. The count of frames handed to the compositor can exceed the
monitor refresh rate. Screenshots work on Windows. MP4 recording requires
Media Foundation with H.264 and AAC encoders. CUDA is unavailable.

- `make NATIVE=1` requires the native build. By default, make detects
  its toolchain and Vulkan headers where applicable.
- `make NATIVE=0` builds without graphics or custom CUDA kernels. This
  build needs no Rust toolchain. Built-in CUDA operations on Linux can
  still use the NVIDIA driver.
- Each build links one graphics driver or the no-GPU stubs. The default
  `CBANG_GPU=auto` accepts either. Set `CBANG_GPU=native`, `metal` or
  `vulkan` to require that support at startup. Call `gpu_ok()` to check
  for a usable device.
- `CBANG_PRESENT=copy` requests the SDL presentation path.
  `CBANG_METAL_MATH=precise` requests precise math for Metal shaders.

## Reusing WGSL stages

Linux Vulkan builds keep successful validation results and translated stages
between launches. A background worker also stores the driver's pipeline
cache after startup preparation. On clean exit the holder saves changes
since then. Vulkan keeps this cache in `pipelines@1` (one file, up to 64 MiB plus a checksum).
The checksum covers the payload and the device and driver identity.
The driver gets a cache only if its Vulkan header matches the current
device too. CUDA kernels use their own compiler.

Windows checks and translates the WGSL afresh. Packaged applications
can keep one pipeline cache in `%LOCALAPPDATA%\<app>\cache\pipelines@1`.
Windows Data Protection binds the SHA-256 digest to the user and the
device key. The holder checks the digest and driver header before reuse. A missing
or incompatible file, or a driver that supplies no data, is a cache miss.
Windows currently skips disk reuse for development builds and when
either cache environment variable below has a nonempty value.

Metal builds use the original translator path by default. The adapter
is untested on macOS. To include it for testing, build with
`make METAL_STAGE_CACHE=1`. Runtime cache settings only affect backends
built with stage reuse.

The default directory is `$XDG_CACHE_HOME/cbang/stages`, or
`$HOME/.cache/cbang/stages`. Setting `CBANG_CACHE=DIR` puts the stages
in `DIR/stages` alongside the C compiler cache. `CBANG_CACHE=off` disables
both. `CBANG_STAGE_CACHE` overrides this choice for graphics alone.
Set it to an absolute directory dedicated to stages, or to `off` to
always check and translate from scratch.

Keep the directory private. Entries contain translated code and resource
layouts. The original WGSL and its file name are omitted, but generated
code may still reveal implementation details. The holder skips reuse for
paths through the program directory, symlinks, unsafe ancestors or a
directory accessible to another user, and `cbang gpu DIR` says which one
was in the way. A group may write to an ancestor: it can move the private
directory away but not put another one in its place. Like the compiler
cache, it trusts native processes running as the same user. The checksums
detect damage and misplaced records. They do not authenticate the writer.

The key includes a SHA-256 digest covering all the WGSL passed to the
translator, including assembled sources, selected entry points and patched
constants. Validation and each target stage have distinct keys. The keys
also cover the C! version, linked translator archive, host interface and
graphics code, backend, device, driver and device features. Vulkan keys
include the vendor and device IDs, API and driver versions, and the device,
driver and pipeline cache UUIDs. Metal keys include the OS build and math
policy. Reuse is disabled if neither
`sha256sum` nor `shasum` could identify the build at link time.

The optional Metal adapter uses CommonCrypto for SHA-256. A Linux build with
OpenSSL 3 headers can load `libcrypto.so.3` when it opens the cache.
The built-in SHA-256 works without either and uses the same records.

An absent, damaged or incompatible entry goes through the normal checker
or translator. Reads need no lock. A writer skips publication when another
writer is busy and publishes complete files by atomic rename. At most
512 records of up to 1 MiB each plus small headers and one pending write
are kept. When a key's candidate slots fill, the oldest of them is replaced.
Deleting the cache is safe. The next launch rebuilds what it uses.

## Radeon RX 5000 (Navi 1x) on Linux

C! creates its Vulkan instance with `RADV_DEBUG=nongg` on these cards. With
NGG, Mesa's RADV can leave the geometry engine stuck: `ring gfx_0.0.0 timeout`,
`Ring gfx_0.0.0 reset failed`, then a full reset that loses the desktop or takes
the machine down. It happened to AnyCraft on an RX 5700 four times from Dec 17,
2026 to Jan 1, 2027 (Mesa 26.0.5), the last time after 23 hours of play; others
report the same on Mesa 26.3.1. The Dec 22 register dump shows the geometry
front end busy with the pixel side idle. That the option ends the hangs is
likely, not proved. `CBANG_NGG=1` keeps NGG, and an `ngg` option already in
`RADV_DEBUG` is left alone.

## Measure

Floor level 20 adds three infallible queries.

| Call | Result |
| --- | --- |
| `gpu_backend()` | `GPU_METAL`, `GPU_VULKAN` or zero for a build without graphics |
| `gpu_vendor()` | PCI vendor such as `GPU_APPLE`, `GPU_AMD`, `GPU_INTEL` or `GPU_NVIDIA`. Zero for an unknown vendor |
| `gpu_frame_us()` | GPU elapsed microseconds for the most recent completed screen frame. Zero until timing is available |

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

### Check Vulkan on Windows and Linux

Run `python3 tests/windows/gpu.py ./cbang` on Linux. To test a packaged
Windows program without a compiler on the destination PC, prepare it on
Linux from the repository root.

```sh
make
make windows
make windows WIN_APP=tests/windows/app.c WIN_EXE=build/windows/fixture.exe
mkdir -p build/windows/gpu
cp -R tests/windows/gpu/changeable build/windows/gpu/
./cbang build-windows build/windows/gpu
cp build/windows/fixture.exe build/windows/gpu/
```

Take `tests/windows/gpu.py` and the `gpu` directory, `cbang.exe` and
`SDL2.dll` from `build/windows` to Windows. From their common
directory run `python gpu.py cbang.exe --bundle gpu --direct`.
Alternatively, from Linux with Wine use
`python3 tests/windows/gpu.py build/windows/cbang.exe --bundle build/windows/gpu --wine wine64`.

The test starts a private copy, checks compute readback and every pixel of
two canvas sizes, then reports the frame hashes and GPU timestamp samples
after warm-up. Use `--direct` on a GPU with two queues to require fresh
presentations of both pictures. Omit it for a single queue. Use
`--headless` for a comparison without the window system. Divide `totalUs`
by `timed` for mean GPU time in microseconds when timestamps are available.
The test steps frames one at a time and waits for completion. Measure
real play separately with `cbang perf` and `cbang gpu`.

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
