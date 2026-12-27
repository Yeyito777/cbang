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

## C and C! in one program

A `.cbang` file that includes a C header knows what is in it, and what it
exports C can call. So C can be rewritten a file at a time: `png.c` goes,
`png.cbang` comes, and `png.h` and everybody who uses it stay as they are.

```c
// image/ppm.h
typedef struct Image { int w, h; unsigned char *rgb; } Image;
typedef struct Reader Reader;
bool ppm_size(const uint8_t *data, size_t n, Image *out);
Reader *reader_new(void);
int reader_feed(Reader *r, const uint8_t *data, size_t n);
void reader_free(Reader *r);
```
```c
// image/ppm.cbang
include "ppm.h";

module Ppm {
    error Short;
    struct Reader { int seen; int lines; }

    int number(const byte[] d, int at) {
        int n = 0;
        for (int i = at; i < len(d) && try d[i] >= '0' && try d[i] <= '9'; i++) n = n * 10 + try d[i] - '0';
        return n;
    }

    export bool ppm_size(const byte[] d, Image& out) else false {
        if (len(d) < 7) fail Short;
        int w = try number(d, 3);
        unsafe { out.w = w; }
        return true;
    }

    export Reader* reader_new() else null { Reader* r; unsafe { r = new Reader[1]; } return r; }
    export int reader_feed(Reader& r, const byte[] d) else -1 {
        for (int i = 0; i < len(d); i++) if (try d[i] == '\n') r.lines++;
        r.seen += len(d);
        return r.lines;
    }
    export void reader_free(Reader* r) { unsafe { free r; } }
}
```

### What a header gives

`include "x.h";` finds the file as `#include "x.h"` in a C file beside it would,
the system's too (`include "math.h";`). The file then has

- C's **functions** and **variables**: used in `unsafe` code;
- its **structs**, unions and typedefs by their names. In unsafe code everything
  can be done with them. In ordinary code a struct of C's behind a `T&` or in a
  view can be read, `b.kind` or `try b.rows[i]`, and copied. Writing to one is
  for unsafe code, because C trusts what is in there. A local of such a type is
  the function's own to write. C!'s memory holds pointers to them, not the
  structs themselves;
- **constants**: enum members, and macros that come to a number or a text;
- **macros with arguments**, called like functions in unsafe code. Say the type of
  what they give, `(int)MAX(a, b)`, unless the macro does so itself: `((T)...)`.
- **vectors**: after `include "emmintrin.h";` unsafe code has `__m128i`, arrays of
  them and pointers to them, and C's functions for them. `_mm_srli_si128(x, 8)`
  gets its constant. On arm64 Linux, `include "arm_neon.h";` gives the NEON
  types, such as `uint8x16_t`, and functions such as `vqaddq_u8(a, b)`.

`text(p)` in unsafe code is a view of C's text, up to its zero, and empty for
`null`: `equal(text(u.host), "localhost")`.

Each file has only the headers it includes. A name of the program's own comes
before one of C's.

`0.1` is a `float` in C! and a `double` in C. In such a file it cannot become a
`double` unseen, as in `x * 0.1` with `double x`: write `0.1d`, or `0.1f` if the
float is meant. `0.5` and `1000.0` are the same in both, and need neither.

A struct that the header only names (`typedef struct Reader Reader;`) and that
a C! file including it defines is one type, in a module too: C has pointers to
it, C! knows what is in it. Two structs cannot claim one name.

### Functions that C calls

`export` in front of a function gives it to C under its own name. If a header
that the file includes declares it, any file can call it, and the two must
agree. Without one it is the file's own, as a `static` is: something to give to C
as a function pointer.

| C | C! |
|---|---|
| `const uint8_t *data, size_t n` | `const byte[] data`: one parameter, a view |
| `const void *data, size_t n` | `const byte[] data` |
| `const char *const *list, size_t n` | `const byte* const[] list`, or `const byte* const* list, ulong n` |
| `const char *s`, with no length behind it | `const byte[] s`: up to its zero |
| `T *out` | `T& out`, or `T* out` as it is |
| `const char *s` as it is, also one that may be `NULL` | `const byte* s` |
| `int`, `unsigned`, `long`, `size_t`, `bool`, `double` | `int`, `uint`, `long`, `ulong`, `bool`, `double` |

C knows no Errors, so what returns something says what C gets instead: `else
false`. It is a constant. An Error that ends there is counted, and `cbang
errors` shows it. That is also what C gets for a `NULL` where there is a `T&`,
and for one with a length where there is a view.

- An export can be called **on any thread**. So it uses no globals of the
  program; the compiler refuses them. `main export` says that only the
  program's own thread calls it. Then it may use them, and a call from another
  thread gets the `else`.
- Every call has a [budget](LANGUAGE.md#budget) of its own, a tick's, and
  a depth of its own. `budget(N) export` gives another one.
- `unsafe export` has neither, and cannot fail: it needs no `else`.
- Its name without a call is a function pointer: `item.changed = item_grow;`.

`extern` declares what no header does. For a function that another C! file
exports none is needed.

### From x.c to x.cbang while the program runs

Take the one away, put the other there, `cbang apply`. Everybody who has a
pointer to one of its functions calls the new one. A global of `x.cbang`, also
one in a module, begins with the value of the `static` of that name in `x.c`.
A struct that was C's and is C!'s now stays as it is in memory. All this works in
the other direction, too. Refused is

- a static and a global of one name and different types;
- a static whose address the C has given away;
- a struct that is not the same in both. New fields go into the spare room, as
  ever.

A static that has no global of its name is left behind, and `apply` says so.

## Tests: `cbang --main`

```
cbang --main FILE.c [MORE.c ...] DIR [-- ARGS]
```

runs `main` of a C file that is no part of the program, with the code of the
program in DIR, its C and what its C! exports. `init` and `tick` are not called.
What the files bring themselves is used in place of the program's: a stub for a
function in another file. The flags are those of `c.flags`; `CBANG_MAIN_FLAGS`
adds some, for these files only.

cbang ends as `main` does. 126 means that something did not compile, and 128+N
that signal N ended it. Any number can run at once.

The library that this makes is kept in `binary/c`. As long as nothing changes
that it was made of, the next run needs neither compiler nor linker. That is
known from the program's own files, and from the time and size of every other
one: the files on the command line, all headers they and the program include, the
compiler and cbang. One library is kept for each `main` and its flags. It goes
when there is a newer one, or when nothing has run it for a day.
With `CBANG_CC="cc -fsanitize=address,undefined"` and a cbang built that way they
run under the sanitizers.
