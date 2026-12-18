#!/bin/sh
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-dump.XXXXXX")
trap '"$cb" quit "$d" >/dev/null 2>&1 || :; rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat > "$d/changeable/main.cbang" <<'GAME'
enum Tone { Soft, Loud }
struct Note { Tone tone; byte word[7]; int rows[1][2]; Note@ next; }
Note@ first;
Note@ stale;
Note@ notes[2];
Note line[*];
int values[*];
int grid[*][2];
long lo = -9223372036854775808L;
double d = 1.25d;
float f;
byte binary[4];
int ticks;
void init() {
    stale = try new Note;
    try free stale;
    first = try new Note;
    try first.next = stale;
    notes[1] = first;
    try resize(line, 1);
    try line[0].word[0] = 65;
    try line[0].tone = Loud;
    try line[0].rows[0][1] = 42;
    try resize(values, 18);
    try resize(grid, 1);
    try grid[0][1] = 23;
    binary[0] = 65; binary[3] = 255;
    for (int i = 0; i < 102; i++) { Note@ more = try new Note; }
}
void tick() { ticks++; }
GAME
"$cb" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
i=0
until "$cb" status "$d" >/dev/null 2>&1; do
    i=$((i+1))
    if [ "$i" -gt 500 ] || ! kill -0 "$pid"; then cat "$d/log"; exit 1; fi
    sleep .02
done
"$cb" dump "$d" > "$d/all"
cat > "$d/want" <<'TEXT'
  notes = [null, Note#0]
  stale = Note#0(stale)
  line = [{ tone = Loud, word = "A", rows = [[0, 42]], next = null }]
  grid = [[0, 23]]
  values = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, ... (18 total)]
  binary = [65, 0, 0, 255]
  lo = -9223372036854775808
  d = 1.25
  f = 0.0
TEXT
"$cb" dump "$d" notes stale line grid values binary lo d f > "$d/got"
diff -u "$d/want" "$d/got"
while IFS= read -r line; do grep -Fxq "$line" "$d/all"; done < "$d/want"
grep -Fxq 'Note: 103 alive' "$d/all"
grep -Fxq '  #0: tone = Soft, word = [0, 0, 0, 0, 0, 0, 0], rows = [[0, 0]], next = Note#0(stale)' "$d/all"
grep -Fxq '  ... and 3 more' "$d/all"
if "$cb" dump "$d" first noSuch >"$d/got" 2>"$d/error"; then exit 1; fi
test ! -s "$d/got"
grep -q 'unknown global noSuch' "$d/error"
"$cb" step "$d" 1 >/dev/null
test "$("$cb" dump "$d" ticks)" = '  ticks = 1'
