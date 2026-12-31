#!/bin/sh
# Project defaults, shared compiler capacity and cache stability on large builds.
set -eu
CB=${CBANG:-"$PWD/cbang"}
t=$(mktemp -d "${TMPDIR:-/tmp}/cbang-incremental.XXXXXX")
d=$t/game
trap '"$CB" quit "$d" >/dev/null 2>&1 || :; rm -rf "$t"' EXIT
fail() { echo "incremental: $*" >&2; exit 1; }
wait_for_start() {
    i=0
    until "$CB" status "$d" >"$t/status" 2>/dev/null; do
        i=$((i + 1))
        if [ "$i" -gt 400 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$t/out"; fail 'start'; fi
        sleep .025
    done
}
unset CBANG_LIGHT CBANG_PROFILE_CLOCK
export CBANG_CACHE=$t/cache CBANG_NO_BACKGROUND_BUILD=1 CBANG_JOBS=4
export REAL_CC=${CBANG_CC:-cc} CBANG_CC=$t/cc TRACK=$t
cat > "$t/cc" <<'X'
#!/bin/sh
for arg do
    if [ "$arg" = -c ]; then
        if [ "${CBANG_TOTAL_JOBS:-}" = 1 ]; then
            mkdir "$TRACK/busy" || exit 1
            trap 'rmdir "$TRACK/busy"' EXIT
        fi
        echo "$*" >> "$TRACK/jobs"
        break
    fi
done
$REAL_CC "$@"
X
chmod +x "$t/cc"
mkdir -p "$d/changeable"
touch "$d/changeable/.cbang-light-tests"
cat > "$d/changeable/main.cbang" <<'X'
int n;
void init() {}
void tick() { n++; }
X
"$CB" check "$d" >/dev/null
grep -q -- ' -O1 ' "$t/jobs" || fail 'check ignored marker'
: > "$t/jobs"
"$CB" "$d" --headless --paused >"$t/out" 2>&1 &
pid=$!
wait_for_start
[ ! -s "$t/jobs" ] && grep -q 'light-edits=1' "$t/status" || fail 'start did not reuse check'
sed 's/n++/n += 2/' "$d/changeable/main.cbang" > "$t/edit"
mv "$t/edit" "$d/changeable/main.cbang"
"$CB" apply "$d" --quick >/dev/null
grep -q -- ' -O1 ' "$t/jobs" || fail 'apply lost the running choice'
"$CB" quit "$d" >/dev/null
wait "$pid"
: > "$t/jobs"
CBANG_PROFILE_CLOCK=1 "$CB" "$d" --headless --ticks 1 >/dev/null
grep -q -- ' -O2 ' "$t/jobs" || fail 'profile was light'
: > "$t/jobs"
CBANG_LIGHT=0 "$CB" check "$d" >/dev/null
"$CB" build "$d" >/dev/null
[ ! -s "$t/jobs" ] || fail 'build or explicit choice disagrees with profile'

# More than 1024 functions across many files, but only a few reachable.
# An earlier line moves a helper copied into other pieces. Check its error.
rm "$d/changeable/.cbang-light-tests"
awk 'BEGIN { for (i=0; i<1024; i++) print "int unused_" i "() { return " i "; }" }' > "$d/changeable/unused.cbang"
# A pointer back to the owner names it without needing its definition.
# The child has to be complete before the owner embeds it by value.
g=$t/owner
mkdir -p "$g/changeable"
cp "$d/changeable/unused.cbang" "$g/changeable/"
cat > "$g/changeable/main.cbang" <<'X'
struct Child { Owner* parent; int value = 42; }
struct Owner { Child child; }
void init() { Child first; print(first.value); }
void tick() { print("done"); }
X
for light in 0 1; do
    out=$(CBANG_LIGHT=$light "$CB" "$g" --allow unsafe --headless --ticks 1)
    [ "$out" = "42
done" ] || fail 'child and owner in separate pieces'
done

# Reordering independent tables leaves their callers in the cache.
echo 'void init() { int i = 0; print(try A[i], try B[i]); } void tick() { print("done"); }' > "$g/changeable/main.cbang"
a='const int A[2] = { 10, 12 };'
b='const int B[2] = { 17, 19 };'
for light in 0 1; do
    echo "$a $b" > "$g/changeable/tables.cbang"
    CBANG_LIGHT=$light "$CB" build "$g" >/dev/null
    echo "$b $a" > "$g/changeable/tables.cbang"
    : > "$t/jobs"
    CBANG_LIGHT=$light "$CB" build "$g" >/dev/null
    [ "$(wc -l < "$t/jobs")" -eq 1 ] || fail 'reordered tables recompiled their caller'
done

# A separate C file can define a name that never appears in C! or a
# header. Private build tables and error lines must not claim those names.
if [ "$(uname -s)" = Linux ]; then
    cat > "$g/changeable/main.cbang" <<'X'
extern int from_c();
int read_value(int i) { return try A[i]; }
void init() { unsafe { print(from_c()); } }
void tick() { print(try read_value(0)); }
X
    cat > "$g/changeable/lib.c" <<'X'
int cb_module(void) { return 2; }
int cb_source_hash(void) { return 3; }
int cb_init_entry(void) { return 5; }
int cb_line_read_value(void) { return 7; }
int from_c(void) { return cb_module() + cb_source_hash() + cb_init_entry() + cb_line_read_value(); }
X
    for light in 0 1; do
        out=$(CBANG_LIGHT=$light "$CB" "$g" --allow unsafe --headless --ticks 1)
        [ "$out" = "17
10" ] || fail 'a C function was bound to a private table'
    done
fi

cat > "$d/changeable/data.cbang" <<'X'
struct Leaf { int n = 8; }
struct Node { Leaf leaves[4]; }
Node nodes[4];
int read_leaf(int i) { return try nodes[0].leaves[i].n; }
X
# A chain of individually small helpers. Copying the whole chain into
# every caller would cost far more than the single function at its head.
awk 'BEGIN {
    print "int pass0(int x) { return x; }"
    for (i = 1; i < 100; i++) print "int pass" i "(int x) { return try pass" (i - 1) "(x); }"
}' >> "$d/changeable/data.cbang"
echo 'void init() {} void tick() { int n = 0;' > "$d/changeable/main.cbang"
for i in $(seq 1 32); do
    # Most of these paths hash to the same group with four jobs (0 and
    # 4 have the same low bits). The last three fill the other groups.
    name=$(awk -v i="$i" 'BEGIN {
        if (i > 29) { print "0000" (i - 29); exit }
        for (j = 0; j < 5; j++) { printf "%d", (i % 2)*4; i = int(i / 2) }
    }')
    echo "int tiny$i(int x) { return try read_leaf(try pass99(x)); }" >> "$d/changeable/data.cbang"
    {
        echo "int part$i(int x) { int y = 0;"
        awk -v i="$i" 'BEGIN { for (j = 0; j < 48; j++) print "y = try tiny" i "(x);" }'
        echo "return y + $i; }"
    } > "$d/changeable/p$name.cbang"
    echo "n += try part$i(1);" >> "$d/changeable/main.cbang"
done
echo 'print("total", n); try read_leaf(7); }' >> "$d/changeable/main.cbang"
run() { "$CB" "$d" --headless --ticks 1 >"$t/log" 2>&1 || :; grep -q 'total 784' "$t/log" && grep 'OutOfBounds' "$t/log" || { cat "$t/log" >&2; fail 'bad output'; }; }
: > "$t/jobs"
first=$(run)
awk '
    /@cbang-unit@/ { group++ }
    /^(static|CB_FN).* fn_part[0-9]+\(.*\) [{]/ { count[group]++; total++ }
    /^(static|CB_FN).* fn_tiny[0-9]+\(.*\) [{]/ { copies++ }
    /^(static|CB_FN).* fn_pass[0-9]+\(.*\) [{]/ { chain++ }
    END {
        if (copies != 32 || total != 32 || chain < 100 || chain >= 300) exit 1
        for (g in count) if (count[g] > 12) exit 1
    }
' "$d"/binary/*.c || fail 'uneven optimized pieces or excessive helper copies'
[ "$(wc -l < "$t/jobs")" -eq 4 ] || fail 'expected four optimized pieces'
: > "$t/jobs"
{ echo; cat "$d/changeable/data.cbang"; } > "$t/edit"
mv "$t/edit" "$d/changeable/data.cbang"
second=$(run)
[ "$first" != "$second" ] || fail 'stale error line'
[ "$(wc -l < "$t/jobs")" -eq 1 ] || fail 'moving a helper recompiled its callers'

# A migration and an ordinary function called mig_Leaf each need an error line.
"$CB" "$d" --headless --paused >"$t/out" 2>&1 &
pid=$!
wait_for_start
sed 's/int n = 8;/int n = 8; int extra;/' "$d/changeable/data.cbang" > "$t/edit"
mv "$t/edit" "$d/changeable/data.cbang"
sed 's/try read_leaf(7)/try mig_Leaf()/' "$d/changeable/main.cbang" > "$t/edit"
mv "$t/edit" "$d/changeable/main.cbang"
echo 'int mig_Leaf() { int i = 7; return try nodes[i].leaves[0].n; }' >> "$d/changeable/main.cbang"
echo 'migrate Leaf(old, new) { new.extra = try 16 / old.n; }' > "$d/changeable/migrate.cbang"
"$CB" apply "$d" --quick >/dev/null
"$CB" step "$d" 1 >/dev/null
"$CB" errors "$d" | grep -q 'in mig_Leaf at line' || fail 'lost ordinary function location'
"$CB" quit "$d" >/dev/null
wait "$pid"

write_functions() {
    head -c "$2" /dev/zero | tr '\000' x > "$t/pad"
    {
        for i in $(seq "$1"); do
            printf 'void f%s(int n) { if (n == 0) { print("' "$i"
            cat "$t/pad"
            echo '"); } try shared(n); }'
        done
        echo 'void init() {'
        for i in $(seq "$1"); do echo "try f$i(1);"; done
        echo '} void tick() {}'
    } > "$g/changeable/main.cbang"
    { printf 'void shared(int n) { if (n == 2) { print("'; head -c 3000 "$t/pad"; echo '"); } }'; } > "$g/changeable/share.cbang"
}

# When the default groups would run into megabytes, split the work
# further. Check both the number of pieces and a change to a shared
# helper: it need not be compiled again in every piece.
cores=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 0)
if [ "$cores" -ge 2 ] && [ "$cores" -le 32 ]; then (
    unset CBANG_JOBS
    export CBANG_TOTAL_JOBS=2
    g=$t/big
    mkdir -p "$g/changeable"
    cp "$d/changeable/unused.cbang" "$g/changeable/"
    write_functions $((2 * cores)) 524288
    : > "$t/jobs"
    "$CB" build "$g" >/dev/null
    [ "$(wc -l < "$t/jobs")" -gt $((cores + 1)) ] || fail 'a small edit still rebuilds a full group'
    sed 's/n == 2/n == 3/' "$g/changeable/share.cbang" > "$t/new"
    mv "$t/new" "$g/changeable/share.cbang"
    : > "$t/jobs"
    "$CB" build "$g" >/dev/null
    [ "$(wc -l < "$t/jobs")" -eq 2 ] || fail 'editing a shared helper rebuilt its callers'
); fi

# A medium program can have many pieces too. A shared helper is
# compiled once, and a change to its body leaves the callers alone.
(
    g=$t/common
    mkdir -p "$g/changeable"
    head -n 256 "$d/changeable/unused.cbang" > "$g/changeable/unused.cbang"
    write_functions 32 32768
    export CBANG_JOBS=16 CBANG_TOTAL_JOBS=2
    "$CB" build "$g" >/dev/null
    sed 's/n == 2/n == 3/' "$g/changeable/share.cbang" > "$t/new"
    mv "$t/new" "$g/changeable/share.cbang"
    : > "$t/jobs"
    "$CB" build "$g" >/dev/null
    [ "$(wc -l < "$t/jobs")" -eq 2 ] || fail 'a shared helper rebuilt unrelated pieces in a medium program'
)

# A megabyte of functions can still keep eight compilers busy.
if [ "$cores" -ge 8 ]; then (
    unset CBANG_JOBS
    export CBANG_TOTAL_JOBS=2
    g=$t/medium
    mkdir -p "$g/changeable"
    write_functions 16 65536
    : > "$t/jobs"
    "$CB" build "$g" >/dev/null
    [ "$(wc -l < "$t/jobs")" -ge 8 ] || fail 'too few groups for spare cores'
); fi

# No overlap even with different compilations and a four-way split.
export CBANG_TOTAL_JOBS=1
for i in 1 2; do
    mkdir "$t/g$i"
    cp -R "$d/changeable" "$t/g$i/"
    echo "int extra$i;" >> "$t/g$i/changeable/main.cbang"
done
"$CB" build "$t/g1" >"$t/first" 2>&1 &
one=$!
"$CB" build "$t/g2" >"$t/second" 2>&1 &
two=$!
wait "$one" || { cat "$t/first"; fail 'first shared build'; }
wait "$two" || { cat "$t/second"; fail 'second shared build'; }
if [ "$(uname -s)" = Linux ]; then
    # A killed compiler is retried alone, without redoing successful pieces.
    unset CBANG_TOTAL_JOBS
    export CBANG_CACHE=off
    cat > "$t/cc" <<'X'
#!/bin/sh
case "$*" in
    *.u0.c*)
        echo try >> "$TRACK/tries"
        if [ "$FAULT" = filled ]; then
            cp -R "$TRACK/seed"/?? "$CBANG_CACHE/" || exit 1
            exit 137
        fi
        if [ "$FAULT" = gcc ]; then
            echo "cc: fatal error: Killed signal terminated program cc1" >&2
            exit 1
        fi
        if mkdir "$TRACK/first-try" 2>/dev/null; then
            for i in $(seq 1 200); do [ -s "$TRACK/other" ] && break; sleep .02; done
            [ -s "$TRACK/other" ] || exit 1
            kill -KILL "$$"
        fi
        [ -e "$TRACK/done" ] || exit 1 ;;
    *.u1.c*)
        echo other >> "$TRACK/other"
        sleep .15
        touch "$TRACK/done" ;;
esac
exec $REAL_CC "$@"
X
    mkdir "$t/retry"
    cp -R "$d/changeable" "$t/retry/"
    CBANG_CACHE="$t/seed" FAULT=signal "$CB" build "$t/retry" >/dev/null || fail 'retry killed compiler'
    [ "$(wc -l < "$t/tries")" = 2 ] && [ "$(wc -l < "$t/other")" = 1 ] || fail 'wrong retry count'
    rm -rf "$t/retry/binary" "$t/tries"
    # Another build can finish this piece while the killed compiler drains.
    CBANG_CACHE="$t/late" FAULT=filled "$CB" build "$t/retry" >/dev/null || fail 'retry from cache'
    [ "$(wc -l < "$t/tries")" = 1 ] || fail 'missed cache on retry'
    if ls "$t/retry/binary" | grep -q '\.u0\.'; then fail 'killed compiler left temporary files'; fi
    rm -rf "$t/retry/binary" "$t/tries"
    if FAULT=gcc "$CB" "$t/retry" --headless --ticks 1 >"$t/out" 2>&1; then fail 'ignored repeated kill'; fi
    [ "$(wc -l < "$t/tries")" = 2 ] && grep -q 'out of memory' "$t/out" || { cat "$t/out"; fail 'repeated kill'; }
fi
echo 'incremental builds passed'
