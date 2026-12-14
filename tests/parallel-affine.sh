#!/bin/sh
# Run from the repo root with CBANG set to the compiler under test.
set -eu
CB=${CBANG:-"$PWD/cbang"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cbang-affine.XXXXXX")
trap 'rm -rf "$T"' EXIT
mkdir "$T/changeable"
src="$T/changeable/main.cbang"

cat > "$src" <<'X'
const int N = 4096;
const int W = 3;
int pairs[2 * N];
int triples[W * N];
int shifted[N + 1];
int rev[N];
struct Row { int a[2]; }
Row rows[2 * N];

void pair(int j, int value) {
    int base = j << 1;
    try pairs[base] = value;
    try pairs[1 + base] = pairs[j + j] + 1;
}
void put(int[] dst, int v) { try dst[1] = v; }
void init() { }
void tick() {
    int n = N;
    parallel for (int i = 0; i < n; i++) {
        try pair(i, i);
        try pairs[2 * i + 1] += pairs[i * 2];
        try shifted[i + 1] = i;
        try rev[N - 1 - i] = i;
        try put(rows[2 * i].a, i);
        try rows[2 * i + 1].a[0] = rows[2 * i].a[1];
    }
    parallel for (int i = -1; i < N - 1; i++) {
        int at = W * (i + 1);
        try triples[at] = i;
        try triples[at + 1] = triples[at] + 1;
        try triples[at + 2] = triples[at + 1] + 1;
    }
    for (int i = 0; i < n; i++) {
        if (try pairs[2 * i] != i || try pairs[2 * i + 1] != 2 * i + 1) { return; }
        if (try triples[3 * i + 2] != i + 1 || try shifted[i + 1] != i) { return; }
        if (try rev[i] != N - 1 - i || try rows[2 * i + 1].a[0] != i) { return; }
    }
    print("affine results correct");
}
X
for threads in 1 4; do
    CBANG_THREADS="$threads" "$CB" "$T" --headless --ticks 1 > "$T/out" 2>&1 || { cat "$T/out"; exit 1; }
    grep -q 'affine results correct' "$T/out" || { cat "$T/out"; exit 1; }
done

reject() {
    cat > "$src" <<X
int a[64];
int n;
void init() { }
void store(int j) { try a[2 * j] = 1; }
void reassign(int j) { j = 0; try a[j] = 1; }
void indirect(int j) { try store(0); try a[2 * j] = 2; }
void tick() {
    parallel for (int i = ${2:-0}; i < ${3:-32}; i++) { $1 }
}
X
    if "$CB" check "$T" > "$T/out" 2>&1 || ! grep -Eq "(reads|writes) the global 'a'" "$T/out"; then
        echo "Expected a parallel conflict in $1"
        cat "$T/out"
        exit 1
    fi
}
reject 'try a[2*i] = 1; try a[2*i + 2] = 2;'
reject 'try a[2*i] = a[2*i - 2];'
reject 'try a[2*i + 1] = 1; try a[i] = 1;'
reject 'try a[i*i] = 1;'
reject 'try a[i - i] = 1;'
reject 'try a[(int)(byte)i] = 1;' 0 512
reject 'int j = i; j = 0; try a[2*j] = 1;'
reject 'try store(i); try store(i + 1);'
reject 'try store(i); try a[2*i] += a[2*i + 2];'
reject 'try reassign(i);'
reject 'try indirect(i);'
reject 'try store(i); fill(a, 0);'
reject 'try a[i * 0x40000000] = 1;' 0 5
reject 'try a[2*i] = 1;' '-2147483647' 3
reject 'try a[4*i] = 1;' 0 n
# The final offset can wrap onto an earlier job even with a distinct base.
reject 'try a[3*i] = 1; try a[3*i + 1] = 2;' 0 1431655766
echo "parallel affine tests passed"
