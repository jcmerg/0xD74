/* Host tests: AMBE+2 (DMR / YSF DN / NXDN) frames through xombe, as on the radio (voc.c).
 *   ambe_xo_air(fr, air9)      the receivers' [4][24] frame (DSD layout) -> the 72-bit air frame xombe takes
 *   ambe_xo_bits(fr, d)        FEC: -> 49 voice bits (one per char), returns the corrected bits
 *   ambe_xo_pcm(fr, pcm)       decode to 160 samples at 8 kHz (one decoder, state kept across calls) */
#ifndef AMBE_XO_H
#define AMBE_XO_H
#include <stdint.h>
#include "xombe.h"

/* DMR's AMBE interleave (DSD, ISC licence, as dmr_rx.c): air dibit i went to fr[W][X] (high bit) and fr[Y][Z] */
static const signed char xo_rW[36] = {0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2};
static const signed char xo_rX[36] = {23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4};
static const signed char xo_rY[36] = {0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3};
static const signed char xo_rZ[36] = {5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0};

static inline void ambe_xo_air(char fr[4][24], uint8_t air[XOMBE_FRAME_BYTES])
{
    int i;
    for (i = 0; i < XOMBE_FRAME_BYTES; i++) air[i] = 0;
    for (i = 0; i < 36; i++) {
        if (fr[(int)xo_rW[i]][(int)xo_rX[i]]) air[(2 * i) >> 3] |= (uint8_t)(0x80 >> ((2 * i) & 7));
        if (fr[(int)xo_rY[i]][(int)xo_rZ[i]]) air[(2 * i + 1) >> 3] |= (uint8_t)(0x80 >> ((2 * i + 1) & 7));
    }
}

static inline int ambe_xo_bits(char fr[4][24], char d[49])
{
    static xombe_fec fec;
    static int init;
    uint8_t air[XOMBE_FRAME_BYTES], bits[XOMBE_BITS_BYTES];
    xombe_fec_stats st;
    int i;
    if (!init) { xombe_fec_init(&fec, XOMBE_DMR); init = 1; }
    ambe_xo_air(fr, air);
    xombe_fec_decode(&fec, air, bits, &st);
    for (i = 0; i < 49; i++) d[i] = (char)((bits[i >> 3] >> (7 - (i & 7))) & 1);
    return st.eps_t;
}

static inline void ambe_xo_pcm(char fr[4][24], int16_t pcm[160])
{
    static xombe_dec_mem mem;
    static xombe_dec *dec;
    uint8_t air[XOMBE_FRAME_BYTES];
    if (!dec) dec = xombe_dec_init(&mem, XOMBE_DMR);
    ambe_xo_air(fr, air);
    xombe_dec_frame(dec, air, 0, pcm);
}
#endif
