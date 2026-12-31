#!/bin/sh
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
echo 'use scheduler;' > "$d/changeable/other.cbang"
cat > "$d/changeable/main.cbang" <<'CB'
use scheduler;
void init() {}
int seen[3];
void tick() {
    try schedule_begin(60, 250);
    int order[] = { 0, 1, 0, 2 };
    fill(seen, 0);
    for (int j = 0; j < 3; j++) {
        int lane = try schedule_lane(order, j);
        try seen[lane] += 1;
    }
    if (seen[0] != 1 || seen[1] != 1 || seen[2] != 1) { return; }
    if (try schedule_batch(30000, 0, 10) != 1) { return; }
    if (try schedule_batch(1000, 2000, 12) != 7) { return; }
    if (try schedule_sample(640, 0, 1) != 630) { return; }
    if (try schedule_batch(30000, 0, 10) != 0) { return; }
    // Earlier work ran, and every last microsecond is spoken for.
    int n = try schedule_batch(0, schedule_due, 12);
    if (n != 0) { print("overbooked time", n); }
    if (try schedule_yield() || try schedule_round(1)) { return; }
    try schedule_end();
    ScheduleCost cost;
    if (try schedule_capacity(cost, 20) != 1) { return; }
    ScheduleCost mark = try schedule_mark();
    for (int job = 0; job < 1000; job++) {}
    cost = try schedule_measure(cost, mark, 1);
    if (cost.work < 1000 || try schedule_capacity(cost, 20) != 5) { return; }
    int remaining = budget_left();
    if (try schedule_next(order, 0) < 0) { return; }
    for (int u = 0; u < remaining / 2 + 1; u++) {}
    if (try schedule_next(order, 1) >= 0) { return; }
    // Even the first sample of a different job must leave the reserve alone.
    while (budget_left() > schedule_reserve) {}
    ScheduleCost unknown;
    n = try schedule_capacity(unknown, 20);
    if (n != 0) { print("overbooked budget", n); }
    print("pass", try schedule_lane(order, 0));
}
CB
CBANG_BUDGET=10000 "$cb" "$d" --headless --ticks 4 --fps 60 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
if grep -q overbooked "$d/log"; then cat "$d/log"; exit 1; fi
test "$(grep 'pass' "$d/log" | sed 's/^.*pass[^0-9]*\([0-9]\).*$/\1/' | tr -d '\n')" = 1020 || { cat "$d/log"; exit 1; }
