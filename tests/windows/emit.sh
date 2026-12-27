#!/bin/sh
# From a Linux checkout with MinGW-w64 and Wine. Test a generated DLL
# against an independent consumer of rt.h, without a window or holder.
set -eu
cb=${CBANG:-"$PWD/cbang"}
cc=${CBANG_WINDOWS_CC:-x86_64-w64-mingw32-gcc-posix}
# Generated files normally suppress C diagnostics. GCC 15+ checks whether
# the memmem declaration and definition agree on optimization attributes.
"$cc" -std=gnu11 -O2 -Werror=attributes -x c -fsyntax-only src/rt_win.h
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-dll.XXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'CB'
struct Sample { byte mark; long at; double value; int index; float y; float x; float angle; float slope; float wave; }
Sample s;
void init() { s.mark = 42; s.at = frame_us(); s.value = 1.25d; }
int locate(const byte[] b) { return find(b, "ab\0ab", 1); }
void tick() {
    byte b[12];
    int n = try disk_read("test", s.at, b);
    s.index = try locate(b[0:n]);
    s.angle = atan2(s.y, s.x);
    s.slope = tan(s.y);
    s.wave = sin(s.y);
}
void cbang_prewarm() {}
bool cbang_restore() { return s.index == 7; }
CB
"$cc" -std=gnu11 -O2 -static-libgcc -Isrc tests/windows/module.c -o "$d/probe.exe"
for light in 0 1; do
    CBANG_LIGHT=$light "$cb" build-windows "$d"
    read -r code assets <"$d/binary/windows.txt"
    (cd "$d" && "${WINE:-wine}" probe.exe "binary/$code.dll")
done

# A single argument fits a Windows long. Together they overflow it.
cat >"$d/changeable/main.cbang" <<'CB'
struct Big { double pad[134217728]; }
depth(2) int f(Big a, Big b, int n) {
    if (n <= 1) { return n; }
    return try f(a, b, n - 1);
}
void init() {}
void tick() {}
CB
if "$cb" build-windows "$d" >"$d/log" 2>&1; then echo 'accepted oversized recursion'; exit 1; fi
grep -q 'KB of stack' "$d/log" || { cat "$d/log"; exit 1; }

# A descriptor of the program's C files cannot wake a Windows holder.
echo 'void init() { tick_wait_fd(3); } void tick() {}' >"$d/changeable/main.cbang"
if "$cb" build-windows "$d" >"$d/log" 2>&1; then echo 'accepted tick_wait_fd'; exit 1; fi
grep -q 'tick_wait_fd.*not supported on Windows' "$d/log" || { cat "$d/log"; exit 1; }
