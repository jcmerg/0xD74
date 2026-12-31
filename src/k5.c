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
    for (s = 0; s < 16; s++) k->m[s] = s ? 0x2000 : 0;
}

/* two 16-bit numbers in a word: the DSP's own instructions, plain C on the host */
#ifdef __TMS320C6X__
#define ADD2(a, b)   _add2(a, b)
#define MIN2(a, b)   _min2(a, b)
#define CMPGT2(a, b) _cmpgt2(a, b)
#define PACK2(h, l)  _pack2(h, l)
#define PACKH2(h, l) _packh2(h, l)
#else
#define LO(a) ((int16_t)(a))
#define HI(a) ((int16_t)((uint32_t)(a) >> 16))
static int PACK2(int h, int l) { return (int)((uint32_t)h << 16 | (uint16_t)l); }
static int PACKH2(int h, int l) { return PACK2(HI(h), HI(l)); }
static int ADD2(int a, int b) { return PACK2(HI(a) + HI(b), LO(a) + LO(b)); }
static int MIN2(int a, int b) { return PACK2(HI(a) < HI(b) ? HI(a) : HI(b), LO(a) < LO(b) ? LO(a) : LO(b)); }
static int CMPGT2(int a, int b) { return (HI(a) > HI(b)) << 1 | (LO(a) > LO(b)); }
#endif

/* States 2j and 2j + 1 lead to j (bit 0) and j + 8 (bit 1), and both generators hold D^4 and the bit itself: the second
   predecessor and the second successor have the opposite coded bits, so cost 3 - c for c. Four states at a time:
   w0, w1 = old metrics 2j..2j+3, ca / cb = the costs of j, j + 1 from the first / second predecessor.
   Metrics fit 16 bits: K5_MAXSTEPS * 2 * K5_Q + the start's 0x2000 < 32768 */
#define ACS(w0, w1, ca, cb, n0, n8, sh) do { \
        int e_ = PACK2(w1, w0), o_ = PACKH2(w1, w0); \
        int a_ = ADD2(e_, ca), b_ = ADD2(o_, cb), c_ = ADD2(e_, cb), g_ = ADD2(o_, ca); \
        n0 = MIN2(a_, b_); n8 = MIN2(c_, g_); \
        d |= CMPGT2(a_, b_) << (sh) | CMPGT2(c_, g_) << ((sh) + 8); \
    } while (0)

K5_COLD int k5_run(k5_dec_t *k, const uint8_t *soft, int max_steps)
{
    const uint8_t *restrict sp = soft + 2 * k->i;
    uint16_t *restrict dp = k->dec + k->i;
    int m0, m1, m2, m3, m4, m5, m6, m7, i, n = k->n - k->i;
    if (n > max_steps) n = max_steps;
    if (n > 0) k5_touch(dp, 2 * n);
    m0 = PACK2(k->m[1], k->m[0]); m1 = PACK2(k->m[3], k->m[2]); m2 = PACK2(k->m[5], k->m[4]); m3 = PACK2(k->m[7], k->m[6]);
    m4 = PACK2(k->m[9], k->m[8]); m5 = PACK2(k->m[11], k->m[10]); m6 = PACK2(k->m[13], k->m[12]); m7 = PACK2(k->m[15], k->m[14]);
    for (i = 0; i < n; i++) {
        int s0 = sp[2 * i], s1 = sp[2 * i + 1], d = 0;
        int c0 = s0 + s1, c1 = s0 + K5_Q - s1, c2 = 2 * K5_Q - c1, c3 = 2 * K5_Q - c0;
        int p20 = PACK2(c2, c0), p13 = PACK2(c1, c3), p31 = PACK2(c3, c1), p02 = PACK2(c0, c2);
        int n0, n1, n2, n3, n4, n5, n6, n7;
        ACS(m0, m1, p20, p13, n0, n4, 0);
        ACS(m2, m3, p31, p02, n1, n5, 2);
        ACS(m4, m5, p31, p02, n2, n6, 4);
        ACS(m6, m7, p20, p13, n3, n7, 6);
        dp[i] = (uint16_t)d;
        m0 = n0; m1 = n1; m2 = n2; m3 = n3; m4 = n4; m5 = n5; m6 = n6; m7 = n7;
    }
#define UNP(w, j) k->m[j] = (int16_t)(w); k->m[(j) + 1] = (w) >> 16
    UNP(m0, 0); UNP(m1, 2); UNP(m2, 4); UNP(m3, 6); UNP(m4, 8); UNP(m5, 10); UNP(m6, 12); UNP(m7, 14);
#undef UNP
    if (n > 0) k->i += n;
    return k->i >= k->n;
}

K5_COLD int k5_end(k5_dec_t *k, uint8_t *out, int nbits)
{
    int i, s = 0;                                /* trace back from state 0 */
    k5_touch(out, nbits);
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
