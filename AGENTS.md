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
- On macOS, processes started by an agent run at background priority with
  coarse timers. Launch anything timing-sensitive through `fg-run` (an
  Exocortex helper tool) or the numbers from `cbang perf` mean nothing.
- `tests/mac/axprobe.c` measures how fast a running game answers the OS's
  accessibility requests; run it after touching the window loop.
- The compiler passes are `src/lex.c`, `parse.c`, `check.c`, `emit.c`;
  `effects.c` is the read/write analysis behind `parallel`;
  `src/rt.h` is the ABI shared with generated code; `src/holder.c` owns a
  running program's memory and performs swaps; `src/floor.c` and `src/gpu.c` are the devices.
- Generated C must never rely on C undefined behaviour.
