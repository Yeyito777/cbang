#!/bin/sh
# Real Metal or Vulkan window and dummy audio device. On Linux run in
# a nested desktop with ffmpeg on PATH. On macOS use the repo root and
# LAUNCH="fg-run aerospace spawn --workspace test --" as for window.sh.
set -eu
cb="${CBANG:-$PWD/cbang}"
dir="$(mktemp -d /tmp/cbang-movie.XXXXXX)"
mkdir "$dir/changeable"
cat > "$dir/changeable/main.cbang" <<'GAME'
int i;
float tone[1024];
void init() {
    try gpu_resize(3024,1890);
    for (int k=0;k<512;k++) {
        try tone[2*k] = 0.12 * sin(6.2831853 * (float)k / 64.0);
        try tone[2*k+1] = 0.15 * sin(6.2831853 * (float)k / 32.0);
    }
}
void tick() {
    if (i > 100 && audio_queued() < 1920) { audio_push(tone); }
    i++;
    if (key_pressed(KEY_R)) { try gpu_resize(888,720); }
    if (!gpu_busy()) {
        try gpu_begin(GPU_SCREEN,0xff00bb44 | ((i & 255)<<16));
        try gpu_end();
        gpu_show();
    }
}
GAME

${LAUNCH:-} /usr/bin/env SDL_AUDIODRIVER=dummy "$cb" "$dir" --fps 120 >"$dir/log" 2>&1 &
pid=$!
trap '"$cb" quit "$dir" 2>/dev/null || true; tail -10 "$dir/log"; rm -rf "$dir"' EXIT
until "$cb" gpu "$dir" 2>/dev/null | grep -q '3024x1890'; do
    i=$((${i:-0} + 1))
    [ "$i" -lt 150 ] || exit 1
    sleep .1
done
# Wait for ticks at the normal display pace. "step" would run full speed.
ticks() { "$cb" status "$dir" | sed -n 's/.*tick=\([0-9]*\).*/\1/p'; }
advance() {
    goal=$(($(ticks) + $1))
    tries=0
    until [ "$(ticks)" -ge "$goal" ]; do
        tries=$((tries+1))
        [ "$tries" -lt 200 ] || exit 1
        sleep .05
    done
}
advance 30
file="$dir/test clip.mp4"
"$cb" record "$dir" "$file"
if "$cb" record "$dir" "$dir/other.mp4"; then exit 1; fi
advance 120
"$cb" key "$dir" KEY_R 1
advance 120
"$cb" gpu "$dir" | grep 888x720
"$cb" record-stop "$dir"
if "$cb" record "$dir" "$file"; then exit 1; fi
ffprobe -v error -show_entries stream=codec_name,width,height,avg_frame_rate,duration,nb_frames,sample_rate,channels,pix_fmt "$file"
test "$(ffprobe -v error -select_streams v -show_entries stream=codec_name,width,height -of csv=p=0 "$file")" = h264,1920,1200
test "$(ffprobe -v error -select_streams a -show_entries stream=codec_name,sample_rate,channels -of csv=p=0 "$file")" = aac,48000,2
ffprobe -v error -show_entries stream=duration -of csv=p=0 "$file" | awk '
    NR == 1 { v=$1 }
    NR == 2 { a=$1 }
    END { exit !(v>1 && a>1 && v-a < 0.12 && a-v < 0.12) }'
ffmpeg -v error -xerror -i "$file" -fps_mode passthrough -f null -
# Both channels of the synthetic tone must be audible.
ffmpeg -nostats -i "$file" -vn -af astats -f null - 2>&1 | awk '
    /Peak level dB:/ { if ($NF > -40) peaks++ }
    END { exit !(peaks >= 3) }'
if "$cb" record-stop "$dir"; then exit 1; fi
"$cb" record "$dir" "$dir/again.mp4"
# The start acknowledgement itself guarantees that the clip has a frame.
"$cb" record-stop "$dir"
ffmpeg -v error -xerror -i "$dir/again.mp4" -fps_mode passthrough -f null -
# Normal exit also flushes the trailer.
"$cb" record "$dir" "$dir/exit.mp4"
"$cb" quit "$dir"
wait "$pid"
ffmpeg -v error -xerror -i "$dir/exit.mp4" -fps_mode passthrough -f null -
