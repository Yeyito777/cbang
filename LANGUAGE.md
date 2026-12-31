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

Files share the top-level namespace. [Modules and registries](MODULES.md)
let code keep names and types private, export selected members and dispatch to a
checked set of implementations across files. `main.cbang` must define:

```c
void init() { }   // once, on a fresh start
void tick() { }   // every tick (60 per second by default)
```

**Starting.** `cbang DIR` opens the window first and compiles the program
while it is up, so the window appears at once however long the compile
takes. Until the program's first frame, the window shows
`changeable/assets/boot.ppm` if there is one, else black. That file is a
binary PPM (`P6`, 8 bits a channel, at most 8192 x 8192 pixels), read from
the directory as it is at start. It covers the window keeping its shape: it
is scaled until it fills the window, each pixel taking the nearest of the
picture's (pixel art shown at a whole multiple stays exact), and what is
left over is cut off equally on both sides, so keep what matters near the
middle. It stays up until the program draws: anything drawn
into the pixel buffer, or a finished GPU frame, takes its place, so a
program can show the same picture from its first tick and take over without
a seam. Closing the window before the program has started ends the process
at once; a program that does not compile prints its errors and the window
closes. A start whose source has been built before (the same bytes in every
file) loads that build without compiling anything (`cbang build DIR` makes it
ahead). `cbang perf DIR` tells
how long after start the window opened, the boot picture was shown and the
first frame came. With `--headless` there is no window and no boot picture;
`--terminal` is for programs that live in a terminal (see *The terminal*).

## Types

| Type | Meaning |
|---|---|
| `int` | 32-bit signed; arithmetic wraps |
| `float` | 32-bit |
| `long` | 64-bit signed, wrapping arithmetic (`42L`) |
| `double` | 64-bit floating point (`0.1d`) |
| `bool` | `true` / `false` |
| `byte` | 0 to 255; arithmetic is done as `int`, storing back wraps |
| `uint`, `ulong` | 32 and 64 bits, never negative (`5u`, `5uL`) |
| `short`, `ushort`, `sbyte` | 2, 2 and 1 bytes in memory; arithmetic is done as `int` |
| `Error` | an error value |
| `enum Name { A, B }` | members are global names; convert with `(int)` |
| `struct Name { ... }` | a value; copied on assignment and when passed |
| `Name@` | a handle: a checked reference to a pooled `Name`, or `null` |
| `T name[N]` | fixed array with a constant length |
| `T grid[H][W]` | fixed array of rows |
| `T items[*]` | growable global array |

There are no function values. Ordinary code can hold and compare pointers.
Following a pointer or doing pointer arithmetic, including `p++` and `p -= n`,
requires [unsafe code](#unsafe-code). See [arrays with dimensions and
growth](COLLECTIONS.md) for indexing, row views, `push`, `resize` and swaps.
Text is bytes, described below.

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
int cells[240][W];
```

An unsuffixed decimal integer must fit in `int`, from `-2147483648` through
`2147483647`. Write `2147483648L` or `2147483648u` for the positive value.
An unsuffixed decimal fraction rounds directly to `float` precision.

Constants and field defaults follow the same cast rules as function bodies.
For example, `(float)true` is invalid, and both operands of a shift must be
integers. A `uint` widens to `long` or `ulong`. Converting `ulong` to `long`
requires an explicit cast. See [Numbers](NUMBERS.md) for literals, mixed
arithmetic, casts, precision and live changes.

Everything starts zeroed unless it has a default. Only number, `bool`,
enum and `Error` fields can have defaults; locals can use
array initializers. Initialize composite state in setup code.

Limits: a fixed array has at most 134,217,728 elements; a struct, or all globals
together, at most 1 GB, counted as laid out (a `byte` or `bool` is one byte,
an `int`, `float`, enum or `Error` four, a handle, `long` or `double` eight, with the padding
between fields); pools together 1 GB (`CBANG_MEM_MB`); the stack 60 MiB (6 MiB on holders before level 18).
Globals the program never writes take no memory. Memory a pool has grown into
is reused by later objects but not returned.

See [Generic functions and structs](GENERICS.md) for declaring one template
and giving each concrete specialization a name.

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
Indexing a view always needs `try` or `catch`. It has at most 2^30 elements, as every
array has, so `i + 4 <= len(xs)` cannot overflow for an `i` inside it.

A parameter `T& x` is the caller's own `T`, not a copy of it: a struct, a number, a
handle, in a variable, a field or an element. What the function does to `x` happens
there. `const T& x` is only read, and saves copying a large struct:

```c
struct Reader { int at; int bits; }

int next(const byte[] data, Reader& r) {
    int b = try data[r.at];
    r.at += 1;                          // the caller's
    return b;
}

Reader r;
int a = try next(packet, r);
int b = try next(packet, r);
```

Like a view it exists for the call only: nothing in memory can be a `T&`, and no
function returns one.

Three built-ins work on one-dimensional fixed arrays and views of any element type:

```c
int n = len(xs);                    // number of elements
int copied = copy(dst, src);        // as many as fit; returns the count
fill(dst, 0);                       // set every element

copy(dst, at, src, from, n);        // n elements from src[from] on, to dst[at] on: as many as are there and fit
fill(dst, 0, at, n);                // the same for setting them
```

One large copy costs far less than the loop that does the same, and the two may be parts of one array.
A place outside the array copies nothing.

A local array can list its values where it is declared. With `[]` the list
sets the length; with a length, the elements not listed are zero:

```c
int primes[] = { 2, 3, 5, 7 };
float corners[8] = { -1.0, -1.0, 1.0, -1.0 };
```

A global array takes no list: fill it in `init`, or `copy` one into it. What
never changes is better off as a constant table, at the top level or in a module:

```c
enum Kind { GIF, PNG }
struct Format { byte name[8]; Kind kind; int channels = 3; }

const int STEPS[] = { 1, 2, 4, 8 };
const byte NAMES[2][6] = { "gif", "png" };
const Format FORMATS[4] = {
    { "gif", GIF, 1 },
    [2] = { .kind = PNG, .name = "png" },       // channels is 3
};
```

It holds numbers, bools, enums, Errors, and structs and arrays of them, all known
at compile time. `[2] =` and `.name =` say where a value goes, elements in order; what
is left out is zero, or what the struct's default says. A table is not memory:
it is read like any array (`try STEPS[i]`, `len(STEPS)`, `FORMATS[0].kind`), can be passed
where a `const T[]` is wanted, and changes with the code.

A part of an array or a view is a view itself, for a call: `a[from:to]` has the
elements from `from` up to and without `to`. Either may be left out. A part that
does not lie in the array is `OutOfBounds`:

```c
int header = try sum(packet[0:20]);
try parse(packet[20:]);
```

When `?:` or `catch` chooses between a view and an array or another view
of the same element type, the result is a view. If either side is read-only,
the result is read-only too. For example, `print(packet[:4] catch "short");`
works with a writable buffer. The same rule for read-only access applies
when choosing between two pointers to the same type.

Text is an array of `byte`. A string literal is a `const byte[]`, and a
character literal such as `'a'` is an `int`. In both, `\n`, `\r`, `\t`, `\f`, `\e` (escape, 27), `\0`,
`\\`, `\"` and `\'` stand for those characters, and `\x` with two hex digits for any byte (`\x7f`):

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

Searching and comparing have functions, on views and arrays of bytes. They are as
fast as C's `memchr` and `memcmp`, much faster than a loop, and cannot fail:

```c
int at = find(line, ':');           // where the first one is, -1 if there is none
at = find(line, "://", at);         // text too, here from `at` on
at = find_any(html, "<&");          // the first of any of these
at = skip(line, " \t", at);         // the first from `at` on that is none of these; len(line) if all are
int n = count(text, '\n');          // how many there are
if (equal(a, b)) { }                // the same bytes, and as many of them
if (equal_nocase(tag, "script")) { }    // A to Z are a to z
int order = compare(a, b);          // -1, 0 or 1, as in a dictionary
if (starts_with(url, "http") || ends_with(url, ".png")) { }
```

They take all of what they are given: `byte name[16]` with "wizard" in it ends in ten
zeros, so compare `name[0:n]`. All that look for something can begin at a place.
A function of your own with one of these names is the one that is called.

An `int` becomes a `byte` only through `(byte)x`, which keeps the low 8 bits,
or when it is a constant from 0 to 255.

Numbers go into bytes, and come back, with these. All *can fail* with
`OutOfBounds`, and put the low byte first:

```c
try put_int(buf, 0, score);         // 4 bytes at offset 0
try put_float(buf, 4, x);           // 4 bytes
try put_short(buf, 8, 65535);       // 2 bytes: 0 to 65535
int s = try get_int(buf, 0);
float f = try get_float(buf, 4);
int h = try get_short(buf, 8);
int bits = float_bits(1.0);         // a float's 32 bits as an int, and back:
float one = bits_float(bits);       // double_bits and bits_double do so for a double and a long
```

They are how a program writes a packet or a save file.

## Errors

These operations can fail, and each must be handled where it is written:

| Operation | Error |
|---|---|
| calling any function you wrote | whatever it fails with |
| `a[i]`, unless `i` is plainly inside | `OutOfBounds` |
| integer `/` and `%` with a non-constant divisor | `DivByZero` |
| reading or writing through a handle | `StaleHandle` |
| `x[i]` on a view | `OutOfBounds` |
| `parallel` statements | whatever a job fails with |
| `new` | `OutOfMemory` |
| `free` | `StaleHandle` |
| the floor calls marked below | `NotFound`, `TooBig`, `BadName`, `IoError`, `OutOfBounds`, `NotAllowed`, and the GPU's |

Two more arrive through calls: `DepthExceeded` (recursion limit) and
`OutOfBudget` (the tick ran too long).

A call to a function you wrote needs `try`, `catch` or a [tick phase](PHASES.md),
even when that function cannot fail today. It may after the next change.
An index into an array of a fixed length is plainly inside if it is a constant, or if what it is
made of leaves no other way: `a[i & 7]` with 8 elements, `table[b]` with 256 and a byte, `u % 10` and
`u >> 28` of a `uint u`, and sums, products, `min` and `? :` of such. No `try` is needed, and nothing is tested.

Infallible floor functions, constant indexes and constant non-zero divisors
need nothing.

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
handles and structs (copied). Arrays are passed as views, and `T& x` is the
caller's own `T`; both are described above.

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
A function with large locals that a recursion calls is not inlined into it, so
that it has them once and not in every level. One written `inline` is, and
counts in each.

`inline` before a function puts a copy of it into every call, whatever its
size, so that an argument that is a number is worked out there and then:

```c
inline void put_pixel(byte[] row, int x, int size, int c) { ... }   // put_pixel(row, x, 4, c): made for 4
```

Small functions called in loops need no help; this is for one that takes a
size or a mode that never changes. The function can do and fail as any other,
but not call itself. A light build (`CBANG_LIGHT=1`) calls it like the rest.

## Ordered tasks

A [task](TASKS.md) declares named steps for work that spans ticks. Each call
runs one step or a bounded batch and returns whether all steps are done.
Progress is ordinary schema data that follows the step names across swaps.

## Statements and operators

`if / else`, `while`, `for (init; cond; step)`, `for (T@ x in T)`, `break`,
`continue`, `return`, and:

```c
switch (kind) {                     // int, long or enum; no fall-through, no break needed
    case WALKER: speed = 1;
    case FLYER, SWIMMER: speed = 3;
    default: speed = 0;
}
```

A local declared in the step of a `for` loop is visible only in that step,
including its error handler. To share it with the loop body, declare it in
the initializer or before the loop.

Operators are C's: `+ - * / %`, `& | ^ ~ << >>`, comparisons, `&& || !`,
`?:`, and the assignment forms `= += -= *= /= %= &= |= ^= <<= >>= ++ --`.
Assignment is a statement, not an expression. `int` converts to `float`
implicitly; the other way needs `(int)`, which saturates and maps NaN to 0.

## More than one core

[Islands](ISLANDS.md) run background work across ticks. Each has its own
memory, clock and budget, with bounded queues for exchanging messages.
A code swap retires the old workers. Keep outstanding requests in the
game's memory so they can be resubmitted.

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
- In `parallel for (int i ...)`, a job may write only **its own elements of
  global arrays** and its own locals. Both bounds are evaluated once before
  jobs start, so the upper bound cannot use `i`. Each job may write
  `a[2*i]` and `a[2*i+1]`. See [Parallel array indexes](PARALLEL.md) for the
  proof, the limits on wrapping arithmetic and how to use helpers.
- A job may read anything that no job writes. It may not read other objects'
  copies of a field the jobs write (`x.other.health` while writing `x.health`),
  or other jobs' elements of an array the jobs write. Read from one array and
  write another, then swap.
- In `parallel { }`, no job may write anything another job reads or writes.
- A loop job cannot write a shared global, create or free objects, call
  `rand`, draw, or capture or hide the pointer. These affect resources
  shared by every job. `print` is allowed.
- A parallel body gets a copy of each captured local. It cannot write to
  that local, even through a view of an array inside a captured struct.
- A job cannot `return` or `break` out of a parallel loop. It can `break`
  out of an ordinary loop inside the job. `continue` and `fail` work.

To combine results, write them into the job's own object or array element and
add them up afterwards in an ordinary loop.

If a job returns an Error, the statement stops handing out work and returns
that Error to the caller of the function, like a loop that ran out of budget.
Jobs that had already started still finish. Each core has its own copy of the
tick's budget. The result is the same whatever the number of cores.

Work is handed out down to one object or one index at a time, so a `parallel
for` over sixteen things that each take a millisecond uses sixteen cores. It
costs a few tens of microseconds to start one, which only matters for a loop
whose whole work is smaller than that: leave such loops ordinary.

## Budget

A tick may run about 20 million loop iterations and recursive calls (set
`CBANG_BUDGET` to change it). Floor calls and `new` are charged by the work
they do. When the budget runs out, the loop or call returns `OutOfBudget` to
its caller; a function cannot catch the exhaustion of its own loop.

In `tick`, [`phase(50) simulate();`](PHASES.md) lets the call spend up to half
the remaining budget. An Error goes to `cbang errors` and the tick continues.
Use an explicit `protect` list for a small group of globals that must stay
consistent if the call fails.

## Unsafe code

`unsafe { }` and `unsafe` functions have pointers, call C functions, and make
only the checks that are asked for with `try` or `catch`. They are as fast as
C, and as easy to crash. A program that has any runs only when it is started
with `cbang --allow unsafe DIR`. See [UNSAFE.md](UNSAFE.md).

Whole files of C can be part of a program too, `.c` and `.h` files beside the
`.cbang` ones. `include "x.h";` gives a `.cbang` file what a C header has, and
`export` a function to C: see [CFILES.md](CFILES.md).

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
| `text_input(dst)` | copy the characters typed since the last tick into a `byte[]` as UTF-8; returns the byte count (256 at most). Ctrl+V or cmd+V gives the clipboard's text here, in the tick `key_typed(KEY_V)` is true: a program that takes no letters while ctrl is held should let that one through |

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
| `mouse_shape(shape)` | what the pointer looks like over the window: `SHAPE_ARROW`, `SHAPE_TEXT` (the bar) or `SHAPE_HAND` |
| `window_focused()` | whether the window has the keyboard. Held keys and buttons are released when it loses it |

**Input in order**

The calls above say what state things are in. For a program to which the
order matters, such as an editor or a terminal, `input_next(ev)` gives the
same input one event at a time, oldest first: it fills an `int[8]` and returns
true, or returns false when this tick has no more. What a tick does not take
is gone at the next. Both ways can be used together.

```c
int ev[8];
while (input_next(ev)) {
    if (ev[0] == INPUT_KEY && ev[1] == KEY_ENTER) { try submit(); }
    if (ev[0] == INPUT_TEXT) { try insert(ev[1]); }
}
```

| `ev[0]` | `ev[1]` | `ev[2]` | `ev[4]` | `ev[5]`, `ev[6]` |
|---|---|---|---|---|
| `INPUT_KEY`, `INPUT_KEY_UP` | the key, as `key()` names it; -1 if it has no name | the key by position, as `key_pos()` | 1 if it repeats while held | the character it types by itself, and with the shift, caps lock and alt gr held now (0 if none); ctrl, alt and cmd make no difference |
| `INPUT_TEXT` | one typed character, as its Unicode number | | | |
| `INPUT_MOUSE` | how far it moved, right | and down | | where the pointer is |
| `INPUT_BUTTON`, `INPUT_BUTTON_UP` | the button | | which click in a row this is, as the system counts them: 2 for the second of a double click | where the pointer is |
| `INPUT_WHEEL` | how far, right, in thousandths | and up | how: see below | where the pointer is |
| `INPUT_FOCUS` | 1 the window has the keyboard, 0 it has lost it | | | |
| `INPUT_LOST` | how many events there was no room for (more than 4096 in one tick) | | | |

`ev[3]` is the modifiers held just after the event, added together:
`MOD_SHIFT MOD_CTRL MOD_ALT MOD_CMD MOD_CAPS MOD_NUM`. `ev[7]` is when it
happened, as `time_ms()`. The pointer is in the window's own pixels
(`window_width()` across), not the picture's. A key that types something gives
an `INPUT_KEY` and then an `INPUT_TEXT`; ctrl with a letter gives only the key.

With an `int[9]`, `ev[8]` is 1 for a physical `INPUT_KEY` press that X11
filtered out (for example, a letter in a compose sequence), 0 otherwise.
A terminal should skip that press and take the finished `INPUT_TEXT`.
Some drivers leave out such presses altogether. Older holders give 0.

The wheel's `ev[4]` is `WHEEL_STEPS` for a wheel that clicks: 1000 is one
click. A touchpad on macOS counts window pixels instead, and says
`WHEEL_TOUCH` while fingers are on it, `WHEEL_GLIDE` while it runs on by
itself, and `WHEEL_END` when it has stopped.

Text that is made of several keys in an input method (Japanese, Chinese, an
accent and its letter) arrives when it is done. `compose_text(dst)` is what is
being put together meanwhile, returning its length, 0 for nothing, and
`compose_cursor()` is where in it the cursor is, in bytes. A program that takes
such text shows it where its own cursor is, and says where that is with
`window_text_area(x, y, w, h)`, in the window's pixels, so that the system puts
its list of choices beside it. On macOS the option key makes signs and accents:
`option_is_alt(true)` has it be a plain alt, for a program that uses alt itself.

Ctrl+V or cmd+V puts the clipboard into `text_input` only. A program that calls
`input_next` and never `text_input` gets the key, and asks for the clipboard
itself.

**Time**: `tick_rate()` is how many times a second `tick` is called (60
unless the program was started with `--fps N`; a first-person game on a
120 Hz display wants `--fps 120`). A windowed program can call
`window_tick_rate(hz)` to change the rate after the current batch of ticks.
0 follows the window's display (falling back to the launch rate if unknown).
10 through 1000 request a fixed rate, timed independently when above the
display rate. Other values and calls without a window are ignored.
`tick_rate()` always describes the current tick. `time_ms()` is milliseconds since start; `tick_us()` is microseconds since
this tick was due to begin (the display's refresh it belongs to), for work
that must fit in what is left of the tick: a tick that begins late, because
the one before it ran long, finds that much of its time already gone (0 in a
game with no window, whose ticks are not timed, so the same steps always give
the same result, unless `CBANG_PROFILE_CLOCK=1` enables real elapsed timing in headless runs). `ticks_behind()` is how many more ticks run straight after
this one because the game is catching up (0 almost always: a tick that is not
the last of them need draw no frame, as only the last one's is seen); `rand()` is a non-negative
random int. `local_time(dst)` writes the wall clock in the machine's time
zone into an `int[]`: year, month 1-12, day 1-31, hour 0-23, minute,
second, in that order. It never fails: a shorter `dst` gets as many of
them as fit, and a longer one keeps the rest of what it held. `time_us()` is
microseconds since the start, as a `long`, for measuring. `utc_ms()` is
milliseconds since 1970 in UTC, as a `long`, for dates other machines wrote.

**Secrets**: `random_bytes(dst)` *can fail.* Fills a `byte[]` with the
operating system's secure random bytes: for keys, tokens and nonces, where
`rand()` would be guessed. If the system has none it is `IoError` and `dst`
is all zeros. Like `utc_ms()` it differs from run to run, with no window too.

**Sleeping**: `tick_wait(ms)`, called in a tick, makes the next tick wait
until something happens or `ms` milliseconds pass (-1: however long it
takes). A tick that does not call it is followed by the next as ever, so a
program calls it in each tick after which it has nothing to do. What happens
and wakes it: input, the window changing size, `cbang` commands that give
input, output from a pty or its end, an answer from the clipboard, a property
set from outside, data for a socket or a connection being made, a packet from
an island, something decoded or a decoder with nothing left to do, sound from
the microphone or a change of its state, the window
coming into sight or going out of it, new code or assets. The tick after a sleep runs at once, not at
the display's next refresh. A sleeping program costs next to nothing, and its
window keeps its last picture. Sound does not wake it: one that plays sound
sleeps no longer than what it has queued.

| Function | |
|---|---|
| `tick_wait_us(us)` | the same in microseconds, for a time that is not in whole milliseconds |
| `tick_wait_fd(fd)` | also wakes the program when something can be read from this file descriptor of its [C code](CFILES.md), or its epoll descriptor has news. It counts for every sleep from then on; -1 ends it |
| `tick_wait_frame()` | until the display's next refresh, or until something happens if that comes first. For a program that sleeps when it is still and moves in step with the display when it is not. Where no display says when it refreshes, the clock stands in for it |
| `tick_early()` | whether this tick came because something happened, before the time the last one asked for |
| `refresh_us()` | the time between two of the display's refreshes, in microseconds (of a display at 60 Hz where there is none) |

The last of these calls in a tick is the one that counts. `frame_us()` is when the
refresh was that this tick belongs to, as a `long` on `time_us()`'s clock. It is by the system's
own word, however late the news of it came, so it moves on
evenly from frame to frame: reckon movement by it, and not by the time it is now.
On macOS a program that draws at every refresh has its ticks begin some milliseconds after it, as late as its
pictures still come in time, so that they show what the keyboard and mouse did last (`cbang perf` says how many, and how long a picture took
to the display); `frame_us()` is then when the tick was due to begin.

```c
void tick() {
    while (input_next(ev)) { try take_input(); }
    if (!moving) { tick_wait(-1); return; }
    if (!tick_early()) { try move_to(frame_us()); try draw(); }
    tick_wait_frame();
}
```

**Sound**

| Function | |
|---|---|
| `audio_rate()` | samples per second, per channel: 48000 |
| `audio_queued()` | frames waiting to be played |
| `audio_push(samples)` | queue a `const float[]` of interleaved left, right samples from -1 to 1; returns the frames accepted |
| `audio_unqueue()` | take back what is queued and has not been handed to the sound device yet, as when what plays is paused or jumps; returns the frames |
| `audio_delay_us()` | how long it takes, in microseconds, from now until the last sample the sound device took is heard: a few hundredths of a second, and with wireless headphones several times that. It asks nothing and never waits; before a device is open it is a guess, or what it was with the last one, and 0 without a device |
| `audio_name(name, role)` | *can fail.* What the desktop's mixer shows the sound as and keeps its volume by, on Linux. Without it that is the program's name and `"game"`, and all sound with the same role shares one volume, or is muted together. Other roles are PulseAudio's, such as `"video"`, `"music"` and `"phone"`; with `""` the volume is kept by the name. `BadName` for more than 63 characters |

Each tick, if less than two or three ticks' worth is queued (a tick is 800
frames), generate the next 800 frames and push them. A queue that runs empty
plays silence. Without a sound device the queue drains all the same, and while
there is something to play a device is tried every 2 seconds: sound comes back
by itself when headphones do, or when the system's sound was started again.

**Video and compressed sound**: decoders

A decoder takes H.264 or AAC a piece at a time, each with the time it belongs
to, and gives back pictures or samples in the order they are to be seen and
heard. It works beside the program, on a thread of its own, and stops when 16
pictures (64 MB of them, if that is fewer) or 64 pieces of sound wait to be
taken. When to show a picture is the program's decision: usually when what is being
heard, which is what was pushed less `audio_queued()` and less what
`audio_delay_us()` amounts to, reaches its time.

| Function | |
|---|---|
| `decoder_open(codec, setup, n)` | *can fail.* `DECODE_H264`, or `DECODE_AAC` with the `n` bytes of `setup` that say what kind (an AudioSpecificConfig, which MP4, Matroska and others keep beside the sound). H.264 needs no setup if the stream carries its own, as here it must to change size. Returns a handle; 16 at once. `NotFound` if there is no decoder for that. `DECODE_H264_LIVE` is for a stream that happens now and has no pictures shown in another order than they are sent (no B pictures), and does not say so: `DECODE_H264` must then keep some back, this gives each as soon as it is decoded, and leaves out what comes too late. It needs floor level 31 |
| `decoder_send(d, data, at, n, us)` | *can fail.* Give it the `n` bytes of `data` from `at`: one whole picture with its start codes (Annex B), or one frame of AAC without a header. `us` is its time in microseconds, a `long`. In the order they are stored, which with H.264 is not always the order of their times. `Busy` when 64 MB wait |
| `decoder_ready(d)` | how many pictures or pieces of sound wait to be taken |
| `decoder_time(d, i)` | *can fail.* The time of the `i`-th of them, 0 the next one, as a `long` |
| `decoder_picture(d, info)` | *can fail.* What the next picture is, into an `int[]`: width, height, how its colours were made (601, 709 or 2020), and 1 if they use the full range 0 to 255 |
| `decoder_read(d, plane, dst)` | *can fail.* The next picture's bytes, row after row with no gaps, returning how many: plane 0 is brightness, 1 and 2 are the two colour differences (Cb, Cr), half as wide and half as high, rounded up |
| `decoder_drop(d, n)` | *can fail.* Be done with the next `n` |
| `decoder_sound(d, dst)` | *can fail.* The next samples, as `audio_push` takes them (48000 a second, left and right, whatever the stream has), into a `float[]`. Returns how many pairs: as many as fit, wait and follow on from each other (a jump in time ends them), with silence after them. They are then taken, and `decoder_time(d, 0)` is the time of the one after |
| `decoder_end(d)` | *can fail.* Nothing follows what was sent: the pictures it was holding back come out. What is sent later begins anew |
| `decoder_flush(d)` | *can fail.* Forget all that was sent and all that waits, to begin somewhere else |
| `decoder_state(d)` | `DECODER_BUSY` (it has more to do, perhaps once some are taken), `DECODER_IDLE` (it has done all it was given), `DECODER_FAILED` (this machine cannot decode it), `DECODER_TOO_BIG` (pictures of more than 4096 x 4096 pixels; it goes on when smaller ones come), or 0 for a handle that is no decoder |
| `decoder_queued(d)`, `decoder_errors(d)` | the bytes sent that it has not begun on; how many pieces it could not decode since it was opened or last flushed. It goes on after one |
| `decoder_close(d)` | *can fail.* |

A stream can be begun only at certain pictures (in H.264, one that needs no
other, or a recovery point). Until one comes, what is sent is passed over.

On macOS the machine's video hardware decodes. On Linux libavcodec (part of
FFmpeg) does, on several cores of the processor, each with a picture of its
own; with an FFmpeg older than 8.1 only for pictures larger than 1920 x 1088,
which then come a few later than they could. A cbang built without it has no
decoders. `cbang decoder DIR` lists what a program has open.

To draw a picture, keep three `GPU_R8` textures of its planes' sizes:

```c
byte plane[8294400];                            // the largest it expects
...
if (decoder_ready(d) > 0) {
    if (try decoder_time(d, 0) <= now) {
        for (int i = 0; i < 3; i++) {
            int n = try decoder_read(d, i, plane);
            try gpu_texture_write_bytes(try planes[i], plane);
        }
        try decoder_drop(d, 1);
    }
}
```

and turn them into red, green and blue in the shader. For 709, with `y`, `u`
and `v` as sampled:

```wgsl
let l = (y - 16.0 / 255.0) * 255.0 / 219.0;     // full range: just y
let b = (u - 128.0 / 255.0) * 255.0 / 224.0;    // full range: u - 128.0 / 255.0
let r = (v - 128.0 / 255.0) * 255.0 / 224.0;
let rgb = vec3(l + 1.5748 * r, l - 0.1873 * b - 0.4681 * r, l + 1.8556 * b);
// 601:        l + 1.402  * r, l - 0.3441 * b - 0.7141 * r, l + 1.772  * b
// 2020:       l + 1.4746 * r, l - 0.1646 * b - 0.5714 * r, l + 1.8814 * b
```

**Opus**: the sound of calls

A decoder, one for each person speaking, or an encoder, works on one packet at
a time and at once, in some tens of microseconds. Sound is at 48000 a second.
Both are `int` handles, 64 at once. What carries the packets, their order and
when to give one up for lost is the program's business.

| Function | |
|---|---|
| `opus_decoder()` | *can fail.* A new decoder. `NotFound` if this machine has no Opus |
| `opus_decode(d, data, at, n, dst)` | *can fail.* Decode the packet that is the `n` bytes of `data` from `at` into a `float[]`, as `audio_push` takes it: left, right, the same on both if the packet has one channel. Returns how many pairs: 960 for the usual 20 ms, 5760 at most, so 11520 floats always do. `TooBig` if `dst` is too short, and then nothing is decoded. `IoError` if the bytes are no packet or are damaged: treat it as lost |
| `opus_lost(d, frames, dst)` | *can fail.* A packet did not come: make up as many pairs, a multiple of 120 up to 5760, that carry on from what was heard and fade. What comes next then follows on |
| `opus_encoder(channels, kind, bitrate)` | *can fail.* A new encoder for 1 or 2 channels of `OPUS_VOICE` or `OPUS_MUSIC`, with so many bits per second (6000 to 510000; others count as the nearest). A packet takes as much of that as its sound needs |
| `opus_encode(e, samples, dst)` | *can fail.* Make one packet of 20 ms: the first 960 samples of a `const float[]`, or 960 pairs with 2 channels. Returns its length in bytes. `dst` must have room for 1276, the longest there is |
| `opus_bitrate(e, bitrate)` | *can fail.* From the next packet on |
| `opus_reset(o)` | *can fail.* Forget what was heard, to begin anew |
| `opus_close(o)` | *can fail.* |

What is decoded is 312 samples (6.5 ms) later in its packet than what was
encoded. libopus does it, if it is there: on a Mac, Homebrew's (`brew install
opus`; its ffmpeg brings it too). Without it a Mac's own does, whose encoder
takes the nearest of 18 bit rates (such as 60000 or 100000) and finds out by
itself whether it hears a voice. `cbang decoder DIR` tells which it is.

**The microphone**

For a program that was started with `cbang --allow microphone DIR`; otherwise
`mic_open` fails with `NotAllowed`. One is open at a time.

| Function | |
|---|---|
| `mic_open(name)` | *can fail.* Begin to open the one of that name, `""` for the one the system would choose. It returns at once. If one is open, this takes its place |
| `mic_state()` | `MIC_CLOSED`; `MIC_OPENING`, also while macOS asks the user; `MIC_OPEN`; `MIC_GONE`: there is none of that name, or it was unplugged, so open one again; `MIC_REFUSED`: the system does not let this program listen, or the terminal it runs in |
| `mic_queued()` | samples waiting |
| `mic_read(dst)` | *can fail.* Take the oldest of them, as many as fit in a `float[]`: one channel, 48000 a second. Returns how many, 0 if none wait. At most a second is kept; what is not read by then is lost, the oldest first |
| `mic_close()` | what waits is dropped |
| `mic_count()` | how many microphones there are, as of the last look. Asking has another taken beside the program, once a second at most, and a list that changed wakes it: so the first answer is 0 |
| `mic_name(i, dst)` | *can fail.* The name of the `i`-th; returns the length |

Sound comes in pieces of about 10 ms, and each wakes a program that sleeps
(`tick_wait`), as does a change of `mic_state()`. A device can take as long as
it likes to open, so a program does not wait in `MIC_OPENING` for ever; one
that was just plugged in is given a second. When speakers are unplugged an open
microphone may hear nothing for a second or two, and stays `MIC_OPEN`. With
neither a window nor a terminal there are no microphones. `cbang audio DIR`
tells how it is.

```c
float voice[960]; byte packet[1276];            // the encoder has one channel
...
while (mic_queued() >= 960) {
    int got = try mic_read(voice);
    int n = try opus_encode(encoder, voice, packet);
    udp_send(sock, server, packet, n) catch { }
}
```

**GPU**

The [GPU guide](GPU.md) covers driver selection, build requirements and
the CUDA interface. Graphics and compute run directly on Metal on macOS
or Vulkan on Linux when built.

`gpu_backend()` returns `GPU_METAL`, `GPU_VULKAN` or 0.
`gpu_vendor()` returns the PCI vendor ID, such as `GPU_APPLE`, `GPU_AMD`,
`GPU_INTEL` or `GPU_NVIDIA`, or 0 when unknown. `gpu_frame_us()` returns
the last completed GPU frame duration in microseconds, excluding window
presentation, or 0 without a sample. These queries cannot fail.

For independent NVIDIA compute jobs on Linux, `cuda_ok()` probes the driver.
Allocate with `cuda_buffer`, upload with `cuda_write_ints` or
`cuda_write_floats`, and launch a built-in with `cuda_run` or a WGSL
`cuda_kernel` with `cuda_dispatch`. Queue a snapshot with `cuda_read_request`
and copy the latest one with `cuda_read_ints` or `cuda_read_floats`.
`cuda_busy` reports pending work, `cuda_message` copies the latest
diagnostic, and `cuda_free` retires a kernel or buffer. See the
[operation table and example](GPU.md#cuda-in-c) for the call signatures.

An optional `void cbang_prewarm()` can build shaders made from several
assets or specialized at runtime. The holder calls it on Vulkan at startup
and on Metal before an asset swap, with fresh default globals and empty
pools. All assets count as new at startup. In this entry only,
`asset_version(name)` is zero for unchanged assets. Read the incoming
snapshot with `asset_read` and `asset_size` and call the same `gpu_shader`,
`gpu_pipeline_with` and `gpu_compute` helpers that the game uses. Diagnostics
(`print`, `gpu_message`) and `gpu_free` are allowed. Other devices,
parallel work and tick phases are unavailable. From floor 39 a recipe
can also call `gpu_backend()` to select the same variants as live code.

The entry is a hint and may be skipped. Its handles are private, its
memory is discarded and a failure leaves ordinary shader construction
available. Up to 256 shader and 256 pipeline requests are accepted per
entry. A tick can reuse a prepared pipeline once when all source bytes
and the layout match. `cbang gpu DIR` reports the reuse count.

On Vulkan, the holder records the recipes before `init`, discards the
private memory and builds them in order on up to sixteen background threads
once the device is open. Printed messages from this private run are
discarded. An ordinary pipeline call waits for an exact build in progress
or promotes the matching queued build. The default reserves one logical
CPU for the game. Software Vulkan on four or fewer logical CPUs uses one
worker. `CBANG_GPU_JOBS=1` through `16` overrides
the worker count, and `0` disables startup preparation.

From floor 39, `gpu_preparing()` returns the number of Vulkan startup
builds queued or in progress. Call `gpu_ok()` first to open the device.
A loading screen can keep drawing until the count reaches zero. The query
never waits for a compiler and returns zero on other backends. A finished
recipe is a hint, so still handle ordinary pipeline creation errors.

With older Metal holders, `apply` runs the entry over all assets to
include generated WGSL under `.cbang/prewarm/` in the swap snapshot only.
The first apply establishes the source hashes for matching live layouts
on subsequent edits. Such holders still translate shaders in ticks.

Shaders are WGSL text. A GPU object is an `int`
handle: keep it in a global, and it stays valid across swaps. Every call below
*can fail* except `gpu_ok`, `gpu_busy`, `gpu_width`, `gpu_height`, `gpu_message`,
`gpu_read_floats`, `gpu_read_ints`, `window_width` and `window_height`.

A frame is drawn into the *canvas* and goes from there to the window without
leaving the GPU.

| The canvas and the window | |
|---|---|
| `gpu_ok()` | whether this machine has a usable GPU |
| `gpu_width()`, `gpu_height()` | the canvas size; `gpu_resize(w, h)` changes it |
| `window_width()`, `window_height()` | the window in real pixels (on a high-density display, more than its size in points). `gpu_resize(window_width(), window_height())` draws at full sharpness; check each tick, the window can be resized. Without a window, the canvas size |
| `gpu_busy()` | whether a frame for the screen would be refused as `Busy` right now. Never fails |
| `gpu_show()` | the frame drawn on the screen so far this tick is finished: it goes to the window now instead of at the tick's end, so whatever the tick does afterwards (loading, saving) cannot make the frame late. Call it after the last `gpu_end` of the frame. Returns whether it did (not in a pass, something was drawn, and the GPU draws onto the window itself, or there is no window: then the GPU gets the frame at once just the same); otherwise the frame is shown at the tick's end as ever. Never fails |
| `gpu_antialias(on)` | smooth the edges of everything drawn on the screen from now on (four samples per pixel). Costs GPU memory, about five times the canvas, and some speed |
| `gpu_message(dst)` | copy the text of the last GPU error into a `byte[]`, including the shader compiler's line and reason |
| `gpu_free(handle)` | release any GPU object |

| Shaders and pipelines | |
|---|---|
| `gpu_shader(wgsl)` | compile a shader from a `const byte[]`. Entry points are named `vs_main` and `fs_main`, or `cs_main` for compute. A pipeline keeps what it needs: the shader can be freed once its pipelines are built |
| `gpu_pipeline(shader, attrs, flags)` | the short form. `attrs`: the float count of each vertex attribute in location order, ending at 0 (`{2, 4, 0}` is a vec2 then a vec4). `flags`: a blend mode plus `GPU_TRIANGLES`, `GPU_LINES` or `GPU_POINTS` |
| `gpu_pipeline_with(shader, options)` | the full form: a list of options, each followed by its value or values (below) |
| `gpu_compute(shader)` | a compute pipeline |
| `gpu_bind(pipeline, resources)` | what the shader's `@group(0)` reads, in binding order, ending at 0. Use consecutive bindings from 0 through at most 63. Each stage can use up to 28 buffers and 16 samplers, subject to the device’s own resource limits. The set is usable only while everything in it is alive: after `gpu_free` on one of its buffers or textures (to make a larger one, say), drawing with the set is `BadHandle`; free the set too and make it again. A `GPU_UNIFORM` or `GPU_STORAGE` buffer takes one binding. A texture takes two, the texture and then its sampler; write `GPU_NO_SAMPLER` before a texture the shader only reads with `textureLoad`, and it takes one. Belongs to that one pipeline, render or compute |

Options for `gpu_pipeline_with`, in any order:

| Option | Values |
|---|---|
| `GPU_ATTRS` | one per vertex attribute, in location order: `1` to `4` (that many floats), `GPU_U32` or `GPU_I32` |
| `GPU_INSTANCE_ATTRS` | the same, for attributes that change once per instance; their locations follow the vertex attributes |
| `GPU_BLEND` | `GPU_BLEND_NONE`, `GPU_BLEND_ALPHA`, `GPU_BLEND_ADD`, `GPU_BLEND_PREMULTIPLIED`, `GPU_BLEND_MULTIPLY` |
| `GPU_TOPOLOGY` | `GPU_TRIANGLES`, `GPU_TRIANGLE_STRIP`, `GPU_LINES`, `GPU_LINE_STRIP`, `GPU_POINTS` |
| `GPU_DEPTH_TEST` | `GPU_DEPTH_OFF`, `GPU_DEPTH_LESS` (nearer wins, and is recorded), `GPU_DEPTH_LEQUAL`, `GPU_DEPTH_READ` (hidden by nearer things but records nothing: glows, smoke), `GPU_DEPTH_EQUAL` (only where exactly this depth was recorded, and records nothing: a second look at what an earlier draw marked) |
| `GPU_CULL` | `GPU_CULL_NONE`, `GPU_CULL_BACK`, `GPU_CULL_FRONT`; the front of a triangle is the side where its corners run anticlockwise |
| `GPU_DEPTH_BIAS` | a whole number: draw this much further away than it is. A pipeline that fills a shadow map wants about `2`, or surfaces shadow themselves in stripes |
| `GPU_TARGETS` | the format of each texture the pipeline draws to (default: one `GPU_RGBA8`), or `GPU_NONE` for a pipeline that only writes depth and needs no `fs_main` |

| Buffers | |
|---|---|
| `gpu_buffer(bytes, kind)` | 4 bytes to 256 MiB per buffer, with a 3 GiB combined budget for buffers and textures. `GPU_VERTEX`, `GPU_INDEX` (32-bit), `GPU_UNIFORM`, or `GPU_STORAGE`: memory a compute shader can write, which can also be drawn from as vertices or instances and read back |
| `gpu_write_floats(buf, offset, data)`, `gpu_write_ints(buf, offset, data)` | copy an array into a buffer at a byte offset |
| `gpu_read_request(buf)` | ask for a copy of a `GPU_STORAGE` buffer. The GPU answers a tick or two later; `Busy` if the last request has not arrived |
| `gpu_read_floats(buf, offset, dst)`, `gpu_read_ints(buf, offset, dst)` | copy from the latest copy that has arrived, starting at a byte offset; returns how many elements, 0 if none has arrived yet |

| Textures | |
|---|---|
| `gpu_texture(w, h, filter)` | the short form: `GPU_RGBA8`, with `GPU_NEAREST` or `GPU_LINEAR` |
| `gpu_texture_with(w, h, format, flags)` | `format`: `GPU_RGBA8`, `GPU_R8` (one byte per pixel), `GPU_RGBA16F` (values beyond 0 to 1, for light), `GPU_RGBA32F` and `GPU_R32F` (exact floats, for data; read them with `textureLoad`), `GPU_DEPTH`. `flags`, added together: `GPU_LINEAR`, `GPU_REPEAT`, `GPU_MIPS` (smaller copies, so a texture seen from far away does not shimmer), `GPU_ANISOTROPIC` (stays sharp seen at a slant, like a floor; use with `GPU_MIPS`), `GPU_ANTIALIAS` (what is drawn into it has smooth edges; a pass's targets and depth texture must all have it or none), `GPU_CUBE` (six square `GPU_RGBA8` faces read by direction as `texture_cube<f32>`: a sky, reflections). Every texture but a depth one or a cube can be drawn into |
| `gpu_texture_array(w, h, layers, flags)` | many `GPU_RGBA8` pictures of one size in one texture, read in a shader as `texture_2d_array<f32>` with the layer as a number: one layer per kind of block or sprite, with no bleeding between them. Up to 256 layers on any machine, 2048 on most. Filled with `gpu_texture_write_layer`; cannot be drawn into |
| `gpu_texture_3d(w, h, d, format, flags)` | a block of pixels read with three coordinates, as `texture_3d<f32>`: light or fog through a space, lookup tables. Any format but `GPU_DEPTH`; `flags` are `GPU_LINEAR` (blends between neighbours in all three directions) and `GPU_REPEAT`. Up to 2048 on each side. Filled whole by `gpu_texture_write_bytes` or `gpu_texture_write_floats` (slice after slice), or one slice at a time by `gpu_texture_write_layer` (`GPU_RGBA8`); cannot be drawn into |
| `gpu_texture_write(tex, pixels)` | fill a `GPU_RGBA8` texture from a `const int[]` of `0xAARRGGBB`; use `0xFF000000 \| rgb` for opaque. Remakes the smaller copies |
| `gpu_texture_write_rect(tex, x, y, w, h, pixels)` | replace part of it |
| `gpu_texture_write_layer(tex, layer, pixels)` | fill one layer of an array texture, one slice of a 3D texture, or one face of a `GPU_CUBE` texture: faces 0 to 5 are +x, -x, +y, -y, +z, -z |
| `gpu_texture_write_bytes(tex, data)` | `GPU_R8` (one byte per pixel) or `GPU_RGBA8` (red, green, blue, alpha) from a `const byte[]`, such as a decoded file |
| `gpu_texture_write_floats(tex, data)` | the float formats: four floats per pixel, one for `GPU_R32F` |

| Drawing | |
|---|---|
| `gpu_begin(target, color)` | start a pass. `target` is `GPU_SCREEN` (0) or a texture. Clears to `0xAARRGGBB` |
| `gpu_resume(target)` | start a pass without clearing |
| `gpu_begin_depth(target, depth, color)`, `gpu_resume_depth(target, depth)` | a pass with depth. `depth` is `GPU_SCREEN_DEPTH` with the screen, or a `GPU_DEPTH` texture the size of the target. `target` may be `GPU_NONE`: the pass then only fills the depth texture, which a later shader can read as `texture_depth_2d` with a `sampler_comparison` (shadows) |
| `gpu_begin_targets(targets, depth, color)` | draw to up to four textures of one size at once; `depth` is 0 or a `GPU_DEPTH` texture |
| `gpu_begin_over(targets, depth, color)` | the same, with the colours cleared over the depth an earlier pass left. One pass instead of a clear and a `gpu_resume_depth`, which on a tiled GPU (Apple's) writes the whole picture out and reads it back. `{ GPU_SCREEN }` begins the screen so, over a depth texture of its size |
| `gpu_forget(texture)` | in a pass: a target whose contents nothing reads after it, such as a depth texture only this pass tests against. A tiled GPU then never writes it out |
| `gpu_draw(pipeline, bindings, vertices, first, count)` | `bindings` and `vertices` are 0 if the shader needs none |
| `gpu_draw_indexed(pipeline, bindings, vertices, indices, first, count)` | |
| `gpu_draw_instanced(pipeline, bindings, vertices, instances, first, count, n)` | draw the same `count` vertices `n` times; `instances` is the buffer the `GPU_INSTANCE_ATTRS` are read from, one record per copy. For very many small quads use a `GPU_TRIANGLE_STRIP` of four vertices with no `GPU_ATTRS`: on Metal such copies are drawn as one list of triangles, at about half the vertex cost |
| `gpu_draw_counted(pipeline, bindings, vertices, instances, first, count, max_instances, storage_count, byte_offset)` | Like `gpu_draw_instanced` with the instance count read on the GPU. Uses the lesser of `max_instances` and one unsigned 32-bit word in a live `GPU_STORAGE` buffer. Starts at instance zero. A zero word draws nothing |
| `gpu_draw_indexed_instanced(pipeline, bindings, vertices, instances, indices, first, count, n)` | |
| `gpu_draw_from(pipeline, bindings, vertices, instances, first, count, first_instance, n)` | as `gpu_draw_instanced`, but the copies start at record `first_instance` of the instance buffer. With `n` 1 this picks one record: per-mesh data (where it stands, its tint) for a mesh that shares its buffers with others |
| `gpu_draw_indexed_from(pipeline, bindings, vertices, instances, indices, first, count, base_vertex, first_instance, n)` | the same, indexed; `base_vertex` is added to every index, so one index buffer serves every mesh of the same shape |
| `gpu_draw_list(pipeline, bindings, vertices, instances, list, n)` | many draws in one call. `list` is a `const int[]` of `n` records of four: first, count, first instance, instances |
| `gpu_draw_indexed_list(pipeline, bindings, vertices, instances, indices, list, n)` | records of five: first, count, base vertex, first instance, instances |
| `gpu_scissor(x, y, w, h)` | later draws of this pass touch only this rectangle of the target |
| `gpu_viewport(x, y, w, h)` | later draws of this pass are squeezed into this rectangle (split screen, a minimap) |
| `gpu_end()` | finish; a mistake anywhere in the pass is reported here as `GpuError` |
| `gpu_run(compute, bindings, x, y, z)` | run a compute shader `x * y * z` times its workgroup size. Not inside a pass |

```c
int shader; int pipe; int verts;

void init() {
    shader = try gpu_shader("@vertex fn vs_main(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); } @fragment fn fs_main() -> @location(0) vec4f { return vec4f(1.0, 0.5, 0.2, 1.0); }");
    int attrs[] = { 2 };
    pipe = try gpu_pipeline(shader, attrs, GPU_BLEND_NONE);
    float tri[] = { -0.5, -0.5,  0.5, -0.5,  0.0, 0.5 };
    verts = try gpu_buffer(24, GPU_VERTEX);
    try gpu_write_floats(verts, 0, tri);
}

void tick() {
    gpu_begin(GPU_SCREEN, 0x101020) catch (e) {
        if (e == Busy) { return; }      // the GPU is behind: skip this frame
        fail e;
    }
    try gpu_draw(pipe, 0, verts, 0, 3);
    try gpu_end();
}
```

Many copies of one shape, each with its own place and colour, in one call:

```c
// the shader: @location(0) corner: vec2f, then per copy @location(1) place: vec2f, @location(2) tint: vec4f
int options[] = { GPU_ATTRS, 2, GPU_INSTANCE_ATTRS, 2, 4, GPU_BLEND, GPU_BLEND_ALPHA };
pipe = try gpu_pipeline_with(shader, options);
...
try gpu_write_floats(copies, 0, records);       // six floats per copy
try gpu_draw_instanced(pipe, 0, square, copies, 0, 6, count);
```

A 3D scene, then a flat layer over it:

```c
try gpu_begin_depth(GPU_SCREEN, GPU_SCREEN_DEPTH, 0x000000);
try gpu_draw_indexed(world, worldBinds, verts, indices, 0, n);  // built with GPU_DEPTH_TEST, GPU_DEPTH_LESS
try gpu_draw(hud, hudBinds, hudVerts, 0, 6);                    // no depth test: drawn over everything
try gpu_end();
```

A pipeline built with a depth test draws only in a pass that has depth. One
built without draws anywhere, and ignores the depth. Any pipeline draws in an
antialiased pass as well as a plain one.

Work done by the GPU itself, on memory that never visits the CPU:

```c
// the shader: @group(0) @binding(0) var<storage, read_write> things: array<Thing>;
//             @compute @workgroup_size(64) fn cs_main(@builtin(global_invocation_id) id: vec3u) { ... }
things = try gpu_buffer(COUNT * 32, GPU_STORAGE);
step = try gpu_compute(shader);
int r[] = { things };
stepBinds = try gpu_bind(step, r);
...
try gpu_run(step, stepBinds, (COUNT + 63) / 64, 1, 1);                  // every tick
try gpu_draw_instanced(pipe, 0, square, things, 0, 6, COUNT);           // drawn straight from that memory
```

A compute shader can pack a variable number of records into an instance
buffer and write the count into a second buffer. The draw reads that count
on the GPU, so the CPU can continue without waiting for a readback.

```c
// The compute step writes up to CAPACITY records and saves the count at byte 0.
try gpu_run(pack, packBinds, groups, 1, 1);
try gpu_begin(GPU_SCREEN, 0);
try gpu_draw_counted(pipe, 0, square, instances, 0, 6, CAPACITY, counts, 0);
try gpu_end();
```

`byte_offset` must be a multiple of four with room for the whole word.
Several draws can read different offsets in the same buffer. All read
the counts just before the pass, after any uploads made before `gpu_end`,
including those made after the draw call. Keep the source alive through
`gpu_end`. The floor checks the vertex and instance buffers and charges
the tick budget for the full positive `max_instances`, even if the GPU
draws fewer. A pass accepts up to 128 counted draws (`TooMany` beyond
that). An empty scissor or zero vertex count uses no slot. The GPU
reads the count as unsigned, so a word containing all ones draws the
maximum. A fragment shader writing the count in this pass can affect
only later passes. A failed `gpu_end` discards the draw, including when
the driver cannot prepare the private arguments.

Thousands of separate meshes (the chunks of a world) should not each have
their own buffer and their own draw call. Keep them all in one large vertex
buffer, each in its own stretch of it, with one record per mesh in an instance
buffer, and draw every visible one with a single call:

```c
// per mesh: where its vertices start, how many, and which record holds its origin
int list[MAX_VISIBLE * 4];
...
try list[n * 4] = firstVertex; try list[n * 4 + 1] = vertexCount; try list[n * 4 + 2] = meshNumber; try list[n * 4 + 3] = 1;
...
try gpu_draw_list(pipe, binds, allVertices, origins, list, n);
```

Six thousand meshes drawn this way cost about 2.5 ms of a tick; one draw call
and one buffer each costs more than twice that. cbang holds at most 65,535 GPU
objects at once.

`examples/galaxy` is this in full: 100,000 stars moved by a compute shader and
drawn in one call, with depth.

The Errors: `NoGpu`, `GpuError` (the GPU refused it; `gpu_message` says why),
`BadHandle` (not a live object of the right kind), `Busy`, `TooMany`,
`OutOfBounds`, `OutOfMemory`. A tick never waits for the GPU. If two frames
are still unfinished, the first pass on the screen in a tick returns `Busy`:
skip drawing, the previous picture stays. `gpu_busy()` says beforehand
whether it would. A frame that draws other pictures first (shadow maps,
reflections) should ask before any of it, or that work is done for a frame
that is then refused, and the GPU falls further behind:

```c
void tick() {
    try simulate();
    if (gpu_busy()) { return; }         // no frame this tick; if this is false, the screen will not be refused
    try draw_shadows();
    try gpu_begin_depth(GPU_SCREEN, GPU_SCREEN_DEPTH, 0x000000);
    ...
}
```
 A frame shows the canvas if the tick
drew to the screen with the GPU, otherwise the pixel buffer. The picture is
scaled to fit the window and keeps its shape.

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
| `file_write_later(name, src, n)` | *can fail.* As `file_write`, but written beside the program: it returns at once, with the bytes copied. A disk that is busy with something else can take tens of milliseconds over a small file, several frames of a game that saves while it is played. Files are written in the order they were asked for. `file_read` and `file_size` wait for queued writes to the requested name (ignoring case). Listing files, changing them, locking, unlocking, restarting and ending the program wait for all queued writes. A crash can lose pending writes |
| `file_save_later(name, src, n)` | *can fail.* As `file_write_later`, in the same queue, for files that should survive a power cut. On Unix the writer syncs the temporary file before replacing the name, then syncs its directory and any newly created directories on the path, where supported. Windows flushes the temporary file before renaming it. Power-loss safety also depends on the filesystem and drive. Requires floor 40 |
| `file_writes_left()` | *can fail.* how many of those are not in place yet. Fails once with `IoError` after a write or sync failed. A failed directory sync can leave the new name visible with durability unknown. A save of several files writes the one that names the others when this is 0 |
| `file_remove(name)` | *can fail.* Delete the file; `NotFound` if there is none |
| `file_size(name)` | *can fail.* |
| `file_space()` | *can fail.* Bytes available to this user on the volume holding `data/`, as a `long`. Before the directory exists this checks the program directory. This number can change immediately. A write can still fail. |
| `file_lock(name)` | *can fail.* Try to hold an exclusive advisory lock on a plain file in a writable directory. Creates the file if needed. Returns `false` immediately if another process holds it or this program holds a different lock in slot 0. Repeating the same name returns `true`. A filesystem without locking reports `NotAllowed`. Read-only paths and permission failures report `IoError`. Use a dedicated file and never replace or remove it. The lock survives live changes and ends on restart or process exit, including a crash. |
| `file_unlock()` | *can fail.* Drop the lock in slot 0 after pending writes finish. Safe if no lock is held. |
| `file_lock_at(slot, name)` | *can fail.* As `file_lock` in slot 0 or 1. Each can hold one file. A name held in the other slot returns `false`. Use dedicated lock files. Other slot numbers give `OutOfBounds`. Requires floor 38. |
| `file_unlock_at(slot)` | *can fail.* As `file_unlock` for the given slot. The other lock stays held. Requires floor 38. |
| `file_names(dst)` | the names of all there are, in subdirectories too, one on each line and in no order. Returns the length of the whole list: if that is more than `dst` holds, only the names that fit are in it |

Names use letters, digits, `.`, `_`, `-` and `/` for subdirectories; anything
that could leave the directory is `BadName`.

Started with `cbang --allow files DIR`, a program can also read any file the
user can, such as the system's fonts or a document named on the command line.
Otherwise these fail with `NotAllowed`. `path` begins with `/`, or with `~/`
for the user's home directory.

| Function | |
|---|---|
| `disk_size(path)` | *can fail.* The file's length in bytes, as a `long` |
| `disk_read(path, at, dst)` | *can fail.* As many of its bytes, from `at` (a `long`) on, as `dst` holds; returns the count, 0 past the end. `NotFound` if there is no such file or it is not a plain one, `IoError` if it may not be read |

**Network**

UDP packets and TCP connections. No call waits: each does what can be done at
once and says so. Sockets, connections and addresses are `int` handles, kept
by cbang, so they stay valid across swaps. What the bytes mean is up to the
program; `put_int`, `get_float` and the rest (under Arrays) pack them.

| Addresses | |
|---|---|
| `net_resolve(name, port)` | *can fail.* The address of `"203.0.113.7"`, `"localhost"` or `"example.com"` with a port. A numeric address answers at once. A name is looked up in the background: `Busy` until the answer is in (call again next tick), then the address, or `NotFound` |
| `net_address(addr, dst)` | write it as text, `1.2.3.4:5000`, into a `byte[]`; returns the length |
| `net_port(socket)` | the port a socket or listener is on; useful after opening on port 0 |
| `net_close(handle)` | *can fail.* Close a socket, listener or connection |

The same address always has the same handle, so handles can be compared to
tell peers apart. cbang remembers a few thousand addresses and forgets the
ones unused longest; a forgotten handle is `BadHandle`, never someone else.

| UDP: single packets, which may be lost, repeated or arrive out of order | |
|---|---|
| `udp_open(port)` | *can fail.* A socket on that port; 0 takes any free port (a client) |
| `udp_send(socket, addr, data, n)` | *can fail.* Send the first `n` bytes of `data` as one packet. `Busy` if the system cannot take it right now. Keep packets under about 1200 bytes; larger ones are often dropped on the way |
| `udp_recv(socket, dst)` | *can fail.* The next packet that has arrived: its length, or -1 if none is waiting. Call until -1 each tick |
| `udp_from(socket)` | the address that sent the packet last received |

| TCP: a stream of bytes that arrives complete and in order | |
|---|---|
| `tcp_listen(port)` | *can fail.* Start accepting connections on a port |
| `tcp_accept(listener)` | *can fail.* The next connection someone has made, or 0 if nobody is waiting |
| `tcp_connect(addr)` | *can fail.* Start connecting; returns the connection at once |
| `tcp_state(conn)` | `NET_CONNECTING`, `NET_OPEN` or `NET_CLOSED` |
| `tcp_send(conn, data, n)` | *can fail.* How many of the `n` bytes were taken: all, some, or 0 while connecting or when the other end is slow. Send the rest later. `IoError` once closed |
| `tcp_recv(conn, dst)` | *can fail.* How many bytes were read: 0 if nothing has arrived, -1 once the other end has closed. A stream has no packet boundaries: one send may arrive in pieces, or two together |
| `tcp_peer(conn)` | the address at the other end |

| Local sockets: other programs on the same machine, named by a path | |
|---|---|
| `local_connect(path)` | *can fail.* Connect to a program listening at that path; `NotFound` if none is. Returns a connection, used with `tcp_state`, `tcp_send`, `tcp_recv` and `net_close` like any other |
| `local_listen(path)` | *can fail.* Listen at a path; `Busy` if another program already is. Returns a listener for `tcp_accept`. Directories that are missing are made; the last of them goes again with the socket when it is closed. Only the same user can connect |
| `env_read(name, dst)` | the value of an environment variable as text; returns its length, 0 if it is not set. Many programs say where their socket is this way |

This is how a game reaches helper programs installed beside it, such as an AI
agent service: the protocol spoken over the connection is the program's
business.

```c
int sock; int server; byte packet[64]; byte got[1200];

void tick() {
    if (sock == 0) { sock = try udp_open(0); }
    if (server == 0) {
        server = net_resolve("example.com", 4000) catch (e) {
            if (e == Busy) { return; }          // still looking it up
            fail e;
        }
    }
    try put_int(packet, 0, 7);                  // what the bytes mean is the program's business
    try put_float(packet, 4, playerX);
    udp_send(sock, server, packet, 8) catch { } // a lost packet is normal; so is a refused one
    for (int i = 0; i < 100; i++) {
        int n = try udp_recv(sock, got);
        if (n < 0) { break; }
        if (udp_from(sock) == server && n >= 8) { ... }
    }
}
```

A machine behind a home router cannot be reached from outside until it has
sent something out. Two such machines can still talk directly: each learns
its own outside address from a public server, each is told the other's, and
both send. `examples/punch` does this in about a hundred lines. It is a
program's job, not cbang's.

Bytes from the network are checked like any others: a packet that is too
short, or that names an object which does not exist, produces an Error where
it is read, and nothing worse. `cbang net DIR` shows sockets and traffic.

**Other programs**: ptys

A pty is a terminal without a window: a program started in one, a shell or
anything else, believes a person sits at it. These work only if whoever
started this program allowed it, `cbang --allow pty DIR`; otherwise they fail
with `NotAllowed`. A pty is an `int` handle, kept by cbang, so what runs in it
goes on across swaps.

| Function | |
|---|---|
| `pty_open(args, n, env, m, dir, cols, rows)` | *can fail.* Start a program. `args` holds its name and arguments as `n` bytes, with a zero byte between them; `n` = 0 starts the user's shell. `env` changes its environment the same way, in `m` bytes: `NAME=value` sets, `NAME` alone removes. `dir` is where it starts (`""`: where this program was started; the home directory if it is gone). `NotFound` if there is no such program |
| `pty_read(pty, dst)` | *can fail.* What it has printed: how many bytes, 0 if nothing new, -1 once it has ended and everything was read. Read until 0 each tick; past 256 KB unread, the program waits |
| `pty_write(pty, data, n)` | *can fail.* Type `n` bytes; returns how many were taken (all, until 48 MB wait to be read). `IoError` once it is over |
| `pty_queued(pty)` | how much of what was written it has not read yet, in bytes |
| `pty_resize(pty, cols, rows, xpixels, ypixels)` | *can fail.* Tell it the terminal's size changed |
| `pty_state(pty)` | `PTY_RUNNING`, `PTY_EXITED`, or 0 for a handle that is no pty |
| `pty_status(pty)` | what it returned when it ended, 128 more than the signal that ended it, or -1 while it runs |
| `pty_pid(pty)`, `pty_dir(pty, dst)` | its process number; the directory it is in now, as text, returning the length (0 if that cannot be told) |
| `pty_close(pty)` | *can fail.* Let go of it. A program still running is told its terminal is gone |

```c
byte args[64];
copy(args, "ls");                       // "ls", zero, "-l"
args[3] = '-'; args[4] = 'l';
int p = try pty_open(args, 5, "TERM=xterm-256color", 19, "", 80, 24);
```

**The terminal**

`cbang --terminal DIR` runs a program in the terminal it is started from. It
has no window: what the user types arrives as the bytes the terminal sends,
and what the program writes goes there as it is. The terminal is *raw*
meanwhile: nothing is echoed or edited, Enter is byte 13 and Ctrl+C is byte 3,
like any other. Escape codes, keys and pictures are the program's business.
Time is real and `play` can be heard. `print` and what cbang itself says go to
`binary/terminal.log`, so they never land in the picture. A program that sleeps
(`tick_wait`) wakes when something is typed or the size changes.

| Function | |
|---|---|
| `term_ok()` | whether the program has a terminal. Without one the sizes are 0 and the calls that can fail are `BadHandle` |
| `term_cols()`, `term_rows()` | its size in cells, as it is now: look each tick |
| `term_width()`, `term_height()` | its size in pixels, or 0 if the terminal does not say |
| `term_read(dst)` | *can fail.* What was typed: how many bytes, 0 if nothing new. Read until 0 each tick |
| `term_write(data, n)` | *can fail.* Show `n` bytes; returns how many were taken (all, until 48 MB wait to be shown). Never waits |
| `term_queued()` | how many bytes have not reached the terminal yet. A program that draws often holds a frame back while the last one is still on its way; it is woken when they have gone, if there were many |
| `term_at_end(data, n)` | *can fail.* Bytes to send last, however the program ends, a crash included, 4096 at most: show the cursor again, leave the other screen |
| `term_suspend()` | what Ctrl+Z does elsewhere: the terminal is the shell's as at the end, `term_at_end` included, and the program stops until the shell continues it |
| `term_resumes()` | how often it was continued. When this changes the program's screen is gone: write again what `init` wrote, and draw all of it. `kill -TSTP` stops a program the same way |

When it ends, the terminal gets the settings it had. If the terminal goes away, the
program ends as if its window had been closed.

```c
void init() {
    byte leave[] = { 27, '[', '?', '1', '0', '4', '9', 'l' };
    try term_at_end(leave, 8);                  // back to the shell's screen
    byte enter[] = { 27, '[', '?', '1', '0', '4', '9', 'h' };
    try term_write(enter, 8);
}
```

**The clipboard**

| Function | |
|---|---|
| `clip_write(which, type, data, n)` | *can fail.* Put the first `n` bytes of `data` on the clipboard. `type` is what they are: `"text/plain"` (UTF-8), `"text/html"`, `"image/png"`. Writes in one tick are one copy in several forms, eight at most. Always allowed |
| `clip_request(which, type)` | *can fail.* Ask for what is on it; with `""` as the type, for the list of types there are, one on each line. `Busy` while an earlier request waits. Only with `cbang --allow clipboard DIR`, otherwise `NotAllowed` |
| `clip_state()` | how the last request went: `CLIP_IDLE` (none made), `CLIP_WAITING`, `CLIP_READY`, or `CLIP_NONE`: nothing of that type, or no answer within five seconds |
| `clip_size()`, `clip_read(at, dst)` | the answer's length in bytes, and as many of them, from `at` on, as `dst` holds; returns the count |
| `clip_version()` | a number that is another one once anybody has copied something else; 0 where the system does not say. Always allowed |

`which` is `CLIP_COPIED`, or `CLIP_SELECTED` for the text last selected, which
the middle button pastes on Linux; elsewhere that one is the program's own.
With no window, and under Wayland, so are both: they never touch the user's.
On macOS a picture file copied in Finder is offered as the picture it holds
(`"image/png"`, `"image/jpeg"`, `"image/gif"` or `"image/webp"`), made smaller
or turned into one of those where a program could not show it as it is.

**The window**

`window_title(text)` names the window. `window_width()` and
`window_height()` are its real pixels, and `window_scale()` how many of them make one
of the units sizes are given in (2.0 on a Retina display). `window_attention()`
asks the user to look at it, as the system does that, until they do.
`window_id()` is the number other programs know it by (X11 and macOS; 0 with
no window).

| Function | |
|---|---|
| `window_visible()` | whether any of it can be seen: not hidden, off the screen or wholly behind others, as far as the system says. A program that draws for its own sake can stop while it is false (true with no window) |
| `window_show(on)` | take it off the screen or put it there. Started with `cbang --hidden DIR`, a program has a window that nobody sees until this. On macOS it comes in sight with the first picture after this, not black before it |
| `window_opacity(a)` | how solid it is, from 0 (not to be seen) to 1. On Linux only a compositor makes it so. On macOS a window shown while it is at 0 leaves the focus where it is |
| `window_resize(w, h)`, `window_move(x, y)` | ask for another size or place, in real pixels. A window manager that lays windows out itself may not listen; `window_width()` says what became of it |
| `window_fullscreen(on)`, `window_is_fullscreen()` | Ask to fill the display at its current resolution or return to a window. The second call reports the last state from the window system. It can take a few ticks to change. With no window it stays `false`. |
| `screen_width()`, `screen_height()` | how large the desktop is, all displays together, in real pixels (0 with no window) |
| `window_min_size(w, h)`, `window_resizable(on)` | the least the user can make of it; whether they can change its size at all |
| `window_steps(w, h)` | whoever resizes it by hand does so in steps of this many pixels, counted from the least size |
| `window_class(instance, class)` | *can fail.* What window managers know its kind by, on X11 (`WM_CLASS`). They look when it comes on the screen: `cbang --class INSTANCE,CLASS DIR` gives it from the start, `--class CLASS` only the second |

`cbang --bare DIR` is for a program that is no game but a window among others:
on macOS the picture fills the whole window, with no title bar, and the system is not
asked for what games want: the screen may go dark as ever, and a compositor
keeps drawing the desktop.

A window can have **properties**, short texts by name that other programs set
and read. On X11 they are the window's own (`xprop` shows them); everywhere
`cbang prop DIR NAME [TEXT]` reads or sets one.

| Function | |
|---|---|
| `prop_set(name, text)` | *can fail.* Set one; an empty text removes it. Names are letters, digits and `_` |
| `prop_read(name, dst)` | its text, whoever set it last; returns the length |
| `prop_version(name)` | how many times something else has set it, 0 for never. Remember the number, and a new one means news |

**Arguments**: what follows `--` on the command line (`cbang DIR -- one two`)
is the program's. `arg_count()` is how many, and `arg_read(i, dst)`, which *can
fail*, copies one and returns its length. A directory can run several times
at once, each with a window and memory of its own, if each is started with
`--many`; `copy_number()` is which of them this one is, from 1 up, and
`copy_running(n)` whether there is an `n`th one now. They share
`data/`. `process_id()` is the number the system knows this one by.

`cbang --many --spare DIR` makes starting it a matter of milliseconds: it leaves
a copy waiting, hidden, its window and GPU made and its `init` run, and the next
start with the same options takes that copy and leaves another. On Linux that
is for starts on the same display and from the same login session; a start in a systemd service or
scope of its own runs as without `--spare`. `spare()` is
true while a copy waits. Then it turns false: from that tick on `arg_read`,
`env_read`, the directory and the environment of `pty_open`, and where `print` goes
are those of the start that took it, and its window is shown (unless there is `--hidden` too:
then the program shows it). So a program does in `init` what every start needs,
and the rest once `spare()` is false:

```c
bool begun;

void init() { try load_fonts(); }

void tick() {
    if (spare()) { tick_wait(-1); return; }
    if (!begun) { begun = true; try open_files(); }     // looks at the arguments
    ...
}
```

The start that took a copy stays until the program ends, returns what it
returned, and passes on a signal to end. A copy is not used once the source, its assets or
cbang itself are others than those it was started with or last had applied. It is a
copy like any other for `cbang status`, `apply` and `quit`.

**The program's own source**: the files under `changeable/`

A running program can read and write the files it is made of and have them
applied to itself, exactly as `cbang apply` would from outside. With the
network this lets one program hand new code to another.

| Function | |
|---|---|
| `source_read(name, dst)`, `source_size(name)` | *can fail.* As `asset_read`; `name` is relative to `changeable/` (`"main.cbang"`, `"assets/sky.wgsl"`) |
| `source_write(name, src, n)` | *can fail.* Create or replace a file |
| `source_remove(name)` | *can fail.* Delete a file; `NotFound` if there is none |
| `source_apply()` | *can fail.* Start applying what is in `changeable/` now. The compiler runs beside the program, so this returns at once; `Busy` if an apply is still under way |
| `source_state()` | `SOURCE_IDLE` (never asked), `SOURCE_APPLYING`, `SOURCE_APPLIED` or `SOURCE_REFUSED` |
| `source_message(dst)` | what the compiler said about the last apply (its errors, if it was refused); returns the length |

A refused apply changes nothing: the program keeps running the code it had,
and the files stay as written until it writes them again.

**The process**: `quit()` ends the program, the same as its window being
closed: the tick under way runs to its end, and no other begins. It never
fails, and works with no window too.

A program that asks `closing()` in its ticks has one more tick when it is being
ended from outside, by its window's closing, `cbang quit` or a signal, and in
that one it is true: the place to save. Not after its own `quit()`, which it
knows of. `exit_status(n)` is what `cbang` returns to whoever started it, 0
to 255, once it has ended.

`restart()` starts the program again as on a fresh start, with the code it
has now, in the same process and window: once the tick under way has run to
its end, its memory is replaced by new memory (every global at its default,
every pool empty), everything it held in the floor is let go (GPU objects,
sockets, connections and listeners, addresses, ptys, decoders, Opus
coders, the microphone, properties; the
canvas goes back to its first size, without antialiasing; the pointer is no longer captured, and is
shown), and `init` runs. Its `data/` files are kept, so a program saves
first and reads its save again in `init`. The window keeps showing the last
frame until the program draws a new one, as at a start it keeps the boot
picture. The assets stay those of the running version, sound already queued
plays out, and `time_ms()` keeps counting from the process's start. It never
fails, and works with no window too; a `quit()` in the same tick wins.

**Other**: `print(...)` for strings and values, and the usual functions on
`min(a, b)` and `max(a, b)` take any two numbers that `a < b` takes, and give the type that `a + b` has.
A function of your own with that name is the one that is called.

`float` and `double`: `sqrt sin cos tan asin acos atan atan2 pow exp log log2 fmod floor
ceil round trunc fabs fmin fmax cbrt hypot`, with `abs` for `int` and `long`.

Bits of whole numbers: `clz(x)` and `ctz(x)` count the zeros above the highest and below the lowest
bit that is set, 32 or 64 (as wide as `x` is) for 0; `popcount(x)` counts the set bits; `byteswap(x)`
turns the bytes round. What is smaller than an `int` counts as one.

Input can also be given from outside, for testing and automation:
`cbang key DIR KEY_F5 1`, `cbang mouse DIR X Y`, `cbang button DIR MOUSE_RIGHT 1`,
`cbang wheel DIR DX DY` and `cbang type DIR TEXT`.

## Changing a running program

Edit the source, then run `cbang apply DIR`. The change is compiled against
the running program and swapped in between two ticks. `apply` then waits half
a second and reports whether the new code is returning Errors.
[LIVE.md](LIVE.md) is the working method for doing this while someone plays.

With several copies running (`--many`), `apply` changes them all, each at its
own moment, and none loses its memory. Commands for one copy name it `DIR@N`,
as `cbang status DIR` lists them.

- **Code only:** memory is untouched, unless there is a
  `changeable/migrate.cbang`, as when what a value means has changed.
- **New field or global:** existing objects get its default.
- **Removed field, global or type:** dropped.
- **Reordered fields, renamed files:** no effect. Enum values follow their
  member names.
- **Assets:** part of the same change. They switch on the same tick as the
  code; if the code is refused, so are they.
- **A floor function newer than the running cbang:** refused, by name, with
  nothing changed. The floor is part of the process that holds the game, so a
  game started before a function existed needs a [runtime upgrade](UPGRADE.md)
  (`cbang upgrade DIR`) or a fresh start to use it. Everything else in the newer
  cbang still applies to it.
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
everything that carried over by name. A migration can use checked pure
helpers and follow handles in the read-only old graph. A migration cannot
use `unsafe` code or call a `tick` that has phases. Helpers and constants
defined in `migrate.cbang` are visible only in that file. An explicit rename
such as `migrate state.points to score;` preserves a compatible value.
[MIGRATIONS.md](MIGRATIONS.md) covers renaming whole pools, changing edges
and converting embedded values. If any conversion fails, the swap is refused
and nothing changes. A successful apply moves the file into `binary/`.

A change that moves the memory's layout runs a build made for migrating from
the old layout. A fresh start of the same source loads another build, so after
such a swap `apply` makes that one too, in the background at the lowest
priority (on a Mac, on the cores the game does not use), and returns without
waiting for it. `cbang build DIR` makes it on demand, says how long it took or
that it was already built, and is what to run before handing a program over to
be started: the start then loads it at once instead of compiling. Builds of one
program take turns.

Ordinary builds compile C at `-O2`, normally one group per logical CPU
with about 256 KB or more in each. From a megabyte of functions up, a
program without C includes can use groups as small as 128 KB if at
least half the logical CPUs would otherwise sit idle. Very large
programs can use two or three groups per CPU so a small edit rebuilds
less. Functions from a file stay together where they fit. Small functions
are copied into the groups that call them for inlining. Large programs
without C includes give each group just the declarations and copies it
uses. A helper that would be copied many times or bring many others
along may be compiled just once. With many files, their paths give
the initial groups, so a small edit usually leaves unrelated groups in
the cache. If one group has much more C to compile than others, cbang
moves files to even out the work, counting the copies they would need.
The whole C is kept in `binary/`. If compiling in pieces puts the stack
bound over the limit, cbang tries again as one file.

`CBANG_LIGHT=1` makes a light build for repeated changes and tests. It runs
the same program at `-O1` and may run more slowly. Many smaller pieces
share tables of offsets and error locations. In a large program, neighbouring
short files in the same directory can compile together. Changes of layout and
lines can often rebuild just the tables. Each build kind has its own version.
A running program already on this source keeps its current build.

A program can opt in by including a file named
`changeable/.cbang-light-tests`. With it, `cbang check`, an `apply` without
a running copy, and `--headless` runs default to light builds. Windows,
`--terminal`, `cbang build` and runs with `CBANG_PROFILE_CLOCK` still
default to optimized builds. A live `apply` defaults to light when all
target copies request light edits in their status. Explicit `CBANG_LIGHT=0`
or `CBANG_LIGHT=1` takes precedence. To prebuild a light test, set
`CBANG_LIGHT=1` for both build and run.

`CBANG_JOBS=N` sets the parallelism of a build and the number of groups
to try even for a small ordinary build. By default a light build uses up
to half the logical CPUs, rounded up. On Linux, unless `CBANG_JOBS` is set,
the compiler also estimates how many pieces fit in the available memory,
including a cgroup v2 limit. This changes only how many run at once.
A compiler killed by SIGKILL gets one more try alone.
Builds sharing a cache also share
a limit of one compiler per logical CPU for generated C, up to 64.
Set `CBANG_TOTAL_JOBS=N` alike for all those builds to choose another limit.
Turning off the cache disables the shared limit.

Every index, range, handle and divisor is checked as the program runs. With
`use proofs;` once in the program, the compiler leaves out the checks that it
can prove cannot fail, and counts the rounds of a loop before it where it knows
them. The program does the same, somewhat faster, but relies on those proofs being
right. `CBANG_PROVE=1` does this to a program that does not say so, `CBANG_PROVE=0`
makes every check of one that does. `CBANG_PROVE=test` makes them all and ends the
program with `unproven: file:line:column` if one fails that was proven, which is a
bug of cbang: run a program's tests that way before it says `use proofs;`. Each is a
version of its own. `CBANG_PROVE=say cbang emit` lists the checks that stay.

What the C compiler makes is kept in `~/.cache/cbang/cc`, by the hash of the
whole C text, the flags and the compiler, for every program and checkout on
the computer: the same piece is compiled once. `CBANG_CACHE=DIR` puts it
elsewhere, `CBANG_CACHE=off` keeps nothing, and `CBANG_CACHE_MB` is its limit
(2048), beyond which what was unused longest is deleted. All of it can be
deleted at any time. `CBANG_CC` names the C compiler. Otherwise cbang uses
`cc`, or an executable `~/.config/cbang/cc` for programs without C files.
A wrapper that sends compilations elsewhere must also handle queries and
link commands with the same compiler so cbang can identify it correctly.

On Linux, a large light build of safe C! with the default `cc` tries
`ld.lld` if installed, then the ordinary linker if that fails. It leaves
`CBANG_CC` and personal wrappers in charge of their own linker.

## Scheduling frame work

Write `use scheduler;` once in the program. The compiler includes
[the scheduler](lib/scheduler.cbang) as checked Cbang source. Its state
survives code swaps. Every tick call `try schedule_begin(60, 500);` to give
work up to 60% of a frame measured from the scheduled refresh, reserving
500 microseconds for collecting results. Adjust both values for your game.

- For a resumable job, check `try schedule_yield()` at safe stopping points.
  It checks elapsed time and the current worker's remaining budget.
  `schedule_reserve` keeps one fifth of the initial share for collecting
  results. Keep progress in ordinary data.
- To schedule unsplittable units, keep an integer estimate for each kind of
  job. `try schedule_batch(estimate, held_us, limit)` returns how many fit
  while allowing for later work. Record the start with `tick_us()`, then
  assign `estimate = try schedule_sample(estimate, start, count);` after
  doing the work. The first job with no reservation can always make progress.
  Call `try schedule_ran();` for work without a cost estimate.
- For batches whose cost varies with the available cores, keep a
  `ScheduleCost cost;` and call `try schedule_capacity(cost, limit)`.
  The first batch measures one unit. Immediately before the work take
  `ScheduleCost start = try schedule_mark();`. Afterward assign
  `cost = try schedule_measure(cost, start, units);` with the actual number
  processed. Later batches use both elapsed time and the busiest core's
  work, leaving room for uneven distribution.
- `try schedule_next(rotation, slot)` returns the lane to run, or −1 when
  it is time to stop. After the first lane it checks the deadline and leaves
  enough execution budget for a lane as large as the largest so far this turn.
  These are estimates. The hard budget remains in force. `budget_left()`
  reads the current phase or tick budget, clamped to 0 through 2,147,483,647.
- `try schedule_lane(rotation, slot)` returns the lane without those checks in slot
  0 through N−1. Put the lane numbers 0 through N−1 into a nonempty
  rotation array, duplicating those that should receive more first turns.
- `try schedule_round(round)` allows another round while time remains.
  Headless ticks have no elapsed time and allow one round.
- End with `try schedule_end();`. `schedule_overruns` counts overruns of
  more than 1 ms. The tick's ordinary execution budget still applies.
