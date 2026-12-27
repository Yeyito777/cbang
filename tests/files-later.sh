#!/bin/sh
# Files written beside the program: in order, seen by the other file functions, there after the end, and a failure told of once.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-later.XXXXXXXX")
trap 'chmod -R u+w "$d"; rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int n; bool begun;
int wrongLeft; int wrongRight;
// Reads on different workers must not overwrite one another's path.
void left() {
    for (int i = 0; i < 200; i++) {
        if ((file_size("left.dat") catch -1) != 1) { wrongLeft += 1; }
    }
}
void right() {
    for (int i = 0; i < 200; i++) {
        if ((file_size("right.dat") catch -1) != 2) { wrongRight += 1; }
    }
}
byte big[1000000]; byte got[1000000];
void init() { }
void tick() {
    n += 1;
    if (n == 1 && !begun) {
        begun = true;
        for (int k = 0; k < 40; k++) { fill(big, (byte)(k + 1)); try file_write_later("dir/a.bin", big, 1000000 - k); }
        int size = try file_size("dir/a.bin");
        int m = try file_read("dir/a.bin", got);
        print("last one wins", size == 999961 && m == size && got[0] == 40 && got[999960] == 40, try file_writes_left());
        try file_write_later("b.txt", "1", 1); try file_write("b.txt", "2", 1);
        try file_read("b.txt", got); print("before a plain one", got[0] == '2');
        try file_write_later("c.txt", "1", 1); try file_remove("c.txt");
        print("removed", (file_size("c.txt") catch -1) == -1);
        int e = 0;
        file_write_later("../x", "1", 1) catch (w) { if (w == BadName) { e += 1; } }
        file_write_later("x", "1", 5) catch (w) { if (w == OutOfBounds) { e += 1; } }
        print("refused", e);
        try file_write_later("no/x", "1", 1);
        return;
    }
    if (n == 2) {
        int left = file_writes_left() catch (w) { print("told", w == IoError); 0; };
        if (left > 0) { n = 1; }
        return;
    }
    if (n == 3) {
        print("told once", try file_writes_left());
        try file_write("left.dat", "1", 1);
        try file_write("right.dat", "22", 2);
        for (int i = 0; i < 4; i++) { parallel { try left(); try right(); } }
        print("parallel reads", wrongLeft + wrongRight == 0);
        for (int k = 0; k < 60; k++) { fill(big, (byte)(k + 1)); try file_write_later("end.bin", big, 1000000); }
        quit();
    }
}
GAME
mkdir -p "$d/data"; : >"$d/data/no"
"$cb" build "$d" >/dev/null
CBANG_THREADS=2 "$cb" "$d" --headless --ticks 60 --fps 60 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
for want in "last one wins true 0" "before a plain one true" "removed true" "refused 2" "told true" "told once 0" "parallel reads true"; do
    grep -q "^$want" "$d/log" || { echo "missing: $want"; cat "$d/log"; exit 1; }
done
[ "$(wc -c <"$d/data/end.bin" | tr -d ' ')" = 1000000 ] && [ "$(head -c 1 "$d/data/end.bin" | od -An -tu1 | tr -d ' ')" = 60 ] || { echo "not all there after the end"; exit 1; }
[ -z "$(find "$d/data" -name '*.tmp')" ] || { echo "a half-written file is left"; exit 1; }
echo "files written later passed"
