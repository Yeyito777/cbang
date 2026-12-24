#!/bin/sh
# Opus: tones through an encoder and a decoder and back, packets of every
# length, lost and damaged ones, and the handles. On a Mac twice, if it has libopus: with that and with the
# system's own.
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-opus.XXXXXX)
trap 'rm -rf "$d"' EXIT
fail() { echo "opus: $*" >&2; tail -n 60 "$d/out" >&2 2>/dev/null || true; exit 1; }
has() { grep -q -- "$1" "$d/out" || fail "wanted '$1'"; }
mkdir "$d/changeable" "$d/data"
cp tests/opus/packets.bin "$d/data/"
cat > "$d/changeable/main.cbang" <<'CB'
float sent[1920]; float heard[96000]; float pcm[11520]; byte packet[1276]; byte file[65536];
int stage; int bytes;

void refuse(const byte[] what, Error e) { print(what, e); }

// the strength of a tone in the `n` pairs of heard from `from` on, one side of them
double tone(const float[] s, int from, int n, int side, double hz) {
    double a = 0.0d; double b = 0.0d;
    for (int i = 0; i < n; i++) {
        double t = 6.283185307179586d * hz * (double)(from + i) / 48000.0d;
        double v = (double)try s[(from + i) * 2 + side];
        a += v * sin(t); b += v * cos(t);
    }
    return 2.0d * sqrt(a * a + b * b) / (double)n;
}
double loud(const float[] s, int from, int n, int side) {
    double sum = 0.0d;
    for (int i = 0; i < n; i++) { double v = (double)try s[(from + i) * 2 + side]; sum += v * v; }
    return sqrt(sum / (double)n);
}
bool near(double a, double b, double by) { return a - b <= by && b - a <= by; }

// a second of a tone on each side, there and back: is it what it was?
void round_trip(const byte[] what, int channels, int kind, int bitrate, double lhz, double rhz) {
    int e = try opus_encoder(channels, kind, bitrate);
    int d = try opus_decoder();
    bytes = 0;
    for (int k = 0; k < 50; k++) {
        for (int i = 0; i < 960; i++) {
            double t = 6.283185307179586d * (double)(k * 960 + i) / 48000.0d;
            float l = (float)(0.3d * sin(t * lhz)); float r = (float)(0.1d * sin(t * rhz));
            if (channels == 1) { try sent[i] = l; } else { try sent[i * 2] = l; try sent[i * 2 + 1] = r; }
        }
        int n = try opus_encode(e, sent, packet);
        bytes += n;
        if (try opus_decode(d, packet, 0, n, pcm) != 960) { print(what, "length"); }
        for (int i = 0; i < 1920; i++) { try heard[k * 1920 + i] = try pcm[i]; }
    }
    double l = try tone(heard, 9600, 24000, 0, lhz); double r = try tone(heard, 9600, 24000, 1, channels == 1 ? lhz : rhz);
    double all = try loud(heard, 9600, 24000, 0) * 1.41421356d;
    print(what, "left", try near(l, 0.3d, 0.02d), "right", try near(r, channels == 1 ? 0.3d : 0.1d, 0.02d), "nothing else", all - l < 0.02d,
          "bytes", bytes * 8 > bitrate / 4 && bytes * 8 < bitrate * 2);
    if (channels == 2 && lhz != rhz) {
        print(what, "apart", try tone(heard, 9600, 24000, 0, rhz) < 0.01d, try tone(heard, 9600, 24000, 1, lhz) < 0.01d);
    }
    try opus_close(e); try opus_close(d);
}

// a click: how much later does it come out?
void delay() {
    int e = try opus_encoder(1, OPUS_MUSIC, 128000);
    int d = try opus_decoder();
    int best = 0; double most = 0.0d;
    for (int k = 0; k < 10; k++) {
        fill(sent, 0.0);
        if (k == 5) { for (int i = 0; i < 24; i++) { try sent[480 + i] = 0.8; } }
        int n = try opus_encode(e, sent, packet);
        int got = try opus_decode(d, packet, 0, n, pcm);
        for (int i = 0; i < got; i++) {
            double v = fabs((double)try pcm[i * 2]);
            if (v > most) { most = v; best = k * 960 + i; }
        }
    }
    int late = best - (5 * 960 + 480 + 12);
    print("delay under 10 ms", late >= 0 && late < 480);
    try opus_close(e); try opus_close(d);
}

// packets of every length, made by libopus: a length and a kind before each
void lengths() {
    int size = try file_read("packets.bin", file);
    int d = try opus_decoder();
    int at = 0; int records = 0; int wrong = 0;
    while (at < size) {
        int n = try get_short(file, at); int frames = try get_short(file, at + 2);
        int got = opus_decode(d, file, at + 4, n, pcm) catch (e) { try refuse("packet:", e); got = 0; }
        if (got != frames) { wrong += 1; print("wanted", frames, "got", got); }
        // the fourth of each length on: 440 Hz at 0.3 on the left, 0.1 on the right, or 0.3 on both
        if (records % 6 >= 4 && frames >= 480) {
            double l = try loud(pcm, 0, frames, 0); double r = try loud(pcm, 0, frames, 1);
            double want = records / 6 % 2 == 0 ? 0.0707d : 0.2121d;
            double by = frames == 480 ? 0.09d : 0.03d;  // not a whole number of waves
            if (!try near(l, 0.2121d, by) || !try near(r, want, by)) { wrong += 1; print("loudness", frames, l, r); }
        }
        at += 4 + n; records += 1;
    }
    print("lengths", records, "wrong", wrong);
    try opus_close(d);
}

void loss() {
    int e = try opus_encoder(2, OPUS_VOICE, 64000);
    int d = try opus_decoder();
    int n = 0;
    for (int k = 0; k < 40; k++) {
        for (int i = 0; i < 960; i++) {
            float v = (float)(0.3d * sin(6.283185307179586d * 200.0d * (double)(k * 960 + i) / 48000.0d));
            try sent[i * 2] = v; try sent[i * 2 + 1] = v;
        }
        n = try opus_encode(e, sent, packet);
        if (k == 20) {
            if (try opus_lost(d, 960, pcm) != 960) { print("lost length"); }
            print("made up", try loud(pcm, 0, 960, 0) > 0.05d);
        } else { n = try opus_decode(d, packet, 0, n, pcm); }
    }
    print("on again", try near(try loud(pcm, 0, 960, 0), 0.212d, 0.03d));
    for (int k = 0; k < 50; k++) { try opus_lost(d, 960, pcm); }
    print("fades", try loud(pcm, 0, 960, 0) < 0.1d);
    if (try opus_lost(d, 5760, pcm) != 5760 || try opus_lost(d, 120, pcm) != 120) { print("lost length"); }
    n = opus_lost(d, 0, pcm) catch (x) { try refuse("lost 0:", x); }
    n = opus_lost(d, 100, pcm) catch (x) { try refuse("lost 100:", x); }
    n = opus_lost(d, 5880, pcm) catch (x) { try refuse("lost 5880:", x); }
    n = opus_lost(d, 960, sent) catch (x) { print("lost fits"); }
    float small[1919];
    n = opus_lost(d, 960, small) catch (x) { try refuse("lost small:", x); }
    // a decoder that was reset has heard nothing
    n = try opus_encode(e, sent, packet);
    n = try opus_decode(d, packet, 0, n, pcm);
    try opus_reset(d); try opus_reset(e);
    n = try opus_lost(d, 960, pcm);
    print("reset", try loud(pcm, 0, 960, 0) < 0.001d);
    n = try opus_encode(e, sent, packet);
    print("reset goes on", try opus_decode(d, packet, 0, n, pcm));
    try opus_close(e); try opus_close(d);
}

// a tone over a line that loses one packet in twenty: no click, not at its beginning either, and no gap
void line() {
    int e = try opus_encoder(1, OPUS_MUSIC, 64000);
    int d = try opus_decoder();
    int seed = 7; int lost = 0; int gaps = 0; float steepest = 0.0; float before = 0.0;
    for (int k = 0; k < 400; k++) {
        for (int i = 0; i < 960; i++) { try sent[i] = (float)(0.3d * sin(6.283185307179586d * 440.0d * (double)((k * 960 + i) % 48000) / 48000.0d)); }
        int n = try opus_encode(e, sent, packet);
        seed = seed * 1103515245 + 12345;
        if (k > 2 && try (((seed >> 16) & 0x7fff) % 20) == 0) { lost += 1; n = try opus_lost(d, 960, pcm); }
        else { n = try opus_decode(d, packet, 0, n, pcm); }
        for (int i = 0; i < 960; i++) {
            float step = fabs(try pcm[i * 2] - before);
            if (step > steepest) { steepest = step; }
            before = try pcm[i * 2];
        }
        if (k > 0 && (try loud(pcm, 0, 480, 0) < 0.1d || try loud(pcm, 480, 480, 0) < 0.1d)) { gaps += 1; }
    }
    print("line", lost > 10, "gaps", gaps, "clicks", steepest > 0.03);
    if (steepest > 0.03) { print("steepest", steepest); }
    try opus_close(e); try opus_close(d);
}

void rules() {
    int d = try opus_decoder(); int e = try opus_encoder(1, OPUS_VOICE, 32000);
    fill(sent, 0.0);
    int n = opus_encoder(3, OPUS_VOICE, 32000) catch (x) { try refuse("channels:", x); }
    n = opus_encoder(1, 7, 32000) catch (x) { try refuse("kind:", x); }
    float few[959];
    n = opus_encode(e, few, packet) catch (x) { try refuse("few samples:", x); }
    byte little[1275];
    n = opus_encode(e, sent, little) catch (x) { try refuse("little room:", x); }
    n = opus_encode(d, sent, packet) catch (x) { try refuse("encode with a decoder:", x); }
    int size = try opus_encode(e, sent, packet);
    n = opus_decode(e, packet, 0, size, pcm) catch (x) { try refuse("decode with an encoder:", x); }
    n = opus_lost(e, 960, pcm) catch (x) { try refuse("lose with an encoder:", x); }
    opus_bitrate(d, 1000) catch (x) { try refuse("a decoder's bitrate:", x); }
    n = opus_decode(d, packet, 0, 1277, pcm) catch (x) { try refuse("past the end:", x); }
    n = opus_decode(d, packet, -1, 5, pcm) catch (x) { try refuse("before it:", x); }
    n = opus_decode(d, packet, 1276, 0, pcm) catch (x) { try refuse("no bytes:", x); }
    float small[1919];
    n = opus_decode(d, packet, 0, size, small) catch (x) { try refuse("small:", x); }
    print("then", try opus_decode(d, packet, 0, size, pcm));
    // samples that are no numbers
    float zero = 0.0; fill(sent, zero / zero); n = try opus_encode(e, sent, packet);
    fill(sent, 1.0 / zero); n = try opus_encode(e, sent, packet);
    n = try opus_decode(d, packet, 0, n, pcm);
    float worst = 0.0;
    for (int i = 0; i < 1920; i++) { float v = try pcm[i]; if (!(fabs(v) < 4.0)) { worst = 9.0; } }
    print("numbers", worst == 0.0);
    // the bit rate changes while it runs
    int low = 0; int high = 0;
    for (int k = 0; k < 60; k++) {
        for (int i = 0; i < 960; i++) { try sent[i] = (float)(rand() % 2000 - 1000) / 5000.0; }
        if (k == 30) { try opus_bitrate(e, 96000); }
        n = try opus_encode(e, sent, packet);
        if (k < 30) { low += n; } else { high += n; }
    }
    print("bitrate", high * 2 > low * 3);
    try opus_bitrate(e, -5); try opus_bitrate(e, 2000000000);
    n = try opus_encode(e, sent, packet);
    try opus_close(e);
    n = opus_encode(e, sent, packet) catch (x) { try refuse("closed encoder:", x); }
    opus_close(e) catch (x) { try refuse("closed twice:", x); }
    try opus_close(d);
    n = opus_decode(d, packet, 0, size, pcm) catch (x) { try refuse("closed decoder:", x); }
    n = opus_lost(d, 960, pcm) catch (x) { try refuse("closed, lost:", x); }
    opus_reset(d) catch (x) { try refuse("closed, reset:", x); }
    opus_reset(0) catch (x) { try refuse("no handle:", x); }
    opus_close(-1) catch (x) { try refuse("no such handle:", x); }
    // all there can be, twice over: none is lost
    int old = 0;
    for (int again = 0; again < 2; again++) {
        int many[65]; n = 0;
        while (n < 65) {
            int h = (n % 2 == 0 ? opus_decoder() : opus_encoder(2, OPUS_MUSIC, 64000)) catch (x) { if (again == 0) { try refuse("too many:", x); } break; }
            try many[n] = h; n += 1;
        }
        print("open", n, try many[0] != old);
        old = try many[0];
        for (int i = 0; i < n; i++) { try opus_close(try many[i]); }
    }
}

// whatever the bytes are, it answers and goes on
void garbage() {
    int d = try opus_decoder(); int good = 0; int bad = 0;
    byte g[300]; byte real[1276];
    int e = try opus_encoder(2, OPUS_MUSIC, 96000);
    for (int i = 0; i < 1920; i++) { try sent[i] = (float)(rand() % 2000 - 1000) / 5000.0; }
    int size = try opus_encode(e, sent, real);
    for (int k = 0; k < 1500; k++) {
        int n = 1 + rand() % 299;
        if (k % 3 == 0) {                               // a real one with holes, or cut short
            n = 1 + try (rand() % (size < 300 ? size : 300));
            for (int i = 0; i < n; i++) { try g[i] = rand() % 9 == 0 ? (byte)(rand() % 256) : try real[i]; }
        } else { for (int i = 0; i < n; i++) { try g[i] = (byte)(rand() % 256); } }
        int got = opus_decode(d, g, 0, n, pcm) catch (x) { got = -1; if (x != IoError) { try refuse("garbage:", x); } }
        if (got > 0 && got <= 5760) { good += 1; } else { bad += 1; }
        // from the last bytes of an array, so that reading on would be seen
        int few = n < 8 ? n : 8;
        got = opus_decode(d, g, 300 - few, few, pcm) catch (x) { got = -1; }
    }
    print("garbage", good > 100, bad > 100);
    int n = try opus_decode(d, real, 0, size, pcm);
    n = try opus_decode(d, real, 0, size, pcm);
    print("after it", n, try loud(pcm, 0, 960, 0) > 0.05d);
}

void init() {
    int d = opus_decoder() catch (e) { print("no Opus here:", e); quit(); return; }
    try opus_close(d);
}
void tick() {
    if (stage == 0) { try round_trip("voice", 1, OPUS_VOICE, 64000, 440.0d, 0.0d); }
    else if (stage == 1) { try round_trip("low voice", 1, OPUS_VOICE, 24000, 300.0d, 0.0d); }
    else if (stage == 2) { try round_trip("music", 2, OPUS_MUSIC, 128000, 440.0d, 1000.0d); }
    else if (stage == 3) { try round_trip("stereo voice", 2, OPUS_VOICE, 64000, 440.0d, 440.0d); }
    else if (stage == 4) { try delay(); }
    else if (stage == 5) { try lengths(); }
    else if (stage == 6) { try loss(); }
    else if (stage == 7) { try line(); }
    else if (stage == 8) { try rules(); }
    else if (stage == 9) { try garbage(); }
    else { print("done"); quit(); }                     // with two still open
    stage += 1;
}
CB
all_well() {
    CBANG_BUDGET=2000000000 "$cb" "$d" --headless > "$d/out" 2>&1 || fail "it crashed"
    if grep -q "^no Opus here" "$d/out"; then echo "opus: skipped, this machine has none"; exit 0; fi
    for what in voice "low voice" music "stereo voice"; do has "^$what left true right true nothing else true bytes true$"; done
    has "^music apart true true$"
    has "^delay under 10 ms true$"
    has "^lengths 108 wrong 0$"
    has "^made up true$"
    has "^on again true$"
    has "^fades true$"
    has "^line true gaps 0 clicks false$"
    for what in "lost 0" "lost 100" "lost 5880" channels kind "few samples" "past the end" "before it"; do has "^$what: OutOfBounds$"; done
    for what in "lost small" "little room" small; do has "^$what: TooBig$"; done
    grep -q "^lost fits\|^lost length" "$d/out" && fail "a lost packet has the wrong length"
    has "^reset true$"
    has "^reset goes on 960$"
    for what in "encode with a decoder" "decode with an encoder" "lose with an encoder" "a decoder's bitrate" "closed encoder" "closed twice" "closed decoder" \
        "closed, lost" "closed, reset" "no handle" "no such handle"; do has "^$what: BadHandle$"; done
    has "^no bytes: IoError$"
    has "^then 960$"
    has "^numbers true$"
    has "^bitrate true$"
    has "^too many: TooMany$"
    [ "$(grep -c "^open 64 true$" "$d/out")" = 2 ] || fail "64 at once"
    has "^garbage true true$"
    has "^after it 960 true$"
    has "^done$"
}
all_well
if [ "$(uname)" = Darwin ]; then export CBANG_OPUS=system; all_well; fi
echo "opus: ok"
