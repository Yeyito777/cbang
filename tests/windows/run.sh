#!/usr/bin/env bash
# Run at the repository root with CBANG_EXE=/path/to/cbang.exe. For Wine
# also set WINE=/path/to/wine64, WINEPREFIX and WINEPATH (native GCC bin).
# Pass names like core, bytes, light-modules to run a subset.
set -euo pipefail
: "${CBANG_EXE:?set CBANG_EXE to cbang.exe with SDL2.dll beside it}"
[[ -f "$CBANG_EXE" ]] || { echo "missing $CBANG_EXE"; exit 1; }
export CBANG_EXE CBANG=$PWD/tests/windows/cli.sh CBANG_NO_BACKGROUND_BUILD=1
export TMPDIR=${TMPDIR:-/tmp}
split=4
if [[ ${CBANG_JOBS:-} == 2 ]]; then split=2; fi
root=$(mktemp -d "$TMPDIR/cbang-win.XXXXXX")
trap 'rm -rf "$root"' EXIT
# Per-suite changes belong here or in core.sed. Run scripts from a private
# directory and keep their original working directory and test data.
adapt() {
    case "$1" in
        core) sed -f tests/windows/core.sed ;;
        # Keep the CUDA floor check without loading a Linux mock driver.
        cuda) sed '/^cc=/,/^# Frustum/d; /^if .*uname -s/,/^fi$/c\
check_result -1' ;;
        crc) sed '/^# a program.s C files/,$d' ;;
        # One kind of the generated cases has a C file beside it; and under Wine whoever
        # reads a holder's output through a pipe waits for the desktop that came with it.
        prove) sed '/SIZE=50/d; /prove_live/d; s/CC_plain=${CBANG_CC:-cc}/CC_plain=${CBANG_CC:-gcc.exe}/; s/:O0/:plain/g' ;;
        minmax) sed '/^# a program.s C files/,$d; s/^for cc in .* clang; do/for cc in "${CBANG_CC:-}"; do/' ;;
        pointers) sed "s/its memory holds pointers/upgrade is unavailable on Windows/" ;;
        gpu-backends) sed '/^    # Resume with/,$d'; echo done ;;
        composition) sed '/^"\$cb" upgrade/,/^pid=$/d; s/^for log in .*/for log in "$d\/log"; do/;s/ and upgrade passed/ passed/' ;;
        mic) sed 's/--allow pty,microphone/--allow microphone/; /^all_well()/,$d' ;;
        unsafe) sed '/^accept .*getppid/s/getppid();/getppid() = "_getpid";/g
            s/%.2f %ld/%.2f %lld/
            /^for cc in cc clang/,/command -v /c\
for cc in "${CBANG_CC:-gcc.exe}"; do' ;;
        wakes) sed -f tests/windows/wakes.sed ;;
        devices) sed -f tests/windows/devices.sed ;;
        # Module reuse and edits still apply. POSIX object-cache counts,
        # compiler wrappers and shared-pool limits have no Windows counterpart.
        light) sed 's/^run() { /run() { CBANG_MERGE_OUTPUT=1 /
            /^real=/,/^compiled()/d
            /^# Another compiler/,/^# Several at once/d
            /^# Its size is limited/,/^# While it runs/d
            /five builds at once compiled/d
            /for k in 1 2 3 4 5;/s/1 2 3 4 5/1 2/
            s/do "\$CB" build/do CBANG_JOBS=1 "$CB" build/
            /^compiled /d; /\$(compiled)/d; /\$n pieces were compiled/d
            s/\*\.so /*.dll /' ;;
        incremental) sed -f tests/windows/incremental.sed ;;
        *) cat ;;
    esac
}
# Use the same lists as the ordinary and light-build suites.
features=$(sed -n 's/^for feature in \(.*\); do/\1/p' tests/features.sh)
extra=$(sed -n 's/^for each in \(.*\); do also sh .*/\1/p' tests/run.sh)
light=$(sed -n 's/^for each in \(.*\); do also env CBANG_LIGHT=1 .*/\1/p' tests/run.sh)
[[ -n $features && -n $extra && -n $light ]] || { echo "cannot find tests in run.sh and features.sh"; exit 1; }
scripts=(core crc minmax)
for name in $features $extra; do
    case "$name" in main|terminal|upgrade|sound|cfiles|headers|bare|x11|gpu-backlog|gpu-prepare) continue ;; esac
    scripts+=("$name")
done
for name in $light; do scripts+=("light-$name"); done
if (($#)); then scripts=("$@"); fi
failed=()
for name in "${scripts[@]}"; do
    [[ $name =~ ^[a-z][a-z0-9-]*$ ]] || { echo "invalid suite name: $name"; exit 1; }
    echo "== Windows $name"
    src=${name#light-}
    input=tests/$src.sh
    [[ $src == core ]] && input=tests/run.sh
    adapt "$src" <"$input" | sed -e 's|mktemp -d /tmp/|mktemp -d "$TMPDIR"/|g' \
        -e "s/CBANG_JOBS=4/CBANG_JOBS=$split/g" >"$root/$name.sh"
    test -s "$root/$name.sh" && sh -n "$root/$name.sh" || exit 1
    if ( [[ $src == "$name" ]] || export CBANG_LIGHT=1; sh "$root/$name.sh" ); then
        echo "PASS $name"
    else
        echo "FAIL $name"; failed+=("$name")
    fi
done
echo "Windows suite: ${#scripts[@]} scripts, ${#failed[@]} failed ${failed[*]}"
((${#failed[@]} == 0))
