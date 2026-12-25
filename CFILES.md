# C files

C can be part of a program: every `.c` file under `changeable/` is compiled
with the program, as fast as C is anywhere, and changes with it while it runs.
It is for a program that exists in C already, an engine or a browser, and
wants to be live.

```
changeable/
  main.cbang
  c.flags
  sim/sim.c
  sim/sim.h
```
```c
// main.cbang
link "z";
extern void sim_start();
extern void sim_step(double dt);

void init() { unsafe { sim_start(); } }
void tick() { unsafe { sim_step(1.0 / 60.0); } }
```

This C can do anything, so the program runs only with `cbang --allow unsafe
DIR`, like one with [unsafe code](UNSAFE.md); `check` and `build` work without.
Only on Linux yet. A program without C files is not affected by any of this.

## What is compiled

- The C is gnu11, and `cc` compiles it (`CBANG_CC` names another). `#include
  "x.h"` is found beside the file or from `changeable/`, and everything a file
  includes that way is part of the program: names end in `.h`, `.inc`, `.def` or
  `.c`. `__CBANG__` is defined.
- `main` is not called: the program is `init` and `tick`. Constructors run
  once, when the code that has them is first loaded; destructors do not run.
- `link "z";` in a `.cbang` file names a library. It has to be a shared one: a
  static one would be in every version of the program anew, with memory of its
  own. `CBANG_LDFLAGS` says where this machine has its libraries.
- `extern const char cb_code_id[];` is the running code's name, as `cbang
  status` says it after `code=`.

`changeable/c.flags` has the flags, a line for all files or for one file or
directory:

```
-O2 -DNDEBUG                    # every file
sim/fast.c: -O3 -mavx2
skip tools                      # not part of the program
cleared pool_get                # returns memory that is all zeros
```

`-D -U -I -O -f -m -W -std= -pthread` and `-g` can be given. With `-g`, moving a
line counts as a change.

Each file is compiled apart and kept in `binary/c`, so a change to one file
compiles one file.

## Changing the program while it runs

C may have pointers anywhere, so **no memory of it moves**: a change gives the
program new code, and leaves everything that is there where it is. It happens
between two ticks and takes well under a millisecond, however much memory
there is.

| A change to | |
|---|---|
| a function | anything. Pointers to it call the new one, wherever they are kept |
| a function that is gone | pointers to it call the last one there was |
| what a function that is called through pointers takes or returns | refused if the program has threads |
| a variable, or a `static` in a function | it keeps its value, also when it moves to another file. New ones start as written |
| how a variable starts | nothing changes in the running program, and `apply` says so |
| a variable's type | refused; an array can grow by half |
| a constant | it is new for the new code; one that is known by its address changes where it is |
| a table of constant structs | elements can change and new ones go at the end |
| a new member of a struct | it goes into the struct's spare room, wherever it is written, and is zero in those that exist |
| a member that is gone, or the order of members | the others stay where they are |
| a member's type | refused, unless the bits mean the same (another pointer, signed or not) |
| an enum | new members at the end, or before a last one that counts them |

What cannot be done is refused before anything changes, and `apply` says what
it was. Starting the program again takes any change.

A thread goes on in the code it is in until it calls something through a
pointer or returns. So a thread's loop should call its work through a pointer
if it is to change with the rest.

Changes to `.cbang` files are as ever. `cbang upgrade` is refused, for C's
memory cannot move to another process.

### Spare room

A struct of 32 bytes or more has room for new members: an eighth of its size,
at least 16 bytes. The room costs memory, and so time, where there are many of
one kind close together. So these have none:

- structs that lie in arrays, and what is in them;
- packed structs and those whose size is asserted (`_Static_assert(sizeof(T) ==
  64, "")`) or is part of a file or a protocol;
- unions, and structs that end in an array without a length.

A struct can say it itself:

```c
#ifdef __CBANG__
#define ROOM(n) __attribute__((cb_room(n)))
#else
#define ROOM(n)
#endif

struct Page { ... } ROOM(256);      // many more members will come
struct Node { ... } ROOM(0);        // there are millions
```

Even without room the bytes that alignment leaves at the end are used.

A new member is only given where it will be zero. That is so for `calloc`, for
variables, and for `malloc(sizeof(T))` and its like, where the compiler clears
the room. For memory whose origin it cannot see, it refuses, and names the
place: use `calloc` there, or say `cleared name` in `c.flags` if the function
that returns it clears it.

### What to know

- Pointers into tables that nobody compares may be to an old copy, and stay
  good: what was loaded once is never unloaded. A string literal is another one
  in new code, so compare what it says and not where it is.
- The address of a label (`&&name`) holds only in the function's code as it is
  now. It can stay in locals and in constant tables of the function that has the
  label; where it would go anywhere else the file is refused, with the line. Keep a number there
  and look the address up in a table.
- A change costs memory for what is never unloaded: tables of pointers and
  what the program wrote (a browser of 600,000 lines: 0.6 MB). On the disk the 20 newest
  versions stay.
- Reading a variable of the program from a thread while a change writes a
  constant in place gives the old value or the new one for each word of it.
- `offsetof` and `sizeof` give what is so in the running program, which can
  differ from what a fresh start would have.
