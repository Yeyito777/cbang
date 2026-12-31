#!/bin/sh
# End-to-end tests: compile-time rules, runtime crash resistance, live swaps.
# Run from the repo root: sh tests/run.sh
CB="${CBANG:-$(pwd)/cbang}"
# a change that moves the memory layout starts a background build for fresh starts; only the test of it wants one
export CBANG_NO_BACKGROUND_BUILD=1
T="$(mktemp -d /tmp/cbang-test.XXXXXX)"
# what is compiled here is not kept for others, nor taken from them
export CBANG_CACHE="$T/.cache"
PASS=0
FAIL=0
trap 'for d in "$T"/*/; do "$CB" quit "$d" >/dev/null 2>&1; done; [ -n "$KEEP" ] || rm -rf "$T"' EXIT

ok() { PASS=$((PASS + 1)); }
bad() { FAIL=$((FAIL + 1)); echo "FAIL: $1"; [ -n "$2" ] && echo "$2" | sed 's/^/    /'; }

if out=$(${CBANG_CC:-cc} -std=gnu11 tests/pacing.c -lm -o "$T/pacing" 2>&1 && "$T/pacing" 2>&1); then ok; else bad pacing "$out"; fi
if out=$(sh tests/stage_cache.sh 2>&1); then ok; else bad stage-cache "$out"; fi

# mkprog NAME: creates $T/NAME/changeable and prints the program dir
mkprog() { mkdir -p "$T/$1/changeable"; echo "$T/$1"; }

# reject NAME PATTERN: main.cbang on stdin must fail to compile with PATTERN
reject() {
    d=$(mkprog "rej$PASS$FAIL")
    cat > "$d/changeable/main.cbang"
    out=$("$CB" check "$d" 2>&1)
    rc=$?
    if [ "$2" = "1 error" ]; then
        n=$(echo "$out" | grep -c "error:")
        [ $rc -ne 0 ] && [ "$n" -eq 1 ] && ok || bad "$1: wanted exactly one error" "$out"
        return
    fi
    if [ $rc -eq 0 ]; then bad "$1: compiled but should be rejected" "$out"
    elif echo "$out" | grep -q "$2"; then ok
    else bad "$1: wrong message, wanted '$2'" "$out"; fi
}

# accept NAME: main.cbang on stdin must compile
accept() {
    d=$(mkprog "acc$PASS$FAIL")
    cat > "$d/changeable/main.cbang"
    out=$("$CB" check "$d" 2>&1) && ok || bad "$1: should compile" "$out"
}

# has NAME TEXT PATTERN
has() { if echo "$2" | grep -q -- "$3"; then ok; else bad "$1: wanted '$3'" "$2"; fi; }
hasnt() { if echo "$2" | grep -q -- "$3"; then bad "$1: did not want '$3'" "$2"; else ok; fi; }

start() { "$CB" "$1" --headless --paused >"$1/out.txt" 2>"$1/err.txt" & 
    i=0; while [ $i -lt 100 ]; do "$CB" status "$1" >/dev/null 2>&1 && return 0; sleep 0.05; i=$((i + 1)); done
    bad "could not start $1" "$(cat "$1/err.txt")"; return 1; }

echo "== compile-time rules"
d=$(mkprog window_rate)
cat > "$d/changeable/main.cbang" <<'X'
void init() { window_tick_rate(240); }
void tick() { print("still", tick_rate()); window_tick_rate(0); }
X
out=$("$CB" "$d" --headless --fps 73 --ticks 2 2>&1)
[ "$(echo "$out" | grep -c 'still 73')" = 2 ] && ok || bad "window rate leaves headless runs alone" "$out"

accept "minimal program" <<'X'
void init() { }
void tick() { }
X

reject "an escape nobody defined" "unknown escape" <<'X'
void init() { print("\q"); }
void tick() { }
X

accept "prewarm entry can share shader helpers" <<'X'
void init() {}
void tick() {}
int build(const byte[] src) {
    int opt[] = { GPU_BLEND, GPU_BLEND_ALPHA };
    int s = try gpu_shader(src);
    int p = try gpu_pipeline_with(s, opt);
    try gpu_free(s);
    return p;
}
void cbang_prewarm() {
    byte src[1024];
    if (asset_version("draw.wgsl") != 0) { try asset_read("draw.wgsl",src); try build(src); }
}
X

reject "prewarm helpers have no game devices" "cbang_prewarm cannot use file_write" <<'X'
void init() {}
void tick() {}
void write_data() { try file_write("data","changed",7); }
void cbang_prewarm() { try write_data(); }
X

reject "prewarm cannot dispatch jobs" "cbang_prewarm cannot use parallel" <<'X'
void init() {}
void tick() {}
void cbang_prewarm() { parallel for (int i = 0; i < 4; i++) {} }
X

reject "missing tick" "must define .void tick" <<'X'
void init() { }
X

reject "unhandled index" "indexing can fail" <<'X'
int a[4];
void init() { }
void tick() { int i = 2; a[i] = 1; }
X

reject "unhandled division" "integer division can fail" <<'X'
void init() { }
void tick() { int z = 0; int q = 4 / z; }
X

reject "unhandled call" "the call to f can fail" <<'X'
void f() { }
void init() { }
void tick() { f(); }
X

reject "unhandled handle read" "may be stale" <<'X'
struct N { int v; }
N@ n;
void init() { }
void tick() { int v = n.v; }
X

reject "unhandled new" "'new' (memory may run out) can fail" <<'X'
struct N { int v; }
void init() { }
void tick() { N@ n = new N; }
X

reject "unhandled free" "'free' (the handle may be stale) can fail" <<'X'
struct N { int v; }
N@ n;
void init() { }
void tick() { free n; }
X

reject "missing return" "must return int on every path" <<'X'
int f(int x) { if (x > 0) { return 1; } }
void init() { }
void tick() { }
X

reject "type mismatch" "cannot assign float to int" <<'X'
int g;
void init() { }
void tick() { g = 1.5; }
X

reject "unknown function" "unknown function 'nope'" <<'X'
void init() { }
void tick() { try nope(); }
X

reject "constant index out of range" "outside the array" <<'X'
int a[4];
void init() { }
void tick() { a[4] = 1; }
X

reject "struct containing itself" "contains itself by value" <<'X'
struct N { int v; N next; }
void init() { }
void tick() { }
X

reject "no function values" "unknown name 'f'" <<'X'
void f() { }
void init() { }
void tick() { int x = f; }
X

reject "whole-array assignment" "whole array cannot be assigned" <<'X'
int a[4];
int b[4];
void init() { }
void tick() { a = b; }
X

reject "bad array length does not cascade" "1 error" <<'X'
int a[1000000000];
void init() { }
void tick() { a[5] = 1; }
X

reject "syntax error reports once" "expected ';'" <<'X'
void init() { int x = 1 }
void tick() { }
X

reject "a comparison written as assignment" "main.cbang:3:11: error: .*'=='" <<'X'
void init() { }
void tick() { int n;
    if (n = 1) { quit(); }
}
X

reject "no second error for assignment in a condition" "1 error" <<'X'
void init() { }
void tick() { int n; while (n = 1) {} }
X

accept "constant index and divisor need no handling" <<'X'
const int N = 8;
int a[N];
void init() { }
void tick() { a[N - 1] = a[0] / 2 + a[1] % N; }
X

accept "recursion is allowed" <<'X'
depth(50) int fact(int n) { if (n <= 1) { return 1; } return n * try fact(n - 1); }
int even(int n) { if (n == 0) { return 1; } return try odd(n - 1); }
int odd(int n) { if (n == 0) { return 0; } return try even(n - 1); }
void init() { }
void tick() { int x = fact(5) catch 0; int y = even(10) catch 0; }
X

d=$(mkprog deep)
cat > "$d/changeable/main.cbang" <<'X'
struct Big { int pad[4000]; }
depth(100000) int f(Big b, int n) { b.pad[0] = n; if (n == 0) { return b.pad[0]; } return try f(b, n - 1) + b.pad[1]; }
void init() { }
void tick() { Big b; int x = f(b, 3) catch 0; }
X
out=$("$CB" check "$d" 2>&1)
has "recursion limit beyond the stack is refused" "$out" "more than the"

reject "views cannot be stored" "exists only as a function parameter" <<'X'
struct Bag { int[] items; }
void init() { }
void tick() { }
X

reject "const view cannot be written" "view is const" <<'X'
void f(const int[] xs) { try xs[0] = 1; }
void init() { }
void tick() { }
X

reject "string literal cannot be written into" "const view" <<'X'
void f(byte[] text) { try text[0] = 65; }
void init() { }
void tick() { try f("abc"); }
X

reject "view index needs handling" "indexing can fail" <<'X'
int f(const int[] xs) { return xs[0]; }
void init() { }
void tick() { }
X

reject "int does not narrow to byte silently" "cannot assign int to byte" <<'X'
byte b;
int n;
void init() { }
void tick() { b = n; }
X

reject "floor call that can fail needs handling" "file_read can fail" <<'X'
byte buf[8];
void init() { }
void tick() { int n = file_read("a", buf); }
X

reject "view of the wrong element type" "argument 1 of f must be" <<'X'
float fs[4];
void f(int[] xs) { }
void init() { }
void tick() { try f(fs); }
X

reject "a repeated parameter reports once" "1 error" <<'X'
void f(int x, int x) { }
void init() { }
void tick() { }
X

reject "a loop variable may not hide a parameter" "'k' is already a parameter here" <<'X'
int kinds[4];
void drop(int k) { for (int k = 0; k < 4; k++) { kinds[k] = k; } }
void init() { }
void tick() { try drop(2); }
X

reject "a nested local may not hide an outer one" "'total' is already a variable here" <<'X'
void init() { }
void tick() { int total = 0; if (total == 0) { int total = 5; } }
X

reject "a caught Error may not hide a variable" "'e' is already a variable here" <<'X'
int a[4];
void init() { }
void tick() { int e = 3; a[e] = 1 catch (e) { } }
X

reject "a for step local does not exist in the loop body" "unknown name 'next'" <<'X'
void init() {}
void tick() { for (int i = 0; i < 3; int next = i) { print(next); i++; } }
X

accept "a for step and the body have separate local scopes" <<'X'
void init() {}
void tick() {
    for (int i = 0; i < 3; int n = 4 / i catch { n = 1; }) {
        int n = i;
        i = n + 1;
    }
}
X

reject "a local may not hide a global" "'score' is a global; a local with the same name would hide it" <<'X'
int score;
void init() { }
void tick() { int score = 0; score += 1; }
X

reject "a parameter may not hide a global" "'score' is a global; a parameter with the same name would hide it" <<'X'
int score;
void add(int score) { }
void init() { }
void tick() { try add(1); }
X

reject "a local may not take a constant's name" "'LIMIT' is already a constant" <<'X'
const int LIMIT = 4;
void init() { }
void tick() { int LIMIT = 2; }
X

accept "the same name may be reused once the first is out of scope" <<'X'
int a[4];
void init() { }
void tick() {
    for (int i = 0; i < 4; i++) { a[i] = 1 catch (e) { } }
    for (int i = 0; i < 4; i++) { a[i] = 2 catch (e) { } }
}
X

# ---- parallel: the compiler must refuse anything two cores could fight over ----
PAR='struct Body { float x; float vx; int n; Body@ other; int hist[4]; }
int shared;
int grid[64];
int back[64];
void init() { }
'
par_reject() { { printf '%s' "$PAR"; cat; } > "$T/par.src"; reject "$1" "$2" < "$T/par.src"; }
par_accept() { { printf '%s' "$PAR"; cat; } > "$T/par.src"; accept "$1" < "$T/par.src"; }

par_reject "parallel: writing a global" "writes the global 'shared', which every job shares" <<'X'
void tick() { parallel for (Body@ b in Body) { shared += 1; } }
X
par_reject "parallel: writing another object" "writes Body.x, which every job shares" <<'X'
void tick() { parallel for (Body@ b in Body) { try b.other.x = 1.0; } }
X
par_reject "parallel: reading what other jobs write" "reads Body.x outside the job's own data" <<'X'
void tick() { parallel for (Body@ b in Body) { try b.x = b.other.x; } }
X
par_reject "parallel: through a copy of the handle" "writes Body.n" <<'X'
void tick() { parallel for (Body@ b in Body) { Body@ same = b; try same.n = 1; } }
X
par_reject "parallel: the random generator is shared" "writes the random number generator" <<'X'
void tick() { parallel for (Body@ b in Body) { try b.n = rand(); } }
X
par_reject "parallel: drawing is shared" "writes the screen" <<'X'
void tick() { parallel for (Body@ b in Body) { rect(0, 0, 1, 1, 0); } }
X
par_reject "parallel: lock slots are shared" "writes the data files" <<'X'
void tick() { parallel for (Body@ b in Body) { try file_lock_at(1, "x"); } }
X
par_reject "parallel: unlocking a slot is shared" "writes the data files" <<'X'
void tick() { parallel for (Body@ b in Body) { try file_unlock_at(1); } }
X
par_reject "parallel: new changes the pool" "the set of live Body objects" <<'X'
void tick() { parallel for (Body@ b in Body) { Body@ c = try new Body; } }
X
par_reject "parallel: free changes the pool" "the set of live Body objects" <<'X'
void tick() { parallel for (Body@ b in Body) { try free b; } }
X
par_reject "parallel: assigning an outer local" "cannot assign to 'sum'" <<'X'
void tick() { int sum = 0; parallel for (Body@ b in Body) { sum += 1; } }
X
par_reject "parallel: break" "cannot be left with 'break'" <<'X'
void tick() { parallel for (Body@ b in Body) { break; } }
X
par_reject "parallel: an inner job's loop does not allow breaking the outer parallel loop" "cannot be left with 'break'" <<'X'
void tick() { parallel for (Body@ b in Body) { parallel { while (false) {} } break; } }
X
par_accept "parallel: an inner parallel loop leaves an ordinary outer break alone" <<'X'
void tick() { while (true) { parallel { parallel for (Body@ b in Body) {} } break; } }
X
par_reject "parallel: return" "cannot 'return'" <<'X'
void tick() { parallel for (Body@ b in Body) { return; } }
X
par_reject "parallel: a callee that writes a global" "writes the global 'shared'" <<'X'
void bump() { shared += 1; }
void tick() { parallel for (Body@ b in Body) { try bump(); } }
X
par_reject "parallel: a callee writing through someone else's handle" "writes Body.n" <<'X'
void poke(Body@ p) { try p.n += 1; }
void tick() { parallel for (Body@ b in Body) { try poke(b.other); } }
X
par_reject "parallel: effects are followed through recursion" "writes the global 'shared'" <<'X'
void down(int n) { if (n == 0) { shared = 1; return; } try up(n - 1); }
void up(int n) { try down(n); }
void tick() { parallel for (Body@ b in Body) { try up(3); } }
X
par_reject "parallel range: writing a neighbour" "writes the global 'grid'" <<'X'
void tick() { parallel for (int i = 0; i < 63; i++) { try grid[i] = 0; try grid[i + 1] = 1; } }
X
par_reject "parallel range: reading neighbours of what is written" "reads the global 'grid' outside" <<'X'
void tick() { parallel for (int i = 1; i < 64; i++) { try grid[i] = grid[i - 1]; } }
X
par_reject "parallel range: only the plain loop shape" "must have the form" <<'X'
void tick() { parallel for (int i = 0; i < 64; i += 2) { try grid[i] = 1; } }
X
par_reject "parallel range: bound depends on the job" "cannot use its own index 'i'" <<'X'
int end(int k) { return k + 2; }
void tick() { parallel for (int i = 0; i < try end(i + 1); i++) {} }
X
par_reject "parallel block: two jobs writing one global" "jobs 1 and 2 of this parallel block both use the global 'shared'" <<'X'
void a() { shared += 1; }
void b() { shared += 2; }
void tick() { parallel { try a(); try b(); } }
X
par_reject "parallel block: one writes what another reads" "both use the global 'grid'" <<'X'
void a() { try grid[rand() % 64] = 1; }
void b() { back[0] = grid[1]; }
void tick() { parallel { try b(); try a(); } }
X
par_reject "parallel: writing through a view parameter" "writes an array passed in as a view" <<'X'
void each(int[] xs) { parallel for (int i = 0; i < len(xs); i++) { try xs[i] = i; } }
void tick() { try each(grid); }
X
par_reject "parallel: a helper writes through a choice of views" "writes the global 'grid'" <<'X'
void bump(int[] dst) { try dst[0] += 1; }
void tick() { parallel for (int i = 0; i < 64; i++) { try bump(i < 32 ? grid[:] : back[:]); } }
X
par_reject "parallel: the fallback view is shared" "writes the global 'back'" <<'X'
int rows[8][2];
void tick() { parallel for (int i = 0; i < 64; i++) { try (rows[i][:] catch back)[0] = i; } }
X
par_reject "parallel: a read through a part may overlap the next job" "reads the global 'grid' outside" <<'X'
void tick() { parallel for (int i = 0; i < 63; i++) { try grid[i] = (try grid[1:])[i]; } }
X
par_accept "parallel: both views belong to this job" <<'X'
int rows[64][2];
int other[64][2];
void tick() { parallel for (int i = 0; i < 64; i++) { try fill(i < 32 ? rows[i][:] : other[i][:], i); } }
X
par_accept "parallel: an unshifted view keeps the global index" <<'X'
void tick() { parallel for (int i = 0; i < 64; i++) { try (i < 32 ? grid[:] : back[0:])[i] = i; } }
X
par_reject "parallel: a local array from outside" "cannot use the local array" <<'X'
void tick() { int tmp[4]; parallel for (Body@ b in Body) { try b.n = tmp[0]; } }
X

par_reject "parallel: fill a captured struct's array" "cannot write to 'v' through a view" <<'X'
void tick() { Body v; parallel for (int i = 0; i < 64; i++) { fill(v.hist, i); } }
X
par_reject "parallel: passing a slice of a captured field to a writer" "cannot write to 'v' through a view" <<'X'
void put(int[] dst) { try dst[0] = 1; }
void tick() { Body v; parallel { try put(v.hist[1:]); } }
X
par_accept "parallel: copy from a captured struct into a job's own array" <<'X'
void tick() { Body v; parallel for (Body@ b in Body) { try copy(b.hist, v.hist); } }
X
par_accept "parallel: own object, callee through the job's handle, shared reads" <<'X'
void move(Body@ p, float g) { try p.vx -= g; try p.x += p.vx; try p.n += 1; }
void tick() {
    float g = 0.5 + (float)shared;
    parallel for (Body@ b in Body) {
        try move(b, g);
        if (try b.n % 2 == 0) { continue; }
        try b.hist[b.n % 4] += grid[3];
        print("job", try b.n);
    }
}
X
par_accept "parallel: the length stays fixed while the jobs write elements" <<'X'
int values[*];
int size() { return len(values); }
void tick() {
    try resize(values, 64);
    parallel for (int i = 0; i < len(values); i++) { try values[i] = len(values) - i; }
    parallel { try values[0] = 1; try shared = size(); }
}
X
par_accept "parallel range: double buffering" <<'X'
void tick() {
    parallel for (int i = 0; i < 64; i++) {
        int left = try grid[(i + 63) % 64];
        try back[i] = left + grid[i] + grid[(i + 1) % 64];
    }
    parallel for (int i = 0; i < 64; i++) { try grid[i] = back[i]; }
}
X
par_accept "parallel block: jobs on different memory" <<'X'
void a() { for (int i = 0; i < 64; i++) { try grid[i] += shared; } }
void b() { for (int i = 0; i < 64; i++) { try back[i] += shared; } }
void c() { parallel for (Body@ p in Body) { try p.n += shared; } }
void tick() { parallel { try a(); try b(); try c(); } }
X

reject "absurdly large struct" "is larger than" <<'X'
struct Huge { int a[16000000]; }
struct Huger { Huge h[64]; }
void init() { }
void tick() { }
X

# globals are counted as they are laid out: a byte or bool is one byte, padding counts
d=$(mkprog bigbytes)
{ i=0; while [ $i -lt 20 ]; do echo "byte saves$i[16000000];"; i=$((i + 1)); done
  echo "bool marks[16000000];"
  echo "void init() { }"
  echo "void tick() { }"; } > "$d/changeable/main.cbang"
out=$("$CB" check "$d" 2>&1) && ok || bad "336 MB of byte and bool globals should compile" "$out"

d=$(mkprog bigints)
{ i=0; while [ $i -lt 17 ]; do echo "int cells$i[16000000];"; i=$((i + 1)); done
  echo "void init() { }"
  echo "void tick() { }"; } > "$d/changeable/main.cbang"
out=$("$CB" check "$d" 2>&1)
has "globals past 1 GB are refused" "$out" "the globals add up to more than 1024 MB"

d=$(mkprog bigpad)
{ echo "struct Pad { byte b; int i; }"
  i=0; while [ $i -lt 9 ]; do echo "Pad pads$i[16000000];"; i=$((i + 1)); done
  echo "void init() { }"
  echo "void tick() { }"; } > "$d/changeable/main.cbang"
out=$("$CB" check "$d" 2>&1)
has "padding between fields is counted" "$out" "the globals add up to more than 1024 MB"

d=$(mkprog biglocal)
cat > "$d/changeable/main.cbang" <<'X'
void init() { }
int sum;
void tick() { int a[16777216]; int i = rand() % 16777216; try a[i] = 1; try sum += a[rand() % 16777216]; }
X
out=$("$CB" check "$d" 2>&1)
has "local too large for the stack is refused" "$out" "KB of stack"

accept "a local array can list its values" <<'X'
int total;
void init() { }
void tick() {
    int a[] = { 1, 2, 3 };
    float f[4] = { 1.5, 2 };
    byte b[] = { 104, 105 };
    total = a[0] + a[2] + len(a) + len(f) + len(b);
}
X

reject "too many values for the array" "3 values for an array of 2" <<'X'
void init() { }
void tick() { int a[2] = { 1, 2, 3 }; }
X

reject "[] needs values" "takes its length from the values" <<'X'
void init() { }
void tick() { int a[]; }
X

reject "a value of the wrong type in a list" "1 error" <<'X'
void init() { }
void tick() { int a[] = { 1, true }; }
X

reject "a global array takes no list" "only a local array can be given its values" <<'X'
int a[] = { 1, 2 };
void init() { }
void tick() { }
X

echo "== runtime: every crash-class operation becomes an Error"

d=$(mkprog torture)
cat > "$d/changeable/main.cbang" <<'X'
struct Node { int value; Node@ next; }
error Custom;

int grid[16];
int caught_bounds;
int caught_div;
int caught_stale;
int caught_free;
int caught_nomem;
int caught_depth;
int caught_wide;
int caught_budget;
int ticks;
int wrap_div;
int wrap_mod;
int shifted;
int from_inf;
int from_nan;
Node@ keep;

void spin() { while (true) { } }
int forever(int n) { return try forever(n + 1); }
depth(100) int wide(int n) { if (n <= 0) { return 1; } return try wide(n - 1) + wide(n - 1); }
void hog() { while (true) { Node@ n = try new Node; } }
void thrower() { fail Custom; }

void init() {
    keep = new Node catch null;
    keep.value = 42 catch { }
}

void tick() {
    ticks += 1;
    int i = ticks + 100;
    grid[i] = 1 catch (e) { if (e == OutOfBounds) { caught_bounds += 1; } }
    grid[0 - ticks] = 1 catch (e) { if (e == OutOfBounds) { caught_bounds += 1; } }

    int zero = 0;
    int q = 10 / zero catch -1;
    if (q == -1) { caught_div += 1; }
    int r = 10;
    r %= zero catch (e) { if (e == DivByZero) { caught_div += 1; } }

    int big = -2147483647 - 1;
    int minus_one = zero - 1;
    wrap_div = big / minus_one catch 7;
    wrap_mod = big % minus_one catch 7;
    shifted = 1 << 40;
    float inf = 1.0 / 0.0;
    from_inf = (int)inf;
    from_nan = (int)(inf - inf);

    Node@ n = new Node catch null;
    free n catch { }
    n.value = 5 catch (e) { if (e == StaleHandle) { caught_stale += 1; } }
    free n catch (e) { if (e == StaleHandle) { caught_free += 1; } }
    Node@ nothing;
    int v = nothing.value catch -1;
    if (v == -1) { caught_stale += 1; }

    hog() catch (e) { if (e == OutOfMemory) { caught_nomem += 1; } }
    int f = forever(0) catch (e) { if (e == DepthExceeded) { caught_depth += 1; } }
    int w = wide(60) catch (e) { if (e == OutOfBudget) { caught_wide += 1; } }
    spin() catch (e) { if (e == OutOfBudget) { caught_budget += 1; } }
    try thrower();
}
X
CBANG_MEM_MB=1 CBANG_BUDGET=300000 start "$d" && {
    "$CB" key "$d" KEY_LEFT 1 >/dev/null && ok || bad "key accepts names"
    "$CB" key "$d" bogus 1 >/dev/null 2>&1 && bad "key rejects unknown names" || ok
    "$CB" step "$d" 5 >/dev/null
    out=$("$CB" dump "$d")
    has "ticks ran" "$out" "ticks = 5"
    has "out-of-bounds caught" "$out" "caught_bounds = 10"
    has "division by zero caught" "$out" "caught_div = 10"
    has "stale handles caught" "$out" "caught_stale = 10"
    has "double free caught" "$out" "caught_free = 5"
    has "out of memory caught" "$out" "caught_nomem = 5"
    has "runaway recursion caught" "$out" "caught_depth = 5"
    has "exponential recursion caught" "$out" "caught_wide = 5"
    has "infinite loop caught" "$out" "caught_budget = 5"
    has "INT_MIN / -1 wraps" "$out" "wrap_div = -2147483648"
    has "INT_MIN % -1 is 0" "$out" "wrap_mod = 0"
    has "shift count is masked" "$out" "shifted = 256"
    has "inf to int saturates" "$out" "from_inf = 2147483647"
    has "nan to int is 0" "$out" "from_nan = 0"
    has "handle in a global survives" "$out" "keep = Node#0"
    out=$("$CB" errors "$d")
    has "uncaught Error is logged" "$out" "Custom raised in thrower at line 25, returned from tick: 5 times"
    out=$("$CB" status "$d")
    has "still running" "$out" "tick=5"
    "$CB" quit "$d" >/dev/null
}

reject "fail still needs a handler for a fallible operand" "the call to choose can fail" <<'X'
Error choose() { return OutOfBounds; }
void init() {}
void tick() { fail choose(); }
X

d=$(mkprog fail_operand)
cat > "$d/changeable/main.cbang" <<'X'
error Found, Missing;
Error choose(bool ok) { if (ok) { return Found; } fail Missing; }
void fire(bool ok) { try fail choose(ok); }
void recover(bool ok) { fail choose(ok) catch (e) { print("caught", e); } }
void init() {
    fire(true) catch (e) { print("first", e); }
    fire(false) catch (e) { print("second", e); }
    recover(true) catch (e) { print("third", e); }
    recover(false) catch (e) { print("unexpected", e); }
}
void tick() {}
X
out=$("$CB" "$d" --headless --ticks 1 2>&1)
has "try fail raises the computed Error" "$out" "^first Found$"
has "try fail propagates an Error computing the operand" "$out" "^second Missing$"
has "the handler leaves a successful fail operand alone" "$out" "^third Found$"
has "fail catches an Error computing its operand" "$out" "^caught Missing$"
hasnt "the caught Error stays local" "$out" "^unexpected"

# A large value can be passed by address when it is private to the caller.
# Neither a later argument nor the function itself may change its value.
d=$(mkprog struct_args)
cat > "$d/changeable/main.cbang" <<'X'
struct Row { int a[8]; }
Row shared;
int read_at(Row r, int i) { return try r.a[i]; }
int forward(Row r) { return try read_at(r, 1); }
int local() {
    Row row;
    row.a[1] = 9;
    return try forward(row);
}
int put(int& n) { n = 17; return 1; }
int write_part(int[] a) { try a[0] = 21; return 1; }
int change() { shared.a[1] = 31; return 1; }
int edit(Row r) { r.a[1] = 11; return try forward(r); }
int sliced(Row r) { try write_part(r.a[1:]); return try forward(r); }
void init() {}
void tick() {
    Row r;
    r.a[1] = 5;
    print("arguments", try local(), try read_at(r, try put(r.a[1])), r.a[1],
          try read_at(r, try write_part(r.a[1:])), r.a[1]);
    Row q; q.a[1] = 25;
    print("copies", try edit(q), try sliced(q), q.a[1], try read_at(shared, try change()), shared.a[1]);
}
X
out=$("$CB" emit "$d" 2>&1)
has "a private struct reaches its reader by address" "$out" "fn_forward(c, &l_row_"
out=$(CBANG_JOBS=3 "$CB" "$d" --headless --ticks 1 2>&1)
has "struct arguments keep their earlier values" "$out" "^arguments 9 5 17 17 21$"
has "struct writes belong to the copy" "$out" "^copies 11 21 25 0 31$"

d=$(mkprog hang)
cat > "$d/changeable/main.cbang" <<'X'
struct Fat { int pad[20000]; }
int frames;
int stopped;
void paint() { while (true) { clear(0x102030); rect(0, 0, 320, 240, 0xFFFFFF); } }
void fill() { for (int i = 0; i < 1000000000; i++) { Fat@ f = new Fat catch null; free f catch { } } }
void init() { }
void tick() {
    frames += 1;
    paint() catch (e) { if (e == OutOfBudget) { stopped += 1; } }
    fill() catch (e) { if (e == OutOfBudget) { stopped += 1; } }
}
X
start "$d" && {
    s0=$(date +%s)
    "$CB" step "$d" 20 >/dev/null
    s1=$(date +%s)
    out=$("$CB" dump "$d")
    has "loops of expensive floor calls are stopped" "$out" "stopped = 40"
    case "${CBANG_CC:-}" in *sanitize*) most=90 ;; *) most=20 ;; esac
    [ $((s1 - s0)) -le $most ] && ok || bad "20 hostile ticks took $((s1 - s0))s"
    "$CB" quit "$d" >/dev/null
}

# in POSIX sh a VAR=value prefix on a function call outlives the call
unset CBANG_MEM_MB CBANG_BUDGET

echo "== bytes, views, files, assets, audio"

d=$(mkprog floor)
mkdir -p "$d/changeable/assets/maps"
printf 'level one\n' > "$d/changeable/assets/maps/a.txt"
cat > "$d/changeable/main.cbang" <<'X'
struct Hero { byte name[8]; int hp = 3; }
int screen[16];
byte title[16];
byte buf[32];
float tone[1600];
Hero hero;
int seen;
int total;
int level;
int misses;
int parts;
int rowSum;
byte code = 200;

int sum(const int[] xs) {
    int s = 0;
    for (int i = 0; i < len(xs); i++) { s += try xs[i]; }
    return s;
}
void scale(int[] xs, int k) {
    for (int i = 0; i < len(xs); i++) { try xs[i] *= k; }
}
int upper(byte[] text) {
    int changed = 0;
    for (int i = 0; i < len(text); i++) {
        byte ch = try text[i];
        if (ch >= 'a' && ch <= 'z') { try text[i] = (byte)(ch - 32); changed += 1; }
    }
    return changed;
}
void init() {
    copy(title, "wizard");
    try upper(title);
    copy(hero.name, "Mal");
    fill(screen, 7);
    try scale(screen, 3);
    total = try sum(screen);
    code += 100;
    try file_write("saves/slot1.txt", "hello", 5);
    int row[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    parts = copy(row, 3, row, 0, 5) * 1000 + copy(row, 8, row, 1, 9) * 100 + copy(row, 11, row, 0, 1) * 10 + copy(row, 0, row, -1, 3);
    fill(row, 40 + parts % 10, 9, 5);
    fill(row, 9, -1, 5);
    for (int i = 0; i < len(row); i++) { rowSum = rowSum * 3 + try row[i]; }
    int got = try file_read("saves/slot1.txt", buf);
    print("file", got, buf);
    file_read("nope.txt", buf) catch (e) { if (e == NotFound) { misses += 1; } }
    file_write("../escape.txt", "x", 1) catch (e) { if (e == BadName) { misses += 1; } }
    file_write("/etc/passwd", "x", 1) catch (e) { if (e == BadName) { misses += 1; } }
    byte tiny[2];
    file_read("saves/slot1.txt", tiny) catch (e) { if (e == TooBig) { misses += 1; } }
    asset_read("nope", buf) catch (e) { if (e == NotFound) { misses += 1; } }
    blit(screen, 4, 5, 0, 0) catch (e) { if (e == OutOfBounds) { misses += 1; } }
    try blit(screen, 4, 4, 318, 238);
    fill(buf, 0);
    level = try asset_read("maps/a.txt", buf);
    seen = assets_version();
}
void tick() {
    if (assets_version() != seen) {
        seen = assets_version();
        fill(buf, 0);
        level = asset_read("maps/a.txt", buf) catch -1;
        print("level", level, buf);
    }
    for (int i = 0; i < 800; i++) {
        float v = 0.5 * sin((float)(total + i) * 6.2831853 * 440.0 / 48000.0);
        try tone[i * 2] = v;
        try tone[i * 2 + 1] = v;
    }
    total += audio_push(tone);
}
X
start "$d" && {
    "$CB" step "$d" 30 >/dev/null
    out=$("$CB" dump "$d")
    has "string copied into bytes and changed in place" "$out" 'title = "WIZARD"'
    has "text inside a struct" "$out" 'hero = { name = "Mal", hp = 3 }'
    has "views read and write the caller's array" "$out" "total = 24336"
    has "copy takes a part of an array, up to where either ends" "$out" "parts = 5200"
    has "copy within an array, and fill of a part of one" "$out" "rowSum = 11500"
    has "byte arithmetic wraps" "$out" "code = 44"
    has "every bad file, asset and blit request is an Error" "$out" "misses = 6"
    has "asset read at start" "$out" "level = 10"
    has "file round trip" "$(cat "$d/out.txt")" "file 5 hello"
    [ -f "$d/data/saves/slot1.txt" ] && ok || bad "file was written inside data/"
    [ ! -e "$d/escape.txt" ] && ok || bad "a file escaped the data directory"
    out=$("$CB" audio "$d")
    has "audio was queued" "$out" "24000 frames pushed"
    has "audio level is right for a half-scale sine" "$out" "peak 0.500, rms 0.354"

    # an asset alone
    printf 'level two!!' > "$d/changeable/assets/maps/a.txt"
    out=$("$CB" apply "$d" 2>&1)
    has "asset-only change" "$out" "assets updated at tick 30, code and memory untouched"
    "$CB" step "$d" 1 >/dev/null
    has "program sees the new asset" "$(tail -1 "$d/out.txt")" "level 11 level two!!"

    # code and asset as one change
    printf 'three' > "$d/changeable/assets/maps/a.txt"
    sed -i.bak 's/print("level", level, buf);/print("NEW", level, buf);/' "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" 2>&1)
    has "code and assets switch together" "$out" "memory untouched; assets updated"
    "$CB" step "$d" 1 >/dev/null
    has "new code read the new asset" "$(tail -1 "$d/out.txt")" "NEW 5 three"

    # code that does not compile holds its assets back
    printf 'must not be seen!' > "$d/changeable/assets/maps/a.txt"
    cp "$d/changeable/main.cbang" "$d/good.cbang"
    echo "void broken( {" >> "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" 2>&1)
    has "broken code is refused" "$out" "not applied"
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "its asset was not applied either" "$out" "level = 5"
    cp "$d/good.cbang" "$d/changeable/main.cbang"

    # a zero byte in a literal is one of its bytes, whatever follows it
    z=$(mkprog zeros)
    cat > "$z/changeable/main.cbang" <<'X'
int length; int second; byte kept[8]; int one;
int size(const byte[] t) { return len(t); }
int nth(const byte[] t, int i) { return try t[i]; }
void init() { }
void tick() { length = try size("p\04321"); second = try nth("p\04321", 1) * 10 + (try nth("p\04321", 2) - '0'); copy(kept, "ab\0cd\0"); one = '\0'; }
X
    if start "$z"; then
        "$CB" step "$z" 1 >/dev/null
        out=$("$CB" dump "$z")
        has "a literal with a zero byte has all its bytes" "$out" "length = 6"
        has "a zero byte does not take the digits after it" "$out" "second = 4"
        "$CB" quit "$z" >/dev/null 2>&1
    fi

    # bytes migrate; text survives a longer array
    sed -i.bak 's/byte title\[16\];/byte title[32];\nbyte extra = 9;/' "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" 2>&1)
    has "byte layout change migrates" "$out" "memory migrated"
    out=$("$CB" dump "$d")
    has "text kept across migration" "$out" 'title = "WIZARD"'
    has "new byte global default" "$out" "extra = 9"
    "$CB" step "$d" 1 >/dev/null
    has "held-back asset arrives with the next good change" "$(tail -1 "$d/out.txt")" "NEW 17 must not be seen"
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog escapes)
cat > "$d/changeable/main.cbang" <<'X'
void init() {
    byte t[8];
    int n = copy(t, "\e7\r\n\t");
    print("escapes", n, t[0], t[1], t[2], t[3], t[4], '\e', '\r');
}
void tick() { quit(); }
X
has "escapes in text" "$("$CB" "$d" --headless --ticks 1 2>&1)" "^escapes 5 27 55 13 10 9 27 13"

echo "== apply reports on the new code"

d=$(mkprog verdict)
cat > "$d/changeable/main.cbang" <<'X'
int a[4];
int n;
void init() { }
void tick() { n += 1; }
X
"$CB" "$d" --headless >"$d/out.txt" 2>"$d/err.txt" &
i=0; while [ $i -lt 100 ]; do "$CB" status "$d" >/dev/null 2>&1 && break; sleep 0.05; i=$((i + 1)); done
sed -i.bak 's/n += 1;/n += 2;/' "$d/changeable/main.cbang"
out=$("$CB" apply "$d" 2>&1)
has "apply says the new code runs clean" "$out" "ticks of the new code: no Errors"
sed -i.bak 's/n += 2;/n += 2; try a[n] = 1;/' "$d/changeable/main.cbang"
out=$("$CB" apply "$d" 2>&1)
has "apply says the new code is failing" "$out" "tick is returning Errors"
has "and names the Error and where" "$out" "OutOfBounds raised in tick at line 4"
sed -i.bak 's/try a\[n\] = 1;/a[n % 4] = 1 catch { }/' "$d/changeable/main.cbang"
out=$("$CB" apply "$d" --quick 2>&1)
hasnt "--quick does not wait" "$out" "ticks of the new code"
"$CB" quit "$d" >/dev/null

echo "== keyboard and mouse"

d=$(mkprog input)
cat > "$d/changeable/main.cbang" <<'X'
int held; int pressed; int released; int typedKey; int posW; int shift; int f5; int f5Held; int comma;
int rightPressed; int rightHeld; int rightReleased; int leftDown; int mx; int my; int nText; int focused;
float wheel; float u; float dx; bool inside;
byte buf[32];
byte text[32];
void init() { }
void tick() {
    if (key(KEY_A)) { held += 1; }
    if (key_pressed(KEY_A)) { pressed += 1; }
    if (key_released(KEY_A)) { released += 1; }
    if (key_typed(KEY_A)) { typedKey += 1; }
    if (key_pos(KEY_W)) { posW += 1; }
    if (key(KEY_SHIFT)) { shift += 1; }
    if (key_pressed(KEY_F5)) { f5 += 1; }
    if (key(KEY_F5)) { f5Held += 1; }
    if (key_pressed(KEY_COMMA) && key(KEY_KP_3) && key(KEY_PAGEDOWN)) { comma += 1; }
    if (mouse_pressed(MOUSE_RIGHT)) { rightPressed += 1; }
    if (mouse_button(MOUSE_RIGHT)) { rightHeld += 1; }
    if (mouse_released(MOUSE_RIGHT)) { rightReleased += 1; }
    if (mouse_down()) { leftDown += 1; }
    wheel += wheel_y();
    dx += mouse_dx();
    mx = mouse_x();
    my = mouse_y();
    u = mouse_u();
    inside = mouse_inside();
    if (window_focused()) { focused += 1; }
    int n = text_input(buf);
    if (n > 0) { copy(text, buf); nText += n; }
}
X
start "$d" && {
    "$CB" step "$d" 1 >/dev/null
    "$CB" key "$d" KEY_A 1 >/dev/null; "$CB" step "$d" 3 >/dev/null
    "$CB" key "$d" KEY_A 0 >/dev/null; "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    has "a held key reads as held each tick" "$out" "held = 3"
    has "pressed fires once" "$out" "pressed = 1"
    has "released fires once" "$out" "released = 1"
    has "typed fires on the press" "$out" "typedKey = 1"
    # a tap that begins and ends between two ticks is still seen
    "$CB" key "$d" KEY_F5 1 >/dev/null; "$CB" key "$d" KEY_F5 0 >/dev/null; "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    has "a tap between ticks is not lost" "$out" "f5 = 1"
    has "and reads as held for that one tick" "$out" "f5Held = 1"
    "$CB" key "$d" KEY_RSHIFT 1 >/dev/null; "$CB" key "$d" KEY_W 1 >/dev/null
    "$CB" key "$d" KEY_KP_3 1 >/dev/null; "$CB" key "$d" KEY_PAGEDOWN 1 >/dev/null; "$CB" key "$d" KEY_COMMA 1 >/dev/null
    "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    has "either-side modifier" "$out" "shift = 2"
    has "position lookup" "$out" "posW = 2"
    has "punctuation, keypad and navigation keys" "$out" "comma = 1"
    "$CB" mouse "$d" 100.5 60 >/dev/null
    "$CB" button "$d" MOUSE_RIGHT 1 >/dev/null; "$CB" step "$d" 2 >/dev/null
    "$CB" button "$d" MOUSE_RIGHT 0 >/dev/null; "$CB" wheel "$d" 0 -3 >/dev/null; "$CB" wheel "$d" 0 -1.5 >/dev/null
    "$CB" type "$d" "héllo" >/dev/null; "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    has "right button pressed once" "$out" "rightPressed = 1"
    has "right button held" "$out" "rightHeld = 2"
    has "right button released" "$out" "rightReleased = 1"
    has "left button untouched" "$out" "leftDown = 0"
    has "wheel adds up between ticks" "$out" "wheel = -4.5"
    has "pointer in buffer pixels" "$out" "mx = 100"
    has "pointer row" "$out" "my = 60"
    has "pointer as a fraction of the picture" "$out" "u = 0.314063"
    has "pointer movement" "$out" "dx = 100.5"
    has "pointer is inside" "$out" "inside = true"
    has "typed text arrives as UTF-8" "$out" 'nText = 6'
    "$CB" key "$d" KEY_NOPE 1 >/dev/null 2>&1 && bad "unknown key names are refused" || ok
    "$CB" quit "$d" >/dev/null
}

# the tick's own clock stands still where ticks are not timed
d=$(mkprog tickus)
cat > "$d/changeable/main.cbang" <<'X'
error Moved;
int most; int ticks;
void init() { }
void tick() {
    int spin = 0;
    for (int i = 0; i < 200000; i++) { spin += i & 3; }
    if (tick_us() > most) { most = tick_us(); }
    parallel for (int i = 0; i < 64; i++) { if (tick_us() != 0) { fail Moved; } }
    ticks += 1;
}
X
start "$d" && {
    "$CB" step "$d" 3 >/dev/null
    out=$("$CB" dump "$d")
    has "tick_us is 0 with no window" "$out" "most = 0"
    has "and may be asked on any core" "$out" "ticks = 3"
    "$CB" quit "$d" >/dev/null
}

# the program ends itself: the tick under way finishes, and no other begins
d=$(mkprog quitself)
cat > "$d/changeable/main.cbang" <<'X'
int ticks;
void init() { }
void tick() {
    ticks += 1;
    if (ticks == 3) { quit(); print("after quit"); }
}
X
out=$(timeout 20 "$CB" "$d" --headless 2>&1)
rc=$?
[ $rc -eq 0 ] && ok || bad "quit() ends the program cleanly" "$out"
has "quit() lets its tick finish" "$out" "after quit"
has "and runs no tick after it" "$out" "stopped at tick 3"

# As in an ordinary tick, quit wins over a restart requested in the same step.
d=$(mkprog quitstep)
cat > "$d/changeable/main.cbang" <<'X'
void init() { try file_write("save", "init", 4); }
void tick() {
    try file_write("save", "done", 4);
    restart();
    exit_status(23);
    quit();
}
X
timeout 20 "$CB" "$d" --headless --paused >"$d/out.txt" 2>"$d/err.txt" &
pid=$!
i=0
while [ "$i" -lt 100 ] && ! "$CB" status "$d" >/dev/null 2>&1; do
    sleep .05; i=$((i + 1))
done
"$CB" step "$d" 2 >/dev/null || bad "could not step quit with restart" "$(cat "$d/err.txt")"
wait "$pid"
[ $? -eq 23 ] && ok || bad "a stepped quit keeps its exit status" "$(cat "$d/err.txt")"
has "a stepped quit does not run init again" "$(cat "$d/data/save")" "^done$"

# An upgrade can be followed by quit before the new holder has run even one tick.
d=$(mkprog closingupgrade)
cat > "$d/changeable/main.cbang" <<'X'
void init() { }
void tick() {
    if (closing()) { try file_write("save", "ok", 2); }
}
X
start "$d" && {
    "$CB" step "$d" 1 >/dev/null
    if out=$("$CB" upgrade "$d" 2>&1); then
        "$CB" quit "$d" >/dev/null
        i=0
        while [ "$i" -lt 100 ] && ! grep -qs 'stopped at tick' "$d"/binary/upgrade-*; do
            sleep .05; i=$((i + 1))
        done
        has "closing() still gets its last tick after upgrade" "$(cat "$d/data/save" 2>/dev/null)" "^ok$"
    else bad "upgrade before quit" "$out"; fi
}

# UTC time, and random bytes that fill what they are given
d=$(mkprog secrets)
cat > "$d/changeable/main.cbang" <<'X'
byte a[1000]; byte b[1000]; byte none[4]; long now; int equal; int zeros; int low; int seen[256]; int kinds; int fine;
void init() {
    now = utc_ms();
    try random_bytes(a);
    random_bytes(b) catch (e) { print("refused", e); }
    for (int i = 0; i < 1000; i++) {
        if (try a[i] == try b[i]) { equal++; }
        if (try a[i] == 0) { zeros++; }
        if (i >= 990 && try a[i] == 0 && try b[i] == 0) { low++; }
        try seen[try a[i]] += 1;
    }
    for (int i = 0; i < 256; i++) { if (try seen[i] > 0) { kinds++; } }
    parallel for (int i = 0; i < 4; i++) { byte mine[16]; try random_bytes(mine); }
    fine = 1;
}
void tick() { }
X
start "$d" && {
    out=$("$CB" dump "$d")
    val() { echo "$out" | sed -n "s/.*[^a-z]$1 = \([0-9-]*\).*/\1/p" | head -1; }
    ms=$(val now); s=$(date +%s)
    [ -n "$ms" ] && [ $((s - ms / 1000)) -ge 0 ] && [ $((s - ms / 1000)) -lt 60 ] && ok || bad "utc_ms is the time in UTC" "$ms, date says $s"
    [ "$(val equal)" -lt 40 ] && [ "$(val zeros)" -lt 40 ] && [ "$(val low)" -lt 5 ] && ok || bad "random_bytes fills all of dst, anew each time" "$out"
    [ "$(val kinds)" -gt 200 ] && ok || bad "random_bytes takes every value" "$out"
    [ "$(val fine)" = 1 ] && ok || bad "random_bytes on any core" "$out"
    "$CB" quit "$d" >/dev/null
}

# the wall clock in the machine's time zone, as many parts as fit
d=$(mkprog localtime)
cat > "$d/changeable/main.cbang" <<'X'
int t[8]; int short_[2]; int fine;
void init() {
    fill(t, -1);
    local_time(t);
    local_time(short_);
    parallel for (int i = 0; i < 4; i++) { int mine[6]; local_time(mine); }
    fine = 1;
}
void tick() { }
X
start "$d" && {
    out=$("$CB" dump "$d")
    year=$(date +%Y)
    has "local_time gives the year" "$out" "t = \[$year, "
    has "and leaves what is past the sixth" "$out" ", -1, -1\]"
    has "a short array gets what fits" "$out" "short_ = \[$year, "
    has "local_time on any core" "$out" "fine = 1"
    m=$(echo "$out" | sed -n 's/.*t = \[[0-9]*, \([0-9]*\), \([0-9]*\), \([0-9]*\), \([0-9]*\), \([0-9]*\),.*/\1 \2 \3 \4 \5/p')
    set -- $m
    [ "$1" -ge 1 ] && [ "$1" -le 12 ] && [ "$2" -ge 1 ] && [ "$2" -le 31 ] && [ "$3" -le 23 ] && [ "$4" -le 59 ] && [ "$5" -le 60 ] && ok || bad "local_time parts in range" "$out"
    [ "$3" = "$(date +%-H)" ] || [ "$4" = "0" ] && ok || bad "local_time is local, not UTC" "hour $3, date says $(date +%-H)"
    "$CB" quit "$d" >/dev/null
}

# One advisory lock across changes, dropped by a restart.
d=$(mkprog lock)
other=$(mkprog lock-try)
mkdir "$d/data"
ln -s "$d/data" "$other/data"
cat > "$d/changeable/main.cbang" <<'X'
int ticks;
void init() {}
void tick() {
    ticks += 1;
    if (ticks == 1) { print("first", try file_lock("shared/open.lock")); }
    else { restart(); }
}
X
cat > "$other/changeable/main.cbang" <<'X'
void init() {}
void tick() {
    print("held", try file_lock("shared/open.lock"), try file_lock("shared/open.lock"));
    try file_unlock();
    try file_unlock();
}
X
start "$d" && {
    "$CB" step "$d" 1 >/dev/null
    has "first holder" "$(cat "$d/out.txt")" "first true"
    echo 'int more;' >> "$d/changeable/main.cbang"
    "$CB" apply "$d" >/dev/null || bad "change while locked"
    has "holder cannot transfer a lock" "$("$CB" upgrade "$d" 2>&1)" "refused: it holds a file lock"
    has "another copy while locked" "$("$CB" "$other" --headless --ticks 1)" "held false false"
    "$CB" step "$d" 1 >/dev/null
    has "lock released on restart" "$("$CB" "$other" --headless --ticks 1)" "held true true"
    "$CB" quit "$d" >/dev/null
}

# A short second lock does not release the first. Holders share data here,
# so we can probe the operating system lock after each change.
d=$(mkprog slots)
other=$(mkprog slots-try)
mkdir "$d/data"
ln -s "$d/data" "$other/data"
cat > "$d/changeable/main.cbang" <<'X'
int ticks;
void init() {}
void tick() {
    ticks += 1;
    if (ticks == 1) {
        file_lock_at(-1, "a") catch (e) { print("low", e); }
        file_unlock_at(2) catch (e) { print("high", e); }
        print("primary", try file_lock("a"), try file_lock_at(0, "a"), try file_lock_at(0, "b"));
        print("secondary", try file_lock_at(1, "a"), try file_lock_at(1, "b"), try file_lock_at(1, "b"));
    } else if (ticks == 2) {
        try file_unlock_at(1);
        try file_unlock_at(1);
    } else if (ticks == 3) {
        try file_lock_at(1, "b");
        try file_unlock();
    } else {
        try file_lock_at(0, "a");
        restart();
    }
}
X
cat > "$other/changeable/main.cbang" <<'X'
void init() {}
void tick() { print("probe", try file_lock("a"), try file_lock_at(1, "b")); }
X
start "$d" && {
    "$CB" step "$d" 1 >/dev/null
    out=$(cat "$d/out.txt")
    has "negative slot" "$out" "low OutOfBounds"
    has "absent slot" "$out" "high OutOfBounds"
    has "slot 0 aliases file_lock" "$out" "primary true true false"
    has "distinct files in two slots" "$out" "secondary false true true"
    echo 'int more;' >> "$d/changeable/main.cbang"
    "$CB" apply "$d" >/dev/null || bad "change with two slots held"
    has "both locks survive apply" "$("$CB" "$other" --headless --ticks 1)" "probe false false"
    "$CB" step "$d" 1 >/dev/null
    has "release slot 1 alone" "$("$CB" "$other" --headless --ticks 1)" "probe false true"
    "$CB" step "$d" 1 >/dev/null
    has "release slot 0 alone" "$("$CB" "$other" --headless --ticks 1)" "probe true false"
    has "slot 1 prevents upgrade" "$("$CB" upgrade "$d" 2>&1)" "refused: it holds a file lock"
    "$CB" step "$d" 1 >/dev/null
    has "restart releases both slots" "$("$CB" "$other" --headless --ticks 1)" "probe true true"
    has "exit releases both slots" "$("$CB" "$other" --headless --ticks 1)" "probe true true"
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog slotsfloor)
printf 'void init() {} void tick() {}\n' > "$d/changeable/main.cbang"
export CBANG_TEST_FLOOR=37
start "$d" && {
    unset CBANG_TEST_FLOOR
    for use in 'try file_lock_at(1,"x");' 'try file_unlock_at(1);'; do
        printf 'void init() {} void tick() { %s }\n' "$use" > "$d/changeable/main.cbang"
        out=$("$CB" apply "$d" --quick 2>&1)
        has "a floor-37 holder refuses $use" "$out" "needs a newer cbang"
    done
    "$CB" quit "$d" >/dev/null
}
unset CBANG_TEST_FLOOR

d=$(mkprog savefloor)
printf 'void init() {} void tick() {}\n' > "$d/changeable/main.cbang"
export CBANG_TEST_FLOOR=39
start "$d" && {
    unset CBANG_TEST_FLOOR
    printf 'void init() {} void tick() { try file_save_later("x","",0); }\n' > "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" --quick 2>&1)
    has "a floor-39 holder refuses file_save_later" "$out" "needs a newer cbang"
    "$CB" quit "$d" >/dev/null
}
unset CBANG_TEST_FLOOR

# restart(): after the tick, the same code starts again with new memory, and what it held is let go
d=$(mkprog restart)
cat > "$d/changeable/main.cbang" <<'X'
struct Thing { int v; }
int boots; int ticks; int opened; int w; int sock;
byte buf[4];
void init() {
    int n = file_read("boots", buf) catch (e) { }
    if (n == 4) { boots = try get_int(buf, 0); }
    boots += 1;
    try put_int(buf, 0, boots);
    try file_write("boots", buf, 4);
    sock = udp_open(47123) catch (e) { }
    if (sock != 0) { opened = 1; }
    w = gpu_width();
    if (gpu_ok()) { int t = try gpu_texture(4, 4, GPU_NEAREST); }
}
void tick() {
    ticks += 1;
    Thing@ t = try new Thing;
    if (boots == 1 && ticks == 3) {
        if (gpu_ok()) { try gpu_resize(100, 50); int t2 = try gpu_texture(4, 4, GPU_NEAREST); int t3 = try gpu_texture(4, 4, GPU_NEAREST); }
        restart();
        print("the tick that asked goes on to its end");
    }
}
X
start "$d" && {
    "$CB" step "$d" 3 >/dev/null
    "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    has "restart: init ran again (data files are kept)" "$out" "boots = 2"
    has "restart: memory is new" "$out" "ticks = 2"
    has "restart: pools start empty" "$out" "Thing: 2 alive"
    has "restart: the socket was let go, so its port opens again" "$out" "opened = 1"
    has "restart: the tick that asked ran to its end" "$(cat "$d/err.txt" "$d/out.txt")" "goes on to its end"
    has "restart: said on stderr" "$(cat "$d/err.txt")" "restarted .* at tick 3"
    g=$("$CB" gpu "$d")
    if echo "$g" | grep -q "frames drawn"; then has "restart: the canvas is back to its first size" "$out" "w = 960"; has "restart: GPU objects were let go" "$g" " 1 objects"; else echo "    (no GPU: restart GPU check skipped)"; fi
    "$CB" quit "$d" >/dev/null
}

echo "== cores"

d=$(mkprog cores)
cat > "$d/changeable/main.cbang" <<'X'
const int N = 20000;
const int W = 128;
struct Body { float x; float y; float vx; float vy; int steps; }
error TooFar;
int cur[W * W];
int next[W * W];
int total; int alive; int ticks; int a; int b; int caught; int deep;
float gravity = 0.25;

void move(Body@ p, float g) {
    try p.vy -= g;
    try p.x += p.vx;
    try p.y += p.vy;
    try p.steps += 1;
}
int rule(int self, int around) {
    if (around == 3) { return 1; }
    if (around == 2) { return self; }
    return 0;
}
void life() {
    parallel for (int i = 0; i < W * W; i++) {
        int x = i % W;
        int y = i / W;
        int around = 0;
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                if (dx == 0 && dy == 0) { continue; }
                around += try cur[((y + dy + W) % W) * W + (x + dx + W) % W];
            }
        }
        try next[i] = rule(cur[i], around);
    }
    parallel for (int i = 0; i < W * W; i++) { try cur[i] = next[i]; }
}
void workA() { for (int i = 0; i < 100000; i++) { a += i % 7; } }
void workB() { for (int i = 0; i < 100000; i++) { b += i % 5; } }
void picky() {
    parallel for (Body@ p in Body) {
        if (try p.x > 1000000.0) { fail TooFar; }
        try p.steps += 0;
    }
}
depth(50) int dive(int n) { if (n == 0) { return 0; } return 1 + try dive(n - 1); }
void spin() {
    parallel for (int i = 0; i < W * W; i++) { while (true) { } }
}
void init() {
    for (int i = 0; i < N; i++) {
        Body@ p = try new Body;
        try p.vx = (float)(i % 13) * 0.01;
    }
    for (int i = 0; i < W * W; i++) { try cur[i] = (i * 7 + i / W * 3) % 5 == 0 ? 1 : 0; }
}
void tick() {
    ticks += 1;
    float g = gravity;
    parallel for (Body@ p in Body) {
        try move(p, g);
        if (try p.steps % 2 == 0) { continue; }
        try p.x += 0.5;
        try p.steps += dive(40) - 40;
    }
    try life();
    parallel {
        try workA();
        try workB();
    }
    int sum = 0;
    for (Body@ p in Body) { sum += try p.steps; }
    total = sum;
    int n = 0;
    for (int i = 0; i < W * W; i++) { n += try cur[i]; }
    alive = n;
    if (ticks == 3) {
        Body@ far = try new Body;
        try far.x = 2000000.0;
        picky() catch (e) { if (e == TooFar) { caught += 1; } }
        try free far;
        spin() catch (e) { if (e == OutOfBudget) { caught += 1; } }
    }
}
X
want=""
for threads in 1 0; do
    CBANG_THREADS=$threads start "$d" && {
        "$CB" step "$d" 5 >/dev/null
        out=$("$CB" dump "$d" | grep -E "^  (total|alive|ticks|a|b|caught) " | tr '\n' ' ')
        if [ -z "$want" ]; then
            want=$out
            has "one thread: every job ran" "$out" "total = 100000"
            has "one thread: an Error and a runaway loop inside parallel code are caught" "$out" "caught = 2"
        else
            [ "$out" = "$want" ] && ok || bad "all cores give the same result as one core" "one: $want
all: $out"
            has "work really ran on other cores" "$("$CB" perf "$d" | grep parallel)" "on other cores"
            hasnt "no chunk count of zero on other cores" "$("$CB" perf "$d" | grep parallel)" " 0 of them on other cores"
        fi
        has "no uncaught Errors with $T threads" "$("$CB" errors "$d")" "no uncaught Errors"
        "$CB" quit "$d" >/dev/null
        sleep 0.2
    }
done
unset CBANG_THREADS

# a short parallel loop of heavy jobs is still spread over the cores
d=$(mkprog fewjobs)
cat > "$d/changeable/main.cbang" <<'X'
struct Job { int sum; }
int total;
void work(Job@ j) { int s = 0; for (int i = 0; i < 200000; i++) { s += i & 7; } try j.sum = s; }
void init() { for (int i = 0; i < 8; i++) { Job@ j = try new Job; } }
void tick() {
    parallel for (Job@ j in Job) { try work(j); }
    total = 0;
    for (Job@ j in Job) { total += try j.sum; }
}
X
CBANG_THREADS=4
export CBANG_THREADS
start "$d" && {
    "$CB" step "$d" 1 >/dev/null
    has "eight heavy jobs give the right answer" "$("$CB" dump "$d")" "total = 5600000"
    has "and were handed out one at a time" "$("$CB" perf "$d")" "1 runs on 4 threads, 8 chunks"
    "$CB" quit "$d" >/dev/null
}
unset CBANG_THREADS

echo "== GPU"

# pixel FILE X Y: prints "r g b" of a pixel in a binary PPM
pixel() {
    dims=$(sed -n 2p "$1")
    w=${dims% *}
    head=$((3 + ${#dims} + 1 + 4))
    od -An -tu1 -j $((head + ($3 * w + $2) * 3)) -N3 "$1" | tr -s ' ' | sed 's/^ //'
}

d=$(mkprog gpu)
cat > "$d/changeable/main.cbang" <<'X'
int shader; int pipe; int verts; int texShader; int texPipe; int quad; int tex; int uni; int binds;
int ready; int frames; int busy; int refused; int target; int toTexture;
byte msg[400];
float tri[15]; float q[24]; int texels[16]; float tint[4];
int layoutColor[3]; int layoutUv[3];

void setup() {
    shader = try gpu_shader("struct V { @builtin(position) pos: vec4f, @location(0) col: vec3f }; @vertex fn vs_main(@location(0) p: vec2f, @location(1) c: vec3f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.col = c; return o; } @fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.col, 1.0); }");
    layoutColor[0] = 2; layoutColor[1] = 3;
    pipe = try gpu_pipeline(shader, layoutColor, GPU_BLEND_NONE + GPU_TRIANGLES);
    tri[0] = -1.0; tri[1] = -1.0; tri[2] = 1.0;
    tri[5] = 1.0;  tri[6] = -1.0; tri[8] = 1.0;
    tri[11] = 1.0; tri[14] = 1.0;
    verts = try gpu_buffer(60, GPU_VERTEX);
    try gpu_write_floats(verts, 0, tri);
    texShader = try gpu_shader("struct U { tint: vec4f }; @group(0) @binding(0) var<uniform> u: U; @group(0) @binding(1) var t: texture_2d<f32>; @group(0) @binding(2) var s: sampler; struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f }; @vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.uv = uv; return o; } @fragment fn fs_main(v: V) -> @location(0) vec4f { return textureSample(t, s, v.uv) * u.tint; }");
    layoutUv[0] = 2; layoutUv[1] = 2;
    texPipe = try gpu_pipeline(texShader, layoutUv, GPU_BLEND_ALPHA);
    q[0] = 0.5; q[1] = 0.5; q[3] = 1.0;
    q[4] = 1.0; q[5] = 0.5; q[6] = 1.0; q[7] = 1.0;
    q[8] = 1.0; q[9] = 1.0; q[10] = 1.0;
    q[12] = 0.5; q[13] = 0.5; q[15] = 1.0;
    q[16] = 1.0; q[17] = 1.0; q[18] = 1.0;
    q[20] = 0.5; q[21] = 1.0;
    quad = try gpu_buffer(96, GPU_VERTEX);
    try gpu_write_floats(quad, 0, q);
    tex = try gpu_texture(4, 4, GPU_NEAREST);
    fill(texels, 0xFFFFFFFF);
    try gpu_texture_write(tex, texels);
    uni = try gpu_buffer(16, GPU_UNIFORM);
    tint[0] = 1.0; tint[1] = 1.0; tint[3] = 1.0;
    try gpu_write_floats(uni, 0, tint);
    int r[3];
    r[0] = uni; r[1] = tex;
    binds = try gpu_bind(texPipe, r);
    // drawing into a texture
    target = try gpu_texture(8, 8, GPU_NEAREST);
    try gpu_begin(target, 0xFF00FF00);
    try gpu_end();
    toTexture = 1;
    ready = 1;
}

void misuse() {
    int bad = gpu_shader("this is not wgsl") catch (e) { if (e == GpuError) { refused += 1; } gpu_message(msg); }
    gpu_draw(pipe, 0, verts, 0, 3) catch (e) { if (e == Busy) { refused += 1; } }
    try gpu_begin(0, 0x000000);
    gpu_draw(pipe, 0, verts, 0, 300) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw(12345, 0, verts, 0, 3) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_draw(texPipe, 0, quad, 0, 6) catch (e) { }
    gpu_begin(0, 0) catch (e) { if (e == Busy) { refused += 1; } }
    gpu_end() catch (e) { if (e == GpuError) { refused += 1; } }
    int doomed = try gpu_buffer(64, GPU_VERTEX);
    try gpu_free(doomed);
    gpu_write_floats(doomed, 0, tri) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_free(doomed) catch (e) { if (e == BadHandle) { refused += 1; } }
    int wrongKind[1];
    wrongKind[0] = verts;
    int nb = gpu_bind(texPipe, wrongKind) catch (e) { if (e == BadHandle) { refused += 1; } }
    int huge = gpu_texture(100000, 4, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_write_floats(verts, 56, tri) catch (e) { if (e == OutOfBounds) { refused += 1; } }
}

void init() {
    if (!gpu_ok()) { return; }
    setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); }
    misuse() catch (e) { gpu_message(msg); print("misuse stopped at:", e, msg); }
}

void tick() {
    if (ready == 0) { return; }
    toTexture += 1;
    gpu_begin(0, 0x202040) catch (e) { busy += 1; return; }
    try gpu_draw(pipe, 0, verts, 0, 3);
    try gpu_draw(texPipe, binds, quad, 0, 6);
    if (toTexture == 4) { try gpu_draw(pipe, 0, verts, 0, 999); }     // fails: the open pass must be thrown away
    try gpu_end();
    frames += 1;
}
X
start "$d" && {
    "$CB" step "$d" 6 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "every GPU misuse is an Error" "$out" "refused = 11"
        has "frames were drawn" "$out" "frames = 5"
        has "no frame was refused as busy when stepping" "$out" "busy = 0"
        has "a pass can target a texture, and every tick ran" "$out" "toTexture = 7"
        has "the shader error message is kept" "$out" "msg = "
        has "the failed tick is reported" "$("$CB" errors "$d")" "OutOfBounds raised in tick"
        "$CB" shot "$d" "$d/s.ppm" >/dev/null
        has "canvas size" "$(sed -n 2p "$d/s.ppm")" "960 720"
        has "clear colour" "$(pixel "$d/s.ppm" 2 2)" "32 32 64"
        has "triangle corner is red" "$(pixel "$d/s.ppm" 30 710)" "245 6 3"
        has "textured quad takes the uniform tint" "$(pixel "$d/s.ppm" 864 72)" "255 255 0"
        has "gpu report" "$("$CB" gpu "$d")" "5 frames drawn, 0 refused as busy"
        if [ "$(uname -s)" = Darwin ]; then
            # Leave a 2 MB shot blocked on a pipe. A new frame must finish
            # before we drain the pipe, and the original image must survive.
            mkfifo "$d/slow"
            timeout 10 "$CB" shot "$d" "$d/slow" >/dev/null &
            shot=$!
            timeout 8 sh -c '
                exec <"$2/slow"
                dd bs=1 count=1 2>/dev/null
                timeout 4 "$1" step "$2" 1 </dev/null >/dev/null
                stepped=$?
                cat
                exit "$stepped"
            ' sh "$CB" "$d" >"$d/slow.ppm" && ok || bad "a slow Metal screenshot held up the next tick"
            wait "$shot" && cmp -s "$d/s.ppm" "$d/slow.ppm" && ok || bad "the pending screenshot changed"
            if "$CB" shot "$d" "$d/missing/frame.ppm" >/dev/null; then bad "failed screenshot reported success"; else ok; fi
            "$CB" shot "$d" "$d/retry.ppm" >/dev/null && ok || bad "screenshot after a failed write"
        fi
    else
        echo "    (no GPU on this machine or in this build: GPU checks skipped)"
        has "without a GPU the program still runs" "$("$CB" status "$d")" "tick=6"
    fi
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog gpu2)
mkdir -p "$d/changeable/assets"
cat > "$d/changeable/assets/depth.wgsl" <<'X'
struct V { @builtin(position) pos: vec4f, @location(0) col: vec3f };
@vertex fn vs_main(@location(0) p: vec3f, @location(1) col: vec3f) -> V {
    var o: V;
    o.pos = vec4f(p, 1.0);
    o.col = col;
    return o;
}
@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.col, 1.0); }
X
cat > "$d/changeable/assets/double.wgsl" <<'X'
@group(0) @binding(0) var<storage, read_write> d: array<f32>;
@compute @workgroup_size(16) fn cs_main(@builtin(global_invocation_id) id: vec3u) {
    if (id.x < arrayLength(&d)) { d[id.x] = d[id.x] * 2.0 + 1.0; }
}
X
cat > "$d/changeable/assets/fill.wgsl" <<'X'
struct U { col: vec4f };
@group(0) @binding(0) var<uniform> u: U;
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 4>(vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(-1.0, 1.0), vec2f(1.0, 1.0));
    return vec4f(p[i], 0.0, 1.0);
}
@fragment fn fs_main() -> @location(0) vec4f { return u.col; }
X
cat > "$d/changeable/assets/inst.wgsl" <<'X'
struct V { @builtin(position) pos: vec4f, @location(0) col: vec3f };
@vertex fn vs_main(@location(0) p: vec2f, @location(1) off: vec2f, @location(2) col: vec3f, @location(3) flag: u32) -> V {
    var o: V;
    o.pos = vec4f(p + off, 0.0, 1.0);
    o.col = col;
    if (flag == 1u) { o.col = vec3f(1.0, 1.0, 1.0); }
    return o;
}
@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.col, 1.0); }
X
cat > "$d/changeable/assets/load.wgsl" <<'X'
@group(0) @binding(0) var a: texture_2d<f32>;
@group(0) @binding(1) var b: texture_2d<f32>;
struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.uv = uv; return o; }
@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(textureLoad(a, vec2i(0, 0), 0).r, textureLoad(b, vec2i(0, 0), 0).g, 0.0, 1.0); }
X
cat > "$d/changeable/assets/mrt.wgsl" <<'X'
struct O { @location(0) a: vec4f, @location(1) b: vec4f };
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}
@fragment fn fs_main() -> O { var o: O; o.a = vec4f(1.0, 0.0, 0.0, 1.0); o.b = vec4f(0.4, 2.0, 0.0, 1.0); return o; }
X
cat > "$d/changeable/assets/nocs.wgsl" <<'X'
@compute @workgroup_size(1) fn other() { }
X
cat > "$d/changeable/assets/place.wgsl" <<'X'
@group(0) @binding(0) var<storage, read_write> d: array<f32>;
@compute @workgroup_size(1) fn cs_main() {
    d[0] = 1.5; d[1] = -1.5; d[2] = 0.0; d[3] = 1.0; d[4] = 1.0; d[5] = bitcast<f32>(0u);
}
X
cat > "$d/changeable/assets/shadow_fill.wgsl" <<'X'
@vertex fn vs_main(@location(0) p: vec3f) -> @builtin(position) vec4f { return vec4f(p, 1.0); }
X
cat > "$d/changeable/assets/shadow_show.wgsl" <<'X'
@group(0) @binding(0) var m: texture_depth_2d;
@group(0) @binding(1) var s: sampler_comparison;
struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.uv = uv; return o; }
@fragment fn fs_main(v: V) -> @location(0) vec4f { let lit = textureSampleCompare(m, s, v.uv, 0.5); return vec4f(lit, lit, lit, 1.0); }
X
cat > "$d/changeable/assets/show.wgsl" <<'X'
struct U { scale: vec4f };
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var t: texture_2d<f32>;
@group(0) @binding(2) var s: sampler;
struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.uv = uv; return o; }
@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(textureSampleLevel(t, s, v.uv, u.scale.w).rgb * u.scale.rgb, 1.0); }
X
cat > "$d/changeable/main.cbang" <<'X'
int ready; int refused; int frames; int busy; int wide;
int pInst; int quad; int insts; int placed; int pPlace; int bPlace;
int pDepth; int slabs;
int pComp; int data; int bComp; float sum; float third; int got; int asked; int gotInts;
int tA; int tB; int pMrt; int pShow; int bShowA; int bShowB; int uA; int uB;
int tR8; int tF32; int pLoad; int bLoad;
int tMip; int bMip; int uMip; int tRect; int bRect;
int pFill; int uWhite; int uPink; int bWhite; int bPink;
int shadowMap; int pShadowFill; int pShadowShow; int bShadow; int shadowQuad;
int cells; int small; int big;
byte msg[400];
byte src[4000];

int shader(const byte[] name) {
    fill(src, 0);
    int n = try asset_read(name, src);
    return try gpu_shader(src);
}

// two triangles covering cell (cx, cy) of the 4x4 grid, with texture coordinates
void cell(float[] v, int at, int cx, int cy) {
    float x0 = -1.0 + cx * 0.5; float x1 = x0 + 0.5; float y1 = 1.0 - cy * 0.5; float y0 = y1 - 0.5;
    float q[] = { x0, y1, 0.0, 0.0,  x1, y1, 1.0, 0.0,  x0, y0, 0.0, 1.0,  x1, y1, 1.0, 0.0,  x1, y0, 1.0, 1.0,  x0, y0, 0.0, 1.0 };
    for (int i = 0; i < 24; i++) { try v[at * 24 + i] = q[i]; }
}

int uniform4(float a, float b, float c2, float d) {
    int u = try gpu_buffer(16, GPU_UNIFORM);
    float v[] = { a, b, c2, d };
    try gpu_write_floats(u, 0, v);
    return u;
}

void setup() {
    try gpu_resize(64, 64);
    wide = window_width();

    // instancing: one small square, three instances, one buffer of mixed floats and a u32
    int sInst = try shader("inst.wgsl");
    int oInst[] = { GPU_ATTRS, 2, GPU_INSTANCE_ATTRS, 2, 3, GPU_U32, GPU_CULL, GPU_CULL_NONE };
    pInst = try gpu_pipeline_with(sInst, oInst);
    quad = try gpu_buffer(48, GPU_VERTEX);
    float sq[] = { -1.0, 1.0, -0.5, 1.0, -1.0, 0.5,  -0.5, 1.0, -0.5, 0.5, -1.0, 0.5 };
    try gpu_write_floats(quad, 0, sq);
    insts = try gpu_buffer(72, GPU_VERTEX);
    float rows[] = { 0.0, 0.0, 1.0, 0.0, 0.0, 0.0,   0.5, 0.0, 0.0, 1.0, 0.0, 0.0,   1.0, 0.0, 0.0, 0.0, 1.0, 0.0 };
    try gpu_write_floats(insts, 0, rows);
    int one[] = { 1 };
    try gpu_write_ints(insts, 68, one);

    // the same pipeline fed from a storage buffer that a compute shader fills
    placed = try gpu_buffer(24, GPU_STORAGE);
    pPlace = try gpu_compute(try shader("place.wgsl"));
    int rPlace[] = { placed };
    bPlace = try gpu_bind(pPlace, rPlace);

    // depth: the near slab is drawn first and must stay in front
    int oDepth[] = { GPU_ATTRS, 3, 3, GPU_DEPTH_TEST, GPU_DEPTH_LESS };
    pDepth = try gpu_pipeline_with(try shader("depth.wgsl"), oDepth);
    slabs = try gpu_buffer(288, GPU_VERTEX);
    float sl[] = {
        -1.0, 0.5, 0.2, 1.0, 0.0, 0.0,   0.0, 0.5, 0.2, 1.0, 0.0, 0.0,  -1.0, 0.0, 0.2, 1.0, 0.0, 0.0,
         0.0, 0.5, 0.2, 1.0, 0.0, 0.0,   0.0, 0.0, 0.2, 1.0, 0.0, 0.0,  -1.0, 0.0, 0.2, 1.0, 0.0, 0.0,
        -0.5, 0.5, 0.8, 0.0, 1.0, 0.0,   0.5, 0.5, 0.8, 0.0, 1.0, 0.0,  -0.5, 0.0, 0.8, 0.0, 1.0, 0.0,
         0.5, 0.5, 0.8, 0.0, 1.0, 0.0,   0.5, 0.0, 0.8, 0.0, 1.0, 0.0,  -0.5, 0.0, 0.8, 0.0, 1.0, 0.0 };
    try gpu_write_floats(slabs, 0, sl);

    // compute: double sixteen numbers and add one
    data = try gpu_buffer(64, GPU_STORAGE);
    float nums[16];
    for (int i = 0; i < 16; i++) { try nums[i] = i; }
    try gpu_write_floats(data, 0, nums);
    pComp = try gpu_compute(try shader("double.wgsl"));
    int rComp[] = { data };
    bComp = try gpu_bind(pComp, rComp);

    // two targets at once, one of them holding values above 1
    tA = try gpu_texture_with(8, 8, GPU_RGBA8, 0);
    tB = try gpu_texture_with(8, 8, GPU_RGBA16F, GPU_LINEAR);
    int oMrt[] = { GPU_TARGETS, GPU_RGBA8, GPU_RGBA16F };
    pMrt = try gpu_pipeline_with(try shader("mrt.wgsl"), oMrt);

    // showing textures in cells
    int oShow[] = { GPU_ATTRS, 2, 2 };
    pShow = try gpu_pipeline_with(try shader("show.wgsl"), oShow);
    cells = try gpu_buffer(96 * 6, GPU_VERTEX);
    float cv[144];
    try cell(cv, 0, 0, 2);
    try cell(cv, 1, 1, 2);
    try cell(cv, 2, 2, 2);
    try cell(cv, 3, 3, 2);
    try cell(cv, 4, 3, 1);
    try cell(cv, 5, 1, 3);
    try gpu_write_floats(cells, 0, cv);
    uA = try uniform4(1.0, 1.0, 1.0, 0.0);
    uB = try uniform4(0.5, 0.5, 0.5, 0.0);
    uMip = try uniform4(1.0, 1.0, 1.0, 2.0);
    int rA[] = { uA, tA };
    bShowA = try gpu_bind(pShow, rA);
    int rB[] = { uB, tB };
    bShowB = try gpu_bind(pShow, rB);

    // one byte per pixel, and 32-bit floats, read without a sampler
    tR8 = try gpu_texture_with(1, 1, GPU_R8, 0);
    byte grey[] = { 200 };
    try gpu_texture_write_bytes(tR8, grey);
    tF32 = try gpu_texture_with(1, 1, GPU_RGBA32F, 0);
    float deep[] = { 0.0, 0.6, 0.0, 1.0 };
    try gpu_texture_write_floats(tF32, deep);
    pLoad = try gpu_pipeline_with(try shader("load.wgsl"), oShow);
    int rLoad[] = { GPU_NO_SAMPLER, tR8, GPU_NO_SAMPLER, tF32 };
    bLoad = try gpu_bind(pLoad, rLoad);

    // smaller copies: a 4x4 checkerboard averages to grey at its smallest
    tMip = try gpu_texture_with(4, 4, GPU_RGBA8, GPU_LINEAR + GPU_MIPS);
    int checker[16];
    for (int i = 0; i < 16; i++) { try checker[i] = ((i + i / 4) % 2 == 0) ? 0xFFFFFFFF : 0xFF000000; }
    try gpu_texture_write(tMip, checker);
    int rMip[] = { uMip, tMip };
    bMip = try gpu_bind(pShow, rMip);

    // replacing part of a texture
    tRect = try gpu_texture_with(2, 2, GPU_RGBA8, 0);
    int blue[] = { 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF };
    try gpu_texture_write(tRect, blue);
    int yellow[] = { 0xFFFFFF00 };
    try gpu_texture_write_rect(tRect, 1, 1, 1, 1, yellow);
    int rRect[] = { uA, tRect };
    bRect = try gpu_bind(pShow, rRect);

    // a strip of four corners filling whatever the scissor or viewport allows
    int oFill[] = { GPU_TOPOLOGY, GPU_TRIANGLE_STRIP };
    pFill = try gpu_pipeline_with(try shader("fill.wgsl"), oFill);
    uWhite = try uniform4(1.0, 1.0, 1.0, 1.0);
    uPink = try uniform4(1.0, 0.0, 1.0, 1.0);
    int rW[] = { uWhite };
    bWhite = try gpu_bind(pFill, rW);
    int rP[] = { uPink };
    bPink = try gpu_bind(pFill, rP);

    // a depth-only pass into a texture, then compared against, as a shadow map is
    shadowMap = try gpu_texture_with(16, 16, GPU_DEPTH, 0);
    int oSF[] = { GPU_ATTRS, 3, GPU_DEPTH_TEST, GPU_DEPTH_LESS, GPU_TARGETS, GPU_NONE };
    pShadowFill = try gpu_pipeline_with(try shader("shadow_fill.wgsl"), oSF);
    shadowQuad = try gpu_buffer(72, GPU_VERTEX);
    float half[] = { -1.0, 1.0, 0.3,  0.0, 1.0, 0.3,  -1.0, -1.0, 0.3,   0.0, 1.0, 0.3,  0.0, -1.0, 0.3,  -1.0, -1.0, 0.3 };
    try gpu_write_floats(shadowQuad, 0, half);
    pShadowShow = try gpu_pipeline_with(try shader("shadow_show.wgsl"), oShow);
    int rS[] = { shadowMap };
    bShadow = try gpu_bind(pShadowShow, rS);

    small = try gpu_texture_with(4, 4, GPU_RGBA8, 0);
    big = try gpu_texture_with(8, 8, GPU_RGBA8, 0);
    ready = 1;
}

void misuse() {
    int s = try shader("inst.wgsl");
    int bad1[] = { 999, 1 };
    int a = gpu_pipeline_with(s, bad1) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int bad2[] = { GPU_TARGETS, GPU_DEPTH };
    int b = gpu_pipeline_with(s, bad2) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int two[] = { small, big };
    gpu_begin_targets(two, 0, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_begin_depth(tA, GPU_SCREEN_DEPTH, 0) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_begin_depth(GPU_SCREEN, tA, 0) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_run(pInst, 0, 1, 1, 1) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_run(pComp, bComp, 0, 1, 1) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_read_request(quad) catch (e) { if (e == BadHandle) { refused += 1; } }
    int c2 = gpu_texture_with(4, 4, 99, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    float f[] = { 1.0 };
    gpu_texture_write_floats(tR8, f) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_scissor(0, 0, 4, 4) catch (e) { if (e == Busy) { refused += 1; } }
    int d = gpu_compute(try shader("nocs.wgsl")) catch (e) { if (e == GpuError) { refused += 1; } }
    gpu_begin_depth(GPU_NONE, 0, 0) catch (e) { if (e == BadHandle) { refused += 1; } }
    // inside a pass
    try gpu_begin(small, 0);
    gpu_draw_instanced(pInst, 0, quad, insts, 0, 6, 4) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_viewport(0, 0, 5, 4) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_draw(pDepth, 0, slabs, 0, 6) catch (e) { if (e == BadHandle) { refused += 1; gpu_message(msg); } }    // a depth pipeline where there is no depth
    try gpu_end();
}

void init() {
    if (!gpu_ok()) { return; }
    setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); }
    if (ready == 1) { misuse() catch (e) { gpu_message(msg); print("misuse stopped at:", e, msg); } }
}

void draw() {
    if (asked == 0) {
        try gpu_run(pComp, bComp, 1, 1, 1);
        try gpu_run(pPlace, bPlace, 1, 1, 1);
        try gpu_read_request(data);
        asked = 1;
    } else if (got == 0) {
        float back[16];
        got = gpu_read_floats(data, 0, back);
        for (int i = 0; i < got; i++) { try sum += back[i]; }
        int raw[2];
        gotInts = gpu_read_ints(data, 56, raw);
        float tail[14];
        int n = gpu_read_floats(data, 8, tail);
        if (n == 14) { third = tail[0]; }
    }
    int both[] = { tA, tB };
    try gpu_begin_targets(both, 0, 0);
    try gpu_draw(pMrt, 0, 0, 0, 3);
    try gpu_end();

    try gpu_begin_depth(GPU_NONE, shadowMap, 0);
    try gpu_draw(pShadowFill, 0, shadowQuad, 0, 6);
    try gpu_end();

    gpu_begin_depth(GPU_SCREEN, GPU_SCREEN_DEPTH, 0x101010) catch (e) { busy += 1; return; }
    try gpu_draw_instanced(pInst, 0, quad, insts, 0, 6, 3);
    try gpu_draw_instanced(pInst, 0, quad, placed, 0, 6, 1);
    try gpu_draw(pDepth, 0, slabs, 0, 12);
    try gpu_draw(pShow, bShowA, cells, 0, 6);       // no depth test, in a pass with depth, with bindings
    try gpu_end();

    try gpu_resume(GPU_SCREEN);
    try gpu_draw(pShow, bShowB, cells, 6, 6);
    try gpu_draw(pLoad, bLoad, cells, 12, 6);
    try gpu_draw(pShow, bMip, cells, 18, 6);
    try gpu_draw(pShow, bRect, cells, 24, 6);
    try gpu_draw(pShadowShow, bShadow, cells, 30, 6);
    try gpu_scissor(0, 48, 16, 16);
    try gpu_draw(pFill, bWhite, 0, 0, 4);
    try gpu_scissor(0, 0, 64, 64);
    try gpu_viewport(32, 48, 16, 16);
    try gpu_draw(pFill, bPink, 0, 0, 4);
    try gpu_end();
    frames += 1;
}

void tick() {
    if (ready == 0) { return; }
    try draw();
}
X
start "$d" && {
    "$CB" step "$d" 4 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "every misuse of the newer GPU calls is an Error" "$out" "refused = 16"
        has "a depth pipeline in a pass without depth says so" "$out" "msg = .this pipeline tests depth, but the pass has none"
        has "all four frames were drawn" "$out" "frames = 4"
        has "a compute shader changed the buffer, and it was read back" "$out" "sum = 256.0"
        has "a read can start partway into the buffer" "$out" "third = 5.0"
        has "ints can be read back too" "$out" "gotInts = 2"
        has "without a window, its size is the canvas" "$out" "wide = 64"
        has "no Error reached the top of tick" "$("$CB" errors "$d")" "no uncaught Errors"
        "$CB" shot "$d" "$d/s.ppm" >/dev/null
        has "canvas resized" "$(sed -n 2p "$d/s.ppm")" "64 64"
        has "instance 1" "$(pixel "$d/s.ppm" 8 8)" "255 0 0"
        has "instance 2" "$(pixel "$d/s.ppm" 24 8)" "0 255 0"
        has "instance 3 reads its u32 flag" "$(pixel "$d/s.ppm" 40 8)" "255 255 255"
        has "nothing else was touched" "$(pixel "$d/s.ppm" 56 8)" "16 16 16"
        has "depth: the near slab" "$(pixel "$d/s.ppm" 8 24)" "255 0 0"
        has "depth: near wins though drawn first" "$(pixel "$d/s.ppm" 24 24)" "255 0 0"
        has "depth: the far slab where nothing is nearer" "$(pixel "$d/s.ppm" 40 24)" "0 255 0"
        has "part of a texture replaced: the rest" "$(pixel "$d/s.ppm" 52 20)" "0 0 255"
        has "part of a texture replaced: the part" "$(pixel "$d/s.ppm" 60 28)" "255 255 0"
        has "two targets: the first, drawn by a pipeline with no depth test inside a depth pass" "$(pixel "$d/s.ppm" 8 40)" "255 0 0"
        has "two targets: the second holds values above 1" "$(pixel "$d/s.ppm" 24 40)" "51 255 0"
        has "one-byte and 32-bit float textures, read without a sampler" "$(pixel "$d/s.ppm" 40 40)" "200 153 0"
        has "smaller copies of a texture are made" "$(pixel "$d/s.ppm" 56 40)" "128 128 128"
        has "scissor" "$(pixel "$d/s.ppm" 8 56)" "255 255 255"
        has "a depth-only pass, compared against: in shadow" "$(pixel "$d/s.ppm" 20 56)" "0 0 0"
        has "a depth-only pass, compared against: lit" "$(pixel "$d/s.ppm" 28 56)" "255 255 255"
        has "viewport" "$(pixel "$d/s.ppm" 40 56)" "255 0 255"
        has "instances placed by a compute shader" "$(pixel "$d/s.ppm" 56 56)" "0 255 255"
        sed 's/\* 2.0 + 1.0/* 3.0/' "$d/changeable/assets/double.wgsl" > "$d/t.wgsl" && mv "$d/t.wgsl" "$d/changeable/assets/double.wgsl"
        "$CB" apply "$d" --quick >/dev/null 2>&1
        "$CB" step "$d" 1 >/dev/null
        has "a changed compute shader is compiled ahead of its swap" "$("$CB" gpu "$d")" "1 changed shader files were compiled ahead"
    else
        echo "    (no GPU: newer GPU checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

# a game started by an older cbang: the compiler refuses what that cbang does not have
d=$(mkprog oldfloor)
printf 'int n; int w;\nvoid init() { }\nvoid tick() { n += 1; }\n' > "$d/changeable/main.cbang"
export CBANG_TEST_FLOOR=5
start "$d" && {
    unset CBANG_TEST_FLOOR
    printf 'int n; int w;\nvoid init() { }\nvoid tick() { n += 2; int a[] = { 1, 2 }; w = a[1]; }\n' > "$d/changeable/main.cbang"
    has "an older running cbang still takes ordinary changes" "$("$CB" apply "$d" --quick 2>&1)" "ok: code swapped"
    printf 'int n; int w;\nvoid init() { }\nvoid tick() { n += 3; w = window_width(); }\n' > "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" --quick 2>&1)
    has "but not a call it does not have" "$out" "window_width needs a newer cbang"
    has "and the program is left as it was" "$out" "not applied"
    "$CB" step "$d" 2 >/dev/null
    has "which keeps running" "$("$CB" dump "$d")" "n = 4"
    "$CB" quit "$d" >/dev/null
}
unset CBANG_TEST_FLOOR

d=$(mkprog spaceandwindow)
cat > "$d/changeable/main.cbang" <<'X'
int wrong;
int unavailable;
void measure() {
    for (int i = 0; i < 7500; i++) {
        long bytes = file_space() catch -1;
        if (bytes < 0) { unavailable++; }
    }
}
void lengths() {
    for (int i = 0; i < 16000; i++) {
        int n = file_size("note") catch -1;
        if (n != 4) { wrong++; }
    }
}
void init() {}
void tick() {
    long before = try file_space();
    try file_write("note","here",4);
    long after = try file_space();
    print("space",before >= 0,after >= 0);
    parallel { try measure(); try lengths(); }
    print("parallel",wrong,unavailable);
    window_fullscreen(true);
    print("window",window_is_fullscreen());
    window_fullscreen(false);
}
X
out=$("$CB" "$d" --headless --ticks 1 2>&1)
has "parallel filesystem queries keep their own paths" "$out" "^parallel 0 0"
has "available space before and after making the first data file" "$out" "^space true true"
has "no window to put in fullscreen" "$out" "^window false"

d=$(mkprog windowfloor)
printf 'int n; void init() {} void tick() { n++; }\n' > "$d/changeable/main.cbang"
export CBANG_TEST_FLOOR=36
start "$d" && {
    unset CBANG_TEST_FLOOR
    for use in 'print(try file_space());' 'window_fullscreen(true);' 'print(window_is_fullscreen());'; do
        printf 'int n; void init() {} void tick() { %s }\n' "$use" > "$d/changeable/main.cbang"
        out=$("$CB" apply "$d" --quick 2>&1)
        has "a floor-36 holder rejects $use" "$out" "needs a newer cbang"
    done
    "$CB" step "$d" 1 >/dev/null
    has "the old code still runs" "$("$CB" dump "$d")" "n = 1"
    "$CB" quit "$d" >/dev/null
}
unset CBANG_TEST_FLOOR

d=$(mkprog countedfloor)
printf 'void init() {} void tick() {}\n' > "$d/changeable/main.cbang"
export CBANG_TEST_FLOOR=20
start "$d" && {
    unset CBANG_TEST_FLOOR
    printf 'void init() {} void tick() { try gpu_draw_counted(0,0,0,0,0,3,1,0,0); }\n' > "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" --quick 2>&1)
    has "a floor-20 holder refuses counted draws" "$out" "gpu_draw_counted needs a newer cbang"
    "$CB" quit "$d" >/dev/null
}
unset CBANG_TEST_FLOOR

d=$(mkprog gpuover)
mkdir -p "$d/changeable/assets"
cat > "$d/changeable/assets/slab.wgsl" <<'X'
struct V { @builtin(position) p: vec4f, @location(0) c: vec3f };
@vertex fn vs_main(@location(0) p: vec3f, @location(1) c: vec3f) -> V { return V(vec4f(p, 1.0), c); }
@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.c, 1.0); }
X
cat > "$d/changeable/assets/all.wgsl" <<'X'
@group(0) @binding(0) var t: texture_2d<f32>;
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f { return vec4f(f32((i << 1u) & 2u) * 2.0 - 1.0, f32(i & 2u) * 2.0 - 1.0, 0.0, 1.0); }
@fragment fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec4f { return textureLoad(t, vec2i(p.xy), 0); }
X
cat > "$d/changeable/main.cbang" <<'X'
int slab; int same; int all; int verts; int pic; int deep; int bind; int refused; int frames;
byte src[4096];
int shader(const byte[] name) { fill(src, 0); int n = try asset_read(name, src); return try gpu_shader(src); }
void put(float[] v, int at, float x0, float x1, float z, float r, float g) {
    float xs[] = { x0, x1, x0, x1, x1, x0 }; float ys[] = { 1.0, 1.0, -1.0, 1.0, -1.0, -1.0 };
    for (int i = 0; i < 6; i++) {
        int k = at + i * 6;
        try v[k] = try xs[i]; try v[k+1] = try ys[i]; try v[k+2] = z; try v[k+3] = r; try v[k+4] = g; try v[k+5] = 0.0;
    }
}
void init() {
    if (!gpu_ok()) { return; }
    int o[] = { GPU_ATTRS, 3, 3, GPU_DEPTH_TEST, GPU_DEPTH_LESS };
    slab = try gpu_pipeline_with(try shader("slab.wgsl"), o);
    o[4] = GPU_DEPTH_EQUAL;
    same = try gpu_pipeline_with(try shader("slab.wgsl"), o);
    int plain[] = { GPU_TARGETS, GPU_RGBA8 };
    all = try gpu_pipeline_with(try shader("all.wgsl"), plain);
    try gpu_resize(64, 64);
    float v[108];
    try put(v, 0, -1.0, 0.0, 0.2, 1.0, 0.0);
    try put(v, 36, -0.5, 1.0, 0.8, 0.0, 1.0);
    try put(v, 72, -1.0, 0.5, 0.8, 1.0, 1.0);
    verts = try gpu_buffer(432, GPU_VERTEX); try gpu_write_floats(verts, 0, v);
    pic = try gpu_texture_with(64, 64, GPU_RGBA8, 0); deep = try gpu_texture_with(64, 64, GPU_DEPTH, 0);
    int r[] = { GPU_NO_SAMPLER, pic };
    bind = try gpu_bind(all, r);
    gpu_forget(pic) catch (e) { if (e == Busy) { refused += 1; } }
    int none[2];
    gpu_begin_over(none, deep, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
}
void tick() {
    if (bind == 0) { return; }
    int to[] = { pic };
    try gpu_begin_depth(pic, deep, 0);
    try gpu_draw(slab, 0, verts, 0, 6);
    try gpu_end();
    try gpu_begin_over(to, deep, 0xFF0000FF);
    gpu_forget(verts) catch (e) { if (e == BadHandle && frames == 0) { refused += 1; } }
    try gpu_draw(slab, 0, verts, 6, 6);
    try gpu_draw(same, 0, verts, 12, 6);
    try gpu_forget(deep);
    try gpu_end();
    gpu_begin(GPU_SCREEN, 0) catch (e) { return; }
    try gpu_draw(all, bind, 0, 0, 3);
    try gpu_end();
    frames += 1;
}
X
start "$d" && {
    "$CB" step "$d" 3 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "frames = [1-9]"; then
        "$CB" shot "$d" "$d/s.ppm" >/dev/null
        has "gpu_begin_over clears the colours" "$(pixel "$d/s.ppm" 4 32)" "0 0 255"
        has "and keeps the depth of the pass before" "$(pixel "$d/s.ppm" 24 32)" "0 0 255"
        has "which hides only what is behind it" "$(pixel "$d/s.ppm" 48 32)" "0 255 0"
        has "GPU_DEPTH_EQUAL draws where the depth is its own" "$(pixel "$d/s.ppm" 40 32)" "255 255 0"
        has "what cannot be forgotten or begun over is an Error" "$out" "refused = 3"
        has "forgetting the depth raises none" "$("$CB" errors "$d")" "no uncaught Errors"
    else
        echo "    (no GPU: gpu_begin_over checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog gpu3)
mkdir -p "$d/changeable/assets"
cat > "$d/changeable/assets/flat.wgsl" <<'X'
@vertex fn vs_main(@location(0) p: vec3f) -> @builtin(position) vec4f { return vec4f(p, 1.0); }
@fragment fn fs_main() -> @location(0) vec4f { return vec4f(1.0, 1.0, 1.0, 1.0); }
X
cat > "$d/changeable/assets/show.wgsl" <<'X'
@group(0) @binding(0) var t: texture_2d<f32>;
@group(0) @binding(1) var s: sampler;
struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.uv = uv; return o; }
@fragment fn fs_main(v: V) -> @location(0) vec4f { return textureSample(t, s, v.uv); }
X
cat > "$d/changeable/assets/sky.wgsl" <<'X'
@group(0) @binding(0) var sky: texture_cube<f32>;
@group(0) @binding(1) var s: sampler;
struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.uv = uv; return o; }
@fragment fn fs_main(v: V) -> @location(0) vec4f {
    var dir = vec3f(1.0, 0.0, 0.0);
    if (v.uv.x > 0.5) { dir = vec3f(0.0, -1.0, 0.0); }
    return textureSample(sky, s, dir);
}
X
cat > "$d/changeable/main.cbang" <<'X'
int ready; int refused; int frames;
int pFlat; int pFlatDepth; int tri; int pSky; int bSky; int sky; int quads; int pShow; int bShow; int soft; int softDepth; int thin; int ground; int pBias;
byte msg[400]; byte src[3000];

int shader(const byte[] name) {
    fill(src, 0);
    int n = try asset_read(name, src);
    return try gpu_shader(src);
}

void setup() {
    try gpu_resize(64, 64);
    int oFlat[] = { GPU_ATTRS, 3 };
    pFlat = try gpu_pipeline_with(try shader("flat.wgsl"), oFlat);
    int oDepth[] = { GPU_ATTRS, 3, GPU_DEPTH_TEST, GPU_DEPTH_LESS };
    pFlatDepth = try gpu_pipeline_with(try shader("flat.wgsl"), oDepth);
    int oBias[] = { GPU_ATTRS, 3, GPU_DEPTH_TEST, GPU_DEPTH_LESS, GPU_DEPTH_BIAS, 2, GPU_TARGETS, GPU_NONE };
    pBias = try gpu_pipeline_with(try shader("flat.wgsl"), oBias);
    // a triangle with a slanted edge, in the top half of the screen
    tri = try gpu_buffer(36, GPU_VERTEX);
    float t[] = { -0.9, 0.1, 0.5,   0.9, 0.3, 0.5,   -0.2, 0.95, 0.5 };
    try gpu_write_floats(tri, 0, t);

    // a cube texture with a different colour on each face
    sky = try gpu_texture_with(2, 2, GPU_RGBA8, GPU_CUBE + GPU_LINEAR + GPU_MIPS);
    int colours[] = { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF, 0xFFFF00FF };
    for (int f = 0; f < 6; f++) {
        int face[4];
        fill(face, try colours[f]);
        try gpu_texture_write_layer(sky, f, face);
    }
    int oUv[] = { GPU_ATTRS, 2, 2 };
    pSky = try gpu_pipeline_with(try shader("sky.wgsl"), oUv);
    int rSky[] = { sky };
    bSky = try gpu_bind(pSky, rSky);
    // two quads: bottom left and bottom right quarters
    quads = try gpu_buffer(192, GPU_VERTEX);
    float q[] = { -1.0, 0.0, 0.0, 0.0,   0.0, 0.0, 1.0, 0.0,   -1.0, -1.0, 0.0, 1.0,   0.0, 0.0, 1.0, 0.0,   0.0, -1.0, 1.0, 1.0,   -1.0, -1.0, 0.0, 1.0,
                  0.0, 0.0, 0.0, 0.0,    1.0, 0.0, 1.0, 0.0,   0.0, -1.0, 0.0, 1.0,    1.0, 0.0, 1.0, 0.0,   1.0, -1.0, 1.0, 1.0,   0.0, -1.0, 0.0, 1.0 };
    try gpu_write_floats(quads, 0, q);

    // a small antialiased texture with its own antialiased depth, drawn into and then shown
    soft = try gpu_texture_with(16, 16, GPU_RGBA8, GPU_ANTIALIAS);
    softDepth = try gpu_texture_with(16, 16, GPU_DEPTH, GPU_ANTIALIAS);
    pShow = try gpu_pipeline_with(try shader("show.wgsl"), oUv);
    int rShow[] = { soft };
    bShow = try gpu_bind(pShow, rShow);
    thin = try gpu_texture_array(256, 1, 4, GPU_MIPS);
    ground = try gpu_texture_with(8, 8, GPU_RGBA8, GPU_ANISOTROPIC + GPU_MIPS + GPU_REPEAT);
    ready = 1;
}

void misuse() {
    int face[4];
    gpu_texture_write_layer(sky, 6, face) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_texture_write(sky, face) catch (e) { if (e == BadHandle) { refused += 1; } }
    int a = gpu_texture_with(4, 2, GPU_RGBA8, GPU_CUBE) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_begin(sky, 0) catch (e) { if (e == BadHandle) { refused += 1; } }
    int plain = try gpu_texture_with(16, 16, GPU_DEPTH, 0);
    gpu_begin_depth(soft, plain, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int r[] = { softDepth };
    int b = gpu_bind(pShow, r) catch (e) { if (e == BadHandle) { refused += 1; } }
    int o[] = { GPU_DEPTH_BIAS, 5000 };
    int p = gpu_pipeline_with(pFlat, o) catch (e) { if (e == BadHandle) { refused += 1; } }       // not a shader
}

void draw() {
    if (frames == 3) { try gpu_free(thin); try gpu_antialias(true); }
    try gpu_begin_depth(soft, softDepth, 0xFF000000);
    try gpu_draw(pFlatDepth, 0, tri, 0, 3);
    try gpu_end();

    try gpu_begin_depth(GPU_SCREEN, GPU_SCREEN_DEPTH, 0x000000);
    try gpu_draw(pFlat, 0, tri, 0, 3);              // no depth test, in a pass with depth, antialiased or not
    try gpu_draw(pSky, bSky, quads, 0, 6);
    try gpu_end();
    try gpu_resume(GPU_SCREEN);
    try gpu_draw(pShow, bShow, quads, 6, 6);
    try gpu_end();
    frames += 1;
}

void init() {
    if (!gpu_ok()) { return; }
    setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); }
    if (ready == 1) { misuse() catch (e) { gpu_message(msg); print("misuse stopped at:", e, msg); } }
}
void tick() {
    if (ready == 0) { return; }
    draw() catch (e) { gpu_message(msg); print("draw failed:", e, msg); fail e; }
}
X
cat > "$d/greys.sh" <<'X'
# greys FILE Y0 Y1: how many pixels in rows Y0..Y1-1 are neither black nor white
dims=$(sed -n 2p "$1"); w=${dims% *}; head=$((3 + ${#dims} + 1 + 4))
od -An -v -tu1 -j $((head + $2 * w * 3)) -N $((($3 - $2) * w * 3)) "$1" | tr -s ' \n' '\n\n' | grep -v '^$' | awk 'NR % 3 == 1 { if ($1 > 0 && $1 < 255) n++ } END { print n + 0 }'
X
start "$d" && {
    "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        # 5 colour and 4 depth samples plus plain depth at 16x16, 228 bytes of buffers,
        # 120 of cube and 340 of ground. The thin array adds 4 layers of 511 RGBA texels.
        has "GPU budget counts all mip levels in a narrow array" "$("$CB" gpu "$d")" "objects, 18 KB"
        "$CB" shot "$d" "$d/hard.ppm" >/dev/null
        "$CB" step "$d" 4 >/dev/null
        has "GPU budget releases the array and counts only four depth samples" "$("$CB" gpu "$d")" "objects, 10 KB"
        "$CB" shot "$d" "$d/soft.ppm" >/dev/null
        out=$("$CB" dump "$d")
        has "misuse of cube and antialiased textures is an Error" "$out" "refused = 7"
        has "every frame was drawn, before and after antialiasing was switched on" "$out" "frames = 6"
        has "no Error reached the top of tick" "$("$CB" errors "$d")" "no uncaught Errors"
        has "without antialiasing a slanted edge has no in-between pixels" "$(sh "$d/greys.sh" "$d/hard.ppm" 0 30)" "^0$"
        [ "$(sh "$d/greys.sh" "$d/soft.ppm" 0 30)" -gt 20 ] && ok || bad "with antialiasing it has many" "$(sh "$d/greys.sh" "$d/soft.ppm" 0 30)"
        has "the inside of the triangle is untouched" "$(pixel "$d/soft.ppm" 30 12)" "255 255 255"
        has "a cube texture: the +x face" "$(pixel "$d/soft.ppm" 8 48)" "255 0 0"
        has "a cube texture: the -y face" "$(pixel "$d/soft.ppm" 24 48)" "255 255 0"
        has "an antialiased texture was drawn into and shown" "$(pixel "$d/soft.ppm" 46 41)" "255 255 255"
        [ "$(sh "$d/greys.sh" "$d/soft.ppm" 32 64)" -gt 10 ] && ok || bad "and its edges are smoothed" "$(sh "$d/greys.sh" "$d/soft.ppm" 32 64)"
    else
        echo "    (no GPU: antialiasing and cube checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog gpusharp)
cat > "$d/changeable/main.cbang" <<'X'
int ready; int pipe; int bind; int quad;
byte msg[400];

// neighbouring pixels read places far apart in the texture, as grass does
void setup() {
    try gpu_resize(64, 64);
    int o[] = { GPU_ATTRS, 2 };
    pipe = try gpu_pipeline_with(try gpu_shader("@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler; @vertex fn vs_main(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); } @fragment fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec4f { let q = vec2i(p.xy) & vec2i(1); return textureSampleLevel(t, s, vec2f(f32(q.x * 27 - q.y * 25), f32(q.x * 25 + q.y * 27)), 0.0); }"), o);
    quad = try gpu_buffer(24, GPU_VERTEX);
    float corners[] = { -1.0, -1.0, 3.0, -1.0, -1.0, 3.0 };
    try gpu_write_floats(quad, 0, corners);
    int t = try gpu_texture_with(128, 128, GPU_RGBA8, GPU_ANISOTROPIC + GPU_LINEAR + GPU_MIPS + GPU_REPEAT);
    int white[16384];
    fill(white, 0xFFFFFFFF);
    try gpu_texture_write(t, white);
    int r[] = { t };
    bind = try gpu_bind(pipe, r);
    ready = 1;
}

void init() {
    if (!gpu_ok()) { return; }
    setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); }
}

void tick() {
    if (ready == 0) { return; }
    try gpu_begin(GPU_SCREEN, 0xFF000000);
    try gpu_draw(pipe, bind, quad, 0, 3);
    try gpu_end();
}
X
start "$d" && {
    pid=$!
    if "$CB" dump "$d" | grep -q "ready = 1"; then
        "$CB" step "$d" 1 >/dev/null
        ( sleep 15; kill -9 $pid ) >/dev/null 2>&1 & guard=$!
        "$CB" shot "$d" "$d/sharp.ppm" >/dev/null 2>&1
        has "a picture with a sharp texture is done in time, in software too" "$(pixel "$d/sharp.ppm" 30 30 2>/dev/null)" "255 255 255"
        kill $guard 2>/dev/null
    else
        echo "    (no GPU: sharp texture check skipped)"
    fi
    "$CB" quit "$d" >/dev/null 2>&1
}

d=$(mkprog gpu4)
cat > "$d/changeable/main.cbang" <<'X'
int ready; int refused; int frames; int rate; int many; int gone;
int pA; int quad; int inst; int quad4; int idx; int pB; int bB; int instB; int layers; int pC; int instC;
byte msg[400];

void setup() {
    try gpu_resize(64, 64);
    rate = tick_rate();
    int oA[] = { GPU_ATTRS, 2, GPU_INSTANCE_ATTRS, 2, 3 };
    pA = try gpu_pipeline_with(try gpu_shader("struct V { @builtin(position) pos: vec4f, @location(0) col: vec3f }; @vertex fn vs_main(@location(0) p: vec2f, @location(1) off: vec2f, @location(2) col: vec3f) -> V { var o: V; o.pos = vec4f(p + off, 0.0, 1.0); o.col = col; return o; } @fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.col, 1.0); }"), oA);
    // the top-left cell of a 4x4 grid, as six corners, and as four corners after four unused ones
    float q[] = { -1.0, 1.0,  -0.5, 1.0,  -1.0, 0.5,   -0.5, 1.0,  -0.5, 0.5,  -1.0, 0.5 };
    quad = try gpu_buffer(48, GPU_VERTEX);
    try gpu_write_floats(quad, 0, q);
    float q4[] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0,   -1.0, 1.0,  -0.5, 1.0,  -1.0, 0.5,  -0.5, 0.5 };
    quad4 = try gpu_buffer(64, GPU_VERTEX);
    try gpu_write_floats(quad4, 0, q4);
    int order[] = { 0, 1, 2, 2, 1, 3 };
    idx = try gpu_buffer(24, GPU_INDEX);
    try gpu_write_ints(idx, 0, order);
    // where each copy goes, and its colour
    float where[] = { 0.0, 0.0, 1.0, 0.0, 0.0,   0.5, 0.0, 0.0, 1.0, 0.0,   1.0, 0.0, 0.0, 0.0, 1.0,   1.5, 0.0, 1.0, 1.0, 1.0,
                      0.0, -0.5, 1.0, 1.0, 0.0,  0.5, -0.5, 0.0, 1.0, 1.0 };
    inst = try gpu_buffer(120, GPU_VERTEX);
    try gpu_write_floats(inst, 0, where);

    // an array texture: three small pictures, chosen per copy
    layers = try gpu_texture_array(2, 2, 3, GPU_MIPS);
    int colours[] = { 0xFFFF00FF, 0xFF00FF00, 0xFF808080 };
    for (int k = 0; k < 3; k++) {
        int px[4];
        fill(px, try colours[k]);
        try gpu_texture_write_layer(layers, k, px);
    }
    int oB[] = { GPU_ATTRS, 2, GPU_INSTANCE_ATTRS, 2, 1 };
    pB = try gpu_pipeline_with(try gpu_shader("@group(0) @binding(0) var t: texture_2d_array<f32>; @group(0) @binding(1) var s: sampler; struct V { @builtin(position) pos: vec4f, @location(0) layer: f32 }; @vertex fn vs_main(@location(0) p: vec2f, @location(1) off: vec2f, @location(2) layer: f32) -> V { var o: V; o.pos = vec4f(p + off, 0.0, 1.0); o.layer = layer; return o; } @fragment fn fs_main(v: V) -> @location(0) vec4f { return textureSample(t, s, vec2f(0.5, 0.5), i32(v.layer)); }"), oB);
    int rB[] = { layers };
    bB = try gpu_bind(pB, rB);
    float whereB[] = { 0.0, -1.0, 2.0,   0.5, -1.0, 0.0 };
    instB = try gpu_buffer(24, GPU_VERTEX);
    try gpu_write_floats(instB, 0, whereB);

    // per-instance attributes only: the corners come from the vertex index, and no vertex buffer is given
    int oC[] = { GPU_INSTANCE_ATTRS, 2, 3 };
    pC = try gpu_pipeline_with(try gpu_shader("struct V { @builtin(position) pos: vec4f, @location(0) col: vec3f }; @vertex fn vs_main(@builtin(vertex_index) i: u32, @location(0) off: vec2f, @location(1) col: vec3f) -> V { var c = array<vec2f, 6>(vec2f(-1.0, 1.0), vec2f(-0.5, 1.0), vec2f(-1.0, 0.5), vec2f(-0.5, 1.0), vec2f(-0.5, 0.5), vec2f(-1.0, 0.5)); var o: V; o.pos = vec4f(c[i] + off, 0.0, 1.0); o.col = col; return o; } @fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(v.col, 1.0); }"), oC);
    float whereC[] = { 1.0, -1.0, 0.0, 1.0, 0.0 };
    instC = try gpu_buffer(20, GPU_VERTEX);
    try gpu_write_floats(instC, 0, whereC);

    // far more GPU objects than a small table would hold
    for (int i = 0; i < 9000; i++) {
        int b = try gpu_buffer(4, GPU_VERTEX);
        many += 1;
        if (i % 2 == 0) { try gpu_free(b); }
    }

    try file_write("scrap.txt", "x", 1);
    try file_remove("scrap.txt");
    int n = file_size("scrap.txt") catch (e) { if (e == NotFound) { gone += 1; } }
    file_remove("scrap.txt") catch (e) { if (e == NotFound) { gone += 1; } }
    ready = 1;
}

void misuse() {
    int px[4];
    gpu_texture_write_layer(layers, 3, px) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int a = gpu_texture_array(2, 2, 0, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int b = gpu_texture_array(2, 2, 100000, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_begin(layers, 0) catch (e) { if (e == BadHandle) { refused += 1; } }
    try gpu_begin(GPU_SCREEN, 0);
    gpu_draw_from(pA, 0, quad, inst, 0, 6, 6, 1) catch (e) { if (e == OutOfBounds) { refused += 1; } }      // there is no seventh record
    gpu_draw_from(pA, 0, quad, inst, 0, 6, -1, 1) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int list[] = { 0, 6, 0, 1,  0, 6, 5, 2 };
    gpu_draw_list(pA, 0, quad, inst, list, 3) catch (e) { if (e == OutOfBounds) { refused += 1; } }         // the list holds two
    gpu_draw_list(pA, 0, quad, inst, list, 2) catch (e) { if (e == OutOfBounds) { refused += 1; } }         // its second reads past the end
    gpu_draw_indexed_from(pA, 0, quad4, inst, idx, 0, 6, 9, 0, 1) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    try gpu_end();
}

void draw() {
    try gpu_begin(GPU_SCREEN, 0x101010);
    try gpu_draw_from(pA, 0, quad, inst, 0, 6, 1, 1);
    int list[] = { 0, 6, 0, 1,   0, 6, 2, 2 };
    try gpu_draw_list(pA, 0, quad, inst, list, 2);
    try gpu_draw_indexed_from(pA, 0, quad4, inst, idx, 0, 6, 4, 4, 1);
    int ilist[] = { 0, 6, 4, 5, 1 };
    try gpu_draw_indexed_list(pA, 0, quad4, inst, idx, ilist, 1);
    try gpu_draw_instanced(pB, bB, quad, instB, 0, 6, 2);
    int clist[] = { 0, 6, 0, 1 };
    try gpu_draw_list(pC, 0, 0, instC, clist, 1);
    try gpu_end();
    frames += 1;
}

void init() {
    if (!gpu_ok()) { return; }
    setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); }
    if (ready == 1) { misuse() catch (e) { gpu_message(msg); print("misuse stopped at:", e, msg); } }
}
void tick() {
    if (ready == 0) { return; }
    draw() catch (e) { gpu_message(msg); print("draw failed:", e, msg); fail e; }
}
X
start "$d" && {
    "$CB" step "$d" 3 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "the tick rate is known to the program" "$out" "rate = 60"
        has "a data file can be removed" "$out" "gone = 2"
        has "nine thousand GPU objects can be made" "$out" "many = 9000"
        has "misuse of the list draws and array textures is an Error" "$out" "refused = 9"
        has "no Error reached the top of tick" "$("$CB" errors "$d")" "no uncaught Errors"
        "$CB" shot "$d" "$d/s.ppm" >/dev/null
        has "a draw picks its instance record" "$(pixel "$d/s.ppm" 24 8)" "0 255 0"
        has "a list of draws: the first" "$(pixel "$d/s.ppm" 8 8)" "255 0 0"
        has "a list of draws: the second, two copies" "$(pixel "$d/s.ppm" 40 8) $(pixel "$d/s.ppm" 56 8)" "0 0 255 *255 255 255"
        has "an indexed draw from a base vertex" "$(pixel "$d/s.ppm" 8 24)" "255 255 0"
        has "a list of indexed draws" "$(pixel "$d/s.ppm" 24 24)" "0 255 255"
        has "nothing else was drawn" "$(pixel "$d/s.ppm" 40 24)" "16 16 16"
        has "an array texture: layer 2" "$(pixel "$d/s.ppm" 8 40)" "128 128 128"
        has "an array texture: layer 0" "$(pixel "$d/s.ppm" 24 40)" "255 0 255"
        has "a pipeline with per-instance attributes only, and no vertex buffer" "$(pixel "$d/s.ppm" 40 40)" "0 255 0"
    else
        echo "    (no GPU: list draw and array texture checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog gpu5)
cat > "$d/changeable/main.cbang" <<'X'
int ready; int refused; int frames;
int pipe; int quad; int inst; int vol; int grey; int light; int bVol; int bGrey; int bLight;
byte msg[400];

void setup() {
    try gpu_resize(64, 64);
    int o[] = { GPU_ATTRS, 2, GPU_INSTANCE_ATTRS, 2, 1 };
    pipe = try gpu_pipeline_with(try gpu_shader("@group(0) @binding(0) var t: texture_3d<f32>; @group(0) @binding(1) var s: sampler; struct V { @builtin(position) pos: vec4f, @location(0) w: f32 }; @vertex fn vs_main(@location(0) p: vec2f, @location(1) off: vec2f, @location(2) w: f32) -> V { var o: V; o.pos = vec4f(p + off, 0.0, 1.0); o.w = w; return o; } @fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(textureSample(t, s, vec3f(0.5, 0.5, v.w)).rgb, 1.0); }"), o);
    float q[] = { -1.0, 1.0,  -0.5, 1.0,  -1.0, 0.5,   -0.5, 1.0,  -0.5, 0.5,  -1.0, 0.5 };
    quad = try gpu_buffer(48, GPU_VERTEX);
    try gpu_write_floats(quad, 0, q);
    // where each square goes, and how deep into the block it looks
    float where[] = { 0.0, 0.0, 0.25,   0.5, 0.0, 0.75,   1.0, 0.0, 0.5,   0.0, -0.5, 0.625,   0.5, -0.5, 0.25 };
    inst = try gpu_buffer(60, GPU_VERTEX);
    try gpu_write_floats(inst, 0, where);

    // two slices, red in front of blue, blended between
    vol = try gpu_texture_3d(2, 2, 2, GPU_RGBA8, GPU_LINEAR);
    int red[] = { 0xFFFF0000, 0xFFFF0000, 0xFFFF0000, 0xFFFF0000 };
    int blue[] = { 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF };
    try gpu_texture_write_layer(vol, 0, red);
    try gpu_texture_write_layer(vol, 1, blue);
    int rVol[] = { vol };
    bVol = try gpu_bind(pipe, rVol);

    // one byte per pixel, four deep, filled whole
    grey = try gpu_texture_3d(1, 1, 4, GPU_R8, 0);
    byte steps[] = { 0, 85, 170, 255 };
    try gpu_texture_write_bytes(grey, steps);
    int rGrey[] = { grey };
    bGrey = try gpu_bind(pipe, rGrey);

    // floats, two deep
    light = try gpu_texture_3d(1, 1, 2, GPU_RGBA16F, GPU_LINEAR);
    float values[] = { 0.5, 1.0, 0.0, 1.0,   0.0, 0.0, 1.0, 1.0 };
    try gpu_texture_write_floats(light, values);
    int rLight[] = { light };
    bLight = try gpu_bind(pipe, rLight);
    ready = 1;
}

void misuse() {
    int px[4];
    int a = gpu_texture_3d(2, 2, 0, GPU_RGBA8, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int b = gpu_texture_3d(2, 2, 2, GPU_DEPTH, 0) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_texture_write_layer(vol, 2, px) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    gpu_texture_write(vol, px) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_begin(vol, 0) catch (e) { if (e == BadHandle) { refused += 1; } }
    byte few[] = { 1, 2, 3 };
    gpu_texture_write_bytes(grey, few) catch (e) { if (e == OutOfBounds) { refused += 1; } }
}

void draw() {
    try gpu_begin(GPU_SCREEN, 0x101010);
    try gpu_draw_instanced(pipe, bVol, quad, inst, 0, 6, 3);
    try gpu_draw_from(pipe, bGrey, quad, inst, 0, 6, 3, 1);
    try gpu_draw_from(pipe, bLight, quad, inst, 0, 6, 4, 1);
    try gpu_end();
    frames += 1;
}

void init() {
    if (!gpu_ok()) { return; }
    setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); }
    if (ready == 1) { misuse() catch (e) { gpu_message(msg); print("misuse stopped at:", e, msg); } }
}
void tick() {
    if (ready == 0) { return; }
    draw() catch (e) { gpu_message(msg); print("draw failed:", e, msg); fail e; }
}
X
start "$d" && {
    "$CB" step "$d" 2 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "misuse of 3D textures is an Error" "$out" "refused = 6"
        has "no Error reached the top of tick" "$("$CB" errors "$d")" "no uncaught Errors"
        "$CB" shot "$d" "$d/s.ppm" >/dev/null
        has "a 3D texture: the front slice" "$(pixel "$d/s.ppm" 8 8)" "255 0 0"
        has "a 3D texture: the back slice" "$(pixel "$d/s.ppm" 24 8)" "0 0 255"
        # Halfway gives 127.5 in each channel. Vulkan drivers round either way.
        has "a 3D texture: blended between slices" "$(pixel "$d/s.ppm" 40 8)" "12[78] 0 12[78]"
        has "a 3D texture of bytes, filled whole" "$(pixel "$d/s.ppm" 8 24)" "170 0 0"
        has "a 3D texture of floats" "$(pixel "$d/s.ppm" 24 24)" "^12[78] 255 0$"
    else
        echo "    (no GPU: 3D texture checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog stale)
cat > "$d/changeable/main.cbang" <<'X'
// a binding set outliving what it was made from: every use must be an Error, never a crash
int ready; int mode; int refused; int frames; int after; int reused;
int pTex; int pUni; int pComp; int verts; int tex; int uni; int store; int bTex; int bUni; int bComp;
byte msg[300];

void setup() {
    try gpu_resize(32, 32);
    int o[] = { GPU_ATTRS, 2 };
    pTex = try gpu_pipeline_with(try gpu_shader("@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler; @vertex fn vs_main(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); } @fragment fn fs_main() -> @location(0) vec4f { return textureSample(t, s, vec2f(0.5, 0.5)); }"), o);
    pUni = try gpu_pipeline_with(try gpu_shader("struct U { c: vec4f }; @group(0) @binding(0) var<uniform> u: U; @vertex fn vs_main(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); } @fragment fn fs_main() -> @location(0) vec4f { return u.c; }"), o);
    pComp = try gpu_compute(try gpu_shader("@group(0) @binding(0) var<storage, read_write> d: array<f32>; @compute @workgroup_size(1) fn cs_main() { d[0] = 1.0; }"));
    float tri[] = { -1.0, -1.0,  3.0, -1.0,  -1.0, 3.0 };
    verts = try gpu_buffer(24, GPU_VERTEX);
    try gpu_write_floats(verts, 0, tri);
    tex = try gpu_texture_with(2, 2, GPU_RGBA8, 0);
    int px[] = { 0xFF00FF00, 0xFF00FF00, 0xFF00FF00, 0xFF00FF00 };
    try gpu_texture_write(tex, px);
    uni = try gpu_buffer(16, GPU_UNIFORM);
    float c[] = { 1.0, 0.0, 0.0, 1.0 };
    try gpu_write_floats(uni, 0, c);
    store = try gpu_buffer(16, GPU_STORAGE);
    int rT[] = { tex };
    bTex = try gpu_bind(pTex, rT);
    int rU[] = { uni };
    bUni = try gpu_bind(pUni, rU);
    int rS[] = { store };
    bComp = try gpu_bind(pComp, rS);
    ready = 1;
}

void tick() {
    if (!gpu_ok()) { return; }
    if (ready == 0) { setup() catch (e) { gpu_message(msg); print("setup failed:", e, msg); ready = -1; } }
    if (ready != 1) { return; }
    if (frames == 2) {
        // free what the three sets were made from, and keep using the sets
        try gpu_free(tex);
        try gpu_free(uni);
        try gpu_free(store);
        // new objects may land in the freed slots: the old sets must not pick them up
        tex = try gpu_texture_with(2, 2, GPU_RGBA8, 0);
        uni = try gpu_buffer(16, GPU_UNIFORM);
        mode = 1;
    }
    gpu_run(pComp, bComp, 1, 1, 1) catch (e) { if (e == BadHandle) { refused += 1; gpu_message(msg); } }
    try gpu_begin(GPU_SCREEN, 0x000000);
    gpu_draw(pTex, bTex, verts, 0, 3) catch (e) { if (e == BadHandle) { refused += 1; } }
    gpu_draw(pUni, bUni, verts, 0, 3) catch (e) { if (e == BadHandle) { refused += 1; } }
    try gpu_end();
    frames += 1;
    if (mode == 1) { after += 1; }
    if (after == 2 && reused == 0) {
        // made again, the sets work again
        int rT[] = { tex };
        gpu_free(bTex) catch { }
        bTex = try gpu_bind(pTex, rT);
        int px[] = { 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF };
        try gpu_texture_write(tex, px);
        reused = 1;
    }
}
void init() { }
X
start "$d" && {
    "$CB" step "$d" 4 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "a binding set whose texture or buffer was freed is an Error on every use" "$out" "refused = 6"
        has "and says what to do" "$out" 'msg = "this binding set holds a buffer or texture that has been freed'
        "$CB" shot "$d" "$d/b.ppm" >/dev/null
        has "nothing was drawn with the stale sets" "$(pixel "$d/b.ppm" 16 16)" "0 0 0"
        "$CB" step "$d" 3 >/dev/null
        "$CB" shot "$d" "$d/c.ppm" >/dev/null
        has "a set made again draws again" "$(pixel "$d/c.ppm" 16 16)" "0 0 255"
        has "the game is still running" "$("$CB" status "$d")" "tick=7"
    else
        echo "    (no GPU: stale binding set checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}
# the same program with the check switched off: the freed objects are kept alive
# under the sets that hold them, so drawing with them is stale, not fatal
rm -rf "$d/binary"
CBANG_TEST_STALE_SETS=1
export CBANG_TEST_STALE_SETS
start "$d" && {
    unset CBANG_TEST_STALE_SETS
    "$CB" step "$d" 6 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "unchecked, the stale sets are used" "$out" "refused = 0"
        has "and the process survives it" "$("$CB" status "$d")" "tick=6"
        has "with no Error either" "$("$CB" errors "$d")" "no uncaught Errors"
    fi
    "$CB" quit "$d" >/dev/null
}
unset CBANG_TEST_STALE_SETS

# a program that never clears after its first frame: each frame leans on the one before
d=$(mkprog paint)
cp tests/paint/changeable/main.cbang "$d/changeable/"
start "$d" && {
    "$CB" step "$d" 22 >/dev/null
    out=$("$CB" dump "$d")
    if echo "$out" | grep -q "ready = 1"; then
        has "stepping by hand, the GPU is never behind" "$out" "busy = 0"
        has "and was asked every tick" "$out" "asked = 22"
        "$CB" shot "$d" "$d/s.ppm" >/dev/null
        has "a frame that does not clear keeps what was painted: the first square" "$(pixel "$d/s.ppm" 8 8)" "51 255 0"
        has "the second" "$(pixel "$d/s.ppm" 24 8)" "64 255 255"
        # The red of square 14 is 0.9, or 229.5 in the captured bytes.
        case "$(pixel "$d/s.ppm" 40 56)" in
            "229 255 0"|"230 255 0") ok ;;
            *) bad "the next to last square" "$(pixel "$d/s.ppm" 40 56)" ;;
        esac
        has "the last square" "$(pixel "$d/s.ppm" 56 56)" "242 255 255"
    else
        echo "    (no GPU: painting checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog shaderswap)
mkdir -p "$d/changeable/assets"
SH='struct V { @builtin(position) pos: vec4f, @location(0) tint: f32 };
@vertex fn vs_main(@builtin(vertex_index) i: u32, @location(0) p: vec2f, @location(1) t: f32) -> V { var o: V; o.pos = vec4f(p, 0.0, 1.0); o.tint = t; return o; }
// a comment with @location(7) junk: u32 that must be ignored
@fragment fn fs_main(v: V) -> @location(0) vec4f { return vec4f(RED, v.tint, 0.0, 1.0); }'
printf '%s\n' "$SH" | sed 's/RED/1.0/' > "$d/changeable/assets/fill.wgsl"
cat > "$d/changeable/main.cbang" <<'X'
int pipe; int seen; int verts; int builds; int extraPipe; int extraSeen;
byte src[4096]; byte msg[300];
float tri[9];
int attrs[3];
int build(const byte[] name) {
    fill(src, 0);
    int n = asset_read(name, src) catch 0;
    if (n == 0) { return 0; }
    int s = gpu_shader(src) catch 0;
    if (s == 0) { return 0; }
    int p = gpu_pipeline(s, attrs, GPU_BLEND_ALPHA) catch 0;
    gpu_free(s) catch { }
    return p;
}
void init() {
    if (!gpu_ok()) { return; }
    attrs[0] = 2; attrs[1] = 1;
    tri[0] = -1.0; tri[1] = -1.0; tri[3] = 3.0; tri[4] = -1.0; tri[6] = -1.0; tri[7] = 3.0;
    verts = gpu_buffer(36, GPU_VERTEX) catch 0;
    gpu_write_floats(verts, 0, tri) catch { }
}
void tick() {
    if (verts == 0) { return; }
    if (asset_version("fill.wgsl") != seen) {
        seen = asset_version("fill.wgsl");
        int p = try build("fill.wgsl");
        if (p != 0) { pipe = p; builds += 1; }
    }
    if (asset_version("extra.wgsl") != extraSeen) {
        extraSeen = asset_version("extra.wgsl");
        extraPipe = try build("extra.wgsl");
    }
    gpu_begin(0, 0x000000) catch (e) { return; }
    try gpu_draw(extraPipe != 0 ? extraPipe : pipe, 0, verts, 0, 3);
    try gpu_end();
}
X
start "$d" && {
    "$CB" step "$d" 3 >/dev/null
    if "$CB" dump "$d" | grep -q "builds = 1"; then
        "$CB" shot "$d" "$d/a.ppm" >/dev/null
        has "shader from an asset draws" "$(pixel "$d/a.ppm" 400 300)" "255 0 0"
        # an edited shader file is compiled before the swap, off the tick
        printf '%s\n' "$SH" | sed 's/RED/0.0/' > "$d/changeable/assets/fill.wgsl"
        out=$("$CB" apply "$d" 2>&1)
        has "shader edit applies" "$out" "assets updated"
        "$CB" step "$d" 3 >/dev/null
        "$CB" shot "$d" "$d/b.ppm" >/dev/null
        has "the edited shader is in use" "$(pixel "$d/b.ppm" 400 300)" "0 0 0"
        has "it was compiled ahead of the swap" "$("$CB" gpu "$d")" "1 changed shader files were compiled ahead"
        # a shader file the program has never built: its vertex layout is read from the shader
        printf '%s\n' "$SH" | sed 's/RED/0.5/' > "$d/changeable/assets/extra.wgsl"
        out=$("$CB" apply "$d" 2>&1)
        "$CB" step "$d" 3 >/dev/null
        "$CB" shot "$d" "$d/c.ppm" >/dev/null
        has "a new shader file is in use" "$(pixel "$d/c.ppm" 400 300)" "^12[78] 0 0$"
        has "and was compiled ahead too" "$("$CB" gpu "$d")" "2 changed shader files were compiled ahead"
        # a shader that does not compile is not counted, and changes nothing
        echo "this is not a shader" > "$d/changeable/assets/fill.wgsl"
        "$CB" apply "$d" >/dev/null 2>&1
        "$CB" step "$d" 2 >/dev/null
        has "a broken shader file is not counted as compiled" "$("$CB" gpu "$d")" "2 changed shader files were compiled ahead"
        has "the game is unharmed by it" "$("$CB" errors "$d")" "no uncaught Errors"
    else
        echo "    (no GPU: shader swap checks skipped)"
    fi
    "$CB" quit "$d" >/dev/null
}

# A shader assembled from assets has no file whose hash is the program's
# source hash. The Metal loader should still match and transfer its pipeline.
if [ "$(uname -s)" = Darwin ]; then
    d=$(mkprog generatedshader)
    mkdir -p "$d/changeable/assets"
    printf '%s\n' '@compute @workgroup_size(1) fn main() {}' >"$d/changeable/assets/body"
    cat >"$d/changeable/main.cbang" <<'X'
int seen; int builds; int pipe;
byte source[512];
void build() {
    fill(source, 0);
    int n = try asset_read("body", source);
    try source[n] = 32;
    int s = try gpu_shader(source);
    int p = try gpu_compute(s);
    try gpu_free(s);
    gpu_free(pipe) catch {}
    pipe = p;
    builds += 1;
}
void cbang_prewarm() {
    builds = 999;
    if (asset_version("body") != 0) { try build(); }
}
void init() {}
void tick() {
    if (gpu_ok() && seen != asset_version("body")) {
        seen = asset_version("body");
        try build();
    }
}
X
    start "$d" && {
        "$CB" step "$d" 1 >/dev/null
        if "$CB" dump "$d" | grep -q "builds = 1"; then
            printf '%s\n' '@compute @workgroup_size(2) fn main() {}' >"$d/changeable/assets/body"
            has "generated shader applies" "$("$CB" apply "$d" --quick)" "assets updated"
            "$CB" step "$d" 1 >/dev/null
            has "prewarm uses private memory" "$("$CB" dump "$d")" "builds = 2"
            has "reuse generated pipeline" "$("$CB" gpu "$d")" "1 prepared pipelines reused"
            has "repeat shader apply" "$("$CB" apply "$d")" "nothing changed"
            has "only the initial pipeline compiled in a tick" "$("$CB" gpu "$d")" "pipelines *built 1 times"
        fi
        "$CB" quit "$d" >/dev/null
    }
fi

echo "== numbers, network, a program's own source"

d=$(mkprog numbers)
cat > "$d/changeable/main.cbang" <<'X'
float a; float b; float c2; int bits; float back; int gi; float gf; int gs; int bad;
byte buf[16];
void init() { }
void tick() {
    a = tan(0.5) + asin(0.5) + acos(0.5) + atan(1.0);
    b = pow(2.0, 10.0) + exp(0.0) + log(1.0) + log2(8.0) + fmod(7.5, 2.0);
    c2 = ceil(1.2) + round(2.6) + fmin(1.0, 2.0) + fmax(1.0, 2.0);
    bits = float_bits(1.0);
    back = bits_float(bits);
    try put_int(buf, 0, -123456);
    try put_float(buf, 4, 3.25);
    try put_short(buf, 8, 65535);
    gi = try get_int(buf, 0);
    gf = try get_float(buf, 4);
    gs = try get_short(buf, 8);
    put_int(buf, 13, 1) catch (e) { if (e == OutOfBounds) { bad += 1; } }
    int z = get_int(buf, -1) catch (e) { if (e == OutOfBounds) { bad += 1; } }
}
X
start "$d" && {
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "tan, asin, acos, atan" "$out" "a = 2.9025"
    has "pow, exp, log, log2, fmod" "$out" "b = 1029.5"
    has "ceil, round, fmin, fmax" "$out" "c2 = 8.0"
    has "a float's bits" "$out" "bits = 1065353216"
    has "and back" "$out" "back = 1.0"
    has "an int through bytes" "$out" "gi = -123456"
    has "a float through bytes" "$out" "gf = 3.25"
    has "16 bits through bytes" "$out" "gs = 65535"
    has "packing outside the array is an Error" "$out" "bad = 2"
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog net)
cat > "$d/changeable/main.cbang" <<'X'
int a; int b; int addrB; int got; float gotf; int from; int back; int phase;
int lis; int cli; int srv; int tgot; int state; int closedSeen; int port; int tport;
int busySeen; int notFound; int refused; int empty; int same;
byte txt[64]; byte pkt[32]; byte inb[32];

void misuse() {
    int s = try udp_open(0);
    int n = try udp_recv(s, inb);
    if (n == -1) { empty = 1; }
    udp_send(s, 12345, pkt, 4) catch (e) { if (e == BadHandle) { refused += 1; } }
    udp_send(s, addrB, pkt, 99) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    int p = udp_open(70000) catch (e) { if (e == OutOfBounds) { refused += 1; } }
    try net_close(s);
    udp_send(s, addrB, pkt, 4) catch (e) { if (e == BadHandle) { refused += 1; } }
    net_close(s) catch (e) { if (e == BadHandle) { refused += 1; } }
    int q = tcp_accept(a) catch (e) { if (e == BadHandle) { refused += 1; } }      // a UDP socket is not a listener
    if (tcp_state(777) == NET_CLOSED) { refused += 1; }
    int again = try net_resolve("127.0.0.1", port);
    if (again == addrB) { same = 1; }
}

void step() {
    if (phase == 0) {
        a = try udp_open(0);
        b = try udp_open(0);
        port = net_port(b);
        addrB = try net_resolve("127.0.0.1", port);
        try put_int(pkt, 0, 1234567);
        try put_float(pkt, 4, 2.5);
        try udp_send(a, addrB, pkt, 8);
        lis = try tcp_listen(0);
        tport = net_port(lis);
        int la = try net_resolve("localhost", tport);
        cli = try tcp_connect(la);
        try misuse();
        phase = 1;
    } else if (phase == 1) {
        int n = try udp_recv(b, inb);
        if (n == 8) {
            got = try get_int(inb, 0);
            gotf = try get_float(inb, 4);
            from = udp_from(b);
            net_address(from, txt);
            try put_int(inb, 0, got + 1);
            try udp_send(b, from, inb, 4);          // answer whoever sent it
            phase = 2;
        }
    } else if (phase == 2) {
        int n = try udp_recv(a, inb);
        if (n == 4) { back = try get_int(inb, 0); }
        if (srv == 0) { srv = try tcp_accept(lis); }
        if (srv != 0 && back != 0 && tcp_state(cli) == NET_OPEN) {
            int sent = try tcp_send(cli, "hello", 5);
            if (sent == 5) { phase = 3; }
        }
    } else if (phase == 3) {
        int n = try tcp_recv(srv, inb);
        if (n == 5) { tgot = inb[4]; try net_close(cli); phase = 4; }
    } else if (phase == 4) {
        int n = try tcp_recv(srv, inb);
        if (n == -1) {
            closedSeen = 1;
            state = tcp_state(srv);
            int w = tcp_send(srv, "x", 1) catch (e) { if (e == IoError) { refused += 1; } }
            phase = 5;
        }
    } else if (phase == 5) {
        // a name is looked up in the background: Busy until the answer is in
        int nowhere = net_resolve("no-such-host.invalid", 80) catch (e) {
            if (e == Busy) { busySeen = 1; }
            if (e == NotFound) { phase = 6; }
        }
        if (nowhere != 0) { phase = 6; }        // some networks answer for every name
    }
}

void init() { }
void tick() { try step(); }
X
start "$d" && {
    i=0
    while [ $i -lt 100 ]; do
        "$CB" step "$d" 1 >/dev/null
        "$CB" dump "$d" | grep -q "phase = 6" && break
        sleep 0.1; i=$((i + 1))
    done
    out=$("$CB" dump "$d")
    has "a UDP packet arrives with its numbers intact" "$out" "got = 1234567"
    has "floats too" "$out" "gotf = 2.5"
    has "the sender's address is known, and can be answered" "$out" "back = 1234568"
    has "an address as text" "$out" 'txt = "127.0.0.1:'
    has "the same address is the same handle" "$out" "same = 1"
    has "nothing waiting is -1, not an Error" "$out" "empty = 1"
    has "a TCP connection carries bytes" "$out" "tgot = 111"
    has "the other end closing is seen" "$out" "closedSeen = 1"
    has "and the connection reads as closed" "$out" "state = 2"
    has "every misuse is an Error" "$out" "refused = 8"
    has "looking up a name does not hold up a tick" "$out" "busySeen = 1"
    has "the lookup finished" "$out" "phase = 6"
    has "no Error reached the top of tick" "$("$CB" errors "$d")" "no uncaught Errors"
    has "network report" "$("$CB" net "$d")" "2 UDP sockets, 1 listeners, 1 connections"
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog selfapply)
cat > "$d/changeable/main.cbang" <<'X'
int version; int asked; int state; int badState; int stage; int size; int missing; int said;
byte text[4000]; byte msg[400];

// writes a copy of this file in which `version = 1` reads `version = 2`, and applies it
void upgrade() {
    size = try source_size("main.cbang");
    int n = try source_read("main.cbang", text);
    for (int i = 0; i + 12 < n; i++) {
        if (try text[i] == 'n' && try text[i + 1] == ' ' && try text[i + 2] == '=' && try text[i + 3] == ' ' && try text[i + 4] == '1' && try text[i + 5] == ';') {
            try text[i + 4] = '2';
            break;
        }
    }
    try source_write("main.cbang", text, n);
    try source_apply();
}

void init() { }
void tick() {
    version = 1;
    if (stage == 0) {
        try source_write("broken.cbang", "this is not a program\n", 22);
        try source_apply();
        source_apply() catch (e) { if (e == Busy) { missing += 1; } }
        stage = 1;
    } else if (stage == 1 && source_state() != SOURCE_APPLYING) {
        badState = source_state();
        int m = source_message(msg);
        for (int i = 0; i + 5 <= m; i++) {
            if (try msg[i] == 'e' && try msg[i + 1] == 'r' && try msg[i + 2] == 'r' && try msg[i + 3] == 'o' && try msg[i + 4] == 'r') { said = 1; }
        }
        try source_remove("broken.cbang");
        source_remove("broken.cbang") catch (e) { if (e == NotFound) { missing += 1; } }
        try upgrade();
        stage = 2;
    } else if (stage == 2 && source_state() != SOURCE_APPLYING) {
        state = source_state();
        stage = 3;
    }
}
X
start "$d" && {
    i=0
    while [ $i -lt 150 ]; do
        "$CB" step "$d" 1 >/dev/null
        "$CB" dump "$d" | grep -q "stage = 3" && break
        sleep 0.1; i=$((i + 1))
    done
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "a program can read its own source" "$out" "size = 1"
    has "a broken file it wrote is refused, and it is told" "$out" "badState = 3"
    has "with the compiler's words" "$out" "said = 1"
    has "a second apply while one runs is Busy; a removed file is gone" "$out" "missing = 2"
    has "its own rewrite was applied" "$out" "state = 2"
    has "and it is now running the code it wrote" "$out" "version = 2"
    [ ! -f "$d/changeable/broken.cbang" ] && ok || bad "source_remove left the file"
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog localsock)
cat > "$d/changeable/main.cbang" <<'X'
int lis; int cli; int srv; int got; int phase; int refused; int envLen; int noEnv; int knocks; int own; int pid;
byte path[300]; byte deep[300]; byte inb[32]; byte val[32];
void run() {
    if (phase == 0) {
        envLen = env_read("CBANG_TEST_SOCK", path);
        noEnv = env_read("CBANG_TEST_NOT_SET", val);
        int none = local_connect(path) catch (e) { if (e == NotFound) { refused += 1; } }
        lis = try local_listen(path);
        int twice = local_listen(path) catch (e) { if (e == Busy) { refused += 1; } }
        cli = try local_connect(path);
        int deepLen = env_read("CBANG_TEST_DEEP", deep);
        own = try local_listen(deep);
        pid = process_id();
        int n = try tcp_send(cli, "local", 5);
        phase = 1;
    } else if (phase == 1) {
        // the check above for "is someone already listening" knocked once and left: skip callers that are gone
        if (srv == 0) { srv = try tcp_accept(lis); }
        if (srv != 0) {
            int n = try tcp_recv(srv, inb);
            if (n == 5) { got = inb[4]; phase = 2; }
            if (n < 0) { try net_close(srv); srv = 0; knocks += 1; }
        }
    }
}
void init() { }
void tick() { try run(); }
X
CBANG_TEST_SOCK="$T/l.sock"
CBANG_TEST_DEEP="$T/deep/er/own.sock"
export CBANG_TEST_SOCK CBANG_TEST_DEEP
start "$d" && {
    "$CB" step "$d" 8 >/dev/null
    out=$("$CB" dump "$d")
    has "an environment variable can be read" "$out" "envLen = ${#CBANG_TEST_SOCK}"
    has "one that is not set reads as empty" "$out" "noEnv = 0"
    has "a local socket carries bytes" "$out" "got = 108"
    has "nothing listening is NotFound; a path in use is Busy" "$out" "refused = 2"
    has "no Error reached the top of tick" "$("$CB" errors "$d")" "no uncaught Errors"
    has "directories a listener needs are made, for this user alone" "$(ls -ld "$T/deep/er")" "^drwx------"
    kill -0 "$(echo "$out" | sed -n 's/^ *pid = \([1-9]\)/\1/p' | grep . || echo none)" 2>/dev/null && ok || bad "process_id is the program's own" "$out"
    "$CB" quit "$d" >/dev/null
    i=0; while [ -d "$T/deep/er" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
    [ -d "$T/deep" ] && [ ! -d "$T/deep/er" ] && ok || bad "the listener's own directory goes with it" "$(ls -lR "$T/deep")"
}
unset CBANG_TEST_SOCK CBANG_TEST_DEEP

# a program directory copied from another kind of machine brings that machine's library with it
d=$(mkprog foreign)
printf 'int n;\nvoid init() { }\nvoid tick() { n += 1; }\n' > "$d/changeable/main.cbang"
"$CB" check "$d" >/dev/null 2>&1
for f in "$d"/binary/*.so; do printf 'not a library for this machine' > "$f"; done
for f in "$d"/binary/*.meta; do sed 's/^platform=.*/platform=Elsewhere-other/' "$f" > "$f.t" && mv "$f.t" "$f"; done
start "$d" && {
    "$CB" step "$d" 3 >/dev/null
    has "a library built for another machine is built again, not loaded" "$("$CB" dump "$d")" "n = 3"
    "$CB" quit "$d" >/dev/null
}

# a fresh start finds its library by the bytes of the source alone: any change is compiled again
d=$(mkprog cached)
cat > "$d/changeable/main.cbang" <<'X'
int n;
void init() { n = 1; }
void tick() { }
X
code() { "$CB" "$1" --headless --ticks 1 2>&1 | sed -n 's/.*(code \([0-9a-f]*\)).*/\1/p'; }
a=$(code "$d")
b=$(code "$d")
[ -n "$a" ] && [ "$a" = "$b" ] && ok || bad "a cached start runs the same code" "$a / $b"
sed -i.bak 's/n = 1/n = 2/' "$d/changeable/main.cbang"
c=$(code "$d")
[ -n "$c" ] && [ "$c" != "$a" ] && ok || bad "an edited source is compiled again, not served from the cache" "$a / $c"
mv "$d/changeable/main.cbang.bak" "$d/changeable/main.cbang"
echo 'void helper() { }' > "$d/changeable/more.cbang"
e=$(code "$d")
[ -n "$e" ] && [ "$e" != "$a" ] && ok || bad "a new source file is compiled again" "$a / $e"
rm "$d/changeable/more.cbang"
echo 'void init() { x = ; }' > "$d/changeable/broken.cbang"
out=$("$CB" "$d" --headless --ticks 1 2>&1)
has "a new broken file is reported, not skipped" "$out" "does not compile"
rm "$d/changeable/broken.cbang"
f=$(code "$d")
[ "$f" = "$a" ] && ok || bad "back to the first source, back to its library" "$a / $f"

# cbang build: what a fresh start loads, built ahead
d=$(mkprog build)
cat > "$d/changeable/main.cbang" <<'X'
int n;
void init() { n = 1; }
void tick() { }
X
out=$("$CB" build "$d" 2>&1)
has "cbang build builds" "$out" "^built (version [0-9a-f]*) in [0-9.]* s"
v=$(echo "$out" | sed -n 's/.*(version \([0-9a-f]*\)).*/\1/p')
out=$("$CB" build "$d" 2>&1)
has "cbang build again: already built" "$out" "already built (version $v)"
has "a start loads what cbang build made" "$("$CB" "$d" --headless --ticks 1 2>&1)" "(code $v)"
echo 'void init() { n = ; }' > "$d/changeable/main.cbang"
out=$("$CB" build "$d" 2>&1)
rc=$?
[ $rc -ne 0 ] && echo "$out" | grep -q "does not compile" && ok || bad "cbang build reports a program that does not compile" "$out"
ls "$d/binary" | grep -q '\.[0-9]*\.\(o\|err\|su\|h\)$\|\.u[0-9]*\.\|\.tmp' && bad "a failed build leaves no files of its own" "$(ls "$d/binary")" || ok

# a program's C is compiled in pieces at once, cut between source files; the
# pieces call into each other, share the enums' names, and keep parallel bodies
d=$(mkprog pieces)
cat > "$d/changeable/main.cbang" <<'X'
int total; int ticks;
Mood m;
void init() { m = ANGRY; }
void tick() {
    ticks += 1;
    fill() catch (e) { }
    total = try sum_to(10) + twice(ticks);
    if (ticks == 2) { print("pieces", total, m, try cells[63]); quit(); }
}
X
cat > "$d/changeable/a.cbang" <<'X'
enum Mood { CALM, ANGRY }
int twice(int x) { return x * 2; }
X
cat > "$d/changeable/b.cbang" <<'X'
int cells[64];
depth(50) int sum_to(int n) { if (n <= 0) { return 0; } return n + try sum_to(n - 1); }
void fill() { parallel for (int i = 0; i < 64; i++) { try cells[i] = i * 3; } }
X
printf '#!/bin/sh\ncase " $* " in *" -c "*) echo x >> "%s/compiles";; esac\nexec ${CBANG_CC_REAL:-cc} "$@"\n' "$d" > "$d/cc.sh"
chmod +x "$d/cc.sh"
out=$(CBANG_JOBS=4 CBANG_CC_REAL="${CBANG_CC:-cc}" CBANG_CC="$d/cc.sh" timeout 60 "$CB" "$d" --headless 2>&1)
has "a program compiled in pieces runs" "$out" "pieces 59 ANGRY 189"
n=$(wc -l < "$d/compiles" 2>/dev/null | tr -d ' ')
[ "${n:-0}" -ge 2 ] && ok || bad "CBANG_JOBS=4 compiles a three-file program in pieces" "compiler runs: ${n:-0}"
ls "$d/binary" | grep -q '\.u[0-9]*\.\|\.[0-9]*\.h$' && bad "the pieces are removed after the build" "$(ls "$d/binary")" || ok

# after a change that moves the memory layout, the fresh start's build is made in the background
d=$(mkprog bgbuild)
cat > "$d/changeable/main.cbang" <<'X'
int n;
void init() { n = 1; }
void tick() { }
X
start "$d" && {
    printf 'int n; int added = 5;\nvoid init() { n = 1; }\nvoid tick() { }\n' > "$d/changeable/main.cbang"
    out=$(env -u CBANG_NO_BACKGROUND_BUILD "$CB" apply "$d" --quick 2>&1)
    has "a layout change is applied" "$out" "^ok"
    has "and its fresh start is built in the background" "$out" "in the background"
    c=$(mkprog bgcopy)
    cp "$d/changeable/main.cbang" "$c/changeable/"
    v=$("$CB" build "$c" 2>&1 | sed -n 's/.*(version \([0-9a-f]*\)).*/\1/p')
    i=0; while [ $i -lt 300 ] && ! { [ -f "$d/binary/$v.so" ] && [ -f "$d/binary/$v.meta" ]; }; do sleep 0.1; i=$((i + 1)); done
    [ -n "$v" ] && [ -f "$d/binary/$v.meta" ] && ok || bad "the background build arrives" "$(ls "$d/binary")"
    has "a start after it compiles nothing" "$("$CB" build "$d" 2>&1)" "already built (version $v)"
    "$CB" quit "$d" >/dev/null
}

echo "== live swaps"

d=$(mkprog swap)
cat > "$d/changeable/main.cbang" <<'X'
enum Mood { CALM, ANGRY, ASLEEP }
struct Pet { int age; float weight = 2.5; Mood mood; Pet@ friend; }
int counter;
Pet@ first;
void init() {
    first = new Pet catch null;
    Pet@ second = new Pet catch null;
    first.friend = second catch { }
    first.mood = ANGRY catch { }
    second.mood = ASLEEP catch { }
    second.age = 7 catch { }
}
void tick() { counter += 1; }
X
start "$d" && {
    "$CB" step "$d" 3 >/dev/null

    # code only
    sed -i.bak 's/counter += 1;/counter += 10;/' "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" 2>&1)
    has "code-only swap" "$out" "memory untouched"
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "memory kept across code swap" "$out" "counter = 13"

    # a change that does not compile leaves the program alone
    cp "$d/changeable/main.cbang" "$d/good.cbang"
    echo "void broken() { oops }" >> "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" 2>&1)
    has "broken source is refused" "$out" "not applied"
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "program keeps running after a refused change" "$out" "counter = 23"
    cp "$d/good.cbang" "$d/changeable/main.cbang"

    # layout change: new field with a default, a removed field, a reordered enum, a new global
    cat > "$d/changeable/main.cbang" <<'X'
enum Mood { ASLEEP, HUNGRY, CALM, ANGRY }
struct Pet { Mood mood; int age; int legs = 4; Pet@ friend; }
int counter;
int bonus = 5;
Pet@ first;
void init() { }
void tick() { counter += 10; }
X
    out=$("$CB" apply "$d" 2>&1)
    has "layout change migrates" "$out" "memory migrated"
    out=$("$CB" dump "$d")
    has "globals survive" "$out" "counter = 23"
    has "new global gets its default" "$out" "bonus = 5"
    has "handle global survives" "$out" "first = Pet#0"
    has "enum values follow their names" "$out" "#0: mood = ANGRY, age = 0, legs = 4, friend = Pet#1"
    has "second object migrated" "$out" "#1: mood = ASLEEP, age = 7, legs = 4, friend = null"
    hasnt "removed field is gone" "$out" "weight"

    # type change without a migration is refused at compile time
    sed -i.bak 's/int age;/float age;/' "$d/changeable/main.cbang"
    out=$("$CB" apply "$d" 2>&1)
    has "type change needs a migration" "$out" "Pet.age changed type from int to float"

    # a migration that fails changes nothing
    cat > "$d/changeable/migrate.cbang" <<'X'
migrate Pet(old, new) {
    int zero = 0;
    new.age = (float)(try old.age / zero);
}
X
    out=$("$CB" apply "$d" 2>&1)
    has "failed migration is refused" "$out" "refused: migrate Pet returned Error DivByZero"
    out=$("$CB" dump "$d")
    has "memory untouched after failed migration" "$out" "#1: mood = ASLEEP, age = 7, legs = 4"

    # a migration that works
    cat > "$d/changeable/migrate.cbang" <<'X'
migrate Pet(old, new) {
    new.age = (float)old.age + 0.5;
}
X
    out=$("$CB" apply "$d" 2>&1)
    has "migration applies" "$out" "memory migrated"
    has "migration file is consumed" "$out" "migrate.cbang was used"
    out=$("$CB" dump "$d")
    has "migrated value" "$out" "#1: mood = ASLEEP, age = 7.5, legs = 4"
    [ -f "$d/changeable/migrate.cbang" ] && bad "migrate.cbang should have been moved" || ok

    # deleting a type drops its objects
    cat > "$d/changeable/main.cbang" <<'X'
int counter;
void init() { }
void tick() { counter += 1; }
X
    out=$("$CB" apply "$d" 2>&1)
    has "deleting a type migrates" "$out" "memory migrated"
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "runs after type deletion" "$out" "counter = 24"
    hasnt "deleted type is gone" "$out" "Pet"

    out=$("$CB" apply "$d" 2>&1)
    has "re-applying is a no-op" "$out" "nothing changed"

    # swapping must survive the build directory being wiped
    rm -rf "$d/binary"
    cat > "$d/changeable/main.cbang" <<'X'
int counter;
int extra = 3;
void init() { }
void tick() { counter += extra; }
X
    out=$("$CB" apply "$d" 2>&1)
    has "apply works after binary/ is deleted" "$out" "memory migrated"
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "runs after rebuilding binary/" "$out" "counter = 27"
    "$CB" quit "$d" >/dev/null
}

d=$(mkprog migstate)
cat > "$d/changeable/main.cbang" <<'X'
struct Vec { int x; int y; }
struct Ship { Vec pos; int fuel[3]; }
int points;
Ship flagship;
Ship fleet[2];
void init() {
    points = 7;
    flagship.pos.x = 3;
    flagship.fuel[2] = 9;
    fleet[1].pos.y = 5;
}
void tick() { }
X
start "$d" && {
    cat > "$d/changeable/main.cbang" <<'X'
struct Vec { float x; float y; float z = 1.5; }
struct Ship { Vec pos; int fuel[5]; }
int score;
Ship flagship;
Ship fleet[3];
void init() { }
void tick() { }
X
    cat > "$d/changeable/migrate.cbang" <<'X'
migrate Vec(old, new) {
    new.x = (float)old.x;
    new.y = (float)old.y;
}
migrate state(old, new) {
    new.score = old.points * 10;
}
X
    out=$("$CB" apply "$d" 2>&1)
    has "nested migration applies" "$out" "memory migrated"
    out=$("$CB" dump "$d")
    has "renamed global converted by migrate state" "$out" "score = 70"
    has "nested struct migrated inside a global" "$out" "flagship = { pos = { x = 3.0, y = 0.0, z = 1.5 }, fuel = \[0, 0, 9, 0, 0\] }"
    has "array of structs grew and kept its values" "$out" "{ pos = { x = 0.0, y = 5.0, z = 1.5 }, fuel = \[0, 0, 0, 0, 0\] }, { pos = { x = 0.0, y = 0.0, z = 1.5 }"
    "$CB" quit "$d" >/dev/null
}

# a migration copies large arrays whole, keeping each value, whether they grow or shrink;
# a pool whose type did not change is handed to the new memory as it is
d=$(mkprog migbig)
cat > "$d/changeable/main.cbang" <<'X'
enum Kind { RED, GREEN, BLUE }
struct Box { int v; }
struct Pair { int a; float b; Kind k; }
int big[300000];
byte raw[300000];
float wide[300000];
Box@ boxes[1000];
Pair pairs[1000];
Kind kinds[1000];
int sparse[100000];
void init() {
    try sparse[50000] = 9;
    try sparse[99999] = 4;
    for (int i = 0; i < 300000; i++) { try big[i] = i % 1000 + 1; try raw[i] = (byte)(i % 251); try wide[i] = (float)(i % 100) * 0.5; }
    for (int i = 0; i < 1000; i++) {
        try boxes[i] = new Box;
        try boxes[i].v = i;
        try pairs[i].a = i;
        try pairs[i].b = 2.0;
        if (i % 2 == 0) { try kinds[i] = BLUE; try pairs[i].k = GREEN; }
    }
    try free boxes[7];
}
void tick() { }
X
start "$d" && {
    cat > "$d/changeable/main.cbang" <<'X'
enum Kind { RED, GREEN, BLUE }
struct Box { int v; }
struct Pair { int a; float b; Kind k; }
int first;
int big[400000];
byte raw[200000];
float wide[300000];
Box@ boxes[1000];
Pair pairs[1000];
Kind kinds[1000];
int sparse[100000];
int sum_sparse;
int sum_big;
int sum_raw;
int sum_wide;
int sum_box;
int sum_pair;
int blues;
int greens;
int done;
void init() { }
void tick() {
    if (done == 1) { return; }
    done = 1;
    for (int i = 0; i < 400000; i++) { try sum_big += big[i]; }
    for (int i = 0; i < 100000; i++) { try sum_sparse += sparse[i] * (i % 7 + 1); }
    for (int i = 0; i < 200000; i++) { try sum_raw += (int)raw[i]; }
    for (int i = 0; i < 300000; i++) { try sum_wide += (int)wide[i]; }
    for (int i = 0; i < 1000; i++) {
        int v = boxes[i].v catch -1000;
        sum_box += v;
        try sum_pair += pairs[i].a + (int)pairs[i].b;
        Kind kd = kinds[i] catch RED;
        if (kd == BLUE) { blues += 1; }
        Kind kp = pairs[i].k catch RED;
        if (kp == GREEN) { greens += 1; }
    }
    try boxes[7] = new Box;
    try boxes[7].v = 77;
    try free boxes[8];
}
X
    out=$("$CB" apply "$d" 2>&1)
    has "large arrays migrate" "$out" "memory migrated"
    "$CB" step "$d" 1 >/dev/null
    out=$("$CB" dump "$d")
    has "a grown int array kept every value, and its new end is zero" "$out" "sum_big = 150150000"
    has "a mostly zero array kept its few values" "$out" "sum_sparse = 83"
    has "a shrunk byte array kept the values that fit" "$out" "sum_raw = 24995206"
    has "a float array kept every value" "$out" "sum_wide = 7350000"
    has "an unchanged pool kept its objects, and the freed one stayed freed" "$out" "sum_box = 498493"
    has "an array of unchanged structs kept its values" "$out" "sum_pair = 501500"
    has "an array of an unchanged enum kept its values" "$out" "blues = 500"
    has "an enum inside an unchanged struct kept its values" "$out" "greens = 500"
    has "the handed-over pool takes new objects and frees them" "$out" "Box: 999 alive"
    "$CB" quit "$d" >/dev/null
}

# every game these tests started must have ended by itself: a crash on the way
# out fails no check above
for d in "$T"/*/; do "$CB" quit "$d" >/dev/null 2>&1; done
sleep 0.5
unclean=""
for d in "$T"/*/; do
    [ -f "$d/err.txt" ] && grep -q "cbang: running" "$d/err.txt" || continue
    i=0; while [ $i -lt 30 ] && ! grep -q "stopped at tick" "$d/err.txt"; do sleep 0.1; i=$((i + 1)); done
    grep -q "stopped at tick" "$d/err.txt" || unclean="$unclean $(basename "$d"): $(tail -1 "$d/err.txt")
"
done
[ -z "$unclean" ] && ok || bad "games that did not end cleanly" "$unclean"

echo
echo "$PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ] || exit 1
also() { "$@" || { FAIL=$((FAIL + 1)); echo "FAIL: $*"; }; }
also env CBANG="$CB" sh tests/crc.sh
also env CBANG="$CB" sh tests/minmax.sh
export CBANG="$CB"
also sh tests/features.sh
for each in cfiles main headers modules bytes tables prove references wakes light incremental bare; do also sh "tests/$each.sh"; done
# all that a light build says in another way: memory that moves, pointers, workers, tables
for each in migrations pointers islands generics modules recovery tables prove; do also env CBANG_LIGHT=1 sh "tests/$each.sh"; done
# clang, too: it counts on other things than gcc does
if [ "$(uname -s)" = Linux ] && command -v clang > /dev/null; then for each in headers cfiles main; do also env CBANG_CC=clang sh "tests/$each.sh"; done; fi
[ "$FAIL" -eq 0 ]
