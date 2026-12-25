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

It can be changed while it runs like all other code, and so can the layout of
the memory it works on.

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

With `try` or `catch` they are checked as ever: `int v = a[i] catch 0;`.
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

An array or a view is the address of its first element where a pointer is
wanted, and text that of its first byte, with a zero after the last. `*(long*)&d`
is the bits of `d`, and so is `double_bits(d)`; `bits_double(n)` goes back.

**Memory cannot hold a pointer.** They are locals, parameters and results, never
a field or a global, because a change that adds a field moves what they point
to. Keep an index or a handle in memory and take the address where you use it:

```c
struct Frame { int pc; int base; }     // where in `code` and `stack`
...
const int* pc = &code[f.pc];           // for as long as the loop runs
...
f.pc = (int)(pc - code);               // put away
```

This costs nothing that can be measured: the loop works on the locals. Memory
that C hands out does not move; keep its address as a `long`.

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
`uint`, `ulong` (`size_t`), `short`, `ushort`, pointers, and structs with the same fields in the same order. A field that is a
pointer there is a `long` here. Nothing compares the declaration with C's.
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
