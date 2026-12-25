#!/bin/sh
# What the compiler leaves out or moves changes nothing: the budget a loop spends, the Error a wrong index gives.
# Run from the repo root with CBANG=/absolute/path sh tests/prove.sh.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-prove.XXXXXX)
mkdir "$d/changeable"
trap 'rm -rf "$d"' EXIT
main=$d/changeable/main.cbang
bad() { echo "prove: $1"; cat "$d/out" "$d/err"; exit 1; }
run() { "$CB" "$d" --headless --ticks "${1:-1}" > "$d/out" 2> "$d/err" || bad "it does not run"; }
says() { grep -F -q -- "$1" "$d/out" || bad "missing: $1"; }

# ---------- the budget, however a loop is left ----------
cat > "$main" <<'X'
error Stop;
struct Box { int n; }
int n_ticks; int total; int last;
void spent(const byte[] what, int before) { print(what, before - budget_left()); }
int plain(int n) { int s = 0; for (int i = 0; i < n; i++) { s += i; } return s; }
int leave(int n) { int i = 0; while (true) { if (i == n) { return i; } i++; } return 0; }
void give_up(int n) { for (int i = 0; ; i++) { if (i == n) { fail Stop; } } }
int nested(int n) { int s = 0; for (int i = 0; i < n; i++) { for (int k = 0; k < n; k++) { if (k == 3) { break; } if (k == 1) { continue; } s++; } } return s; }
int outside(const byte[] a, int n) { int s = 0; for (int i = 0; i < n; i++) { s += try a[i]; } return s; }
int inside(const byte[] a, int n) { int s = 0; for (int i = 0; i < n; i++) { s += a[i] catch 1; } return s; }
int caught(const byte[] a, int n) { int s = 0; for (int k = 0; k < 2; k++) { s += outside(a, n) catch 100; } return s; }
int with_calls(int n) { int s = 0; for (int i = 0; i < n; i++) { s += try plain(3); } return s; }
int sees(int n) { int s = 0; for (int i = 0; i < n; i++) { s = budget_left(); } return s; }
int here(const byte[] a, int n) { int s = 0; for (int i = 0; i < n; i++) { last = a[i] catch 77; if (last == 77) { s = 1; break; } } return s; }
depth(9) int deep(int n) { if (n == 0) { return 0; } int s = 0; for (int i = 0; i < 2; i++) { s++; } return s + (try deep(n - 1)); }
void never() { while (true) { total++; } }
void never_calling() { while (true) { total += try plain(2); } }
void init() {
    byte a[10];
    for (int i = 0; i < 4; i++) { Box@ b = try new Box; }
    int b = budget_left(); try plain(1000); try spent("plain", b);
    b = budget_left(); try leave(50); try spent("leave", b);
    b = budget_left(); give_up(70) catch {} try spent("give_up", b);
    b = budget_left(); try nested(20); try spent("nested", b);
    b = budget_left(); int r = outside(a, 11) catch -1; try spent("outside", b); print("r", r);
    b = budget_left(); r = try inside(a, 13); try spent("inside", b); print("r", r);
    b = budget_left(); r = try caught(a, 11); try spent("caught", b); print("r", r);
    b = budget_left(); r = try here(a, 11); try spent("here", b);
    b = budget_left(); r = try with_calls(5); try spent("with_calls", b);
    b = budget_left(); r = try sees(5); print("sees", b - r); try
    b = budget_left(); total = 0; for (Box@ x in Box) { total++; if (total == 3) { break; } } try spent("each", b);
    b = budget_left(); r = try deep(4); try spent("deep", b);
}
void tick() {
    n_ticks++;
    if (n_ticks == 1) { never() catch (e) { print("never", e, budget_left()); } }
    else { never_calling() catch (e) { print("calling", e); } }
}
X
run 2
for want in 'plain 1000' 'leave 50' 'give_up 70' 'nested 80' 'outside 10' 'r -1' 'inside 13' 'r 3' 'caught 22' 'r 200' 'here 10' 'with_calls 20' 'sees 4' 'each 2' 'deep 13' 'never OutOfBudget 0' 'calling OutOfBudget'; do says "$want"; done
echo "proofs passed"
