# Migrating a running game

Write the game as it should start from scratch. Put the conversion for this
one change in `changeable/migrate.cbang`. `cbang check DIR` checks it against
the running program and `cbang apply DIR` runs it between ticks, with the
change it was written for. That can be one that leaves the layout as it is: a
time that was in seconds and is now in milliseconds. A successful swap moves
the file to `binary/migrations/`. If you edited it during the build, cbang
archives the conversion that ran and leaves your new edit in place. A
fresh start ignores it, and so does an apply that finds the source unchanged.
With several copies, an apply to `DIR@N` leaves the migration in place while
other copies still need the change. Apply it to the remaining copies before
editing the source again. A conversion cannot declare
globals, structs or enums. Its helper functions may live in the file.

## Renaming without losing data

Suppose the running game has a `Node` with an integer `weight` and a
`Node@ next`, and a global `Node@ root`. The edited game uses `Vertex`,
`mass` and `head`. In the migration file write

```c
migrate Node to Vertex;
migrate Vertex.weight to mass;
migrate state.root to head;
```

Use the **new owner name** for a field. Order does not matter. A rename
pairs a removed name with an added one, exactly once. A name still present
in both versions already has a partner. Fields must have compatible types.
As for ordinary carry-over, arrays keep the prefix that fits, enums follow
member names, and embedded structs migrate recursively. Renaming a struct
also renames its pool and preserves handle identities, including stale ones.
No callback is needed for a rename alone.

## Transforming values and edges

A migration body receives the read-only old value and a private destination.
The destination has defaults, matching fields including explicit renames,
and the results of nested migrations. A changed field type needs a body
for its owner. For a simultaneous name and type change, assign the converted
value in that body instead of declaring a rename.

Here the edited Vertex also has an integer `nextMass`. The game has two
new integer globals, `vertices` and `totalMass`. These bodies can accompany
the three renames above.

```c
int positive(int n) { if (n < 0) { return 0; } return n; }

migrate Vertex(old, new) {
    new.mass = try positive(old.weight);
    if (alive(old.next)) {
        new.nextMass = try positive(old.next.weight);
    } else {
        new.next = null;
    }
}

migrate state(old, new) {
    new.vertices = count(Node);
    for (Node@ n in Node) {
        new.totalMass += try positive(n.weight);
    }
}
```

Handle reads, `alive`, `count` and pool loops in a migration body see
**only the running graph**, including pools that will disappear. Use old
type names for those loops and counts. Cycles and sharing need no special
treatment. Each pooled object gets its own conversion, regardless of how
many edges point to it. Following a stale handle raises `StaleHandle`.
A matching handle can be stored in the new value. The new graph cannot be
followed while it is under construction.

Helpers use ordinary function syntax, `try` and `catch`, recursion limits
and stack checks. The compiler checks all calls reachable from a migration.
A helper may compute with arguments, constants, locals and const views.
It cannot access globals or pools, take mutable views, use devices, print,
allocate or free objects, or start parallel work. The body itself can read
the old graph and write its own destination. Math, byte packing, `len`,
`copy` and `fill` obey the usual type and read-only checks.

The conversions share a budget of 50 tick budgets. An uncaught Error or
an exhausted budget refuses the whole swap. The old code, memory and assets
stay in use, and the migration file remains available to correct and retry.
Renames, old graph access and recursive helpers need a holder advertising
`migration=2` in `cbang status DIR`. Older holders can still accept ordinary
layout changes and nonrecursive pure helpers.
