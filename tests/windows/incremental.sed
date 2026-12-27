# No Unix cc wrapper or shared object cache. An optimized build keeps the
# emitted C next to the DLL, a light build emits only temporary pieces.
/^export REAL_CC=/,/^chmod /d
/^: > .*jobs/d
/check ignored marker/c\
[ -z "$(find "$d/binary" -name '*.c' -print)" ] || fail 'check ignored marker'
s/\[ ! -s "\$t\/jobs" \] \&\& grep/grep/
/apply lost the running choice/c\
[ -z "$(find "$d/binary" -name '*.c' -print)" ] || fail 'apply lost the running choice'
/profile was light/c\
[ -n "$(find "$d/binary" -name '*.c' -print)" ] || fail 'profile was light'
/^CBANG_LIGHT=0 .*check/,/build or explicit choice disagrees/c\
CBANG_LIGHT=0 "$CB" check "$d" >/dev/null\
"$CB" build "$d" | grep -q 'already built' || fail 'build or explicit choice disagrees with profile'
/expected four optimized pieces/c\
grep -hc '@cbang-unit@' "$d"/binary/*.c | grep -Eq '^[2-9]$' || fail 'expected a split optimized build'
/moving a helper recompiled/d
# Still build both projects at once. There is no shared Unix compiler pool.
/^export CBANG_TOTAL_JOBS=1$/c\
export CBANG_JOBS=1
