# Numbers

`int`, `float`, `bool` and `byte` are in [LANGUAGE.md](LANGUAGE.md#types). This
is about the others: `long` and `double`, and [the unsigned and short
ones](#unsigned-and-short).

Use `long` for a signed 64-bit integer and `double` for a 64-bit floating-point
number. Both occupy eight bytes. They work in constants, fields, arrays, views,
function arguments and results, and can be printed or inspected with `cbang dump`.

```c
const long SECOND = 1000000000L;
const double STEP = 1.0d / 120.0d;
long elapsed;
double position;

long magnitude(int n) {
    return abs((long)n);          // even -2147483648 has a positive magnitude
}

void advance(double speed) {
    position += speed * STEP;
    elapsed += SECOND / 120;
}
```

## Choosing the width

- Unsuffixed decimal integers range from `-2147483648` to `2147483647`.
  Write `2147483648L` or `2147483648u` for the positive value. Hexadecimal
  literals without a suffix supply up to eight digits of bits, so `0x80000000`
  is `-2147483648`. An unsuffixed hex literal widened implicitly to `ulong`
  supplies its 32 bits with zeros above them. The same literal widens to
  `long` as a signed `int`, so `ulong u = 0xFFFFFFFF;` gives 4294967295 and
  `long n = 0xFFFFFFFF;` gives -1.
- Decimal integer literals with an uppercase `L` range from
  `-9223372036854775808L` to `9223372036854775807L`. Hexadecimal literals
  with `L` supply up to 16 digits of bits. `0xFFFFFFFFL` is 4294967295,
  `0xFFFFFFFFFFFFFFFFL` is -1.
- A decimal literal ending in `d` or `D` has type `double`, including `1d` and
  `1e-9d`. An unsuffixed decimal fraction still has type `float`. Writing
  `double x = 0.1;` widens a value already rounded to float precision.
- In `a * b + c` the product rounds to its own precision before the addition,
  both in constants and at run time.
- Operators use the types of their operands. For example, `long n = a * b;`
  multiplies two `int` variables at 32 bits. Write `(long)a * b` to multiply
  at 64 bits. A `byte` takes part in arithmetic as an `int`.
- An `int` widens to `long`, `float` or `double`. A `float` or `long` widens to
  `double`. Mixing `long` and `float` also gives `double`. Conversion to
  floating point can round large integers. All integers through 2^53 in
  magnitude fit exactly in a `double`.
- The existing math functions such as `sqrt` and `pow` use double precision
  when any argument is `double` or `long`. Integer `abs` preserves its width.
- `long` and `double` remain available as variable names. A user-defined type
  with the same name takes precedence in declarations. To cast a negative
  operand write `(long)(-x)`. The expression `(long) - x` keeps its original
  meaning of subtraction from a variable named `long`.

## Boundary cases

Long arithmetic wraps modulo 2^64. Negating the smallest long, taking its
absolute value or dividing it by -1 gives the smallest long again. Its
remainder by -1 is zero. As with `int`, division truncates toward zero,
and integer division or remainder by zero returns `DivByZero`. Use `try` or
`catch` unless the divisor is a known nonzero constant. Shifts use the low
six bits of the count for a long operation. Right shifts extend the sign.

Narrowing needs an explicit cast. Casting a `long` to `int` or `byte` keeps
the low 32 or 8 bits. Array indices and lengths still take `int`. Check the
range before narrowing a large index. Casting a floating-point value to
`int` or `long` truncates toward zero, saturates at either end and maps NaN
to zero. A `double` beyond the finite range of `float` converts to signed
infinity with `(float)`.

## Unsigned and short

| | bytes | |
|---|---|---|
| `uint` | 4 | 0 to 4294967295 |
| `ulong` | 8 | 0 to 18446744073709551615 |
| `short`, `ushort` | 2 | -32768 to 32767, 0 to 65535 |
| `sbyte` | 1 | -128 to 127 |

`short`, `ushort` and `sbyte` are for memory, as `byte` is: they take part in
arithmetic as an `int`, and storing keeps the low bits. A constant that fits is
stored as it is, everything else with a cast: `s = (ushort)(s + 1);`, or `s += 1;`.

`uint` and `ulong` calculate modulo 2^32 and 2^64. Division, remainder, `>>` and
comparisons take them as the positive numbers they are. Literals end in `u` or
`uL`: `2166136261u`, `0x8000000000000000uL`.

An `int` and a `uint` do not mix: neither type holds the other's values, so
cast one. The same goes for `long` and `ulong`, and `int` and `ulong`. What can
stand beside an unsigned value without a cast:

- a whole constant that is not negative, and a hex literal for its bits:
  `h >> 3`, `h & 0xFFFFFFFF`;
- a `byte` or a `ushort`: `h ^= text[i];`;
- the count of a shift, of any whole type;
- for a `uint`: a `long`, `ulong`, `float` or `double`, in which the calculation
  then happens.

`(uint)x` and `(ulong)x` of a whole number keep its low bits; of a `float` or
`double` they go to the nearest end where it does not fit, and NaN to zero. A
`uint` can index an array; beyond its end is `OutOfBounds` as ever.

## Live changes

These kinds in a global or a struct need a holder with floor level 32 or later.

Local 64-bit calculations compile into the program. Storing a `long` or
`double` in a global or struct requires a holder with floor level 19 or
later. An older holder refuses the change and keeps its program. As with
other schema changes, a new field gets its default. A change in field type
needs an explicit migration, even when the conversion widens.

```c
migrate state(old, new) {
    new.elapsed = (long)old.elapsed * 1000000L;  // int milliseconds to long nanoseconds
    new.position = old.position;                 // float to double
}
```
