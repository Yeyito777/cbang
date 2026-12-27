#!/bin/sh
# gcc 15 finds loops that compute a CRC and puts a table in their place. Of a
# loop that is left from its middle, as C!'s are, it made one that never ends
# (-foptimize-crc). Each loop here says what one says that no compiler can
# know for a CRC: its polynomial is read from memory. clang 22 has learned it
# too: the CRC was right, but what counted the rounds was 1 behind the loop, so
# a program that went on with it was wrong and its budget was charged too little.
# Run from the repo root with CBANG=/absolute/path sh tests/crc.sh.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-crc.XXXXXX")
trap 'rm -rf "$d"' EXIT
fail() { echo "FAILED: crc: $*"; tail -12 "$d/out"; exit 1; }
mkdir "$d/changeable"

# name, rounds, step, what the step is with the polynomial from memory
steps='low 0xEDB88320 ((c >> 1) & 0x7FFFFFFF) ^ ((c & 1) != 0 ? P : 0)
high 0x04C11DB7 (c << 1) ^ ((c & 0x80000000) != 0 ? P : 0)
sign 0x04C11DB7 (c << 1) ^ (c < 0 ? P : 0)
short 0xA001 ((c >> 1) & 0x7FFF) ^ ((c & 1) != 0 ? P : 0)
byte 0x07 ((c << 1) ^ ((c & 0x80) != 0 ? P : 0)) & 0xFF'
{
    echo 'int poly; int wrong; int said; uint kept;'
    echo 'void same(int got, int want, int form, int rounds, int x) { if (got != want) { wrong++; if (wrong < 9) print("wrong", form, rounds, x, got, want); } said++; }'
    echo "$steps" | while read -r name p step; do
        for n in 8 16 32; do
            s=$(echo "$step" | sed "s/P/$p/") r=$(echo "$step" | sed "s/P/poly/")
            echo "int ${name}_for_$n(int x) { int c = x; for (int k = 0; k < $n; k++) { c = $s; } return c; }"
            echo "int ${name}_while_$n(int x) { int c = x; int k = 0; while (k < $n) { c = $s; k++; } return c; }"
            echo "int ${name}_down_$n(int x) { int c = x; for (int k = $n; k > 0; k--) { c = $s; } return c; }"
            echo "int ${name}_open_$n(int x) { int c = x; int k = 0; unsafe { for (;;) { if (!(k < $n)) { break; } c = $s; k++; } } return c; }"
            echo "int ${name}_block_$n(int x) { int c = x; unsafe { for (int k = 0; k < $n; k++) { c = $s; } } return c; }"
            echo "unsafe uint ${name}_uint_$n(uint x) { uint c = x; for (int k = 0; k < $n; k++) { c = $(echo "$s" | sed -e 's/c < 0/(int)c < 0/' -e "s/? $p/? (uint)$p/" -e 's/: 0)/: (uint)0)/'); } return c; }"
            echo "int ${name}_want_$n(int x) { int c = x; for (int k = 0; k < $n; k++) { c = $r; } return c; }"
        done
    done
    # what counted the rounds, behind a loop as clang knows it
    for n in 8 16 32; do
        for way in 'low 1u >> 0xEDB88320u' 'high 0x80000000u << 0x04C11DB7u'; do
            set -- $way
            s="c = (c & $2) != 0u ? (c $3 1u) ^ $4 : c $3 1u;"
            echo "int $1_count_$n(uint x) { uint c = x; int k = 0; while (k < $n) { $s k++; } kept = c; return k; }"
            echo "int $1_left_$n(uint x) { uint c = x; int k = $n; unsafe { while (k > 0) { $s k--; } } kept = c; return $n - k; }"
            echo "int $1_opened_$n(uint x) { uint c = x; int k = 0; unsafe { for (;;) { if (!(k < $n)) { break; } $s k++; } } kept = c; return k; }"
            echo "int $1_spent_$n(uint x) { uint c = x; int b = budget_left(); for (int k = 0; k < $n; k++) { $s } kept = c; return b - budget_left(); }"
        done
    done
    # a table made in place, as a PNG's is
    echo 'int table[256]; void fill() { for (int i = 0; i < 256; i++) { int c = i; for (int k = 0; k < 8; k++) { c = ((c >> 1) & 0x7FFFFFFF) ^ ((c & 1) != 0 ? 0xEDB88320 : 0); } try table[i] = c; } }'
    echo 'void init() { }'
    echo 'void tick() {'
    echo '    for (int i = 0; i < 300; i++) { int x = i < 256 ? i : rand();'
    form=0
    echo "$steps" | while read -r name p step; do
        form=$((form + 1))
        echo "        poly = $p;"
        for n in 8 16 32; do
            echo "        { int w = try ${name}_want_$n(x); int u = 0; unsafe { u = (int)${name}_uint_$n((uint)x); } try same(u, w, ${form}5, $n, x);"
            i=0; for f in for while down open block; do echo "          try same(try ${name}_${f}_$n(x), w, $form$i, $n, x);"; i=$((i + 1)); done
            echo '        }'
        done
    done
    for n in 8 16 32; do
        for way in 'low 0xEDB88320' 'high 0x04C11DB7'; do
            set -- $way
            echo "        poly = $2; { int w = try $1_want_$n(x);"
            for f in count left opened spent; do echo "          try same(try $1_${f}_$n((uint)x), $n, 60, $n, x); try same((int)kept, w, 61, $n, x);"; done
            echo '        }'
        done
    done
    echo '    }'
    echo '    poly = 0xEDB88320; try fill();'
    echo '    for (int i = 0; i < 256; i++) { try same(try table[i], try low_want_8(i), 99, 8, i); }'
    echo '    print("crc:", said, "said,", wrong, "wrong");'
    echo '}'
} > "$d/changeable/main.cbang"
for cc in "${CBANG_CC:-}" clang; do
    [ -z "$cc" ] || command -v "${cc%% *}" > /dev/null || continue
    for light in "" 1; do
        rm -rf "$d/binary"
        ( [ -z "$cc" ] || { CBANG_CC=$cc; export CBANG_CC; }
          CBANG_BUDGET=100000000 CBANG_LIGHT=$light timeout 120 "$cb" --allow unsafe "$d" --headless --ticks 1 ) > "$d/out" 2>&1 || fail "does not end (CBANG_CC=$cc CBANG_LIGHT=$light)"
        grep -q 'crc: 41656 said, 0 wrong' "$d/out" || fail "wrong (CBANG_CC=$cc CBANG_LIGHT=$light)"
    done
done

# a program's C files, and its C! files beside them
[ "$(uname -s)" = Linux ] || { echo "crc: ok"; exit 0; }
p=$d/prog
mkdir -p "$p/changeable"
cat > "$p/changeable/crc.h" <<'C'
#include <stdint.h>
extern uint32_t from_memory;
uint32_t in_c(uint32_t c), in_c16(uint32_t c), want(uint32_t c, int rounds);
int in_cbang(int c), in_cbang16(int c), in_block(int c), rounds(int x);
int rounds_in_c(uint32_t *c);
C
cat > "$p/changeable/crc.c" <<'C'
#include "crc.h"
uint32_t from_memory = 0xEDB88320;
uint32_t in_c(uint32_t c) { int k = 0; for (;;) { if (!(k < 8)) break; c = (c >> 1) ^ ((c & 1) != 0 ? 0xEDB88320 : 0); k++; } return c; }
uint32_t in_c16(uint32_t c) { int k = 0; for (;;) { if (!(k < 16)) break; c = (c >> 1) ^ ((c & 1) != 0 ? 0xEDB88320 : 0); k++; } return c; }
int rounds_in_c(uint32_t *to) { uint32_t c = *to; int k = 0; for (;;) { if (!(k < 8)) break; c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1; k++; } *to = c; return k; }
uint32_t want(uint32_t c, int rounds) { while (rounds-- > 0) c = (c >> 1) ^ ((c & 1) != 0 ? from_memory : 0); return c; }
C
cat > "$p/changeable/main.cbang" <<'CB'
include "crc.h";
export int in_cbang(int c) else -1 { for (int k = 0; k < 8; k++) { c = ((c >> 1) & 0x7FFFFFFF) ^ ((c & 1) != 0 ? 0xEDB88320 : 0); } return c; }
export int in_cbang16(int c) else -1 { for (int k = 0; k < 16; k++) { c = ((c >> 1) & 0x7FFFFFFF) ^ ((c & 1) != 0 ? 0xEDB88320 : 0); } return c; }
export int in_block(int c) else -1 { unsafe { for (int k = 0; k < 8; k++) { c = ((c >> 1) & 0x7FFFFFFF) ^ ((c & 1) != 0 ? 0xEDB88320 : 0); } } return c; }
uint held;
main export int rounds(int x) else -1 {
    uint c = (uint)x;
    int k = 0;
    unsafe { for (;;) { if (!(k < 8)) { break; } c = (c & 1u) != 0u ? (c >> 1u) ^ 0xEDB88320u : c >> 1u; k++; } }
    held = c;
    return k;
}
void init() { }
void tick() { }
CB
cat > "$d/m.c" <<'C'
#include <stdio.h>
#include "crc.h"
int main(void) {
    int wrong = 0;
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t x = i * 0x9E3779B1u, w = want(x, 8), w16 = want(x, 16), y = x;
        wrong += rounds_in_c(&y) != 8 || y != w;
        wrong += rounds((int)x) != 8;
        wrong += (in_c(x) != w) + (in_c16(x) != w16) + ((uint32_t)in_cbang((int)x) != w) + ((uint32_t)in_cbang16((int)x) != w16) + ((uint32_t)in_block((int)x) != w);
    }
    printf("%d wrong\n", wrong);
    return 0;
}
C
for cc in "${CBANG_CC:-}" clang; do
    [ -z "$cc" ] || command -v "${cc%% *}" > /dev/null || continue
    ( [ -z "$cc" ] || { CBANG_CC=$cc; export CBANG_CC; }
      CBANG_CACHE=$d/cache timeout 120 "$cb" --main "$d/m.c" "$p" ) > "$d/out" 2>&1 || fail "C files do not end (CBANG_CC=$cc)"
    grep -qx '0 wrong' "$d/out" || fail "C files are wrong (CBANG_CC=$cc)"
done
echo "crc: ok"
