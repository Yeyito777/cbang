#!/bin/sh
# Structs of C!'s whose objects only C holds: a change is laid out against those that exist, or refused.
set -eu
CB=${CBANG:-"$PWD/cbang"}
[ "$(uname -s)" = Linux ] || { echo "held: C files are for Linux only yet"; exit 0; }
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-held.XXXXXX")
src=$d/changeable
trap '"$CB" quit "$d" >/dev/null 2>&1 || :; wait; rm -rf "$d"' EXIT
fail() { echo "FAILED: $*"; [ ! -f "$d/err" ] || tail -5 "$d/err"; exit 1; }
mkdir -p "$src"
cat > "$src/t.h" <<'C'
#include <stdlib.h>
typedef struct Z Z;
Z *z_new(int i);
long z_sum(Z *z);
long z_more(Z *z);
void *u_new(void);
long u_sum(void *u);
void *zeros(size_t n);
void *raw(size_t n);
C
cat > "$src/keep.c" <<'C'
#include "t.h"
static Z *kept[3];
static void *other;
void *zeros(size_t n) { return calloc(1, n); }
void *raw(size_t n) { void *p = malloc(n); __builtin_memset(p, 90, n); return p; }
long keep_sum(void) {
    long s = 0;
    for (int i = 0; i < 3; i++) { if (!kept[i]) kept[i] = z_new(i); s = s * 7 + z_sum(kept[i]); }
    if (!other) other = u_new();
    return s * 7 + u_sum(other);
}
long keep_more(void) { long s = 0; for (int i = 0; i < 3; i++) s += z_more(kept[i]); return s; }
C
cat > "$src/main.cbang" <<'C'
extern long keep_sum();
extern long keep_more();
long sum;
long more;
int ticks;
void init() { }
void tick() { unsafe { sum = keep_sum(); more = keep_more(); } ticks++; }
C
# what x.c has, and x.cbang
cat > "$d/z.c" <<'C'
#include "t.h"
enum Kind { KIND_A, KIND_B, KIND_C };
struct In { int p, q; };
struct Node { struct Node *next; int v; };
struct Z { int a; struct In box; int arr[4]; enum Kind k; long big; struct Node *list; };
struct U { long n; int m; struct U *self; };
static struct Node *all;
Z *z_new(int i) {
    Z *z = calloc(1, sizeof *z);
    *z = (Z){ i + 1, { i + 10, i + 20 }, { 3, 4, 5, 6 }, KIND_B, 100 + i, NULL };
    for (int k = 0; k < 2; k++) { struct Node *n = calloc(1, sizeof *n); n->v = i + k; n->next = z->list; z->list = all = n; }
    return z;
}
long z_sum(Z *z) {
    long s = z->a * 3 + z->box.p * 5 + z->box.q * 7 + (z->k == KIND_B ? 11 : 0) + z->big * 13 + all->v;
    for (int i = 0; i < 4; i++) s = s * 3 + z->arr[i];
    for (struct Node *n = z->list; n; n = n->next) s = s * 3 + n->v;
    return s;
}
long z_more(Z *z) { return 0; }
void *u_new(void) { struct U *u = calloc(1, sizeof *u); u->n = 5; u->m = 6; u->self = u; return u; }
long u_sum(void *p) { struct U *u = p; return u->self->n * 10 + u->m; }
C
cat > "$d/z.cbang" <<'C'
include "t.h";
module M {
    enum Kind { A, B, C }
    struct In { int p; int q; }
    struct Node { Node* next; int v; }
    struct Z { int a; In box; int[4] arr; Kind k; long big; Node* list; }
    struct U { long n; int m; U* self; }
    Node* all;
    unsafe main export Z* z_new(int i) {
        Z* z = (Z*)zeros((ulong)sizeof(Z));
        z.a = i + 1; z.box.p = i + 10; z.box.q = i + 20; z.k = B; z.big = 100L + (long)i;
        for (int k = 0; k < 4; k++) { z.arr[k] = k + 3; }
        for (int k = 0; k < 2; k++) { Node* n = new Node[1]; n.v = i + k; n.next = z.list; z.list = n; all = n; }
        return z;
    }
    unsafe main export long z_sum(Z* z) {
        long s = (long)(z.a * 3 + z.box.p * 5 + z.box.q * 7 + (z.k == B ? 11 : 0)) + z.big * 13L + (long)all.v;
        for (int i = 0; i < 4; i++) { s = s * 3L + (long)z.arr[i]; }
        for (Node* n = z.list; n != null; n = n.next) { s = s * 3L + (long)n.v; }
        return s;
    }
    unsafe export long z_more(Z* z) { return 0L; }
    unsafe export void* u_new() { U* u = new U[1]; u.n = 5L; u.m = 6; u.self = u; return u; }
    unsafe export long u_sum(void* p) { U* u = (U*)p; return u.self.n * 10L + (long)u.m; }
}
C
sed -i 's/int\[4\] arr/int arr[4]/' "$d/z.cbang"
get() { "$CB" dump "$d" "$1" | sed -n 's/.*= *//p'; }
ticks() { t=$(get ticks); i=0; while [ "$(get ticks)" -lt $((t + 2)) ]; do i=$((i + 1)); [ $i -lt 400 ] || fail "it stands still"; sleep .01; done; }
start() {
    "$CB" "$d" --headless --allow unsafe >"$d/out" 2>"$d/err" &
    i=0
    until "$CB" status "$d" >/dev/null 2>&1; do i=$((i + 1)); [ $i -lt 600 ] || fail "it does not start"; sleep .05; done
    ticks
    want=$(get sum)
}
right() { ticks; [ "$(get sum)" = "$want" ] || fail "$1: the objects say $(get sum) and said $want"; [ "$(get more)" = 0 ] || fail "$1: a new field says $(get more)"; }
in_() { out=$("$CB" apply "$d" 2>&1) || fail "$1 was refused: $out"; right "$1"; }
no() { if out=$("$CB" apply "$d" 2>&1); then fail "$1 went in"; fi; case $out in *"$2"*) ;; *) fail "$1: wanted '$2' in: $out" ;; esac; right "$1"; }
b() { sed "$1" "$d/z.cbang" > "$src/z.cbang"; }            # x.cbang with a change
c() { sed "$1" "$d/z.c" > "$src/z.c"; }

# ---- C! all along
b ''
start
b 's/{ int a;/{ int a; int arr2[9];/'; no "nine ints" "M::Z.arr2 does not fit into the M::Z structs that exist"
b 's/{ int a;/{ long a;/; s/z.a = i + 1/z.a = (long)i + 1L/; s/(long)(z.a \* 3 +/z.a * 3L + (long)(/'; no "another type" "M::Z.a cannot change from int to long"
b 's/int arr.4./int arr[5]/'; no "a longer array" "M::Z.arr cannot change from int[4] to int[5]"
b 's/{ A, B, C }/{ B, A, C }/'; no "an enum in another order" "enum M::Kind: A would be another number"
b 's/{ B* A,* *B, C }/&/; s/{ int p; int q; }/{ int p; int q; int r; }/'; no "a struct inside that grows" "M::In.r does not fit"
b 's/{ int p; int q; }/{ int p; float q; }/; s/box.q = i + 20/box.q = (float)(i + 20)/; s/z.box.q \* 7/(int)z.box.q * 7/'; no "a type inside" "M::In.q cannot change from int to float"
b 's/{ int a;/{ int a; int n1 = 4;/'; no "a default" "M::Z.n1 starts as zero"
b 's/{ int a;/{ int first;/; s/z\.a\b/z.first/g'
out=$("$CB" apply "$d" 2>&1); case $out in *"note: M::Z.a is gone and M::Z.first is new"*"rename M::Z.a to first;"*) ;; *) fail "a renamed field: $out" ;; esac
"$CB" quit "$d" >/dev/null; wait
start
b 's/{ int a;/{ int first;/; s/z\.a\b/z.first/g'; echo 'rename M::Z.a to first;' > "$src/migrate.cbang"; in_ "a renamed field that says so"; rm -f "$src/migrate.cbang"
"$CB" quit "$d" >/dev/null; wait
b ''
start
b 's/int a; In box; int arr.4.; Kind k; long big;/long big; Kind k; int arr[4]; In box; int a;/; s/int p; int q;/int q; int p;/; s/{ Node\* next; int v; }/{ int v; Node* next; }/'; in_ "another order"
b 's/{ int a;/{ int a; int n1;/; s/return 0L;/return (long)z.n1;/; s/{ A, B, C }/{ A, B, C, D }/'; in_ "a new field, and a member at the end"
b 's/{ int a;/{ int a; int n1; int n2;/; s/return 0L;/return (long)(z.n1 + z.n2);/; s/{ A, B, C }/{ A, B, C, D }/'; in_ "one more"
sed 's/^module M/module N/; s/{ int a;/{ int a; int n1; int n2;/; s/return 0L;/return (long)(z.n1 + z.n2);/; s/{ A, B, C }/{ A, B, C, D }/' "$d/z.cbang" > "$src/z.cbang"; no "globals that go with their module" "" 2>/dev/null || :
b 's/zeros(/raw(/; s/{ int a;/{ int a; int n3;/'; no "a field in memory that nobody clears" "z.cbang:10"

# ---- C, then C!, then C
"$CB" quit "$d" >/dev/null; wait
rm "$src/z.cbang"
c ''
start
rm "$src/z.c"
b 's/{ int a;/{ float a;/; s/z.a = i + 1/z.a = (float)(i + 1)/; s/z.a \* 3/(int)z.a * 3/'; no "another type than C's" "struct Z was C's, where its 'a' is int"
b 's/{ long n; int m;/{ int m; int n;/; s/u.n = 5L/u.n = 5/; s/u.self.n \* 10L/(long)u.self.n * 10L/'; no "another type where C had no name for it" "struct U was C's, where its 'n' is long"
b 's/{ Node\* next; int v; }/{ Node* next; long v; }/; s/n.v = i + k/n.v = (long)(i + k)/; s/(long)n.v/n.v/; s/(long)all.v/all.v/'; no "another type behind a pointer" "struct Node was C's, where its 'v' is int"
b 's/{ A, B, C }/{ B, A, C }/'; no "an enum that C had in another order" "enum Kind: its members are other numbers in C! than in C"
b 's/Node/Knot/g; s/{ Knot\* next; int v; }/{ int w; int v; Knot* next; }/; s/{ int a;/{ int n1; int a;/; s/{ long n; int m;/{ int m; long n;/; s/return 0L;/return (long)(z.n1 + z.list.w);/'; in_ "C! for C, with new fields, another order and another name"
rm "$src/z.cbang"
c 's/struct Node \*next; int v;/struct Node *next; long v;/'; no "C again, with another type" "Node.v cannot change from int to long"
c 's/KIND_A, KIND_B/KIND_B, KIND_A/'; no "C again, with another order" "enum Kind: its members are other numbers"
c 's/struct U { long n; int m;/struct U { int m; long n;/; s/{ int a; struct/{ int n1, a; struct/; s/(Z){ i/(Z){ 0, i/; s/return 0;/return z->n1;/'; in_ "C again"

# ---- a program without C files, where a library may keep what new made
"$CB" quit "$d" >/dev/null; wait
rm -rf "$src" "$d/binary"
mkdir "$src"
cat > "$src/main.cbang" <<'C'
extern int setenv(const byte* name, const byte* value, int over);
extern void* tsearch(const void* key, void** root, void* compare);
struct Held { int a; int b; }
int ticks;
long sum;
long more;
long at;
void init() { unsafe { Held* h = new Held[1]; h.a = 5; h.b = 7; void* root = null; tsearch(h, &root, null); at = (long)h; } }
void tick() { ticks++; unsafe { Held* h = (Held*)at; sum = (long)(h.a * 10 + h.b); } }
C
start
sed -i 's/int a; int b;/int b; int a;/' "$src/main.cbang"; in_ "a struct that a library holds"
"$CB" quit "$d" >/dev/null; wait
echo "held: ok"
