/* Host test harness: dmr_test in48k.wav out8k.wav [-v]
 * Feeds 24-sample blocks (as the DSP hook will) into dmr_rx, decodes AMBE+2
 * frames with xombe (as the radio), writes 8 kHz mono voice and prints statistics. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../dmr_rx.h"
#include "ambe_xo.h"

typedef struct {
    FILE *out;
    long nsamp;
    int verbose;
    long frames, frames_clean, errs_total, errs2_total;
    int hist[16];
} ctx_t;

static void wav_hdr(FILE *f, int rate, long nsamp)
{
    uint32_t data = (uint32_t)(nsamp * 2), riff = 36 + data, sr = (uint32_t)rate, br = sr * 2, sz16 = 16;
    uint16_t pcm = 1, ch = 1, ba = 2, bps = 16;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&sz16, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
    fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bps, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

static void on_voice(void *vc, char fr[4][24], int burst, int frame)
{
    ctx_t *c = vc;
    int16_t pcm[160];
    char ambe_d[49];
    int errs2 = ambe_xo_bits(fr, ambe_d), errs = errs2;   /* Golay corrections in the protected words */
    ambe_xo_pcm(fr, pcm);
    fwrite(pcm, 2, 160, c->out);
    c->nsamp += 160;
    c->frames++;
    c->errs_total += errs;
    c->errs2_total += errs2;
    if (errs2 == 0) c->frames_clean++;
    c->hist[errs2 < 15 ? errs2 : 15]++;
    if (c->verbose) printf("    burst %c frame %d: errs=%d\n", 'A' + burst, frame, errs2);
}

static void on_event(void *vc, int kind, uint32_t t, float a, float g, float e)
{
    ctx_t *c = vc;
    if (!c->verbose) return;
    double ts = t / 48000.0;
    switch (kind) {
    case DMR_EV_SYNC_VOICE: printf("%8.3f s  VOICE SYNC  corr=%.3f\n", ts, a); break;
    case DMR_EV_SYNC_DATA:  break;
    case DMR_EV_VOICE_BURST: printf("%8.3f s  voice burst %c  gain=%.1f  slice_err=%.3f\n", ts, 'A' + (int)a, g, e); break;
    case DMR_EV_SUPERFRAME_END: printf("%8.3f s  superframe end\n", ts); break;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s in48k.wav out8k.wav [-v]\n", argv[0]); return 1; }
    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror(argv[1]); return 1; }
    /* find "data" chunk */
    char id[4]; uint32_t sz;
    fseek(in, 12, SEEK_SET);
    for (;;) {
        if (fread(id, 1, 4, in) != 4 || fread(&sz, 4, 1, in) != 1) { fprintf(stderr, "no data chunk\n"); return 1; }
        if (!memcmp(id, "data", 4)) break;
        fseek(in, sz, SEEK_CUR);
    }
    static ctx_t c;
    static dmr_rx_t rx;
    c.out = fopen(argv[2], "wb");
    c.verbose = argc > 3 && !strcmp(argv[3], "-v");
    wav_hdr(c.out, 8000, 0);
    dmr_rx_init(&rx, on_voice, on_event, &c);
    int16_t blk[24];
    size_t n;
    while ((n = fread(blk, 2, 24, in)) > 0) dmr_rx_process(&rx, blk, (int)n);
    wav_hdr(c.out, 8000, c.nsamp);
    fclose(c.out);
    printf("syncs: voice %u data %u | voice bursts %u | AMBE frames %ld (%.1f s audio)\n",
           rx.n_sync_voice, rx.n_sync_data, rx.n_voice_bursts, c.frames, c.nsamp / 8000.0);
    printf("frames with 0 C1..C3 errors: %ld (%.1f%%); mean errs %.2f errs2 %.2f\n", c.frames_clean,
           c.frames ? 100.0 * c.frames_clean / c.frames : 0, c.frames ? (double)c.errs_total / c.frames : 0,
           c.frames ? (double)c.errs2_total / c.frames : 0);
    printf("errs2 histogram:");
    for (int i = 0; i < 16; i++) if (c.hist[i]) printf(" %d:%d", i, c.hist[i]);
    printf("\n");
    return 0;
}
