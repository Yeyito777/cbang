#!/bin/sh
# Run from the repo root, with CBANG optionally pointing at another build.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
D=$(mktemp -d "${TMPDIR:-/tmp}/cbang-modules.XXXXXX")
mkdir "$D/changeable"
main="$D/changeable/main.cbang"
pid=
cleanup() {
    if [ -n "$pid" ]; then
        "$CB" quit "$D" >/dev/null 2>&1 || true
        wait "$pid" || true
    fi
    rm -rf "$D"
}
trap cleanup EXIT
reject() {
    cat > "$main"
    if "$CB" check "$D" >"$D/reject" 2>&1 || ! grep -F "$1" "$D/reject" >/dev/null; then
        echo "expected rejection containing '$1'" >&2
        cat "$D/reject" >&2
        exit 1
    fi
}
reject "private to module A" <<'EOF'
module A { int hidden; }
void init() { A::hidden = 4; }
void tick() {}
EOF
reject "private to module A" <<'EOF'
module A { const int hidden = 2; }
module B { int table[A::hidden]; }
void init() {}
void tick() {}
EOF
reject "private to module A" <<'EOF'
module A { void hide() {} }
module B { void run() { try A::hide(); } }
void init() {}
void tick() {}
EOF
reject "would hide a member" <<'EOF'
module A { void f(int x) {} int x; }
void init() {}
void tick() {}
EOF
reject "defined twice" <<'EOF'
module A {}
registry A { int f(); }
void init() {}
void tick() {}
EOF
reject "unknown registry" <<'EOF'
module A : Missing {}
void init() {}
void tick() {}
EOF
reject "must implement R::f" <<'EOF'
registry R { int f(); }
int f() { return 1; }
module A : R {}
void init() {}
void tick() {}
EOF
reject "must match R::f exactly" <<'EOF'
registry R { float f(int x); }
module A : R { int f(float y) { return 1; } }
void init() {}
void tick() {}
EOF
reject "must match R::f exactly" <<'EOF'
registry R { void f(int[] dst); }
module A : R { void f(const int[] dst) {} }
void init() {}
void tick() {}
EOF
reject "can fail" <<'EOF'
registry R { void f(); }
module A : R { void f() {} }
void init() {}
void tick() { R::f(0); }
EOF
reject "global 'A::state'" <<'EOF'
registry R { void f(); }
module A : R { int state; void f() { state++; } }
module B : R { void f() {} }
void init() {}
void tick() { parallel { try R::f(0); try R::f(1); } }
EOF

# count(T) takes a type, even beside a value of that name. A module's
# own count function still takes a value, including a forward reference.
reject "'A::Item' is private to module A" <<'EOF'
module A { struct Item { int x; } pub int Item; }
void init() { print(count(A::Item)); }
void tick() {}
EOF
cat > "$main" <<'EOF'
struct Item { int x; }
module A { pub struct Part { int x; } int Part; }
module B {
    int Item;
    pub int total() { return count(Item) + count(A::Part); }
}
int amount;
module C {
    struct amount { int x; }
    pub int total() { return try count(amount); }
    int count(int n) { return n + 10; }
}
generic(T) int total() { return count(T); }
instantiate total(A::Part) as parts;
void init() {
    Item@ x = try new Item;
    A::Part@ y = try new A::Part;
    amount = 4;
    print(count(A::Part), try B::total(), try C::total(), try parts());
}
void tick() {}
EOF
"$CB" "$D" --headless --ticks 1 >"$D/log" 2>"$D/err" || { cat "$D/err"; exit 1; }
echo '1 2 14 1' | diff -u - "$D/log"

# Compatible root names, colliding members, file order, mutable views,
# read-only views, stable sort, catches, recursion limits and empty registry.
cat > "$main" <<'EOF'
const int N = R::count;
int module;
int registry;
int pub;
int cbm_1_A_x;
int cbm_1_A_get() { return 11; }
void init() {}
void tick() {
    byte dst[8];
    for (int i = 0; i < N; i++) {
        try R::put(i, "ok");
        int v = try R::get(i, dst);
        print(dst, v);
    }
    print(A::n, A::shown, try A::peek(), try cbm_1_A_get());
    R::put(-1, "") catch (e) { print("low", e); }
    R::get(N, dst) catch (e) { print("high", e); }
    Empty::run(0) catch (e) { print("empty", Empty::count, e); }
    Loop::run(0) catch (e) { print("loop", e); }
}
EOF
cat > "$D/changeable/modules.cbang" <<'EOF'
module A : R(2) {
    pub const int n = 4;
    pub int shown;
    int x = n;
    pub int peek() { return x; }
    int get(byte[] dst) { copy(dst, "A"); return try peek(); }
    void put(const byte[] src) { x += len(src); shown = try src[0]; }
}
module C : R {
    void put(const byte[] src) {}
    int get(byte[] dst) { copy(dst, "C"); return 3; }
}
module B : R {
    int x;
    int get(byte[] dst) { copy(dst, "B"); return x; }
    void put(const byte[] src) { x = len(src); }
}
registry R { int get(byte[] dest); void put(const byte[] source); }
registry Empty { void run(); }
registry Loop { void run(); }
module L : Loop { depth(3) void run() { try Loop::run(0); } }
EOF
"$CB" "$D" --headless --ticks 1 >"$D/log"
cat > "$D/expected" <<'EOF'
B 2
C 3
A 6
4 111 6 11
low OutOfBounds
high OutOfBounds
empty 0 OutOfBounds
loop DepthExceeded
EOF
diff -u "$D/expected" "$D/log"

# Keep the same running memory. Replace a registration, then change a
# qualified field type with an explicit migration of private state.
rm "$D/changeable/modules.cbang"
cat > "$main" <<'EOF'
registry Step { void advance(); }
module A : Step { int x = 10; void advance() { x++; } }
void init() {}
void tick() { try Step::advance(0); }
EOF
"$CB" "$D" --headless --paused >"$D/live" 2>&1 &
pid=$!
i=0
until "$CB" status "$D" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -gt 200 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$D/live"; exit 1; fi
    sleep 0.05
done
step() {
    "$CB" step "$D" 1 >/dev/null
    "$CB" dump "$D" >"$D/dump"
    grep -F "A::x = $1" "$D/dump" >/dev/null || { cat "$D/dump"; exit 1; }
}
step 11
cat > "$main" <<'EOF'
registry Step { void advance(); }
module A { int x = 10; pub void bump() { x += 5; } }
module B : Step { void advance() { try A::bump(); } }
void init() {}
void tick() { try Step::advance(0); }
EOF
"$CB" apply "$D" --quick
step 16
sed 's/int x = 10/float x = 10.0/; s/x += 5/x += 5.0/' "$main" > "$D/new"
mv "$D/new" "$main"
echo 'migrate state(old, new) { new.A::x = (float)old.A::x * 2.0; }' > "$D/changeable/migrate.cbang"
"$CB" apply "$D" --quick
step 37
"$CB" quit "$D" >/dev/null; wait "$pid" || true; pid=

# types, enums and errors of a module
reject "'A::T' is private to module A" <<'EOF'
module A { struct T { int x; } pub int f() { T t; return t.x; } }
module B { int f() { A::T t; return t.x; } }
void init() {}
void tick() {}
EOF
reject "'A::T' is private to module A" <<'EOF'
module A { struct T { int x; } }
A::T@ one;
void init() {}
void tick() {}
EOF
reject "'A::ON' is private to module A" <<'EOF'
module A { enum Lamp { OFF, ON } }
void init() { int x = (int)A::ON; }
void tick() {}
EOF
reject "'A::Lost' is private to module A" <<'EOF'
module A { error Lost; }
void init() {}
void tick() { fail A::Lost; }
EOF
reject "type 'A::T' is defined twice" <<'EOF'
module A { struct T { int x; } enum T { ONE } }
void init() {}
void tick() {}
EOF
reject "unknown type 'T'" <<'EOF'
module A { pub struct T { int x; } }
void init() { T t; }
void tick() {}
EOF
reject "\`migrate\` stands outside of modules" <<'EOF'
module A { struct T { int x; } migrate T(o, n) { n.x = 1; } }
void init() {}
void tick() {}
EOF
rm -f "$D/changeable/migrate.cbang"
cat > "$main" <<'EOF'
struct T { int here; }
enum Lamp { DIM, BRIGHT }
module A {
    pub const int SIDE = 3;
    pub enum Lamp { OFF, ON, ODD }
    enum Own { FIRST, SECOND }
    pub error Lost, Broken;
    error Hidden;
    pub struct T { int x; Lamp lamp; T@ next; Cell cells[SIDE]; }
    struct Cell { byte v; Own own; }
    const Cell START[1] = {{7, SECOND}};
    T@ list;
    pub T last;
    pub T@ make(int x) {
        T@ t = try new T;
        try t.x = x;
        try t.lamp = x % 2 == 0 ? OFF : ON;
        try t.next = list;
        try t.cells[1] = START[0];
        list = t;
        return t;
    }
    pub int sum() {
        int n = count(T) * 1000 + sizeof(Cell);
        for (T@ t in T) { n += try t.x + (int)try t.cells[1].v; if (try t.cells[1].own == SECOND) { n += 100; } }
        return n;
    }
    pub int find(int x) {
        if (x == 1) { fail Lost; }
        if (x == 2) { fail Hidden; }
        T@ t = list;
        for (;;) { if (try t.x == x) { return (int)try t.lamp; } t = try t.next; } return -1;
    }
    pub void bump(T& t) { t.x++; }
}
generic(E) E second(E a, E b) { return b; }
instantiate second(int) as second_int;
instantiate second(A::Lamp) as second_lamp;
module B {
    struct T { float x; }
    pub float half() { T t; t.x = 0.5; A::T a; a.x = 4; try A::bump(a); return t.x + (float)a.x; }
}
int k;
void init() {}
void tick() {
    A::T@ a = try A::make(k); k++;
    if (try a.lamp == A::ON) { print("on", try a.lamp); }
    for (A::T@ t in A::T) { try t.x += 1; }
    T t;
    t.here = count(A::T);
    A::T kept;
    kept.x = sizeof(A::T);
    A::last = kept;
    Lamp l = BRIGHT;
    print(try second_int(0, t.here), try A::sum(), try B::half(), l, try second_lamp(A::OFF, A::ON));
    A::find(1) catch (e) { print(e, e == A::Lost); }
    A::find(2) catch (e) { print(e); }
}
EOF
"$CB" "$D" --headless --ticks 2 >"$D/log" 2>"$D/err" || { cat "$D/err"; exit 1; }
cat > "$D/expected" <<'EOF'
1 1116 5.5 BRIGHT ON
A::Lost true
A::Hidden
on ON
2 2226 5.5 BRIGHT ON
A::Lost true
A::Hidden
EOF
diff -u "$D/expected" "$D/log"

# a module's struct with one more field, while objects of it live; then renamed; then the enum
"$CB" "$D" --headless --paused >"$D/live" 2>&1 &
pid=$!
i=0
until "$CB" status "$D" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -gt 200 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$D/live"; exit 1; fi
    sleep 0.05
done
"$CB" step "$D" 3 >/dev/null
sed 's/struct Cell { byte v; /struct Cell { byte v; int more; /; s/{7, SECOND}/{7, 9, SECOND}/; s/OFF, ON, ODD/NEW, OFF, ON/; s/pub struct T { int x;/pub struct T { float extra; int x;/' "$main" > "$D/new"
mv "$D/new" "$main"
echo 'migrate A::T(old, new) { new.extra = (float)old.x; }' > "$D/changeable/migrate.cbang"
"$CB" apply "$D" --quick
"$CB" dump "$D" >"$D/after"
sed -e 's/A::T/A::Thing/g' -e '/^module A/,/^}/{' -e 's/T@/Thing@/g; s/T&/Thing\&/g; s/struct T /struct Thing /; s/new T;/new Thing;/; s/count(T)/count(Thing)/; s/in T)/in Thing)/; s/pub T /pub Thing /' -e '}' "$main" > "$D/new"
mv "$D/new" "$main"
echo 'migrate A::T to A::Thing;' > "$D/changeable/migrate.cbang"
"$CB" apply "$D" --quick
"$CB" dump "$D" >"$D/renamed"
grep -F 'A::T: 3 alive' "$D/after" >/dev/null && grep -F '#1: extra = 3.0, x = 3, lamp = ON, next = A::T#0, cells = [{ v = 0, more = 0, own = FIRST }, { v = 7, more = 0, own = SECOND }, ' "$D/after" >/dev/null || { cat "$D/after"; exit 1; }
sed 's/A::T/A::Thing/g' "$D/after" | tail -n +2 >"$D/expected"
tail -n +2 "$D/renamed" | diff -u "$D/expected" -

# pointers to another module's struct
mkdir -p "$D/p/changeable"
cat > "$D/p/changeable/main.cbang" <<'EOF'
module A { pub struct T { int x; } pub T one; }
const A::T* seen;
void init() {}
unsafe void look() {
    void* p = &A::one;
    ((A::T*)p).x = 5;
    seen = (const A::T*)p;
    A::T* many = new A::T[2];
    A::T** each = new A::T*[2];
    each[1] = &many[1];
    each[1].x = 7;
    A::T@ h = new A::T catch { return; };
    A::T@* at = (A::T@*)(void*)&h;
    print(seen.x, many[1].x, (*(A::T**)(void*)&each[1]).x, alive(*at));
    free(many);
    free(each);
}
void tick() { unsafe { look(); } }
EOF
[ "$("$CB" "$D/p" --headless --ticks 1 --allow unsafe 2>"$D/err")" = "5 7 7 true" ] || { cat "$D/err"; echo "pointers to a module's struct"; exit 1; }
echo 'modules and registries passed'
