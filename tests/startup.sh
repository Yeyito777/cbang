#!/bin/sh
# Ordered task steps, errors, range cursors and migration. From the repo root:
# CBANG=$PWD/cbang sh tests/startup.sh
set -eu
cb=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-task.XXXXXX")
mkdir "$d/changeable"
program=$d/changeable/main.cbang
cleanup() {
    if [ -n "${pid:-}" ]; then
        "$cb" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
    fi
    rm -rf "$d"
}
trap cleanup EXIT
die() { echo "task test failed: $*" >&2; exit 1; }
reject() {
    cat >"$program"
    if "$cb" check "$d" >"$d/out" 2>&1; then die "accepted $1"; fi
    grep -q "$1" "$d/out" || { cat "$d/out"; die "expected $1"; }
}
reject 'at least one step' <<'X'
task broken { }
void init() {} void tick() {}
X
reject 'batch size' <<'X'
task broken { each item(i, 1, 0) {} }
void init() {} void tick() {}
X
reject 'cannot be negative' <<'X'
task broken { each item(i, -1, 1) {} }
void init() {} void tick() {}
X
reject 'defined twice' <<'X'
task broken { step load {} step load {} }
void init() {} void tick() {}
X
reject 'call to load can fail' <<'X'
task load { step one {} }
void init() {} void tick() { load(); }
X
reject 'load_state' <<'X'
task load { step one {} }
void init() {} void tick() { parallel { try load(); try load(); } }
X
# Exhaustion is a real loop budget error. Each retry receives only the
# caller's ordinary budget. An ordinary Error stays pending and writes stand.
cat >"$program" <<'X'
error Broken;
int tries; int ordinary; int finished;
task load retries(2) {
    step long { tries++; while (true) { } }
    step recover { ordinary++; if (ordinary == 1) { fail Broken; } }
    step last { finished++; }
}
void init() {}
void tick() {
    bool done = load() catch (e) { print("caught", e); return; }
    print("state", tries, ordinary, finished, done, load_state.failures);
}
X
CBANG_BUDGET=1000 "$cb" "$d" --headless --ticks 7 >"$d/out"
grep -q 'caught OutOfBudget' "$d/out" || die 'missing budget error'
grep -q 'caught Broken' "$d/out" || die 'missing ordinary error'
[ "$(grep -c '^state 3 2 1 true 3$' "$d/out")" = 2 ] || { cat "$d/out"; die 'retry/finish'; }

# Old identifiers remain valid. A task declared before its bounds can use
# them. A failed apply cannot consume an item. A new earlier step runs on the
# next call. Reordering, changing the batch and removing a step preserve work.
cat >"$program" <<'X'
struct task { int step; }
task retries;
int trace; int polls;
task load {
    step first { trace = trace * 10 + 1; }
    each items(i, N, 2) { trace = trace * 10 + i + 2; }
    await wait { polls++; return polls >= 2; }
    step remove {}
}
const int N = 4;
void init() {}
void tick() {
    bool done = try load();
    print("progress", trace, polls, done, try load_progress());
}
X
"$cb" "$d" --headless --paused >"$d/out" 2>"$d/err" &
pid=$!
i=0
until "$cb" status "$d" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -ge 400 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$d/err"; die 'holder start'; fi
    sleep .05
done
step() {
    "$cb" step "$d" "$1" >/dev/null
    [ "$(tail -1 "$d/out")" = "progress $2" ] || { cat "$d/err" "$d/out"; die "wanted $2"; }
}
step 2 '123 0 false 0.375'
cp "$program" "$d/good"
echo 'void broken( {' >>"$program"
if "$cb" apply "$d" --quick >/dev/null 2>&1; then die 'accepted broken swap'; fi
sed -e '/step first/d' -e '/step remove/d' -e 's/N, 2/N, 1/' \
    -e '/task load {/a\
    step inserted { trace = trace * 10 + 9; }
' -e '/await wait/a\
    step first { trace = -1; }
' "$d/good" >"$program"
"$cb" apply "$d" --quick >/dev/null
step 1 '1239 0 false 0.625'
step 1 '12394 0 false 0.6875'
step 1 '123945 0 false 0.75'
step 1 '123945 1 false 0.75'
step 2 '123945 2 true 1'
sed '/task load {/a\
    step extra { trace++; }
' "$program" >"$d/new"
mv "$d/new" "$program"
"$cb" apply "$d" --quick >/dev/null
step 2 '123946 2 true 1'
sed '/void tick() {/a\
    try load_reset();
' "$program" >"$d/new"
mv "$d/new" "$program"
"$cb" apply "$d" --quick >/dev/null
step 1 '123947 2 false 0.2'
echo 'task tests passed'
