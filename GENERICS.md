# Generic functions and structs

Write the declaration once. Give each specialization a name with
`instantiate`, then use it like any other declaration. Templates and
instantiations go at the top level and can live in different files, in
either order.

```c
generic(T) T least(T a, T b) {
    return a < b ? a : b;
}
instantiate least(int) as least_i;
instantiate least(float) as least_f;

generic(T) struct Node {
    T value;
    Node@ next;
}
instantiate Node(int) as IntNode;

generic(K, V) struct Entry { K key; V value; }
instantiate Entry(int, IntNode@) as Link;

generic(T) T first(const T[] xs) { return try xs[0]; }
instantiate first(Link) as first_link;

Link links[8];
void init() {
    IntNode@ head = try new IntNode;
    try head.value = least_i(3, 5);
    links[0].value = head;
    Link a = try first_link(links);
    print(try a.value.value);
}
void tick() {}
```

- Each argument is a single type, including a named enum, struct or handle.
  Use an already named specialization to build another. Write array lengths
  and view brackets in the declaration, as in `T data[4]` or `const T[] xs`.
  A view still exists only during a call. `void` cannot be a type argument.
  With `int*` as the argument for `P`, `const P p` means `const int* p`,
  and `P const[] xs` is a read-only view of pointers. These declarations
  require a pointer when the template is specialized.
- A type parameter can stand wherever a type is required, including `new T`,
  `count(T)`, `for (T@ item in T)` and a cast `(T)x`. The concrete type
  must support the operation. Field names stay literal. Inside a generic
  struct its own name refers to the current specialization. A recursive
  call in a generic function works the same way.
- Syntax is checked when the template is parsed. Each explicit specialization
  is type checked even if nobody calls it. For example, specializing
  `least(bool)` fails because `<` needs numbers. Specializing a division
  for integers may require adding `try` where floats alone would work.
  The usual depth, stack, budget and parallel access checks apply. A template
  alone creates no runtime type or callable value. There is no inference or
  runtime dispatch.
- Each concrete struct name identifies its own pool and layout, even if two
  use the same template arguments. Keep that name stable across swaps.
  Adding a field to `Node` adds it to every specialization. If the type of
  `IntNode.value` changes, the migration is `migrate IntNode(old, new)`.
  Renaming the template while keeping its concrete names and layouts
  unchanged leaves the schema unchanged.
