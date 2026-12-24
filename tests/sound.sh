#!/bin/sh
# Sound comes back by itself: when the sound server is started late or again, and when the speakers or the
# microphone are plugged in again, also while a program uses both; through SDL and through cbang's own output. On Linux, with a sound server of its own.
# Run from the repo root, with CBANG set to the holder to test.
set -eu
cb=${CBANG:-$PWD/cbang}
for tool in pipewire pipewire-pulse wireplumber pw-cli pw-cat python3; do
    command -v $tool >/dev/null || { echo "sound: not tried (no $tool)"; exit 0; }
done
all=
for what in late sink restart call-sink call-restart call-mic own-late own-sink own-restart own-call-sink own-call-restart own-call-mic; do
    python3 tests/sound.py "$cb" $what & all="$all $!"
done
bad=0
for p in $all; do wait $p || bad=1; done
[ $bad = 0 ] || exit 1
echo "sound: ok"
