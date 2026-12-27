#!/bin/sh
# 64-bit numerics, generated arithmetic, schema compatibility and migration.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-numeric.XXXXXX)
mkdir "$d/changeable"
main=$d/changeable/main.cbang
mig=$d/changeable/migrate.cbang
pid=
stop() {
    if [ -n "$pid" ]; then
        "$CB" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
        pid=
    fi
}
trap 'stop; rm -rf "$d"' EXIT
start() {
    "$CB" "$d" --headless --paused >"$d/out" 2>"$d/err" &
    pid=$!
    i=0
    until "$CB" status "$d" >/dev/null 2>&1; do
        i=$((i+1))
        if [ "$i" -gt 300 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$d/err"; exit 1; fi
        sleep .05
    done
}
has() { printf '%s\n' "$1" | grep -F -q -- "$2" || { printf 'missing %s in\n%s\n' "$2" "$1"; exit 1; }; }
reject() {
    printf 'void init() { %s } void tick() {}\n' "$1" > "$main"
    if out=$("$CB" check "$d" 2>&1); then echo "unexpectedly accepted: $1"; exit 1; fi
    has "$out" "$2"
}

reject 'long z = 0; long v = 3L / z;' 'integer division can fail'
reject 'long z = 0; long v = 3; v %= z;' 'integer remainder can fail'
reject 'int v = 0; v += 3L;' 'cannot store long into int'
reject 'float f = 0.1d;' 'double'
reject 'long x = 2147483648;' 'does not fit in int'
reject 'int x = 0 - 2147483648;' 'does not fit in int'
reject 'int x = -2147483649;' 'does not fit in int'
reject 'long x = 9223372036854775808L;' 'does not fit in long'
reject 'long x = -9223372036854775809L;' 'does not fit in long'
reject 'long x = 0x10000000000000000L;' '1 to 16 digits'
reject 'long x = 4294967296;' 'does not fit in int'
reject 'int a[2]; print(a[(int)4294967298L]);' 'outside the array'

# Each product rounds down by 1. On arm64 gcc used to fuse the subtraction
# into it, giving 1 where a constant or the light build gave 0.
cat > "$main" <<'X'
float f = 4097.0;
double d = 134217729d;
const float F = 4097.0 * 4097.0 - 16785408.0;
const double D = 134217729d * 134217729d - 18014398777917440d;
void init() {
    print("round", F, f * f - 16785408.0, D, d * d - 18014398777917440d);
}
void tick() {}
X
for light in 0 1; do
    out=$(CBANG_LIGHT=$light "$CB" "$d" --headless --ticks 1)
    has "$out" 'round 0 0 0 0'
done

cat > "$main" <<'X'
const int MIN32 = -2147483648;
const long MIN = -9223372036854775808L;
const long MAX = (1L << 63) - 1;
const long MASK = 0xFFFFFFFFFFFFFFFFL;
const double EXACT = 16777216.0d + 1;
const float NEXT = 16777217.000001 + 0.0;
const float LARGEST = 3.40282347e38;
struct Pair { byte tag; double f = EXACT + 0.25d; long n = MAX; }
long read(const long[] a) { return try a[1]; }
void init() {
    int long = 5;
    int double = 7;
    print("limits", MIN32, -2147483648, (int)0x80000000, 2147483647, 2147483648u, 2147483648L);
    print("names", (long) - 1, double, 0xFFFFFFFF, (int)16777217.0);
    // Round once to float, even next to a midpoint or at the largest finite value.
    print("literals", (int)NEXT, (int)16777217.000001, float_bits(LARGEST), float_bits(3.40282347e38));
    Pair local;
    Pair@ obj = try new Pair;
    print("defaults", local.f, local.n, try obj.f, try obj.n);
    long a[] = { 1, MAX, MIN };
    long x = try read(a);
    long y = x + 1;
    print("wrap", y, -y, y / -1, y % -1, abs(y), x * 2, ~MASK);
    print("shift", 1L << 64, 1L << -1, MIN >> 63, MIN >> 64, 1 << 32);
    x++; x--; x >>= 32; x <<= 3; x &= 0xFFFFFFFFL; x |= 1; x ^= 4; x -= 1; x *= 2; x /= 2L; x %= 100;
    print("compound", x);
    long z = 0;
    print("caught", y / z catch 44L, 99 % z catch 55, 99 / (int)z catch 66L);
    double d = EXACT;
    d += 0.25d;
    print("double", d, sqrt(4.0d), pow(2, 40.0d), (int)(2147483646.75d), (long)(d * 2));
    print("mixed", (true ? 4294967296L : 0) + 1.0, d > 16777217L, 0xFFFFFFFFL > 0);
    double inf = 1.0d / 0.0d;
    print("casts", (long)inf, (long)(-inf), (long)(inf - inf), (int)inf, (int)MAX, (byte)MAX, (float)1.0e100d > 1.0);
    switch (y) { case 0: print("wrong"); case MIN: print("minimum"); }
    fill(a, MAX); print("array", try read(a));
}
void tick() {}
X
out=$("$CB" "$d" --headless --ticks 1)
has "$out" 'limits -2147483648 -2147483648 -2147483648 2147483647 2147483648 2147483648'
has "$out" 'names 4 7 -1 16777216'
has "$out" 'literals 16777218 16777218 2139095039 2139095039'
has "$out" 'defaults 16777217.25 9223372036854775807 16777217.25 9223372036854775807'
has "$out" 'wrap -9223372036854775808 -9223372036854775808 -9223372036854775808 0 -9223372036854775808 -2 0'
has "$out" 'shift 1 -9223372036854775808 -1 -9223372036854775808 1'
has "$out" 'compound 92'
has "$out" 'caught 44 55 66'
has "$out" 'double 16777217.25 2 1099511627776 2147483646 33554434'
has "$out" 'mixed 4294967297 true true'
has "$out" 'casts 9223372036854775807 -9223372036854775808 0 2147483647 -1 255 true'
has "$out" 'minimum'
has "$out" 'array 9223372036854775807'

cat > "$main" <<'X'
int n = 41;
void init() {}
void tick() { n++; }
X
export CBANG_TEST_FLOOR=18
start
unset CBANG_TEST_FLOOR
cat > "$main" <<'X'
int n;
void init() {}
void tick() { long x = 4294967297L; n += (int)x; }
X
"$CB" apply "$d" --quick
echo 'struct New { double a[2]; }' >> "$main"
if out=$("$CB" apply "$d" --quick 2>&1); then echo "old floor accepted wide schema"; exit 1; fi
has "$out" '64-bit memory needs a newer cbang'
"$CB" step "$d" 1
has "$("$CB" dump "$d")" 'n = 42'
stop

cat > "$main" <<'X'
int n = 41;
struct Pair { int value = 23; }
Pair@ p;
void init() { p = try new Pair; }
void tick() {}
X
start
cat > "$main" <<'X'
long n;
double r = 123456789.125d;
long data[2];
struct Pair { long value; double f = 0.125d; }
Pair@ p;
void init() {}
void tick() { data[1] = (long)n + try p.value; r += try p.f; }
X
if "$CB" apply "$d" --quick >"$d/refusal" 2>&1; then echo 'missing migration accepted'; exit 1; fi
cat > "$mig" <<'X'
migrate Pair(old, new) { new.value = old.value; }
migrate state(old, new) { new.n = old.n + 4294967296L; }
X
"$CB" apply "$d" --quick
"$CB" step "$d" 1
out=$("$CB" dump "$d")
has "$out" 'n = 4294967337'
has "$out" 'r = 123456789.25'
has "$out" '4294967360'
sed 's/long data\[2\]/long data[3]/;s/long n;/double n;/' "$main" > "$d/new"
mv "$d/new" "$main"
echo 'migrate state(old, new) { new.n = 99; new.n = try old.n / (old.n - old.n); }' > "$mig"
if out=$("$CB" apply "$d" --quick 2>&1); then echo 'failed migration accepted'; exit 1; fi
has "$out" 'DivByZero'
has "$("$CB" dump "$d")" 'n = 4294967337'
echo 'migrate state(old, new) { new.n = old.n + 0.5d; }' > "$mig"
"$CB" apply "$d" --quick
out=$("$CB" dump "$d")
has "$out" 'n = 4294967337.5'
has "$out" 'r = 123456789.25'
has "$out" '4294967360'
cat > "$main" <<'X'
int n;
void init() {}
void tick() {}
X
echo 'migrate state(old, new) { new.n = (int)(old.n - 4294967296d); }' > "$mig"
"$CB" apply "$d" --quick
has "$("$CB" dump "$d")" 'n = 41'
stop

# uint, ulong, short, ushort and sbyte
for decl in 'const long N = 1uL;' 'long n = 0xFFFFFFFFFFFFFFFFuL;' 'const long L[] = { 1uL };'; do
    printf '%s void init() {} void tick() {}\n' "$decl" > "$main"
    if out=$("$CB" check "$d" 2>&1); then echo "unexpectedly accepted: $decl"; exit 1; fi
    has "$out" 'long'
done
reject 'uint u = 1; int i = 1; print(u + i);' 'no common type'
reject 'uint u = 1; int i = u;' 'uint'
reject 'int i = 1; uint u = i;' 'int'
reject 'uint u = -1;' 'int'
reject 'uint u = 4294967296u;' 'does not fit in uint'
reject 'ulong u = 18446744073709551616uL;' 'does not fit in ulong'
reject 'short s = 32768;' 'int'
reject 'ushort s = -1;' 'int'
reject 'sbyte s = 128;' 'int'
reject 'uint z = 0; print(5u / z);' 'integer division can fail'
reject 'uint u = 5; print(u < -1);' 'no common type'
cat > "$main" <<'X'
const uint BASIS = 2166136261u;
const ulong TOP = 0x8000000000000000uL;
const uint ALL = 0xFFFFFFFF;
const ulong LOW = 0xFFFFFFFF;
const ulong WIDE = ALL;
const ulong VALUES[] = { ALL };
ulong wideDefault = ALL;
const long COUNT = ALL + 1L;
const long DELTA = 1L - ALL;
struct Small { sbyte a = -5; short b = -300; ushort c = 65535; uint d = 4000000000u; ulong e = 18446744073709551615uL; short row[3]; }
Small one; Small many[3];
ushort text[8]; uint hashes[4]; ulong big; short n16 = 7;
int short;
uint hash(const byte[] s) {
    uint h = BASIS;
    for (int i = 0; i < len(s); i++) { h ^= try s[i]; h *= 16777619; }
    return h;
}
long total(const ushort[] v) { long t = 0; for (int i = 0; i < len(v); i++) { t += try v[i]; } return t; }
void init() {
    short = 3;
    print("defaults", one.a, one.b, one.c, one.d, one.e, many[2].b);
    ulong low = 0xFFFFFFFF;
    print("hex", LOW, low, TOP & 0xFFFFFFFF, 0x80000000 == 2147483648uL, (ulong)0xFFFFFFFF);
    print("hash", try hash("hello"), BASIS, TOP, ALL);
    switch (WIDE) { case ALL: print("widened", WIDE, VALUES[0], wideDefault, (long)ALL); }
    print("mixed", COUNT, ALL + 1L, DELTA, 1L - ALL);
    uint u = 1; u -= 2; print("wrap", u, u + 2, u * 2, -5u, ~0u, u / 2, u % 10, u >> 28, u << 4, 1u << 33);
    ulong w = 0; w -= 1; print("wide", w, w / 3, w >> 60, w % 10, (long)w, TOP > 1, TOP / 2 > 1uL);
    int slots[] = {10, 20, 30, 40};
    print("folded", (ALL << 1) >> 31, slots[(int)((ALL << 1) >> 31)]);
    switch (1uL) { case TOP >> 63: print("unsigned case"); }
    print("compare", u > 5, 5u < u, 0x80000000u > 1, (int)0x80000000u < 1, u == ALL);
    text[0] = 65535; text[1] = (ushort)65537; try text[short] = (ushort)-1; text[0] += 2;
    print("ushort", text[0], text[1], text[3], try total(text));
    one.a = (sbyte)200; one.b = (short)40000; one.a -= 100; one.b >>= 1; one.c <<= 1; one.c |= 1;
    print("small", one.a, one.b, one.c, one.a * one.b, one.c + 1);
    print("cast", (uint)-1, (uint)3.9, (uint)(-2.0d), (uint)1e20d, (ulong)1e30d, (long)u, (double)ALL, (double)w, (float)w, (int)(uint)7, (ulong)u);
    byte b = 200; ushort s = 50000; u = b; u += s; u = u | b; print("widen", u, (long)u + 1, u + 0.5d);
    switch (u) { case 0u: print("no"); case 50200: print("no"); case 50392, 0xFFFFFFFF: print("switch"); default: print("no", u); }
    try hashes[u & 3u] = u; print("index", hashes[0], abs(-3));
    big = TOP + 5;
}
void tick() {}
X
start
out=$(cat "$d/out" "$d/err")
has "$out" 'defaults -5 -300 65535 4000000000 18446744073709551615 -300'
has "$out" 'hex 4294967295 4294967295 0 true 18446744073709551615'
has "$out" 'hash 1335831723 2166136261 9223372036854775808 4294967295'
has "$out" 'widened 4294967295 4294967295 4294967295 4294967295'
has "$out" 'mixed 4294967296 4294967296 -4294967294 -4294967294'
has "$out" 'wrap 4294967295 1 4294967294 4294967291 4294967295 2147483647 5 15 4294967280 2'
has "$out" 'wide 18446744073709551615 6148914691236517205 15 5 -1 true true'
has "$out" 'folded 1 20'
has "$out" 'unsigned case'
has "$out" 'compare true true true true true'
has "$out" 'ushort 1 1 65535 65537'
has "$out" 'small 100 -12768 65535 -1276800 65536'
has "$out" 'cast 4294967295 3 0 4294967295 18446744073709551615 4294967295 4294967295 1.8446744073709552e+19 1.84467e+19 7 4294967295'
has "$out" 'widen 50392 50393 50392.5'
has "$out" 'switch'
has "$out" 'index 50392 3'
has "$("$CB" dump "$d")" 'big = 9223372036854775813'
has "$("$CB" dump "$d")" 'b = -12768'
sed -i.bak 's/^short text\|^ushort text\[8\];/byte front; ushort text[9];/; s/short row\[3\]; }/ushort more = 9; short row[4]; }/' "$main" && rm "$main.bak"
"$CB" apply "$d" --quick
out=$("$CB" dump "$d")
has "$out" 'big = 9223372036854775813'
has "$out" 'more = 9'
has "$out" 'b = -12768'
has "$out" '[1, 1, 0, 65535'
stop
echo 'numbers passed'
