# cbang

C! is a language for games that an AI rewrites while they run. Any part of a
running program can be changed, and no change can crash it. `cbang` is its
compiler and the process that holds a running program.

- [DESIGN.md](DESIGN.md): the goals and rules, and the ideas already rejected.
- [LANGUAGE.md](LANGUAGE.md): the language as implemented.
- [GPU.md](GPU.md) covers native drivers, CUDA, frame timing and profiling.
- [WINDOWS.md](WINDOWS.md) covers the Windows x64 compiler and standalone games.
- [LIVE.md](LIVE.md): how to change a game while someone is playing it.

## Build

```
make            # needs a C compiler; SDL2 (the window) and, on Linux, FFmpeg (video) are optional
make test       # end-to-end checks, headless
```

For live development, cbang compiles C! to C and calls a local compiler.
Tested on macOS (arm64, clang), Linux (x86-64, gcc) and Windows (x64,
MinGW-w64 GCC). Packaged Windows games run without a compiler.

With Rust 1.87+ and Cargo, make builds the Metal driver on macOS and the
Vulkan driver on Linux with Vulkan 1.3 development files installed. Use
`make NATIVE=1` to require native graphics or `make NATIVE=0` to skip it.
Linux also supports checked CUDA compute through the NVIDIA driver.
Run `cbang gpu DIR` to inspect a running game's backend.

## Use

```
./cbang examples/dodge              # run the demo; arrows move, space restarts
# edit files in examples/dodge/changeable/ while it runs, then:
./cbang apply examples/dodge        # swap the running game to the new source
./cbang dump examples/dodge score best  # inspect two globals at the same tick
./cbang dump examples/dodge         # print its live memory
./cbang errors examples/dodge       # Errors that reached the top of tick
./cbang perf examples/dodge         # tick, frame and swap timings
./cbang build examples/dodge        # build what a fresh start loads, so it starts at once
```

`cbang dump DIR NAME ...` prints just the requested globals in argument
order. An unknown name fails the request. Without names the dump includes
all globals and up to 100 live objects per pool. Both forms show the first
16 elements of arrays, except printable byte strings. The game thread
copies the displayed values between ticks. A worker formats the snapshot
and writes it to the client while play continues. Up to four clients can
have dumps in flight. Named queries require a holder that supports them.

`cbang status DIR` prints `source` (the version of the source that is
running), `code` (the build of it, which also depends on what it was migrated
from), `schema` (its memory layout) and the tick count.

`examples/swarm` updates 40,000 objects on every core and draws them on the
GPU. `examples/galaxy` leaves the work to the GPU itself: 100,000 stars moved
by a compute shader and drawn in one call, with depth. `examples/punch` lets
two machines behind home routers exchange UDP packets with no port forwarding
(its header says how). `examples/sparks` keeps
its shaders in asset files: edit
`changeable/assets/back.wgsl` while it runs.
`examples/cave` loads its level and font from assets, draws its own text and
makes sound; edit `changeable/assets/level.txt` while it runs.
`examples/snake` was written by an AI agent from LANGUAGE.md alone.
`examples/duel` is a 1v1 wizard duel against an AI opponent; its controls
are at the top of `changeable/main.cbang`.

A directory runs once at a time, unless each start says `--many`: then every
copy has its own window and memory, `apply` changes them all, and `DIR@2` names
the second. With `--spare` too, a copy waits hidden, ready, for the next start to take: that
one is there in milliseconds. What follows `--` is given to the program. `--allow pty` lets it
start other programs in terminals of its own, `--allow clipboard` lets it read
the clipboard, `--allow files` lets it read any file you can, `--allow microphone` lets it
listen and `--allow unsafe` runs its [unsafe code](UNSAFE.md), which can do anything you can. `--hidden` starts it with its window
off the screen, for it to show itself, and `--bare` with an ordinary window that is all
picture, for programs that are not games. `--quiet` leaves out what cbang itself
says about starting and stopping, for a program that lives in a terminal.

A copy of cbang can be a program's own command. Put `NAME.start` beside the copy called `NAME` (or in
`Contents/Resources` of a macOS application), an argument on each line, `~/` for your home; they come
before what `NAME` is given, so end with the directory and `--` to pass that on to the program.
`NAME --cbang ...` is cbang itself.

`--terminal` runs a program inside the terminal, with no window: it reads what
is typed there and draws with what it writes.

For automation there is `--headless --paused` with `cbang step DIR N`,
`cbang key DIR CODE 0|1` and `cbang shot DIR FILE`. Run `./cbang --help`.

With a Metal or Vulkan window, `cbang record DIR FILE.mp4` starts
recording the canvas and stereo output. On Linux this requires `ffmpeg`
with libx264 and AAC on PATH. Windows uses Media Foundation.
`cbang record-stop DIR` waits for the MP4 to
finish. A REC timer appears on the display alone. The H.264 picture fits
within 1920×1200 (1200×1920 in portrait) at up to 60 fps. A resize keeps
the same video dimensions and centres the new picture. Normal exit also
finishes the file. The recorder never reads the desktop or microphone.

## What exists

- Structs, enums, checked handles, [numbers of 8 to 64 bits](NUMBERS.md),
  [fixed, multidimensional and growable arrays](COLLECTIONS.md),
  [generic functions and structs](GENERICS.md), and
  [modules and registries](MODULES.md).
- [Tasks](TASKS.md) split ordered work into resumable steps. The
  [frame scheduler](LANGUAGE.md#scheduling-frame-work) shares a deadline
  among jobs. [Islands](ISLANDS.md) run independently on private memory.
- [Tick phases](PHASES.md) isolate failures and can protect selected globals.
  Recursion limits, per-tick budgets and compile-time stack checks still apply.
- [Checked migrations](MIGRATIONS.md) support explicit renames, pure helpers
  and read-only traversal of old objects. [Runtime upgrades](UPGRADE.md)
  preserve memory between compatible holders on the same machine.
- [Unsafe code](UNSAFE.md): pointers, C functions and no checks, at C's speed,
  for a program started with `--allow unsafe`. It can still be changed while it runs:
  what pointers in its memory may point to stays where it is.
- [C files](CFILES.md): existing C as a part of a program, at C's speed and
  changed while it runs like the rest. It can be rewritten in C! a file at a
  time, tested by `cbang --main test.c DIR`.
- Live swap between ticks: code-only swaps, automatic layout migration by
  field name, `migrate` functions for changed types, and refusal with nothing
  changed when a migration fails.
- Bytes and text, and arrays passed to functions as views.
- `parallel for` and `parallel { }`: work on every core, with a compile-time
  proof that no two jobs can touch the same memory with one writing.
- A GPU device through checked handles: WGSL shaders, buffers, textures in
  several formats including cubes, arrays and 3D, pipelines, instanced and indexed draws,
  depth, antialiasing, several targets at once, compute shaders, and memory a
  compute shader writes and a draw reads. Frames go from the GPU to the window without passing through
  the CPU.
- The network: UDP packets, TCP connections and local sockets to other
  programs on the machine, with name lookup, none of it ever waiting.
- Other programs, run in ptys the program holds; the clipboard; the window's
  title and properties; arguments; and sleeping until something happens. With
  these a program can be a tool and not only a game.
- Video (H.264) and sound (AAC), decoded beside the program, on macOS by the
  machine's video hardware.
- The sound of calls: Opus packets both ways, and the microphone.
- A program can read and write its own source and apply it to itself, so a
  server can hand new code to its clients.
- Floor levels: a newer cbang keeps applying changes to a game an older one is
  holding, and refuses only calls that older one does not have.
- A floor with a pixel buffer, the whole keyboard (by symbol and by position,
  with press and release events and typed text, or one by one in order), the whole mouse (every
  button, wheel, movement, capture), time, random numbers, sound output,
  read-only assets and a data directory for saves.
- Assets applied together with the code, on the same tick.
- Frames paced by the display, and swaps that pause the game for about a
  millisecond; one that changes the memory's layout pauses it for the time it
  takes to copy the globals that are not zero (AnyCraft with 235 MB of them:
  about 75 ms on a desktop), types whose layout did not change copied whole
  and their pools handed over as they are. `cbang perf DIR` shows the timings.
- The window opens at once and shows the program's `assets/boot.ppm` while
  the program compiles and until it draws (LANGUAGE.md, "Starting").

## Not built yet

- GPU: stencil, drawing into a cube's faces or a 3D texture, many draws from
  one GPU-side list. Shader files are
  compiled ahead of a swap; a shader written as text inside the code still
  costs a few frames the first time it is built.
- Game controllers, sound input.
- A project's own `floor/` directory.
- General-purpose disk snapshots of running memory. Games can write their own save files.

## Licence

[MIT](LICENSE)
