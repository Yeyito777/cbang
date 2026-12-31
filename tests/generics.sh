#!/bin/sh
# CBANG=/path/to/cbang sh tests/generics.sh
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-generic.XXXXXX")
cleanup() {
    if [ -n "${pid:-}" ]; then
        "$CB" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
    fi
    rm -rf "$d"
}
trap cleanup EXIT
mkdir "$d/changeable"
main=$d/changeable/main.cbang
src=$d/changeable/templates.cbang
require() {
    case "$1" in
        *"$2"*) ;;
        *) printf 'wanted %s, got %s\n' "$2" "$1" >&2; exit 1 ;;
    esac
}
reject() {
    cat >"$main"
    if out=$("$CB" check "$d" 2>&1); then
        echo "expected rejection for $1" >&2
        exit 1
    fi
    require "$out" "$1"
}

# Forward and cross-file references, nested specializations, opaque handles,
# field names that coincide with type parameters and recursive calls.
cat >"$main" <<'GAME'
instantiate first(NodeInt) as first_node;
instantiate Pair(NodeInt@, Kind) as Entry;
instantiate Node(int) as NodeInt;
instantiate Node(float) as NodeFloat;
instantiate least(int) as least_i;
instantiate least(float) as least_f;
instantiate make(NodeInt) as make_int;
instantiate total(NodeInt) as sum_pool;
instantiate from_int(byte) as to_byte;
instantiate repeat(int) as repeat_i;
enum Kind { ONE, TWO }
Entry data;
NodeInt@ head;
int result;
void init() {
    head = try make_int();
    try head.value = (byte)least_i(10, 8);
    try head.next = make_int();
    try head.next.value = (byte)(int)try least_f(3.5, 4.0);
    data.T = head;
    data.right = TWO;
    NodeInt a[1];
    NodeInt b = try first_node(a);
    NodeFloat c;
    c.value = 0.5;
    if (b.value != 0 || c.value != 0.5 || try to_byte(259) != 3 || try repeat_i(4, 2) != 4) { fail BadName; }
}
void tick() { result = try sum_pool() + try least_i(2, 6); }
GAME
cat >"$src" <<'GAME'
generic(T) struct Node { T value; Node@ next; }
generic(T, U) struct Pair { T T; U right; }
generic(T) T first(const T[] a) { return try a[0]; }
generic(T) T least(T a, T b) { return a < b ? a : b; }
generic(T) T@ make() { return try new T; }
generic(T) depth(3) T repeat(T a, int n) { if (n == 0) { return a; } return try repeat(a, n - 1); }
generic(T) T from_int(int n) { return (T)n; }
generic(T) int total() {
    int n = count(T);
    for (T@ item in T) { n += try item.value; }
    return n;
}
// These names remain valid as ordinary types and functions.
struct instantiate { int n; }
instantiate generic() { instantiate a; return a; }
GAME
"$CB" "$d" --paused --headless >"$d/out" 2>&1 &
pid=$!
i=0
until "$CB" status "$d" >/dev/null 2>&1; do
    if ! kill -0 "$pid" 2>/dev/null || [ "$i" -gt 400 ]; then cat "$d/out"; exit 1; fi
    i=$((i + 1))
    sleep 0.05
done
step() {
    "$CB" step "$d" 1 >/dev/null
    require "$("$CB" dump "$d")" "result = $1"
}
step 15

# A field added to the template migrates both concrete structs normally.
# Then refuse a changed value type, keeping the live pool intact.
sed 's/T value;/T value; int extra = 7;/;s/item.value;/item.value + try item.extra;/' "$src" >"$d/edit"
mv "$d/edit" "$src"
"$CB" apply "$d" --quick
step 29
sed 's/Node(int)/Node(byte)/' "$main" >"$d/edit"
mv "$d/edit" "$main"
if out=$("$CB" apply "$d" --quick 2>&1); then echo "expected migration refusal"; exit 1; fi
require "$out" "changed type"
step 29
"$CB" quit "$d" >/dev/null
wait "$pid"
pid=
rm "$src"

# Pointer arguments keep the pointed-to type and each layer of const.
cat >"$main" <<'GAME'
generic(T) struct Box { T item; }
instantiate Box(int*) as IntBox;
generic(T) unsafe int read(T p) { return **p; }
instantiate read(const int**) as read_int;
void init() {} void tick() {}
GAME
"$CB" check "$d"
reject "this pointer is const" <<'GAME'
generic(T) unsafe void store(T p) { *p = 1; }
instantiate store(const int*) as put;
void init() {} void tick() {}
GAME

# A type parameter may itself stand for a pointer. Decide whether const
# is meaningful when the argument is known, without changing other uses.
cat >"$main" <<'GAME'
generic(P) const P borrow(const P x) {
    const P result = x;
    return result;
}
generic(P) unsafe P first(P const[] xs) { return xs[0]; }
generic(P) unsafe void change(P x) {
    const P held = (const P)x;
    *x = *held + sizeof(const P);
}
instantiate borrow(int*) as borrow_int;
instantiate first(int*) as first_int;
instantiate change(int*) as change_int;
registry Reader { const int* read(); }
module Source : Reader { const int* read() { return null; } }
inline const int* as_const(int* p) { return p; }
depth(3) const int* again(int* p) { return try as_const(p); }
void init() {
    int n = 3;
    unsafe {
        int* a[1];
        a[0] = &n;
        change_int(first_int(a));
        const int* held = try borrow_int(a[0]);
        print(*held == 3 + sizeof(const int*), held == try again(&n), try Reader::read(0) == null);
    }
}
void tick() {}
GAME
got=$("$CB" "$d" --headless --quiet --allow unsafe --ticks 1)
[ "$got" = "true true true" ] || { echo "generic pointers: $got"; exit 1; }
reject "this pointer is const" <<'GAME'
generic(P) unsafe void store(const P x) { *x = 2; }
instantiate store(int*) as put_int;
void init() {} void tick() {}
GAME
reject "this view is const" <<'GAME'
generic(P) unsafe void store(P const[] xs) { xs[0] = null; }
instantiate store(int*) as put_int;
void init() {} void tick() {}
GAME
reject "a value parameter is already a copy" <<'GAME'
generic(P) void take(const P x) {}
instantiate take(int) as take_int;
void init() {} void tick() {}
GAME

reject "only pointers take 'const' here" <<'GAME'
generic(P) void scan(P const[] xs) {}
instantiate scan(int) as scan_int;
void init() {} void tick() {}
GAME
require "$out" "instantiated 'scan' as 'scan_int' here"
[ "$(printf '%s\n' "$out" | grep -c 'error:')" -eq 1 ]

# Two leading identifiers can start a function with a named return type.
cat >"$main" <<'GAME'
generic(T) unsafe T identity(T x) { return x; }
module M { pub struct Point { int n; } }
instantiate identity(M::Point) as copy_point;
void init() {} void tick() {}
GAME
"$CB" check "$d"
reject "generic requires a function or struct" <<'GAME'
generic(T) module M { void f() {} }
GAME
reject "generic requires a function or struct" <<'GAME'
generic(T) task A { step b {} }
GAME

# A cast to T follows the type argument, including names that shadow numbers.
cat >"$main" <<'GAME'
generic(T) struct Scale { T factor = (T)3; }
instantiate Scale(long) as Wide;
void init() {} void tick() {}
GAME
"$CB" check "$d"
reject "cannot cast int to long@" <<'GAME'
struct long { int v; }
generic(T) int bad(int n) { return (int)(T)n; }
instantiate bad(long@) as f;
void init() {} void tick() {}
GAME
reject "cannot cast int to M::S" <<'GAME'
module M { pub struct S { int v; } }
generic(T) T bad(int n) { return (T)n; }
instantiate bad(M::S) as f;
void init() {} void tick() {}
GAME

# One template location, several independent checks. Only the bad
# specializations should be named, and each note points to its own file.
cat >"$src" <<'GAME'
generic(T) T ratio(T a, T b) { return a / b; }
GAME
reject "integer division can fail" <<'GAME'
instantiate ratio(float) as ok;
instantiate ratio(int) as ints;
instantiate ratio(uint) as unsigneds;
void init() {} void tick() {}
GAME
require "$out" "templates.cbang:1:"
require "$out" "main.cbang:2:27: note: instantiated 'ratio' as 'ints' here"
require "$out" "main.cbang:3:28: note: instantiated 'ratio' as 'unsigneds' here"
[ "$(printf '%s\n' "$out" | grep -c 'note:')" -eq 2 ]
rm "$src"
reject "instantiated 'Link' as 'Bad' here" <<'GAME'
enum Choice { A, B }
generic(T) struct Link { T@ next; }
instantiate Link(Choice) as Bad;
void init() {} void tick() {}
GAME
reject "instantiated 'read' as 'bad_read' here" <<'GAME'
enum Choice { A, B }
generic(T) void read(T@ item) {}
instantiate read(Choice) as bad_read;
void init() {} void tick() {}
GAME

reject "needs numbers" <<'GAME'
generic(T) T least(T a, T b) { return a < b ? a : b; }
instantiate least(int) as good;
instantiate least(bool) as bad;
void init() {} void tick() {}
GAME
reject "integer division can fail" <<'GAME'
generic(T) T ratio(T a, T b) { return a / b; }
instantiate ratio(float) as floats;
instantiate ratio(int) as ints;
void init() {} void tick() {}
GAME
reject "unknown type 'Missing'" <<'GAME'
generic(T) int unused() { return 1; }
instantiate unused(Missing) as f;
void init() {} void tick() {}
GAME
reject "writes the global 'shared'" <<'GAME'
int shared;
generic(T) void store(T n) { shared = n; }
instantiate store(int) as put;
void init() {} void tick() { parallel for (int i = 0; i < 2; i++) { try put(i); } }
GAME
reject "expects 2 type arguments" <<'GAME'
generic(T, U) struct Pair { T a; U b; }
instantiate Pair(int) as Bad;
GAME
reject "is repeated" <<'GAME'
generic(T, T) struct Pair { T a; T b; }
GAME
reject "unknown generic" <<'GAME'
instantiate Gone(float) as missing;
GAME
reject "defined twice" <<'GAME'
generic(T) struct Box { T item; }
instantiate Box(int) as A;
struct A { float item; }
GAME
reject "a view" <<'GAME'
generic(T) struct Box { T[] items; }
instantiate Box(int) as A;
GAME
reject "needs a struct type" <<'GAME'
generic(T) struct Box { T@ item; }
instantiate Box(float) as A;
GAME
reject "the call to repeat_i can fail" <<'GAME'
generic(T) depth(3) T repeat(T a, int n) { if (n == 0) { return a; } return repeat(a, n - 1); }
instantiate repeat(int) as repeat_i;
void init() {} void tick() {}
GAME
reject "contains itself by value" <<'GAME'
generic(T) struct Box { T value; }
instantiate Box(Loop) as Loop;
GAME
reject "only valid as a return type" <<'GAME'
generic(T) struct Empty { int n; }
instantiate Empty(void) as Fail;
GAME
reject "generic requires a function or struct" <<'GAME'
generic(T) T global;
GAME
reject "unknown function 'value'" <<'GAME'
generic(T) T value(T x) { return x; }
void init() { int n = try value(1); } void tick() {}
GAME
echo "generic tests passed"
