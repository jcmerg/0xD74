/* P25 TX voice: the two ways to an MBE model for the IMBE re-quantizer, decoded back by the radio's own P25 path.
 *   ./p25_voice_cmp in8k.pcm dstar_ring.bin out_xc48.raw out_xe48.raw
 * xc: the stock D-STAR frames of the speech (ring.bin: 9-byte ring frames) through the transcoder's model mode
 * xe: the speech itself (8 kHz, upsampled to 16 kHz as the mic stream) through the direct encoder's model mode
 * Both -> imbe_enc_frame -> voc_push_imbe -> voc_block (48 kHz s16 raw out), one frame per 40 blocks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../vocoder/voc.h"
#include "../vocoder/imbe_enc.h"
#include "../vocoder/xc.h"
#include "../vocoder/xe.h"

static int16_t pcm[1 << 22];

static void play(imbe_enc_t *ie, int voice, float w0, int L, const int *Vl, const float *Ml, FILE *fo)
{
    char d[88];
    int16_t out[24];
    int b;
    if (voice) imbe_enc_frame(ie, w0, L, Vl, Ml, 1.0f, d);
    else memcpy(d, imbe_null, 88);
    voc_push_imbe(d, 0);
    for (b = 0; b < 40; b++) { voc_block(out, 0); fwrite(out, 2, 24, fo); }
}

int main(int argc, char **argv)
{
    FILE *in, *rg, *fa, *fb;
    int n, i, frames = 0, voiced = 0;
    static imbe_enc_t ie;
    if (argc < 5) { fprintf(stderr, "usage: p25_voice_cmp in8k.pcm ring.bin out_xc48.raw out_xe48.raw\n"); return 2; }
    in = fopen(argv[1], "rb"); rg = fopen(argv[2], "rb"); fa = fopen(argv[3], "wb"); fb = fopen(argv[4], "wb");
    if (!in || !rg || !fa || !fb) return 2;
    n = (int)(fread(pcm, 2, sizeof pcm / 2, in) / 160);
    voc_test_deterministic = 1;

    {   /* xc */
        unsigned char f9[9];
        char dd[49];
        voc_init(); imbe_enc_init(&ie);
        xc_init(); xc_set_model_only(1);
        while (fread(f9, 1, 9, rg) == 9) {
            int r = xc_frame(f9, dd);
            const xc_model_t *m = xc_model();
            play(&ie, r == XC_MODEL, m->w0, m->L, m->Vl, m->Ml, fa);
            frames++; voiced += r == XC_MODEL;
        }
        printf("xc: %d frames, %d voiced\n", frames, voiced);
    }
    {   /* xe, block-paced like the DSP */
        long blocks = (long)n * 40 + 400, b;
        char dd[49];
        int kind;
        frames = voiced = 0;
        voc_init(); imbe_enc_init(&ie);
        xe_set_model_only(1); xe_init();
        for (b = 0; b < blocks; b++) {
            float x[8];
            int k, r;
            for (k = 0; k < 8; k++) {
                long j = b * 4 + k / 2;
                float a = j < (long)n * 160 ? pcm[j] : 0.0f, z = j + 1 < (long)n * 160 ? pcm[j + 1] : 0.0f;
                x[k] = ((k & 1) ? 0.5f * (a + z) : a) * (1.0f / 32768.0f);
            }
            xe_pcm16k(x, 8, 32768.0f);
            r = xe_step(dd, &kind);
            if (r == XE_MODEL || r == XE_SILENCE) {
                const xe_model_t *m = xe_model();
                play(&ie, r == XE_MODEL, m->w0, m->L, m->Vl, m->Ml, fb);
                frames++; voiced += r == XE_MODEL;
            }
        }
        printf("xe: %d frames, %d voiced, %u dropped\n", frames, voiced, xe_dropped());
    }
    return 0;
}
