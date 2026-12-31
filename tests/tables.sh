#!/bin/sh
# Constant tables, and parts of arrays and views.
# Run from the repo root with CBANG=/absolute/path sh tests/tables.sh.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-tables.XXXXXX")
mkdir "$d/changeable"
main=$d/changeable/main.cbang
pid=
cleanup() {
    [ -z "$pid" ] || { "$CB" quit "$d" >/dev/null 2>&1 || :; wait "$pid" || cat "$d/log"; }
    rm -rf "$d"
}
trap cleanup EXIT
END=' void init() {} void tick() {}'
reject() {
    printf '%s\n' "$2$END" >"$main"
    if "$CB" check "$d" >"$d/result" 2>&1 || ! grep -q -- "$1" "$d/result"; then
        echo "wanted: $1"; cat "$main" "$d/result"
        exit 1
    fi
}
# A global can have the name of a built-in, an Error or an enum member.
# The ordinary expression and the constant folder must read the same name.
reject 'indexing can fail' 'int KEY_A; int a[128]; int f() { return a[KEY_A]; }'
reject 'integer division can fail' 'int KEY_A; int f() { return 3 / KEY_A; }'
reject 'integer division can fail' 'enum Flag { OFF, ON } int ON; int f() { return 3 / (int)ON; }'
reject 'known at compile time' 'const int N = KEY_A; int KEY_A;'
reject 'known at compile time' 'int KEY_A; void f() { switch (1) { case KEY_A: return; } }'
reject 'known at compile time' 'int BadName; const int T[] = { (int)BadName };'
cat >"$main" <<'CB'
int KEY_A;
void init() {
    int a[128];
    a[1] = 42;
    KEY_A = 1;
    print(try a[KEY_A], KEY_B);
}
void tick() {}
CB
got=$("$CB" "$d" --quiet --headless --ticks 1)
[ "$got" = "42 66" ] || { echo "global index, built-in key: $got"; exit 1; }

E='enum K { A, B } struct S { int a = 1; byte t[3]; K k; } struct H { S@ s; }'
reject "'T' is constant" 'const int T[2] = { 1, 2 }; void f(int i) { try T[i] = 3; }'
reject "'T' is constant" 'const int T[2] = { 1, 2 }; void f(int i) { T[1] += 3; }'
reject 'read-only' 'const int T[2] = { 1, 2 }; void w(int[] x) { } void f() { try w(T); }'
reject 'const view' 'const int T[2] = { 1, 2 }; void w(int[] x) { } void f() { try w(T[0:1]); }'
reject 'outside the array' 'const int T[2] = { 1, 2 }; int f() { return T[2]; }'
reject 'has only 2 elements' 'const int T[2] = { 1, 2, 3 };'
reject 'has only 2 elements' 'const int T[2][2] = { { 1 }, { 1, 2, 3 } };'
reject 'has only 2 elements' 'const int T[2] = { [2] = 3 };'
reject 'in order' 'const int T[4] = { [2] = 3, [1] = 3 };'
reject 'in order' 'const int T[4] = { 1, 2, [1] = 3 };'
reject 'is empty' 'const int T[] = { };'
reject 'constant int' 'const int T[] = { 1.5 };'
reject 'cannot cast bool to float' 'const float F = (float)true;'
reject 'cannot cast K to byte' 'enum K { A } const byte T[] = { (byte)A };'
reject 'cannot cast Error to short' 'struct S { short n = (short)OutOfBounds; }'
reject "'<<' needs integers on both sides" 'const uint MASK = 1u << 1.5;'
reject "'>>' needs integers on both sides" 'const ulong T[] = { 9uL >> 2d };'
reject 'constant byte' 'const byte T[] = { 256 };'
reject 'wants a list' 'const int T[] = 4;'
reject 'wants a list' 'const int T[2][2] = { 1, 2 };'
reject 'not a list' 'const int T[2] = { { 1 } };'
reject 'not text' 'const int T[2] = { "a" };'
reject 'room for 3' 'const byte T[2][3] = { "abcd" };'
reject 'has no field' "$E const S T[1] = { { .b = 3 } };"
reject 'given twice' "$E const S T[1] = { { 1, .a = 3 } };"
reject 'has only 3 fields' "$E const S T[1] = { { 1, \"\", A, 4 } };"
reject 'name a field' "$E const S T[1] = { { [0] = 4 } };"
reject 'Empty has no fields' 'struct Empty {} const Empty T[] = { { [0] = 1 } };'
reject 'name an element' 'const int T[1] = { .a = 4 };'
reject 'constant K' "$E const S T[1] = { { .k = 1 } };"
reject 'holds numbers' "$E const H T[1] = { { null } };"
reject 'defined twice' 'const int T[1] = { 1 }; const int T[1] = { 2 };'
reject 'known at compile time' 'const int T[1] = { nothing };'
reject 'pointer points to' 'void f() { const int T[1] = { 1 }; }'
reject 'can fail' 'int x[5]; int n(const int[] a) { return len(a); } void f() { int k = n(x[1:2]) catch 0; int j = n(x[1:2]); }'
reject 'index the array itself' 'int x[5]; int f(int i) { return try x[1:3][i]; }'
reject 'has parts' 'int x[5]; int n(const int[] a) { return len(a); } int f() { return try n(3[1:2]); }'
reject 'has parts' 'int x[*]; int n(const int[] a) { return len(a); } int f() { return try n(x[1:2]); }'
reject 'int, not float' 'int x[5]; int n(const int[] a) { return len(a); } int f() { return try n(x[1.0:2]); }'
reject 'every job shares' 'int x[8]; void w(int[] a, int v) { fill(a, v); } void f() { parallel for (int i = 0; i < 4; i++) { try w(x[i:i + 1], i); } }'

# Choosing a view preserves const in either order. A fallback literal
# makes the result read-only even though the original buffer is writable.
reject 'const view' 'void f(byte[] x) { fill(true ? x : "abc", 0); }'
reject 'const view' 'void f(byte[] x) { fill(false ? "abc" : x, 0); }'
reject 'const view' 'void f(byte[] x) { fill(x[:3] catch "abc", 0); }'
reject 'const view' 'const byte T[] = "abc"; void f(byte[] x) { fill(true ? T : x, 0); }'
reject 'both branches' 'void f(int[] x) { print(len(true ? x : "abc")); }'
reject 'this pointer is const' 'unsafe void f(int* p, const int* q) { *(true ? p : q) = 1; }'
reject 'both branches' 'unsafe void f(int** p, const int** q) { print((long)(true ? p : q)); }'
reject 'every job shares' 'byte x[8]; byte y[8]; void f() { parallel for (int i = 0; i < 4; i++) { try fill(i == 0 ? x : y[:], 1); } }'

cat >"$main" <<'CB'
enum Kind { Gif, Png, Jpeg }
struct Rgb { byte r; byte g; byte b = 7; }
struct Entry { byte name[8]; int size = 5; Kind kind; Rgb color; float scale; long at[2]; }
const int N = 4;
const float LADDER[] = { 0.25, 1.0 / 3.0, 0.5, 2, (float)N };
const int GRID[2][N] = { { 1, 2, 3, 4 }, { [2] = -5 } };
const byte NAMES[COUNT][6] = { "gif", "png", [(int)Jpeg] = "jpeg" };
const int COUNT = 3;
const Entry TABLE[6] = { { "one", 1, Gif, { 1, 2 }, 1.5, { 10, 20 } }, [2] = { .kind = Jpeg, .name = "three" }, { "four", .at = { [1] = 9 } } };
const uint BIG[] = { 0xFFFFFFFFu, 1, 0x80000000 };
const ulong HUGE[2] = { 18446744073709551615uL, 3uL };
const long LOW[] = { -9223372036854775808L };
const bool FLAGS[3] = { (bool)2, (bool)0L, [2] = true };
const Error ERRS[2] = { OutOfBounds, NotFound };
const byte TEXT[] = "h\"\\\nllo";
const double D[2] = { 0.1d, -0.0 };
const int WIDE[1000] = { 1, [999] = 77 };
module other { pub const int SQUARES[] = { 0, 1, 4, 9 }; const int PRIVATE[1] = { 5 }; pub int own() { return PRIVATE[0]; } }

int sum(const int[] xs) { int s = 0; for (int i = 0; i < len(xs); i++) { s += try xs[i]; } return s; }
void set(int[] xs, int v) { fill(xs, v); }
int length(const byte[] t) { return len(t); }
int inner(const int[] xs) { return try sum(xs[1:len(xs) - 1]); }
int cells[10];
struct Holder { byte text[16]; int n; }
Holder h;
int calls;
int next() { calls++; return calls; }

error Lost;
const int LATER = SOONER * 2 + later::LATEST;
module later { pub const int LATEST = LAST + 1; const int LAST = SOONER; }
const int SOONER = 20;
module other2 { pub error Gone; }
struct Word { Error e = Lost; byte text[8]; }
const Word WORDS[] = { { Lost, "lost" }, { other2::Gone, "gone" }, { NotFound, "none" }, { .text = "unsaid" } };

void init() { }
void tick() {
    Word word;
    for (int i = 0; i < len(WORDS); i++) { print("error", try WORDS[i].e, try WORDS[i].e == Lost, WORDS[1].e == other2::Gone, word.e); }
    print("ladder", len(LADDER), try LADDER[1], LADDER[4]);
    int total = 0;
    for (int y = 0; y < len(GRID); y++) { for (int x = 0; x < len(GRID[0]); x++) { total = total * 10 + try GRID[y][x]; } }
    print("grid", total);
    for (int k = 0; k < COUNT; k++) { try print("name", NAMES[k]); }
    for (int i = 0; i < len(TABLE); i++) { Entry e = try TABLE[i]; print("entry", e.name, e.size, e.kind, (int)e.color.r, (int)e.color.b, e.scale, e.at[1]); }
    print("bits", clz(0), clz(1), clz(-1), clz(0L), clz(1uL), ctz(0), ctz(8u), ctz(0uL), ctz(1L << 40), popcount(-1), popcount(0xF0F0uL), popcount((byte)7), byteswap(1), byteswap(0x0102030405060708L), byteswap(0x80u));
    // libm can give the next double above 3, even when a compiler folds this to 3.
    print("maths", hypot(3.0, 4.0), trunc(-2.5), fabs(cbrt(27.0d) - 3d) <= 5e-16d, LATER, later::LATEST);
    print("least", min(3, 2), max(1.5, 2), min(-1, 4000000000L), max(word.text[0], 'a'), min(7uL, 9), max(LADDER[0], LADDER[1]) catch -1.0);
    print("kinds", BIG[0], BIG[2], HUGE[0], LOW[0], FLAGS[0], FLAGS[1], ERRS[1], len(TEXT), D[0]);
    int k = 7;
    print("plain", LADDER[k & 3], LADDER[(k & 1) + min(k & 7, 3)], TEXT[try GRID[1][1] % 7 & 6], WIDE[TEXT[0] * 3], TEXT[(uint)k % 7], TEXT[(uint)(k << 20) >> 30], GRID[k & 1][k > 3 ? 2 : k & 3], WIDE[(int)(0xFFFFFFFFFFFFFFFFuL >> 58)]);
    print("wide", try sum(WIDE), try WIDE[k * 100 + 299], try WIDE[k * 1000] catch -1, try GRID[k][0] catch -2);
    print("module", other::SQUARES[3], try other::own());
    for (int i = 0; i < 10; i++) { cells[i] = i catch { } }
    print("parts", try sum(cells), try sum(cells[2:4]), try sum(cells[:3]), try sum(cells[8:]), try sum(cells[5:5]), try sum(cells[10:]), try sum(cells[:]));
    print("not parts", try sum(cells[4:k - 4]) catch -1, try sum(cells[k - 8:3]) catch -2, try sum(cells[3:k + 4]) catch -3, try sum(cells[:-k]) catch -4, try sum(cells[2147483647:]) catch -5);
    try set(cells[3:6], 100);
    print("written", try sum(cells), try inner(cells), try sum(GRID[0]), try sum(GRID[0][1:3]), try sum(WIDE[998:]));
    copy(h.text, "hello world");
    try print("views", true ? h.text[:5] : "none", false ? "none" : h.text[:5], true ? h.text : "none");
    print("fallback", h.text[:5] catch "none", h.text[:99] catch "none", NAMES[k] catch "none");
    unsafe { byte* p = h.text; const byte* q = "x"; print("pointed", *(true ? p : q), *(true ? q : p)); }
    try print("text", h.text[6:], try length("abc"[1:]), try length(TEXT[1:3]), len(h.text[1:4]));
    print("copy", try copy(h.text[2:5], "XYZW"), h.text);
    try fill(h.text[0:2], '-');
    print("fill", h.text);
    print("once", try sum(cells[try next():try next() + 1]), calls);
    unsafe { const int* p = GRID[0]; const int* q = &WIDE[999]; const int* r = cells[4:6]; print("pointers", p[2], *q, r[0], r[1]); }
    quit();
}
CB
cat >"$d/wanted" <<'X2'
error Lost true true Lost
error other2::Gone false true Lost
error NotFound false true Lost
error Lost true true Lost
ladder 5 0.333333 4
grid 12339950
name gif
name png
name jpeg
entry one 1 Gif 1 7 1.5 20
entry  5 Gif 0 7 0 0
entry three 5 Jpeg 0 7 0 0
entry four 5 Gif 0 7 0 9
entry  5 Gif 0 7 0 0
entry  5 Gif 0 7 0 0
bits 32 31 0 64 63 32 3 64 40 32 8 3 16777216 578437695752307201 2147483648
maths 5 -2 true 61 21
least 2 2 -1 97 7 0.333333
kinds 4294967295 2147483648 18446744073709551615 -9223372036854775808 true false NotFound 7 0.10000000000000001
plain 2 4 104 0 104 104 -5 0
wide 78 77 -1 -2
module 9 5
parts 45 5 3 17 0 0 45
not parts -1 -2 -3 -4 -5
written 333 324 10 5 77
views hello hello hello world
fallback hello none none
pointed 104 120
text world 2 2 3
copy 3 heXYZ world
fill --XYZ world
once 3 2
pointers 3 77 100 100
X2
run() {
    "$CB" "$d" --headless --ticks 2 --allow unsafe 2>&1 | grep -v '^cbang: ' >"$d/result" || :
    cmp -s "$d/result" "$d/wanted" || { diff "$d/wanted" "$d/result"; exit 1; }
}
run
CBANG_JOBS=4 run

# a table of a running program changes with its code; the struct of its elements can grow
cat >"$main" <<'CB'
struct Item { int id; int cost; }
const Item SHOP[] = { { 1, 10 }, { 2, 20 } };
Item bought;
int total;
void init() { bought = SHOP[1]; }
void tick() { total = 0; for (int i = 0; i < len(SHOP); i++) { total += try SHOP[i].cost; } }
CB
"$CB" "$d" --headless --fps 100 >"$d/log" 2>&1 & pid=$!
wait_for() {
    i=0
    until [ "$("$CB" dump "$d" "$1" 2>/dev/null | sed -n "s/^.*$1 = //p" | head -1)" = "$2" ]; do
        i=$((i + 1)); [ "$i" -lt 200 ] || { "$CB" dump "$d"; cat "$d/log"; exit 1; }
        sleep .05
    done
}
wait_for total 30
sed -i.old 's/int cost; }/int cost; long tax = 3L; }/; s/{ 2, 20 }/{ 2, 25 }, { .id = 3, .cost = 100, .tax = 1L }/; s/total += try SHOP\[i\].cost;/total += try SHOP[i].cost + (int)try SHOP[i].tax;/' "$main"
"$CB" apply "$d" >"$d/result" 2>&1 || { cat "$d/result"; exit 1; }
wait_for total 142
"$CB" dump "$d" bought | tr -d ' \n' | grep -q 'id=2.*cost=20.*tax=3' || { "$CB" dump "$d" bought; exit 1; }
echo "tables and parts: ok"
