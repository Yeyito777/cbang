#!/bin/sh
# Pointers in memory: what they point to stays where it is while the program changes, new fields and globals find
# room, and what does not fit is refused and changes nothing.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-pointers.XXXXXX")
mkdir "$d/changeable"
main=$d/changeable/main.cbang
pid=
stop() {
    if [ -n "$pid" ]; then
        "$CB" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
        pid=
    fi
}
trap 'stop; rm -rf "$d"' EXIT
fail() { echo "pointers: $*"; cat "$d/out" "$d/err"; exit 1; }
has() { printf '%s\n' "$1" | grep -F -q -- "$2" || { printf 'missing %s in\n%s\n' "$2" "$1"; exit 1; }; }
step() { "$CB" step "$d" 1 >/dev/null; }
apply() { out=$("$CB" apply "$d" --quick 2>&1) || fail "refused: $out"; step; }
refuse() {      # WHY; the source goes back to what runs
    if out=$("$CB" apply "$d" --quick 2>&1); then fail "applied, but should have been refused: $1"; fi
    has "$out" "$1"
    cp "$d/good" "$main"
    step
}
edit() { cp "$main" "$d/good"; sed "$@" "$main" > "$main.n"; cmp -s "$main" "$main.n" && fail "nothing to edit: $*"; mv "$main.n" "$main"; }
last() { grep '^sum' "$d/out" | tail -n 1; }
expect() { [ "$(last)" = "$1" ] || fail "expected: $1"; }

cat > "$main" <<'X'
extern int memcmp(const void* a, const void* b, ulong n);
enum Kind { Free, Used }
struct Node { Node* next; Node* prev; int id; byte name[112]; Kind kind; }
struct Small { Small* next; int v; }
struct Plain { int a; }
struct Obj { Node* node; int n; }
Node* head;
Node* by_id[64];
int numbers[100];
int* into;
int* element;
const byte* label;
Small* smalls;
Plain plain[4];
int table[4];
Obj@ obj;
int* chunk; int chunk_n;
Node fixed_one;
int* field;
int turns;
int list[*];

unsafe Node* add(int id) {
    Node* n = new Node[1];
    n.id = id;
    n.kind = Used;
    n.name[0] = (byte)('a' + id % 26);
    n.next = head;
    if (head != null) { head.prev = n; }
    head = n;
    if (id < 64) { by_id[id] = n; }
    return n;
}
unsafe void drop(Node* n) {
    if (n.prev != null) { n.prev.next = n.next; } else { head = n.next; }
    if (n.next != null) { n.next.prev = n.prev; }
    if (n.id < 64) { by_id[n.id] = null; }
    free n;
}
unsafe int check() {
    int sum = 0;
    Node* before = null;
    for (Node* n = head; n != null; n = n.next) {
        if (n.prev != before || n.kind != Used || n.name[0] != 'a' + n.id % 26) { return -1; }
        if (n.id < 64 && by_id[n.id] != n) { return -2; }
        sum += n.id;
        before = n;
    }
    for (Small* s = smalls; s != null; s = s.next) { sum += s.v; }
    if (into != &numbers[50] || *into != 5000) { return -3; }
    if (*element != 7 || *field != 99 || field != &fixed_one.id) { return -4; }
    if (memcmp(label, "hello", 6) != 0) { return -5; }
    for (int i = 0; i < chunk_n; i++) { if (chunk[i] != i * 3) { return -6; } }
    return sum;
}
void init() {
    unsafe {
        for (int i = 0; i < 1000; i++) { add(i); }
        for (int i = 0; i < 1000; i += 2) { if (i < 64) { drop(by_id[i]); } }
        for (int i = 0; i < 10; i++) { Small* s = new Small[1]; s.v = i; s.next = smalls; smalls = s; }
        for (int i = 0; i < 100; i++) { numbers[i] = i * 100; }
        into = numbers + 50;
        for (int i = 0; i < 3000; i++) { try push(list, i); }
        list[2500] = 7;
        element = &list[2500];
        label = "hello";
        fixed_one.id = 99;
        field = &fixed_one.id;
        plain[3].a = 30;
        table[3] = 3;
        obj = try new Obj;
        obj.node = by_id[7];
        obj.n = 1;
        chunk = new int[4];
        for (int i = 0; i < 4; i++) { chunk[i] = i * 3; }
        chunk_n = 4;
    }
}
void tick() {
    turns++;
    int s = 0;
    unsafe {
        chunk = resize(chunk, chunk_n, chunk_n * 2);
        for (int i = chunk_n; i < chunk_n * 2; i++) { if (chunk[i] != 0) { print("not cleared", i); } chunk[i] = i * 3; }
        chunk_n *= 2;
        if (chunk_n > 4096) { free chunk; chunk = new int[4]; for (int i = 0; i < 4; i++) { chunk[i] = i * 3; } chunk_n = 4; }
        drop(add(2000));
        s = check();
        if (obj.node != by_id[7] || by_id[7].id != 7) { s = -7; }
    }
    print("sum", s, turns, plain[3].a, table[3], (try obj.n));
}
X
"$CB" "$d" --headless --paused --allow unsafe >"$d/out" 2>"$d/err" &
pid=$!
i=0
until "$CB" status "$d" >/dev/null 2>&1; do
    i=$((i+1)); if [ "$i" -gt 300 ] || ! kill -0 "$pid" 2>/dev/null; then fail 'did not start'; fi; sleep .05
done
total=498553     # 0..999 without the even ones below 64, and 0..9
step; expect "sum $total 1 30 3 1"

# code; new globals before and after the old; a struct with room gets fields in any place; what nothing points to moves and grows
edit 's/print("sum", s, turns/print("sum", s + 0, turns/'
apply; expect "sum $total 2 30 3 1"
edit 's/^struct Node { Node\* next;/struct Node { int added; Node* next;/; s/^struct Plain { int a; }/struct Plain { double first; int a; }/; s/^int table\[4\]/int aaa; int table[400]/; s/^int turns;/int turns; long zzz = 5;/; s/^enum Kind { Free, Used }/enum Kind { Free, Used, Gone }/'
edit 's/print("sum", s + 0, turns/by_added(); print("sum", s + (int)zzz - 5 + aaa, turns/; s/^void init() {/void by_added() { unsafe { for (Node* n = head; n != null; n = n.next) { if (n.added != turns - 3) { print("added is", n.added); } n.added = turns - 2; } } }\nvoid init() {/; s/by_added(); print/try by_added(); print/'
apply; expect "sum $total 3 30 3 1"
step; expect "sum $total 4 30 3 1"
# the last of the room; then none is left
edit 's/^struct Node { int added;/struct Node { int added; short last;/'
apply; expect "sum $total 5 30 3 1"
edit 's/^struct Node {/struct Node { byte much[64];/'
refuse 'Node.much does not fit'; expect "sum $total 6 30 3 1"
edit 's/^struct Small {/struct Small { long more;/'
refuse 'Small.more does not fit'
edit 's/^int numbers\[100\]/int numbers[200]/'
refuse "global 'numbers' cannot change"
edit 's/ int id; byte name/ long id; byte name/; s/int\* field/long* field/; s/n\.id < 64/n.id < 64L/g; s/by_id\[n.id\]/by_id[(int)n.id]/g; s/sum += n.id/sum += (int)n.id/; s/n.id % 26/(int)n.id % 26/g'
refuse 'Node.id changed type'
edit 's/^struct Node { int added; short last;/struct Node { int added; short last; byte tail = 3;/'
refuse 'it cannot have a default'
edit 's/^enum Kind { Free, Used, Gone }/enum Kind { Used, Free, Gone }/'
refuse 'Node.kind cannot change'
expect "sum $total 11 30 3 1"
# a field that is gone leaves a hole, one that comes back is a new one; so are globals
edit 's/^struct Node { int added; short last;/struct Node { int added;/; s/ long zzz = 5;//; s/ (int)zzz - 5 +//'
apply; expect "sum $total 12 30 3 1"
edit 's/^int turns;/int turns; long zzz = 6;/; s/print("sum", s +/print("sum", s + (int)zzz - 6 +/'
apply; expect "sum $total 13 30 3 1"
# a migration of the globals
cat > "$d/changeable/migrate.cbang" <<'X'
migrate state(old, new) { new.turns = old.turns * 1.0; new.aaa = old.table[3] - 3; }
X
edit 's/^int turns;/double turns;/; s/turns - \([23]\)/(int)turns - \1/g; s/aaa, turns/aaa, (int)turns/'
"$CB" check "$d" >/dev/null || fail 'the migration does not compile'
apply; expect "sum $total 14 30 3 1"
rm -f "$d/changeable/migrate.cbang"
# many in a row
n=0
while [ $n -lt 12 ]; do
    n=$((n+1))
    edit "s/^int aaa;/int aaa; int extra$n[$n];/"
    "$CB" apply "$d" --quick >/dev/null || fail "swap $n"
done
step; expect "sum $total 15 30 3 1"
"$CB" dump "$d" > "$d/dump" || fail 'no dump'
grep -q 'label = 0x' "$d/dump" || fail 'the dump does not show a pointer'
if out=$("$CB" upgrade "$d" 2>&1); then fail 'upgraded'; fi
has "$out" 'its memory holds pointers'
stop
grep -q 'cleared\|added is\|^sum -' "$d/out" && fail 'something moved or was not zero'
# the same source from the start
out=$("$CB" "$d" --headless --ticks 2 --allow unsafe 2>&1)
has "$out" "sum $total 2 30 3 1"

# a program that starts to keep pointers while it runs, and stops doing so
cat > "$main" <<'X'
struct Node { int v; int kids[40]; }
Node nodes[10]; int n; Node@ h;
void init() { for (int i = 0; i < 10; i++) { nodes[try (i % 10)].v = i; } h = try new Node; try h.v = 70; }
void tick() { n++; print("sum", nodes[9].v + (try h.v), n); }
X
sed 's/nodes\[try (i % 10)\]/(try nodes[i])/' "$main" > "$main.n" && mv "$main.n" "$main"
sed 's/(try nodes\[i\]).v = i;/try nodes[i].v = i;/' "$main" > "$main.n" && mv "$main.n" "$main"
"$CB" "$d" --headless --paused --allow unsafe >"$d/out" 2>"$d/err" &
pid=$!
i=0
until "$CB" status "$d" >/dev/null 2>&1; do
    i=$((i+1)); if [ "$i" -gt 300 ] || ! kill -0 "$pid" 2>/dev/null; then fail 'did not start'; fi; sleep .05
done
step; expect 'sum 79 1'
edit 's/int n; Node@ h;/int n; Node@ h; Node* last; Node* object;/; s/^void tick() { n++;/void tick() { n++; unsafe { if (last == null) { last = \&nodes[9]; object = (Node*)h; } last.v++; object.v++; }/'
apply; expect 'sum 81 2'
edit 's/^struct Node { int v;/struct Node { int w; int v;/; s/^Node nodes/int first; Node nodes/'
apply; expect 'sum 83 3'
edit 's/^Node nodes\[10\]/Node nodes[11]/; s/first; Node nodes\[10\]/first; Node nodes[11]/'
refuse "global 'nodes' cannot change"; expect 'sum 85 4'
edit 's/ Node\* last; Node\* object;//; s/ unsafe {.*object.v++; }//'
apply; expect 'sum 85 5'
stop
echo 'pointers in memory passed'
