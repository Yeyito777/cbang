#!/bin/sh
# Exercise features together across a layout change and a holder replacement.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_JOBS=2 CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-compose.XXXXXX)
trap '"$cb" quit "$d" >/dev/null 2>&1 || :; if [ -n "${pid:-}" ]; then wait "$pid" || :; fi; rm -rf "$d"' EXIT
mkdir "$d/changeable"
src=$d/changeable/main.cbang
reject() {
    echo "$1" > "$src"
    if "$cb" check "$d" >"$d/check" 2>&1 || ! grep -q "$2" "$d/check"; then cat "$d/check"; exit 1; fi
}
reject 'int a[*]; void f() {} void init() {} void tick() { phase(50) f() protect(a); }' 'cannot snapshot'
reject 'void init() { int id = try island_start(1, tick, 20); } void f() {} void tick() { phase(50) f(); }' 'island workers cannot'
cat > "$src" <<'CB'
generic(T) struct Cell { T amount; }
instantiate Cell(long) as Counter;
error Stopped;
module Data {
    pub int keep = 5;
    pub Counter rows[*];
    pub long grid[2][2];
    pub void step() { keep = 12; fail Stopped; }
    pub void worker() {}
}
task setup {
    each add(i, len(Data::rows), 1) {
        try Data::grid[i][1] = Data::rows[i].amount;
    }
}
void init() {
    Counter v;
    v.amount = 5000000001L;
    try push(Data::rows, v);
    v.amount += 1L;
    try push(Data::rows, v);
}
int completed;
void tick() {
    int created = island_start(1, Data::worker, 30) catch (e) { if (e == Busy) { return; } fail e; }
    completed += 1;
    phase(25) Data::step() protect(Data::keep);
    if (try setup()) { print("result", Data::keep, len(Data::rows), Data::grid[0][1], Data::grid[1][1]); }
}
CB
"$cb" build "$d"
"$cb" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
i=0
until "$cb" status "$d" >/dev/null 2>&1; do
    i=$((i+1)); if [ "$i" -gt 300 ] || ! kill -0 "$pid"; then cat "$d/log"; exit 1; fi
    sleep .02
done
"$cb" step "$d" 1
sed 's/rows/list/g;s/grid/table/g;s/\[2\]\[2\]/[3][3]/' "$src" >"$d/source"
cp "$d/source" "$src"
cat > "$d/changeable/migrate.cbang" <<'CB'
migrate state.Data::rows to Data::list;
migrate state.Data::grid to Data::table;
CB
"$cb" apply "$d" --quick
# The previous layout's worker may still be retiring. Advance only until
# the next successful task iteration, keeping the saved task position.
i=0
until "$cb" dump "$d" | grep -q '^  completed = 2$'; do
    i=$((i+1))
    if [ "$i" -gt 50 ]; then cat "$d/log"; exit 1; fi
    "$cb" step "$d" 1
done
"$cb" upgrade "$d"
wait "$pid"
pid=
"$cb" step "$d" 1
"$cb" quit "$d"
for log in "$d/log" "$d"/binary/upgrade-*; do
    grep -q 'result 5 2 5000000001 5000000002' "$log" || { cat "$log"; exit 1; }
done
echo 'combined swap and upgrade passed'
