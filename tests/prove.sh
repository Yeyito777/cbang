#!/bin/sh
# What the compiler leaves out or moves changes nothing: the budget a loop spends, the Error a wrong index gives.
# Run from the repo root with CBANG=/absolute/path sh tests/prove.sh.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
export CBANG_PROVE=1            # as `use proofs;` in each program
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
int by_three(int n) { int s = 0; for (int i = 1; i <= n; i += 3) { s += i; } return s; }
int down(int n) { int s = 0; for (int i = n; i > 2; i -= 2) { s += i; } return s; }
int middle(int n) { int i = 0; int s = 0; while (i < n) { if (s == 40) { break; } i += 2; if (s == 5) { return s; } if (i == 30) { s = 40; continue; } s += 1; s -= 1; } return s; }
int none(int n) { int s = 0; for (int i = 5; i < n; i++) { s++; } return s; }
int eight() { int s = 0; for (int k = 0; k < 8; k++) { s += k; if (s == 28) { continue; } } return s; }
int last_i;
void runs_out(int n) { for (int i = 0; i < n; i++) { last_i = i; } }
void runs_out_down(int n) { for (int i = n; i >= 0; i -= 3) { last_i = i; } }
void runs_out_eight() { for (int k = 0; k < 40; k++) { last_i = k; } }
void spend(int n) { for (int i = 0; i < n; i++) { total++; } }
int looks(const byte[] a, int n) { int s = 0; for (int i = 0; i < n; i++) { s += find(a, 9); } return s; }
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
    b = budget_left(); try by_three(10); try spent("by_three", b);
    b = budget_left(); try down(9); try spent("down", b);
    b = budget_left(); try middle(60); try spent("middle", b);
    b = budget_left(); try none(2); try spent("none", b);
    b = budget_left(); try eight(); try spent("eight", b);
    b = budget_left(); try looks(a, 7); try spent("looks", b);
    b = budget_left(); total = 0; for (Box@ x in Box) { total++; if (total == 3) { break; } } try spent("each", b);
    b = budget_left(); r = try deep(4); try spent("deep", b);
}
void tick() {
    n_ticks++;
    if (n_ticks == 3) { spend(budget_left() - 7) catch {} runs_out(100) catch (e) { print("out", e, last_i, budget_left()); } }
    else if (n_ticks == 4) { spend(budget_left() - 7) catch {} runs_out(7) catch (e) { print("not out", e); } print("last", last_i, budget_left()); runs_out(1) catch (e) { print("then", e, last_i); } }
    else if (n_ticks == 5) { spend(budget_left() - 7) catch {} runs_out_down(100) catch (e) { print("down", e, last_i); } }
    else if (n_ticks == 6) { spend(budget_left() - 7) catch {} runs_out_eight() catch (e) { print("eight", e, last_i); } }
    else if (n_ticks == 1) { never() catch (e) { print("never", e, budget_left()); } }
    else { never_calling() catch (e) { print("calling", e); } }
}
X
run 6
for want in 'out OutOfBudget 7 0' 'last 6 0' 'then OutOfBudget 0' 'down OutOfBudget 79' 'eight OutOfBudget 7' 'by_three 4' 'down 4' 'middle 15' 'none 0' 'eight 8' 'plain 1000' 'leave 50' 'give_up 70' 'nested 80' 'outside 10' 'r -1' 'inside 13' 'r 3' 'caught 22' 'r 200' 'here 10' 'with_calls 20' 'looks 14' 'sees 4' 'each 2' 'deep 13' 'never OutOfBudget 0' 'calling OutOfBudget'; do says "$want"; done

# ---------- each proof, and beside it the same with one thing wrong ----------
# ok_...: nothing is left to check. The others: the Error comes, at the round and with the writes before it as ever.
cat > "$main" <<'X'
struct Node { int v; int a[4]; Node@ next; }
struct Reader { int at; }
enum Color { RED, GREEN, BLUE }
const int T[] = { 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20 };
const byte STEP[] = { 8, 8, 4, 2 };
int G[8]; int L[*]; int g; int got; Node@ kept; Reader R; int wide[300];

int ok_sum(const byte[] a) { int s = 0; for (int i = 0; i < len(a); i++) { s += try a[i]; } return s; }
int last_too(const byte[] a) { got = 0; for (int i = 0; i <= len(a); i++) { got += 1; got += 0 * try a[i]; } return 0; }
int ok_down(const byte[] a) { int s = 0; for (int i = len(a) - 1; i >= 0; i--) { s += try a[i]; } return s; }
int down_past(const byte[] a) { got = 0; for (int i = len(a) - 1; i >= -1; i--) { got += 1; got += 0 * try a[i]; } return 0; }
int down_from_len(const byte[] a) { got = 0; for (int i = len(a); i >= 0; i--) { got += 1; got += 0 * try a[i]; } return 0; }
int ok_pairs(const byte[] a) { int s = 0; for (int i = 0; i + 1 < len(a); i += 2) { s += try a[i] * try a[i + 1]; } return s; }
int pairs_odd(const byte[] a) { got = 0; for (int i = 0; i < len(a); i += 2) { got += 1; got += 0 * (try a[i] + try a[i + 1]); } return 0; }
int ok_upto(const byte[] a, int n) { int s = 0; for (int i = 0; i < n && i < len(a); i++) { s += try a[i]; } return s; }
int upto(const byte[] a, int n) { got = 0; for (int i = 0; i < n; i++) { got += 1; got += 0 * try a[i]; } return 0; }
int from(const byte[] a, int i) { got = 0; for (; i < len(a); i++) { got += 1; got += 0 * try a[i]; } return 0; }
int far(const byte[] a, int i) { got = 7; if (i + 1 < len(a)) { got = try a[i + 1]; } return got; }
int far_sum(const byte[] a, int i, int n) { if (i >= 0 && n >= 0 && i + n <= len(a)) { return try a[i]; } return -7; }
int ok_far_sum(const byte[] a, int i, int n) { if (i >= 0 && n > 0 && n <= len(a) && i <= len(a) - n) { return try a[i] + try a[i + n - 1]; } return -7; }
int ok_mask(int i) { return try T[i & 15]; }
int mask_wide(int i) { return try T[i & 31]; }
int mask_minus(int i) { return try T[i & -8]; }
int mask_param(int i, int m) { return try T[i & m]; }
int ok_mod(uint i) { return try T[i % 16u]; }
int mod_minus(int i) { return try T[i % 16]; }
int ok_byte(byte b) { return try wide[b] + try wide[b + 44]; }
int byte_past(byte b) { return try wide[b + 45]; }
int byte_less(byte b) { return try wide[b - 1]; }
int ok_enum() { int s = 0; for (int i = 0; i < 4; i++) { s += try T[try STEP[i]]; } return s; }
int bytes_of(const byte[] a, int i) { return try T[try a[i]]; }
int once(const byte[] a, int i) { int x = try a[i] catch 0; return x; }
int ok_len_first(const byte[] a) { if (len(a) < 6) { return -7; } return try a[0] + try a[5]; }
int len_first_less(const byte[] a) { if (len(a) < 5) { return -7; } return try a[0] + try a[5]; }
int moved(const byte[] a) { got = 0; for (int i = 0; i < len(a); i++) { got += 1; if (i == 2) { i += 5; } got += 0 * try a[i]; } return 0; }
int moved_after(const byte[] a, int i) { if (i < 0 || i >= len(a)) { return -7; } i++; return try a[i]; }
int joined(const byte[] a, int i, int on) { if (i < 0 || i >= len(a)) { return -7; } if (on == 1) { i = i + 1; } else { i = i + 0; } return try a[i]; }
int ok_list() { int s = 0; for (int i = 0; i < len(L); i++) { s += try L[i]; } return s; }
int shrunk() { got = 0; for (int i = 0; i < 4; i++) { if (i < len(L)) { if (i == 2) { try resize(L, 2); } got += 1; got += 0 * try L[i]; } } return 0; }
void shrink(int n) { if (n < len(L)) { try resize(L, n); } }
int shrunk_by_call(int n) { int k = len(L) - 1; if (k < 0) { return -7; } int a = try L[k]; try shrink(n); return a + try L[k]; }
int grown() { int k = len(L); push(L, 4) catch { return -1; } return try L[k]; }
void bump(int& x) { x += 1; }
void bump_g() { g += 1; }
int ref_moves(const byte[] a, int i) { if (i < 0 || i >= len(a)) { return -7; } try bump(i); return try a[i]; }
int global_moves(const byte[] a) { if (g < 0 || g >= len(a)) { return -7; } int x = try a[g]; try bump_g(); return x + try a[g]; }
int two_names(const byte[] a, int& x, int& y) { if (x < 0 || x >= len(a)) { return -7; } y += 1; return try a[x]; }
int ref_and_global(const byte[] a, int& x) { if (x < 0 || x >= len(a)) { return -7; } g += 1; return try a[x]; }
int global_and_ref(const byte[] a, int& x) { if (g < 0 || g >= len(a)) { return -7; } x += 1; return try a[g]; }
int ref_and_element(const byte[] a, int& x, int[] w) { if (x < 0 || x >= len(a)) { return -7; } try w[0] += 1; return try a[x]; }
int ok_ref(const byte[] a, int& x) { int s = 0; while (x >= 0 && x < len(a)) { s += try a[x]; x += 1; } return s; }
int ok_reader(const byte[] a, Reader& r) { if (r.at < 0 || r.at >= len(a)) { return -1; } int b = try a[r.at]; r.at += 1; return b; }
int handle_twice(Node@ n) { try n.v = 1; try n.v += 1; return try n.v; }
void drop(Node@ n) { try free n; }
int freed(Node@ n) { try n.v = 1; try free n; return try n.v; }
int freed_by_call(Node@ n) { try n.v = 1; try drop(n); got = 5; return try n.v; }
int freed_by_other(Node@ n, Node@ m) { try n.v = 1; try free m; got = 6; return try n.v; }
int next_one(Node@ n) { got = 0; while (true) { got += 1; try n.v += 1; n = try n.next; } return 0; }
int new_name(Node@ n, Node@ m) { try n.v = 1; n = m; return try n.v; }
int freed_in_loop(Node@ n) { got = 0; for (int i = 0; i < 4; i++) { got += 1; try n.v += 1; if (i == 1) { try free n; } } return 0; }
int again_after_new(Node@ n) { try n.v = 1; try free n; Node@ m = try new Node; try m.v = 9; return try n.v; }
int in_node(Node@ n, int i) { if (i >= 0 && i <= 4) { return try n.a[i]; } return -7; }
int div_rest(int a, int b) { if (b <= 0) { return -7; } return try (a / b) + try (a % b); }
int div(int a, int b) { if (b < 0) { return -7; } return try (a / b); }
int div_in_place(int a, int b) { if (b < 0) { return -7; } try a /= b; try a %= b; return a; }
int ok_table() { int t[8]; int s = 0; for (int i = 0; i < 8; i++) { try t[i] = 7 - i; } for (int i = 0; i < 8; i++) { s += try t[try t[i] & 7]; } return s; }
int in_table(int x) { int t[8]; for (int i = 0; i < 8; i++) { try t[i] = i; } try t[3] = x; return try T[try t[3]]; }
int gives(int x) { if (x > 15) { return 15; } if (x < 0) { return 0; } return x; }
int ok_gives(int x) { return try T[try gives(x)]; }
int gives_more(int x) { if (x > 16) { return 16; } if (x < 0) { return 0; } return x; }
int past_gives(int x) { return try T[try gives_more(x)]; }
int takes(int i) { return try T[i]; }
int two_callers() { got = try takes(15); return try takes(16); }
int part(const byte[] a, int i, int n) { return try ok_sum(a[i:n]); }
int while_shrinks(int n) { got = 0; int i = 0; while (i < n) { got += 1; got += 0 * try T[i]; n -= 1; i += 3; if (i > 9) { n = 100; } } return got; }
int shift(int x) { return try T[x >> 28]; }
int ok_found(const byte[] a, int b) { int i = find(a, b); return i < 0 ? -7 : try a[i]; }
int ok_min(const byte[] a, int n) { int s = 0; for (int i = 0; i < min(n, len(a)); i++) { s += try a[i]; } return s; }
int min_late(const byte[] a, int n) { got = 0; for (int i = 0; i < min(n, len(a) + 1); i++) { got = i; got += try a[i]; } return 0; }
int ok_max(const byte[] a, int i) { int k = max(i, 0); return k < len(a) ? try a[k] : -7; }
int max_past(const byte[] a, int i) { return try a[max(i, 0)]; }
int min_past(const byte[] a, int i) { return try a[min(i, len(a) - 1)]; }
int ok_bits(uint x) { int t[33]; try t[clz(x)] = 5; try t[popcount(x)] += 2; return t[32] + t[0]; }
int bits_past(uint x) { int t[32]; try t[ctz(x)] = 5; return t[0]; }
int bits_wide(ulong x) { int t[33]; try t[clz(x)] = 5; return t[0]; }
int ok_any(const byte[] a, int from) { int i = find_any(a, STEP, from); return i < 0 ? -7 : try a[i]; }
int found_text(const byte[] a, const byte[] t) { int i = find(a, t); return i < 0 ? -7 : try a[i]; }
int ok_skip(const byte[] a) { int i = skip(a, STEP); return i < len(a) ? try a[i] : -7; }
int skipped(const byte[] a, int from) { return try a[skip(a, a, from)]; }
int ok_shift(int x) { return try T[(x >> 28) & 15] + try T[(int)((uint)x >> 28)]; }
int narrow(int x) { short s = (short)x; if (x >= 0 && x < 100000) { return try wide[s]; } return -7; }
int product(int a) { if (a < 0) { return -7; } int p = a * 4; if (p < 16) { return try T[p]; } return -8; }
int minus(int a) { if (a > 0) { return -7; } int p = -a; if (p < 16) { return try T[p]; } return -8; }
int count_long(const byte[] a, long n) { got = 0; for (long i = 0L; i < n; i++) { got += 1; got += 0 * try a[(int)i]; } return 0; }
int chosen(int i, bool b) { return try T[b ? i & 15 : i]; }
int either(const byte[] a, int i) { if (i >= 0 || i < len(a)) { return try a[i]; } return -7; }
int not_both(const byte[] a, int i) { if (!(i >= 0 && i < len(a))) { return try a[i]; } return -7; }
int switched(int k) { int i = 3; switch (k) { case 1: i = 15; case 2: i = 16; default: i = k; } return try T[i]; }
int caught_late(const byte[] a, int i) { int x = a[i] catch -1; return x + try a[i]; }
int move(int to) { g = to; return 1; }
int len_moves() { g = 0; int t[2]; int n = try len(t[try move(2):]); return n + try t[g]; }
int looked(int i) { got = wide[i] catch -5; return 0; }
int len_calls() { return try len(G[try looked(1000):]); }
int copy_moves() { g = 0; int t[1]; int u[1][1]; return try copy(t, try move(1), u[g], 0, 1); }
int row_len() { got = 0; int t[1][80]; for (int i = 0; i < len(try t[i]); i++) { got++; } return 0; }
int jobs() { parallel for (int i = 0; i < try G[g]; i++) { try wide[i] = i; } return 0; }
int new_in_place(Node@ n, int& x) { x = 1; try free n; Node@ o = try new Node; return try (6 / x); }
int slot_again(int& x) { x = 1; try resize(L, 0); try resize(L, 4); return try (6 / x); }
int part_filled(int& x, int[] v) { x = 1; fill(v[1:], 9) catch {} return try G[x]; }
int slot_pushed(int& x) { x = 1; try resize(L, 0); try push(L, 0); return try (6 / x); }
depth(9) int steps(int n) { if (n == 0) { return 0; } int k = try steps(n - 1); got = k; return k + 3 + 0 * try G[k]; }
int row_first(int i) { int t[9][9]; try t[1][i] = 7; g = i; return try t[try move(1)][g] + try t[g][try move(i)]; }

void init() {
    byte a[6]; int one[1]; for (int i = 0; i < 6; i++) { try a[i] = (byte)(i + 1); } for (int i = 0; i < 300; i++) { try wide[i] = i; }
    for (int i = 0; i < 4; i++) { try push(L, i); }
    Node@ n = try new Node; Node@ m = try new Node; try n.next = m;
    Error none; Error e; int r;
CASES
}
void tick() {}
X
cat > "$d/cases" <<'X'
ok_sum(a) => 21 0
last_too(a) => OutOfBounds 7
ok_down(a) => 21 0
down_past(a) => OutOfBounds 7
down_from_len(a) => OutOfBounds 1
ok_pairs(a) => 44 0
pairs_odd(a) => 0 3
pairs_odd(a[:5]) => OutOfBounds 3
ok_upto(a, 9) => 21 0
upto(a, 9) => OutOfBounds 7
from(a, 2) => 0 4
from(a, -1) => OutOfBounds 1
from(a, -2147483647) => OutOfBounds 1
far(a, 4) => 6 6
far(a, 5) => 7 7
far(a, 2147483647) => OutOfBounds 7
far(a, -2) => OutOfBounds 7
far_sum(a, 2, 3) => 3 0
far_sum(a, 6, 0) => OutOfBounds 0
far_sum(a, 2147483647, 1) => OutOfBounds 0
ok_far_sum(a, 2, 3) => 8 0
ok_far_sum(a, 2147483647, 1) => -7 0
ok_mask(-1) => 20 0
mask_wide(15) => 20 0
mask_wide(16) => OutOfBounds 0
mask_minus(8) => 13 0
mask_minus(-1) => OutOfBounds 0
mask_param(3, 15) => 8 0
mask_param(16, 31) => OutOfBounds 0
ok_mod(4294967295u) => 20 0
mod_minus(-1) => OutOfBounds 0
ok_byte((byte)255) => 554 0
byte_past((byte)254) => 299 0
byte_past((byte)255) => OutOfBounds 0
byte_less((byte)0) => OutOfBounds 0
ok_enum() => 42 0
bytes_of(a, 5) => 11 0
bytes_of(a, 6) => OutOfBounds 0
once(a, 6) => 0 0
ok_len_first(a) => 7 0
ok_len_first(a[1:]) => -7 0
len_first_less(a[1:]) => OutOfBounds 0
moved(a) => OutOfBounds 3
moved_after(a, 4) => 6 0
moved_after(a, 5) => OutOfBounds 0
joined(a, 5, 0) => 6 0
joined(a, 5, 1) => OutOfBounds 0
ok_list() => 6 0
shrunk() => OutOfBounds 3
shrunk_by_call(9) => 2 0
shrunk_by_call(1) => OutOfBounds 0
grown() => 4 0
ref_moves(a, 4) => 6 0
ref_moves(a, 5) => OutOfBounds 0
g = 4; global_moves(a) => 11 0
g = 5; global_moves(a) => OutOfBounds 0
g = 5; two_names(a, g, got) => 6 1
g = 5; two_names(a, g, g) => OutOfBounds 0
g = 5; ref_and_global(a, g) => OutOfBounds 0
g = 5; global_and_ref(a, g) => OutOfBounds 0
G[0] = 5; ref_and_element(a, G[0], G) => OutOfBounds 0
G[1] = 5; ref_and_element(a, G[1], G) => 6 0
g = 2; ok_ref(a, g) => 18 0
R.at = 5; ok_reader(a, R) => 6 0
R.at = 6; ok_reader(a, R) => -1 0
handle_twice(n) => 2 0
handle_twice(null) => StaleHandle 0
next_one(n) => StaleHandle 3
try drop(m); new_name(n, m) => StaleHandle 0
m = try new Node; new_name(n, m) => 0 0
freed_by_other(n, m) => 1 6
m = try new Node; freed_by_other(n, n) => StaleHandle 6
n = try new Node; freed(n) => StaleHandle 0
n = try new Node; freed_by_call(n) => StaleHandle 5
n = try new Node; freed_in_loop(n) => StaleHandle 3
n = try new Node; again_after_new(n) => StaleHandle 0
in_node(m, 3) => 0 0
in_node(m, 4) => OutOfBounds 0
div_rest(7, 2) => 4 0
div(7, 0) => DivByZero 0
div_in_place(17, 5) => 3 0
div_in_place(7, 0) => DivByZero 0
ok_table() => 28 0
in_table(15) => 20 0
in_table(16) => OutOfBounds 0
in_table(-1) => OutOfBounds 0
ok_gives(99) => 20 0
past_gives(99) => OutOfBounds 0
two_callers() => OutOfBounds 20
part(a, 1, 3) => 5 0
part(a, 3, 2) => OutOfBounds 0
part(a, 0, 7) => OutOfBounds 0
while_shrinks(9) => 3 3
while_shrinks(16) => OutOfBounds 7
shift(2147483647) => 12 0
shift(-1) => OutOfBounds 0
ok_found(a, 6) => 6 0
ok_found(a, 9) => -7 0
ok_min(a, 4) => 10 0
ok_min(a, 99) => 21 0
ok_min(a, -1) => 0 0
min_late(a, 6) => 0 11
min_late(a, 7) => OutOfBounds 6
ok_max(a, -4) => 1 0
ok_max(a, 5) => 6 0
ok_max(a, 6) => -7 0
max_past(a, 6) => OutOfBounds 0
min_past(a, 9) => 6 0
min_past(a, -1) => OutOfBounds 0
ok_bits(0u) => 7 0
ok_bits(0xFFFFFFFFu) => 7 0
bits_past(1u) => 5 0
bits_past(0u) => OutOfBounds 0
bits_wide(0xFFFFFFFFFFuL) => 0 0
bits_wide(0uL) => OutOfBounds 0
ok_any(a, 2) => 4 0
ok_any(a, -1) => -7 0
found_text(a, a[5:]) => 6 0
found_text(a, a[6:]) => 1 0
found_text(a[2:2], a[2:2]) => OutOfBounds 0
ok_skip(a) => 1 0
skipped(a, 3) => OutOfBounds 0
ok_shift(-1) => 40 0
narrow(299) => 299 0
narrow(65535) => OutOfBounds 0
product(3) => 17 0
product(1073741823) => OutOfBounds 0
minus(-15) => 20 0
minus(-2147483647 - 1) => OutOfBounds 0
count_long(a, 6L) => 0 6
count_long(a, 9L) => OutOfBounds 7
chosen(16, true) => 5 0
chosen(16, false) => OutOfBounds 0
either(a, 6) => OutOfBounds 0
not_both(a, -1) => OutOfBounds 0
switched(1) => 20 0
switched(2) => OutOfBounds 0
switched(-1) => OutOfBounds 0
caught_late(a, 5) => 12 0
caught_late(a, 6) => OutOfBounds 0
len_moves() => OutOfBounds 0
len_calls() => 8 -5
copy_moves() => OutOfBounds 0
row_len() => OutOfBounds 1
g = 8; jobs() => OutOfBounds 0
n = try new Node; new_in_place(n, n.v) => DivByZero 0
slot_again(L[1]) => DivByZero 0
part_filled(G[1], G) => OutOfBounds 0
slot_pushed(L[0]) => DivByZero 0
steps(2) => 6 3
steps(5) => OutOfBounds 9
row_first(1) => 14 0
X
awk -v out="$d/want" '{ split($0, p, " => "); c = p[1]; pre = ""; if (match(c, /.*; /)) { pre = substr(c, 1, RLENGTH); c = substr(c, RLENGTH + 1) }
    split(p[2], w, " "); print NR, (w[1] ~ /^-?[0-9]/ ? "none " w[1] : w[1] " -99"), w[2] > out
    print "    got = 0; " pre "e = none; r = " c " catch (x) { r = -99; e = x; } print(" NR ", e, r, got);" }' "$d/cases" > "$d/calls"
sed -i.bak -e "/^CASES\$/{r $d/calls
d
}" "$main"
both() { CBANG_PROVE=$1 run; grep -E '^[0-9]+ ' "$d/out" > "$d/got"; cmp -s "$d/want" "$d/got" || { diff "$d/want" "$d/got"; bad "with CBANG_PROVE=$1"; }; grep -o '(code .*' "$d/err" >> "$d/versions"; }
both 0
both 1          # a version of its own, as the next is
both test       # each check that is left out is made all the same, and ends the program if it fails
[ "$(sort -u "$d/versions" | wc -l)" -eq 3 ] || bad "builds with other checks are one version"
CBANG_PROVE=say "$CB" emit "$d" 2>&1 > /dev/null | grep '^ok_' > "$d/said"
grep -v ', 0 left' "$d/said" && bad "a check stays that cannot fail"
grep ': 0 proven' "$d/said" | grep -v '^ok_\(shift\|byte\|mod\|mask\):' && bad "nothing is proven"      # those check.c sees
grep -q '^ok_shift' "$d/said" || bad "nothing is said"

# ---------- only a program that asks for it is relied on to be proven ----------
mkdir -p "$d/asks/changeable"
checks() { (unset CBANG_PROVE; [ -z "${1:-}" ] || export CBANG_PROVE=$1; "$CB" emit "$d/asks" 2> /dev/null) | sed -n '/fn_sum(/,/^}/p' | grep -c 'CB_E_BOUNDS' || true; }
echo 'int a[9]; int sum() { int s = 0; for (int i = 0; i < 9; i++) { s += try a[i]; } return s; } void init() { print(try sum()); } void tick() { }' > "$d/asks/changeable/main.cbang"
[ "$(checks) $(checks 0) $(checks 1)" = "1 1 0" ] || bad "a program that does not say so: $(checks) $(checks 0) $(checks 1) checks"
echo 'use proofs;' > "$d/asks/changeable/more.cbang"
[ "$(checks) $(checks 0) $(checks 1)" = "0 1 0" ] || bad "use proofs: $(checks) $(checks 0) $(checks 1) checks"

# ---------- a function that is copied into every call ----------
mkdir -p "$d/i/changeable"
cat > "$d/i/changeable/main.cbang" <<'X'
inline int put(byte[] row, int x, int size, int c) {
    for (int k = 0; k < size; k++) { try row[x * size + k] = (byte)(c >> (k * 8)); }
    if (size == 4) { return size; }
    return -size;
}
inline int twice(byte[] row, int x, int c) { return try put(row, x, 3, c) + try put(row, x + 1, 4, c); }
int first(byte[] row, int x) { return try put(row, x, 4, 0x01020304); }
void init() { }
void tick() {
    byte row[12];
    print("four", try first(row, 0), row[0], row[3]);
    print("three", try put(row, 3, 3, 0x050607), row[9], row[11]);
    print("both", try twice(row, 0, 0x0a0b0c0d), row[0], row[2], row[7]);
    int r = put(row, 3, 4, 0) catch 5;
    print("past", r);
    r = first(row, -1) catch 6;
    print("before", r);
    quit();
}
X
"$CB" "$d/i" --headless --ticks 1 > "$d/out" 2> "$d/err" || bad "inline does not run"
says "four 4 4 1"; says "three -3 7 5"; says "both 1 13 11 10"; says "past 5"; says "before 6"
"$CB" emit "$d/i" | grep -q 'static inline __attribute__((always_inline)) .*fn_put(' || bad "put is not always inline"
refused() {     # TEXT SAID
    printf '%s\nvoid init() { }\n' "$1" > "$d/i/changeable/main.cbang"
    if "$CB" build "$d/i" > "$d/out" 2> "$d/err"; then bad "not refused: $1"; fi
    cat "$d/err" >> "$d/out"
    says "$2"
}
refused 'inline int down(int n) { if (n < 1) { return 0; } return try down(n - 1); } void tick() { print(try down(3)); }' "calls itself"
refused 'inline void tick() { }' "does nothing for it"
refused 'inline int n; void tick() { n = 1; }' "is for functions"
refused 'extern inline int abs(int x); void tick() { }' "no body"

# ---------- a call in a loop that gets neither a view nor a handle ----------
mkdir -p "$d/plain/changeable"
cat > "$d/plain/changeable/main.cbang" <<'X'
struct Row { int n; int k; }
int total;
int twice(int x) { return x * 2; }
int sums(Row& r, const byte[] d) {
    int s = 0;
    if (r.n > len(d)) { return -1; }
    for (int i = 0; i < r.n; i++) { s += try d[i] + try twice(r.k); }
    return s;
}
void init() { Row r; r.n = 3; r.k = 1; byte d[4]; total = try sums(r, d); print("sums", total); }
void tick() { }
X
"$CB" "$d/plain" --headless --ticks 1 > "$d/out" 2> "$d/err" || bad "a plain call in a loop does not compile"
says "sums 6"

# ---------- what unsafe code can change ----------
mkdir -p "$d/unsafe/changeable"
cat > "$d/unsafe/changeable/main.cbang" <<'X'
struct S { int x; int y; }
int a[4]; int g; S s; S* p; int* kept;
void keep(int& x) { unsafe { kept = &x; } }
void change() { unsafe { *kept = 9; } }
void nine(int& x) { x = 9; }
int kept_address() { int i = 1; try keep(i); if (i < 0 || i > 3) { return -7; } unsafe { *kept = 9; } return try a[i]; }
int kept_by_call() { int i = 1; try keep(i); if (i < 0 || i > 3) { return -7; } try change(); return try a[i]; }
int through_pointer() { s.x = 1; unsafe { p = &s; try nine(p.x); } return try a[s.x]; }
int view_of_one(int[] v) { g = 1; try v[0] = 9; return try a[g]; }
int row_by_pointer() { int t[4]; unsafe { int* q = t; q[1] = 9; } return try a[t[1]]; }
void init() {
    int r = 0;
    unsafe { r = view_of_one(view(&g, 1)) catch -1; }
    print("changed", kept_address() catch -1, kept_by_call() catch -1, through_pointer() catch -1, r, row_by_pointer() catch -1);
}
void tick() { }
X
for how in 0 1 test; do
    rm -rf "$d/unsafe/binary"
    CBANG_PROVE=$how "$CB" --allow unsafe "$d/unsafe" --headless --ticks 1 > "$d/out" 2> "$d/err" || bad "unsafe changes with CBANG_PROVE=$how"
    says "changed -1 -1 -1 -1 -1"
done

# ---------- random programs, with and without ----------
# More of them: the counts, other seeds, C compilers and what each kind is, in tests/prove_run.py and prove_cases.py.
if command -v python3 > /dev/null; then
    JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN)} CC_plain=${CBANG_CC:-cc} CC_O0="sh $d/O0"
    export JOBS CC_plain CC_O0
    cat > "$d/O0" <<'X'
for a; do shift; [ "$a" != -O2 ] || a=-O0; set -- "$@" "$a"; done
exec $CC_plain "$@"
X
    fuzz() { python3 "$@" > "$d/out" 2>&1 || bad "$*"; tail -1 "$d/out"; }
    fuzz tests/prove_fuzz.py "$CB" 1 "${FUZZ:-6}" test:O0 1:plain 0:O0
    LIMIT=600 SIZE=50 fuzz tests/prove_cases.py "$CB" 2 1 test:O0 0:O0
    # The second compiler gets its own directory, including the C files.
    CB_other="$CB" KIND=gp_heap LIMIT=4 fuzz tests/prove_cases.py "$CB" 1 1 test:O0 0:O0@other
    KIND=loop SIZE=25 fuzz tests/prove_cases.py "$CB" 1 200 test:O0 0:O0 1:O0
    KIND=calls SIZE=31 fuzz tests/prove_cases.py "$CB" 1 250 test:O0 0:O0
    KIND=tick fuzz tests/prove_cases.py "$CB" 1 24 test:O0 0:O0
    KIND=bits SIZE=20 fuzz tests/prove_cases.py "$CB" 1 160 1:plain 0:O0
    ROUNDS=4 fuzz tests/prove_live.py "$CB" 1 5 test:O0 0:O0
fi
echo "proofs passed"
