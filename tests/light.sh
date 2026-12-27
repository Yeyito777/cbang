#!/bin/sh
# Light builds (CBANG_LIGHT=1) and what is kept of the C compiler's work: a light program does the same as
# any; after a small change only what it touches is compiled, and what another program or checkout compiled
# is taken; and nothing is ever taken that was made of something else.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
t=$(mktemp -d "${TMPDIR:-/tmp}/cbang-light.XXXXXX")
trap 'for d in "$t"/*/; do "$CB" quit "$d" >/dev/null 2>&1 || :; done; rm -rf "$t"' EXIT
fail() { echo "light: $*"; exit 1; }
has() { printf '%s\n' "$1" | grep -F -q -- "$2" || { printf 'missing %s in\n%s\n' "$2" "$1"; exit 1; }; }
real=${CBANG_CC:-cc}
# a compiler that writes down what it compiles
cat > "$t/cc" <<X
#!/bin/sh
for a; do
    case "\$a" in
        *.c) echo "\$a" >> "$t/compiled";;
        *.gch)
            echo "\$a" >> "$t/headers"
            if [ -f "$t/reject" ]; then : > "\$a"; exit 0; fi;;
        -include)
            case "\$*" in *.u0.c*) if [ -f "$t/kill" ]; then echo try >> "$t/tries"; exit 137; fi;; esac
            if [ -f "$t/reject" ]; then
                if [ -f "$t/late" ]; then cp -R "$t/.header-cache"/?? "\$CBANG_CACHE/"; fi
                echo tried >> "$t/rejected"
                exit 1
            fi;;
    esac
done
exec $real "\$@"
X
chmod +x "$t/cc"
export CBANG_CC="$t/cc" CBANG_CACHE="$t/.cache"
compiled() { n=$(wc -l < "$t/compiled" 2>/dev/null || echo 0); : > "$t/compiled"; echo $((n)); }
with() { (export "$1"; shift; "$@"); }        # a variable before a function would stay set in some shells
build() { "$CB" build "$1" > "$t/said" 2>&1 || { cat "$t/said"; fail "$1 does not build"; }; }

# Everything whose C says where something is: globals, pools, growable arrays, recursion, parallel
# work, enums by name, defaults, and the lines of errors.
make_program() {        # DIR
    mkdir -p "$1/changeable/part"
    cat > "$1/changeable/part/lib.cbang" <<'X'
enum Color { Red, Green, Blue }
struct Inner { int a = 7; float w[3]; }
struct Thing { Inner core; long big; Color c = Green; Thing@ next; }
Thing@ first;
int grown[*];
long total;
double shares[8];
depth(50) int depth_of(int n) { if (n <= 0) { return 0; } return try depth_of(n - 1) + 1; }
void add(int v) {
    Thing@ n = try new Thing;
    try n.big = (long)v * 1000000007L;
    try n.next = first;
    first = n;
    try push(grown, v);
}
long sum() {
    long s = 0;
    for (Thing@ n in Thing) { s += try n.big; s += try n.core.a; }
    return s;
}
int at(int i) { return try grown[i]; }
X
    cat > "$1/changeable/part/more.cbang" <<'X'
void share() { parallel for (int i = 0; i < 8; i++) { try shares[i] = (double)i * 0.5; } }
int never_called(int x) { return x * 3; }
X
    cat > "$1/changeable/main.cbang" <<'X'
int turns;
void init() { for (int i = 0; i < 5; i++) { try add(i); } }
void tick() {
    turns++;
    total = try sum();
    try share();
    Color c = Blue;
    int far = 0;
    far = try depth_of(20);
    print("turn", turns, total, len(grown), far, c, shares[7], count(Thing));
    if (turns == 2) { try at(99); }
    if (turns == 3) { try depth_of(80); }
}
X
}
make_program "$t/one"
run() { "$CB" "$1" --headless --ticks 4 > "$t/ran" 2>&1 || :; grep -E '^turn|Error|error|line|OutOf|Depth' "$t/ran" | sed 's/(code [0-9a-f]*)//;s/^.*cbang: running.*$//' ; }
with CBANG_LIGHT= build "$t/one"
plain=$(CBANG_LIGHT= run "$t/one")
has "$plain" "turn 4 10000000105 5 20 Blue 3.5 5"
has "$plain" "OutOfBounds"
has "$plain" "DepthExceeded"
export CBANG_LIGHT=1
rm -f "$t/compiled"
build "$t/one"
[ "$(compiled)" -ge 3 ] || fail "a light build is not in pieces"
light=$(run "$t/one")
[ "$plain" = "$light" ] || { printf 'light builds do something else:\n%s\n--- not\n%s\n' "$light" "$plain"; exit 1; }
[ "$(ls "$t/one/binary/"*.so | wc -l)" -eq 2 ] || fail "a light build took the place of the other"

# The same again somewhere else: only linked.
make_program "$t/two"
build "$t/two"
[ "$(compiled)" -eq 0 ] || fail "the same program was compiled again"
for meta in "$t/two/binary/"*.meta; do
    cmp "$meta" "$t/one/binary/${meta##*/}" || fail "a fully cached build changed its stack bound"
done
# A line more, a global, a struct and a function that come first: what did not change is not compiled again.
{ printf '\n\nint a_first;\nstruct Aaa { int x; }\nvoid aaa_touch() { a_first++; Aaa@ n = try new Aaa; try free n; }\n'; cat "$t/two/changeable/main.cbang"; } > "$t/new"
sed 's/turns++;/turns++; try aaa_touch();/' "$t/new" > "$t/two/changeable/main.cbang"
build "$t/two"
n=$(compiled)
[ "$n" -eq 2 ] || fail "$n pieces were compiled for a change of one file, not it and the tables"
[ "$(run "$t/two" | grep '^turn')" = "$(echo "$plain" | grep '^turn')" ] || fail "the changed program does something else"
# Lines moved in a file: its errors say the new line.
sed '1,/int at/s/^int at/\n\n\nint at/' "$t/two/changeable/part/lib.cbang" > "$t/new"
before=$(run "$t/two" | grep OutOfBounds | sed 's/.*[: ]\([0-9][0-9]*\).*/\1/' | head -n 1)
cp "$t/new" "$t/two/changeable/part/lib.cbang"
build "$t/two"
n=$(compiled)
[ "$n" -eq 1 ] || fail "$n pieces were compiled where only lines moved"
[ "$(run "$t/two" | grep OutOfBounds)" != "$(echo "$plain" | grep OutOfBounds)" ] || fail "an error says an old line ($before)"

# With large tables the build id changes by itself. An edit that moves
# an error also rewrites its location, leaving the layout and code alone.
make_program "$t/big"
awk 'BEGIN { for (i = 0; i < 1000; i++) print "int extra_global_" i ";" }' > "$t/big/changeable/globals.cbang"
build "$t/big"
compiled >/dev/null
echo '// new version' >> "$t/big/changeable/main.cbang"
build "$t/big"
[ "$(compiled)" -eq 1 ] || fail "a comment recompiled more than the build id"
[ "$(sed -n '/^stack=/p' "$t/big/binary/"*.meta | sort -u | wc -l)" -eq 1 ] || fail "a partially cached build changed its stack bound"
before=$(run "$t/big" | grep OutOfBounds)
{ echo; cat "$t/big/changeable/part/lib.cbang"; } > "$t/new"
cp "$t/new" "$t/big/changeable/part/lib.cbang"
build "$t/big"
[ "$(compiled)" -eq 2 ] || fail "expected just the build id and line table"
after=$(run "$t/big" | grep OutOfBounds)
[ "$after" != "$before" ] || fail "the separate line table is stale"

# A C name, even behind an alias, must not be bound to a hidden table.
echo 'extern int other() = "cb_source_hash";' >> "$t/big/changeable/main.cbang"
build "$t/big"
compiled >/dev/null
{ echo; cat "$t/big/changeable/part/lib.cbang"; } > "$t/new"
cp "$t/new" "$t/big/changeable/part/lib.cbang"
build "$t/big"
[ "$(compiled)" -eq 1 ] || fail "the tables were split despite a conflicting extern"

# Another compiler, other flags: nothing is taken.
with CBANG_CC="$t/cc -DSOMETHING=1" build "$t/one"        # built already, whatever the compiler
rm -rf "$t/one/binary"
with CBANG_CC="$t/cc -DSOMETHING=1" build "$t/one"
[ "$(compiled)" -ge 3 ] || fail "what other flags made was taken"
# A program that only runs the compiler is the compiler.
printf '#!/bin/sh\nexec "$@"\n' > "$t/runs"; chmod +x "$t/runs"
rm -rf "$t/one/binary"
with CBANG_CC="$t/runs $t/cc" build "$t/one"
[ "$(compiled)" -eq 0 ] || fail "the same compiler by another way is taken for another"
# The default compiler command names the wrapper through $HOME. Editing
# that file can change the compiler or flags without changing the command.
(
    unset CBANG_CC
    export HOME="$t/my home" CBANG_CACHE="$t/.personal-cache"
    mkdir -p "$HOME/.config/cbang"
    driver="$HOME/.config/cbang/cc"
    for flag in first second; do
        printf '#!/bin/sh\nexec "%s/cc" -DCHOICE=%s "$@"\n' "$t" "$flag" > "$driver"
        chmod +x "$driver"
        rm -rf "$t/one/binary"
        build "$t/one"
        [ "$(compiled)" -ge 3 ] || fail "used objects from a previous personal compiler"
    done
    rm -rf "$t/one/binary"
    build "$t/one"
    [ "$(compiled)" -eq 0 ] || fail "did not reuse objects from the same personal compiler"
)
# Entries that are damaged, cut or of another name count as none.
for how in 'printf x | dd of="$e" bs=1 seek=300 conv=notrunc' 'head -c 400 "$e" > "$e.n"; mv "$e.n" "$e"' ': > "$e"' 'cp "$last" "$e"'; do
    last=
    for e in "$t"/.cache/??/*; do [ -z "$last" ] && [ "$how" = 'cp "$last" "$e"' ] || eval "$how" 2>/dev/null; last=$e; done
    rm -rf "$t/one/binary"
    build "$t/one"
    [ "$(compiled)" -ge 2 ] || fail "damaged entries were taken: $how"
    [ "$(run "$t/one")" = "$plain" ] || fail "a damaged entry went into the program: $how"
done
# None kept, if that is asked.
rm -rf "$t/one/binary"
with CBANG_CACHE=off build "$t/one"
[ "$(compiled)" -ge 3 ] || fail "CBANG_CACHE=off took what is kept"
# Several at once: each piece is compiled by one of them.
rm -rf "$t/.cache" "$t/one/binary"
build "$t/one"; alone=$(compiled)
rm -rf "$t/.cache"
for k in 1 2 3 4 5; do rm -rf "$t/at$k"; mkdir "$t/at$k"; cp -r "$t/one/changeable" "$t/at$k/"; done
pids=
for k in 1 2 3 4 5; do "$CB" build "$t/at$k" > "$t/at$k/said" 2>&1 & pids="$pids $!"; done
for p in $pids; do wait "$p" || { cat "$t"/at?/said; fail "builds at once failed"; }; done
n=$(compiled)
[ "$n" -eq "$alone" ] || fail "five builds at once compiled $n files, one alone $alone"
# Its size is limited.
dd if=/dev/zero of="$t/.cache/00-x" bs=1024 count=1 2>/dev/null; mkdir -p "$t/.cache/00"
for k in 1 2 3; do dd if=/dev/zero of="$t/.cache/00/old$k" bs=1048576 count=1 2>/dev/null; touch -t 200101010000 "$t/.cache/00/old$k"; done
rm -f "$t/.cache/pruned"
echo '// changed' >> "$t/one/changeable/main.cbang"; sed 's/turns++;/turns++; turns += 0;/' "$t/one/changeable/main.cbang" > "$t/new"; cp "$t/new" "$t/one/changeable/main.cbang"
with CBANG_CACHE_MB=2 build "$t/one"
[ "$(ls "$t/.cache/00" | grep -c old)" -lt 3 ] || fail "nothing is deleted over the limit"
compiled >/dev/null

# While it runs: a light change into a program, one of its layout, and into a light one from an ordinary build.
make_program "$t/live"
CBANG_LIGHT= "$CB" "$t/live" --headless --paused > "$t/live/out" 2> "$t/live/err" &
i=0; until "$CB" status "$t/live" >/dev/null 2>&1; do sleep 0.05; i=$((i + 1)); [ $i -lt 200 ] || fail "live does not start"; done
"$CB" step "$t/live" 1 > /dev/null
sed 's/int turns;/int another = 5; int turns;/;s/print("turn"/print("now", another, "turn"/' "$t/live/changeable/main.cbang" > "$t/new"; cp "$t/new" "$t/live/changeable/main.cbang"
sed 's/long big;/long big; int extra = 3;/' "$t/live/changeable/part/lib.cbang" > "$t/new"; cp "$t/new" "$t/live/changeable/part/lib.cbang"
cat > "$t/live/changeable/migrate.cbang" <<'X'
migrate Thing(old, new) { new.extra = try old.next.core.a catch 40; }
X
out=$("$CB" apply "$t/live" 2>&1) || fail "not applied: $out"
"$CB" step "$t/live" 1 > /dev/null
has "$(cat "$t/live/out")" "now 5 turn 2 10000000105 5 20 Blue 3.5 5"
has "$("$CB" dump "$t/live")" "extra"
"$CB" quit "$t/live" > /dev/null

# A function that nothing calls is not in the C.
c=$("$CB" emit "$t/one")
if printf '%s\n' "$c" | grep -q fn_never_called; then fail "a function that nothing calls was compiled"; fi
has "$c" "fn_depth_of"

# Names and escaped text longer than the compiler's initial formatting buffers.
mkdir -p "$t/long/changeable"
name=v$(printf '%0300d' 1)
cat > "$t/long/changeable/main.cbang" <<X
void init() {
    int $name = 42;
    print("100% $name", $name);
}
void tick() {}
X
build "$t/long"
has "$("$CB" "$t/long" --headless --ticks 1)" "100% $name 42"

# Many pieces in a directory with a long name: all their names are more than one argument of a command may be.
part=$(printf '%0200d' 0)
far="$t/$part/$part/$part"
# Keep enough independent directories for a long argument list. In the
# last one, many tiny files use the same helper, even from a single piece.
mkdir -p "$far/changeable/together"
{ echo 'int bump(int n) { return n + 1; }'
  echo 'void init() {'
  for k in $(seq 300); do
    part=together
    if [ "$k" -le 220 ]; then part=dir$k; mkdir "$far/changeable/$part"; fi
    echo "int far_$k(int n) { int s = $k; for (int i = 0; i < n; i++) { s = try bump(s * 31 + i); print(\"far\", s); print(\"and\", i); } return s; }" > "$far/changeable/$part/far$k.cbang"
    echo "    try far_$k(1);"
  done
  echo '}'; echo 'void tick() {}'; } > "$far/changeable/main.cbang"
compiled > /dev/null
build "$far"
n=$(compiled)
[ "$n" -gt 220 ] || fail "too few pieces to test their names"
[ "$n" -lt 280 ] || fail "a compiler started for every tiny file"
sed 's/int s = 300/int s = 900/' "$far/changeable/together/far300.cbang" > "$t/new"
cp "$t/new" "$far/changeable/together/far300.cbang"
build "$far"
[ "$(compiled)" -eq 2 ] || fail "one tiny edit should compile just its piece and the tables"
has "$("$CB" "$far" --headless --ticks 1 2>&1)" "far 27901"

# Keep the compiler command short enough to see a linker's diagnostic.
mv "$far" "$t/relink"
far="$t/relink"

# With many pieces and the default driver, an installed but unusable lld
# falls back to the ordinary link. A failed ordinary link still fails the build.
if [ "$(uname -s)" = Linux ]; then (
    export HOME="$t" NORMAL_PATH="$PATH"
    mkdir "$t/driver"
    cat > "$t/driver/cc" <<'X'
#!/bin/sh
export PATH="$NORMAL_PATH"
case " $* " in
    *" -fuse-ld=lld "*) echo lld >> "$HOME/links"; exit 1;;
    *" -shared "*)
        echo normal >> "$HOME/links"
        if [ -n "${NO_LINK:-}" ]; then echo "link refused" >&2; exit 1; fi;;
esac
exec "$HOME/cc" "$@"
X
    printf '#!/bin/sh\nexit 1\n' > "$t/driver/ld.lld"
    chmod +x "$t/driver/cc" "$t/driver/ld.lld"
    export PATH="$t/driver:$PATH"
    unset CBANG_CC
    echo '// retry' >> "$far/changeable/main.cbang"
    build "$far"
    [ "$(cat "$t/links")" = "$(printf 'lld\nnormal')" ] || fail "no fallback for unusable lld"
    echo '// fail' >> "$far/changeable/main.cbang"
    if NO_LINK=1 "$CB" build "$far" > "$t/said" 2>&1; then fail "accepted a failed link"; fi
    has "$(cat "$t/said")" 'link refused'
    : > "$t/links"
    with CBANG_CC=cc build "$far"
    [ "$(cat "$t/links")" = normal ] || fail "replaced an explicit driver's linker"
); fi

# Reuse rt.h on a cold build only. A compiler can accept a header
# but refuse to use it. The same pieces must then build without it.
pch="$t/header"
export CBANG_CACHE="$t/.header-cache"
mkdir -p "$pch/changeable"
for k in $(seq 20); do cp "$far/changeable/dir$k/far$k.cbang" "$pch/changeable/"; done
{ sed '/try far_21(/,$d' "$far/changeable/main.cbang"; echo '} void tick() {}'; } > "$pch/changeable/main.cbang"
: > "$t/headers"
with CBANG_JOBS=1 build "$pch"
[ "$(wc -l < "$t/headers")" -eq 1 ] || fail "expected one precompiled header"
if ls "$pch/binary" | grep -Eq '\.(gch|su)$'; then fail "the header left temporary files"; fi
rm -rf "$pch/binary"
with CBANG_JOBS=1 build "$pch"
[ "$(wc -l < "$t/headers")" -eq 1 ] || fail "a warm build precompiled the header"
rm -rf "$pch/binary"
touch "$t/reject"
with CBANG_CACHE=off with CBANG_JOBS=1 build "$pch"
[ -s "$t/rejected" ] || fail "the compiler did not try the header"
has "$("$CB" "$pch" --headless --ticks 1 2>&1)" "far 621"

# Another builder can fill the cache while the failed compiler runs.
rm -rf "$pch/binary"
touch "$t/late"
compiled > /dev/null
with CBANG_CACHE="$t/.late-cache" with CBANG_JOBS=1 build "$pch"
[ "$(compiled)" -le 1 ] || fail "the retry missed entries filled during compilation"
if ls "$pch/binary" | grep -Eq '\.u[0-9]+\.c$'; then fail "the failed compiler left its input behind"; fi

# A second kill means the compiler ran out of room even with one job.
# Keep this diagnostic instead of silently trying a third compilation.
if [ "$(uname -s)" = Linux ]; then
    rm -rf "$pch/binary"
    rm "$t/reject" "$t/late"
    touch "$t/kill"
    if CBANG_CACHE=off CBANG_JOBS=1 "$CB" build "$pch" > "$t/said" 2>&1; then fail "ignored repeated kill"; fi
    [ "$(wc -l < "$t/tries")" = 2 ] || fail "wrong retry count"
    has "$(cat "$t/said")" 'out of memory'
fi

echo "light builds: ok"
