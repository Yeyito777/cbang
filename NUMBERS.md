# 64-bit numbers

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

- Decimal integer literals with an uppercase `L` range from
  `-9223372036854775808L` to `9223372036854775807L`. Hexadecimal literals
  with `L` supply up to 16 digits of bits. `0xFFFFFFFFL` is 4294967295,
  `0xFFFFFFFFFFFFFFFFL` is -1.
- A decimal literal ending in `d` or `D` has type `double`, including `1d` and
  `1e-9d`. An unsuffixed decimal fraction still has type `float`. Writing
  `double x = 0.1;` widens a value already rounded to float precision.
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

## Live changes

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
