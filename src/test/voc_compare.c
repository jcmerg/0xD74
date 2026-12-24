/* voc_compare frames.bin out.wav : (1) the radio's stepped decode (voc.c, xombe in half-frame steps) vs xombe's
 * whole-frame decoder, (2) streaming render via voc_block
 * with frames arriving 3 per 60 ms (as from the DSP), written to a 48 kHz WAV. */
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include "../vocoder/voc.h"
#include "ambe_xo.h"
extern int m_rand_const;
static void wav_hdr(FILE *f, long n, int sr)
{
    uint32_t data = n * 2, riff = 36 + data, s = sr, br = sr * 2, s16 = 16; uint16_t pcm = 1, ch = 1, ba = 2, bps = 16;
    fseek(f, 0, SEEK_SET); fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&s16, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&s, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bps, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}
int main(int argc, char **argv)
{
    static unsigned char rec[2000][98];
    FILE *in = fopen(argv[1], "rb"); int nf = 0;
    while (nf < 2000 && fread(rec[nf], 1, 98, in) == 98) nf++;
    /* (1) deterministic comparison */
    m_rand_const = 1; voc_test_deterministic = 1;
    voc_init();
    double sig = 0, err = 0, maxe = 0;
    for (int f = 0; f < nf; f++) {
        char fr1[4][24], fr2[4][24]; float a[160], b[160]; int16_t s[160];
        for (int i = 0; i < 96; i++) ((char *)fr1)[i] = ((char *)fr2)[i] = rec[f][2 + i];
        ambe_xo_pcm(fr1, s);
        for (int n = 0; n < 160; n++) a[n] = s[n];
        voc_test_frame(fr2, b);
        for (int n = 0; n < 160; n++) b[n] *= 2.0f;      /* voc.c OUT_GAIN */
        for (int n = 0; n < 160; n++) { double dd = a[n] - b[n]; sig += a[n] * a[n]; err += dd * dd; if (fabs(dd) > maxe) maxe = fabs(dd); }
    }
    printf("deterministic check over %d frames: SNR %.1f dB, max abs diff %.4g (signal rms %.4g)\n", nf, 10 * log10(sig / (err + 1e-30)), maxe, sqrt(sig / (nf * 160.0)));
    /* (2) streaming with real randomness */
    m_rand_const = 0; voc_test_deterministic = 0; voc_init();
    FILE *out = fopen(argv[2], "wb"); wav_hdr(out, 0, 48000); long ns = 0; int f = 0, active_blocks = 0;
    for (long blk = 0; blk < (long)nf / 3 * 120 + 400; blk++) {
        if (blk % 120 == 25 && f < nf) for (int k = 0; k < 3 && f < nf; k++, f++) {
            char fr[4][24]; for (int i = 0; i < 96; i++) ((char *)fr)[i] = rec[f][2 + i]; voc_push_frame(fr); }
        int16_t o[24]; active_blocks += voc_block(o, blk % 60 == 26);   /* simulate burst-decode blocks */
        fwrite(o, 2, 24, out); ns += 24;
    }
    wav_hdr(out, ns, 48000); fclose(out);
    printf("streaming: frames in %u prepared %u silent %u underruns %u errs2 sum %u, active %.1f s of %.1f s\n",
           voc_stats.frames_in, voc_stats.frames_prepared, voc_stats.frames_silent, voc_stats.underruns, voc_stats.errs2_sum,
           active_blocks / 2000.0, ns / 48000.0);
    return 0;
}
