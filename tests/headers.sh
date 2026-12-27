#!/bin/sh
# C! files that include C headers and define functions C calls.
set -eu
CB=${CBANG:-"$PWD/cbang"}
[ "$(uname -s)" = Linux ] || { echo "C headers: only on Linux yet"; exit 0; }
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-headers.XXXXXX")
src=$d/changeable
pid=
stop() {
    if [ -n "$pid" ]; then
        "$CB" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
        pid=
    fi
}
trap 'stop; rm -rf "$d"' EXIT
start() {
    "$CB" "$d" --headless "$@" >"$d/out" 2>"$d/err" &
    pid=$!
    i=0
    until "$CB" status "$d" >/dev/null 2>&1; do
        i=$((i+1))
        if [ "$i" -gt 600 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$d/err"; exit 1; fi
        sleep .05
    done
}
has() { printf '%s\n' "$1" | grep -F -q -- "$2" || { printf 'missing %s in\n%s\n' "$2" "$1"; [ ! -f "$d/err" ] || cat "$d/err"; exit 1; }; }
same() { [ "$1" = "$2" ] || { cat "$d/err"; false; } || { printf 'wanted\n%s\ngot\n%s\n' "$1" "$2"; exit 1; }; }
clear() { rm -rf "$src"; mkdir -p "$src"; printf 'void init() { }\nvoid tick() { }\n' >"$src/main.cbang"; }

# No .c file to signal the need for C. Both a build and a cached start
# must notice the header, even with extra space between tokens.
clear
cat > "$src/main.cbang" <<'C'
include  "game.h";
float scale = 4097.0;
void init() {}
void tick() {
    // A function that needs C's names must round the product too.
    float x;
    unsafe { x = factor(scale); }
    print(SPEED, x * x - 16785408.0);
}
C
for speed in 7 8; do
    # glibc's math.h declares functions of NEON and SVE types on arm64.
    printf '#include <math.h>\nenum { SPEED = %s };\nstatic inline float factor(float x) { return x; }\n' "$speed" > "$src/game.h"
    "$CB" "$d" --headless --allow unsafe --ticks 1 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
    same "$(cat "$d/out")" "$speed 0"
done

# A small function may be copied into a caller's file only if it has
# no use for its own C headers. The caller can know another macro by
# the same name, or none at all.
clear
echo '#define ADD_BIAS(x) ((int)((x) + 1))' > "$src/one.h"
echo '#define ADD_BIAS(x) ((int)((x) + 2))' > "$src/two.h"
cat > "$src/main.cbang" <<'C'
include "one.h";
void init() { unsafe { print(other(7), (int)ADD_BIAS(7)); } }
void tick() {}
C
cat > "$src/other.cbang" <<'C'
include "two.h";
unsafe int other(int x) { return (int)ADD_BIAS(x); }
C
"$CB" "$d" --headless --allow unsafe --ticks 1 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
same "9 8" "$(cat "$d/out")"

# The table and both struct names share an ending. Drum is needed only
# through Album's declaration, and must come first in the generated C.
clear
echo '#define STEP 1' > "$src/step.h"
cat > "$src/main.cbang" <<'C'
include "step.h";
struct Drum { int n = 6; }
struct Album { Drum d; }
const int sum[2] = { 3, 4 };
void init() { Album a; print(a.d.n + try sum[STEP]); }
void tick() {}
C
"$CB" "$d" --headless --allow unsafe --ticks 1 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
same "10" "$(cat "$d/out")"

# Fields are looked up after reading every file. Keep the first file's
# anonymous types and macro values even after its tokens are gone.
clear
cat > "$src/first.h" <<'C'
typedef struct { struct { int n; } child; } Outer;
#define EXTRA (3 + 7)
static inline Outer example(void) { return (Outer){ { 9 } }; }
C
cat > "$src/first.cbang" <<'C'
include "first.h";
int early() { unsafe { Outer x = example(); return x.child.n + EXTRA; } }
C
echo '#define EXTRA (7 + 8)' > "$src/last.h"
cat > "$src/main.cbang" <<'C'
include "last.h";
void init() { print(try early(), EXTRA); }
void tick() {}
C
"$CB" "$d" --headless --allow unsafe --ticks 1 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
same "19 15" "$(cat "$d/out")"

# An export alone also needs its C translation unit.
clear
cat > "$src/main.cbang" <<'C'
export
int speed() else 0 { return 7; }
void init() {}
void tick() { print(try speed()); }
C
"$CB" build "$d" >/dev/null

# ---- a type that C only names, and one it knows
clear
cat > "$src/c.h" <<'C'
#include <stddef.h>
#include <stdint.h>
typedef struct Counter Counter;
struct Other;
typedef struct Buf { char *s; size_t len; int kind; unsigned few : 3; int rows[4]; struct { double w; } in; } Buf;
Counter *counter_new(int from);
int counter_add(Counter *c, const uint8_t *d, size_t n, Buf *out);
int counter_seen(const Counter *c, int c1);
struct Other *counter_other(Counter *c);
int other_n(struct Other *o);
int buf_sum(const Buf *b);
double buf_w(const Buf *b, size_t n);
int count_heads(const uint8_t *p, int n);
void counter_free(Counter *c);
enum { KIND_A, KIND_B = 5 };
C
cat > "$src/c.cbang" <<'C'
include "c.h";
struct Other { Counter* up; int n; }
module Cnt {
    error Empty;
    struct Counter { int n; int table[64]; Other other; }
    void bump(Counter& c, const byte[] d) {
        if (len(d) == 0) { fail Empty; }
        for (int i = 0; i < len(d); i++) { c.n += try d[i]; try c.table[try d[i] & 63] += 1; }
    }
    export Counter* counter_new(int from) else null { Counter* c; unsafe { c = new Counter[1]; c.n = from + KIND_B; c.other.up = c; } return c; }
    void longer(Buf& out, int by) { unsafe { out.len += (ulong)(long)by; } }
    export int counter_add(Counter& c, const byte[] d, Buf& out) else -1 { try bump(c, d); try longer(out, len(d)); return c.n; }
    export int counter_seen(const Counter& c, int c1) else -1 { return try c.table[c1 & 63]; }
    export void counter_free(Counter* c) { unsafe { free c; } }
}
C
# the same two types in another file
cat > "$src/d.cbang" <<'C'
include "c.h";
int rows(const int[] r) { int n; for (int i = 0; i < len(r); i++) { n += try r[i]; } return n; }
export Other* counter_other(Counter* c) else null { unsafe { c.other.n = c.n * 2; return &c.other; } }
export int other_n(Other& o) else -1 { int n; unsafe { n = o.up.n; } return n + o.n; }
// reading a struct of C's is ordinary code
export int buf_sum(const Buf& b) else -1 { Buf mine = b; mine.kind = 1; return b.kind * mine.kind + (int)b.few + (int)(uint)b.len + try b.rows[1] + try rows(b.rows); }
export double buf_w(const Buf[] b) else -1.0 { double w; for (int i = 0; i < len(b); i++) { w += try b[i].in.w; } return w; }
// The browser counts UTF-8 characters between newlines this way.
export int count_heads(const byte* p, int n) else -1 {
    int count = 0;
    unsafe { for (int i = 0; i < n; i++) { count += p[i] >> 6 != 2 ? 1 : 0; } }
    return count;
}
C
cat > "$d/m.c" <<'C'
#include "c.h"
#include <stdio.h>
int main(int argc, char **argv) {
    /* Exercise short, unaligned and non-multiple lengths of a vectorized loop. */
    uint8_t bytes[258];
    int heads = 0;
    for (int i = 0; i <= 257; i++) {
        if (count_heads(bytes + 1, i) != heads) return 99;
        if (i < 257) { bytes[i + 1] = i * 37; heads += (bytes[i + 1] & 0xc0) != 0x80; }
    }
    Buf b[2] = {{.kind = 7, .few = 5, .rows = {1, 20, 300, 4000}, .in = {.5}}, {.in = {2}}};
    Counter *c = counter_new(3);
    int n = counter_add(c, (const uint8_t *)"abca", 4, b);
    printf("%d %zu\n", n, b[0].len);
    printf("%d %d %d\n", counter_seen(c, 'a'), counter_add(0, 0, 0, b), counter_add(c, 0, 0, b));
    printf("%d %d %g %g\n", other_n(counter_other(c)), buf_sum(b), buf_w(b, 2), buf_w(0, 2));
    counter_free(c);
    return argc;
}
C
got=$("$CB" --main "$d/m.c" "$d" -- 1 2 2>"$d/err") && rc=0 || rc=$?
same "399 4
2 -1 -1
1197 4357 2.5 -1
3" "$got
$rc"
same 3 "$(grep 'called from C' "$d/err" | grep -vc 'at line 0')"

# The third argument of main is the environment. Other tests here use
# no arguments and two: the caller's function type must match each one.
cat > "$d/env.c" <<'C'
#include <stdio.h>
int main(int argc, char **argv, char **env) { printf("%d %s %d\n", argc, argv[1], env && env[0] != 0); return 0; }
C
same "2 arg 1" "$("$CB" --main "$d/env.c" "$d" -- arg 2>"$d/err")"

# ---- what is beside the program comes before what the program has, unless it says itself that it is weak
cat > "$src/e.c" <<'C'
int given(void) { return 1; }
int theirs(void) { return 10; }
C
echo 'int given(void), theirs(void); int asked(void) { return given() * 100 + theirs(); }' > "$src/f.c"
cat > "$d/w.c" <<'C'
#include <stdio.h>
#define SPARE(name, n) __attribute__((weak)) int name(void) { return n; }
SPARE(given, 2)
SPARE(nowhere, 3)
SPARE(later, 4)
int theirs(void) __attribute__((weak));
int theirs(void) { return 20; }
int asked(void);
int main(void) { int (*g)(void) = given; printf("%d %d %d %d %d\n", given(), g(), nowhere(), later(), asked()); return 0; }
C
echo 'int later(void) { return 5; }' > "$d/w2.c"
same "1 1 3 5 120" "$("$CB" --main "$d/w.c" "$d/w2.c" "$d" 2>"$d/err")"
rm "$src/e.c" "$src/f.c"
C=$src/c.cbang
refuse() {      # what is said, a line more in c.cbang
    cp "$C" "$d/keep"
    printf '%s\n' "$2" >> "$C"
    if out=$("$CB" check "$d" 2>&1); then printf 'accepted: %s\n' "$2"; exit 1; fi
    has "$out" "$1"
    cp "$d/keep" "$C"
}
refuse "writing a struct of C's belongs in unsafe code" 'void w(Buf& b) { b.kind = 1; }'
refuse "writing a struct of C's belongs in unsafe code" 'void w(Buf& b) { b.kind++; }'
refuse "writing a struct of C's belongs in unsafe code" 'void w(Buf& b) { try b.rows[1] = 1; }'
refuse "writing a struct of C's belongs in unsafe code" 'void w(Buf[] b) { try b[0].kind = 1; }'
refuse "writing a struct of C's belongs in unsafe code" 'void w(Buf& b) { Buf o; b = o; }'
refuse "writing a struct of C's belongs in unsafe code" 'void z(int& n) { n = 1; } void w(Buf& b) { try z(b.kind); }'
refuse "cannot be passed where it would be written to" 'void z(int[] n) { } void w(Buf& b) { try z(b.rows); }'
refuse "0.1 is a float here, which cuts it to 0.10000000149011612" 'const double TENTH = 0.1;'
refuse "is a float here" 'double w(double x) { return x > 1.0 ? -0.1 : x; }'
refuse "is a float here" 'double w(double x) { return x * 0.1; }'
refuse "is a float here" 'const double W[2] = { 0.5, 0.3 };'
printf '%s\n' '#define HALF(x) ((short)((x) / 2))' '#define SUM(a, b) ((a) + (b))' >> "$src/c.h"
refuse "argument 1 of h must be int, not void" 'void h(int n) { } unsafe void w(double x) { h(SUM(1, 2)); }'
refuse "belongs in unsafe code" 'int w(Counter* c) { return c.n; }'
refuse "'Cnt::Counter' is private to module Cnt" 'void w() { Cnt::Counter c; }'
refuse "Counter" 'struct Counter { int m; }'
refuse "Buf" 'struct Buf { int m; }'

# ---- exports called by three C threads all the while, and by the program's own thread
clear
mkdir "$src/lib"
cat > "$src/main.cbang" <<'C'
extern void lib_threads();
extern int lib_run();
extern long lib_calls();
int ticks;
long calls;
int ran;
void init() { unsafe { items_setup(); lib_threads(); } }
void tick() { ticks++; unsafe { calls = lib_calls(); ran = lib_run(); } }
C
cat > "$src/lib/lib.h" <<'C'
#ifndef LIB_H
#define LIB_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define LIB_MAX 64
#define LIB_NAME "lib"
#define LIB_HALF 0.5
#define LIB_LEN(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define LIB_CHECK(c, msg) do { if (!(c)) lib_note(msg); } while (0)
typedef enum { SHAPE_DOT, SHAPE_BOX = 5, SHAPE_ROUND } Shape;
typedef struct Item Item;
typedef int (*ItemFn)(Item *it, void *user);
typedef union { int i; float f; } Num;
struct Item {
    Item *next;
    const char *name;
    Shape shape;
    unsigned on : 1, level : 5;
    bool big;
    char tag;
    uint8_t rgb[3];
    Num num;
    double at[2];
    ItemFn changed;
    void *user;
    int ndata;
    short data[];
};
typedef struct { int w, h; bool alpha; } Info;
extern Item *lib_items;
extern int lib_count, lib_notes;
extern const int lib_primes[4];
static inline int lib_twice(int x) { return 2 * x; }
void lib_note(const char *text);
Item *lib_add(const char *name, int ndata);
int lib_each(ItemFn f, void *user);
void lib_threads(void);
long lib_calls(void);
int lib_run(void);
/* in C! */
int item_sum(const Item *it);
int item_grow(Item *it, void *user);
void items_setup(void);
bool info_read(const uint8_t *data, size_t n, Info *out);
int info_sum(const unsigned char *data, int n);
int deep(int n);
int long_one(int n);
int on_main(int n);
#endif
C
cat > "$src/lib/core.c" <<'C'
#include "lib.h"
#include <stdlib.h>
#include <pthread.h>
#include <unistd.h>
Item *lib_items;
int lib_count, lib_notes;
const int lib_primes[4] = { 2, 3, 5, 7 };
static long calls;
void lib_note(const char *text) { fprintf(stderr, "note: %s\n", text); lib_notes++; }
Item *lib_add(const char *name, int ndata) {
    Item *it = calloc(1, sizeof *it + (size_t)ndata * sizeof(short));
    it->name = name;
    it->ndata = ndata;
    for (int i = 0; i < ndata; i++) it->data[i] = (short)(i + 1);
    it->next = lib_items;
    lib_items = it;
    lib_count++;
    return it;
}
int lib_each(ItemFn f, void *user) { int s = 0; for (Item *it = lib_items; it; it = it->next) s += f(it, user); return s; }
static void die(const char *what, long is) { fprintf(stderr, "wrong: %s %ld\n", what, is); _exit(9); }
static void *work(void *arg) {
    unsigned char ok[12] = { 'I', 'N', 1, 0, 2, 0, 1 }, bad[3] = { 'I', 'N', 9 };
    for (long i = 0;; i++) {
        Info in = { 0 };
        if (!info_read(ok, sizeof ok, &in) || in.w != 1 || in.h != 2 || !in.alpha) die("info_read", in.w);
        if (info_read(bad, sizeof bad, &in)) die("a short one", 0);
        if (info_read(NULL, 5, &in)) die("NULL", 0);
        if (info_sum(ok, 7) != 'I' + 'N' + 4) die("info_sum", info_sum(ok, 7));
        if (info_sum(ok, -1) != -7) die("info_sum -1", info_sum(ok, -1));
        if (deep(50) != 50) die("deep", deep(50));
        if (deep(5000) != -1) die("too deep", deep(5000));
        if (i % 1000 == 0 && long_one(1 << 30) != -2) die("long", 0);
        if (on_main(1) != -3) die("on_main", on_main(1));
        __atomic_fetch_add(&calls, 1, __ATOMIC_RELAXED);
        if (i % 64 == 0) usleep(200);
    }
    return arg;
}
void lib_threads(void) { for (int i = 0; i < 3; i++) { pthread_t t; pthread_create(&t, NULL, work, NULL); pthread_detach(t); } }
long lib_calls(void) { return __atomic_load_n(&calls, __ATOMIC_RELAXED); }
int lib_run(void) { return on_main(4); }
C
cat > "$src/lib/info.cbang" <<'C'
include "lib.h";

error Short;
error NotOne;

int u16(const byte[] d, int at) { return try d[at] + try d[at + 1] * 256; }

export bool info_read(const byte[] d, Info* out) else false {
    if (len(d) < 7) fail Short;
    if (try d[0] != 'I' || try d[1] != 'N') fail NotOne;
    int w = try u16(d, 2);
    int h = try u16(d, 4);
    bool alpha = try d[6] != 0;
    unsafe { out.w = w; out.h = h; out.alpha = alpha; }
    return true;
}

export int info_sum(const byte[] d) else -7 {
    int s = 0;
    for (int i = 0; i < len(d); i++) s += try d[i];
    return s;
}

depth(100) export int deep(int n) else -1 { return n == 0 ? 0 : 1 + try deep(n - 1); }

budget(100000) export int long_one(int n) else -2 {
    int s = 0;
    for (int i = 0; i < n; i++) s += i & 3;
    return s;
}

int seen[4];
main export int on_main(int n) else -3 { try seen[n - 1]++; return try seen[n - 1]; }
C
cat > "$src/lib/items.cbang" <<'C'
include "lib.h";

const int STEP = 3;

unsafe int each(Item* it, void* user) {
    int* n = (int*)user;
    *n += 1;
    return it.ndata + lib_twice(1);
}

unsafe export int item_sum(const Item* it) {
    int s = 0;
    for (int i = 0; i < it.ndata; i++) s += it.data[i];
    return s;
}

unsafe export int item_grow(Item* it, void* user) {
    it.level += 1;
    it.num.i += STEP;
    it.at[1] = it.at[1] + LIB_HALF;
    return each(it, user);
}

unsafe export int item_hidden(Item* it, void* user) { return (int)it.level; }

unsafe export void items_setup() {
    Item* a = lib_add("one", 3);
    a.shape = SHAPE_ROUND;
    a.on = 1;
    a.level = 30;
    a.big = true;
    a.tag = 'x';
    a.rgb[1] = 200;
    a.at[0] = 1.5;
    a.changed = item_grow;
    Item* b = lib_add(LIB_NAME, LIB_MAX);
    b.changed = item_hidden;
    LIB_CHECK(a.shape == SHAPE_ROUND, "shape");
    LIB_CHECK(a.shape == SHAPE_BOX, "a note");
    int n = 0;
    int r = a.changed(a, &n);
    if (n != 1 || r != 5) lib_note("changed");
    r = lib_each(item_hidden, null);
    if (r != 31) lib_note("each");
    if (lib_primes[2] != 5 || (int)LIB_LEN(lib_primes) != 4) lib_note("primes");
    Info inf;
    inf.w = 3;
    inf.alpha = false;
    Info* p = &inf;
    p.h = p.w + 1;
    if (sizeof(Info) != 12 || inf.h != 4) lib_note("info");
    a.changed = null;
    if (a.changed != null) lib_note("null");
}
C
start --allow unsafe
i=0; until [ "$("$CB" dump "$d" calls | sed 's/.*= *//')" -gt 200 ]; do i=$((i+1)); [ $i -lt 200 ] || { cat "$d/err"; exit 1; }; sleep .05; done
has "$("$CB" errors "$d")" Short
has "$("$CB" errors "$d")" NotAllowed
sed -i 's/h = try u16(d, 4)/h = try u16(d, 4) + 0/; s/if (len(d) < 7) fail Short/if (len(d) < 6) fail Short/' "$src/lib/info.cbang"
has "$("$CB" apply "$d")" "ok:"
sed -i 's/ndata + lib_twice(1)/ndata + lib_twice(1) + 0/' "$src/lib/items.cbang"
has "$("$CB" apply "$d")" "ok:"
was=$("$CB" dump "$d" calls | sed 's/.*= *//'); sleep .2
[ "$("$CB" dump "$d" calls | sed 's/.*= *//')" -gt "$was" ] || { echo "the threads stopped"; exit 1; }
stop
if grep -E 'wrong|note:' "$d/err" | grep -v 'a note'; then exit 1; fi
C=$src/lib/info.cbang
refuse "info_twice can fail, and C knows no Errors" 'int g1; export int info_twice(int n) { return n; }'
refuse "C may call deep2 on any thread, so it cannot use the global" 'export int deep2(int n) else -1 { seen[0] = 1; return 1; }'
refuse "defined twice" 'export bool item_sum(int n) else false { return true; }'
refuse "half can fail" 'export int half() { return 1; }'
refuse "calling lib_note belongs in unsafe code" 'void f1() { lib_note("x"); }'
refuse "unknown function" 'unsafe void f2() { lib_nothing(); }'
refuse "has no field" 'unsafe void f3() { Item it2; it2.nothing = 1; }'
refuse "cannot initialise int" 'unsafe void f4() { int x4 = lib_items; }'
refuse "argument 1 of lib_note must be const byte*, not int" 'unsafe void f5() { lib_note(5); }'
refuse "lib_twice takes 1 argument, not 2" 'unsafe void f6() { lib_twice(1, 2); }'
refuse "LIB_CHECK is a macro that takes arguments" 'unsafe void f7() { int x7 = LIB_CHECK; }'
refuse "Info is C" 'Info gi;'
refuse "Info is C" 'struct Mine { Info i; }'
refuse "is const" 'unsafe void f9() { lib_primes[1] = 2; }'
refuse "cannot assign float to uint" 'unsafe void f10() { lib_items.level = 1.5; }'
refuse "cannot initialise ItemFn" 'unsafe void f11() { ItemFn f = item_sum; }'
refuse "following a pointer belongs in unsafe code" 'int u5() { Item* i = null; return i.level; }'
refuse "budget takes a whole number" 'budget(0) export int zero(int n) else 1 { return 1; }'
refuse "nonsense returns int, not bool" 'export int nonsense(int n) else true { return 1; }'
refuse "$(case $(${CBANG_CC:-cc} --version) in *clang*) echo "'nothere.h' file not found";; *) echo 'nothere.h: No such file';; esac)" 'include "nothere.h";'
refuse "memory belongs in unsafe code" 'void f17() { float half17 = LIB_HALF; string s = LIB_NAME; }'
refuse "changed takes 2 arguments, not 1" 'unsafe void f21() { lib_items.changed(lib_items); }'
refuse "is a bit-field, volatile or atomic" 'unsafe void f22() { int a = &lib_items.level; }'
refuse "C may call cb3 on any thread" 'unsafe export void cb3(void* p) { ticks = 3; }'

printf '%s\n' \
    'export int lib_run2(byte[] d) else 1 { return 2; }' \
    'unsafe void f8(Info v) { }' \
    'struct Mine2 { Info* i; }' \
    'unsafe void f13() { printf("%d %s\n", 5, "x"); }' \
    'unsafe void f14() { printf("%d\n", 5L); }' \
    'unsafe export int late_one(int n) { return 1; }' \
    'unsafe void f16() { int k16 = sizeof(Item) + sizeof(Num); Num u16b; u16b.f = 1.5f; k16 = u16b.i; }' \
    'unsafe void f18() { Item* p = new Item[2]; p[1].level = 3; free(p); }' \
    'main export void cb2(void* p) { ticks = 3; }' \
    >> "$C"
has "$("$CB" check "$d" 2>&1)" "ok:"

# ---- a file of C's becomes one of C!'s and back while the program runs, its statics' values with it
clear
rm -rf "$d/binary"
mkdir "$src/lib"
cat > "$src/main.cbang" <<'C'
extern void core_tick(int n);
extern int core_id();
extern int zoom_count();
extern double zoom_last();
int ticks;
int id;
int seen_count;
double seen_last;
int wrong;
void init() { }
void tick() {
    ticks++;
    unsafe { core_tick(ticks); id = core_id(); seen_count = zoom_count(); seen_last = zoom_last(); }
    if (id != ticks || seen_count != ticks + 10 || seen_last != (double)ticks + (double)ticks * 1000.0 + 1.0) wrong++;
}
C
cat > "$src/lib/core.c" <<'C'
#include "zoom.h"
#include <stdlib.h>
static struct { TimerFn f; void *d; } t[8];
static int nt;
static Page *a;
void timer(TimerFn f, void *d) { t[nt].f = f; t[nt++].d = d; }
void timers(void) { for (int i = 0; i < nt; i++) t[i].f(t[i].d); }
void core_tick(int n) { if (!a) a = calloc(1, sizeof *a); zoom_set(a, n); timers(); }
int core_id(void) { return a->id; }
C
cat > "$src/lib/zoom.c" <<'C'
#include "zoom.h"
#include <stddef.h>
static int count = 10;
static double last;
static Page *pages;
static short steps[4] = { 1, 2, 3, 4 };
static Page *late_page;
static int fired;
static void late(void *d) { Page *p = d; p->id++; fired++; }
int zoom_set(Page *p, double z) {
    if (!p->next && p != pages) { p->next = pages; pages = p; timer(late, p); }
    p->zoom = last = z;
    steps[count & 3]++;
    late_page = p;
    return ++count;
}
int zoom_count(void) { return count; }
double zoom_last(void) { return last + (pages ? pages->id : 0) * 1000 + (late_page != NULL); }
C
cat > "$src/lib/zoom.h" <<'C'
#ifndef ZOOM_H
#define ZOOM_H
typedef struct Page { int id; double zoom; struct Page *next; } Page;
typedef void (*TimerFn)(void *data);
int zoom_set(Page *p, double z);
int zoom_count(void);
double zoom_last(void);
void timer(TimerFn f, void *data);
void timers(void);
#endif
C
cat > "$d/zoom.cbang" <<'C'
include "zoom.h";

int count;
double last;
Page* pages;
short steps[4];
Page* late_page;
int fired;

main export void late(void* d) { unsafe { Page* p = (Page*)d; p.id++; } fired++; }

unsafe main export int zoom_set(Page* p, double z) {
    if (p.next == null && p != pages) { p.next = pages; pages = p; timer(late, p); }
    p.zoom = z;
    last = z;
    steps[count & 3]++;
    late_page = p;
    count++;
    return count;
}
main export int zoom_count() else 0 { return count; }
unsafe main export double zoom_last() {
    int first = 0;
    if (pages != null) first = pages.id;
    return last + (double)(first * 1000) + (late_page != null ? 1.0 : 0.0);
}
C
cp "$src/main.cbang" "$src/lib/zoom.c" "$d/"
start --allow unsafe
sleep .3
for k in 1 2; do
    rm "$src/lib/zoom.c"; cp "$d/zoom.cbang" "$src/lib/"
    sed -i '/^extern.*zoom_/d; s/= zoom_count()/= try zoom_count()/' "$src/main.cbang"
    has "$("$CB" apply "$d")" "ok:"
    sleep .1
    out=$("$CB" dump "$d"); has "$out" "fired = "; has "$out" "wrong = 0"
    rm "$src/lib/zoom.cbang"; cp "$d/zoom.c" "$src/lib/"; cp "$d/main.cbang" "$src/"
    has "$("$CB" apply "$d")" "ok:"
    sleep .1
    out=$("$CB" dump "$d"); has "$out" "wrong = 0"
done
was=$("$CB" dump "$d" ticks | sed 's/.*= *//'); sleep .2
[ "$("$CB" dump "$d" ticks | sed 's/.*= *//')" -gt "$was" ] || { echo "the program stopped"; exit 1; }
stop

# ---- C keeps pointers to structs that are C!'s own: they get more fields, and the file is C's and C!'s in turn
clear
rm -rf "$d/binary"
cat > "$src/c.h" <<'C'
typedef struct Counter Counter;
Counter *counter_new(int from);
int counter_add(Counter *c, int n);
int core_tick(int n);
C
cat > "$src/core.c" <<'C'
#include "c.h"
static Counter *c[3];
int core_tick(int n) {
    int s = 0;
    for (int i = 0; i < 3; i++) {
        if (!c[i]) c[i] = counter_new(i);
        s += counter_add(c[i], 1);
    }
    return s - n * 3;
}
C
cat > "$src/count.cbang" <<'C'
include "c.h";
module Count {
    struct Counter { int n; Counter* self; int rows[5]; Counter* next; }
    Counter* all;
    main export Counter* counter_new(int from) else null { Counter* c; unsafe { c = new Counter[1]; c.n = from; c.self = c; c.next = all; } all = c; return c; }
    main export int counter_add(Counter& c, int n) else -1000 { unsafe { c.self.n += n; } return c.n + (all == null ? 100 : 0); }
}
C
cat > "$d/count.c" <<'C'
#include "c.h"
#include <stdlib.h>
struct Counter { int n; Counter *self; int rows[5]; Counter *next; };
static Counter *all;
Counter *counter_new(int from) { Counter *c = calloc(1, sizeof *c); c->n = from; c->self = c; c->next = all; all = c; return c; }
int counter_add(Counter *c, int n) { c->self->n += n; return c->n + (all ? 0 : 100); }
C
printf 'extern int core_tick(int n);\nint ticks;\nint s;\nvoid init() { }\nvoid tick() { ticks++; unsafe { s = core_tick(ticks); } }\n' >"$src/main.cbang"
start --allow unsafe
sum() { sleep .1; same "  s = 3" "$("$CB" dump "$d" s)"; }
sum
cp "$src/count.cbang" "$d/count.cbang"
rm "$src/count.cbang"; cp "$d/count.c" "$src/"
has "$("$CB" apply "$d")" "ok:"; sum
rm "$src/count.c"; cp "$d/count.cbang" "$src/"
sed -i 's/Counter\* next; }/Counter* next; int more[2]; }/; s/return c.n +/try c.more[1]++; return c.n + try c.more[1] * 0 +/' "$src/count.cbang"
has "$("$CB" apply "$d")" "ok:"; sum
no() { if out=$("$CB" apply "$d" 2>&1); then echo "applied: $1"; exit 1; fi; has "$out" "$1"; sum; }
cp "$src/count.cbang" "$d/more.cbang"
sed -i 's/int more\[2\]; }/int more[2]; int lots[50]; }/' "$src/count.cbang"
no "Count::Counter.lots does not fit into the Count::Counter structs that exist"
rm "$src/count.cbang"; cp "$d/count.c" "$src/"
sed -i 's/int n; Counter \*self;/int n; long lots[50]; Counter *self;/' "$src/count.c"
no "Counter.lots"
sed -i 's/long lots.50.; Counter \*self;/Counter *self;/; s/int rows/unsigned char rows/' "$src/count.c"
no "Counter.rows"
cp "$d/count.c" "$src/"
has "$("$CB" apply "$d")" "ok:"; sum
rm "$src/count.c"; cp "$d/count.cbang" "$src/"
sed -i 's/int rows\[5\]/int rows[6]/' "$src/count.cbang"
no "struct Counter was C's, where its 'rows' is int[5] and not what it is in C!"
cp "$d/count.cbang" "$src/"
has "$("$CB" apply "$d")" "ok:"; sum
stop

# ---- --main: the program's code with the main() of a file beside it, which can bring its own of what the program has
clear
rm -rf "$d/binary"
mkdir "$src/lib" "$d/t"
cat > "$src/lib/a.h" <<'C'
#pragma weak a_hook
int a_twice(int n);
int a_read(void);
int a_hook(void);
int a_calls(void);
int half(int n);
C
cat > "$src/lib/a.c" <<'C'
#include "a.h"
static int calls;
int a_twice(int n) { calls++; return 2 * n + a_read() + (a_hook ? a_hook() : 0) + half(4); }
int a_calls(void) { return calls; }
C
printf '#include "a.h"\nint a_read(void) { return 1; }\n' >"$src/lib/read.c"
printf 'include "a.h";\nexport int half(int n) else -1 { if (n < 0) { fail OutOfBounds; } return n / 2; }\n' >"$src/lib/half.cbang"
cat > "$d/t/plain.c" <<'C'
#include "../changeable/lib/a.h"
#include "extra.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    int r = a_twice(10);
    printf("%d %d %d", r, a_calls(), EXTRA);
    for (int i = 1; i < argc; i++) printf(" %s", argv[i]);
    printf("\n");
    fflush(stdout);
    if (argc > 1 && !strcmp(argv[1], "abort")) abort();
    return argc;
}
C
printf '#define EXTRA 7\n' >"$d/t/extra.h"
sed 's/^int main/int a_read(void) { return 100; }\nint a_hook(void) { return 1000; }\nint main/' "$d/t/plain.c" >"$d/t/stub.c"
printf 'int a_read(void) { return 200; }\n' >"$d/t/more.c"
run() { rc=0; "$CB" --main "$@" 2>"$d/err" || rc=$?; echo "exit $rc"; }
export CBANG_MAIN_FLAGS="-I$d/t"
same "23 1 7 x y z
exit 3" "$(run "$d/t/plain.c" "$d" -- x "y z")"
same "1122 1 7
exit 1" "$(run "$d/t/stub.c" "$d")"
same "222 1 7
exit 1" "$(run "$d/t/plain.c" "$d/t/more.c" "$d")"
same "23 1 7 abort
exit 134" "$(run "$d/t/plain.c" "$d" -- abort)"
printf 'int main(void) { return nothing; }\n' >"$d/t/bad.c"
same "exit 126" "$(run "$d/t/bad.c" "$d")"
has "$(cat "$d/err")" "bad.c"
rm -rf "$d/binary"
for i in 1 2 3 4 5 6; do if [ $((i % 2)) = 0 ]; then f=plain; else f=stub; fi; CBANG_JOBS=2 "$CB" --main "$d/t/$f.c" "$d" >"$d/out.$i" 2>"$d/err.$i" & done
wait
same "$(printf '1122 1 7\n1122 1 7\n1122 1 7\n23 1 7\n23 1 7\n23 1 7')" "$(sort "$d"/out.?)"
unset CBANG_MAIN_FLAGS
[ -z "$(ls "$d/binary" | grep '\.so$' || :)" ] || { ls "$d/binary"; echo "--main left a library behind"; exit 1; }

# ---- text that C gives without a length, text(p), and C's vectors
clear
rm -rf "$d/binary"
cat > "$src/s.h" <<'C'
#include <stddef.h>
typedef struct { char *host; int port; } Url;
int letters(const char *s);
int joined(const char *a, const char *b, size_t nb, int more);
int two(const char *a, const char *b);
int port(const Url *u, const char *of);
int raw(const char *s, size_t n);
int hash(const void *p, size_t n, unsigned char out[4]);
void wipe(void *p, int n);
void add16(unsigned char *a, const unsigned char *b, int n);
int misc(int x);
int said(char *out);
int near(const Url *u, const char *s);
size_t longest(const char *const *names, size_t n);
size_t second(const char *const *names, size_t n);
const unsigned char *rest(const char *s);
C
cat > "$src/s.cbang" <<'C'
include "s.h";
include "stdio.h";
struct Pair { int a; float b; }
unsafe int says(const Pair& p, int& n, byte* out) { return snprintf(out, 20uL, "%d %g %d %s", p.a, p.b, n, "x"); }
const byte BLANK[] = " \t\n\f\r";
const byte* const* kept;
unsafe main export ulong longest(const byte* const[] names) {
    int most;
    for (int i = 0; i < len(names); i++) { most = max(most, len(text(names[i]))); }
    const byte* const* p = names;
    kept = (const byte* const*)p;
    return (ulong)most;
}
unsafe main export ulong second(const byte* const* names, ulong n) { const byte** mine = new const byte*[2] catch { return 0uL; }; mine[1] = names[1]; kept = mine; int k = len(text(kept[1])); free(mine); return (ulong)k + n; }
int nothing(const byte* p, int n) { if (n > 99) { fail NotFound; } return n; }
unsafe int nothing_at(const byte[] d) { return nothing(&d[0], len(d)) catch -1; }
unsafe int read_at(const byte[] d) { return nothing(null, d[0]) catch -1; }
unsafe main export int near(const Url& u, const byte[] s) {
    byte w[4];
    const byte* none = null;
    copy(w, 2, text(none), 0, len(w));
    copy(w, text(none));
    int a = nothing_at(s[0:0]) * 10 + read_at(s[0:0]);
    return a * 1000000 + (Near::third(s) catch 0) * 1000 + (Near::host(u) catch 0) * 10 + (Near::times() catch 0);
}
export const byte* rest(const byte[] s) else null { int at = skip(s, BLANK); const byte* p = null; if (at < len(s)) { unsafe { p = &s[at]; } } return p; }
unsafe export int said(byte* out) { Pair p; p.a = 7; p.b = 1.5; int n = -3; return says(p, n, out); }
export int letters(const byte[] s) else -1 { return len(s); }
export int joined(const byte[] a, const byte[] b, int more) else -1 { return len(a) * 100 + len(b) * 10 + more; }
unsafe export int two(const byte[] a, const byte[] b) { return len(a) * 10 + len(b); }
export int port(const Url& u, const byte* of) else -1 { bool same; unsafe { same = equal(text(u.host), text(of)); } return same ? u.port : 0; }
export int hash(const byte[] p, byte* out) else -1 { unsafe { out[3] = (byte)len(p); } return count(p, 'a'); }
export void wipe(byte[] p) { fill(p, 'w'); }
export int raw(const byte* s, ulong n) else -1 { int k; unsafe { k = count(text(s), 'a'); k += try Own::zero(2); } return k + (int)n; }
C
cat > "$src/near.cbang" <<'C'
include "string.h";
include "s.h";
const int NEAR = 3;
module Near {
    int calls;
    // copied to who calls them, though this file knows C's names
    pub unsafe int load(const byte* p) { int v; memcpy(&v, p, (ulong)sizeof(int)); return v; }
    pub int third(const byte[] v) { calls++; int k; unsafe { k = load(&v[0]); } return max(k >> 16 & 255, NEAR - 200) + (int)try strlen_of(v); }
    ulong strlen_of(const byte[] v) { unsafe { return strlen(&v[0]); } }
    // and these are not
    pub int host(const Url& u) { return u.port; }
    pub int times() { return calls; }
}
C
cat > "$src/own.cbang" <<'C'
extern void* calloc(ulong n, ulong size);      // a file without a header; its small functions are copied to where they are called
module Own { pub int zero(int n) { unsafe { byte* p = (byte*)calloc(1uL, (ulong)n); int x = p[1]; free(p); return x; } } }
C
refuse_s() { cp "$src/s.cbang" "$d/keep"; printf '%s\n' "$2" >>"$src/s.cbang"; if out=$("$CB" check "$d" 2>&1); then echo "accepted: $2"; exit 1; fi; has "$out" "$1"; cp "$d/keep" "$src/s.cbang"; }
refuse_s "text(p) belongs in unsafe code" 'int t(byte* p) { return len(text(p)); }'
refuse_s "text(p) takes a pointer to bytes that end with a zero, not int*" 'unsafe int t(int* p) { return len(text(p)); }'
refuse_s "this pointer is const and cannot be written through" 'unsafe void t(const byte* const* p) { p[0] = null; }'
refuse_s "argument 1 of t must be const byte* const[]" 'void t(const byte* const[] p) { } unsafe void t2(byte** p) { t(p) catch { } }'
refuse_s "is not what C has been told" 'export int misc(const byte[] s) else 1 { return 1; }'
cat > "$d/s.c" <<'C'
#include "s.h"
#include <stdio.h>
#include <string.h>
#if defined __SSE2__
#include <emmintrin.h>
static int same(int x) {
    __m128i r[4], z = _mm_setzero_si128();
    r[0] = _mm_set1_epi32(x); r[1] = _mm_slli_epi16(r[0], 3); r[2] = _mm_srli_si128(r[1], 8); r[3] = _mm_shuffle_epi32(r[2], 0x4e);
    r[3] = _mm_add_epi32(_mm_add_epi32(r[3], r[3]), r[0]);
    return _mm_cvtsi128_si32(r[3]) + _mm_movemask_epi8(_mm_cmpgt_epi32(r[3], z)) + (int)_mm_cvtss_f32(_mm_cvtepi32_ps(r[3])) + _mm_cvtsi128_si32(_mm_srli_epi32(r[0], 2)) + 16;
}
#endif
int main(void) {
    Url u = { "a.org", 80 };
    printf("%d %d %d %d\n", letters("hello"), letters(""), letters(NULL), joined("ab", "xyz!", 3, 7));
    printf("%d %d %d %d %d\n", two("four", NULL), port(&u, "a.org"), port(&u, "b.org"), port(NULL, "a"), raw("banana", 5));
#if defined __SSE2__
    unsigned char a[40], b[40];
    for (int i = 0; i < 40; i++) { a[i] = (unsigned char)i; b[i] = 2; }
    add16(a, b, 40);
    if (a[31] != 33 || a[32] != 32 || misc(16) != same(16) || misc(-9) != same(-9)) printf("vectors\n");
#endif
    unsigned char out[4] = "", w[4] = "abc";
    wipe(w, 2);
    printf("%d %d %s\n", hash("abab", 4, out), hash(NULL, 1, out), w);
    if (out[3] != 4) printf("out\n");
    char line[20];
    int n = said(line);
    printf("%d %s\n", n, line);
    printf("%d\n", near(&u, "abcd"));
    const char *const list[] = { "ab", "abcde", "abc" };
    printf("%d %d\n", (int)longest(list, 3), (int)second(list, 3));
    if (*rest("\f\r\n two") != 't' || rest(" \f")) printf("rest\n");
    return 0;
}
C
if printf '#if !defined __SSE2__\n#error\n#endif\n' | cc -E - >/dev/null 2>&1; then cat > "$src/v.cbang" <<'C'
include "s.h";
include "emmintrin.h";
const int TWO = 2;
struct Row { __m128i* at; }
unsafe export void add16(byte* a, const byte* b, int n) {
    for (int i = 0; i + 16 <= n; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i*)(a + i));
        _mm_storeu_si128((__m128i*)(a + i), _mm_add_epi8(x, _mm_loadu_si128((const __m128i*)(b + i))));
    }
}
unsafe __m128i twice(__m128i v, const __m128i* w) { return _mm_add_epi32(_mm_add_epi32(v, v), *w); }
unsafe export int misc(int x) {
    __m128i r[5]; __m128i zero = _mm_setzero_si128();
    r[0] = _mm_set1_epi32(x);
    r[1] = _mm_slli_epi16(r[0], 3);
    r[2] = _mm_srli_si128(r[1], 8);
    r[3] = _mm_shuffle_epi32(r[2], 0x4e);
    r[3] = twice(r[3], &r[0]);
    __m128 f = _mm_cvtepi32_ps(*(const __m128i_u*)&r[3]);
    r[4] = _mm_or_si128(_mm_srli_si128(r[1], 8), zero);
    return _mm_cvtsi128_si32(r[3]) + _mm_movemask_epi8(_mm_cmpgt_epi32(r[3], zero)) + (int)_mm_cvtss_f32(f) + _mm_cvtsi128_si32(_mm_srli_epi32(r[0], TWO)) + sizeof(__m128i);
}
C
fi
same "5 0 -1 237
40 80 0 -1 8
2 -1 wwc
10 7 1.5 -3 x
-896199
5 8" "$("$CB" --main "$d/s.c" "$d" 2>"$d/err" || cat "$d/err")"

# arm_neon.h declares groups of vectors by pragma with gcc, as structs
# with clang. A C file needs the same types in its separate memory file.
if [ "$(uname -m)" = aarch64 ]; then
    clear
    echo 'int update(unsigned char x);' > "$src/neon.h"
    cat > "$src/neon.c" <<'C'
#include <arm_neon.h>
#include "neon.h"
static uint8x16x2_t state;
int update(unsigned char x) {
    state.val[1] = vdupq_n_u8(x);
    state.val[0] = vqaddq_u8(state.val[0], state.val[1]);
    return vmaxvq_u8(state.val[0]);
}
C
    cat > "$src/main.cbang" <<'C'
include "neon.h";
include "arm_neon.h";
unsafe uint8x16_t mix(uint8x16_t a, uint8x16_t b) { return vqaddq_u8(vaddq_u8(a, b), b); }
unsafe void sample(byte* dst, byte a, byte b) {
    uint8x16x2_t pair;
    pair.val[0] = vdupq_n_u8(a);
    pair.val[1] = vdupq_n_u8(b);
    vst1q_u8(dst, mix(pair.val[0], pair.val[1]));
}
void init() {
    byte data[34];
    unsafe { sample(&data[1], 145, 90); sample(&data[17], 221, 62); }
    print(data[0], data[16], data[17], data[32], data[33]);
}
void tick() { unsafe { print(update(141), sizeof(uint8x16x2_t)); } }
C
    "$CB" "$d" --headless --allow unsafe --ticks 2 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
    same "0 255 89 89 0
141 32
255 32" "$(cat "$d/out")"
fi
# The two-byte __bf16 has its own signature, distinct from bool both
# alone and before another field.
if printf '__bf16 v;\n' | ${CBANG_CC:-cc} -x c -fsyntax-only - >/dev/null 2>&1; then
    clear
    echo '__bf16 weight, weights[1]; struct Sample { __bf16 value; char tag; } sample;' > "$src/sample.c"
    start --allow unsafe --paused
    # Ten more need twenty bytes, more than the sixteen in reserve.
    echo '_Bool weight; __bf16 weights[11]; struct Sample { _Bool value; char tag; } sample;' > "$src/sample.c"
    if out=$("$CB" apply "$d" --quick 2>&1); then echo 'changed __bf16 to bool'; exit 1; fi
    has "$out" 'Sample.value cannot change from __bf16 to bool'
    has "$out" "global 'weight' cannot change from __bf16 to bool"
    has "$out" "global 'weights' cannot change"
    stop
fi
# Plain char in C follows the C compiler's flags, including in character
# constants and array bounds. A C! character is a byte either way.
clear
cat > "$src/codes.h" <<'C'
#define HIGH ((char)255)
enum { ESC = '\x80' };
static inline int high(void) { return (char)255; }
C
cat > "$src/main.cbang" <<'C'
include "codes.h";
void init() { unsafe { print(HIGH, high(), ESC, '\xff'); } }
void tick() {}
C
cat > "$src/codes.c" <<'C'
int values['\xff' < 0 ? 128 : 8];
C
echo '-funsigned-char' > "$src/c.flags"
start --allow unsafe --paused
has "$(cat "$d/out")" '255 255 128 255'
echo '-fsigned-char' > "$src/c.flags"
if out=$("$CB" apply "$d" --quick 2>&1); then echo 'missed growth of values'; exit 1; fi
has "$out" "global 'values' cannot change"
stop
"$CB" "$d" --headless --allow unsafe --ticks 1 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
has "$(cat "$d/out")" '-1 -1 -128 255'

# A change in C should not recompile any of a large program's C! bodies.
clear
echo 'int one(void);' > "$src/one.h"
echo 'int one(void) { return 1; }' > "$src/one.c"
echo 'include "one.h"; int get() { unsafe { return one(); } }' > "$src/get.cbang"
{
    printf 'void init() { print(try get()); }\nvoid tick() { print("'
    head -c 1048576 /dev/zero | tr '\000' x
    echo '"); }'
} > "$src/main.cbang"
cat > "$d/cc" <<'C'
#!/bin/sh
for arg do
    case $arg in
        *.u[0-9]*.c) grep -q '^CB_FN .* fn_\(init\|tick\)(' "$arg" && echo "$arg" >> "$BUILT";;
    esac
done
exec $REAL_CC "$@"
C
chmod +x "$d/cc"
(
    export REAL_CC=${CBANG_CC:-cc} CBANG_CC="$d/cc" CBANG_JOBS=2 BUILT="$d/built" CBANG_CACHE="$d/cache"
    "$CB" build "$d" >/dev/null
    [ "$(wc -l < "$BUILT")" -eq 2 ]
    : > "$BUILT"
    echo 'int one(void) { return 2; }' > "$src/one.c"
    "$CB" build "$d" >/dev/null
    [ ! -s "$BUILT" ] || { echo 'C edit recompiled C! functions'; exit 1; }
)

echo 'C headers passed'
