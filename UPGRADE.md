# Upgrading a running holder

Run `/path/to/new/cbang upgrade DIR` with the environment you want the new
game process to have. Use `apply` for everyday changes. Upgrade is for a new
runtime or floor. It pauses ticks for the memory transfer and device rebuild
and replaces the window. Both holders must be on the same machine. A new one
takes over from any that speaks version 1 or 2 of this protocol; a game started
before it existed needs one ordinary restart first.

The new executable compiles the current source and loads the assets while
the original keeps running. This can include code changes, including calls to
the new floor. The new floor level must be at least the current one. The
schema, compiled field layouts and asset snapshot must match. Apply layout
and asset edits separately first, using the usual migrations. A concurrent
swap or self-apply can cause a refusal. Retry once it finishes.

At a tick boundary the old holder sends a one-use checkpoint directly to
the candidate through the game's local control socket. The candidate checks
the layout, sizes, pool counts, slot generations, free lists, memory limits
and checksum. It restores globals, pooled values and handles (including stale
ones), tick number, clock, random generator, pixel buffer and cursor settings.
The original tick rate, tick limit, pause mode, size, scale, tick budget and
pool limit continue. There is no call to `init` and no checkpoint file or
change to saves. A checkpoint is for live handoff only. Keep the program
directory and local control socket private, as for `apply`.

The candidate receives a duplicate of the listening socket. Only after
successful restore does it signal readiness and wait for the old holder's
commit before taking commands or ticking. Failure to compile, load, allocate,
transfer, restore devices or get ready in time leaves the old holder running.
A stalled transfer or readiness wait times out after 45 seconds of inactivity.
The two copies need enough host and GPU memory to coexist. As with ordinary
startup, OS termination or a device or driver failure cannot be recovered
from by the protocol. After commit the original exits. The command reports
the new PID and log in `binary/`. Use `cbang quit DIR` to stop it.

## Device state

Input events, held keys, sound queues, pending lookups, clipboard requests,
diagnostic counters and window placement start afresh. Arguments, what the
program was allowed, the window's title, class, least size and properties, whether it is
hidden or bare, and the pointer's shape carry over. A file lock, live network sockets, remembered addresses, open ptys or open decoders
prevent upgrade, and a copy that waits (`--spare`) is not upgraded: quit it. The GPU canvas size and antialias setting carry
over. Its contents, GPU objects and pending readbacks are lost. Old handle
generations carry over to prevent accidental reuse. A program with live GPU
objects must provide the following optional entry point.

```c
int vertices;
float triangle[6];

bool cbang_restore() {
    vertices = try gpu_buffer(24, GPU_VERTEX);
    try gpu_write_floats(vertices, 0, triangle);
    return true;
}
```

If present this function runs on the candidate's private memory before
commit, even when there are no GPU objects. Recreate device resources from
game memory and assets. Replace or clear **all** cached handles, and clear
version flags that would suppress a rebuild. Return false for another call
with a fresh tick budget (256 calls at most). A returned Error, quit or
restart request, or failure to finish refuses the upgrade. File and source
modification, self-apply, address lookup and opening network sockets return
`Busy` during restore. Keep restore confined to rebuilding device caches.
Never put irreplaceable game state solely on a device if the game is to
support upgrade.
