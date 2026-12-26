#!/bin/sh
# Opt in on a desktop. Test both directions through the window thread.
set -eu
CB="${CBANG:-$PWD/cbang}"
d=$(mktemp -d /tmp/cbang-window.XXXXXX)
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat > "$d/changeable/main.cbang" <<'X'
int n;
int startW;
int startH;
int seen;
void init() {}
void tick() {
    n++;
    if (n == 15) {
        startW = window_width();
        startH = window_height();
        print("windowed", startW, startH);
        window_fullscreen(true);
    }
    if (seen == 0 && n > 15 && window_is_fullscreen()) {
        seen = n;
        print("entered", n, window_width(), window_height());
    }
    if (seen > 0 && n == seen + 15) { window_fullscreen(false); }
    if (seen > 0 && n > seen + 15 && !window_is_fullscreen() &&
        window_width() == startW && window_height() == startH) {
        print("restored", n, startW, startH);
        quit();
    }
    if (n >= 600) { print("timed out"); exit_status(1); quit(); }
}
X
"$CB" "$d" --scale 1 --size 480x320 --fps 60 > "$d/result" 2>&1 || { cat "$d/result"; exit 1; }
cat "$d/result"
grep -q '^restored ' "$d/result"
