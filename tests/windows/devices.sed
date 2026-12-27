# The wrapper is a shell script. Copy the actual EXE and SDL, then run
# through the same wrapper so the .start case also works under Wine.
/^cp "\$cb" .*own\/mine"/c\
cp "$CBANG_EXE" "$d/own/mine.exe"\
cp "${CBANG_EXE%/*}/SDL2.dll" "$d/own/"\
if [ -n "${WINE:-}" ]; then wd=Z:$d; else wd=$(cygpath -m "$d"); fi
s|/mine.start"|/mine.exe.start"|
s|HOME=${d%/\*} "\$d/own/mine"|HOME=${wd%/*} CBANG_EXE="$d/own/mine.exe" "$cb"|
s|\$("\$d/own/mine" --cbang|$(CBANG_EXE="$d/own/mine.exe" "$cb" --cbang|
# A directory, like a FIFO, is not a plain file. ~/ uses the real Windows
# profile rather than $HOME. Only ask it for the directory itself.
/^mkfifo /c\
mkdir "$d/elsewhere/pipe"
s|try look("~/ten"|try look("~/"|
s/NotFound|read 8 abcdefgh|read: NotFound/NotFound|read: NotFound|read: NotFound/
# There are no child terminals. Keep the timer check before the pty work.
/^# ---- a program in a pty/,/^# ---- input in order/d
/^        byte args\[64\];/,/^    tick_wait(-1);/c\
        quit();\
    }
s/^start 1 --allow pty$/start 1/
/^printed 1 "over 6/d
/^            byte args\[32\];/,/^            print("queued"/d
/^printed 1 "queued true/d
s/--allow pty,clipboard/--allow clipboard/
s/\$d@\(\[123\]\|\$i: ok\)/$wd@\1/g
s/say which: \$d@1 \$d@2 \$d@3/say which: $wd@1 $wd@2 $wd@3/
# Keep shutdown by the program itself, omit Unix signals and spares.
/^# a program that slept/,/^# sound is taken back/d
/^# a signal is the end/,/^printed 1 "last tick 2"/ {
    /^start 1$/,/^printed 1 "last tick 2"/d
}
/^# ---- a new holder/,$d
# Wine intentionally filters HOME from the Windows environment. A literal
# Windows path is valid in the same .start file under both launchers.
s|"~/${d##\*/}"|"$wd"|
