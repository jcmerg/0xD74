/*
 * Rate 1/2, constraint length 5 convolutional code shared by NXDN, YSF and M17:
 *   g1 = 1 + D^3 + D^4 (0x19), g2 = 1 + D + D^2 + D^4 (0x17), g1 output first.
 * Soft-decision Viterbi decoder (known start state 0, tail-terminated) and encoder.
 * Freestanding C99 (host + C674x).
 */
#ifndef K5_H
#define K5_H
#include <stdint.h>

#define K5_Q     14              /* soft value range: 0 = certain 0, K5_Q = certain 1 */
#define K5_ERASE (K5_Q / 2)      /* punctured / unknown */
#define K5_MAXSTEPS 400

/* the DSP's L1D cache takes in a line on reads only: a write to memory that is not in it goes to the DDR, about 20 cycles
   each (measured 2026-12-31). Read a buffer's lines once before filling it */
static inline void k5_touch(const void *p, int n)
{
#ifdef __TMS320C6X__
    const volatile uint8_t *q = (const volatile uint8_t *)p;
    int i;
    for (i = 0; i < n; i += 64) (void)q[i];
    (void)q[n - 1];
#else
    (void)p; (void)n;
#endif
}

/* soft bits of a 4FSK symbol (normalised to +-1/+-3): _h first bit = sign (1 = negative), _l second = outer. The slopes are per
   mode; steep ones are right for an FM discriminator's noise, whose clicks are loud but not sure (test/rx_gain_test.c) */
static inline int k5_clip(float x)            /* 0..K5_Q, rounded; the comparisons in integers: cheaper on the DSP */
{
    int i = (int)(x + 0.5f);
    i = i < 0 ? 0 : i;
    return i > K5_Q ? K5_Q : i;
}
static inline int k5_soft_h(float v, float sl) { return k5_clip((float)K5_ERASE * (1.0f - sl * v)); }
static inline int k5_soft_l(float v, float sl) { return k5_clip((float)K5_ERASE * (1.0f + sl * ((v < 0 ? -v : v) - 2.0f))); }

/* encode n bits (one per byte) -> 2n coded bits (one per byte) */
void k5_encode(const uint8_t *in, int n, uint8_t *out);
/* decode nsteps symbol pairs soft[2*i], soft[2*i+1]; the trellis must end in state 0 (4 tail bits
   included in nsteps); writes the first nbits decoded bits (one per byte); returns the path metric */
int  k5_decode(const uint8_t *soft, int nsteps, uint8_t *out, int nbits);

/* the same decode split into pieces (bounded DSP time per call); one k5_dec_t per concurrent decode:
     k5_begin(k, nsteps); while (!k5_run(k, soft, chunk)) ...; k5_end(k, out, nbits) */
typedef struct {
    int32_t  m[16];
    int      i, n;
    uint16_t dec[K5_MAXSTEPS];   /* survivor bits: bit ns = dropped D^4 of the winner */
} k5_dec_t;
void k5_begin(k5_dec_t *k, int nsteps);
int  k5_run(k5_dec_t *k, const uint8_t *soft, int max_steps);   /* 1 when all nsteps are done */
int  k5_end(k5_dec_t *k, uint8_t *out, int nbits);              /* traceback; returns the path metric */

#endif
