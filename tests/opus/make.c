/* Writes packets.bin for tests/opus.sh: Opus packets of every length and mode, made with libopus.
 *     cc -o /tmp/make tests/opus/make.c -lopus -lm && /tmp/make > tests/opus/packets.bin
 * Each: its bytes and its frames (two bytes each, low first), then the packet. Six in a row are one
 * stream of a 440 Hz tone; streams take turns between stereo (0.3 left, 0.1 right) and mono (0.3). */
#include <math.h>
#include <opus/opus.h>
#include <stdio.h>
int main(void) {
    static const int frames[] = { 120, 240, 480, 960, 1920, 2880, 3840, 4800, 5760 };
    static float in[5760 * 2];
    unsigned char out[4000];
    for (int f = 0; f < 9; f++)
        for (int mono = 0; mono < 2; mono++) {
            int e, channels = 2 - mono, n = frames[f];
            OpusEncoder *enc = opus_encoder_create(48000, channels, f % 2 ? OPUS_APPLICATION_VOIP : OPUS_APPLICATION_AUDIO, &e);
            opus_encoder_ctl(enc, OPUS_SET_BITRATE(n < 480 ? 96000 : 40000));
            for (int k = 0; k < 6; k++) {
                for (int i = 0; i < n; i++)
                    for (int c = 0; c < channels; c++) in[i * channels + c] = (float)((c ? .1 : .3) * sin(2 * M_PI * 440 * (k * n + i) / 48000));
                int b = opus_encode_float(enc, in, n, out, sizeof out);
                if (b < 1) return 1;
                putchar(b & 255); putchar(b >> 8); putchar(n & 255); putchar(n >> 8);
                fwrite(out, 1, (size_t)b, stdout);
            }
            opus_encoder_destroy(enc);
        }
    return 0;
}
