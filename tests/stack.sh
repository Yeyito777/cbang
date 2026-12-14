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
