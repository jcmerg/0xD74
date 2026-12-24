/* Decode D-STAR AMBE voice frames (9 bytes each, on-air bit order) to an 8 kHz 16-bit WAV with xombe.
 *   dstar_dec frames.bin out.wav [msb] [inv]
 *   build: cc -Idmr/vocoder/xombe/include tools/dstar_dec.c src/test/xombe_host.o -lm
 * Default bit order: on-air bit i = (byte[i/8] >> (i%8)) & 1 (LSB first, as the TH-D74 DV generator sends).
 * 'msb' = MSB first, 'inv' = invert all bits. Prints the FEC corrections (PERFRAME=1: per frame). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "xombe.h"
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
    int msb = 0, inv = 0, i, n = 0, e1sum = 0, e2sum = 0;
    static xombe_dec_mem mem;
    xombe_dec *dec = xombe_dec_init(&mem, XOMBE_DSTAR);
    xombe_fec fec;
    unsigned char fb[9];
    for (i = 3; i < argc; i++) { if (!strcmp(argv[i], "msb")) msb = 1; if (!strcmp(argv[i], "inv")) inv = 1; }
    xombe_fec_init(&fec, XOMBE_DSTAR);
    wav_hdr(out, 0);
    while (fread(fb, 1, 9, in) == 9) {
        uint8_t f[XOMBE_FRAME_BYTES] = {0}, bits[XOMBE_BITS_BYTES];
        xombe_fec_stats st;
        int16_t pcm[160];
        for (i = 0; i < 72; i++) {                       /* xombe takes the air bits MSB first */
            int bit = msb ? (fb[i / 8] >> (7 - i % 8)) & 1 : (fb[i / 8] >> (i % 8)) & 1;
            if (bit ^ inv) f[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
        }
        xombe_fec_decode(&fec, f, bits, &st);
        xombe_dec_frame(dec, f, 0, pcm);
        fwrite(pcm, 2, 160, out);
        if (getenv("PERFRAME")) printf("%d %d\n", st.eps0, st.eps1);
        e1sum += st.eps0; e2sum += st.eps1; n++;
    }
    fseek(out, 0, SEEK_SET); wav_hdr(out, n * 160); fclose(out);
    printf("%d frames, FEC corrections %d + %d (avg %.2f / %.2f per frame)\n", n, e1sum, e2sum,
           n ? (double)e1sum / n : 0, n ? (double)e2sum / n : 0);
    return 0;
}
