#!/bin/sh
# Live migration regressions, including multi-unit calls and rollback.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1 CBANG_JOBS=2 CBANG_BUDGET=1000
d=$(mktemp -d /tmp/cbang-migrations.XXXXXX)
mkdir -p "$d/changeable/assets" "$d/parts" "$d/maps"
echo 'int experience = 27;' > "$d/parts/player.cbang"
echo 'level one' > "$d/maps/level.txt"
ln -s ../parts "$d/changeable/parts"
ln -s ../../maps "$d/changeable/assets/maps"
cleanup() {
    if [ -n "${second:-}" ]; then
        "$CB" quit "$d@2" >/dev/null 2>&1 || :
        wait "$second" || cat "$d/second" >&2
    fi
    "$CB" quit "$d@1" >/dev/null 2>&1 || :
    if [ -n "${pid:-}" ]; then wait "$pid" || cat "$d/log" >&2; fi
    rm -rf "$d"
}
trap cleanup EXIT
main="$d/changeable/main.cbang"
mig="$d/changeable/migrate.cbang"
cat > "$main" <<'X'
enum Tint { RED, GREEN }
struct Node { int value; Node@ next; int samples[2]; Tint tint; }
struct Box { Node@ link; }
Box boxes[2];
Node@ start;
Node@ dead;
int points;
void init() {
    points = 7;
    start = try new Node;
    Node@ b = try new Node;
    dead = try new Node;
    try free dead;
    try start.next = b;
    try b.next = start;
    try start.value = 3;
    try b.value = 5;
    try b.samples[1] = 8;
    try b.tint = GREEN;
    boxes[1].link = b;
}
void tick() { points += 1; }
X
"$CB" "$d" --headless --paused >"$d/log" 2>&1 &
pid=$!
i=0
until "$CB" status "$d" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -ge 200 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$d/log" >&2; exit 1; fi
    sleep 0.05
done
has() {
    case $1 in *"$2"*) ;; *) printf 'expected %s in\n%s\n' "$2" "$1" >&2; exit 1 ;; esac
}
refuse() {
    cat > "$mig"
    if out=$("$CB" apply "$d" --quick 2>&1); then echo "unexpectedly accepted $out" >&2; exit 1; fi
    has "$out" "$1"
    test -f "$mig"
    test "$before" = "$("$CB" dump "$d")"
}
# A directory the scanner cannot reach must not be mistaken for a
# deletion. Even a successful retry would lose the dropped state.
before=$("$CB" dump "$d")
has "$before" 'experience = 27'
running=$("$CB" status "$d")
for part in parts maps; do
    mv "$d/$part" "$d/away"
    if out=$("$CB" apply "$d" --quick 2>&1); then echo "accepted missing $part: $out" >&2; exit 1; fi
    has "$out" "$part"
    mv "$d/away" "$d/$part"
    test "$running" = "$("$CB" status "$d")"
    test "$before" = "$("$CB" dump "$d")"
done
# A failed seek must not turn the source into an empty file. Keep the
# pipe open for both ends so a blocking open would not hang the test.
rm "$d/parts/player.cbang"
mkfifo "$d/parts/player.cbang"
if out=$("$CB" apply "$d" --quick 3<>"$d/parts/player.cbang" 2>&1); then echo "accepted a pipe: $out" >&2; exit 1; fi
has "$out" 'cannot read'
rm "$d/parts/player.cbang"
# An embedded zero is not end of file. A truncated source would drop
# experience, and a truncated migration would run only its first part.
printf '\000int experience = 27;\n' > "$d/parts/player.cbang"
if out=$("$CB" apply "$d" --quick 2>&1); then echo "accepted truncated source: $out" >&2; exit 1; fi
has "$out" 'zero byte'
echo 'int experience = 27;' > "$d/parts/player.cbang"
echo '// new code' >> "$main"
printf 'migrate state(old, new) { new.points = 1; }\000bad\n' > "$mig"
if out=$("$CB" apply "$d" --quick 2>&1); then echo "accepted truncated migration: $out" >&2; exit 1; fi
has "$out" 'zero byte'
test "$before" = "$("$CB" dump "$d")"
rm "$mig"
cat > "$main" <<'X'
void update() {}
void init() {}
void tick() { phase(50) update(); }
X
refuse 'tick with phases can only be called by the holder' <<'X'
migrate state(old, new) { try tick(); }
X
cat > "$main" <<'X'
enum Tint { GREEN, RED }
struct Added { int pad; }
struct Vertex { int amount; Vertex@ edge; int data[3]; Tint tint; int neighbour; }
struct Box { Vertex@ link; }
Box entries[3];
Vertex@ head;
Vertex@ dead;
int score;
int total;
int verified;
int twice(int x) { return abs(x) * 2; }
void init() {}
void tick() {
    Vertex@ fresh = try new Vertex;
    if (alive(dead) || !alive(fresh) || try head.edge != entries[1].link) { return; }
    if (try head.edge.edge == head && try head.edge.tint == GREEN) { verified = 1; }
}
X
refuse 'removed field' <<'X'
migrate state.missing to score;
X
refuse 'only be renamed once' <<'X'
migrate state.points to score;
migrate state.points to total;
X
refuse 'changes type' <<'X'
migrate state.points to head;
X
refuse 'only be renamed once' <<'X'
migrate Node to Vertex;
migrate Node to Added;
X
refuse 'read-only' <<'X'
migrate state(old, new) { try old.start.value = 10; }
X
refuse 'read-only' <<'X'
migrate state(old, new) { try fill(old.start.samples, 10); }
X
refuse 'only follow old handles' <<'X'
migrate state(old, new) { try new.head.amount = 10; }
X
refuse 'only inspect old handles' <<'X'
migrate state(old, new) { if (alive(new.head)) { new.total = 1; } }
X
refuse 'cannot call file_write' <<'X'
migrate state(old, new) { try file_write("bad", "bad", 3); }
X
refuse 'migrate cannot use unsafe code' <<'X'
migrate Node to Vertex;
migrate state(old, new) { unsafe { new.total = old.points; } }
X
refuse 'cannot call print' <<'X'
migrate state(old, new) { print(old.points); }
X
refuse 'not pure: uses rand' <<'X'
int sneaky() { return rand(); }
int indirect() { return try sneaky(); }
migrate state(old, new) { new.total = try indirect(); }
X
refuse 'not pure: uses a global' <<'X'
void mutate() { total = 1; }
migrate state(old, new) { try mutate(); }
X
refuse 'not pure: uses a pool' <<'X'
int inspect(Vertex@ h) { return try h.amount; }
migrate state(old, new) { new.total = try inspect(new.head); }
X
refuse 'OutOfBudget' <<'X'
migrate Node to Vertex;
void spin() { while (true) {} }
migrate state(old, new) { try spin(); }
X
refuse 'DepthExceeded' <<'X'
migrate Node to Vertex;
depth(3) int recurse(int x) { return try recurse(x + 1); }
migrate state(old, new) { new.total = try recurse(0); }
X
refuse 'StaleHandle' <<'X'
migrate Node to Vertex;
migrate state(old, new) { new.total = try old.dead.value; }
X
refuse 'DivByZero' <<'X'
migrate Node to Vertex;
int convert(int x) { return try 10 / (5 - x); }
migrate Vertex(old, new) { new.amount = try convert(old.value); }
migrate state(old, new) { new.total = 90; }
X
test ! -f "$d/data/bad"
"$CB" step "$d" 1 >/dev/null
has "$("$CB" dump "$d")" 'points = 8'
cat > "$mig" <<'X'
migrate Vertex.value to amount;
migrate Node to Vertex;
migrate Vertex.next to edge;
migrate Vertex.samples to data;
migrate state.start to head;
migrate state.points to score;
migrate state.boxes to entries;
depth(10) int add(int x) { if (x == 0) { return 0; } return 1 + try add(x - 1); }
int sample(const int[] a) { return try a[1]; }
migrate Vertex(old, new) {
    new.neighbour = try twice(try old.next.value);
    new.amount += 100;
}
migrate state(old, new) {
    if (!alive(old.start) || alive(old.dead)) { fail StaleHandle; }
    new.total = count(Node);
    for (Node@ n in Node) {
        new.total += try add(try n.value);
        new.total += try sample(n.samples);
    }
    new.head = try old.start.next.next;
}
X
out=$("$CB" apply "$d" --quick)
has "$out" 'memory migrated'
test ! -f "$mig"
"$CB" step "$d" 1 >/dev/null
out=$("$CB" dump "$d")
has "$out" 'score = 8'
has "$out" 'total = 18'
has "$out" 'verified = 1'
has "$out" '#0: amount = 103, edge = Vertex#1, data = [0, 0, 0], tint = RED, neighbour = 10'
has "$out" '#1: amount = 105, edge = Vertex#0, data = [0, 8, 0], tint = GREEN, neighbour = 6'
# Rename without callbacks, including an unchanged pool handed over whole.
sed 's/Vertex/Item/g; s/score/reward/g' "$main" > "$d/next"
mv "$d/next" "$main"
cat > "$mig" <<'X'
migrate Vertex to Item;
migrate state.score to reward;
X
out=$("$CB" apply "$d" --quick)
has "$out" 'memory migrated'
test ! -f "$mig"
out=$("$CB" dump "$d")
has "$out" 'reward = 8'
has "$out" 'head = Item#0'
has "$out" '#1: amount = 105, edge = Item#0'
# What values mean can change where the layout stays: the migration runs with that change, once.
cat > "$mig" <<'X'
migrate state(old, new) { new.reward = try (old.reward / (old.reward - old.reward)); }
X
before=$("$CB" dump "$d")
echo '// reward is in thousandths' >> "$main"
if out=$("$CB" apply "$d" --quick 2>&1); then echo "unexpectedly accepted $out" >&2; exit 1; fi
has "$out" 'DivByZero'
test "$before" = "$("$CB" dump "$d")"
cat > "$mig" <<'X'
migrate state(old, new) { new.reward = old.reward * 1000; }
migrate Item(old, new) { new.amount = old.amount + 1; }
X
out=$("$CB" apply "$d" --quick)
has "$out" 'memory migrated, its layout as before'
test ! -f "$mig"
out=$("$CB" dump "$d")
has "$out" 'reward = 8000'
has "$out" 'head = Item#0'
has "$out" '#1: amount = 106, edge = Item#0'
sed 's/^int reward/int added; int reward/' "$main" > "$d/next"
mv "$d/next" "$main"
has "$("$CB" apply "$d" --quick)" 'memory migrated to the new layout'
has "$("$CB" dump "$d")" 'reward = 8000'
# by itself it is no change
echo 'migrate state(old, new) { new.reward = 1; }' > "$mig"
out=$("$CB" apply "$d" --quick)
has "$out" 'nothing changed'
has "$out" 'it runs with a change of the source'
test -f "$mig"
has "$("$CB" dump "$d")" 'reward = 8000'
# A one-shot helper may share a name with a builtin used by the running game.
cat > "$main" <<'X'
int reward;
int factor = 3;
void init() {}
void tick() {
    if (asset_version("maps/level.txt") == 0) { fail NotFound; }
    reward = try abs(-8) * factor;
}
X
cat > "$mig" <<'X'
const int factor = 100;
int abs(int value) { return value + factor; }
migrate state(old, new) { new.reward = try abs(5); }
X
has "$("$CB" apply "$d" --quick)" 'memory migrated'
test ! -f "$mig"
has "$("$CB" dump "$d")" 'reward = 105'
"$CB" step "$d" 1 >/dev/null
has "$("$CB" dump "$d")" 'reward = 24'
# Fixing an asset without changing the code starts a new error report.
mv "$d/maps/level.txt" "$d/level.txt"
has "$("$CB" apply "$d" --quick)" 'assets updated'
"$CB" step "$d" 1 >/dev/null
has "$("$CB" errors "$d")" 'NotFound'
mv "$d/level.txt" "$d/maps/level.txt"
out=$("$CB" apply "$d")
case $out in *NotFound*) echo "$out" >&2; exit 1 ;; esac
"$CB" step "$d" 1 >/dev/null
has "$("$CB" errors "$d")" 'no uncaught Errors'
# A subsequent edit may arrive while the C compiler is still working.
# Only the file whose contents actually ran may be consumed.
echo '// convert reward again' >> "$main"
echo 'migrate state(old, new) { new.reward = old.reward + 1; }' > "$mig"
cp "$mig" "$d/used"
echo 'migrate state(old, new) { new.reward = old.reward * 2; }' > "$d/next"
cat > "$d/edit-cc" <<EOF
#!/bin/sh
for a; do
    case \$a in *.c) cp "$d/next" "$mig";; esac
done
exec ${CBANG_CC:-cc} "\$@"
EOF
chmod +x "$d/edit-cc"
out=$(CBANG_CC="$d/edit-cc" CBANG_CACHE=off "$CB" apply "$d" --quick)
has "$out" 'memory migrated'
has "$("$CB" dump "$d")" 'reward = 25'
cmp "$d/next" "$mig"
version=$("$CB" status "$d" | sed 's/^running code=//;s/ .*//')
cmp "$d/used" "$d/binary/migrations/$version.cbang"
has "$out" 'migrate.cbang was left in place'
echo '// apply second edit' >> "$main"
has "$("$CB" apply "$d" --quick)" 'memory migrated'
has "$("$CB" dump "$d")" 'reward = 50'
test ! -f "$mig"
# Applying a rename to one copy must leave it available for the rest.
"$CB" "$d" --headless --paused --many >"$d/second" 2>&1 &
second=$!
i=0
until "$CB" status "$d@2" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -ge 200 ] || ! kill -0 "$second" 2>/dev/null; then cat "$d/second" >&2; exit 1; fi
    sleep 0.05
done
"$CB" step "$d@2" 1 >/dev/null
has "$("$CB" dump "$d@2")" 'reward = 24'
sed 's/reward/prize/g' "$main" > "$d/new"
mv "$d/new" "$main"
echo 'migrate state.reward to prize;' > "$mig"
has "$("$CB" apply "$d@1" --quick)" 'memory migrated'
has "$("$CB" dump "$d@1")" 'prize = 50'
has "$("$CB" dump "$d@2")" 'reward = 24'
has "$("$CB" apply "$d@2" --quick)" 'memory migrated'
has "$("$CB" dump "$d@2")" 'prize = 24'
test ! -f "$mig"
echo 'checked migrations passed'
