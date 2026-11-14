# cbang

C! is a language for games that an AI rewrites while they run. Any part of a
running program can be changed, and no change can crash it. `cbang` is its
compiler and the process that holds a running program.

- [DESIGN.md](DESIGN.md): the goals and rules, and the ideas already rejected.
- [LANGUAGE.md](LANGUAGE.md): the language as implemented.
- [LIVE.md](LIVE.md): how to change a game while someone is playing it.

## Build

```
make deps       # optional: fetches wgpu-native (about 15 MB) for the GPU device
make            # needs a C compiler; SDL2 is optional and gives the window
make test       # end-to-end checks, headless
```

`cc` must also be available at runtime: cbang compiles C! to C and calls it.
Tested on macOS (arm64, clang) and Linux (x86-64, gcc).

## Use

```
./cbang examples/dodge              # run the demo; arrows move, space restarts
# edit files in examples/dodge/changeable/ while it runs, then:
./cbang apply examples/dodge        # swap the running game to the new source
./cbang dump examples/dodge         # print its live memory
./cbang errors examples/dodge       # Errors that reached the top of tick
./cbang perf examples/dodge         # tick, frame and swap timings
```

`cbang status DIR` prints `source` (the version of the source that is
running), `code` (the build of it, which also depends on what it was migrated
from), `schema` (its memory layout) and the tick count.

`examples/swarm` updates 40,000 objects on every core and draws them on the
GPU. `examples/sparks` keeps its shaders in asset files: edit
`changeable/assets/back.wgsl` while it runs.
`examples/cave` loads its level and font from assets, draws its own text and
makes sound; edit `changeable/assets/level.txt` while it runs.
`examples/snake` was written by an AI agent from LANGUAGE.md alone.
`examples/duel` is a 1v1 wizard duel against an AI opponent; its controls
are at the top of `changeable/main.cbang`.

For automation there is `--headless --paused` with `cbang step DIR N`,
`cbang key DIR CODE 0|1` and `cbang shot DIR FILE`. Run `./cbang --help`.

## What exists

- The language: structs, enums, pooled objects behind checked handles, fixed
  arrays, forced Error handling, recursion with depth limits, a per-tick
  budget, and a compile-time bound on stack use.
- Live swap between ticks: code-only swaps, automatic layout migration by
  field name, `migrate` functions for changed types, and refusal with nothing
  changed when a migration fails.
- Bytes and text, and arrays passed to functions as views.
- `parallel for` and `parallel { }`: work on every core, with a compile-time
  proof that no two jobs can touch the same memory with one writing.
- A GPU device: WGSL shaders, buffers, textures, pipelines and draw calls
  through checked handles.
- A floor with a pixel buffer, the whole keyboard (by symbol and by position,
  with press and release events and typed text), the whole mouse (every
  button, wheel, movement, capture), time, random numbers, sound output,
  read-only assets and a data directory for saves.
- Assets applied together with the code, on the same tick.
- Frames paced by the display, and swaps that pause the game for about a
  millisecond; `cbang perf DIR` shows the timings.

## Not built yet

- Islands: work with its own memory and clock, joined by queues.
- GPU: direct presentation (frames currently come back through the CPU),
  depth buffers, instancing. Shader files are compiled ahead of a swap; a
  shader written as text inside the code still costs a few frames the first
  time it is built.
- Game controllers, sound input, network.
- A project's own `floor/` directory.
- Growable arrays, multi-dimensional arrays, saving memory to disk.
- The stack is checked against a fixed 6 MB limit, not resized at each swap.
- An unchanged type is still copied when any other type's layout changes.
