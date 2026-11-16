# cbang

Two different jobs happen in this repo. Know which one you are doing.

**Changing a running game** (anything under `examples/` or another program
directory, while someone plays it): read [LIVE.md](LIVE.md) first, then
[LANGUAGE.md](LANGUAGE.md) as needed. Edit, `cbang apply`, read the verdict.
Do not test first and do not stop the game.

**Changing cbang itself** (`src/`, `tests/`):

Read [DESIGN.md](DESIGN.md) before proposing or making changes: it holds the
goals, the rules, and the ideas already rejected. [LANGUAGE.md](LANGUAGE.md)
describes the language as implemented; keep it in step with the compiler.

- Build with `make`; run `make test` before finishing any change, and
  `make test-sanitize` after touching the emitter, the runtime or the holder.
- A game may be running from `./cbang` while you work. `make` moves the new
  binary into place whole and `make test-sanitize` builds its own copy, so
  neither disturbs it; never `make clean` or delete `binary/` directories
  while one runs. To try a build without installing it:
  `make BIN=build/cbang-dev && CBANG=$PWD/build/cbang-dev sh tests/run.sh`.
- A new floor function: add it to the end of `CbHost` in `src/rt.h` (never in
  the middle, never reorder), give its entry in the `builtins` table of
  `src/check.c` the next floor level, and raise `CB_FLOOR_LEVEL` in
  `src/cbang.h` to match. `CB_ABI` changes only when generated code and the
  holder can no longer work together at all.
- On macOS, processes started by an agent run at background priority with
  coarse timers. Launch anything timing-sensitive through `fg-run` (an
  Exocortex helper tool) or the numbers from `cbang perf` mean nothing.
- `tests/mac/axprobe.c` measures how fast a running game answers the OS's
  accessibility requests; run it after touching the window loop.
- `tests/mac/window.sh` runs games in real windows and checks that frames
  reach them, and that hiding a window does not slow the game. Run it after
  touching the window loop or how frames are shown. `cbang window DIR
  hide|show` is the command it uses.
- The game thread must never wait on the display, directly or through a lock
  another thread holds while waiting. DESIGN.md, "Threads in the holder".
- The compiler passes are `src/lex.c`, `parse.c`, `check.c`, `emit.c`;
  `effects.c` is the read/write analysis behind `parallel`;
  `src/rt.h` is the ABI shared with generated code; `src/holder.c` owns a
  running program's memory and performs swaps; `src/floor.c`, `src/gpu.c` and `src/net.c` are the devices.
- In `src/gpu.c`, some wgpu-native calls abort the process on error instead
  of reporting it: `wgpuQueueSubmit`, `wgpuDevicePopErrorScope` on an empty
  stack, `wgpuSurfaceConfigure`, `wgpuSurfaceGetCurrentTexture`,
  `wgpuBufferGetConstMappedRange`, and any call given a NULL object. Keep to
  the rules in DESIGN.md ("GPU"): never call a `Destroy` function, hand work
  over only through `hand_over()` after a clean scope, open scopes only with
  `scope_begin` / `scope_push`. Before using a wgpu-native call that is new to
  this file, read its body in wgpu-native's `src/lib.rs` for `panic!`,
  `expect` and `handle_error_fatal`.
- Generated C must never rely on C undefined behaviour.
