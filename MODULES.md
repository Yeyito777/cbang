# Modules and registries

A module gives a group of functions, constants and globals its own names.
Only members marked `pub` can be named from outside the module.

```c
module Score {
    const int BONUS = 5;
    int total;

    void add(int amount) { total += amount; }
    pub void win() { try add(BONUS); }
    pub int value() { return total; }
}

void init() {}
void tick() {
    try Score::win();
    print(try Score::value());
}
```

Inside the block, a bare name finds the module's own member first, then
the usual program names. A local or parameter cannot hide a module value.
Use `Score::value()` to call an exported function from another module or
from the top level. A `pub` global can be read and written directly. To
control writes, keep the global private and export functions instead.

Each module occupies one block in one source file. Module and registry names
must be unique across the program. Members must be unique within their
block. Declare structs, enums, errors, migrations and the program entry
points at the top level. The usual rules for constants apply, including
definition before use in another constant.

## Register implementations

A registry specifies function signatures. Each module joining it supplies
all the functions with exactly those parameter and return types, including
view mutability. Parameter names may differ. The implementations can stay
private. A module can join one registry.

```c
registry Counters {
    void step(int amount);
    int read();
}

module Time : Counters(10) {
    int ticks;
    void step(int n) { ticks += n; }
    int read() { return ticks; }
}

module Distance : Counters(20) {
    int meters;
    void step(int n) { meters += n * 3; }
    int read() { return meters; }
}

void init() {}
void tick() {
    for (int i = 0; i < Counters::count; i++) {
        try Counters::step(i, 1);
        print(try Counters::read(i));
    }
}
```

`Counters::count` is a compile-time integer. Each method takes the member
index as its first argument, then the declared arguments. Valid indices run
from zero up to but excluding the count. The order in parentheses is an
optional nonnegative integer literal, defaulting to zero. Members sort by
increasing order, then by module name in byte order. In the example,
`Time` has index 0 and `Distance` has index 1. An empty registry has count
zero. An out-of-range call fails with `OutOfBounds`. Other Errors pass
through from the selected implementation.

Adding or removing a module can change indices on the next swap. Use an
explicit stable key for a save file, a network message or a value kept
between ticks. For example, require a method that copies a permanent name
into a byte view and look up a saved name by iterating over the registry.

The compiler builds an ordinary switch with direct calls. Every possible
callee participates in recursion, stack and parallel access checks. No
registration code runs at startup, and no function addresses enter memory.

## Live changes

A module global's schema name includes its module, for example
`Score::total`. Moving the whole block between files preserves state.
Changing visibility leaves the schema alone. Renaming the module or moving
a global into it changes the schema name, so use a migration to carry over
the old value. The one-time migration can name even private state fields.

```c
migrate state(old, new) {
    new.Score::total = old.points;
}
```

Replacing only the methods or changing their registration order leaves
the existing memory layout intact.
