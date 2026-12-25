# Arrays with dimensions and growth

## Grids

Declare fixed dimensions on a global, field or local. The first index
chooses a row and the last index varies fastest. Each dimension has its
own bounds check, so a column past the end cannot reach the next row.

```c
int board[20][10];
byte atlas[8][16][16];

void paint(int y, int x) {
    try board[y][x] = 1;
    try fill(atlas[0][y], 255);
}

void clear_row(int[] row) { fill(row, 0); }

void reset_board() {
    for (int y = 0; y < len(board); y++) {
        try clear_row(board[y]);
    }
}
```

Here `len(board)` is 20 and `len(board[0])` is 10. The last dimension
works as an ordinary array, including as a view for calls, `copy` and
`fill`. Give each fixed dimension a positive constant length, up to 16
dimensions and 134,217,728 elements in total. Initializer lists are for
one-dimensional local arrays.

## Growable globals

Write `[*]` as the first dimension of a global to start empty. The
element can be any ordinary value, including a struct or a handle.

```c
struct Visit { int page; int zoom = 1; }
Visit history[*];
int terrain[*][32];

void remember(int page) {
    Visit v;
    v.page = page;
    try push(history, v);
}

int back() {
    int last = len(history) - 1;
    int page = try history[last].page;
    try resize(history, last);
    return page;
}

void add_row() {
    int row = len(terrain);
    try resize(terrain, row + 1);
    try fill(terrain[row], 7);
}
```

- `len` gives the current length. Indexing always needs `try` or
  `catch`, even for a literal index. A missing element raises
  `OutOfBounds`.
- `push` appends one value by copy. Grow a grid with `resize`, then
  write the new rows. `resize(a, 0)` clears the array. Newly exposed
  elements always start at their defaults, including after shrinking.
- Lengths range from zero through 2,147,483,647. A length outside the
  range raises `OutOfBounds`. Growth draws from the same memory and
  budget as pooled objects. On `OutOfMemory` or `OutOfBudget` the
  length and existing elements stay intact. Capacity is retained for
  reuse. As usual, effects of evaluating the arguments remain.
- A growable array uses fixed chunks. It cannot itself be passed as a
  contiguous view. A fixed row or array field can. A view stays on the
  same storage for the call, even if the array shrinks and that slot
  is reused. Finish using a row before removing it.
- A parallel job may read a growable array and may update its own
  element or row under the ordinary parallel rules. Change lengths
  outside parallel jobs, including in functions called by jobs.
- A program that already defines a function named `push` or `resize`
  keeps calling that function.

## Swaps

Existing coordinates carry over on every axis. Widening a row keeps
all old columns in that row. New cells take their defaults. Changing
the rank or element type of a fixed array requires a migration, just
like changing a scalar field.

A growable global keeps its length, order and contents. Its elements
follow the normal struct and enum migration rules. A `migrate Visit`
body also runs on the visits in `history`. A failed migration leaves
the running array untouched. A migration cannot directly access a
growable array through `old` or `new`. To change its element type or
rank, use a new global name or evolve the element struct in place.
