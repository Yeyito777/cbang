# The C! language

What the compiler accepts today. For why it is this way, see
[DESIGN.md](DESIGN.md).

## A program

A program is a directory:

```
my-game/
    changeable/
        main.cbang      required: defines init and tick
        *.cbang         any other files, in any subdirectories
        migrate.cbang   only while a change needs a migration
        assets/         any files the program reads: levels, images, sounds
    binary/             build output, managed by cbang
    data/               files the program writes
```

All `.cbang` files share one namespace; order and file boundaries do not
matter. `main.cbang` must define:

```c
void init() { }   // once, on a fresh start
void tick() { }   // every tick (60 per second by default)
```

## Types

| Type | Meaning |
|---|---|
| `int` | 32-bit signed; arithmetic wraps |
| `float` | 32-bit |
| `bool` | `true` / `false` |
| `byte` | 0 to 255; arithmetic is done as `int`, storing back wraps |
| `Error` | an error value |
| `enum Name { A, B }` | members are global names; convert with `(int)` |
| `struct Name { ... }` | a value; copied on assignment and when passed |
| `Name@` | a handle: a checked reference to a pooled `Name`, or `null` |
| `T name[N]` | fixed one-dimensional array; `N` is a constant |

There are no pointers, function values, growable arrays or multi-dimensional
arrays. Index a grid as `cells[y * W + x]`. Text is bytes: see below.

```c
const int W = 320;                  // compile-time constant, not memory

enum Kind { WALKER, FLYER, SWIMMER }

struct Monster {
    float x;
    float y;
    int health = 100;               // default for new and newly added fields
    Kind kind;
    Monster@ target;
    int loot[4];
}

int score;                          // every top-level variable is program memory
Monster@ boss;
int cells[W * 240];
```

Everything starts zeroed unless it has a default. Only `int`, `float`, `bool`,
`byte`, enum and `Error` fields can have defaults; arrays and structs have no
initialiser syntax, so fill them in `init`.

Limits: an array has at most 16,777,216 elements; a struct, or all globals
together, at most 256 MB; pools together 1 GB (`CBANG_MEM_MB`); the stack 6 MB.
Memory a pool has grown into is reused by later objects but not returned.

## Objects

Each struct type has a pool. `new` creates an object in it and returns a
handle; `free` destroys it. A handle to a freed object is stale: using it is an
Error, never a wild read.

```c
Monster@ m = try new Monster;
try m.health -= 10;
try free m;
bool there = alive(m);              // false; never fails
int n = count(Monster);             // live objects of a type
for (Monster@ each in Monster) {    // every live Monster
    try each.x += 1.0;
}
```

## Arrays, views and text

A function takes an array as a *view*: the array's elements and its length,
valid for the duration of the call. A view is written `T[] name`, or
`const T[] name` if the function only reads it.

```c
int sum(const int[] xs) {
    int s = 0;
    for (int i = 0; i < len(xs); i++) { s += try xs[i]; }
    return s;
}

void double_all(int[] xs) {
    for (int i = 0; i < len(xs); i++) { try xs[i] *= 2; }
}

int scores[8];
...
try double_all(scores);             // any array of int, of any length
int total = try sum(scores);
```

A view exists only as a parameter. It cannot be stored in a struct, a global
or a local, or returned, so memory never holds a reference into other memory.
Indexing a view always needs `try` or `catch`.

Three built-ins work on arrays and views of any element type:

```c
int n = len(xs);                    // number of elements
int copied = copy(dst, src);        // as many as fit; returns the count
fill(dst, 0);                       // set every element
```

Text is an array of `byte`. A string literal is a `const byte[]`, and a
character literal such as `'a'` is an `int`:

```c
byte name[16];
copy(name, "wizard");               // the rest of name stays zero

void shout(byte[] text) {
    for (int i = 0; i < len(text); i++) {
        byte ch = try text[i];
        if (ch >= 'a' && ch <= 'z') { try text[i] = (byte)(ch - 32); }
    }
}

print("name:", name);               // byte arrays print as text, up to a zero byte
```

An `int` becomes a `byte` only through `(byte)x`, which keeps the low 8 bits,
or when it is a constant from 0 to 255.

## Errors

These operations can fail, and each must be handled where it is written:

| Operation | Error |
|---|---|
| calling any function you wrote | whatever it fails with |
| `a[i]` with a non-constant index | `OutOfBounds` |
| integer `/` and `%` with a non-constant divisor | `DivByZero` |
| reading or writing through a handle | `StaleHandle` |
| `x[i]` on a view | `OutOfBounds` |
| `parallel` statements | whatever a job fails with |
| `new` | `OutOfMemory` |
| `free` | `StaleHandle` |
| the floor calls marked below | `NotFound`, `TooBig`, `BadName`, `IoError`, `OutOfBounds`, and the GPU's |

Two more arrive through calls: `DepthExceeded` (recursion limit) and
`OutOfBudget` (the tick ran too long).

Every call to a function you wrote needs `try` or `catch`, even when that
function cannot fail today: it may after the next change. Floor functions,
constant indexes and constant non-zero divisors need nothing.

The compiler rejects any of these that is not covered by one of:

```c
try spawn();                        // pass the Error to my caller
int v = try grid[i];                // same, inside an expression
int w = a * try f(x);               // try on one operand
try m.health = grid[i] / d;         // statement-level try covers the whole statement

int q = total / parts catch 0;      // fallback value
spawn() catch { score -= 1; }       // handler block
spawn() catch (e) {                 // handler block with the Error
    if (e == OutOfMemory) { try cleanup(); }
}
```

Define and raise your own:

```c
error NoAmmo, Jammed;

void fire() {
    if (ammo == 0) { fail NoAmmo; }
    ammo -= 1;
}
```

An Error undoes nothing: writes made before the failure stay. If `tick`
returns an Error, the holder records it (`cbang errors DIR`) and calls `tick`
again next tick.

## Functions

```c
int clamp(int v, int lo, int hi) {
    if (v < lo) { return lo; }
    if (v > hi) { return hi; }
    return v;
}
```

Parameters and results are values: numbers, bools, bytes, enums, Errors,
handles and structs (copied). Arrays are passed as views, described above.

Inside a function a name means one thing at a time: a parameter or local
cannot take the name of a global, of a constant, of a parameter, or of another
local still in scope. Two loops one after the other may both use `i`.

Recursion is allowed up to a depth limit, 1000 by default:

```c
depth(64) int walk(Node@ n) {
    if (!alive(n)) { return 0; }
    return 1 + try walk(try n.left) + try walk(try n.right);
}
```

The compiler adds up the worst-case stack from the limits and the real frame
sizes, and rejects the program if it would not fit.

## Statements and operators

`if / else`, `while`, `for (init; cond; step)`, `for (T@ x in T)`, `break`,
`continue`, `return`, and:

```c
switch (kind) {                     // int or enum; no fall-through, no break needed
    case WALKER: speed = 1;
    case FLYER, SWIMMER: speed = 3;
    default: speed = 0;
}
```

Operators are C's: `+ - * / %`, `& | ^ ~ << >>`, comparisons, `&& || !`,
`?:`, and the assignment forms `= += -= *= /= %= &= |= ^= <<= >>= ++ --`.
Assignment is a statement, not an expression. `int` converts to `float`
implicitly; the other way needs `(int)`, which saturates and maps NaN to 0.

## More than one core

Three statements run work on every core at once:

```c
parallel for (Monster@ m in Monster) {      // one job per live object
    try m.x += m.vx;
}

parallel for (int i = 0; i < W * H; i++) {  // one job per number; only this plain shape
    try next[i] = rule(cells[i]);
}

parallel {                                   // each statement is a job
    try physics();
    try pathfinding();
}
```

The compiler knows what every function reads and writes, and refuses any
program in which two jobs could touch the same memory with one of them
writing it. The message names what is shared. The rules it applies:

- In `parallel for (T@ x in T)`, a job may write only **its own object, through
  `x`**, and its own locals. Calling `move(x)` is fine if `move` writes only
  through its parameter.
- In `parallel for (int i ...)`, a job may write only **element `i` of a global
  array**, written exactly as `a[i]`, and its own locals.
- A job may read anything that no job writes. It may not read other objects'
  copies of a field the jobs write (`x.other.health` while writing `x.health`),
  or other elements of an array the jobs write. Read from one array and write
  another, then swap.
- In `parallel { }`, no job may write anything another job reads or writes.
- A job cannot write a global, create or free objects, call `rand`, draw, or
  capture or hide the pointer:
  those are shared by every job. `print` is allowed.
- A parallel body cannot assign to locals declared outside it (it gets a copy),
  and cannot `break` or `return`. `continue` and `fail` work.

To combine results, write them into the job's own object or array element and
add them up afterwards in an ordinary loop.

If a job returns an Error, the statement stops handing out work and returns
that Error to the caller of the function, like a loop that ran out of budget.
Jobs that had already started still finish. Each core has its own copy of the
tick's budget. Small loops are run on one core automatically, and the result
is the same whatever the number of cores.

## Budget

A tick may run about 20 million loop iterations and recursive calls (set
`CBANG_BUDGET` to change it). Floor calls and `new` are charged by the work
they do. When the budget runs out, the loop or call returns `OutOfBudget` to
its caller; a function cannot catch the exhaustion of its own loop.

## The floor

The floor is the fixed set of devices under every program. It knows nothing
about games: decoding images, mixing sound, drawing text and loading levels are
written in C!. Calls marked *can fail* need `try` or `catch`; the rest cannot
fail.

**Screen**

| Function | |
|---|---|
| `width()`, `height()` | pixel buffer size (320 x 240 by default) |
| `clear(color)` | fill the buffer; colours are `0xRRGGBB` |
| `pixel(x, y, color)`, `rect(x, y, w, h, color)` | clipped to the buffer |
| `blit(pixels, w, h, x, y)` | *can fail.* Copy a `w` x `h` block from a `const int[]` to the buffer at (x, y), clipped. `OutOfBounds` if the array holds fewer than `w * h` pixels |

For anything beyond a few rectangles, keep your own `int fb[W * H]`, draw into
it with ordinary code, and `blit` it once per tick.

**Keyboard**

| Function | |
|---|---|
| `key(k)` | whether the key is held down |
| `key_pressed(k)`, `key_released(k)` | whether it went down, or came up, since the last tick |
| `key_typed(k)` | like `key_pressed`, but also true each time the key auto-repeats while held; for text editing |
| `key_pos(k)`, `key_pos_pressed(k)`, `key_pos_released(k)` | the same, naming a key by where it sits on a US keyboard |
| `text_input(dst)` | copy the characters typed since the last tick into a `byte[]` as UTF-8; returns the byte count |

`key(KEY_W)` is the key that types W in the user's layout: use it for "press I
for the inventory". `key_pos(KEY_W)` is the key where W is on a US keyboard,
whatever it types: use it for movement, so WASD stays a cross on every layout.

Nothing between two ticks is lost: a key tapped and released within one tick
still reports `key_pressed`, and reads as held for that one tick.

Key names:

- letters and digits: `KEY_A` .. `KEY_Z`, `KEY_0` .. `KEY_9`
- `KEY_SPACE KEY_ENTER KEY_ESCAPE KEY_TAB KEY_BACKSPACE KEY_DELETE`
- `KEY_LEFT KEY_RIGHT KEY_UP KEY_DOWN KEY_HOME KEY_END KEY_PAGEUP KEY_PAGEDOWN KEY_INSERT`
- `KEY_COMMA KEY_PERIOD KEY_SLASH KEY_SEMICOLON KEY_QUOTE KEY_LBRACKET KEY_RBRACKET KEY_BACKSLASH KEY_MINUS KEY_EQUALS KEY_GRAVE`
- modifiers: `KEY_SHIFT KEY_CTRL KEY_ALT KEY_CMD` (either side), or one side:
  `KEY_LSHIFT KEY_RSHIFT KEY_LCTRL KEY_RCTRL KEY_LALT KEY_RALT KEY_LCMD KEY_RCMD`
- `KEY_F1` .. `KEY_F24`, `KEY_CAPSLOCK`
- keypad: `KEY_KP_0` .. `KEY_KP_9`, `KEY_KP_PERIOD KEY_KP_ENTER KEY_KP_PLUS KEY_KP_MINUS KEY_KP_MULTIPLY KEY_KP_DIVIDE KEY_KP_EQUALS`
- `KEY_PRINTSCREEN KEY_SCROLLLOCK KEY_PAUSE KEY_MENU KEY_NUMLOCK`

**Mouse**

| Function | |
|---|---|
| `mouse_x()`, `mouse_y()` | the pointer in pixel-buffer pixels |
| `mouse_u()`, `mouse_v()` | the pointer as a fraction of the picture: 0 to 1 across, 0 to 1 down. Use these with the GPU canvas, which has more pixels than the buffer |
| `mouse_inside()` | whether the pointer is over the picture |
| `mouse_button(b)` | whether a button is held: `MOUSE_LEFT`, `MOUSE_MIDDLE`, `MOUSE_RIGHT`, `MOUSE_BACK`, `MOUSE_FORWARD` |
| `mouse_pressed(b)`, `mouse_released(b)` | whether it went down, or came up, since the last tick |
| `mouse_down()` | the same as `mouse_button(MOUSE_LEFT)` |
| `wheel_x()`, `wheel_y()` | how far the wheel or trackpad scrolled since the last tick, as a float; `wheel_y` is positive scrolling up |
| `mouse_dx()`, `mouse_dy()` | how far the pointer moved since the last tick, in buffer pixels |
| `mouse_capture(on)` | hide the pointer and keep it in the window, so `mouse_dx`/`mouse_dy` keep reporting movement with no edge to stop at (for looking around). It is let go while the window is not focused |
| `mouse_show(on)` | show or hide the pointer over the window |
| `window_focused()` | whether the window has the keyboard. Held keys and buttons are released when it loses it |

**Time**: `time_ms()` is milliseconds since start; `rand()` is a non-negative
random int.

**Sound**

| Function | |
|---|---|
| `audio_rate()` | samples per second, per channel: 48000 |
| `audio_queued()` | frames waiting to be played |
| `audio_push(samples)` | queue a `const float[]` of interleaved left, right samples from -1 to 1; returns the frames accepted |

Each tick, if less than two or three ticks' worth is queued (a tick is 800
frames), generate the next 800 frames and push them. A queue that runs empty
plays silence.

**GPU**

Shaders are WGSL text; everything else is a number. A GPU object is an `int`
handle: keep it in a global, and it stays valid across swaps. Every call below
except `gpu_ok`, `gpu_width`, `gpu_height` and `gpu_message` *can fail*.

| Function | |
|---|---|
| `gpu_ok()` | whether this machine has a usable GPU |
| `gpu_width()`, `gpu_height()` | the canvas size (the window's pixels by default); `gpu_resize(w, h)` changes it |
| `gpu_shader(wgsl)` | compile a shader from a `const byte[]`. Entry points must be named `vs_main` and `fs_main` |
| `gpu_message(dst)` | copy the text of the last GPU error into a `byte[]`, including the shader compiler's line and reason |
| `gpu_buffer(bytes, kind)` | `GPU_VERTEX`, `GPU_INDEX` (32-bit) or `GPU_UNIFORM` |
| `gpu_write_floats(buf, offset, data)`, `gpu_write_ints(buf, offset, data)` | copy an array into a buffer at a byte offset |
| `gpu_texture(w, h, filter)` | `GPU_NEAREST` or `GPU_LINEAR`; also usable as a draw target |
| `gpu_texture_write(tex, pixels)` | from a `const int[]` of `0xAARRGGBB`; use `0xFF000000 \| rgb` for opaque |
| `gpu_pipeline(shader, attrs, flags)` | `attrs`: the float count of each vertex attribute in location order, ending at 0 (`{2, 4, 0}` is a vec2 then a vec4). `flags`: `GPU_BLEND_NONE`, `GPU_BLEND_ALPHA` or `GPU_BLEND_ADD`, plus `GPU_TRIANGLES`, `GPU_LINES` or `GPU_POINTS` |
| `gpu_bind(pipeline, resources)` | what the shader's `@group(0)` reads, in binding order: a uniform buffer takes one binding, a texture two (the texture, then its sampler). Ends at 0 |
| `gpu_begin(target, color)` | start drawing; `target` 0 is the screen, or a texture. Clears to `0xAARRGGBB` |
| `gpu_resume(target)` | start drawing without clearing |
| `gpu_draw(pipeline, bindings, vertices, first, count)` | `bindings` and `vertices` are 0 if the shader needs none |
| `gpu_draw_indexed(pipeline, bindings, vertices, indices, first, count)` | |
| `gpu_end()` | finish; a mistake anywhere in the pass is reported here as `GpuError` |
| `gpu_free(handle)` | release any GPU object |

```c
int shader; int pipe; int verts;
float tri[6];
int attrs[2];

void init() {
    shader = try gpu_shader("@vertex fn vs_main(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); } @fragment fn fs_main() -> @location(0) vec4f { return vec4f(1.0, 0.5, 0.2, 1.0); }");
    attrs[0] = 2;
    pipe = try gpu_pipeline(shader, attrs, GPU_BLEND_NONE);
    tri[0] = -0.5; tri[1] = -0.5; tri[2] = 0.5; tri[3] = -0.5; tri[5] = 0.5;
    verts = try gpu_buffer(24, GPU_VERTEX);
    try gpu_write_floats(verts, 0, tri);
}

void tick() {
    gpu_begin(0, 0x101020) catch (e) {
        if (e == Busy) { return; }      // the GPU is still on the last frame: keep it up
        fail e;
    }
    try gpu_draw(pipe, 0, verts, 0, 3);
    try gpu_end();
}
```

The Errors: `NoGpu`, `GpuError` (the GPU refused it; `gpu_message` says why),
`BadHandle` (not a live object of the right kind), `Busy`, `TooMany`,
`OutOfBounds`, `OutOfMemory`. A tick never waits for the GPU: if the last
frame is not finished, `gpu_begin(0, ...)` returns `Busy` and the previous
picture stays. A frame shows the GPU canvas if the tick drew to the screen
with the GPU, otherwise the pixel buffer.

Keep shaders in asset files. Building a pipeline makes the graphics driver
compile the shader, which can take tens of milliseconds inside the tick that
asks for it. When `cbang apply` brings a new or edited shader file, cbang has
the driver do that work in the background before the swap, so the tick that
builds the pipeline finds it done. A shader written as text inside the code
gets no such head start.

**Assets**: the files under `changeable/assets/`, read-only

| Function | |
|---|---|
| `asset_read(name, dst)` | *can fail.* Read the whole file into a `byte[]`; returns its size. `NotFound`, or `TooBig` if `dst` is shorter than the file |
| `asset_size(name)` | *can fail.* Size in bytes |
| `asset_version(name)` | a number that changes when the file's content changes; 0 if there is no such file |
| `assets_version()` | a number that changes when any asset changes |

The program sees a snapshot of the assets taken at `cbang apply` (or at
start), never the live directory. To pick up edits, remember the version you
loaded and reload when it differs:

```c
int seen;
void tick() {
    if (asset_version("level.txt") != seen) {
        seen = asset_version("level.txt");
        load_level() catch (e) { print("level.txt:", e); }
    }
}
```

**Files**: the program's own `data/` directory, for saves and settings

| Function | |
|---|---|
| `file_read(name, dst)` | *can fail.* As `asset_read` |
| `file_write(name, src, n)` | *can fail.* Replace the file with the first `n` bytes of `src` |
| `file_size(name)` | *can fail.* |

Names use letters, digits, `.`, `_`, `-` and `/` for subdirectories; anything
that could leave the directory is `BadName`.

**Other**: `sqrt sin cos atan2 floor fabs abs`, and `print(...)` for strings
and values.

Input can also be given from outside, for testing and automation:
`cbang key DIR KEY_F5 1`, `cbang mouse DIR X Y`, `cbang button DIR MOUSE_RIGHT 1`,
`cbang wheel DIR DX DY` and `cbang type DIR TEXT`.

## Changing a running program

Edit the source, then run `cbang apply DIR`. The change is compiled against
the running program and swapped in between two ticks. `apply` then waits half
a second and reports whether the new code is returning Errors.
[LIVE.md](LIVE.md) is the working method for doing this while someone plays.

- **Code only:** memory is untouched.
- **New field or global:** existing objects get its default.
- **Removed field, global or type:** dropped.
- **Reordered fields, renamed files:** no effect. Enum values follow their
  member names.
- **Assets:** part of the same change. They switch on the same tick as the
  code; if the code is refused, so are they.
- **Changed field type:** needs `changeable/migrate.cbang`:

```c
migrate Monster(old, new) {
    new.health = (float)old.health;     // was int
}

migrate state(old, new) {               // the globals
    new.score = old.points * 10;
}
```

`old` is the value in the running layout and is read-only; `new` already holds
everything that carried over by name. A migrate body may read `old` and write
`new`; it cannot call functions, follow handles, or create and free objects.
It runs once per live object. If any run fails, the swap is refused and
nothing changes. After a successful apply the file is moved into `binary/`.
