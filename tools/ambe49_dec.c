/* Render AMBE+2 49-bit frames (one char per bit) to an 8 kHz WAV with xombe (the TH-D74's AMBE+2 decoder).
 *   ambe49_dec frames.bin out.wav      build: cc -Idmr/vocoder/xombe/include tools/ambe49_dec.c src/test/xombe_host.o -lm
 * An all-zero frame is replaced by the standard DMR silence frame. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "xombe.h"
static const char sil49[49] = {
    1,1,1,1,1,0,0,0,0,0,0,0, 0,0,0,1,1,0,1,0,1,0,0,1, 1,0,0,1,1,1,1,1,1,0,0, 0,1,1,0,0,1,1,1,0,0,0,0,0,1 };   /* dmr_tx.c */
static void wav_hdr(FILE *f, unsigned n)
{
    unsigned b = n * 2, r = 8000, br = 16000, c;
    fwrite("RIFF", 1, 4, f); c = 36 + b; fwrite(&c, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    c = 16; fwrite(&c, 4, 1, f); { short s[2] = { 1, 1 }; fwrite(s, 2, 2, f); }
    fwrite(&r, 4, 1, f); fwrite(&br, 4, 1, f); { short s[2] = { 2, 16 }; fwrite(s, 2, 2, f); }
    fwrite("data", 1, 4, f); fwrite(&b, 4, 1, f);
}
int main(int argc, char **argv)
{
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    char d[49], zero[49] = {0};
    static xombe_dec_mem mem;
    xombe_dec *dec = xombe_dec_init(&mem, XOMBE_DMR);
    unsigned n = 0; double ss = 0;
    wav_hdr(out, 0);
    while (fread(d, 1, 49, in) == 49) {
        uint8_t bits[XOMBE_BITS_BYTES] = {0};
        int16_t pcm[160]; int i;
        if (!memcmp(d, zero, 49)) memcpy(d, sil49, 49);
        for (i = 0; i < 49; i++) if (d[i]) bits[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
        xombe_dec_frame_bits(dec, bits, 0, pcm);
        for (i = 0; i < 160; i++) ss += (double)pcm[i] * pcm[i];
        fwrite(pcm, 2, 160, out); n++;
    }
    fseek(out, 0, SEEK_SET); wav_hdr(out, n * 160); fclose(out);
    printf("%u frames, rms %.0f\n", n, n ? sqrt(ss / (n * 160.0)) : 0);
    return 0;
}
