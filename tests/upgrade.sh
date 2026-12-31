#!/bin/sh
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-upgrade.XXXXXX")
cleanup() {
    "$cb" quit "$d/sleeper" >/dev/null 2>&1 || :
    "$cb" quit "$d" >/dev/null 2>&1 || :
    rm -rf "$d"
}
trap cleanup EXIT
mkdir "$d/changeable"
src="$d/changeable/main.cbang"
cat > "$src" <<'GAME'
struct N { N@ next; int n; }
N@ a; N@ dead; N@ b;
int started; int result; int elapsed; int rate; int x; int restored; int sock;
byte sparse[200000];
void init() {
    started++;
    a = try new N; dead = try new N; b = try new N;
    try a.next = b;
    try free dead;
    sparse[190000] = 42;
    clear(0x413344);
}
void tick() {
    try b.n += 1;
    if (restored > 0 && count(N) == 2) { N@ reused = try new N; try reused.n = 101; }
    result = try a.next.n + (int)sparse[190000];
    if (alive(dead)) { result = -1; }
    rate = tick_rate();
    elapsed = time_ms();
    x = rand();
}
GAME
cp "$src" "$d/original"
CBANG_TEST_FLOOR=5 "$cb" "$d" --headless --paused --fps 100 --size 25x20 >"$d/log" 2>&1 &
old=$!
i=0
until "$cb" status "$d" >/dev/null 2>&1; do
    i=$((i+1))
    if [ "$i" -gt 500 ] || ! kill -0 "$old"; then cat "$d/log"; exit 1; fi
    sleep .02
done
"$cb" step "$d" 3
"$cb" shot "$d" "$d/before"
"$cb" dump "$d" >"$d/state"
refuse() {
    if "$cb" upgrade "$d" >"$d/report" 2>&1; then cat "$d/report"; exit 1; fi
    grep "$1" "$d/report" || { cat "$d/report"; exit 1; }
    "$cb" dump "$d" >"$d/kept"
    cmp "$d/state" "$d/kept"
    kill -0 "$old"
}
echo 'int changed;' >>"$src"
refuse 'matching schema'
cp "$d/original" "$src"
echo 'bool cbang_restore() { try b.n = 0; fail Busy; }' >>"$src"
refuse 'returned Busy'
cp "$d/original" "$src"
cat >>"$src" <<'GAME'
bool cbang_restore() {
    restored++;
    byte data[1];
    file_write("oops", data, 1) catch (e) { if (e == Busy) { return restored >= 2; } }
    fail IoError;
}
GAME
"$cb" upgrade "$d"
wait "$old"
test ! -e "$d/data/oops"
"$cb" status "$d" | grep 'tick=3 .*floor='
"$cb" shot "$d" "$d/after"
cmp "$d/before" "$d/after"
"$cb" step "$d" 1
"$cb" dump "$d" >"$d/out"
for spec in 'result = 46' 'started = 1' 'elapsed = 30' 'rate = 100' 'restored = 2'; do grep "$spec" "$d/out"; done
sed 's/try b.n += 1;/try b.n += 2; if (sock == 0) { sock = try udp_open(0); }/' "$d/original" >"$src"
"$cb" apply "$d" --quick
"$cb" step "$d" 1
"$cb" dump "$d" | grep 'result = 48'
if "$cb" upgrade "$d" >"$d/report" 2>&1; then exit 1; fi
grep 'network sockets' "$d/report"
"$cb" step "$d" 1
"$cb" dump "$d" | grep 'result = 50'
"$cb" errors "$d" | grep 'no uncaught'
# Upgrading a sleeping game must count the time it has already slept,
# even though no tick has woken it to finish accounting for that wait.
mkdir -p "$d/sleeper/changeable"
cat >"$d/sleeper/changeable/main.cbang" <<'CB'
int elapsed;
void init() {}
void tick() { tick_wait(-1); }
bool cbang_restore() { elapsed = time_ms(); return true; }
CB
"$cb" "$d/sleeper" --headless --fps 100 >"$d/sleeper/log" 2>&1 &
sleeping=$!
i=0
until "$cb" status "$d/sleeper" 2>/dev/null | grep -q 'tick=1 '; do
    i=$((i+1))
    if [ "$i" -gt 500 ] || ! kill -0 "$sleeping"; then cat "$d/sleeper/log"; exit 1; fi
    sleep .02
done
sleep .1
"$cb" upgrade "$d/sleeper"
wait "$sleeping"
elapsed=$("$cb" dump "$d/sleeper" elapsed | sed -n 's/^.*elapsed = //p')
[ "$elapsed" -ge 80 ] || { echo "upgrade lost the current sleep ($elapsed ms)"; exit 1; }
"$cb" quit "$d/sleeper" >/dev/null
echo 'upgrade passed'
