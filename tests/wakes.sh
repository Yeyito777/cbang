#!/bin/sh
# A program that sleeps is woken by its sockets at once, and not without end by one it leaves alone.
# Run from the repo root with CBANG=/absolute/path sh tests/wakes.sh.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-wakes.XXXXXX")
mkdir -p "$d/a/changeable"
cleanup() { "$CB" quit "$d/a" >/dev/null 2>&1 || :; "$CB" quit "$d/b" >/dev/null 2>&1 || :; wait; rm -rf "$d"; }
trap cleanup EXIT
cat >"$d/a/changeable/main.cbang" <<'CB'
// One listens and sends back what it gets; the other sends a byte and waits for it, ROUNDS times. Then it
// sends one more, which the first does not read any more.
const int ROUNDS = 100;
int lis; int conn; int calls; int rounds; long begun; int took = -1; int late; int ticks_late; long left_at; byte path[200]; byte b[8];
void work() {
    int n = env_read("CBANG_TEST_CALL", b);
    calls = n;
    if (n == 0) {
        if (lis == 0) { lis = try local_listen(path); }
        if (conn == 0) { conn = try tcp_accept(lis); }
        if (conn == 0) { return; }
        if (rounds == ROUNDS) {             // it leaves the last one alone
            if (left_at == 0L) { left_at = utc_ms(); }
            else if (utc_ms() - left_at < 1000L) { ticks_late += 1; }
            else { late = 1; }
            return;
        }
        if (try tcp_recv(conn, b) > 0) { rounds += 1; int s = try tcp_send(conn, b, 1); }
        return;
    }
    if (conn == 0) { conn = try local_connect(path); begun = utc_ms(); int s = try tcp_send(conn, b, 1); return; }
    if (took < 0 && try tcp_recv(conn, b) > 0) {
        rounds += 1;
        if (rounds == ROUNDS) { took = (int)(utc_ms() - begun); }
        int s = try tcp_send(conn, b, 1);
    }
}
void init() { }
void tick() {
    int n = env_read("CBANG_TEST_SOCK", path);
    try work();
    tick_wait(-1);
}
CB
cp -R "$d/a" "$d/b"
export CBANG_TEST_SOCK="$d/s"
"$CB" "$d/a" --headless --quiet --fps 10 2>"$d/log.a" &
i=0; until [ -S "$d/s" ]; do i=$((i + 1)); [ $i -lt 200 ] || { cat "$d/log.a"; exit 1; }; sleep .05; done
CBANG_TEST_CALL=1 "$CB" "$d/b" --headless --quiet --fps 10 2>"$d/log.b" &
value() { "$CB" dump "$d/$1" "$2" 2>/dev/null | sed -n "s/^.*$2 = //p" | head -1; }
i=0; until [ "$(value a late)" = 1 ]; do i=$((i + 1)); [ $i -lt 200 ] || { "$CB" dump "$d/a"; "$CB" dump "$d/b"; exit 1; }; sleep .05; done
took=$(value b took); left=$(value a ticks_late)
# at ten ticks a second, 200 wakes that waited for the next tick would take 20 seconds
[ "$took" -ge 0 ] && [ "$took" -lt 5000 ] || { echo "100 round trips took $took ms"; exit 1; }
[ "$left" -le 15 ] || { echo "woken $left times in a second for what it leaves alone"; exit 1; }
"$CB" quit "$d/a" >/dev/null; "$CB" quit "$d/b" >/dev/null; wait
[ ! -s "$d/log.a" ] && [ ! -s "$d/log.b" ] || { echo "--quiet said something:"; cat "$d/log.a" "$d/log.b"; exit 1; }
echo "wakes: ok ($took ms for 100 round trips, $left wakes for what is left alone)"
