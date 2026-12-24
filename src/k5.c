/*
 * K=5 r=1/2 convolutional code, see k5.h.
 *
 * State s holds the last four input bits: bit 3 = newest (D), bit 0 = oldest (D^4).
 * Input b from state s -> next state (s >> 1) | (b << 3),
 *   g1 = b ^ D3 ^ D4, g2 = b ^ D1 ^ D2 ^ D4.
 */
#include "k5.h"

#ifndef K5_COLD
#ifdef __TMS320C6X__
#define K5_COLD __attribute__((section(".ddrtext"), noinline))
#define K5_DATA __attribute__((section(".ddrbss")))
#else
#define K5_COLD
#define K5_DATA
#endif
#endif

static uint8_t out_g1[32], out_g2[32];     /* [state << 1 | b] */
static uint8_t bm_a[16], bm_b[16];         /* next state ns: branch-cost index from predecessors pa / pb */
static int k5_ready;
static k5_dec_t one K5_DATA;               /* k5_decode() */

K5_COLD static void k5_tables(void)
{
    int s, b;
    for (s = 0; s < 16; s++)
        for (b = 0; b < 2; b++) {
            int d1 = (s >> 3) & 1, d2 = (s >> 2) & 1, d3 = (s >> 1) & 1, d4 = s & 1;
            out_g1[(s << 1) | b] = (uint8_t)(b ^ d3 ^ d4);
            out_g2[(s << 1) | b] = (uint8_t)(b ^ d1 ^ d2 ^ d4);
        }
    for (s = 0; s < 16; s++) {
        int b = s >> 3, pa = (s << 1) & 0xF, pb = pa | 1;
        bm_a[s] = (uint8_t)(out_g1[(pa << 1) | b] << 1 | out_g2[(pa << 1) | b]);
        bm_b[s] = (uint8_t)(out_g1[(pb << 1) | b] << 1 | out_g2[(pb << 1) | b]);
    }
    k5_ready = 1;
}

K5_COLD void k5_encode(const uint8_t *in, int n, uint8_t *out)
{
    int i, s = 0;
    if (!k5_ready) k5_tables();
    for (i = 0; i < n; i++) {
        int b = in[i] & 1;
        out[2 * i] = out_g1[(s << 1) | b];
        out[2 * i + 1] = out_g2[(s << 1) | b];
        s = (s >> 1) | (b << 3);
    }
}

K5_COLD void k5_begin(k5_dec_t *k, int nsteps)
{
    int s;
    if (!k5_ready) k5_tables();
    k->n = nsteps > K5_MAXSTEPS ? K5_MAXSTEPS : nsteps;
    k->i = 0;
    for (s = 0; s < 16; s++) k->m[s] = s ? 0x100000 : 0;
}

K5_COLD int k5_run(k5_dec_t *k, const uint8_t *soft, int max_steps)
{
    int32_t a[16], b[16], *old = a, *nw = b, *tp;
    int i = k->i, end = k->i + max_steps, ns;
    if (end > k->n) end = k->n;
    for (ns = 0; ns < 16; ns++) old[ns] = k->m[ns];
    for (; i < end; i++) {
        int s0 = soft[2 * i], s1 = soft[2 * i + 1];
        int32_t cost[4];
        uint32_t d = 0;
        cost[0] = s0 + s1; cost[1] = s0 + (K5_Q - s1); cost[2] = (K5_Q - s0) + s1; cost[3] = 2 * K5_Q - s0 - s1;
        for (ns = 0; ns < 16; ns++) {
            int pa = (ns << 1) & 0xF;
            int32_t ma0 = old[pa] + cost[bm_a[ns]], mb0 = old[pa | 1] + cost[bm_b[ns]];
            int x = mb0 < ma0;
            nw[ns] = x ? mb0 : ma0;
            d |= (uint32_t)x << ns;
        }
        k->dec[i] = (uint16_t)d;
        tp = old; old = nw; nw = tp;
    }
    for (ns = 0; ns < 16; ns++) k->m[ns] = old[ns];
    k->i = i;
    return i >= k->n;
}

K5_COLD int k5_end(k5_dec_t *k, uint8_t *out, int nbits)
{
    int i, s = 0;                                /* trace back from state 0 */
    for (i = k->n - 1; i >= 0; i--) {
        int b = s >> 3, x = (k->dec[i] >> s) & 1;
        if (i < nbits) out[i] = (uint8_t)b;
        s = ((s << 1) & 0xF) | x;
    }
    return k->m[0];
}

K5_COLD int k5_decode(const uint8_t *soft, int nsteps, uint8_t *out, int nbits)
{
    k5_begin(&one, nsteps);
    k5_run(&one, soft, K5_MAXSTEPS);
    return k5_end(&one, out, nbits);
}
