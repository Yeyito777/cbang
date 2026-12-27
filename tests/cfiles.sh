#!/bin/sh
# C files in a program: the permission; a program whose threads run all the while it is
# changed over a hundred times, with fields, functions, tables, constants and arrays that
# come, go and grow; what cannot be done live, refused with nothing changed.
set -eu
CB=${CBANG:-"$PWD/cbang"}
[ "$(uname -s)" = Linux ] || { echo "C files: only on Linux yet"; exit 0; }
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-cfiles.XXXXXX")
src=$d/changeable
mkdir -p "$src/work"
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
has() { printf '%s\n' "$1" | grep -F -q -- "$2" || { printf 'missing %s in\n%s\n' "$2" "$1"; cat "$d/err"; exit 1; }; }
hasnt() { if printf '%s\n' "$1" | grep -F -q -- "$2"; then printf 'unexpected %s in\n%s\n' "$2" "$1"; exit 1; fi; }
global() { "$CB" dump "$d" "$1" | sed 's/.*= *//'; }

cat > "$src/main.cbang" <<'C'
extern void work_start();
extern int work_tick(int n);
extern int work_errors();
extern int work_version();
extern int work_id();
int n;
int errors;
int version;
int id;
void init() { unsafe { work_start(); } }
void tick() { n++; unsafe { work_tick(n); errors = work_errors(); version = work_version(); id = work_id(); } }
C
cat > "$src/version.h" <<'C'
#define V 1
C
cat > "$src/work/obj.h" <<'C'
#ifndef OBJ_H
#define OBJ_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "version.h"
#define MAGIC 0x5AFEC0DE
typedef enum { K_ONE, K_TWO, K_THREE,
#if V >= 50
    K_FOUR,
#endif
    K_COUNT } Kind;
typedef struct Class { const char *name; int version; int (*twice)(int); } Class;
typedef struct Obj Obj;
struct Obj {
    Obj *next;
    const Class *cls;
#if V >= 45
    unsigned seen : 1, level : 3;
#endif
    Kind kind;
    int (*step)(Obj *, int);
#if V % 10 >= 5 && V < 80
    int comes_and_goes;
#endif
#if V >= 20
    long total;
#endif
    unsigned magic;
#if V < 60
    int retired;
#endif
    long calls;
    long pad[50];                       /* a large one: with room for a few more */
    char tail[13];
#if V >= 80
    short pair[2];
#endif
};
extern const Class class_plain, class_other;
extern int bad;
extern _Thread_local long my_calls;
extern int constructed;
void wrong(const char *what, long a, long b);
#define MUST(a, b) do { long a_ = (long)(a), b_ = (long)(b); if (a_ != b_) wrong(#a " == " #b, a_, b_); } while (0)
Obj *obj_new(Kind k, int (*step)(Obj *, int));
int obj_count(void);
void obj_each(void (*f)(Obj *));
#endif
C
cat > "$src/work/obj.c" <<'C'
#include "obj.h"
#include <pthread.h>
static Obj *all;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int count;
int bad;
int constructed;
_Thread_local long my_calls;
static int twice(int x) { return 2 * x + V * 1000; }
const Class class_plain = { "plain", V, twice }, class_other = { "other", V * 2, twice };
void wrong(const char *what, long a, long b) {
    static int said;
    if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 10) fprintf(stderr, "V %d: %s: %ld and %ld\n", V, what, a, b);
    __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
}
Obj *obj_new(Kind k, int (*step)(Obj *, int)) {
    Obj *o = calloc(1, sizeof *o);
    o->kind = k;
    o->cls = k == K_ONE ? &class_plain : &class_other;
    o->step = step;
    o->magic = MAGIC;
#if V < 60
    o->retired = 77;
#endif
    memset(o->tail, 't', sizeof o->tail);
    pthread_mutex_lock(&lock);
    o->next = all;
    all = o;
    count++;
    pthread_mutex_unlock(&lock);
    return o;
}
int obj_count(void) { return count; }
void obj_each(void (*f)(Obj *)) { for (Obj *o = all; o; o = o->next) f(o); }
C
cat > "$src/work/main.c" <<'C'
#include "obj.h"
#include <pthread.h>
#include <unistd.h>
typedef struct { const char *name; int (*fn)(int); } Op;
static int op_inc(int x) { return x + 1; }
static int op_dec(int x) { return x - 1; }
static int op_ver(int x) { return x + V; }
static const Op ops[] = {
    { "ver", op_ver },
#if V % 3 == 1
    { "inc", op_inc },
#else
    { "inc", op_ver },
#endif
    { "dec", op_dec },
#if V > 35
    { "ver2", op_ver },
#endif
};
static const Op *kept;
static int (*kept_fn)(int);
static int grid[64 + V / 8];
static const char *names[] = { "a", "b", "c",
#if V >= 25
    "d",
#endif
#if V >= 75
    "e",
#endif
};
static long ticks_seen, thread_calls[4];
static Obj *first[4];

static int step_main(Obj *o, int by) { MUST(o->magic, MAGIC); o->calls += by; return V; }
#if V < 30
static int step_gone(Obj *o, int by) { o->calls += by; return -5; }
#endif
static int step_thread(Obj *o, int by) {
    MUST(o->magic, MAGIC);
    o->calls += by;
#if V >= 20
    o->total += by;                     /* only this thread touches it */
#endif
    my_calls++;
    return V;
}

/* runs for the life of the process, in the code of the first version */
static void *forever(void *arg) {
    long me = (long)arg, mine = 0;
    int seen = 0;
    Obj *o = first[me];
    for (;;) {
        int v = o->step(o, 1);
        if (v < seen) wrong("a thread went back", v, seen);
        seen = v;
        mine++;
        if (my_calls != mine) { wrong("thread-local", my_calls, mine); my_calls = mine; }
        if (o->calls != mine) { wrong("calls", o->calls, mine); mine = o->calls; }
        __atomic_store_n(&thread_calls[me], mine, __ATOMIC_RELAXED);
        if (o->cls->twice(4) < 1008) wrong("the class's function", o->cls->twice(4), 0);
        if (!(mine & 1023)) usleep(200);
    }
    return NULL;
}
__attribute__((constructor)) static void once(void) { constructed += 1; }
#if V >= 70
__attribute__((constructor(200))) static void later(void) { constructed += 100; }
#endif

void work_start(void) {
    kept = &ops[0];
    kept_fn = op_ver;
    for (int i = 0; i < 10; i++) grid[i] = i * i;
    for (long i = 0; i < 4; i++) {
        pthread_t t;
        first[i] = obj_new(i & 1 ? K_ONE : K_TWO, step_thread);
        pthread_create(&t, NULL, forever, (void *)i);
    }
#if V < 30
    obj_new(K_THREE, step_gone);
#endif
    obj_new(K_ONE, step_main);
}

static int by_name(const void *a, const void *b) { return strcmp(((const Op *)a)->name, ((const Op *)b)->name); }
static void look(Obj *o) {
    MUST(o->magic, MAGIC);
    MUST(o->tail[12], 't');
    if (o->kind == K_ONE) { MUST(o->cls, &class_plain); MUST(o->cls->version, V); }
    else { MUST(o->cls, &class_other); MUST(o->cls->version, 2 * V); }
    MUST(o->cls->twice(1), 2 + V * 1000);
#if V < 60
    MUST(o->retired, 77);
#endif
#if V >= 80
    if (o->pair[0] != o->pair[1]) wrong("pair", o->pair[0], o->pair[1]);
    o->pair[0]++, o->pair[1]++;
#endif
#if V >= 45
    if (o->level != (o->seen ? 5 : 0)) wrong("level", o->level, o->seen);
    o->seen = 1, o->level = 5;
#endif
    if (o->step == step_main) MUST(o->step(o, 1), V);
    else if (o->step != step_thread) MUST(o->step(o, 1), -5);
}

void where_tick(int n);
void moved_tick(int n);
void shared_tick(int n);
int work_tick(int n) {
    static int calls;                   /* counts on through every version */
    static int version, since;
    MUST(++calls, n);
    ticks_seen++;
    MUST(ticks_seen, n);
    if (version != V) { version = V; since = 0; }
    since++;
    obj_each(look);
    MUST(kept_fn(1), 1 + V);
    MUST(kept_fn == op_ver, 1);
    MUST(kept->fn(1), 1 + V);
    MUST(strcmp(kept->name, "ver"), 0);
    for (int i = 0; i < 10; i++) MUST(grid[i], i * i);
    for (int i = 64; i < 64 + V / 8; i++) { if (grid[i] && grid[i] != 5) wrong("new elements", i, grid[i]); grid[i] = 5; }
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) MUST(names[i][0], 'a' + i);
    Op sorted[sizeof ops / sizeof *ops];
    memcpy(sorted, ops, sizeof ops);
    qsort(sorted, sizeof ops / sizeof *ops, sizeof *ops, by_name);
    MUST(strcmp(sorted[0].name, "dec"), 0);
    MUST(sorted[1].fn(3), V % 3 == 1 ? 4 : 3 + V);
    MUST(constructed, V >= 70 ? 1101 : 1001);
    where_tick(n);
    moved_tick(n);
    shared_tick(n);
    if (n % 7 == 0) obj_new(V >= 50 ? K_COUNT - 1 : K_THREE, step_main);
    return 0;
}
extern const char cb_code_id[];
int work_id(void) { return (int)strtol((char[5]){ cb_code_id[0], cb_code_id[1], cb_code_id[2], cb_code_id[3], 0 }, NULL, 16); }
int work_errors(void) { return bad; }
int work_version(void) { return V; }
C
# where a constant is, known by in each way there is: every table has one of its own
cat > "$src/work/where.c" <<'C'
#include "obj.h"
#include <stdint.h>
typedef struct { const char *name; int v; } Def;
#define TABLE(t) static const int t[] = { V, V + 1, V + 2, V + 3 }; static const int *t##_held;
TABLE(minus) TABLE(bytes) TABLE(range) TABLE(first) TABLE(number) TABLE(either) TABLE(equal) TABLE(past)
/* Three ints: consecutive images can be four bytes off a word boundary. */
static const int odd1[] = { V, V + 1, V + 2 }, odd2[] = { V + 3, V + 4, V + 5 };
static const int *held1, *held2;
static const int grid[3][2] = { { V, V }, { V + 1, V + 1 }, { V + 2, V + 2 } }, *grid_held;
static const Def defs[] = { { "a", V }, { "b", V + 1 }, { "c", V + 2 } };
static const Def one = { "one", V }, two = { "two", V };
static const struct { Def d[2]; } inside = { { { "x", V }, { "y", V } } };
static const Def *def_held, *one_held, *inside_held;
/* structs with room behind their members, in tables: one that is constant, and one that grows */
typedef struct { long a[6]; const char *name; } Big;
static const Big big[] = { { { V }, "0" }, { { V + 1 }, "1" }, { { V + 2 }, "2" }, { { V + 3 }, "3" } }, *big_held;
static Big grows[4 + V / 20] = { { { 7 }, "first" } };
/* hot: no room, though it is large enough for some */
typedef struct { long a[8]; } __attribute__((cb_room(0))) Tight;
static Tight tight = { { 1 } };
static const Def *def_of(int i) { return &defs[i]; }
static const Def *plain_of(int i) { return i ? &one : &two; }
void where_tick(int n) {
    if (n == 1) {
        minus_held = &minus[1], bytes_held = &bytes[1], range_held = &range[1], first_held = &first[1], number_held = &number[1], either_held = &either[1], equal_held = &equal[1], past_held = &past[1];
        grid_held = grid[1];
        held1 = odd1; held2 = odd2;
        def_held = def_of(1);
        one_held = plain_of(1);
        inside_held = &inside.d[1];
        big_held = &big[3];
        for (int i = 0; i < 4; i++) { MUST(grows[i].a[0], i ? 0 : 7); grows[i].a[5] = 5 + i; }
    }
    MUST(minus_held - minus, 1);
    MUST(big_held - big, 3);
    MUST(big_held->a[0], V + 3);
    MUST(big_held->name[0], '3');
    for (int i = 0; i < 4 + V / 20; i++) MUST(grows[i].a[5], i < 4 ? 5 + i : 0);
    MUST(tight.a[0]++, n);
    MUST(sizeof(Tight), 64);
    MUST(sizeof(Big) > 56, 1);
    MUST((const char *)bytes_held - (const char *)bytes, sizeof(int));
    MUST(range_held >= range && range_held < range + 4, 1);
    MUST(first_held - &first[0], 1);
    MUST((uintptr_t)number_held - (uintptr_t)number, sizeof(int));
    MUST(either_held - (n & 1 ? either : &either[1]), n & 1 ? 1 : 0);
    MUST(equal_held == &equal[1], 1);
    MUST(past + 4 - past_held, 3);
    MUST(grid_held == grid[1], 1);
    MUST(held1 == odd1 && held2 == odd2, 1);
    MUST(held1[1] + held2[1], 2 * V + 5);
    MUST(def_held == def_of(1), 1);
    MUST(one_held == plain_of(1), 1);
    MUST(inside_held == &inside.d[1], 1);
    MUST(*minus_held + *bytes_held + *range_held + *first_held + *number_held + *either_held + *equal_held + *past_held + *grid_held + def_held->v, 10 * (V + 1));
}
C
# what moves to another file and back, and from static to not
cat > "$src/work/moves.inc" <<'C'
static int moved_count;
static _Thread_local int moved_mine;
static int moved_step(int x) { static int inner; inner++; MUST(++moved_count, inner); return x + V; }
static void moved_table(int n) { static int *const kept[] = { &moved_count, NULL }; MUST(*kept[0], n - 1); }
__attribute__((constructor)) static void moved_once(void) { constructed += 1000; }
void moved_tick(int n) {
    static int (*step)(int);
    if (n == 1) step = moved_step;
    MUST(step == moved_step, 1);
    moved_table(n);
    MUST(++moved_mine, n);
    MUST(step(1), 1 + V);
}
C
cat > "$src/work/moves_a.c" <<'C'
#include "obj.h"
#if V < 30 || V >= 65
#include "moves.inc"
#endif
#if V < 50
static
#endif
int shared;
void shared_tick(int n) { MUST(++shared, n); }
#if V >= 90                             /* its name again, but not it: moves.inc is back here and has the old one */
static int comes_later;
int later_tick(void) { return ++comes_later; }
#endif
C
cat > "$src/work/moves_b.c" <<'C'
#include "obj.h"
#if !(V < 30 || V >= 65)
#include "moves.inc"
#endif
#if V >= 40 && V < 90
static int comes_later;
int later_tick(void) { return ++comes_later; }
#endif
C
# two files that mean different things by the same names, read by one process
cat > "$src/work/same_a.c" <<'C'
struct Same { int a; struct { int deep; } in; };
typedef struct Same Named;
enum { SAME = 3 };
int same_a(void) { Named s = { SAME, { 2 } }; return s.a + s.in.deep; }
C
cat > "$src/work/same_b.c" <<'C'
struct Same { long other[2]; const char *text; };
int same_b(void) { int Named = 4, SAME = 1; struct Same s = { { Named, SAME }, "x" }; return (int)(s.other[0] + s.other[1]) + (s.text[0] == 'x'); }
C
cat > "$src/c.flags" <<C
# every file
-O2 -Wall ${CFILES_FLAGS:-}
work/obj.c: -DNOTHING=1
skip work/not_ours.c
C
echo 'this is no C' > "$src/work/not_ours.c"

# a library of one's own: a static one would be in every version anew
mkdir "$d/lib"
echo 'static int n; int counted(void) { return ++n; }' > "$d/lib/counted.c"
${CC:-cc} -fPIC -c "$d/lib/counted.c" -o "$d/lib/counted.o"
ar rc "$d/lib/libcounted.a" "$d/lib/counted.o"
export CBANG_LDFLAGS="-L$d/lib"
sed -i '1i link "counted";' "$src/main.cbang"
echo 'int counted(void); int count_it(void) { return counted(); }' > "$src/work/counts.c"
if out=$("$CB" check "$d" 2>&1); then echo 'linked a static library'; exit 1; fi
has "$out" 'libcounted.a is a static library'
${CC:-cc} -shared "$d/lib/counted.o" -o "$d/lib/libcounted.so"
"$CB" check "$d" >/dev/null
rm "$src/work/counts.c"
sed -i 1d "$src/main.cbang"
unset CBANG_LDFLAGS

CBANG_JOBS=1 "$CB" check "$d" >/dev/null
if out=$("$CB" "$d" --headless --ticks 1 2>&1); then echo "ran without the permission"; exit 1; fi
has "$out" 'start it with --allow unsafe'
start --allow unsafe

v=2
while [ "$v" -le "${SWAPS:-110}" ]; do
    printf '#define V %d\n' "$v" > "$src/version.h"
    out=$("$CB" apply "$d" --quick 2>&1) || { echo "V $v: $out"; cat "$d/err"; exit 1; }
    has "$out" 'ok: code swapped'
    v=$((v+1))
done
sleep .1
errors=$(global errors) version=$(global version)
[ "$errors" = 0 ] && [ "$version" = $((v-1)) ] || { echo "$errors errors at version $version"; cat "$d/err"; exit 1; }
now=$("$CB" status "$d" | sed "s/.*code=\(....\).*/\1/")
[ "$(global id)" = "$((0x$now))" ] || { echo "cb_code_id is not $now"; exit 1; }
# old versions do not fill the disk: the newest stay, and those the program is linked with
left=$(ls "$d"/binary/*.cstate | wc -l)
[ "$left" -le 45 ] && [ "$(ls "$d"/binary/*.so | wc -l)" -le $((left+1)) ] || { echo "$left versions are left"; exit 1; }
out=$("$CB" perf "$d")
has "$out" swap

# what cannot be done while it runs: one line, and nothing has changed
cp -r "$src" "$d/good"
refused() {     # file, sed script, a part of what is said
    sed -i "$2" "$src/$1"
    cmp -s "$src/$1" "$d/good/$1" && { echo "the edit changed nothing: $2"; exit 1; }
    if out=$("$CB" apply "$d" --quick 2>&1); then echo "unexpectedly applied: $2"; exit 1; fi
    has "$out" "$3"
    has "$out" 'the running program is unchanged'
    cp "$d/good/$1" "$src/$1"
}
refused work/obj.h 's/    long calls;/    double calls;/' 'Obj.calls cannot change from long to double'
refused work/obj.h 's/char tail\[13\]/char tail[500]/' 'Obj.tail cannot change from char[13] to char[500]'
refused work/obj.h 's/    unsigned magic;/    unsigned magic; char big[300];/' 'Obj.big does not fit into the Obj structs that exist'
refused work/obj.h 's/K_ONE, K_TWO/K_TWO, K_ONE/' 'have other values than before'
refused work/main.c 's/static int op_dec(int x)/static int op_dec(long x)/' 'op_dec is called through pointers'
refused work/main.c 's/static long ticks_seen/static int ticks_seen/' "global 'ticks_seen' cannot change from long to int"
refused work/main.c 's/static int grid\[/static int grid[9000 + /' "global 'grid' cannot change"
refused work/main.c 's/int work_errors(void) { return bad; }/int nowhere(void); int work_errors(void) { return bad + nowhere(); }/' 'nowhere is used but is nowhere'
refused work/main.c 's/int work_errors(void) { return bad; }/int work_errors(void) { return bad + ; }/' 'main.c'
refused work/where.c 's/{ "a", V }, { "b", V + 1 }/{ "b", V + 1 }, { "a", V }/' 'defs: its element 0 is in another place now'
[ "$(global errors)" = 0 ] || { cat "$d/err"; exit 1; }

# a struct that comes from memory nobody cleared
sed -i 's/Obj \*o = calloc(1, sizeof \*o);/Obj *o = NULL; if (posix_memalign((void **)\&o, 16, sizeof *o)) return NULL; memset(o, 0, sizeof *o);/' "$src/work/obj.c"
"$CB" apply "$d" --quick >/dev/null 2>&1 || { echo 'a cleared struct in another way was refused'; exit 1; }
cp "$d/good/work/obj.c" "$src/work/obj.c"
"$CB" apply "$d" --quick >/dev/null 2>&1 || { echo 'the way back was refused'; exit 1; }

# a change of what a variable starts with, and one of only a comment
sed -i 's/^static int count;/static int count = 5;/' "$src/work/obj.c"
out=$("$CB" apply "$d" --quick 2>&1) || { echo "$out"; exit 1; }
has "$out" 'note: count starts out differently now'
[ "$(global errors)" = 0 ] || { cat "$d/err"; exit 1; }
out=$("$CB" upgrade "$d" 2>&1) && { echo 'upgraded a program with C files'; exit 1; }
has "$out" 'C files'
stop

# addresses of labels: they stay in the call that asked for them
rm -rf "$src"
mkdir -p "$src"
echo 'extern int f(int n); void init() { unsafe { f(3); } } void tick() { }' > "$src/main.cbang"
labels() { printf 'int g(void *p); void *kept; struct S { void *at; int n; } s;\nint f(int n) {\n    %s\n    %s\na: n++;\nb: return n;\n}\n' "$1" "$2" > "$src/f.c"; "$CB" check "$d" 2>&1; }
stay() { out=$(labels "$1" "$2") || { echo "$out"; echo "refused: $1 $2"; exit 1; }; }
leave() {
    if out=$(labels "$1" "$2"); then echo "not refused: $1 $2"; exit 1; fi
    has "$out" "f.c:${3:-4}: "
    has "$out" 'a label is somewhere else once the function is changed'
}
stay 'static const void *const t[] = { &&a, &&b };' 'goto *t[n & 1];'
stay 'static void *t[] = { &&a, &&b }; void **dt = n > 4 ? t : &t[1];' 'void *x = dt[0]; if (x == &&a) n++; goto *x;'
stay 'static const int t[] = { &&a - &&a, &&b - &&a }; struct S one = { &&a };' 'if (n > 2) goto *one.at; goto *((char *)&&a + t[n & 1]);'
stay 'void *t[2]; t[0] = &&a; t[1] = &&b;' 'if (__builtin_expect(t[0] != t[1], 1)) goto *t[n & 1];'
leave 'static const void *const t[] = { &&a, &&b };' 'g((void *)t);'
leave 'static const int t[] = { &&a - &&a, &&b - &&a };' 'const int *p = t; s.n = p[1];'
leave 'void *x = n ? &&a : &&b;' 'kept = x;'
leave 'void *x; (void)x;' 'return (long)(x = &&b);'
leave 'struct S one = { &&a };' 'struct S *p = &s; *p = one;'
leave 'static void *t[2];' 't[0] = &&a;'
leave 'static void *next = &&a; goto *next;' 'next = 0;' 3
leave '' 'g(({ void *y = &&a; y; }));'
leave '' 'struct S *p = &(struct S){ &&a, 1 }; g(p);'

# what only names a struct comes along with the variables that need it
rm -rf "$src"
mkdir -p "$src"
echo 'extern int cb(); int v; void init() { unsafe { v = cb(); } } void tick() { }' > "$src/main.cbang"
cat > "$src/named.c" <<'C'
#undef linux
int chosen(int linux) { return linux; }  /* must not expand again in the compiler */
struct P;
struct Q;
typedef struct H { int (*f)(const struct P *p); int (*g)(struct Q *q); } H;
typedef struct P { int a; } P;
struct Q { int b; };
static int f(const P *p) { return p->a; }
static int g(struct Q *q) { return q->b; }
static const H h = { f, g };
static const H *kept;
int cb(void) { P p = { 3 }; struct Q q = { 4 }; kept = &h; return kept->f(&p) + kept->g(&q); }
C
CBANG_CC="${CBANG_CC:-cc} -Werror=incompatible-pointer-types" "$CB" check "$d" || exit 1

# An initialiser follows the declaration, even after a file move or a
# reordering. The old values stay where they are and new ones get names.
rm -rf "$src"
mkdir -p "$src"
echo 'extern int sample(); int v; void init() {} void tick() { unsafe { v = sample(); } }' > "$src/main.cbang"
cat > "$src/a.c" <<'C'
typedef struct { int x; int y; } Child;
typedef struct { int n; Child child; } Parent;
static Parent held = {1, {0, 0}};
int sample(void) {
    Parent p = {4, {5, 6}};
    Parent q = {.n = 4, 5, 6};
    if (q.n != p.n || q.child.x != p.child.x || q.child.y != p.child.y) return -1;
    return held.n++ * 1000 + p.n * 100 + p.child.x * 10 + p.child.y;
}
C
sample() {
    "$CB" step "$d" 1 >/dev/null
    [ "$(global v)" = "$1" ] || { echo "got $(global v), wanted $1"; exit 1; }
}
start --paused --allow unsafe
sample 1456
head -2 "$src/a.c" > "$src/types.h"
{ echo '#include "types.h"'; tail -n +3 "$src/a.c"; } > "$src/b.c"
rm "$src/a.c"
"$CB" apply "$d" --quick >/dev/null
sample 2456
sed -i 's/int x; int y;/int y; int x;/' "$src/types.h"
"$CB" apply "$d" --quick >/dev/null
sample 3465
stop

# asleep until the C code's own descriptor has something
rm -rf "$src"
mkdir -p "$src"
cat > "$src/main.cbang" <<'C'
extern int wake_fd();
extern int wake_take();
int woken;
int ticks;
void init() { unsafe { tick_wait_fd(wake_fd()); } }
void tick() { ticks++; unsafe { woken += wake_take(); } tick_wait(60000); }
C
cat > "$src/wake.c" <<'C'
#define _GNU_SOURCE
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
static int ends[2];
static void *writer(void *arg) { for (int i = 0; i < 5; i++) { usleep(60000); if (write(ends[1], "x", 1) != 1) break; } return arg; }
int wake_fd(void) {
    pthread_t t;
    if (pipe2(ends, O_NONBLOCK | O_CLOEXEC)) return -1;
    pthread_create(&t, 0, writer, 0);
    return ends[0];
}
int wake_take(void) { char c[8]; ssize_t n = read(ends[0], c, sizeof c); return n > 0 ? (int)n : 0; }
C
start --allow unsafe
i=0
until [ "$(global woken)" = 5 ]; do i=$((i+1)); [ "$i" -lt 100 ] || { echo "woken $(global woken) times"; exit 1; }; sleep .05; done
stop
echo "C files: ok"
