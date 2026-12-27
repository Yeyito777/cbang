#!/bin/sh
# gcc 15 and 16 at -O2: where h is called with constants only and hands its x
# on to f, and f calls g with max(x, 0) or min(x, -5), gcc takes the known bits
# of x for a number of the other sign (gcc.gnu.org/PR128092). g then had another
# number than it was given: a loop from 3 up to 3 ran twice. Each case here says
# what the same case says with its numbers from memory, where nothing is known.
# Run from the repo root with CBANG=/absolute/path sh tests/minmax.sh.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-minmax.XXXXXX")
trap 'rm -rf "$d"' EXIT
fail() { echo "FAILED: minmax: $*"; tail -12 "$d/out"; exit 1; }
mkdir "$d/changeable"

# cases LANGUAGE: got_N calls h_N with a constant, want_N with one from memory;
# they are too big to be put in place, and not the same as another, or gcc makes one of them
cases() {
    n=0
    for type in int long; do
        for how in 'max 0' 'min -5' 'max -1' 'min 2'; do
            set -- "$1" $how
            for pair in '3 1' '1 3' '8 0' '8 1' '-1 1' '-3 3' '2 5' '3 9' '-8 -2' '-20 7'; do
                n=$((n + 1)) x=${pair% *} other=${pair#* }
                if [ "$1" = c ]; then
                    [ "$2" = max ] && pick="x > ($3) ? x : ($3)" || pick="x < ($3) ? x : ($3)"
                    loop='bits[(x >> k) & 7]' fn='static __attribute__((noinline)) int' try='' sum=unsigned
                else
                    pick="$2(x, ($type)($3))" loop='try bits[(int)(x >> k) & 7]' fn=int try='try ' sum=int
                fi
                for f in got want; do
                    [ $f = got ] && a=$x b=$other s=$n || a="($type)M[0]" b="($type)M[1]" s="$n + M[2]"
                    echo "$fn ${f}g_$n($type x) { $sum s = $s; for ($type i = x; i < 3 && i > -9; i++) { s = s * 5 + 1; } for (int k = 0; k < 30; k++) { s = s * 3 + $loop; } for (int k = 0; k < 7; k++) { s = s * 7 + (int)(x >> k) % 3 + (x < 4 ? 1 : 0); } seen += (int)x; return s; }"
                    echo "$fn ${f}f_$n($type x) { $sum s = $s; for (int k = 0; k < 30; k++) { s = s * 3 + $loop; } for (int k = 0; k < 9; k++) { s = s * 5 + (int)(x >> k) % 7; } return s + ${try}${f}g_$n($pick); }"
                    echo "$fn ${f}h_$n($type x) { $sum s = $s; for (int k = 0; k < 30; k++) { s = s * 3 + $loop; } for (int k = 0; k < 9; k++) { s = s * 5 + (int)(x >> k) % 7; } return s + ${try}${f}f_$n(x); }"
                    echo "$fn ${f}_$n() { $sum s = ${try}${f}h_$n($a); return s * 31 + ${try}${f}g_$n($b); }"
                done
                runs="$runs M[0] = $x; M[1] = $other; if (${try}got_$n() != ${try}want_$n()) { wrong++; } said++;"
            done
        done
    done
}
{
    echo 'int bits[8]; int M[3]; int seen; int wrong; int said;'
    runs=; cases cbang
    echo "void init() { try bits[1] = 1; try bits[3] = 5; try bits[5] = 7; try bits[7] = 2; }"
    echo "void tick() { $runs print(\"minmax:\", said, \"said,\", wrong, \"wrong\"); }"
} > "$d/changeable/main.cbang"
for cc in "${CBANG_CC:-}" clang; do
    [ -z "$cc" ] || command -v "${cc%% *}" > /dev/null || continue
    rm -rf "$d/binary"
    ( [ -z "$cc" ] || { CBANG_CC=$cc; export CBANG_CC; }
      timeout 120 "$cb" "$d" --headless --ticks 1 ) > "$d/out" 2>&1 || fail "does not end (CBANG_CC=$cc)"
    grep -q 'minmax: 80 said, 0 wrong' "$d/out" || fail "wrong (CBANG_CC=$cc)"
done

# a program's C files
[ "$(uname -s)" = Linux ] || { echo "minmax: ok"; exit 0; }
p=$d/prog
mkdir -p "$p/changeable"
echo 'int all(void);' > "$p/changeable/all.h"
{
    echo '#include "all.h"'
    echo 'static int bits[8] = { 0, 1, 0, 5, 0, 7, 0, 2 }; volatile int M[3]; int seen, said, wrong;'
    runs=; cases c
    echo "int all(void) { $runs return said * 1000 + wrong; }"
} > "$p/changeable/all.c"
cat > "$p/changeable/main.cbang" <<'CB'
include "all.h";
void init() { }
void tick() { int got = 0; unsafe { got = all(); } print("C:", got); }
CB
timeout 120 "$cb" --allow unsafe "$p" --headless --ticks 1 > "$d/out" 2>&1 || fail "C files do not end"
grep -q 'C: 80000$' "$d/out" || fail "C files are wrong"
echo "minmax: ok"
