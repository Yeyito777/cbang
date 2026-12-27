# C! design brief

Read this before proposing changes to the language or the runtime. The
"Do not propose" section lists ideas that were already considered and rejected.

## Goal

A language for games that an AI rewrites while they run.

1. Anything about the game can be changed at runtime.
2. No change can crash the game.

Only these two guarantees are promised. A change that runs fine but ruins the
game is accepted and out of scope.

A program can give the second one up, in the places it names, for the full
speed of C: see "Unsafe code". One that has none of it keeps both.

## Model

A program is `[memory] <- [code]`: code is swapped, memory stays. Every rule
below exists to keep the two cleanly separable.

## Language rules

- **Explicit schema.** Every type declares its layout, and all state lives in
  declared types. There are no hidden globals.
- **Memory holds data only.** No function pointers, closures, coroutines or
  anything else that is code-to-execute. Dispatch is an enum plus a switch.
- **The runtime knows every reference.** No pointer arithmetic, casts between
  pointer types or untagged unions outside unsafe code.
  Objects are reached through checked handles.
- **Arrays reach functions as views** that exist only for the duration of a
  call. A view cannot be stored or returned, so memory never points into memory.
- **Every fallible operation returns Error:** calls, indexing, integer
  division, allocation, stale handles, and running out of budget. The caller
  must handle it or pass it on. There is no panic, abort or undefined behaviour.
- **An ordinary Error rolls nothing back.** The handler owns the cleanup. The AI is
  trusted to handle Errors properly and produce them rarely.
- **Recursion is allowed with a depth limit.** Each recursive function has a
  default limit, overridable per function. Exceeding it returns Error. The
  compiler bounds the worst-case stack from the limits.
- **Budget.** Each tick has a budget, spent on loop iterations, recursive calls
  and work done by the floor. Running out returns Error, so nothing can hang.
- **C-like and compiled.** Native speed, no interpreter.

## Unsafe code

- [Unsafe code](UNSAFE.md) is for programs that are engines, not games: an
  interpreter or a parser that has to be as fast as it would be in C. The
  checks cost those 1.3 to 1.7 times C, and most of it is not the tests
  themselves but what stands in the way of the C compiler.
- It is marked where it is, `unsafe { }` or an `unsafe` function, and off
  unless whoever starts the program says `--allow unsafe`. Nothing changes for
  a program without it: not its rules, not the code it is compiled to.
- **Memory with pointers in it does not move.** (Dec 2026) At first memory
  could hold none, only indexes, which cost a page engine's style matching a
  quarter: one multiplication for each step from node to node. The other way was
  to move memory and correct every pointer to it, which is exact only while
  every pointer is known: not those a C library keeps, not tagged ones, not hash
  tables ordered by address. A missed one is silent damage. Leaving memory where it is
  has no such cases; what it costs is known when compiling, and refused there.
  A program without pointers in memory keeps free layout changes.
- The compiler decides where everything lies (`src/layout.c`), from the running
  program's places, which are part of its schema text. The holder only checks.
- `new T[n]` is C's `calloc`: a heap of our own would have to be better than
  it to be worth its bugs, and C code must be able to free what it is given.
- So it gives up the guarantee that no change crashes the program, and only
  that one: anything can still be changed while it runs.

## C files

- [C files](CFILES.md) make a large program that exists in C live without
  rewriting it. (Dec 2026) The C is compiled by the C compiler as it is, with few
  edits: where its variables lie, how its functions' addresses are taken, and
  the room in its structs. So it is as fast as it was.
- **No memory moves, ever**, for C may keep pointers anywhere: in threads, in
  libraries, tagged in numbers. The compiler has the running program's layouts and
  fits the new code to them, or refuses. A guess would be silent damage.
- A function's address is that of a jump that stays for the life of the process,
  so whatever was stored calls the newest version. Direct calls do not use it.
- Libraries with C files are never unloaded: a thread or a table may be in them.
  What they have in the file goes out of memory a second after the change, and
  comes back from the file if something still wants it.
- C! reads C's headers itself, so that a file can go from one to the other and
  nobody who uses it notices. What C calls is checked like all C!, with an
  Error turned into a value at the border; only writing into C's memory is not.
- Room in structs costs time where many lie close together. Measured on a page
  engine: an eighth in every struct of 128 bytes cost up to 9 %, an eighth from 32 bytes
  but none in arrays up to 4 %, and with the hottest types marked about 1 %.
- Rejected: keeping new members in tables beside the objects. Every use of one
  would be a search, and every `free` and copy would have to be known.

## Swapping

- Swaps happen between ticks, when the stack is empty.
- A swap must not be felt. Everything slow (compiling, loading the new code,
  reading the asset snapshot) happens beside the running game; only the
  migration runs between two ticks.
- The compiler compares the old schema with the new one: added fields get
  defaults, removed fields are dropped, and changed fields need a migration
  function or the swap is refused.
- A migration belongs to a change, not to the program. It runs once and is then
  removed from the source.
- A migration builds the new memory beside the old. If it fails, the swap is
  refused and nothing has changed. A tick can separately opt into a bounded
  snapshot of named globals with [phase protection](PHASES.md).
- A migration costs what changed, not what exists. What it needs to know
  (which old field feeds each new one, which types are laid out as before) is
  worked out once per type; a value of an unchanged type is copied as bytes, a
  pool of one moves to the new memory once nothing can fail, and only pages
  of a large plain array that hold anything but zeros are copied into the
  new globals, which start as untouched zero pages.
- Recovery from a bad change is always another change. Therefore no change may
  be able to break swapping: the compiler, loader and swap path are fixed.
- There is no fallback to a previous version.

## Workflow

- The source directory is the program. `cbang DIR` compiles and runs it and
  owns its memory; the compiled code is a library loaded into that process.
- `cbang apply DIR` applies the current source as one unit. Source that does
  not compile is never swapped in; the game keeps running and the errors go
  back to the author.
- Deleted code that is still called is a compile error, not a runtime Error.
  Handles to objects of a deleted type are dropped with their fields.
- `main.cbang` is required and defines `init` (once, on a fresh start) and
  `tick` (every tick). A classic `main` that loops would never empty the stack.

## The floor

- There is one canonical floor, built into cbang, that every program uses. A
  program is only its source directory and never ships native code.
- It is complete in the devices it covers and minimal in what each does. The
  test is "could this be written in C!?" If yes, it is not floor: decoding,
  mixing, fonts and physics belong in the program.
- So the fixed layer exposes devices, never game concepts: pixels, input, time,
  audio samples, files, the GPU, the network.
- The floor is an interface programs depend on: it can grow but not change.
- Growing is numbered. Each floor function carries the level at which it
  appeared, and a running game reports the level of the cbang holding it. A
  newer cbang still applies changes to an older running game, and refuses, by
  name, only a change that calls a function the older one lacks. New entries
  in the table the floor hands to programs go at the end, always.
- Every floor call validates its arguments and cannot crash. From C! it looks
  like any other function.
- A driver or operating-system bug underneath can still crash the process, as
  in every safe language.
- The floor gives capabilities and no model of what a game is. The network is
  packets and byte streams, with no notion of server, client, player or
  session. A program can write its own source and apply it, so one program
  can hand code to another; whether and when is the program's decision, and
  so is whom it trusts. Nothing in cbang knows that two programs are one game.
- What reaches past the program's own directory into the user's other work is
  off until the person who starts it says so: `--allow pty` to start other
  programs, `--allow clipboard` to read what they copied, `--allow files` to
  read their files, `--allow microphone` to listen. A program's code can come
  from another machine (above), and must not bring that with it. Writing the
  clipboard is always allowed, as it is for a web page.
- A terminal is a device like the window, and as bare: bytes in, bytes out, its
  size. Reading escape codes and drawing text are the program's work. What is
  the floor's is that it is always given back as it was found, crash or not,
  and that a slow terminal holds up nobody: `term_write` queues.
- A program that wants to be still can be: `tick_wait` ends the ticking until
  something happens. It is asked for in each tick, never a mode, so new code
  that knows nothing of it ticks as every program does. What the floor gains
  that can bring news calls `cb_notify`. `tick_wait_frame` is the same for a
  program that is moving: the display's refresh is one more thing that wakes it.
- A refresh is timed by the system's own stamp, never by when a thread of ours
  heard of it. On a busy machine the two differ by milliseconds, and movement
  reckoned from the second is uneven.
- The floor decodes video and compressed sound, though a program could do
  both itself, because machines have hardware for the first and formats like
  these are exact and never change. It gives back plain bytes and samples with
  their times, and leaves clocks, containers, colours and speakers to the
  program: none of those has one right answer.
- Opus, the sound of calls, works on the calling thread, a packet at a time.
  Decoding beside the program would only add delay, which in a conversation is
  what matters most.
- Floor calls normally return `Busy` or a state to ask about later when
  work takes time (a name lookup, the compiler, the GPU). The bounded
  exception for a full Vulkan upload queue is described below.

## Threads in the holder

- With a window there are three threads. The game (ticks, sound, GPU work,
  commands, swaps) runs on its own. The main thread belongs to the window
  system: it waits in the OS event loop and takes input. The presenter puts
  each finished frame on the window, and is the only thread that ever waits
  for the display.
- So nothing the window system does can stall the game or its sound: a window
  manager rearranging windows, a drag, a menu, a display that stops taking
  frames.
- The presenter acquires a drawable or swapchain image outside game
  locks. Vulkan uses a separate presentation queue for direct display.
  Waiting on the display while holding the game queue or canvas lock
  could stop a hidden game.
- A program that sleeps until something happens can make pictures faster than
  the display takes them. On macOS the presenter then sends one a refresh, as
  late as is safe, and whatever is newest (`src/queue.h`): a full queue would
  show each a refresh later. A program that ticks, or waits for refreshes,
  makes one picture for each, and nothing holds those back.
- The main thread must never wait anywhere but the event loop. An app that
  waits for the display there answers the OS once per frame, and every
  accessibility client (window managers, screen readers) feels it.
- The display's refresh reaches the game thread as a signal (a display link on
  macOS), not by blocking a present call.
- The window opens before the program is compiled: the game thread compiles
  it first, while the presenter shows the boot picture and the main thread
  stays in the event loop. Until the program starts, closing the window ends
  the process at once, stopping the compiler; every file the compiler keeps
  is written whole or not at all, so nothing half-written is left behind.

## Cores

- No memory is shared between cores unless all of them only read it. The
  compiler enforces this; nothing is left to locks or to care.
- It can, because there are no pointers and no function values: what a
  function reads and writes is known exactly from its text and its callees.
- Built: jobs inside a tick (`parallel for` over a pool or a range,
  `parallel { }` blocks). Range jobs can also write sets of indices that
  the [parallel checker](PARALLEL.md) proves disjoint.
- [Islands](ISLANDS.md) run independent ticks with private memory. They
  exchange data through bounded queues. The game owns persistent requests.
  A swap retires the worker and its queues together, holding its code until
  its stack is empty.
- No locks and no blocking calls, ever: a deadlock is a hang.

## GPU

- Shaders are WGSL data handed to a validating floor. A wrong shader or
  draw is an Error with a message. The direct drivers validate with Naga
  and translate to MSL for Metal or SPIR-V for Vulkan. Reflection supplies
  the stage layouts the floor checks before encoding work.
- CUDA uses a separate bounded queue with checked handles. Only built-in
  operations and the [checked WGSL subset](native-shader/CUDA.md) can
  reach the driver. Generated PTX guards every storage access. The game
  never supplies device pointers or executable code.
- GPU objects are integer handles checked on every use, held in the floor, so
  they survive swaps.
- A tick skips a frame when the GPU is busy. Uploads must survive even
  the skipped frames. On Vulkan, a device many seconds behind can fill
  every submission slot or the 320 MiB upload budget. Only then may the
  game wait for the oldest submissions to finish. After a minute it
  returns an Error and does not wait again on the stuck fence. This
  never waits for the display or holds a presentation lock.
- Compiling a shader is the driver's slow step, and it happens inside the tick
  that builds the pipeline. For shader files that arrive with a change, the
  swap's background thread builds them first on a scratch device (the driver
  remembers the result), reading a new file's vertex layout from the shader
  itself. On Metal the program can also describe generated variants by
  running its builders in private memory on the loader. The driver keeps
  validated stages and pipeline objects for an exact source and layout
  match. The program's own calls and their Errors are unchanged.
- A program draws into the canvas, a texture of the size it chose. With a
  window there are two, taking turns: when a tick that drew ends, the finished
  one goes to the presenter, which draws it onto the window, and the next
  frame is drawn into the other. The window therefore never shows a frame the
  program is halfway through, nothing is copied, and nothing comes back to the
  CPU. A program cannot tell: a frame that starts by keeping what is on the
  screen (`gpu_resume`) first has last frame's picture fetched across, and
  only such a frame pays for it. The pixel buffer reaches the window through
  the same presenter. Frames are copied back for `cbang shot`, for Vulkan
  recordings, and where the window cannot be drawn to directly. The recorder
  uses its own buffer and waits for the copy on a worker thread.
- The device is whole, not a 2D subset: instancing, depth, several targets,
  float and depth textures, compute shaders, and buffers a compute shader
  writes and a draw reads. What stays out is what C! can do itself (matrices,
  meshes, cameras, text).
- A counted draw lets a compute shader choose how many instances to draw.
  The floor validates and charges the maximum up front. After the pass's
  uploads, a trusted shader clamps the count into private indirect draw
  arguments. The game cannot change the draw range or the first instance.
- Metal command buffers retain the objects they reference. Vulkan frees
  retired objects and collects readbacks behind signalled submission fences.
  Both drivers invalidate a freed handle immediately. Completed frame
  timestamps can inform later ticks without waiting on the device.
- Rules of the underlying API that a program could trip over without being
  wrong are absorbed by the floor. A pipeline with no depth test can draw in a
  pass that has depth: the floor builds the copy the GPU wants, and the copy
  of its bindings, the first time that happens.
- Later: a second compiler backend may emit shaders from C! itself.

## Decided, not built yet

- **Project floor.** A program's `floor/` directory may add a device the
  canonical floor lacks, in C. It is an escape hatch that knowingly leaves the
  guarantee, loaded at startup only.

## Assets

- Assets apply with the code: a version is the code plus a snapshot of the
  asset files, and both switch at the same tick boundary. If the code is
  refused, the assets are too.
- The program reads only the snapshot, never the live directory, so a
  half-edited file is never seen.
- The program polls a per-asset version number and reloads what changed. The
  decoded form lives in program memory.

## Stance

- **Verbosity is free.** The AI writes the code, so prefer rules that are
  tedious but checkable over ones that are convenient but unsafe. Never relax a
  rule for ergonomics.
- **Guarantees come from the language, by construction,** not from wrapping
  unsafe code in something protective.

## Do not propose (already rejected)

- **"Use an existing language."** The rules would be conventions, not something
  the compiler enforces. Rust in particular is not enough: `Result` covers
  declared errors only, and Rust still panics and hangs.
- **"Use an interpreter or VM for safety."** Too slow, and unnecessary.
- **"Never-crash is impossible, so settle for recovery."** It is possible by
  construction; eBPF does it inside the Linux kernel.
- **"Keep state in a separate store outside the language."** The schema belongs
  in the language.
- **"Hot-patch an existing runtime."** Tried with JVM class reloading; a mess.
- **"Undo a function's writes when it returns Error."** Too slow.
- **"Keep the previous version to fall back on."** Resource-heavy, and it cannot
  run on memory that has already been migrated.
- **"Let missing code return Error at runtime."** A typo would then compile.

## How it is built

`C! source -> cbang compiler -> C -> cc -> shared library`, loaded by the
holder. The compiler rejects what the rules forbid and writes every check into
the C it emits. The emitted C must never rely on C undefined behaviour, or the
C compiler's optimiser could silently break the guarantee.

Compiling that C is nearly all the work of a build. What a function's C says
about the rest of the program is a name wherever that costs nothing, and its
own numbers begin at 1, so that a change elsewhere leaves its text alone. In
[light builds](LANGUAGE.md#changing-a-running-program) places in memory,
pools and lines are names too, which the library's tables define and the code
reads: a load more here and there, and a piece of C is the same text in every
program that has it. What was compiled is kept by the hash of everything it
was made from, never by time or file name (`src/cccache.c`).

See [LANGUAGE.md](LANGUAGE.md) for the language as implemented and
[README.md](README.md) for what exists today.
