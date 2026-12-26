# Parallel array indexes

In a [parallel loop over numbers](LANGUAGE.md#more-than-one-core), one job
can write several elements of the same global array. For example, each job
can produce a pair of samples.

```c
float samples[2048];

void mix_pair(int frame, float left, float right) {
    int base = frame * 2;
    try samples[base] += left;
    try samples[base + 1] += right;
}

void mix(int n) {
    parallel for (int i = 0; i < n; i++) {
        try mix_pair(i, 0.5, 0.25);
    }
}
```

Both bounds of a parallel range are evaluated once before the jobs start.
The upper bound cannot refer to the job index.

A job can reread either sample. If another job could write the sample being
read, the compiler refuses the loop. Indexing still needs `try` or `catch`
and still returns `OutOfBounds` if the index is outside the array.

## What the compiler proves

For each global array written by the loop, the compiler looks at **all**
reads and writes. Each first index must have the form `stride * i + offset`.
The stride is a single nonzero constant for the array. Offsets may differ,
but the largest minus the smallest must be less than the absolute stride.
This gives each job a separate interval. For instance, `a[i + 1]` alone is
fine. Writing both `a[i]` and `a[i + 1]` would overlap the next job.

Integers wrap at 32 bits. The compiler checks that the greatest possible
distance between job numbers, times the absolute stride, plus the spread
of offsets is less than 2³². Thus two jobs' indexes differ by more than
zero and less than one full wrap. Unknown loop bounds are taken at the
extremes of `int`. Starting at zero, pairs work even with a variable upper
bound. For wider records, use a constant limit and skip unused jobs.

```c
parallel for (int i = 0; i < 1024; i++) {
    if (i >= n) { continue; }
    try rgb[3*i] = 255;
    try rgb[3*i + 1] = 0;
    try rgb[3*i + 2] = 0;
}
```

The compiler follows integer constants, addition, subtraction, multiplication
by constants, left shifts by constants, and integer locals initialized in
the loop and never reassigned. A negative stride works too, as in
`a[1023 - i]`.

The compiler also checks one level of calls from a range loop outside any
other parallel statement. Pass the job index or a derived index to an
integer parameter that is never reassigned. The helper must be nonrecursive,
take no handle or view parameters and contain no parallel statements.
Other calls retain the ordinary rules for shared reads and writes.
