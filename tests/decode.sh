#!/bin/sh
# Decoders: pictures and sound out of tests/decode/clip.bin (made by make.py
# beside it), in order and on time; beginning in the middle, flushing, damaged
# data, streams that change, and a program that does not keep up.
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-decode.XXXXXX)
trap 'rm -rf "$d"' EXIT
fail() { echo "decode: $*" >&2; tail -n 30 "$d/out" >&2 2>/dev/null || true; exit 1; }
has() { grep -q -- "$1" "$d/out" || fail "wanted '$1'"; }
mkdir "$d/changeable" "$d/data"
cp tests/decode/clip.bin "$d/data/"
cat > "$d/changeable/main.cbang" <<'CB'
byte clip[65536]; int size;
int recs[128]; int nrecs;              // where each record begins
int d; int stage; int waited; int got; int wrong; int firstn; long before; long late;
byte y[8192]; byte u[2048]; byte v[2048]; int info[4]; float s[16384];
int nsound; long at0; double left[10]; double right[10]; double both[10]; int count[10];

int pass; int alone; byte held[30];              // how many it was still keeping after each picture

int kind(int r) { return try clip[try recs[r]]; }
long time_of(int r) { return (long)try get_int(clip, try recs[r] + 1); }
void send(int r) {
    int at = try recs[r];
    try decoder_send(d, clip, at + 13, try get_int(clip, at + 9), try time_of(r));
}
// the units of one kind, from the n-th of them
void send_from(int k, int n) {
    for (int r = 0; r < nrecs; r++) {
        if (try kind(r) == k) { if (n <= 0) { try send(r); } n -= 1; }
    }
}
int open_sound() {
    for (int r = 0; r < nrecs; r++) {
        if (try kind(r) == 3) {
            int at = try recs[r]; byte setup[64]; int n = try get_int(clip, at + 9);
            for (int i = 0; i < n; i++) { try setup[i] = try clip[at + 13 + i]; }
            return try decoder_open(DECODE_AAC, setup, n);
        }
    }
    return 0;
}
bool near(int a, int b, int by) { return a - b <= by && b - a <= by; }

// takes what is ready; a picture must be the one its time says
void take(int w, int h) {
    while (decoder_ready(d) > 0) {
        long us = try decoder_time(d, 0);
        int n = (int)((us * 3L + 50000L) / 100000L);
        if (got == 0) { firstn = n; }
        else if (us <= before) { wrong += 1; }
        before = us;
        try decoder_picture(d, info);
        if (try info[0] != w || try info[1] != h || try info[2] != 601 || try info[3] != 0) { wrong += 1; }
        int a = try decoder_read(d, 0, y); int b = try decoder_read(d, 1, u); int c = try decoder_read(d, 2, v);
        if (a != w * h || b != (w / 2) * (h / 2) || c != b) { wrong += 1; }
        for (int i = 0; i < a; i++) { if (!try near(try y[i], 20 + 6 * n, 2)) { wrong += 1; } }
        for (int i = 0; i < b; i++) { if (!try near(try u[i], 200 - 3 * n, 2) || !try near(try v[i], 100 + 2 * n, 2)) { wrong += 1; } }
        got += 1;
        try decoder_drop(d, 1);
    }
}
bool finished() { return decoder_ready(d) == 0 && decoder_state(d) != DECODER_BUSY; }
void next(const byte[] what) {
    print(what, "first", firstn, "got", got, "wrong", wrong, "errors", decoder_errors(d), "state", decoder_state(d));
    got = 0; wrong = 0; firstn = -1; stage += 1; waited = 0;
}
void refuse(const byte[] what, Error e) { print(what, e); }

void rules() {
    int none = decoder_open(9, "", 0) catch (e) { try refuse("codec:", e); }
    none = decoder_open(DECODE_AAC, "x", 1) catch (e) { try refuse("setup:", e); }
    none = decoder_open(DECODE_H264, "abc", 4) catch (e) { try refuse("setup length:", e); }
    decoder_send(77, clip, 0, 1, 0L) catch (e) { try refuse("no decoder:", e); }
    print("nothing", decoder_state(77), decoder_ready(-1), decoder_errors(0), decoder_queued(4097));
    decoder_send(d, clip, 65530, 7, 0L) catch (e) { try refuse("past the end:", e); }
    decoder_send(d, clip, -1, 7, 0L) catch (e) { try refuse("before it:", e); }
    long t = decoder_time(d, 0) catch (e) { try refuse("time:", e); }
    decoder_picture(d, info) catch (e) { try refuse("picture:", e); }
    none = decoder_read(d, 0, y) catch (e) { try refuse("read:", e); }
    int more[65]; int n = 0;
    for (int i = 0; i < 65; i++) {
        int x = decoder_open(DECODE_H264, "", 0) catch (e) { try refuse("too many:", e); break; }
        try more[i] = x; n += 1;
    }
    print("opened", n);
    for (int i = 0; i < n; i++) { try decoder_close(try more[i]); }
    int old = try more[0];
    decoder_close(old) catch (e) { try refuse("closed:", e); }
}

void init() {
    size = try file_read("clip.bin", clip);
    int at = 0;
    while (at < size) { try recs[nrecs] = at; nrecs += 1; at += 13 + try get_int(clip, at + 9); }
    d = decoder_open(DECODE_H264, "", 0) catch (e) { print("no decoder here:", e); quit(); return; }
    try rules();
    try send_from(1, 0);
    try decoder_end(d);
}

void tick() {
    waited += 1;
    if (waited > 400) { print("stuck in stage", stage); quit(); return; }
    if (decoder_state(d) == DECODER_FAILED) { print("no decoder here"); quit(); return; }
    if (stage == 0) {                                   // all of it
        try take(64, 48);
        if (try finished()) { try next("whole:"); try send_from(1, 3); try decoder_end(d); }
    } else if (stage == 1) {                            // from the middle: nothing before the next place to begin
        try take(64, 48);
        if (try finished()) { try next("middle:"); try send_from(1, 0); }
    } else if (stage == 2) {                            // nobody takes them
        if (waited > 60 || decoder_ready(d) >= 16 && waited > 10) {
            int n = decoder_ready(d);
            if (n < 16 || n > 20 || decoder_state(d) != DECODER_BUSY) { print("kept", n, decoder_state(d)); wrong += 1; }
            byte small[10];
            int x = decoder_read(d, 0, small) catch (e) { try refuse("small:", e); }
            x = decoder_read(d, 3, y) catch (e) { try refuse("plane:", e); }
            x = decoder_read(d, -1, y) catch (e) { try refuse("plane:", e); }
            long t = decoder_time(d, n) catch (e) { try refuse("too far:", e); }
            t = decoder_time(d, -1) catch (e) { try refuse("too near:", e); }
            print("behind", decoder_queued(d) > 0);
            try decoder_flush(d);
            print("flushed", decoder_ready(d), decoder_queued(d));
            try send_from(1, 15);                       // only these from now on
            try decoder_end(d);
            try next("behind:");
        }
    } else if (stage == 3) {
        try take(64, 48);
        if (try finished()) { try next("flushed:"); try send_from(4, 0); try decoder_end(d); }
    } else if (stage == 4) {                            // another size
        try take(98, 50);
        if (try finished()) { try next("other size:"); try send_from(1, 0); try send_from(4, 0); try decoder_end(d); firstn = 0; }
    } else if (stage == 5) {                            // from one size to another, with nothing between
        while (decoder_ready(d) > 0) {
            try decoder_picture(d, info);
            if (try info[0] != (got < 30 ? 64 : 98)) { wrong += 1; }
            got += 1;
            try decoder_drop(d, 1);
        }
        if (try finished()) { try next("both:"); try send_from(5, 0); try send_from(5, 0); }
    } else if (stage == 6) {                            // pictures larger than it takes
        if (decoder_state(d) != DECODER_BUSY && (decoder_state(d) == DECODER_TOO_BIG || waited > 100)) {
            try next("too big:"); try decoder_flush(d); try send_from(1, 0); try decoder_end(d);
        }
    } else if (stage == 7) {
        try take(64, 48);
        if (try finished()) {
            try next("after too big:");
            byte junk[4096];
            for (int k = 0; k < 40; k++) {
                for (int i = 0; i < 4096; i++) { try junk[i] = (byte)(rand() % (k < 20 ? 256 : 4)); }
                try decoder_send(d, junk, 0, 4096, (long)k);
            }
            for (int r = 0; r < nrecs; r++) {           // and every unit with a hole in it
                if (try kind(r) == 1) {
                    int at = try recs[r]; int n = try get_int(clip, at + 9);
                    copy(junk, clip);
                    for (int i = 0; i < n; i++) { try junk[i] = try clip[at + 13 + i]; if (i > 40 && i % 7 == 0) { try junk[i] = (byte)(rand() % 256); } }
                    try decoder_send(d, junk, 0, n, try time_of(r));
                }
            }
            try decoder_end(d);
        }
    } else if (stage == 8) {                            // whatever comes of damage, it goes on after it
        while (decoder_ready(d) > 0) { try decoder_drop(d, 5); }
        if (try finished()) { stage += 1; waited = 0; got = 0; wrong = 0; try decoder_flush(d); try send_from(1, 0); try decoder_end(d); }
    } else if (stage == 9) {
        try take(64, 48);
        if (try finished()) {
            try next("after damage:");
            stage = 11;
        }
    } else if (stage == 11) {                           // each alone: what can come out does, before the next is sent
        try take(64, 48);
        if (try finished()) {
            if (alone > 0) { try held[alone - 1] = (byte)('0' + alone - got); }
            if (alone < 30) {
                int n = alone;
                for (int r = 0; r < nrecs; r++) { if (try kind(r) == (pass == 0 ? 1 : 6)) { if (n == 0) { try send(r); } n -= 1; } }
                alone += 1; waited = 0;
                return;
            }
            print(pass == 0 ? "held" : pass == 1 ? "unsaid" : "live", held, "wrong", wrong, "errors", decoder_errors(d));
            pass += 1;
            try decoder_close(d);
            d = try decoder_open(pass == 2 ? DECODE_H264_LIVE : DECODE_H264, "", 0);
            if (pass < 3) { alone = 0; got = 0; wrong = 0; firstn = -1; waited = 0; return; }
            got = 0; wrong = 0; firstn = -1; stage = 10; waited = 0;
            try send_from(1, 0);
            try decoder_close(d);                       // while it is at work
            d = try open_sound();
            try send_from(2, 0);
            try decoder_end(d);
        }
    } else if (stage == 10) {
        while (true) {
            if (decoder_ready(d) == 0) { break; }
            long us = try decoder_time(d, 0);
            int n = try decoder_sound(d, s);
            if (n == 0) { break; }
            if (nsound == 0) { at0 = us; }
            // the samples follow on from each other
            late = us - at0 - (long)nsound * 1000000L / 48000L;
            if (late > 40L || late < -40L) { wrong += 1; }
            for (int i = 0; i < n; i++) {
                double t = (double)(int)(us - at0) / 1000000.0d + (double)(int)at0 / 1000000.0d + (double)i / 48000.0d;
                int slot = t < 0.0d ? 0 : (int)(t * 10.0d);
                if (slot > 9) { slot = 9; }
                double l = (double)try s[i * 2]; double r = (double)try s[i * 2 + 1];
                if (slot == 6) { try both[0] += l * sin(t * 2764.601535d); try both[1] += l * cos(t * 2764.601535d); }
                if (slot == 3) { try both[2] += r * sin(t * 6283.185307d); try both[3] += r * cos(t * 6283.185307d); }
                try left[slot] += l * l; try right[slot] += r * r; try count[slot] += 1;
            }
            nsound += n;
        }
        if (try finished()) {
            print("sound: wrong", wrong, "errors", decoder_errors(d), "seconds ok", nsound > 48000 && nsound < 51200);
            for (int i = 0; i < 10; i++) { print("tenth", i, "left", (int)(try left[i] / 48.0d), "right", (int)(try right[i] / 48.0d)); }
            print("in step", try both[0] / 2400.0d > 0.49d, try both[2] / 2400.0d > 0.24d,
                  try both[1] / 2400.0d < 0.01d && try both[1] / 2400.0d > -0.01d, try both[3] / 2400.0d < 0.01d && try both[3] / 2400.0d > -0.01d);
            int n = decoder_read(d, 0, y) catch (e) { try refuse("no picture:", e); }
            for (int i = 0; i < 40; i++) {              // more at once than there is time for
                int x = decoder_open(DECODE_H264, "", 0) catch (e) { break; }
                int keep = d; d = x;
                try send_from(1, 0);
                d = keep;
                try decoder_close(x);
            }
            print("done");
            quit();                                     // with one still open
        }
    }
    tick_wait(stage == 2 ? 10 : 5000);         // a decoder wakes the program: without that this would take minutes
}
CB
skipped=
run() {
    "$cb" "$d" --headless > "$d/out" 2>&1 & pid=$!
    i=0
    while kill -0 $pid 2>/dev/null; do
        i=$((i+1))
        [ "$i" -lt 600 ] || { kill $pid; fail "did not end"; }
        sleep 0.1
    done
    wait $pid || fail "it crashed"
    if grep -q "^no decoder here" "$d/out"; then echo "decode: skipped, this machine has no decoder"; skipped=1; return; fi
    has "^codec: NotFound$"
    has "^setup: NotFound$"
    has "^setup length: OutOfBounds$"
    has "^no decoder: BadHandle$"
    has "^nothing 0 0 0 0$"
    for what in "past the end" "before it" time picture read "too far" "too near" plane; do has "^$what: OutOfBounds$"; done
    has "^too many: TooMany$"
    has "^opened 63$"
    has "^closed: BadHandle$"
    has "^whole: first 0 got 30 wrong 0 errors 0 state 2$"
    has "^middle: first 15 got 15 wrong 0 errors 0 state 2$"
    has "^small: TooBig$"
    has "^behind true$"
    has "^flushed 0 0$"
    has "^behind: first -1 got 0 wrong 0 "
    has "^flushed: first 15 got 15 wrong 0 errors 0 state 2$"
    has "^other size: first 0 got 5 wrong 0 errors 0 state 2$"
    has "^both: first 0 got 35 wrong 0 errors 0 state 2$"
    has "^too big: first -1 got 0 wrong 0 errors 0 state 4$"
    has "^after too big: first 0 got 30 wrong 0 errors 0 state 2$"
    has "^after damage: first 0 got 30 wrong 0 errors 0 state 2$"
    has "^sound: wrong 0 errors 0 seconds ok true$"
    has "^in step true true true true$"
    has "^tenth 2 left 0 right 0$"
    has "^tenth 9 left 0 right 0$"
    has "^no picture: OutOfBounds$"
    has "^unsaid 123.*122.* wrong 0 errors 0$"
    has "^live 0\{30\} wrong 0 errors 0$"
    has "^done$"
}
# With one thread and with four, where the decoder has threads at all; none of it may show.
run
[ -z "$skipped" ] || exit 0
one=$(grep -E "^(held|unsaid|live) " "$d/out")
if [ "$(uname)" != Darwin ]; then
    export CBANG_TEST_DECODE_THREADS=4
    run
    [ "$(grep -E "^(held|unsaid|live) " "$d/out")" = "$one" ] || fail "with threads, pictures are kept back: $one"
fi
echo "decode: ok"
