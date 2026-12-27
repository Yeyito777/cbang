# Unsafe code

For the parts of a program that must be as fast as C: an interpreter's loop, a
parser, a codec, layout. Everything else is better off without it.

```c
unsafe int sum(const int* p, int n) {
    const int* end = p + n;
    int s = 0;
    while (p < end) { s += *p; p++; }
    return s;
}

int numbers[1000];

void tick() {
    int s = 0;
    unsafe { s = sum(numbers, 1000); }
    print(s);
}
```

Nothing checks this code. A wrong pointer or index can crash the program or
damage its memory, and a loop that does not end hangs it. It runs only in a
program started with `cbang --allow unsafe DIR`; `check` and `build` work
without that. A program with no unsafe code is not affected by any of this.

It can be changed while it runs like all other code, and so can the memory it
works on, with [limits](#changing-the-program-while-it-runs) where pointers are kept in it.

## Where

- `unsafe { ... }` is a statement. It can be anywhere, also in `tick`.
- `unsafe T name(...) { }` is a function. It is called from unsafe code only.
  **It cannot fail:** it returns its value directly, without an Error beside
  it, so `try` and `fail` are errors in it. Give back something that says so
  (`-1`, `null`), or set a global.
- An ordinary function that fails is called with `catch` in an unsafe
  function, and with `try` or `catch` in an unsafe block of an ordinary one.

## What is not checked

In unsafe code an operation that would need `try` or `catch` elsewhere can
stand alone, and is then not checked:

- `a[i]`, of an array, a view or a growable array;
- `h.field` through a handle;
- `a / b` and `a % b` of integers;
- loops spend no [budget](LANGUAGE.md#budget), and an `unsafe` function has no
  depth limit. `depth(N)` in front of it says how deep it goes, for the
  compiler's sum of the stack;
- `(int)x` and `(long)x` of a `float` or `double` are the processor's, whatever
  that gives for a number that does not fit.

With `try` or `catch` they are checked as ever: `int v = a[i] catch 0;`. Only the address
`&a[i]` that a call is given is not, since nothing is read there: in `f(&d[0], len(d)) catch -1`
the `catch` is for `f`, and `d` may be empty.
Allocation, `push` and every call to the floor always need one.

`unsafe byte buf[4096];` declares a local that is not cleared first.

## Pointers

`T*`, `const T*` (read only), `T**` and `void*`:

| | |
|---|---|
| `&x`, `&a[i]`, `&s.field`, `&h.field` | the address of something in memory |
| `*p`, `p[i]`, `p.field` | what it points to |
| `p + n`, `p - n`, `p += n`, `p++` | steps over elements |
| `p - q` | how many elements lie between, a `long` |
| `p == q`, `p < q`, `p == null` | comparisons |
| `(T*)q`, `(T*)n`, `(long)p` | casts between pointers and with `long` |
| `(T*)h` | the object of a handle |
| `sizeof(T)` | an `int` |
| `view(p, n)` | the `n` elements from `p` as a view, at most 2^30: the compiler relies on it |

`const T**` leads to pointers that can be changed, to `T`s that cannot; `const T* const*`
to pointers that cannot either, and `const T* const[] list` is a view of such, as a parameter.

An array or a view is the address of its first element where a pointer is
wanted, and text that of its first byte, with a zero after the last. `*(long*)&d`
is the bits of `d`, and so is `double_bits(d)`; `bits_double(n)` goes back.

## Pointers in memory

A field, a global or a local can be a pointer. Holding and comparing one is ordinary
code; following it is not.

```c
struct Node { Node* parent; Node* next; const byte* text; int tag; }
Node* root;

unsafe Node* node_new(Node* parent, int tag) {
    Node* n = new Node[1];
    n.parent = parent;
    n.tag = tag;
    return n;
}
```

| | |
|---|---|
| `new T[n]` | room for `n`, as a `T*`: zeros, or the defaults a struct has. `null` if there is no memory |
| `resize(p, from, to)` | the same with another length, perhaps elsewhere; what is added is new. `null` if there is no memory, and then `p` is as it was |
| `free p;` | gives it back |

This is C's `calloc`, `realloc` and `free`: just as fast, and C may free what
`new T[n]` made. It does not count towards `CBANG_MEM_MB`. `new T` without a
number is a [handle](LANGUAGE.md) to a pooled object, as ever.

### Changing the program while it runs

A change can move any memory as long as the runtime knows every reference
to it. It cannot know every pointer. So in a program that has one in its
memory **nothing a pointer may point to moves**: structs the program uses
through a pointer, globals and pooled objects it takes the address of. The
rest is as free as ever.

- Code: anything.
- A **new field** in such a struct goes into its spare room, wherever it is
  written. A struct of 128 bytes or more has some, an eighth of its size; a
  smaller one only what alignment leaves. It starts as zero in the structs that
  exist, so it cannot have a default.
- A field that is gone leaves a hole, and the others stay.
- New globals: any. A global nothing points to can also change its type and
  length.
- Enums: new members at the end.

What does not fit is refused by `apply`, which names it, and the program goes on
as it was. Starting it again takes any change. A struct that memory from
elsewhere is cast to (`(Node*)malloc(n)`) gets no new fields either while it
runs, for nobody knows what lies in its spare room: use `new`.

If nothing in memory is a pointer, a change can move everything, and `cbang
upgrade` works. Indexes and handles do that; a chain of them costs about a
quarter more time than a chain of pointers.

## C functions

```c
link "m";
extern double cbrt(double x);
extern int snprintf(byte* dst, long n, const byte* format, ...);
extern void c_free(void* p) = "free";
extern int __builtin_ctz(int n);
```

`extern` declares a C function by its name, `= "name"` one that goes by another
name here. `link` names a library it is in; C's own needs none. Write the types
as they are in C: `int`, `long`, `float`, `double`, `byte` (`char`), `bool`,
`uint`, `ulong` (`size_t`), `short`, `ushort`, pointers, and structs with the same fields in the same order. Nothing compares the
declaration with C's. In a program with [C files](CFILES.md), `include "x.h";` reads
the header instead.
`const char*` is `const byte*`. Text from C ends with a zero, as text here does
when there is room for one.

Names that start with `__builtin_` are the C compiler's own. `memcpy`, `memset`,
`strlen`, `sqrt` and others it knows are compiled into the place that calls them.

## With the rest of the language

- `parallel` jobs may hold unsafe blocks. The [checker](PARALLEL.md) does not
  see what a pointer reaches or a C function does: that two jobs keep out of
  each other's way is your word. `parallel` itself is not for an unsafe
  function, which could not pass on its Error.
- `migrate` and `cbang_prewarm` cannot use it. `init`, `tick`, an island's entry
  and a registry's functions are ordinary functions that may hold unsafe blocks.
- `cbang status` and the rest work as before. After a crash the program's memory
  is gone.
