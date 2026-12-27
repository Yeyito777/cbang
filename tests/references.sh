#!/bin/sh
# Parameters `T& x`: the caller's own.
# Run from the repo root with CBANG=/absolute/path sh tests/references.sh.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-references.XXXXXX")
mkdir "$d/changeable"
main=$d/changeable/main.cbang
trap 'rm -rf "$d"' EXIT
END=' void init() {} void tick() {'
reject() {
    printf '%s\n' "$2$END ${3:-} }" >"$main"
    if "$CB" check "$d" >"$d/result" 2>&1 || ! grep -q -- "$1" "$d/result"; then
        echo "wanted: $1"; cat "$main" "$d/result"
        exit 1
    fi
}
S='struct S { int a; } void set(int& n) { n = 1; } int get(const int& n) { return n; }'
reject 'refers to something in memory' "$S" 'try set(3);'
reject 'refers to something in memory' "$S" 'int x; try set(x + 1);'
reject 'must be int&, not byte' "$S" 'byte x; try set(x);'
reject 'must be int\[\], not int' 'void f(int[] a) { } void g(int& v) { try f(v); }'
reject 'const and cannot be written' "$S void g(const int[] v) { try set(v[0]); }"
reject "'v' is const" "$S void g(const int& v) { try set(v); }"
reject "'v' is const" "$S void g(const S& v) { v.a = 1; }"
reject "'T' is constant" "$S const int T[] = { 1 };" 'try set(T[0]);'
reject 'can fail' "$S" 'int x; set(x);'
reject 'can fail' "$S void g(int[] v, int i) { set(v[i]); }"
reject 'int&.*only as a function parameter' 'int& f() { return 1; }'
reject 'int&.*only as a function parameter' 'struct R { int& a; }'
reject 'int&.*only as a function parameter' "$S" 'int x; int& y = x;'
reject 'byte\[\] data' 'void load(byte data[]) {}'
reject 'const byte\[\] data' 'void load(const byte data[]) {}'
reject 'const float&' 'void scale(const float factor) {}'
reject 'S@\[\] values' 'struct S {} void scan(S@ values[]) {}'
reject 'bool name\[N\]' 'bool[] flags;'
reject "assign to 'x'" "$S" 'int x = 0; parallel for (int i = 0; i < 4; i++) { try set(x); }'
reject "'i' is read-only" "$S int z[9];" 'parallel for (int i = 0; i < 4; i++) { try set(i); try z[i] = 1; }'
reject "writes the global 'z'" "$S int z[9];" 'parallel for (int i = 0; i < 4; i++) { try set(z[0]); }'
reject 'only its own object' "$S void g(S@& q) { try q.a = 1; }" 'parallel for (S@ o in S) { S@ p = o; try g(p); }'

cat >"$main" <<'CB'
struct Rd { int pos; int bits; byte pad[4]; }
struct M { Rd r; int n; M@ next; }
generic(T) void swap(T& a, T& b) { T t = a; a = b; b = t; }
instantiate swap(int) as swap_i;
instantiate swap(M@) as swap_m;
Rd g; M@ m; M@ other; int grid[3][4]; Rd many[*]; int out[16];
int next(const byte[] d, Rd& r) { int v = try d[r.pos]; r.pos += 1; try skip(r); return v; }
void skip(Rd& r) { r.bits++; try add(r.pad[1], 2); }
void add(byte& b, int n) { b = (byte)(b + n); }
int peek(const Rd& r) { return r.pos * 100 + r.bits; }
void set(Rd& r) { Rd z; z.pos = 7; r = z; }
void whole(int& n) { switch (n) { case 3: n = 30; default: n = -1; } }
void bad(Rd& r, int k) { try add(r.pad[k], 1); }
void late(M@& x) { try free x; try x.n = 1; }
void init() { m = try new M; try push(many, g); try push(many, g); }
void tick() {
    Rd r;
    int s = 0;
    for (int i = 0; i < 3; i++) { s += try next("abc", r); }
    out[0] = s; out[1] = try peek(r); out[2] = r.pad[1];
    s = try next("abc", g); out[3] = g.pos;
    s = try next("xyz", m.r); out[4] = try m.r.pos;
    int k = 2; try grid[k][1] = 5; try swap_i(grid[k][1], out[5]);
    try set(many[1]); out[6] = try many[1].pos;
    try whole(k); out[7] = k; k = 3; try whole(k); out[8] = k;
    bad(r, 9) catch (e) { if (e == OutOfBounds) { out[9] = 1; } }
    parallel for (int i = 0; i < 3; i++) { try bump(grid[i][3], i); }
    out[10] = grid[2][3];
    unsafe { out[11] = through(&r); }
    try swap_m(m, other); if (m == null) { out[12] = try other.r.pos; }
    late(other) catch (e) { if (e == StaleHandle) { out[13] = 1; } }
    try next("abc", m.r) catch (e) { if (e == StaleHandle) { out[14] = 1; } }
    for (int i = 0; i < 16; i++) { print(try out[i]); }
    quit();
}
void bump(int& a, int i) { a += i; }
unsafe int through(Rd* p) { p.pos = 4; twice(p.pos); twice(*(&p.pos)); return p.pos; }
unsafe void twice(int& n) { n *= 2; int* q = &n; *q += 1; }
CB
sed -i.old 's/try next("abc", m.r) catch (e)/next("abc", m.r) catch (e)/' "$main"
got=$("$CB" --headless --quiet --allow unsafe "$d" | tr '\n' ' ')
[ "$got" = "294 303 6 1 1 5 7 -1 30 1 2 19 1 1 1 0 " ] || { echo "references: $got"; exit 1; }
# A view still carries its length. A reference beside it passes just the address.
"$CB" emit "$d" > "$d/out.c"
grep -Eq 'fn_next\(CbCtx \*c, CbSlice [^,]+, void \* *[^,]+\)' "$d/out.c" || { echo "expected one view and one pointer"; exit 1; }

# Keep the checked handle lookup unhinted. Hinting this jump slows
# AnyCraft's mixer on older Xeons. The stale-handle cases above must still fire.
grep -Eq 'cb_object\(c, [^;]*; if \(!__p[0-9]+\)' "$d/out.c" || { echo "expected plain handle check"; exit 1; }

# References can alias each other and the view, also in a light build.
cat >"$main" <<'CB'
int change(int& dst, const int& src, const int[] v) {
    dst += len(v);
    return src + try v[1];
}
void init() {
    int a[3];
    a[1] = 5;
    print(try change(a[1], a[1], a), a[1]);
}
void tick() { quit(); }
CB
for light in 0 1; do
    got=$(CBANG_LIGHT=$light "$CB" --headless --quiet "$d")
    [ "$got" = "16 8" ] || { echo "aliased references (light=$light): $got"; exit 1; }
done
# A caught initializer leaves a record with its defaults, also in the handler.
cat >"$main" <<'CB'
struct Cell { int n = 8; }
struct Pair { Cell data[2]; }
Pair broken() { fail OutOfBounds; }
Cell cells[*];
Pair missing() { Pair p; p.data[0] = try cells[0]; return p; }
void add(int& n) { n++; }
void init() {
    Pair p = broken() catch { try add(p.data[0].n); }
    Pair q = missing() catch (e) { if (e == OutOfBounds) { try add(q.data[1].n); } }
    print(p.data[0].n, p.data[1].n, q.data[0].n, q.data[1].n);
}
void tick() { quit(); }
CB
for light in 0 1; do
    got=$(CBANG_LIGHT=$light "$CB" --headless --quiet "$d")
    [ "$got" = "9 8 8 9" ] || { echo "caught record initializer (light=$light): $got"; exit 1; }
done
echo "references: ok"
