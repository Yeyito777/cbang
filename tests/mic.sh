#!/bin/sh
# The microphone, and sound both ways in a program that has a terminal. It
# never hears or plays through real devices: SDL's dummy driver makes silence,
# and on Linux a sound server of its own, with no hardware, has a program that
# plays a tone for a microphone.
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d /tmp/cbang-mic.XXXXXX)
log="$d/inner/binary/terminal.log" servers= tone= run=
cleanup() {
    "$cb" quit "$d/inner" >/dev/null 2>&1 || true
    "$cb" quit "$d/outer" >/dev/null 2>&1 || true
    [ -z "$tone$servers" ] || kill $tone $servers 2>/dev/null || true
    wait
    rm -rf "${d:?}"
}
trap cleanup EXIT
fail() { echo "mic: $* ($run)" >&2; cat "$log" "$d/out" "$d"/*.log >&2 2>/dev/null || true; exit 1; }
has() { grep -q -- "$1" "$log" || fail "wanted '$1'"; }
wait_for() { i=0; until grep -q -- "$1" "$log" 2>/dev/null; do i=$((i+1)); [ $i -lt 3000 ] || fail "never saw '$1'"; sleep 0.02; done; }
mkdir -p "$d/outer" "$d/inner/data" "$d/run" "$d/conf"
cp -R tests/mic/outer "$d/outer/changeable"
cp -R tests/mic/inner "$d/inner/changeable"
"$cb" check "$d/inner" > "$d/check.log" || fail "does not compile"

# start WHAT [NAME]: in a terminal, with the user's leave
start() {
    run="$*"
    : > "$log"
    "$cb" "$d/outer" --headless --allow pty -- "exec '$cb' '$d/inner' --terminal --allow microphone -- $1 '${2:-}'" > "$d/out" 2>&1 & outer=$!
}
finish() { wait $outer || fail "it crashed"; }

# without leave, and with no devices to have
run="not allowed" log="$d/none.log"
"$cb" "$d/inner" --headless --ticks 3 -- mic > "$log" 2>&1 || true
has "NotAllowed"
run="headless"
"$cb" "$d/inner" --headless --allow pty,microphone -- mic > "$log" 2>&1 || fail "it crashed"
has "^state 3$"
has "^count 0$"
log="$d/inner/binary/terminal.log"

all_well() {
    has "^closed true 0$"; has "^asked true$"; has "^state 2$"; has "^in time true woken true$"; has "^kept 48000$"; has "^read 100 true$"
    has "^again true 0$"; has "^again true$"; has "^silent 0 true$"; has "^no such device: OutOfBounds$"; has "^no name: BadName$"; has "^done$"
}
export SDL_AUDIODRIVER=dummy
start mic; finish; all_well
start again; finish; has "^restarted$"
[ "$(grep -c "^closed true 0$" "$log")" = 2 ] || fail "restart() leaves the microphone open"
# on a busy computer it may be late now and then, but not every time
for try in 1 2 3 4 5 6; do
    start play; wait_for "^playing$"
    sleep 2
    "$cb" audio "$d/inner" > "$d/audio.log"
    "$cb" quit "$d/inner" >/dev/null; finish
    grep -q "playing on the sound device" "$d/audio.log" || fail "a program in a terminal is not heard"
    n=$(sed -n 's/.* \([0-9]*\) underruns.*/\1/p' "$d/audio.log")
    [ "$n" -gt 2 ] || break
done
[ "$n" -le 2 ] || fail "the queue ran dry $n times in a program that sleeps while it plays"
n=$(sed -n 's/^\([0-9]*\) frames pushed.*/\1/p' "$d/audio.log")
[ "$n" -gt 48000 ] || fail "only $n frames played"

for tool in pipewire wireplumber pw-cli pw-cat python3; do
    command -v $tool >/dev/null || { echo "mic: ok (without $tool one with sound, and one that is unplugged, were not tried)"; exit 0; }
done

# a sound server with no hardware and nothing of the user's
unset DBUS_SESSION_BUS_ADDRESS PULSE_SERVER PIPEWIRE_REMOTE
export XDG_RUNTIME_DIR="$d/run" PIPEWIRE_RUNTIME_DIR="$d/run" XDG_STATE_HOME="$d/conf" XDG_CONFIG_HOME="$d/conf" SDL_AUDIODRIVER=pipewire
chmod 700 "$d/run"
run="PipeWire"
pipewire > "$d/pipewire.log" 2>&1 & servers=$!
i=0; until pw-cli info 0 >/dev/null 2>&1; do i=$((i+1)); [ $i -lt 1500 ] || fail "it did not start"; sleep 0.02; done
wireplumber -p policy > "$d/wireplumber.log" 2>&1 & servers="$servers $!"
python3 -I - "$d/tone.wav" <<'P'
import math, struct, sys, wave
w = wave.open(sys.argv[1], 'wb')
w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000)
w.writeframes(b''.join(struct.pack('<h', round(9000 * math.sin(i * 2 * math.pi * 440 / 48000))) for i in range(48000)) * 120)
P
plug() {
    pw-cat -p --target 0 -P '{ node.name=fake node.description="Fake mic" media.class=Audio/Source }' "$d/tone.wav" > "$d/tone.log" 2>&1 & tone=$!
    i=0; until pw-cli ls Port 2>/dev/null | grep -q 'port.name = "[a-z]*_MONO"'; do i=$((i+1)); [ $i -lt 1500 ] || fail "the fake microphone did not start"; sleep 0.02; done
}
plug
start tone "Fake mic"; finish; all_well
has "^tone true$"
has "^device Fake mic$"
has "^little room: TooBig$"
start mic "Nobody"; finish
has "^state 3$"
start gone "Fake mic"; wait_for "^in time true woken true$"
kill $tone; wait $tone || true; tone=
wait_for "^gone, still to read true 0$"
sleep 0.5
plug
wait_for "^back true$"; finish
echo "mic: ok"
