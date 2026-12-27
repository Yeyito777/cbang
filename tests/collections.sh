#!/bin/sh
# Run from the repo root with CBANG=/absolute/path sh tests/collections.sh.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-collections.XXXXXX")
mkdir "$d/changeable"
main=$d/changeable/main.cbang
cleanup() {
    if [ -n "${pid:-}" ]; then
        "$CB" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || cat "$d/log"
    fi
    rm -rf "$d"
}
trap cleanup EXIT
reject() {
    printf '%s\n' "$2" >"$main"
    if "$CB" check "$d" >"$d/result" 2>&1 || ! grep -q "$1" "$d/result"; then
        cat "$main" "$d/result"
        exit 1
    fi
}
reject 'first dimension' 'void init() { int x[*]; } void tick() {}'
reject 'first dimension' 'struct S { int x[*]; } void init() {} void tick() {}'
reject 'outside the array' 'int x[2][3]; void init() { x[0][3] = 4; } void tick() {}'
reject 'in all dimensions' 'int x[50000][50000]; void init() {} void tick() {}'
reject 'contains itself' 'struct S { S x[2][3]; } void init() {} void tick() {}'
reject 'indexing can fail' 'int x[*]; void init() { x[0] = 4; } void tick() {}'
reject 'push can fail' 'int x[*]; void init() { push(x, 4); } void tick() {}'
reject 'needs int' 'int x[*]; void init() { try push(x, false); } void tick() {}'
reject 'cannot push or resize' 'int x[*]; void f() { try resize(x, 1); } void init() {} void tick() { parallel { try f(); print(3); } }'
reject 'every job shares' 'int x[*]; void init() {} void tick() { parallel for (int i=0; i<5; i++) { try push(x, i); } }'
reject 'every job shares' 'int x[5][5]; void init() {} void tick() { parallel for (int i=0; i<5; i++) { try x[0][i] = i; } }'
reject 'outside the job' 'int x[*]; void init() {} void tick() { parallel for (int i=0; i<5; i++) { try x[i] = x[i+1]; } }'
reject 'const' 'void edit(const int[] a) { try a[0] = 1; } void init() {} void tick() {}'

# Partial copy evaluates its offset before selecting the source row.
cat >"$main" <<'CB'
int rows[2][1];
int cursor;
int next() { cursor++; return cursor - 1; }
void init() {
    rows[1][0] = 7;
    int n = try copy(rows[0], next(), rows[next()], 0, 1);
    print(n, rows[0][0], cursor);
}
void tick() {}
CB
"$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -Fqx '1 7 2' "$d/result" || { cat "$d/result"; exit 1; }

# Elements of computed views still have storage, with the original permissions.
reject 'view is const' 'void set(int& x) { x = 9; } void f(const int[] v) { try set((v[:] catch v)[0]); } void init() {} void tick() {}'
cat >"$main" <<'CB'
int a[2];
const int rows[2][3] = { { 1, 2, 3 }, { 4, 5, 6 } };
void bump(int& x) { x++; }
void init() {
    try copy(a, (try rows[:])[1][1:]);
    try bump((a[1:] catch a)[0]);
    print(a[0], a[1]);
}
void tick() {}
CB
"$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -Fqx '5 7' "$d/result" || { cat "$d/result"; exit 1; }

# A slice of a grid starts a whole number of rows into the grid.
cat >"$main" <<'CB'
byte grid[3][2][4];
void init() {
    grid[1][0][0] = 7;
    try (try grid[1:])[1][1][2] = 9;
    print(try (try grid[1:])[0][0][0], grid[2][1][2]);
}
void tick() {}
CB
"$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -Fqx '7 9' "$d/result" || { cat "$d/result"; exit 1; }

# Indexing a computed view must select the row just once, for reads and writes.
cat >"$main" <<'CB'
int rows[*][2];
int fallback[1];
int cursor;
int next_row() { cursor++; return cursor - 1; }
void init() {
    try resize(rows, 1);
    try rows[0][1] = 42;
    int x = (rows[next_row()][:] catch fallback)[1] catch -1;
    try (rows[next_row()][:] catch fallback)[0] = 7;
    print(x, cursor, fallback[0]);
}
void tick() {}
CB
"$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -Fqx '42 2 7' "$d/result" || { cat "$d/result"; exit 1; }

cat >"$main" <<'CB'
int numbers[*];
void init() {
    try push(numbers, 51);
    resize(numbers, 800000) catch (e) { print(e, len(numbers), try numbers[0]); }
}
void tick() {}
CB
CBANG_BUDGET=5000 "$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -q 'OutOfBudget 1 51' "$d/result" || { cat "$d/result"; exit 1; }
CBANG_MEM_MB=1 "$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -q 'OutOfMemory 1 51' "$d/result" || { cat "$d/result"; exit 1; }

# After protection, 499 units buy 166 three-unit rows. Catching the
# failed growth must still roll back count and leave only the reserve.
cat >"$main" <<'CB'
struct Row { int data[32]; }
Row rows[*];
int count;
bool handled;
void init() {}
void grow() {
    count = 4000;
    resize(rows, count) catch (e) { handled = e == OutOfBudget; }
}
void tick() {
    bool failed;
    phase(50) grow() protect(count) catch (e) { failed = e == OutOfBudget; }
    print("after", handled, failed, count, len(rows), budget_left());
}
CB
CBANG_BUDGET=1002 "$CB" "$d" --headless --ticks 1 >"$d/result" 2>&1
grep -Fxq 'after true true 0 0 501' "$d/result" || { cat "$d/result"; exit 1; }

cat >"$main" <<'CB'
enum Color { Red, Blue }
struct Cell { int n = 5; Color color; int points[2][2]; }
Cell cells[*];
Cell cube[2][3][4];
int rows[*][2];
int values[*];
int score;
void expand(int[] row) {
    try resize(rows, 2050);
    try row[1] = 71;
}
void init() {
    Cell local[2][2];
    try push(cells, local[1][0]);
    try cells[0].color = Blue;
    try cells[0].points[1][1] = 41;
    try resize(cells, 2);
    try cells[1].n = 77;
    try resize(cells, 1);
    try resize(cells, 2);
    cube[1][2][3].n = 29;
    try resize(rows, 1);
    try expand(rows[0]);
    try resize(values, 5);
    parallel for (int i=0; i<5; i++) { try values[i] = i; try rows[i][0] = i * 2; }
    try push(values, values[4]);
    resize(values, -1) catch (e) { if (e == OutOfBounds) { score += 1; } }
    int col = 4;
    score += cube[0][0][col].n catch 4;
    score += values[6] catch 8;
    score += len(rows[2050]) catch 16;
}
void tick() {
    print(score, len(values), try values[5], len(cells), try cells[0].n, try cells[1].n,
          try cells[0].color, try cells[0].points[1][1], cube[1][2][3].n, try rows[0][1], try rows[4][0]);
}
CB
CBANG_MEM_MB=1 "$CB" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
i=0
until "$CB" status "$d" >/dev/null 2>&1; do
    i=$((i+1))
    if [ "$i" -gt 400 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$d/log"; exit 1; fi
    sleep 0.05
done
step() {
    "$CB" step "$d" 1 >/dev/null
    grep -Fqx "$1" "$d/log" || { cat "$d/log"; "$CB" errors "$d"; exit 1; }
}
step '29 6 4 2 5 5 Blue 41 29 71 8'
"$CB" dump "$d" | grep -Fq 'values = [0, 1, 2, 3, 4, 4]'
sed 's/rows\[\*\]\[2\]/rows[*][1000]/' "$main" >"$d/large"
mv "$main" "$d/original"
mv "$d/large" "$main"
if "$CB" apply "$d" --quick >"$d/result" 2>&1 || ! grep -q 'exceed the memory limit' "$d/result"; then
    cat "$d/result"; exit 1
fi
mv "$d/original" "$main"
sed -e 's/Red, Blue/Blue, Red/' -e 's/int n = 5;/int n = 5; int extra = 13;/' \
    -e 's/points\[2\]\[2\]/points[2][5]/' -e 's/cube\[2\]\[3\]\[4\]/cube[3][4][6]/' \
    -e 's/rows\[\*\]\[2\]/rows[*][3]/' -e 's/print(score,/print(cube[2][3][5].extra, try cells[1].extra, score,/' \
    "$main" >"$d/new"
mv "$d/new" "$main"
echo 'migrate Cell(old, new) { if (old.points[1][1] == 41) { fail OutOfBounds; } }' >"$d/changeable/migrate.cbang"
if "$CB" apply "$d" --quick >"$d/result" 2>&1 || ! grep -q 'returned Error OutOfBounds' "$d/result"; then
    cat "$d/result"; exit 1
fi
echo 'migrate Cell(old, new) { new.n = old.n + 1; }' >"$d/changeable/migrate.cbang"
"$CB" apply "$d" --quick
step '13 13 29 6 4 2 6 6 Blue 41 30 71 8'
echo 'float values[*]; void init() {} void tick() {}' >"$main"
if "$CB" apply "$d" --quick >"$d/result" 2>&1 || ! grep -q 'changed type' "$d/result"; then
    cat "$d/result"; exit 1
fi
echo 'collections passed'
