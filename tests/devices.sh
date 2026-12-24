#!/bin/sh
# What a program shares with the rest of the machine: other programs through
# ptys, input in order, the clipboard, properties, arguments, sleeping, and
# several copies of itself. Without a window; tests/window-devices.sh has one.
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-devices.XXXXXX)
mkdir "$d/changeable"
main=$d/changeable/main.cbang
cleanup() {
    for n in 1 2 3 4 5 6 7 8 9 10; do "$cb" quit "$d@$n" >/dev/null 2>&1 || true; done
    wait
    rm -rf "$d"
}
trap cleanup EXIT
fail() { echo "devices: $*" >&2; tail -n 30 "$d"/out* "$d"/err* >&2 2>/dev/null || true; exit 1; }
start() {       # start N OPTIONS...: runs copy N, its output in outN
    n=$1; shift
    "$cb" "$d" --headless "$@" > "$d/out$n" 2> "$d/err$n" &
    pid=$!
    i=0
    until "$cb" status "$d@$n" >/dev/null 2>&1; do
        i=$((i+1))
        kill -0 $pid 2>/dev/null && [ "$i" -lt 500 ] || fail "copy $n did not start"
        sleep 0.02
    done
}
printed() {     # printed N TEXT: waits for the text in outN
    i=0
    until grep -qF -- "$2" "$d/out$1"; do
        i=$((i+1))
        [ "$i" -lt 250 ] || fail "copy $1 did not print: $2"
        sleep 0.02
    done
}
has() { echo "$1" | grep -q -- "$2" || fail "wanted '$2' in: $1"; }

# ---- the rules
reject() {
    cat > "$main"
    if msg=$("$cb" check "$d" 2>&1); then fail "accepted what it should not: $1"; fi
    has "$msg" "$1"
}
reject "handle\|try" <<'CB'
void init() { pty_open("", 0, "", 0, "", 80, 24); }
void tick() { }
CB
reject "island workers cannot use pty_state" <<'CB'
void worker() { int s = pty_state(1); }
void init() { try island_start(1, worker, 10); }
void tick() { }
CB
reject "built-in" <<'CB'
error NotAllowed;
void init() { }
void tick() { }
CB

# ---- arguments, permission
cat > "$main" <<'CB'
void init() {
    byte a[64];
    print("args", arg_count(), "copy", copy_number());
    for (int i = 0; i < arg_count(); i++) { int n = try arg_read(i, a); print("arg", i, n, a); }
    arg_read(arg_count(), a) catch (e) { print("past the end:", e); }
    byte tiny[2];
    arg_read(0, tiny) catch (e) { print("too small:", e); }
    int p = pty_open("", 0, "", 0, "", 80, 24) catch (e) { print("pty:", e); }
    clip_request(CLIP_COPIED, "text/plain") catch (e) { print("clip:", e); }
    try clip_write(CLIP_COPIED, "text/plain", "mine", 4);
    print("state", pty_state(p), pty_status(p), pty_pid(p), clip_state());
    byte b[8];
    pty_read(12345, b) catch (e) { print("read:", e); }
    pty_write(0, b, 1) catch (e) { print("write:", e); }
    pty_resize(-1, 1, 1, 0, 0) catch (e) { print("resize:", e); }
    pty_close(7) catch (e) { print("close:", e); }
    if (window_scale() == 1.0) { print("scale ok", window_id()); }
}
void tick() { quit(); }
CB
"$cb" "$d" --headless -- one "two words" "" --paused > "$d/out1" 2> "$d/err1" || fail "arguments"
out=$(cat "$d/out1")
has "$out" "^args 4 copy 1$"
has "$out" "^arg 1 9 two words$"
has "$out" "^arg 2 0 $"
has "$out" "^arg 3 8 --paused$"
has "$out" "^past the end: OutOfBounds$"
has "$out" "^too small: TooBig$"
has "$out" "^pty: NotAllowed$"
has "$out" "^clip: NotAllowed$"
has "$out" "^state 0 -1 0 0$"
for what in read write resize close; do has "$out" "^$what: BadHandle$"; done
has "$out" "^scale ok 0$"
if "$cb" "$d" --headless --allow everything >/dev/null 2>&1; then fail "--allow everything was taken"; fi
# a copy of cbang as a program's own command
mkdir "$d/own"
cp "$cb" "$d/own/mine"
printf '%s\n' --headless "~/${d##*/}" -- first > "$d/own/mine.start"
out=$(HOME=${d%/*} "$d/own/mine" "-e x" --cbang 2>/dev/null) || fail "a command of its own"
has "$out" "^args 3 copy 1$"
has "$out" "^arg 0 5 first$"
has "$out" "^arg 1 4 -e x$"
has "$("$d/own/mine" --cbang check "$d" 2>&1)" "^ok: compiles"
rm -r "$d/own"

# ---- files elsewhere: read, and only when that is allowed
mkdir "$d/elsewhere"
printf 'abcdefghij' > "$d/elsewhere/ten"
mkfifo "$d/elsewhere/pipe"
cat > "$main" <<'CB'
void look(const byte[] path, long at, int want) {
    byte b[8];
    int n = disk_read(path, at, b) catch (e) { print("read:", e); return; }
    byte t[16];
    for (int i = 0; i < n; i++) { try t[i] = try b[i]; }
    print("read", n, t);
}
void init() {
    byte p[256];
    int n = try arg_read(0, p);
    long size = disk_size(p) catch (e) { print("size:", e); size = -1L; }
    print("size", size);
    try look(p, 0L, 8);
    try look(p, 4L, 8);
    try look(p, 99L, 0);
    try look(p, -1L, 0);
    try look("relative", 0L, 0);
    try look("/", 0L, 0);
    try look("/no/such/file", 0L, 0);
    try look("~/ten", 0L, 8);
    try copy(p, "");
    n = try arg_read(1, p);
    try look(p, 0L, 0);
    quit();
}
void tick() { }
CB
HOME=$d/elsewhere "$cb" "$d" --headless --allow files -- "$d/elsewhere/ten" "$d/elsewhere/pipe" > "$d/out1" 2> "$d/err1" || fail "files"
sed -n '/^size/p;/^read/p' "$d/out1" | tr '\n' '|' > "$d/got"
[ "$(cat "$d/got")" = "size 10|read 8 abcdefgh|read 6 efghij|read 0 |read: OutOfBounds|read: BadName|read: NotFound|read: NotFound|read 8 abcdefgh|read: NotFound|" ] || fail "files: $(cat "$d/got")"
"$cb" "$d" --headless -- "$d/elsewhere/ten" "$d/elsewhere/pipe" > "$d/out1" 2> "$d/err1" || fail "files, not allowed"
has "$(cat "$d/out1")" "^size: NotAllowed$"
[ "$(grep -c '^read: NotAllowed$' "$d/out1")" = 8 ] || fail "a file was read without leave"

# ---- a program in a pty: what it is given, what it says, how it ends
cat > "$main" <<'CB'
int p; int stage; long bytes; int lines;
byte buf[65536];
byte seen[4096]; int nseen;

bool saw(const byte[] what) {
    int n = 0;
    while (n < len(what)) { if (try what[n] == 0) { break; } n += 1; }
    for (int i = 0; i + n <= nseen; i++) {
        int k = 0;
        while (k < n) { if (try seen[i + k] != try what[k]) { break; } k += 1; }
        if (k == n) { return true; }
    }
    return false;
}

int read_some() {
    int n = try pty_read(p, buf);
    for (int i = 0; i < n; i++) {
        if (nseen < len(seen)) { try seen[nseen] = try buf[i]; nseen += 1; }
        if (try buf[i] == '\n') { lines += 1; }
    }
    if (n > 0) { bytes += n; }
    return n;
}

void open(const byte[] script) {
    byte args[1024];
    int at = copy(args, "sh"); at = 3;
    try args[3] = '-'; try args[4] = 'c';
    int n = 0;
    while (n < len(script)) { if (try script[n] == 0) { break; } try args[6 + n] = try script[n]; n += 1; }
    byte env[64];
    copy(env, "CB_TEST=from the program");
    n += 7;
    p = try pty_open(args, n, env, 25, "/tmp", 91, 33);
    nseen = 0; lines = 0; bytes = 0;
}

void init() { }

void tick() {
    if (stage == 0) {
        try open("tty >/dev/null && echo is a tty; stty size; echo $CB_TEST; pwd; echo $TERM; read x; echo got $x; exit 7");
        print("running", pty_state(p) == PTY_RUNNING, pty_status(p), pty_pid(p) > 0);
        stage = 1;
    } else if (stage == 1) {
        int n = try read_some();
        if (try saw("33 91") && try saw("is a tty") && try saw("from the program") && try saw("/tmp")) {
            byte where[256];
            int m = pty_dir(p, where);              // while it waits: after the next line it may be gone already
            int w = try pty_write(p, "hello\n", 6);
            print("dir", where, "wrote", w);
            stage = 2;
        }
    } else if (stage == 2) {
        int n = try read_some();
        if (n < 0) { print("got", try saw("got hello"), "state", pty_state(p) == PTY_EXITED, "status", pty_status(p)); try pty_close(p); stage = 3; }
    } else if (stage == 3) {
        try open("i=0; while [ $i -lt 40000 ]; do echo line number $i of many; i=$((i+1)); done");
        stage = 4;
    } else if (stage == 4) {
        int n = 1;
        while (n > 0) { n = try read_some(); }
        if (n < 0) { print("lines", lines, "bytes", bytes, "status", pty_status(p)); try pty_close(p); stage = 5; }
    } else if (stage == 5) {
        try open("trap 'echo resized; stty size; exit 0' WINCH; echo ready; while :; do sleep 0.05; done");
        stage = 6;
    } else if (stage == 6) {
        int n = try read_some();
        if (try saw("ready")) { try pty_resize(p, 120, 40, 960, 800); stage = 7; }
    } else if (stage == 7) {
        int n = try read_some();
        if (n < 0) { print("resized", try saw("40 120")); try pty_close(p); stage = 8; }
    } else if (stage == 8) {
        try open("sleep 100");
        try pty_close(p);
        print("closed", pty_state(p));
        try open("kill -9 $$");
        stage = 9;
    } else if (stage == 9) {
        if (pty_state(p) == PTY_EXITED) {
            print("killed", pty_status(p));
            stage = 10;
            byte no[32];
            copy(no, "/nowhere/at/all");
            int q = pty_open(no, 16, "", 0, "", 80, 24) catch (e) { print("no such program:", e); }
            int r = pty_open("", 0, "", 0, "", 0, 24) catch (e) { print("no columns:", e); }
            quit();
        }
    }
}
CB
start 1 --allow pty --fps 200
printed 1 "running true -1 true"
printed 1 "tmp wrote 6"           # on macOS /tmp is a link
printed 1 "got true state true status 7"
printed 1 "lines 40000 bytes"
printed 1 "resized true"
printed 1 "closed 0"
printed 1 "killed 137"
printed 1 "no such program: NotFound"
printed 1 "no columns: OutOfBounds"
wait
[ -z "$(grep -v '^cbang: ' "$d/err1")" ] || fail "errors: $(cat "$d/err1")"

# ---- input in order
cat > "$main" <<'CB'
void init() { }
void tick() {
    int e[8];
    while (input_next(e)) { print("ev", e[0], e[1], e[2], e[3], e[4], e[5], e[6]); }
}
CB
start 1 --paused --size 100x50 --scale 2
"$cb" step "$d" 1 >/dev/null
"$cb" key "$d" KEY_LSHIFT 1 >/dev/null
"$cb" key "$d" KEY_B 1 >/dev/null
"$cb" key "$d" KEY_B 0 >/dev/null
"$cb" key "$d" KEY_LSHIFT 0 >/dev/null
"$cb" key "$d" KEY_A 1 >/dev/null
"$cb" key "$d" KEY_A 1 >/dev/null
"$cb" type "$d" "aé😀" >/dev/null
"$cb" mouse "$d" 10 20 >/dev/null
"$cb" button "$d" MOUSE_LEFT 1 >/dev/null
"$cb" wheel "$d" 0 -1.5 >/dev/null
"$cb" button "$d" MOUSE_LEFT 0 >/dev/null
"$cb" step "$d" 1 >/dev/null
"$cb" step "$d" 1 >/dev/null
cat > "$d/want" <<'W'
ev 1 300 300 1 0 0 0
ev 1 66 66 1 0 98 66
ev 2 66 66 1 0 98 66
ev 2 300 300 0 0 0 0
ev 1 65 65 0 0 97 97
ev 1 65 65 0 1 97 97
ev 3 97 0 0 0 97 97
ev 3 233 0 0 0 233 233
ev 3 128512 0 0 0 128512 128512
ev 4 20 40 0 0 20 40
ev 5 1 0 0 1 20 40
ev 7 0 -1500 0 0 20 40
ev 6 1 0 0 1 20 40
W
grep '^ev' "$d/out1" > "$d/got" || true
cmp -s "$d/want" "$d/got" || { diff "$d/want" "$d/got" >&2 || true; fail "events"; }
"$cb" quit "$d" >/dev/null
wait

# ---- sleeping until something happens; properties; the clipboard; a swap wakes it
cat > "$main" <<'CB'
int ticks; int asked;
void init() { }
void tick() {
    ticks += 1;
    int e[8]; byte t[64];
    while (input_next(e)) { print("woken by key", e[1], "at tick", ticks); }
    if (prop_version("NOTE") > 0 && asked == 0) {
        int n = prop_read("NOTE", t);
        print("note", n, t);
        try prop_set("ANSWER", "heard");
        window_title("a title");
        try clip_write(CLIP_COPIED, "text/plain", "both", 4);
        try clip_write(CLIP_COPIED, "text/html", "<b>both</b>", 11);
        asked = 1;
    } else if (asked == 1) { try clip_request(CLIP_COPIED, ""); asked = 2; }
    else if (asked == 2 && clip_state() == CLIP_READY) { fill(t, 0); int n = clip_read(0, t); print("types", n, t); try clip_request(CLIP_COPIED, "text/html"); asked = 3; }
    else if (asked == 3 && clip_state() == CLIP_READY) { fill(t, 0); int n = clip_read(3, t); print("html", clip_size(), n, t); try clip_request(CLIP_SELECTED, "text/plain"); asked = 4; }
    else if (asked == 4 && clip_state() == CLIP_NONE) { print("nothing selected"); asked = 5; }
    if (asked == 0 || asked == 5) { tick_wait(-1); }
}
CB
start 1 --allow clipboard
sleep 0.3
t1=$("$cb" status "$d"); sleep 0.5; t2=$("$cb" status "$d")
[ "$t1" = "$t2" ] || fail "it does not sleep: $t1 / $t2"
has "$t1" "tick=1 "
"$cb" key "$d" KEY_Q 1 >/dev/null
printed 1 "woken by key 81 at tick 2"
"$cb" prop "$d" NOTE "to you" >/dev/null
printed 1 "note 6 to you"
printed 1 "types 20 text/plain"
printed 1 "html 11 8 both</b>"
printed 1 "nothing selected"
[ "$("$cb" prop "$d" ANSWER)" = heard ] || fail "the property the program set"
sed -i.bak 's/woken by key/roused by key/' "$main"; rm "$main.bak"
has "$("$cb" apply "$d")" "after 1 tick of the new code: no Errors"
"$cb" key "$d" KEY_Z 1 >/dev/null
printed 1 "roused by key 90"
"$cb" dump "$d" ticks | grep -q "ticks = " || fail "dump of a sleeping program"
"$cb" quit "$d" >/dev/null
wait

# ---- it sleeps no longer than it asked, whatever wakes it is not lost, and
# the time it slept passed
cat > "$main" <<'CB'
int n; int p; int began; byte b[4096]; int got;
int put(byte[] to, int at, const byte[] text) {
    for (int i = 0; i < len(text); i++) { try to[at + i] = try text[i]; }
    return len(text);
}
void init() { began = time_ms(); }
void tick() {
    n += 1;
    if (n == 1) { tick_wait(200); return; }
    if (n == 2) {
        int ms = time_ms() - began;
        print("slept", ms >= 190 && ms < 400, time_us() / 1000 - ms < 50);
        byte args[64];
        copy(args, "sh"); args[3] = '-'; args[4] = 'c';
        int size = try put(args, 6, "sleep 0.2; echo x; sleep 0.2; echo y");
        p = try pty_open(args, 6 + size, "", 0, "", 80, 24);
        began = n;
    }
    int k = 1;
    while (k > 0) { k = try pty_read(p, b); if (k > 0) { got += k; } }
    if (k < 0) { print("over", got, "in few ticks:", n - began < 12); quit(); return; }
    tick_wait(-1);
}
CB
start 1 --allow pty
printed 1 "slept true true"
printed 1 "over 6 in few ticks: true"
wait

# ---- several copies
cat > "$main" <<'CB'
int me;
void init() { me = copy_number(); print("hello from", me); }
void tick() { tick_wait(-1); }
CB
start 1 --many
if "$cb" "$d" --headless > /dev/null 2> "$d/errx"; then fail "a second copy without --many"; fi
grep -q "already running" "$d/errx" || fail "$(cat "$d/errx")"
start 2 --many
start 3 --many
printed 2 "hello from 2"
printed 3 "hello from 3"
out=$("$cb" status "$d")
[ "$(echo "$out" | grep -c "^$d@[123]: running code=")" = 3 ] || fail "status: $out"
if out=$("$cb" dump "$d" 2>&1); then fail "dump without saying which"; fi
has "$out" "say which: $d@1 $d@2 $d@3"
has "$("$cb" dump "$d@3" me)" "me = 3"
sed -i.bak 's/^int me;/int me; int more; int twice; int one_copy(){ return more; }/' "$main"; rm "$main.bak"
sed -i.bak 's/^void tick() {/void tick() { twice = me * 2;/' "$main"; rm "$main.bak"
out=$("$cb" apply "$d")
for i in 1 2 3; do
    has "$out" "^$d@$i: ok: code swapped"
    has "$("$cb" dump "$d@$i" twice)" "twice = $((i * 2))"
done
has "$("$cb" apply "$d")" "nothing changed"
"$cb" quit "$d@1" >/dev/null
sleep 0.2
"$cb" quit "$d@3" >/dev/null
i=0; while [ "$("$cb" status "$d" | grep -c .)" != 1 ]; do i=$((i+1)); [ $i -lt 50 ] || fail "copies did not end"; sleep 0.05; done
has "$("$cb" dump "$d" me)" "me = 2"         # the one left needs no number
start 1 --many                               # and a new one takes the first free place
"$cb" quit "$d@1" >/dev/null
"$cb" quit "$d@2" >/dev/null
wait

# ---- the last tick, waiting for a frame, waiting for less than a millisecond, names of files, copies
cat > "$main" <<'CB'
int n; int stage; long began; int early; int frames; int shorts; byte b[256]; int p; int filled;
int put(byte[] to, int at, const byte[] text) {
    for (int i = 0; i < len(text); i++) { try to[at + i] = try text[i]; }
    return len(text);
}
void init() { began = time_us(); exit_status(7); print("version", clip_version()); }
void tick() {
    n += 1;
    if (closing()) {
        print("closing at stage", stage, "early", tick_early(), "copy 1", copy_running(1), "copy 2", copy_running(2), "copy 0", copy_running(0));
        try file_write("deep/last", "bye", 3);
        exit_status(stage);
        return;
    }
    if (stage == 0) {                       // frames, by the clock: there is no display
        frames += 1;
        if (tick_early()) { early += 1; }
        if (frames == 40) {
            int ms = (int)((time_us() - began) / 1000);
            print("40 frames at", refresh_us(), ms > 600 && ms < 1500, "early", early);
            stage = 1; frames = 0; began = time_us();
        }
        tick_wait_frame();
        return;
    }
    if (stage == 1) {
        shorts += 1;
        if (shorts == 100) {
            int us = (int)(time_us() - began);
            us -= 100 * 1000000 / 60;       // without a window each tick counts for its 60th of a second; the rest it slept
            print("100 short sleeps", us >= 29000 && us < 600000);
            stage = 2;
            try file_write("b.txt", "1", 1);
            try file_write("deep/a.txt", "22", 2);
            int m = file_names(b);
            byte four[4]; print("names", m, file_names(four), try four[0] == 0);
            fill(b, 0);
            m = file_names(b);
            int lines = 0;
            for (int i = 0; i < m; i++) { if (try b[i] == '\n') { lines += 1; } }
            print("lines", lines);
            try clip_write(CLIP_COPIED, "text/plain", "x", 1);
            byte args[32];
            copy(args, "sleep"); args[6] = '9';
            p = try pty_open(args, 7, "", 0, "", 80, 24);
            byte line[1000];
            fill(line, 'x'); line[999] = '\n';
            for (int i = 0; i < 200; i++) { try pty_write(p, line, 1000); }
            print("queued", pty_queued(p) > 100000, pty_queued(0));
        }
        tick_wait_us(300);
        return;
    }
    if (stage == 2) {
        print("version", clip_version(), "compose", compose_text(b), compose_cursor(), "visible", window_visible());
        window_resize(100, 100); window_move(5, 5); window_show(false); window_resizable(false); window_min_size(10, 10);
        window_text_area(1, 2, 3, 4); option_is_alt(true);
        try window_class("one two", "Three");
        window_class("", "Three") catch { print("no name"); }
        try prop_set("_NET_WM_ICON_NAME", "icon");
        prop_set("_NET_WM_NAME", "x") catch { print("not that one"); }
        stage = 3;
    }
    if (tick_early()) { print("early for key"); stage = 4; }
    tick_wait(60000);
}
CB
rm -rf "$d/data"
start 1 --allow pty,clipboard --many
printed 1 "version 0"
printed 1 "40 frames at 16667 true early 0"
printed 1 "100 short sleeps true"
printed 1 "names 17 17 true"
printed 1 "lines 2"
printed 1 "queued true 0"
printed 1 "version 1 compose 0 0 visible true"
printed 1 "no name"
printed 1 "not that one"
"$cb" key "$d" KEY_Q 1 >/dev/null
printed 1 "early for key"
"$cb" quit "$d" >/dev/null
rc=0; wait $! || rc=$?
[ $rc = 4 ] || fail "exit status $rc"
printed 1 "closing at stage 4 early true copy 1 true copy 2 false copy 0 false"
[ "$(cat "$d/data/deep/last")" = bye ] || fail "what the last tick wrote"
# a program that slept long and then goes by frames gets them, also if something happens more often than they come
cat > "$main" <<'CB'
int p; int woken; int waited; int most; int rounds;
void run(const byte[] line) {
    byte args[64];
    for (int i = 0; i < len(line); i++) { try args[i] = try line[i]; if (try args[i] == '|') { try args[i] = 0; } }
    p = try pty_open(args, len(line), "", 0, "", 80, 24);
}
void init() { try run("sh|-c|while :; do echo; sleep 0.003; done|"); }
void tick() {
    byte b[256];
    while (try pty_read(p, b) > 0) { }
    if (woken < 20) { woken++; tick_wait(60000); return; }
    if (tick_early()) { waited++; }
    else {
        if (waited > most) { most = waited; }
        waited = 0; woken = 0; rounds++;
        if (rounds == 6) { print("a frame between others, soon:", most < 14); print("others at most", most); quit(); }
        tick_wait(60000);
        return;
    }
    tick_wait_frame();
}
CB
rm -rf "$d/data"
start 1 --allow pty
printed 1 "a frame between others, soon: true"
wait $! || true
# sound is taken back, and goes on being played while the program sleeps
cat > "$main" <<'CB'
int n; float s[9600];
void init() { }
void tick() {
    n += 1;
    if (n == 1) { print("pushed", audio_push(s), audio_push(s), audio_queued()); tick_wait(50); return; }
    int left = audio_queued();
    print("some played", left <= 6450, "the rest back", audio_unqueue() == left, audio_queued(), audio_unqueue(), "delay", audio_delay_us());
    tick_wait(-1);
}
CB
start 1
printed 1 "pushed 4800 4800 9600"
printed 1 "some played true the rest back true 0 0 delay 0"
"$cb" quit "$d" >/dev/null
wait
# a signal is the end as well; the program's own quit() is not news to it
cat > "$main" <<'CB'
int n;
void init() { }
void tick() { n += 1; if (closing()) { print("last tick", n); return; } if (key_pressed(KEY_Q)) { print("by itself"); quit(); } tick_wait(-1); }
CB
start 1
sleep 0.2
kill -TERM $!
wait $! || fail "exit status after SIGTERM"
printed 1 "last tick 2"
start 1
sleep 0.2
"$cb" key "$d" KEY_Q 1 >/dev/null
wait $! || fail "exit status after quit()"
printed 1 "by itself"
if grep -q "last tick" "$d/out1"; then fail "a last tick after quit()"; fi

# ---- a new holder takes over what the program was given, but no running ptys
cat > "$main" <<'CB'
int p; int n; byte arg[32]; int notes; int can; int slept;
void init() {
    try prop_set("MINE", "kept");
    window_title("named");
    byte args[64];
    copy(args, "sleep"); args[6] = '9';
    p = try pty_open(args, 7, "", 0, "", 80, 24);
}
void tick() {
    n = arg_count();
    try arg_read(0, arg);
    notes = prop_version("NOTE");
    if (notes == 1 && p != 0) { try pty_close(p); p = 0; }
    if (notes == 2 && can == 0) { int q = try pty_open("true", 4, "", 0, "", 80, 24); try pty_close(q); can = q; }
    if (time_ms() > 1000000) { slept = 1; }
    tick_wait(-1);
}
CB
start 1 --allow pty --many -- hello there
if out=$("$cb" upgrade "$d" 2>&1); then fail "upgraded with a program running"; fi
has "$out" "programs are running in its ptys"
"$cb" prop "$d" NOTE one >/dev/null
sleep 0.1
has "$("$cb" upgrade "$d" 2>&1)" "ok: upgraded to pid"
has "$("$cb" dump "$d")" "n = 2"
has "$("$cb" dump "$d" arg)" "hello"
has "$("$cb" dump "$d" notes)" "notes = 1"
[ "$("$cb" prop "$d" MINE)" = kept ] || fail "a property after an upgrade"
"$cb" prop "$d" NOTE two >/dev/null
sleep 0.1
has "$("$cb" dump "$d" notes)" "notes = 2"
if "$cb" dump "$d" can | grep -q "can = 0"; then fail "ptys after an upgrade: $("$cb" errors "$d")"; fi
"$cb" quit "$d" >/dev/null
wait

# ---- copies started ahead of need
export CBANG_TEST_SPARE=1       # also from a service, where there would be none
cat > "$main" <<'CB'
bool begun; int ticks;
void init() { print("init", spare(), arg_count(), screen_width()); }
void tick() {
    ticks += 1;
    if (spare()) { tick_wait(-1); return; }
    if (!begun) {
        begun = true;
        byte a[64]; byte v[64];
        int n = arg_read(0, a) catch { };
        int m = env_read("SPARE_TEST", v);
        print("begun", arg_count(), a, v);
        int p = try pty_open("pwd", 3, "", 0, "", 80, 24);
        window_opacity(0.5);
    }
    byte out[256];
    int got = pty_read(4097, out) catch { };
    if (got > 0) { print("in", out); exit_status(9); }
    if (closing()) { print("the end"); return; }
    tick_wait(20);
}
CB
"$cb" build "$d" >/dev/null
mkdir "$d/here"
waits() {       # waits N: until copy N is the one that waits
    i=0
    until "$cb" status "$d@$1" 2>/dev/null | grep -q " waits$"; do
        i=$((i+1))
        [ "$i" -lt 500 ] || fail "copy $1 does not wait: $("$cb" status "$d" 2>&1)"
        sleep 0.02
    done
}
copy_pid() {    # the process of the copy that waits
    for f in /tmp/cbang-*.spare; do
        read -r _ p < "$f" || continue
        if ps -o args= -p "$p" | grep -qF "$real"; then echo "$p"; return; fi
    done
}
real=$(cd "$d" && pwd -P)
begin() {       # begin N OPTIONS...: a start with --spare from here/, its output in outN
    n=$1; shift
    (cd "$d/here" && SPARE_TEST="env $n" exec "$cb" "$d" --headless --many --allow pty --spare "$@" > "$d/out$n" 2> "$d/err$n") &
    pid=$!
}
begin 1 -- first
printed 1 "${d##*/}/here"
has "$(cat "$d/out1")" "^init false 1 0$"
has "$(cat "$d/out1")" "^begun 1 first env 1$"
waits 2
one=$pid
# the next start takes the copy that waits: no init of its own, but all else of that start's
begin 2 -- second word
two=$pid
printed 2 "${d##*/}/here"
if grep -q init "$d/out2"; then fail "it did not take the copy that waits"; fi
has "$(cat "$d/out2")" "^begun 2 second env 2$"
waits 3
has "$("$cb" status "$d" | grep -c running)" "^3$"
# it returns what the program does, and a signal to it ends the program
kill -TERM $two
rc=0; wait $two || rc=$?
[ "$rc" = 9 ] || fail "a start that took a copy returned $rc"
printed 2 "the end"
"$cb" quit "$d@1" >/dev/null
rc=0; wait $one || rc=$?
[ "$rc" = 9 ] || fail "a start that found no copy returned $rc"
# DIR alone is not the one that waits; it cannot be upgraded, and changes along with the others
if out=$("$cb" upgrade "$d@3" 2>&1); then fail "upgraded a copy that waits"; fi
sed 's/print("begun"/print("changed"/' "$main" > "$d/new" && mv "$d/new" "$main"
has "$("$cb" apply "$d")" "^ok"
# other options are another kind of start: the copy waits on
begin 1 --fps 30 -- third
printed 1 "changed 1 third env 1"
has "$(cat "$d/out1")" "^init false"
waits 3
"$cb" quit "$d@1" >/dev/null
wait $pid || true
# the source as it is now is what starts, applied or not
sed 's/print("changed"/print("edited"/' "$main" > "$d/new" && mv "$d/new" "$main"
begin 1 -- fourth
printed 1 "edited 1 fourth env 1"
has "$(cat "$d/out1")" "^init false"
i=0; until "$cb" status "$d" | grep -q " waits$"; do i=$((i+1)); [ "$i" -lt 500 ] || fail "none waits after an edit"; sleep 0.02; done
# one that was killed is not missed
sleep 0.3
kill -9 "$(copy_pid)"
begin 2 -- fifth
printed 2 "edited 1 fifth env 2"
has "$(cat "$d/out2")" "^init false"
i=0; until "$cb" status "$d" | grep -q " waits$"; do i=$((i+1)); [ "$i" -lt 500 ] || fail "none waits after a kill"; sleep 0.02; done
# a start that finds none waiting has the one that is on its way
export CBANG_TEST_SPARE_SLOW_MS=900
begin 3 -- sixth
printed 3 "edited 1 sixth env 3"
if grep -q init "$d/out3"; then fail "it did not take the copy that waits"; fi
i=0; until ls /tmp/cbang-*.spare.next 2>/dev/null | while read -r f; do read -r _ p < "$f" && ps -o args= -p "$p"; done | grep -qF "$real"; do i=$((i+1)); [ "$i" -lt 500 ] || fail "none is on its way"; sleep 0.01; done
unset CBANG_TEST_SPARE_SLOW_MS
begin 4 -- seventh
printed 4 "edited 1 seventh env 4"
if grep -q init "$d/out4"; then fail "it did not wait for the copy on its way"; fi
# a copy that waits on one display is not for a start on another
if [ "$(uname -s)" != Darwin ]; then
    i=0; until "$cb" status "$d" | grep -q " waits$"; do i=$((i+1)); [ "$i" -lt 500 ] || fail "none waits after the seventh"; sleep 0.02; done
    there=$(copy_pid)
    DISPLAY=:7654 begin 5 -- eighth
    printed 5 " eighth env 5"
    has "$(cat "$d/out5")" "^init false"
    kill -0 "$there" || fail "the copy on the first display is gone"
    i=0; until [ "$("$cb" status "$d" | grep -c " waits$")" = 2 ]; do i=$((i+1)); [ "$i" -lt 500 ] || fail "not one that waits on each display"; sleep 0.02; done
    DISPLAY=:7654 begin 6 -- ninth
    printed 6 " ninth env 6"
    if grep -q init "$d/out6"; then fail "it did not take the copy on its display"; fi
    still=
    for f in /tmp/cbang-*.spare; do read -r _ p < "$f" && [ "$p" = "$there" ] && still=1; done
    [ -n "$still" ] || fail "the copy on the first display was taken"
fi
wait_none() {   # ends every copy; one that ends may have started another to wait
    i=0
    while "$cb" status "$d" >/dev/null 2>&1; do
        for n in 1 2 3 4 5 6 7 8 9 10; do "$cb" quit "$d@$n" >/dev/null 2>&1 || true; done
        i=$((i+1)); [ "$i" -lt 100 ] || fail "copies that do not end: $("$cb" status "$d")"
        sleep 0.1
    done
}
wait_none
wait
wait_none
unset CBANG_TEST_SPARE
if grep -q "\.service" /proc/self/cgroup 2>/dev/null; then
    begin 1 -- tenth
    printed 1 " tenth env 1"
    sleep 0.5
    if "$cb" status "$d" | grep -q " waits$"; then fail "a copy waits in a service of its own"; fi
    "$cb" quit "$d" >/dev/null
    wait
fi
if "$cb" "$d" --headless --spare >/dev/null 2>&1; then fail "--spare without --many"; fi
echo "devices: ok"
