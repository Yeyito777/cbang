#!/bin/sh
# A checked frame larger than a default main thread, also offered to an
# older holder after the large build has already entered the cache.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d)
pid=
cleanup() {
    if [ -n "$pid" ]; then "$cb" quit "$d" >/dev/null 2>&1 || true; wait "$pid" || true; fi
    rm -rf "$d"
}
trap cleanup EXIT
mkdir "$d/changeable"
cat > "$d/changeable/main.cbang" <<'CB'
void init() {}
void tick() {}
CB
CBANG_TEST_FLOOR=15 "$cb" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
i=0
until "$cb" status "$d" >/dev/null 2>&1; do
    kill -0 "$pid" || { cat "$d/log"; exit 1; }
    i=$((i+1)); [ "$i" -lt 500 ] || exit 1
    sleep .02
done
cat > "$d/changeable/main.cbang" <<'CB'
void init() {}
int sum;
void tick() {
    int a[4000000];
    int i = rand() & 65535;
    try a[i] = 33;
    try sum += a[rand() & 65535];
    print("large frame", try a[i]);
}
CB
"$cb" build "$d"
if "$cb" check "$d" >"$d/check" 2>&1; then echo "oversized cached build accepted on a legacy holder"; exit 1; fi
grep -q 'KB of stack' "$d/check" || { cat "$d/check"; exit 1; }
"$cb" quit "$d"
wait "$pid"
pid=
"$cb" "$d" --headless --ticks 1 >"$d/log" 2>&1
grep -q 'large frame.*33' "$d/log" || { cat "$d/log"; exit 1; }

# Scratch space of a function that a recursion calls, itself or through another, is not in every level of
# it: gcc inlined it, and the bound was 18 MB. The same function called from outside is left alone.
rm -rf "$d/changeable" "$d/binary"
mkdir "$d/changeable"
cat > "$d/changeable/main.cbang" <<'CB'
int total;
int seed = 7;
int scratch(int n) {
    int a[4096];
    for (int i = 0; i < 4096; i++) { try a[i] = i * n + seed; }
    int s = 0;
    for (int i = 0; i < 4096; i += 3) { s += try a[(i * 7 + n) & 4095]; }
    return s;
}
int part(int n) { return (try scratch(n)) + 1; }
int walk(int n) {
    if (n <= 0) { return 0; }
    int near[512];
    for (int i = 0; i < 512; i++) { try near[i] = i ^ n; }
    int s = 0;
    if ((n & 1) == 1) { s = try part(n); }
    s += try near[(s + n) & 511];
    return s + try walk(n - 1);
}
void init() {}
void tick() { total = try walk(20); print("walked", total); }
CB
CBANG_JOBS=1 "$cb" "$d" --headless --ticks 1 >"$d/log" 2>&1
grep -q '^walked 279669728$' "$d/log" || { cat "$d/log"; exit 1; }
bound=$(sed -n 's/^stack=//p' "$d"/binary/*.meta)
[ "$bound" -gt 2000000 ] && [ "$bound" -lt 4000000 ] || { echo "scratch space is in every level of a recursion: $bound bytes"; exit 1; }
"$cb" emit "$d" | grep -q '__attribute__((noinline)) .*fn_scratch(' || { echo "scratch can be inlined into walk"; exit 1; }
sed 's/s + try walk(n - 1)/s/' "$d/changeable/main.cbang" > "$d/main.new"
mv "$d/main.new" "$d/changeable/main.cbang"
if "$cb" emit "$d" | grep -q 'noinline.*fn_'; then echo "no recursion, and yet a function is kept out of line"; exit 1; fi
