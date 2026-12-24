/* Direct AMBE+2 encoder checks.
 *   ./xe_test in8k.pcm [out8k.pcm]
 * 1. xombe's stepped encoder (enc/stepped.c) against xombe_enc_frame_bits, same configuration as xe.c: the bits
 *    must match frame for frame.
 * 2. xe.c as the DSP runs it: the 8 kHz input upsampled to 16 kHz, 8 samples and one encoder step per 0.5 ms
 *    block; counts frames, drops and steps per frame; out8k.pcm gets the frames decoded by xombe (for PESQ). */
#ifndef STEPS_PER_BLOCK
#define STEPS_PER_BLOCK 3
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "xombe.h"
#include "internal.h"
#include "enc/stepped.h"
#include "common/bits.h"
#include "../vocoder/xe.h"

static int16_t pcm[1 << 22];

int main(int argc, char **argv)
{
    FILE *in = argc > 1 ? fopen(argv[1], "rb") : 0, *fo = argc > 2 ? fopen(argv[2], "wb") : 0;
    int n, i, bad = 0, maxst = 0, fail = 0;
    static xombe_enc_mem m1, m2;
    static xombe_es es;
    static xombe_dec_mem dm;
    xombe_enc_cfg c;
    xombe_enc *e1, *e2;
    if (!in) { fprintf(stderr, "usage: xe_test in8k.pcm [out8k.pcm]\n"); return 2; }
    n = (int)(fread(pcm, 2, sizeof pcm / 2, in) / 160);

    xombe_enc_cfg_default(&c);
    c.ns = 1; c.tones = 0; c.dmr_quant = XOMBE_ENC_QUANT_OPEN;
    e1 = xombe_enc_init(&m1, &c);
    memset(&m2, 0xA5, sizeof m2);              /* the D-STAR part is never used: garbage must not matter */
    e2 = xombe__enc_init_dmr_open(&m2, &c);
    xombe__es_init(&es, e2);
    for (i = 0; i < n + XOMBE_ENC_DELAY; i++) {
        uint8_t b1[7], b2[7];
        int r1 = xombe_enc_frame_bits(e1, i < n ? pcm + 160 * i : NULL, NULL, b1, NULL), r2;
        xombe__es_start(&es, i < n ? pcm + 160 * i : NULL);
        while (!(r2 = xombe__es_step(&es, b2))) ;
        if (es.steps > maxst) maxst = es.steps;
        if ((r1 == 1) != (r2 == 1) || memcmp(b1, b2, 7)) { if (bad < 5) printf("frame %d differs\n", i); bad++; }
    }
    printf("stepped vs xombe_enc_frame_bits: %d frames, %d differ, max %d steps a frame, state %zu bytes\n",
           n + XOMBE_ENC_DELAY, bad, maxst, xombe__enc_dmr_open_size());
    fail |= bad != 0;

    {   /* xe.c, one block = 8 samples at 16 kHz + up to STEPS_PER_BLOCK steps (the DSP runs steps while a cycle budget
           lasts, dsp/hook.c xe_tx_block) */
        xombe_dec *d = xombe_dec_init(&dm, XOMBE_DMR);
        long blocks = (long)n * 40 + 400, b;
        int frames = 0, delay = 0, steps = 0, maxsteps = 0, kind;
        char ad[49];
        xe_init();
        for (b = 0; b < blocks; b++) {
            float x[8];
            long s0 = b * 4;
            int k, r;
            for (k = 0; k < 8; k++) {                 /* linear 2x upsampling of the 8 kHz input */
                long j = s0 + k / 2;
                float a = j < (long)n * 160 ? pcm[j] : 0.0f, z = j + 1 < (long)n * 160 ? pcm[j + 1] : 0.0f;
                x[k] = ((k & 1) ? 0.5f * (a + z) : a) * (1.0f / 32768.0f);
            }
            xe_pcm16k(x, 8, 32768.0f);
            for (int t = 0; t < STEPS_PER_BLOCK; t++) {
            r = xe_step(ad, &kind);
            if (r == XE_IDLE) break;
            if (r == XE_BUSY) steps++;
            else if (r == XE_VOICE || r == XE_DELAY) {
                steps++;
                if (steps > maxsteps) maxsteps = steps;
                steps = 0;
                if (r == XE_DELAY) delay++;
                else {
                    uint8_t d49[49], by[7];
                    int16_t out[160];
                    for (k = 0; k < 49; k++) d49[k] = (uint8_t)ad[k];
                    xombe__pack49(d49, by);
                    frames++;
                    xombe_dec_frame_bits(d, by, 0, out);
                    if (fo) fwrite(out, 2, 160, fo);
                }
                break;                                /* a frame done: the next one waits for the next block */
            }
            }
        }
        printf("xe: %d frames, %d delay, %u dropped, max %d steps a frame (up to %d steps per block, 40 blocks a frame)\n",
               frames, delay, xe_dropped(), maxsteps, STEPS_PER_BLOCK);
        fail |= xe_dropped() != 0 || maxsteps > 40 * STEPS_PER_BLOCK || frames + delay < n;
    }
    printf("%s\n", fail ? "FAIL" : "PASS");
    return fail;
}
