/* Codec2 3200 reference round trip with the vendored src/codec2 sources (host libm):
 *   c2_ref in8k.raw bits.c2 out8k.raw      (raw = 16-bit LE mono 8 kHz, bits = 8 bytes per 20 ms) */
#include <stdio.h>
#include <stdlib.h>
#include "../codec2/codec2.h"

int main(int argc, char **argv)
{
    struct CODEC2 *c2;
    FILE *in, *fb, *out;
    short spk[160];
    unsigned char bits[8];
    int n = 0;
    if (argc < 4) { fprintf(stderr, "usage: c2_ref in8k.raw bits.c2 out8k.raw\n"); return 2; }
    c2 = codec2_create(CODEC2_MODE_3200);
    if (!c2 || codec2_samples_per_frame(c2) != 160 || codec2_bytes_per_frame(c2) != 8) { fprintf(stderr, "codec2_create\n"); return 1; }
    in = fopen(argv[1], "rb"); fb = fopen(argv[2], "wb"); out = fopen(argv[3], "wb");
    if (!in || !fb || !out) return 1;
    while (fread(spk, 2, 160, in) == 160) {
        codec2_encode(c2, bits, spk);
        fwrite(bits, 1, 8, fb);
        n++;
    }
    fclose(fb);
    codec2_destroy(c2);
    c2 = codec2_create(CODEC2_MODE_3200);
    fb = fopen(argv[2], "rb");
    while (fread(bits, 1, 8, fb) == 8) {
        codec2_decode(c2, spk, bits);
        fwrite(spk, 2, 160, out);
    }
    fprintf(stderr, "%d frames (%.1f s)\n", n, n * 0.02);
    return 0;
}
