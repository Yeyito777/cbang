#!/bin/sh
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-islands.XXXXXX)
mkdir "$d/changeable"
main=$d/changeable/main.cbang
pid=
cleanup() {
    if [ -n "$pid" ]; then "$cb" quit "$d" >/dev/null 2>&1 || true; wait "$pid" || true; fi
    rm -rf "$d"
}
trap cleanup EXIT
fail() { echo "islands: $*" >&2; cat "$d"/out "$d"/err >&2 2>/dev/null || true; exit 1; }
reject() {
    cat > "$main"
    if msg=$("$cb" check "$d" 2>&1); then fail "accepted invalid code"; fi
    echo "$msg" | grep -q "$1" || fail "expected $1 in $msg"
}
start() {
    "$cb" "$d" --headless --paused > "$d/out" 2> "$d/err" &
    pid=$!
    i=0
    until "$cb" status "$d" >/dev/null 2>&1; do
        i=$((i+1))
        if ! kill -0 "$pid" 2>/dev/null || [ "$i" -ge 500 ]; then fail "startup"; fi
        sleep 0.02
    done
}
stop() { "$cb" quit "$d" >/dev/null; wait "$pid"; pid=; }
until_printed() {
    i=0
    until grep -q "$1" "$d/out"; do
        i=$((i+1))
        if [ "$i" -ge 200 ]; then fail "missing $1"; fi
        "$cb" step "$d" 1 >/dev/null
    done
}

reject 'island workers cannot use gpu_ok' <<'CB'
void helper() { bool b = gpu_ok(); }
void worker() { try helper(); }
void init() { try island_start(1, worker, 10); }
void tick() {}
CB
reject 'island workers cannot use parallel' <<'CB'
void worker() { parallel { print(1); } }
void init() { try island_start(1, worker, 10); }
void tick() {}
CB
reject 'void function taking no arguments' <<'CB'
int worker(int x) { return x; }
void init() { try island_start(1, worker, 10); }
void tick() {}
CB
reject 'island operations cannot run in parallel' <<'CB'
void send() { int x[1]; try island_send(1, x); }
void init() {}
void tick() { parallel { try send(); } }
CB
reject 'can fail' <<'CB'
void init() { int x[1]; island_recv(1, x); }
void tick() {}
CB

# With the game paused the island clocks keep running. Check separate pools
# and globals, independent endpoint ownership, copied payloads, both full
# queues, and non-destructive rejection of a too-small receive.
cat > "$main" <<'CB'
struct Box { int value = 12; }
int v = 5;
int sent;
int got;
int starts;
int last;
int huge[32769];
module Jobs {
    void worker() {}
    pub void start() { try island_start(2, worker, 1); }
}
void worker() {
    if (time_ms() < 5) { return; }
    if (sent == 0) {
        int request[1];
        island_recv(0, request) catch (e) { if (e == Busy) { return; } fail e; }
        Box@ b = try new Box;
        v += request[0] + try b.value;
    }
    while (sent < 40) {
        int msg[] = { sent, v, count(Box), tick_rate(), time_ms(), tick_us() };
        island_send(0, msg) catch (e) { if (e == Busy) { return; } fail e; }
        sent++;
    }
}
void init() {
    v = 100;
    int msg[] = { 7 };
    try Jobs::start();
    // The module started its own worker, so the global one cannot claim this slot.
    island_start(2, worker, 1) catch (e) { if (e == BadHandle) { print("distinct"); } }
    for (int i=0; i<8; i++) { try island_send(2, msg); }
    island_send(2, msg) catch (e) { if (e == Busy) { print("full"); } }
    island_send(2, huge) catch (e) { if (e == TooBig) { print("large"); } }
    island_send(0, msg) catch (e) { if (e == BadHandle) { print("invalid"); } }
    try island_stop(2);
    island_start(3, worker, 0) catch (e) { if (e == OutOfBounds) { print("rate"); } }
}
void tick() {
    int fresh = island_start(1, worker, 500) catch (e) { if (e == Busy) { return; } fail e; }
    if (fresh == 1) {
        starts++;
        int msg[] = { 7 };
        try island_send(1, msg);
        msg[0] = 9;
        got = 0;
    }
    int shorty[1];
    int reply[6];
    while (got < 40) {
        island_recv(1, shorty) catch (e) { if (e == Busy) { return; } if (e != TooBig) { fail e; } }
        int n = try island_recv(1, reply);
        if (n != 6 || reply[0] != got || reply[1] != 24 || reply[2] != 1 || reply[3] != 500 || reply[4] < 5 ||
            reply[5] < 0 || count(Box) != 0 || v != 100 || sent != 0) { fail BadHandle; }
        got++;
    }
    if (last != starts) { last = starts; print("roundtrip", starts); }
}
CB
start
until_printed 'roundtrip 1'
for marker in distinct full large invalid rate; do grep -qx "$marker" "$d/out" || fail "$marker"; done
# Rejected migration cannot disturb a running worker.
echo 'int added;' >> "$main"
echo 'migrate state(old, new) { fail BadHandle; }' > "$d/changeable/migrate.cbang"
msg=$("$cb" apply "$d" --quick 2>&1 || true)
echo "$msg" | grep -q 'nothing was changed' || fail "$msg"
"$cb" step "$d" 2 >/dev/null
grep -q 'roundtrip 2' "$d/out" && fail "worker reset by refused swap"
rm "$d/changeable/migrate.cbang"
"$cb" apply "$d" --quick | grep -q 'memory migrated' || fail 'schema change'
until_printed 'roundtrip 2'
echo '// code-only' >> "$main"
"$cb" apply "$d" --quick | grep -q 'code swapped' || fail 'code swap'
until_printed 'roundtrip 3'
if grep -q 'returned Error' "$d/err"; then fail 'unexpected error'; fi
stop

# A runaway worker spends only its own budget. The game can keep ticking.
cat > "$main" <<'CB'
void spin() { while (true) {} }
void init() { try island_start(1, spin, 10); }
void tick() { print("alive"); }
CB
CBANG_BUDGET=1000 start
until_printed alive
i=0
until "$cb" errors "$d" | grep -q 'OutOfBudget.*island'; do
    i=$((i+1))
    if [ "$i" -ge 100 ]; then fail "missing worker budget error"; fi
    "$cb" step "$d" 1 >/dev/null
done
stop
echo "islands passed"
