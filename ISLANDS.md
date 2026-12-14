# Islands

An island runs a named C! function on a background thread at its own rate.
Use one when the game can use a result on a later tick. Each island has its
own globals, pools, stack, clock, and budget. The game and the island can
only exchange copies of integer arrays, through two bounded FIFO queues.

```c
int completed;
int square;

void squares() {
    int a[1];
    island_recv(0, a) catch (e) { if (e == Busy) { return; } fail e; }
    a[0] *= a[0];
    try island_send(0, a);
}

void init() {}

void tick() {
    if (completed != 0) { return; }
    int fresh = island_start(1, squares, 120) catch (e) {
        if (e == Busy) { return; }
        fail e;
    }
    int a[] = { 12 };
    if (fresh != 0) { try island_send(1, a); }
    island_recv(1, a) catch (e) { if (e == Busy) { return; } fail e; }
    square = a[0];
    completed = 1;
    try island_stop(1);
}
```

Here there is only one request, so the answer always has room. In a stream,
keep a result that could not be sent and retry that send on the next worker
tick before accepting another request.

## Calls

All four calls can fail and need `try` or `catch`. They require floor 16.

- `int island_start(id, worker, hz)` starts slot 1 through 4 at 1 through
  1,000 ticks per second. Outside those ranges it fails with `OutOfBounds`.
  Write the bare name of a `void worker()` function. This name is checked by
  the compiler and cannot be stored in memory. Returns 1 on starting and 0
  when that worker is already running at the same rate. A different function
  or rate in an occupied slot gives `BadHandle`. During retirement it gives
  `Busy`. Failure to create the thread gives `OutOfMemory`.
- `island_send(id, const int[] src)` copies a whole message, up to 32,768
  ints (`TooBig` beyond that). Each direction holds eight messages. A full
  queue gives `Busy` and takes nothing.
- `int island_recv(id, int[] dst)` copies the next message and returns its
  length, leaving the rest of the destination alone. An empty queue gives
  `Busy`. A shorter destination gives `TooBig` and leaves the message queued.
- `island_stop(id)` disconnects the worker immediately. Its current tick
  can finish in isolation. The slot becomes available again when it returns.

For send and receive the game addresses a running slot and the island uses
0 to address the game. Any other endpoint, including a stopped slot, gives
`BadHandle`. Floats can travel as `float_bits` and `bits_float`. Handles
and views cannot cross a queue.

## Execution and lifetime

A fresh island begins with declared defaults and empty pools. The holder
initializes them on the worker thread and calls the named function once per
worker tick, skipping missed periods. Only the game runs the program's
`init` automatically. The usual limits apply independently to each island,
including 1 GB of globals with zero pages backed on demand and the pool
limit set by `CBANG_MEM_MB`. Each worker tick has its own `CBANG_BUDGET`.

The compiler checks the worker's entire call graph. It can use local
computation, arrays, objects, math and byte helpers, send and receive, and
`tick_rate()`, `time_ms()` and `tick_us()`. These report the worker rate,
milliseconds since the worker began ticking and microseconds in this tick.
The clock uses real elapsed time even when the game is paused or headless.
The timing of replies may vary. Keep anything requiring a particular order
in the game, and tag requests when a late result may have gone stale.

Only the game can start or stop workers, run `parallel`, print or access
other devices. No island operation is allowed inside a parallel job or a
migration. An uncaught worker Error, including a failure to allocate its
initial memory, ends the worker and is reported in `cbang errors`.

Workers and queues are temporary. The game can call `island_start` each tick
and keep requests in game memory until acknowledged. A fresh start of the
worker tells the game to resubmit outstanding work. A successful code swap
disconnects all old workers and discards their queues at the game tick
boundary. The old library stays loaded until the last old worker leaves its
stack. No worker can publish an old result to a new queue. A refused swap or
an assets-only change leaves the workers running. `restart()` drops them
along with the rest of the program.
