/* ambe_file frames.bin out8k.wav : decode records <burst><frame><96 x 0/1>
 * with xombe (AMBE+2, as the radio) and print FEC statistics per burst letter. */
#include <stdio.h>
#include <stdint.h>
#include "ambe_xo.h"

static void wav_hdr(FILE *f, long n)
{
    uint32_t data = (uint32_t)(n * 2), riff = 36 + data, sr = 8000, br = 16000, s16 = 16;
    uint16_t pcm = 1, ch = 1, ba = 2, bps = 16;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&s16, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f);
    fwrite(&ba, 2, 1, f); fwrite(&bps, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

int main(int argc, char **argv)
{
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    unsigned char rec[98];
    long n = 0, nb[6] = {0}, clean[6] = {0}, e2s[6] = {0}, ns = 0;
    wav_hdr(out, 0);
    while (fread(rec, 1, 98, in) == 98) {
        char fr[4][24], d[49];
        int16_t pcm[160];
        int errs2, i, b = rec[0] < 6 ? rec[0] : 5;
        for (i = 0; i < 96; i++) ((char *)fr)[i] = (char)rec[2 + i];
        errs2 = ambe_xo_bits(fr, d);
        ambe_xo_pcm(fr, pcm);
        fwrite(pcm, 2, 160, out); ns += 160;
        n++; nb[b]++; e2s[b] += errs2; if (errs2 == 0) clean[b]++;
    }
    wav_hdr(out, ns);
    fclose(out);
    printf("%ld frames decoded (%.1f s)\n", n, ns / 8000.0);
    for (int b = 0; b < 6; b++)
        if (nb[b]) printf("  burst %c: %ld frames, clean %.0f%%, mean errs2 %.2f\n", 'A' + b, nb[b], 100.0 * clean[b] / nb[b], (double)e2s[b] / nb[b]);
    return 0;
}
