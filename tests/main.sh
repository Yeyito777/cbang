#!/bin/sh
# `cbang --main` keeps what it built: nothing is compiled or linked again until something it was made of changes.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
CB=${CBANG:-$here/cbang}
[ "$(uname -s)" = Linux ] || { echo "main: C files are for Linux only yet"; exit 0; }
t=$(mktemp -d "${TMPDIR:-/tmp}/cbang-main.XXXXXX")
trap 'rm -rf "$t"' EXIT
fail() { echo "FAILED: $*"; [ ! -s "$t/err" ] || tail -5 "$t/err"; exit 1; }
d=$t/prog
mkdir -p "$d/changeable" "$t/inc"
cat > "$d/changeable/main.cbang" <<'C'
include "p.h";
export int three() else -1 { return 3; }
void init() { }
void tick() { }
C
echo 'int twice(int x), three(void);' > "$d/changeable/p.h"
echo '#include "p.h"
int twice(int x) { return 2 * x; }' > "$d/changeable/p.c"
echo '#define ADDS 100' > "$t/inc/adds.h"
cat > "$t/m.c" <<'C'
#include <stdio.h>
#include "p.h"
#include "adds.h"
int main(int argc, char **argv) { printf("%d %s\n", twice(three()) + ADDS, argc > 1 ? argv[1] : "-"); return 0; }
C
# a compiler that counts
real=${CBANG_CC:-cc}
printf '#!/bin/sh\necho "$*" >> "%s/calls"\nexec %s "$@"\n' "$t" "$real" > "$t/cc"
chmod +x "$t/cc"
export CBANG_CC="$t/cc" CBANG_MAIN_FLAGS="-I$t/inc" CBANG_CACHE="$t/cache"
run() {     # what it says, how often the compiler may run
    : > "$t/calls"
    out=$("$CB" --main "$t/m.c" "$d" -- "${3:--}" 2>"$t/err") || fail "does not run"
    [ "$out" = "$1 ${3:--}" ] || fail "said '$out', not '$1 ${3:--}'"
    n=$(wc -l < "$t/calls")
    [ "$n" -le "$2" ] || { cat "$t/calls"; fail "$n compilers, not $2"; }
    [ "$2" = 0 ] || [ "$n" -gt 0 ] || fail "nothing was compiled"
}
one() { [ "$(ls "$d/binary/c/" | grep -c 'so$')" = 1 ] || { ls "$d/binary/c"; fail "$1"; }; }
sed 's/, three(void)//' "$d/changeable/p.h" > "$t/h" && cp "$d/changeable/p.h" "$t/p.h" && cat "$t/h" > "$d/changeable/p.h"
if "$CB" --main "$t/m.c" "$d" 2> "$t/err"; then fail "called what no header declares"; fi
grep -q 'main.cbang:2:.*three is used in another file, which needs a declaration' "$t/err" || fail "does not say what is missing"
cat "$t/p.h" > "$d/changeable/p.h"
run 106 99
run 106 0
run 106 0 other
one "not one library"

# the file with main(): the preprocessor, the compiler, the linker. As long as before, and at once
sed 's/+ ADDS/- ADDS/' "$t/m.c" > "$t/m2" && cat "$t/m2" > "$t/m.c"
# p.c and the generated C! unit are still present. Only the last
# unit, the edited main, should go to a reader process.
CBANG_TIMES=1 run -94 4
grep -q 'reading 1 ' "$t/err" || fail "sent unchanged units to the readers"
sed 's/- ADDS/+ ADDS/' "$t/m.c" > "$t/m2" && cat "$t/m2" > "$t/m.c"
run 106 4
run 106 0
one "an old library stayed"
# a header beside the program, the program's C, its header, its C!
echo '#define ADDS 200' > "$t/inc/adds.h"
run 206 4
run 206 0
echo '#include "p.h"
int twice(int x) { return 4 * x; }' > "$d/changeable/p.c"
run 212 9
run 212 0
echo 'int twice(int x), three(void); /* it */
#define EXTRA 1' > "$d/changeable/p.h"
run 212 9
run 212 0
sed 's/return 3/return 5/' "$d/changeable/main.cbang" > "$t/m2" && cat "$t/m2" > "$d/changeable/main.cbang"
run 220 9
run 220 0
# other flags are another library, and both stay
CBANG_MAIN_FLAGS="$CBANG_MAIN_FLAGS -DX" run 220 9
CBANG_MAIN_FLAGS="$CBANG_MAIN_FLAGS -DX" run 220 0
run 220 0
# one that is gone, or whose list is not whole
rm "$d"/binary/c/*.so
run 220 9
run 220 0
for f in "$d"/binary/c/*.main; do head -c 60 "$f" > "$t/m2"; cat "$t/m2" > "$f"; done
run 220 9
run 220 0

# many at once, while what they are made of changes: every one is of the newest source, and the compiler runs for one of them
for k in 1 2 3; do
    echo "#define ADDS ${k}000" > "$t/inc/adds.h"
    : > "$t/calls"
    for i in 1 2 3 4 5 6 7 8; do "$CB" --main "$t/m.c" "$d" > "$t/out$i" 2>&1 & done
    wait
    for i in 1 2 3 4 5 6 7 8; do [ "$(cat "$t/out$i")" = "$((k * 1000 + 20)) -" ] || { cat "$t/out$i"; fail "one of many at once"; }; done
    [ "$(wc -l < "$t/calls")" -le 4 ] || { cat "$t/calls"; fail "each of many at once compiled"; }
done
# one that runs while the next takes its place
cat > "$t/m.c" <<'C'
#include <stdio.h>
#include <unistd.h>
#include "adds.h"
int twice(int x);
int main(void) { char b; printf("up\n"); fflush(stdout); while (read(0, &b, 1) == 1) { } printf("%d\n", twice(ADDS)); return 0; }
C
mkfifo "$t/in"
"$CB" --main "$t/m.c" "$d" < "$t/in" > "$t/slow" 2>&1 &
exec 9> "$t/in"
for i in $(seq 200); do [ -s "$t/slow" ] && break; sleep 0.05; done
echo '#define ADDS 1' > "$t/inc/adds.h"
[ "$("$CB" --main "$t/m.c" "$d" < /dev/null 2>"$t/err")" = "up
4" ] || fail "the next one"
exec 9>&-
wait
[ "$(cat "$t/slow")" = "up
12000" ] || { cat "$t/slow"; fail "one that ran while the next took its place"; }
left=$(cd "$d/binary" && find . -name '*tmp*' -o -name '*.link' -o -name '*.c')
[ -z "$left" ] || fail "left behind: $left"
# All old dependencies still exist, but the same include now finds a
# different file. Exercise both --main and what a C! file sees of C.
mkdir "$t/a" "$t/b"
echo '#define NUMBER 123' > "$t/a/pick.h"
echo '#define NUMBER 456' > "$t/b/pick.h"
cat > "$t/m.c" <<'C'
#include <stdio.h>
#include <pick.h>
int main(void) { printf("%d -\n", NUMBER); return 0; }
C
C_INCLUDE_PATH="$t/a" run 123 99
C_INCLUDE_PATH="$t/b" run 456 99
C_INCLUDE_PATH="$t/b" run 456 0
cat > "$d/changeable/main.cbang" <<'C'
include "p.h";
void init() { print(NUMBER); }
void tick() {}
C
echo '#include <pick.h>' > "$d/changeable/p.h"
for dir in a b a; do
    out=$(CPATH="$t/$dir" "$CB" "$d" --headless --allow unsafe --ticks 1 2>"$t/err") || fail "cannot start"
    want=123; [ "$dir" != b ] || want=456
    [ "$out" = "$want" ] || fail "CPATH chose $out instead of $want"
done
echo "--main passed"
