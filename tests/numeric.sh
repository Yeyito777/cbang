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
reject 'long x = 9223372036854775808L;' 'does not fit in long'
reject 'long x = -9223372036854775809L;' 'does not fit in long'
reject 'long x = 0x10000000000000000L;' '1 to 16 digits'
reject 'long x = 4294967296;' 'does not fit in int'
reject 'int a[2]; print(a[(int)4294967298L]);' 'outside the array'

cat > "$main" <<'X'
const long MIN = -9223372036854775808L;
const long MAX = (1L << 63) - 1;
const long MASK = 0xFFFFFFFFFFFFFFFFL;
const double EXACT = 16777216.0d + 1;
struct Pair { byte tag; double f = EXACT + 0.25d; long n = MAX; }
long read(const long[] a) { return try a[1]; }
void init() {
    int long = 5;
    int double = 7;
    print("names", (long) - 1, double, 0xFFFFFFFF, (int)16777217.0);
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
has "$out" 'names 4 7 -1 16777216'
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
echo '64-bit numbers passed'
