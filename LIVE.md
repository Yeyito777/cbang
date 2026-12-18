# Changing a running game

For an AI (or anyone) editing a C! game while someone is playing it.
[LANGUAGE.md](LANGUAGE.md) is the language; this is how to work.

## The loop

1. Edit the files under `changeable/`. Make every edit for the request in one
   command.
2. Run `cbang apply DIR` in that same command.
3. Read what it prints. That is the verdict.

```
ok: code swapped at tick 71623, memory untouched
after 31 ticks of the new code: no Errors
```

One request, one command, one apply. The game the person is playing changes
about half a second later.

## Do not test first

The usual reasons to test before shipping do not hold here:

- Code that does not compile is never swapped in. The game keeps running and
  you get the errors.
- Code that fails at runtime cannot crash the game. `apply` tells you which
  Error `tick` is returning and where.
- A wrong change costs one more apply.

So do not run a copy, step it headless, take screenshots or dump memory to
check a change before applying it. Apply it. Look closer only when the verdict
or the player says something is wrong:

| To see | Run |
|---|---|
| Errors reported by phases, islands or `tick` | `cbang errors DIR` |
| selected globals | `cbang dump DIR player score` |
| globals and pooled objects | `cbang dump DIR` |
| tick, frame and swap timings | `cbang perf DIR` |
| sound level, queue, underruns | `cbang audio DIR` |
| GPU frames, objects, shader builds | `cbang gpu DIR` |
| the picture | `cbang shot DIR file.ppm` |

When you know the global names, ask for them together in one dump. The
game copies just those values at one tick boundary. A full dump samples
each pool too, even if the shell later filters the output with grep.

Do not read back a file you just wrote, and do not re-read the whole source
for a small change: search for the lines you need.

## Never stop the game

The game's memory is the game. `cbang quit`, or starting it again, throws away
everything the player has built. Do neither unless they ask in so many words.
"Stop the sparks" is about sparks.

If a change truly needs a restart (it needs something cbang itself lacks), say
so and let them choose.

## What a swap keeps, and what it does not run

- **Memory stays.** Globals and objects keep their values. A new global or
  field starts at its default.
- **`init` does not run again.** Anything new that needs setting up must be set
  up from `tick`: keep an `int ready;` and do the work when it is 0, or key it
  on the thing itself (`if (pipe == 0) { ... }`).
- **GPU objects stay.** Handles in globals remain valid. Do not rebuild them
  after a swap.
- **A rename** can preserve data with `migrate state.points to score;`.
  See [MIGRATIONS.md](MIGRATIONS.md) for fields, struct names and old graphs.
- **A changed field type** needs `changeable/migrate.cbang` in the same apply.
  Adding, removing and reordering fields needs nothing.

## Keep one failure from blanking the frame

`try` in `tick` passes an Error to cbang, and the rest of that tick is skipped,
drawing included. A single bad index in the physics then shows as a frozen
picture. Use [phases](PHASES.md) in `tick` where a subsystem also needs a
budget limit. A phase reports its error to the holder and lets the next
phase run. Ordinary handlers remain useful when repairing state locally.

```c
void tick() {
    phase(50) simulate() catch (e) { lastError = e; }
    phase(40) sound();
    phase(100) draw();
}
```

## Shaders and data go in asset files

Keep shaders (`.wgsl`), levels and tables under `changeable/assets/`, not as
text in the code.

- They switch on the same tick as the code.
- A shader file is compiled in the background before the swap, so the player
  feels nothing. Shader text inside the code is compiled in the tick that first
  uses it, which can cost several frames. For Metal variants assembled from
  several files or constants, share the builders with the optional
  [`cbang_prewarm` entry](LANGUAGE.md#gpu).
- Load by version, and keep the old one until the new one works:

```c
if (asset_version("water.wgsl") != seen) {
    seen = asset_version("water.wgsl");
    int p = try build("water.wgsl");        // returns 0, having printed why, if it fails
    if (p != 0) { gpu_free(pipe) catch { } pipe = p; }
}
```

## Things that have gone wrong

- **Sound gone silent.** A value that grows without bound becomes infinity,
  then NaN, and feedback (an echo, a filter) keeps the NaN forever. Clamp
  anything fed back, and reset the voices if the mix is ever not a number.
- **Everything spawns at once, or the wrong thing.** A loop counter and a
  parameter with the same name. The compiler now refuses a local or parameter
  that reuses the name of anything already visible, globals included; when it
  does, rename, do not restructure.
- **A new feature does nothing.** Its setup was put in `init`.
- **`BadHandle` on a draw that worked a moment ago.** A texture or buffer was
  freed and made again (a resize, usually), and a binding set made from the
  old one is still in use. Whatever frees a GPU object must also free and
  remake every binding set that holds it, in the same place.
- **The GPU says `Busy`.** The GPU is two frames behind. Skip drawing this
  tick; it is not an error. Ask `gpu_busy()` at the top of the drawing code,
  before shadow maps and other pictures drawn on the way to the screen.
- **`... needs a newer cbang than the one running this game`.** The game was
  started before that floor function existed. Nothing was applied. Do the
  change without it if you can; otherwise explain the
  [upgrade requirements](UPGRADE.md) and let the player choose. Holders
  predating the handoff protocol still need a first restart.
- **The game needs something cbang does not have at all** (a device, an
  input). That is a change to cbang, not to the game. Say so.
- **Thousands of things drawn one call each, or moved one by one on the CPU.**
  Draw them in one `gpu_draw_instanced`; if moving them is the cost, move them
  in a compute shader (`gpu_run`). `cbang perf` shows where a tick's time goes.

## When the player reports a bug

Decide first whose it is, and say which:

- **The game's:** the logic is wrong. Fix and apply.
- **cbang's:** a stall, a crash, a refused change that should work, a missing
  device. `cbang perf`, `cbang errors` and `cbang gpu` usually show which. Do
  not work around it in the game without saying so.
