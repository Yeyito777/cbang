#!/bin/sh
# CBANG=/absolute/path/to/cbang sh tests/recovery.sh
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
game=$(mktemp -d "${TMPDIR:-/tmp}/cbang-recovery.XXXXXX")
mkdir "$game/changeable"
src=$game/changeable/main.cbang
pid=
stop() {
    if [ -n "$pid" ]; then
        "$CB" quit "$game" >/dev/null 2>&1 || :
        wait "$pid" || :
        pid=
    fi
}
cleanup() {
    stop
    rm -rf "$game"
}
trap cleanup EXIT
start() {
    CBANG_BUDGET=1000 "$CB" "$game" --headless --paused >"$game/out" 2>"$game/err" &
    pid=$!
    i=0
    until "$CB" status "$game" >/dev/null 2>&1; do
        i=$((i+1))
        if [ "$i" -ge 300 ] || ! kill -0 "$pid" 2>/dev/null; then
            cat "$game/err" >&2
            exit 1
        fi
        sleep 0.05
    done
}
has() {
    if ! printf '%s\n' "$1" | grep -Fq "$2"; then
        printf 'missing %s in\n%s\n' "$2" "$1" >&2
        exit 1
    fi
}
reject() {
    printf '%s\n' "void work() {} void init() {} $1" >"$src"
    if msg=$("$CB" check "$game" 2>&1); then
        echo "accepted $1" >&2
        exit 1
    fi
    has "$msg" "$2"
}

reject 'void tick() { phase(0) work(); }' 'between 1 and 100'
reject 'void tick() { phase(101) work(); }' 'between 1 and 100'
reject 'void tick() { phase(50) print(3); }' 'user-defined void'
reject 'void tick() { while(true) { phase(50) work(); } }' 'outside loops'
reject 'void tick() { for (;; work() catch { phase(50) work(); }) {} }' 'outside loops'
reject 'void tick() { parallel { phase(50) work(); } }' 'outside loops'
reject 'void tick() { phase(50) work(); } void helper() { try tick(); }' 'only be called by the holder'
reject 'void tick() { int local; phase(50) work() protect(local); }' 'global variable'
reject 'int n; void tick() { phase(50) work() protect(n,n); }' 'twice'
reject 'byte big[65536]; int n; void tick() { phase(50) work() protect(big,n); }' '65536 bytes'

cat >"$src" <<'X'
error Changed;
struct Pair { int a; int b; }
Pair pair;
int items[2];
int unprotected;
int handled;
int rendered;
int exact;
int after;
int visits;
int protectedValue;
void init() {}
void phase(int x) { visits += x; }
void change(int[] view) {
    pair.a = 47;
    try view[1] = 99;
    unprotected += 1;
    fail Changed;
}
void commit() { pair.a += 1; items[1] += 1; }
void spin() { protectedValue = 22; while (true) { exact += 1; } }
void swallowed() { spin() catch {} }
void draw() {
    for (int i = 0; i < 220; i++) { rendered += 1; }
    if (key(KEY_A)) { pixel(0, 0, 0x123456); }
}
void later() { while (true) { after += 1; } }
void tick() {
    try phase(1);
    phase(100) commit() protect(pair, items);
    phase(100) change(items) protect(pair, items) catch (e) {
        if (e == Changed && pair.a == visits && items[1] == visits) { handled += 1; }
    }
    phase(50) swallowed() protect(protectedValue);
    phase(50) draw();
    phase(100) later();
}
X
start
"$CB" key "$game" KEY_A 1 >/dev/null
"$CB" step "$game" 2 >/dev/null
"$CB" shot "$game" "$game/frame.ppm" >/dev/null
# P6, dimensions and max value precede the first pixel in the shot.
offset=$(head -n 3 "$game/frame.ppm" | wc -c | tr -d " ")
has "$(od -An -tx1 -j "$offset" -N3 "$game/frame.ppm" | tr -d ' ')" '123456'
dump=$("$CB" dump "$game")
has "$dump" 'handled = 2'
has "$dump" 'unprotected = 2'
has "$dump" 'protectedValue = 0'
has "$dump" 'rendered = 440'
# Two 4-unit protections, then 496 units less the 2-unit snapshot.
# The remaining 496 minus drawing 220 iterations is 276. Loop checks
# charge at the back edge, so the failing loops each enter once more.
has "$dump" 'exact = 990'
has "$dump" 'after = 554'
errors=$("$CB" errors "$game")
has "$errors" 'Changed raised in change'
has "$errors" 'returned from phase change: 2 times'
has "$errors" 'OutOfBudget raised in spin'
has "$errors" 'returned from phase swallowed: 2 times'
has "$errors" 'OutOfBudget raised in later'

# Apply over a failing tick. A final bulk operation can overdraw its share
# without reaching a loop check. A try in an argument must also rejoin.
cat >"$src" <<'X'
int visits;
int proof;
int shared[2048];
void init() {}
void bulk() { fill(shared, 88); }
void consume(int v) { proof = v; }
void jobs() { parallel for (int i = 0; i < 10; i++) { while (true) {} } }
void tick() {
    phase(10) bulk() protect(visits);
    phase(50) consume(try shared[visits + 2048]);
    phase(50) jobs();
    for (int i = 0; i < 400; i++) { proof += 1; }
    visits += 1;
}
X
"$CB" apply "$game" --quick >/dev/null
"$CB" step "$game" 1 >/dev/null
dump=$("$CB" dump "$game")
has "$dump" 'proof = 400'
has "$dump" 'visits = 3'
errors=$("$CB" errors "$game")
has "$errors" 'returned from phase bulk: 1 times'
has "$errors" 'OutOfBounds raised in tick'
has "$errors" 'returned from phase consume: 1 times'
has "$errors" 'OutOfBudget raised in jobs'
stop

echo 'int n; void init() {} void tick() { n += 1; }' >"$src"
export CBANG_TEST_FLOOR=15
start
unset CBANG_TEST_FLOOR
echo 'int n; void init() {} void work() {} void tick() { phase(50) work(); }' >"$src"
if msg=$("$CB" apply "$game" --quick 2>&1); then
    echo 'phase unexpectedly accepted on an older holder' >&2
    exit 1
fi
has "$msg" 'phase needs a newer cbang'
"$CB" step "$game" 1 >/dev/null
has "$("$CB" dump "$game")" 'n = 1'
echo 'recovery tests passed'
