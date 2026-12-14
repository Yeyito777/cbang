# Tick phases

A bad change to one subsystem can use up a tick before the game draws
anything. Give each subsystem a share of the remaining work.

```c
void tick() {
    phase(25) input();
    phase(50) simulate();
    phase(90) draw();
    phase(100) save_some();
}
```

The number is an integer literal from 1 through 100. At each call the
compiler sets aside everything above that percentage of the **remaining**
budget. With 1,000 units left, a 25% phase can use 250. If it uses 40, the
next statement has 960. If it runs out, the next statement has 750. A 100%
phase leaves only what goes unused. A phase never replenishes an exhausted
tick. Shares round down, and a zero share skips the call with `OutOfBudget`.

The cap includes argument evaluation, callees and their parallel jobs.
As in an ordinary tick, the budget counts work rather than elapsed time.
An operation such as a large copy can cross the limit before the next
loop check. The phase checks again at its end, even when the callee
caught an exhaustion error. The reserve stays available in either case.
A phase cannot interrupt a device operation or undo what the device did.

A phase accepts one call to a user-defined `void` function. Write it directly
in `tick`, outside loops and parallel jobs. Branches are fine. When `tick`
uses phases, only the holder can call it. The holder needs floor level 17
to receive phase diagnostics. Applying a phase to an older holder is refused
before the swap. Programs without phases have no such requirement.

## Errors and repair

When the call returns an Error, `cbang errors DIR` records the phase name,
origin, count and ticks. The next statement runs. Even an explicit `try`
inside an argument passes its Error to the phase. A `catch` after the call
runs after reporting and uses the remaining tick budget. It can repair
state, return early or propagate an Error like any other handler.

Ordinary writes stand on failure. When specific data must change together,
name the globals to protect.

```c
int route[256];
int routeLength;
bool needsRoute;

void tick() {
    if (needsRoute) {
        phase(40) rebuild_route(route) protect(route, routeLength) catch {
            needsRoute = true;
        }
    }
    phase(100) draw();
}
```

The phase saves just those values on the stack before evaluating arguments.
On success the new values stand. On error it copies back the saved values
before the handler runs. Even a write through a view of `route` is covered.
Other globals, pool objects, allocations, frees and device effects stay as
the call left them. Saving a handle saves only its value. A restored handle
can be stale if the call freed its object.

Growable arrays live in pools and cannot be protected. Module globals
must be public to be named from `tick`. List each global once, up to 65,536 bytes total including padding within
structs. Stack limits still apply. Both copies are charged up front, each
costing one unit per named global plus one per full 64 bytes of the group.
If this would leave no work in the share, the phase skips the call and
reports `OutOfBudget` without taking a snapshot.
