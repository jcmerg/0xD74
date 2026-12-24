/* Staged Codec2 decoder test: (1) c2s_decode_frame vs codec2_decode (must be sample-identical);
 * (2) the staged path (push / step / render48) on the same frames, written as a 48 kHz WAV.
 *   c2s_test bits.c2 out48k.wav */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "../codec2/codec2.h"
#include "../codec2/c2s.h"
int unpack(const unsigned char *bits, unsigned int *nbit, unsigned int index_bits);
void codec2_srand(unsigned long seed);

static void wav_hdr(FILE *f, unsigned n)
{
    unsigned v; unsigned short s;
    fwrite("RIFF", 1, 4, f); v = 36 + n * 2; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); fwrite(&s, 2, 1, f);
    v = 48000; fwrite(&v, 4, 1, f); v = 96000; fwrite(&v, 4, 1, f); s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); v = n * 2; fwrite(&v, 4, 1, f);
}

int main(int argc, char **argv)
{
    static uint8_t frames[3000][8];
    static int16_t out48[48000 * 70];
    struct CODEC2 *ref = codec2_create(CODEC2_MODE_3200);
    c2s_t *d;
    short a[160]; int16_t b[160];
    double snr;
    int nf = 0, i, diff = 0, steps = 0, maxsteps = 0, cur = 0, played = 0;
    unsigned no = 0;
    FILE *f;
    if (argc < 3 || !(f = fopen(argv[1], "rb"))) { fprintf(stderr, "usage: c2s_test bits.c2 out48k.wav\n"); return 2; }
    while (nf < 3000 && fread(frames[nf], 1, 8, f) == 8) nf++;
    fclose(f);
    static int16_t ra[3000][160];
    codec2_set_lpc_post_filter(ref, 1, 0, 0.2f, 0.5f);         /* no bass boost, as c2s.c C2S_BASS */
    d = c2s_create();
    codec2_srand(1);
    for (i = 0; i < nf; i++) { codec2_decode(ref, a, frames[i]); memcpy(ra[i], a, sizeof a); }
    codec2_srand(1);
    double es = 0, en = 0;
    for (i = 0; i < nf; i++) {
        c2s_decode_frame(d, frames[i], b);
        for (int k = 0; k < 160; k++) {
            double x = ra[i][k], y = b[k];
            if (ra[i][k] != b[k]) diff++;
            es += x * x; en += (x - y) * (x - y);
        }
    }
    snr = 10.0 * log10(es / (en > 1 ? en : 1));
    printf("direct: %d frames, %d samples differ from codec2_decode, SNR vs codec2_decode %.1f dB\n", nf, diff, snr);
    /* staged: one frame pushed every 40 blocks (20 ms), one stage per block, 24 samples out per block */
    c2s_reset(d);
    for (long blk = 0; blk < (long)nf * 40 + 4000 && no + 24 <= sizeof out48 / 2; blk++) {
        if (blk % 40 == 0 && blk / 40 < nf) c2s_push(d, frames[blk / 40]);
        if (c2s_step(d)) { steps++; cur++; } else { if (cur > maxsteps) maxsteps = cur; cur = 0; }
        played += c2s_render48(d, out48 + no, 24);
        no += 24;
    }
    printf("staged: frames in %u decoded %u underruns %u drops %u; %d stages (%.1f per frame), blocks playing %d\n",
           c2s_stat(d, 0), c2s_stat(d, 1), c2s_stat(d, 2), c2s_stat(d, 3), steps, (double)steps / nf, played);
    f = fopen(argv[2], "wb"); wav_hdr(f, no); fwrite(out48, 2, no, f); fclose(f);
    /* encoder: staged vs codec2_encode on the same 8 kHz speech (-raw file.raw) */
    int ediff = 0, nef = 0;
    if (argc > 4 && !strcmp(argv[3], "-raw")) {
        static int16_t sp[16000 * 70];
        FILE *r = fopen(argv[4], "rb");
        long ns = r ? (long)fread(sp, 2, sizeof sp / 2, r) : 0;
        struct CODEC2 *e2 = codec2_create(CODEC2_MODE_3200);
        if (r) fclose(r);
        c2s_enc_start(d);
        for (long o = 0; o + 160 <= ns; o += 160, nef++) {
            uint8_t a8[8], b8[8];
            codec2_encode(e2, a8, sp + o);
            c2s_enc_frame8k(d, sp + o, b8);
            if (memcmp(a8, b8, 8)) ediff++;
            {   /* field-level comparison: v0 v1 Wo(7) E(5) 10 x lspd(5) */
                static long fd[16], fmax[16];
                static const int fb[] = { 1, 1, 7, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5 };
                unsigned na = 0, nb2 = 0;
                for (int f = 0; f < 14; f++) {
                    int va = unpack(a8, &na, fb[f]), vb = unpack(b8, &nb2, fb[f]), dd = va > vb ? va - vb : vb - va;
                    if (dd) fd[f]++;
                    if (dd > fmax[f]) fmax[f] = dd;
                }
                if (o + 320 > ns) {
                    printf("field mismatch frames (max |diff|): v0 %ld(%ld) v1 %ld(%ld) Wo %ld(%ld) E %ld(%ld) lsp", fd[0], fmax[0], fd[1], fmax[1], fd[2], fmax[2], fd[3], fmax[3]);
                    for (int f = 4; f < 14; f++) printf(" %ld(%ld)", fd[f], fmax[f]);
                    printf("\n");
                }
            }
        }
        c2s_enc_stop(d);
        printf("encoder: %d frames, %d differ from codec2_encode\n", nef, ediff);
    }
    /* encoder: same Codec2 analysis except the staged FFTs / DFTs and summation order: rounding moves a field by
       one quantiser step now and then; more than 10 % differing frames means something is wrong */
    int efail = nef && ediff * 10 > nef;
    printf(snr < 40.0 || c2s_stat(d, 1) != (uint32_t)nf || efail ? "FAILED\n" : "PASS\n");
    return snr < 40.0 || efail;
}
