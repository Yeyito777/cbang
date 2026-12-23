#!/usr/bin/env python3
"""Makes clip.bin, what tests/decode.sh decodes. Needs ffmpeg with libx264; run it only to change the clip.

Records, one after another: a byte for the kind, the time in microseconds (int64), a length (int32), the bytes.
  1  a picture of a 64x48 clip: 30 of them, 1/30 s apart, each one flat colour that tells its number; a place to begin every 15
  2  a frame of AAC, 44100 Hz stereo: 440 Hz on the left from 0.5 s to 0.8 s, 1000 Hz on the right from 0.3 s to 0.4 s
  3  what a decoder of that sound needs to know first
  4  a picture of another clip, 98x50, five of them
  5  the start of a clip with pictures larger than a decoder takes"""
import json, os, struct, subprocess, sys, tempfile

def run(*a): return subprocess.run(a, check=True, capture_output=True, text=True).stdout
def dump(text): return bytes.fromhex(''.join(l.split(':', 1)[1][1:41].replace(' ', '') for l in text.strip().split('\n')))
def packets(f):
    return [(round(float(p['pts_time']) * 1e6), dump(p['data'])) for p in json.loads(run('ffprobe', '-v', 'error', '-show_packets', '-show_data', '-of', 'json', f))['packets']]

here = os.path.dirname(os.path.abspath(__file__))
with tempfile.TemporaryDirectory() as t, open(os.path.join(here, 'clip.bin'), 'wb') as out:
    def put(kind, us, data): out.write(struct.pack('<bqi', kind, us, len(data)) + data)
    def video(name, src, *opts):
        f = f'{t}/{name}.ts'            # a form that keeps start codes
        run('ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', src, '-c:v', 'libx264', *opts, f)
        got = packets(f)
        zero = min(us for us, _ in got)
        return [(us - zero, d) for us, d in got]
    flat = "color=c=black:s=%s:r=30:d=%s,format=yuv420p,geq=lum='20+6*N':cb='200-3*N':cr='100+2*N'"
    for us, d in video('a', flat % ('64x48', 1), '-crf', '4', '-bf', '3', '-g', '15'): put(1, us, d)
    f = f'{t}/s.m4a'
    run('ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', "aevalsrc='0.5*sin(2*PI*440*t)*between(t,0.5,0.8)|0.25*sin(2*PI*1000*t)*between(t,0.3,0.4)':s=44100:d=1",
        '-c:a', 'aac', '-b:a', '64k', f)
    put(3, 0, dump(json.loads(run('ffprobe', '-v', 'error', '-show_streams', '-show_data', '-of', 'json', f))['streams'][0]['extradata']))
    for us, d in packets(f): put(2, us, d)
    for us, d in video('b', flat % ('98x50', '0.16'), '-crf', '4', '-bf', '0'): put(4, us, d)
    put(5, 0, video('c', 'color=c=black:s=4112x4096:r=1:d=1,format=yuv420p', '-preset', 'ultrafast')[0][1][:400])
