# Ordered tasks

For work that spans ticks, declare a task and call it once from each tick that
should do some of the work. The caller chooses when to draw, poll devices or
run the rest of the game.

```c
const int N = 100;
int table[N];
int checksum;
bool assetsReady;

task prepare {
    step clear { checksum = 0; }
    each squares(i, N, 16) {
        try table[i] = i * i;
        checksum += try table[i];
    }
    await assets { return assetsReady; }
}

void init() {}
void tick() {
    // Poll devices here. This example can proceed immediately.
    assetsReady = true;
    if (!(try prepare())) {
        print("loading", try prepare_progress());
        return;
    }
    // Run the game.
}
```

A call finds the first unfinished step in source order and runs only that
step. It returns true as soon as all steps are complete. Further calls return
true without doing work. Every task has its own state. Calling a task again
in the same tick gives it another turn **on the same budget**.

* `step name { ... }` runs a void function once.
* `each name(i, count, batch) { ... }` runs a void function with an int
  parameter `i` for consecutive indices from zero up to but excluding
  `count`. Use a nonnegative constant int expression for the count or
  `len(items)` for a named global array. The task checks its current length
  on each iteration. Only the cursor survives across ticks. Reset the task
  if you replace or reorder its input. The batch is
  a positive integer literal giving the most calls this turn. Each success
  advances the cursor immediately. A zero count is already complete.
* `await name { ... }` runs a bool function once. False means to run it
  again next turn. It can call another task, for example
  `await mesh { return try build_mesh(); }`.

Each block is a separate function with its own locals. A return ends just
that call. A block cannot jump into another block or hold a view across
ticks. The usual rules for Errors, recursion, stack limits and parallel
access apply.

## Errors and optional retries

By default an Error escaping a block reaches the caller and leaves the
failed item pending. Earlier items stay complete. Writes are never undone.
For example a mesh builder can publish only the vertex count of finished
items, then overwrite the unfinished item's vertices on retry.

For a best-effort task, `task prepare retries(3) { ... }` allows three more
attempts on separate calls when a block returns `OutOfBudget`. Each such
failure prints the task, step and attempt, and increments
`prepare_state.failures`. While retries remain the task returns false. On
the fourth failure it **skips that item and returns the Error** so the
caller can decide whether to proceed. A successful block call clears that
item's retry count, even when an await returns false. Other Errors still
propagate and leave the item pending. A block that catches an Error decides
for itself whether to pass it on. Exhaustion in the dispatcher's own range
loop propagates as in any loop, with completed items recorded.

## State and live changes

A task is shorthand for ordinary declarations. For `prepare` the compiler
provides the following names in the program namespace.

| Name | Meaning |
|---|---|
| `bool prepare()` | Run one turn and return whether all steps are finished |
| `bool prepare_done()` | Check completion without doing work |
| `float prepare_progress()` | Average of the steps' completed fractions, from 0 to 1 |
| `const int prepare_steps` | Number of named steps |
| `void prepare_reset()` | Clear this task's cursors and retry counters |
| `prepare_State prepare_state` | Schema data with an int `next_NAME` cursor per step and, with retries, `tries_NAME` and `failures` |
| `prepare_NAME` | The ordinary function implementing that block, callable independently without advancing the task |
| `prepare_NAME_count` | Count for an each block with a constant bound |

Leave the task's prefix available for these declarations and the generated
locals. Each step needs a distinct name. Cursors count consumed items
(one for a step or await). Resetting a task leaves the data it built and any
tasks it called alone.

A swap migrates progress by step name. Moving a step keeps its cursor, a
removed step disappears and a new or renamed step starts at zero. Increasing
a count exposes the new suffix. Decreasing a count keeps the old cursor, so
restoring the count later does not repeat any items. A completed task will
pick up inserted steps the **next time it is called**. If a changed recipe
needs a complete rebuild, call its reset function when the version changes.
A task holds no suspended stack, code address or callback. All work returns
to the caller before a swap.
