#!/bin/sh
# End-to-end tests: compile-time rules, runtime crash resistance, live swaps.
# Run from the repo root: sh tests/run.sh
CB="${CBANG:-$(pwd)/cbang}"
T="$(mktemp -d /tmp/cbang-test.XXXXXX)"
PASS=0
FAIL=0
trap 'for d in "$T"/*/; do "$CB" quit "$d" >/dev/null 2>&1; done; [ -n "$KEEP" ] || rm -rf "$T"' EXIT

ok() { PASS=$((PASS + 1)); }
bad() { FAIL=$((FAIL + 1)); echo "FAIL: $1"; [ -n "$2" ] && echo "$2" | sed 's/^/    /'; }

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

accept "minimal program" <<'X'
void init() { }
void tick() { }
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
int a[100000000];
void init() { }
void tick() { a[5] = 1; }
X

reject "syntax error reports once" "expected ';'" <<'X'
void init() { int x = 1 }
void tick() { }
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
void tick() { parallel for (int i = 0; i < 63; i++) { try grid[i + 1] = 1; } }
X
par_reject "parallel range: reading neighbours of what is written" "reads the global 'grid' outside" <<'X'
void tick() { parallel for (int i = 1; i < 64; i++) { try grid[i] = grid[i - 1]; } }
X
par_reject "parallel range: only the plain loop shape" "must have the form" <<'X'
void tick() { parallel for (int i = 0; i < 64; i += 2) { try grid[i] = 1; } }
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
par_reject "parallel: a local array from outside" "cannot use the local array" <<'X'
void tick() { int tmp[4]; parallel for (Body@ b in Body) { try b.n = tmp[0]; } }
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

d=$(mkprog biglocal)
cat > "$d/changeable/main.cbang" <<'X'
void init() { }
int sum;
void tick() { int a[4000000]; int i = rand() % 4000000; try a[i] = 1; try sum += a[rand() % 4000000]; }
X
out=$("$CB" check "$d" 2>&1)
has "local too large for the stack is refused" "$out" "KB of stack"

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
    [ $((s1 - s0)) -le 20 ] && ok || bad "20 hostile ticks took $((s1 - s0))s"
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
for T in 1 0; do
    CBANG_THREADS=$T start "$d" && {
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
        has "gpu report" "$("$CB" gpu "$d")" "5 frames shown, 0 dropped"
    else
        echo "    (no GPU on this machine or in this build: GPU checks skipped)"
        has "without a GPU the program still runs" "$("$CB" status "$d")" "tick=6"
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
        has "a new shader file is in use" "$(pixel "$d/c.ppm" 400 300)" "128 0 0"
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

echo
echo "$PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
