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
- In `src/emit.c`, write a global, a pool's or depth counter's number, or a
  line only through its helper (`global_at`, `pool_of`, `vec_of`, `depth_of`,
  `raised`): a light build has a name there. What a function's C names at file
  scope needs a `decl`. `tests/light.sh` says when a change compiles too much.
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
  running program's memory and performs swaps. The devices are in
  `src/floor.c`, `src/net.c`, `src/pty.c`, `src/desk.c` (clipboard, window
  properties, arguments), `src/decode.c` (video and AAC), `src/opus.c`
  (the sound of calls), `src/mic.c` (the microphone), `src/sound.c` (opening
  sound devices, for it and the speakers in `floor.c`), `src/speaker.c` (the
  speakers without SDL, which says how far away the ear is), `src/gpu_metal.m`,
  `src/gpu_vulkan.c` and `src/gpu_cuda.c`. Builds without graphics use
  `src/gpu.c`.
- The graphics drivers share `src/gpu_host.h`. Validate handles and resource
  types before encoding. Metal command buffers retain resources. On Vulkan,
  release resources after the submission fence signals. See DESIGN.md, "GPU".
- Generated C must never rely on C undefined behaviour.
