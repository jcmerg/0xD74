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
