#!/bin/sh
# Files written beside the program: in order, seen by the other file functions, there after the end, and a failure told of once.
set -eu
cb=${CBANG:-$PWD/cbang}
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-later.XXXXXXXX")
trap 'chmod -R u+w "$d"; rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat >"$d/changeable/main.cbang" <<'GAME'
int n; bool begun;
int wrongLeft; int wrongRight;
// Reads on different workers must not overwrite one another's path.
void left() {
    for (int i = 0; i < 200; i++) {
        if ((file_size("left.dat") catch -1) != 1) { wrongLeft += 1; }
    }
}
void right() {
    for (int i = 0; i < 200; i++) {
        if ((file_size("right.dat") catch -1) != 2) { wrongRight += 1; }
    }
}
byte big[1000000]; byte got[1000000];
void init() { }
void tick() {
    n += 1;
    if (n == 1 && !begun) {
        begun = true;
        for (int k = 0; k < 40; k++) { fill(big, (byte)(k + 1)); try file_write_later("dir/a.bin", big, 1000000 - k); }
        int size = try file_size("dir/a.bin");
        int m = try file_read("dir/a.bin", got);
        print("last one wins", size == 999961 && m == size && got[0] == 40 && got[999960] == 40, try file_writes_left());
        try file_write_later("mix", "a", 1);
        try file_save_later("mix", "b", 1);
        try file_read("mix", got); print("saved last", got[0] == 'b');
        try file_save_later("mix", "c", 1);
        try file_write_later("mix", "d", 1);
        try file_read("mix", got); print("written last", got[0] == 'd');
        try file_write_later("b.txt", "1", 1); try file_write("b.txt", "2", 1);
        try file_read("b.txt", got); print("before a plain one", got[0] == '2');
        try file_write_later("c.txt", "1", 1); try file_remove("c.txt");
        print("removed", (file_size("c.txt") catch -1) == -1);
        int e = 0;
        file_write_later("../x", "1", 1) catch (w) { if (w == BadName) { e += 1; } }
        file_write_later("x", "1", 5) catch (w) { if (w == OutOfBounds) { e += 1; } }
        print("refused", e);
        try file_write_later("no/x", "1", 1);
        return;
    }
    if (n == 2) {
        int left = file_writes_left() catch (w) { print("told", w == IoError); 0; };
        if (left > 0) { n = 1; }
        return;
    }
    if (n == 3) {
        print("told once", try file_writes_left());
        try file_write("left.dat", "1", 1);
        try file_write("right.dat", "22", 2);
        for (int i = 0; i < 4; i++) { parallel { try left(); try right(); } }
        print("parallel reads", wrongLeft + wrongRight == 0);
        for (int k = 0; k < 60; k++) { fill(big, (byte)(k + 1)); try file_write_later("end.bin", big, 1000000); }
        quit();
    }
}
GAME
mkdir -p "$d/data"; : >"$d/data/no"
"$cb" build "$d" >/dev/null
CBANG_THREADS=2 "$cb" "$d" --headless --ticks 60 --fps 60 >"$d/log" 2>&1 || { cat "$d/log"; exit 1; }
for want in "saved last true" "written last true" "last one wins true 0" "before a plain one true" "removed true" "refused 2" "told true" "told once 0" "parallel reads true"; do
    grep -q "^$want" "$d/log" || { echo "missing: $want"; cat "$d/log"; exit 1; }
done
[ "$(wc -c <"$d/data/end.bin" | tr -d ' ')" = 1000000 ] && [ "$(head -c 1 "$d/data/end.bin" | od -An -tu1 | tr -d ' ')" = 60 ] || { echo "not all there after the end"; exit 1; }
[ -z "$(find "$d/data" -name '*.tmp')" ] || { echo "a half-written file is left"; exit 1; }

# Another process replaces the file all the while: a read gives one whole version of it, never an error or part of a longer one.
mkdir -p "$d/swap/changeable" "$d/swap/data"
cat >"$d/swap/changeable/main.cbang" <<'GAME'
byte got[6000]; int torn; int short_; int long_;
void init() { }
void tick() {
    for (int i = 0; i < 2000; i++) {
        int n = file_read("r.txt", got) catch -1;
        if (n == 10 && got[0] == 's') { short_ += 1; }
        else if (n == 5000 && got[0] == 'l') { long_ += 1; }
        else { torn += 1; }
    }
    if (time_ms() > 1500) { print("whole", torn == 0 && short_ > 0 && long_ > 0, torn, short_, long_); quit(); }
}
GAME
printf ssssssssss >"$d/short"
head -c 5000 /dev/zero | tr '\0' l >"$d/long"
cp "$d/short" "$d/swap/data/r.txt"
"$cb" build "$d/swap" >/dev/null
: >"$d/going"
( while [ -e "$d/going" ]; do
    for k in short long; do cp "$d/$k" "$d/new"; mv -f "$d/new" "$d/swap/data/r.txt"; done
  done ) &
writer=$!
"$cb" "$d/swap" --headless --fps 0 >"$d/log" 2>&1 || true
rm "$d/going"; wait "$writer"
grep -q "^whole true" "$d/log" || { echo "a read while the file was replaced was not whole"; cat "$d/log"; exit 1; }
# A delayed write error can surface only at fsync. Never replace the
# original on that error, and report directory sync failures too.
if [ "$(uname -s)" = Linux ]; then
    mkdir -p "$d/sync/changeable" "$d/sync/data/sub"
    cat >"$d/sync/changeable/main.cbang" <<'GAME'
byte got[4];
void init() {
    byte mode[8];
    env_read("SLOW_SYNC", mode);
    if (mode[0] == '3') {
        try file_lock("new/nested/lock");
        for (int i = 0; i < 2; i++) {
            try file_save_later("new/nested/a", "new", 3);
            try file_size("new/nested/a");
        }
        return;
    }
    if (mode[0] == '2') { try file_write_later("sub/a", "new", 3); return; }
    try file_save_later("sub/a", "new", 3);
    if (mode[0] == '1') {
        file_size("other") catch { }
        file_read("other", got) catch { }
        print("still writing", try file_writes_left());
        file_size("SUB/A") catch { }
        print("settled", try file_writes_left());
    }
}
void tick() {
    int left = file_writes_left() catch (e) {
        if (e != IoError) { fail e; }
        try file_read("sub/a", got);
        print("sync failed", got[0] == 'o', try file_writes_left());
        quit(); return;
    }
    if (left == 0) { print("sync ok"); quit(); }
}
GAME
    cat >"$d/fail.c" <<'C'
#define _GNU_SOURCE
#include <errno.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int fsync(int fd) {
    struct stat st;
    if (getenv("SLOW_SYNC") && *getenv("SLOW_SYNC") == '2') { errno = ENOSPC; return -1; }
    if (getenv("SLOW_SYNC")) {
        if (*getenv("SLOW_SYNC") == '3') {
            if (!fstat(fd, &st) && S_ISDIR(st.st_mode)) write(2, "dirsync\n", 8);
        } else if (!fstat(fd, &st) && S_ISREG(st.st_mode)) usleep(250000);
    } else if (!fstat(fd, &st) && S_ISDIR(st.st_mode) == (getenv("FAIL_DIR") != NULL)) {
        errno = getenv("UNSUPPORTED") ? atoi(getenv("UNSUPPORTED")) : ENOSPC;
        return -1;
    }
    return ((int (*)(int))dlsym(RTLD_NEXT, "fsync"))(fd);
}
C
    cc -shared -fPIC -o "$d/fail.so" "$d/fail.c" -ldl
    asan=$(ldd "$cb" | awk '$1 ~ /^lib(asan|clang_rt\.asan-[^.]+)\.so/ {print $3 ":"}')
    "$cb" build "$d/sync" >/dev/null
    printf old >"$d/sync/data/sub/a"
    LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
    grep -q "^sync failed true 0" "$d/log" || { cat "$d/log"; exit 1; }
    FAIL_DIR=1 LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
    grep -q "^sync failed false 0" "$d/log" || { cat "$d/log"; exit 1; }
    SLOW_SYNC=1 LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
    grep -q "^still writing 1" "$d/log" && grep -q "^settled 0" "$d/log" || { cat "$d/log"; exit 1; }
    SLOW_SYNC=2 LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
    grep -q "^sync ok" "$d/log" || { cat "$d/log"; exit 1; }
    SLOW_SYNC=3 LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
    # nested, new, data on first save (created by the lock), just nested on the second.
    [ "$(grep -c '^dirsync' "$d/log")" = 4 ] || { cat "$d/log"; exit 1; }
    chmod 300 "$d/sync/data/sub"
    "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
    chmod 700 "$d/sync/data/sub"
    grep -q "^sync ok" "$d/log" || { cat "$d/log"; exit 1; }
    # A filesystem may have no directory fsync. Keep normal creation
    # permissions and still reject an unsupported sync of the data itself.
    for err in 22 95; do  # Linux EINVAL, ENOTSUP
        (umask 027; FAIL_DIR=1 UNSUPPORTED=$err LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60) >"$d/log" 2>&1
        grep -q "^sync ok" "$d/log" || { cat "$d/log"; exit 1; }
        [ "$(stat -c %a "$d/sync/data/sub/a")" = 640 ]
        printf old >"$d/sync/data/sub/a"
        UNSUPPORTED=$err LD_PRELOAD="$asan$d/fail.so" "$cb" "$d/sync" --headless --ticks 60 >"$d/log" 2>&1
        grep -q "^sync failed true 0" "$d/log" || { cat "$d/log"; exit 1; }
    done
fi
echo "files written later passed"
