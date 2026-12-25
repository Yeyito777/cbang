#!/bin/sh
# --terminal: a program that has the terminal it is started in. The terminal is
# a pty that another C! program holds; `cbang type` types on it.
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-terminal.XXXXXX)
mkdir -p "$d/outer/changeable" "$d/inner/changeable" "$d/data"
cleanup() { "$cb" quit "$d/inner" >/dev/null 2>&1 || true; "$cb" quit "$d/outer" >/dev/null 2>&1 || true; wait; rm -rf "$d"; }
trap cleanup EXIT
fail() { echo "terminal: $*" >&2; od -c "$d/out" | tail -n 20 >&2; cat "$d/err" "$d/inner/binary/terminal.log" >&2 2>/dev/null || true; exit 1; }
wait_for() {    # wait_for TEXT [FILE]: until the terminal has shown it
    i=0
    until tr -d '\n' < "${2:-$d/out}" | grep -qF -- "$1"; do    # the outer program's print() ends every piece with a new line
        i=$((i+1)); [ $i -lt 250 ] || fail "never saw: $1"; sleep 0.02; done
}
cat > "$d/outer/changeable/main.cbang" <<'CB'
int p; byte cmd[500]; int cmd_n; byte got[65536]; byte in[256]; int size_seen; byte size[32];
void init() {
    cmd_n = try arg_read(0, cmd);
    byte args[600]; int n = 0;
    byte sh[] = { 's', 'h', 0, '-', 'c', 0 };
    for (int i = 0; i < 6; i++) { try args[n] = try sh[i]; n++; }
    for (int i = 0; i < cmd_n; i++) { try args[n] = try cmd[i]; n++; }
    p = try pty_open(args, n, "", 0, "", 80, 24);
}
void tick() {
    int n = text_input(in);
    if (n > 0) { try pty_write(p, in, n); }
    if (prop_version("size") != size_seen) {
        size_seen = prop_version("size");
        try pty_resize(p, 100, 30, 1000, 600);
    }
    while (true) {
        fill(got, 0);
        n = try pty_read(p, got);
        if (n < 0) { quit(); return; }
        if (n == 0) { break; }
        print(got);
    }
}
CB
sed -i.bak 's/byte in\[256\]/byte typed[256]/; s/text_input(in)/text_input(typed)/; s/pty_write(p, in, n)/pty_write(p, typed, n)/' "$d/outer/changeable/main.cbang"
cat > "$d/inner/changeable/main.cbang" <<'CB'
int cols; int back; int slept; byte big[300000];
void say(const byte[] s) { try term_write(s, len(s)); }
void number(int v) {
    byte t[12]; int n = 12;
    while (n == 12 || v > 0) { n--; try t[n] = (byte)('0' + try (v % 10)); v = v / 10; }
    byte one[1];
    while (n < 12) { one[0] = try t[n]; try say(one); n++; }
    try say(" ");
}
void init() {
    bool none = false;
    try term_at_end("<END>", 5);
    try say(term_ok() ? "<ok " : "<none ");
    print("this goes to the log");
}
void tick() {
    if (cols != term_cols()) {
        cols = term_cols();
        try say("size "); try number(cols); try number(term_rows()); try number(term_width()); try number(term_height()); try say(">");
    }
    if (back != term_resumes()) { back = term_resumes(); try say("<back "); try number(back); try say(">"); }
    byte got[256];
    while (true) {
        int n = try term_read(got);
        if (n <= 0) { break; }
        for (int i = 0; i < n; i++) {
            int c = try got[i];
            if (c == 'q') { quit(); try say("<last words>"); return; }
            if (c == 'b') { fill(big, '.'); try term_write(big, 300000); try say("<big>"); }
            else if (c == 'z') { try say("<going>"); term_suspend(); }
            else if (c == 'w') { try say("<slept "); try number(slept); try say("ticks>"); }
            else { try say("<byte "); try number(c); try say(">"); }
        }
    }
    slept++;
    tick_wait(-1);
}
CB
"$cb" check "$d/inner" >/dev/null || fail "inner does not compile"

# not without a terminal
if "$cb" "$d/inner" --terminal </dev/null >"$d/out" 2>"$d/err"; then fail "ran without a terminal"; fi
grep -q "needs a terminal" "$d/err" || fail "no reason given"

run() {
    : > "$d/out"; : > "$d/err"
    "$cb" "$d/outer" --headless --fps 100 --allow pty -- "stty -g > $d/before; sh -c 'echo \$\$ > $d/pid; exec $cb $d/inner --terminal'; echo \"<rc \$?>\"; stty -g > $d/after; sleep 0.1" > "$d/out" 2> "$d/err" &
    outer=$!
    wait_for "<ok size 80 24 0 0 >"
}
# macOS sets PENDIN (0x20000000 in lflag) by itself when a terminal leaves raw mode, until something reads from it
modes() { sed 's/lflag=2\([0-9a-f]\{7\}\):/lflag=\1:/; s/lflag=0*/lflag=/' "$1"; }
same_modes() { wait $outer || true; [ "$(modes "$d/before")" = "$(modes "$d/after")" ] || { diff "$d/before" "$d/after" >&2 || true; fail "the terminal's modes were not put back ($1)"; }; }

# bytes both ways, raw: ctrl+C and return arrive as they are, and nothing is echoed
run
"$cb" type "$d/outer" "a" >/dev/null; wait_for "<byte 97 >"
tr -d '\n' < "$d/out" | grep -qF "a<byte" && fail "typed text was echoed"
"$cb" type "$d/outer" "$(printf '\003')" >/dev/null; wait_for "<byte 3 >"
"$cb" prop "$d/outer" size x >/dev/null; wait_for "size 100 30 1000 600 >"
"$cb" pty "$d/inner" | grep -q "terminal: 100x30 cells, 1000x600 pixels" || fail "cbang pty does not show the terminal"
"$cb" type "$d/outer" "b" >/dev/null; wait_for "<big>"
[ "$(tr -cd . < "$d/out" | wc -c)" -ge 300000 ] || fail "some of a large write went missing"
# asleep in between: ticks come from events only
sleep 0.5
"$cb" type "$d/outer" "w" >/dev/null; wait_for "ticks>"
n=$(tr -d '\n' < "$d/out" | sed -n 's/.*<slept \([0-9]*\) .*/\1/p')
[ "$n" -lt 40 ] || fail "it ticked $n times with nothing to do"
wait_for "this goes to the log" "$d/inner/binary/terminal.log"
grep -qF "this goes" "$d/out" && fail "print() reached the terminal"
if "$cb" upgrade "$d/inner" >/dev/null 2>&1; then fail "upgraded a program that has a terminal"; fi
"$cb" type "$d/outer" "q" >/dev/null; wait_for "<last words><END><rc 0>"
same_modes "quit"

# stopped and continued: by itself, from outside, and with a signal that nothing can catch
cat > "$d/jobs.sh" <<J
set -m
stty -g > $d/before; cp $d/before $d/first
$cb $d/inner --terminal
stty -g > $d/stopped1; echo '<shell>'; fg >/dev/null
stty -g > $d/stopped2; echo '<shell again>'; fg >/dev/null
echo '<third>'; stty sane; stty -g > $d/sane; fg >/dev/null
stty -g > $d/after; echo '<done>'; sleep 0.1
J
: > "$d/out"
"$cb" "$d/outer" --headless --fps 100 --allow pty -- "sh $d/jobs.sh" > "$d/out" 2> "$d/err" &
outer=$!
wait_for "<ok size 80 24 0 0 >"
"$cb" type "$d/outer" "z" >/dev/null; wait_for "<going><END>"; wait_for "<shell>"; wait_for "<back 1 >"
[ "$(modes "$d/first")" = "$(modes "$d/stopped1")" ] || fail "the shell did not get its terminal back"
"$cb" type "$d/outer" "$(printf '\003')" >/dev/null; wait_for "<byte 3 >"
inner=$("$cb" status "$d/inner" | sed -n 's/.*pid \([0-9]*\).*/\1/p' | head -n 1)
[ -n "$inner" ] || inner=$(pgrep -f "$d/inner --terminal" | head -n 1)
kill -TSTP "$inner"; wait_for "<shell again>"; wait_for "<back 2 >"
[ "$(modes "$d/first")" = "$(modes "$d/stopped2")" ] || fail "the shell did not get its terminal back (kill -TSTP)"
kill -STOP "$inner"; wait_for "<third>"; wait_for "<back 3 >"
"$cb" type "$d/outer" "$(printf '\003')" >/dev/null; wait_for "<back 3 ><byte 3 >"
# the program puts back what it began with; some shells (bash) then what they had themselves when they went on with it
"$cb" type "$d/outer" "q" >/dev/null; wait_for "<done>"; wait $outer || true
[ "$(modes "$d/after")" = "$(modes "$d/sane")" ] || same_modes "stopped and continued"

# told to stop, and crashing
run; "$cb" quit "$d/inner" >/dev/null; wait_for "<END><rc 0>"; same_modes "cbang quit"
run; kill -TERM "$(cat "$d/pid")"; wait_for "<END><rc 0>"; same_modes "SIGTERM"
run; kill -SEGV "$(cat "$d/pid")"; wait_for "<END>"; wait_for "<rc 139>"; same_modes "a crash"

# the terminal goes away: so does the program
run; "$cb" quit "$d/outer" >/dev/null; wait $outer || true
i=0; while "$cb" status "$d/inner" >/dev/null 2>&1; do i=$((i+1)); [ $i -lt 250 ] || fail "it outlived its terminal"; sleep 0.02; done
echo "terminal: ok"
