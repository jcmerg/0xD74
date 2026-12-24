/* P25 transmitter test (src/p25_tx.c):
 *   p25_tx_test out48k.wav truth.bin dibits.bin [ldus] [src] [tg] [nac] [unit]
 * One call of random IMBE frames (the stop request comes after `ldus` LDUs). Writes the rendered 48 kHz
 * signal (as a discriminator would see it, for ./p25_test out48k.wav truth.bin), the IMBE frames in order
 * (truth.bin, 88 bytes each) and the transmitted dibits (one byte each, for tools/p25_tx_check.py). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../p25_tx.h"

static FILE *ft;
static uint32_t rs = 777;
static void voice(void *ctx, char d[88])
{
    int i;
    (void)ctx;
    for (i = 0; i < 88; i++) { rs = rs * 1103515245u + 12345u; d[i] = (char)((rs >> 16) & 1); }
    d[87] = 0;
    fwrite(d, 1, 88, ft);
}

static void wav_hdr(FILE *f, unsigned n)
{
    unsigned b = n * 2, r = 48000, br = 96000, c;
    fwrite("RIFF", 1, 4, f); c = 36 + b; fwrite(&c, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    c = 16; fwrite(&c, 4, 1, f); { short s[2] = { 1, 1 }; fwrite(s, 2, 2, f); }
    fwrite(&r, 4, 1, f); fwrite(&br, 4, 1, f); { short s[2] = { 2, 16 }; fwrite(s, 2, 2, f); }
    fwrite("data", 1, 4, f); fwrite(&b, 4, 1, f);
}

int main(int argc, char **argv)
{
    static p25_tx_t t;
    FILE *fw, *fd;
    int ldus = argc > 4 ? atoi(argv[4]) : 20, i, n = 0, nd = 0;
    int16_t blk[24];
    if (argc < 4) { fprintf(stderr, "usage: p25_tx_test out.wav truth.bin dibits.bin [ldus] [src] [tg] [nac]\n"); return 2; }
    fw = fopen(argv[1], "wb"); ft = fopen(argv[2], "wb"); fd = fopen(argv[3], "wb");
    if (!fw || !ft || !fd) { perror("open"); return 1; }
    memset(&t, 0, sizeof t);
    t.src = argc > 5 ? (uint32_t)strtoul(argv[5], 0, 0) : 1234567u;
    t.dst = argc > 6 ? (uint32_t)strtoul(argv[6], 0, 0) : 10u;
    t.nac = argc > 7 ? (uint32_t)strtoul(argv[7], 0, 0) : 0x293u;
    t.unit = argc > 8 ? atoi(argv[8]) : 0;
    t.n_pre = 240; t.n_term = 2; t.voice = voice;

    /* dibit stream (no rendering) */
    p25_tx_start(&t);
    for (;;) {
        int d;
        if (t.n_frames >= (uint32_t)(1 + ldus) && t.phase == P25_TX_LDU) p25_tx_stop(&t);
        d = p25_tx_next_dibit(&t);
        if (d < 0) break;
        fputc(d, fd); nd++;
    }
    fclose(fd); fclose(ft);
    printf("%d dibits, %u DUs, %u IMBE frames\n", nd, t.n_frames, t.n_vframes);

    /* rendered: same call again (same random frames), 0.5 s silence around it; +3 = 1200 units, offset -2800
       (as tools/p25_gen.py) */
    rs = 777;
    ft = fopen("/dev/null", "wb");
    wav_hdr(fw, 0);
    memset(blk, 0, sizeof blk);
    for (i = 0; i < 1000; i++) { int k; for (k = 0; k < 24; k++) blk[k] = -2800; fwrite(blk, 2, 24, fw); n += 24; }
    memset(&t.hist, 0, sizeof t.hist);
    t.amp = 1200.0f;
    p25_tx_start(&t);
    while (t.phase != P25_TX_DONE || t.live) {
        int k;
        if (t.n_frames >= (uint32_t)(1 + ldus) && t.phase == P25_TX_LDU) p25_tx_stop(&t);
        p25_tx_render(&t, blk, 24);
        for (k = 0; k < 24; k++) blk[k] = (int16_t)(blk[k] - 2800);
        fwrite(blk, 2, 24, fw); n += 24;
    }
    for (i = 0; i < 1000; i++) { int k; for (k = 0; k < 24; k++) blk[k] = -2800; fwrite(blk, 2, 24, fw); n += 24; }
    fseek(fw, 0, SEEK_SET); wav_hdr(fw, (unsigned)n); fclose(fw); fclose(ft);
    return 0;
}
