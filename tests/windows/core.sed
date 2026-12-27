# Core checks only. Run the feature scripts independently so a core failure
# cannot hide other failures. The stage cache and upgrade are POSIX-only.
/sh tests\/stage_cache.sh/d
/^also()/,$d
/^# An upgrade can be followed/,/^# UTC time/d
/has "holder cannot transfer a lock"/d
s/\.so\([;" ]\)/.dll\1/g
# Windows intentionally refuses hard links and directory reparse points in
# saves. Use two real holders of one directory for lock contention.
s/^start() { "\$CB" "\$1" --headless --paused/start() { "$CB" "$1" --headless --paused ${2-}/
/^d=\$(mkprog lock)$/,/^# A short second lock/ {
    /^other=/,/^ln -s /d
    /^    ticks += 1;/i\
    if (copy_number() == 2) {\
        print("held", try file_lock("shared/open.lock"), try file_lock("shared/open.lock"));\
        try file_unlock(); try file_unlock(); return;\
    }
    /^cat > .*other\/changeable/,/^X$/d
    s/^start "\$d"/start "$d" --many/
    s/"\$other" --headless/"$d" --many --headless/g
}
/^d=\$(mkprog slots)$/,/^d=\$(mkprog slotsfloor)$/ {
    /^other=/,/^ln -s /d
    /^    ticks += 1;/i\
    if (copy_number() == 2) {\
        print("probe", try file_lock("a"), try file_lock_at(1, "b")); return;\
    }
    /^cat > .*other\/changeable/,/^X$/d
    /slot 1 prevents upgrade/d
    s/^start "\$d"/start "$d" --many/
    s/"\$other" --headless/"$d" --many --headless/g
}
# Windows reports NotFound for unsupported local sockets. Keep environment
# and process_id coverage without asserting Unix directory permissions.
/int none = local_connect(path)/,/phase = 1;/c\
        pid = process_id();\
        local_connect(path) catch (e) { if (e == NotFound) { refused += 1; } }\
        local_listen(path) catch (e) { if (e == NotFound) { refused += 1; } }\
        phase = 2;
/has "a local socket carries bytes"/d
s/nothing listening is NotFound; a path in use is Busy/local sockets report NotFound/
/has "directories a listener needs/,/bad "process_id is the program.s own"/c\
    has "process_id is positive" "$out" "pid = [1-9]"
/^    i=0; while .*deep\/er/,/bad "the listener.s own directory/d
s/^CBANG_TEST_SOCK=.*/CBANG_TEST_SOCK=fixture.sock/
# The native driver accepts a Windows compiler executable, not a shell script.
/^printf .*CBANG_CC_REAL/,/^out=.*CBANG_CC_REAL/c\
out=$(CBANG_JOBS=4 timeout 60 "$CB" "$d" --headless 2>\&1)
/^n=.*\/compiles"/,/bad "CBANG_JOBS=/c\
[ "$(grep -c '@cbang-unit@' "$d"/binary/*.c)" -ge 2 ] \&\& ok || bad "split build has multiple pieces"
# A Windows process launch costs more than a Unix fork. Avoid redundant
# quit attempts in hundreds of directories that only saw compiler checks.
s/for d in "\$T"\/\*\/; do "\$CB" quit/for d in "$T"\/*\/; do [ -f "$d\/err.txt" ] \&\& "$CB" quit/g
# Run the LLP64 regression in the Windows compiler itself, too.
/^echo "== runtime:/i\
reject "struct parameters that add up to more than LONG_MAX" "KB of stack" <<'CB'\
struct Large { double pad[134217728]; }\
depth(2) int walk(Large a, Large b, int n) { if (n <= 1) { return n; } return try walk(a, b, n - 1); }\
void init() {} void tick() {}\
CB
