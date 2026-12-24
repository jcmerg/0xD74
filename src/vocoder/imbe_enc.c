/*
 * IMBE 7200x4400 parameter encoder and frame FEC, see imbe_enc.h.
 *
 * Quantization follows the IMBE bit allocation that imbe.c decodes (TIA-102.BABA, tables in imbe_tab.c):
 * b0 pitch, b1 voicing (one bit per 3 harmonics), b2 gain (nonuniform, imbe_gain), b3..b7 the
 * PRBA DCT coefficients G2..G6 (uniform), b8.. the higher-order block DCT coefficients (uniform, step =
 * quantstep x standdev). Each uniform quantizer is mid-rise: value = step * (q - 2^(n-1) + 0.5).
 *
 * Freestanding C99 (host + C674x).
 */
#include "mini_libc.h"
#include "imbe_enc.h"

#ifndef IMBE_ENC_COLD
#define IMBE_ENC_COLD
#endif

#define LOG2_FLOOR (-8.0f)          /* log2 magnitude for silent harmonics */

const char imbe_null[88] = {
    0,0,0,0,0,1,0,0, 0,0,0,0,1,1,0,0, 1,1,1,1,1,1,0,1, 0,1,1,1,1,0,1,1, 1,1,1,1,1,0,1,1, 0,1,1,1,1,1,0,1,
    1,1,1,1,0,0,1,0, 0,1,1,1,1,0,1,1, 0,0,1,1,1,1,0,1, 1,0,0,1,1,1,1,0, 0,1,0,0,0,1,0,1 };

IMBE_ENC_COLD void imbe_enc_init(imbe_enc_t *e)
{
    int i;
    char *p = (char *)e;
    for (i = 0; i < (int)sizeof *e; i++) p[i] = 0;
    imbe_parms_init(&e->hist);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

IMBE_ENC_COLD void imbe_enc_begin(imbe_enc_t *e, float w0s, int Ls, const int *Vs, const float *Ms, float gain)
{
    float m[57], w0q, ev[12], eu[12], pred[57];
    int b0, L, K, l, b;

    /* pitch: w0 = 4 pi / (b0 + 39.5), b0 0..207 (every code gives 9..56 harmonics) */
    b0 = w0s > 0.0f ? (int)((4.0f * (float)M_PI) / w0s - 39.5f + 0.5f) : 207;
    b0 = clampi(b0, 0, 207);
    w0q = (4.0f * (float)M_PI) / ((float)b0 + 39.5f);
    L = imbe_harmonics(b0);
    K = imbe_bands(L);
    e->b0 = b0; e->Lq = L; e->K = K;

    /* source model sampled on the IMBE harmonic grid; voicing by energy per band (3 harmonics, the last band
       takes the rest) */
    for (b = 0; b < 12; b++) ev[b] = eu[b] = 0.0f;
    for (l = 1; l <= L; l++) {
        int ls = Ls > 0 && w0s > 0.0f ? (int)(mi_divf((float)l * w0q, w0s) + 0.5f) : 1;
        ls = clampi(ls, 1, Ls > 0 ? Ls : 1);
        m[l] = Ls > 0 ? gain * Ms[ls] : 0.0f;
        b = (l - 1) / 3; if (b > K - 1) b = K - 1;
        if (Ls > 0 && Vs[ls]) ev[b] += m[l] * m[l] + 1e-12f; else eu[b] += m[l] * m[l];
    }
    for (b = 0; b < 12; b++) e->vb[b] = (unsigned char)(b < K && ev[b] > 0.0f && ev[b] >= eu[b]);

    /* prediction from the last frame's decoded model (eqs 75-79, as imbe_decode_parms) */
    imbe_predict(&e->hist, L, pred);
    for (l = 1; l <= L; l++) {
        float a = m[l] > 0.0f ? mi_logf(m[l]) * 1.44269504f : LOG2_FLOOR;
        if (a < LOG2_FLOOR) a = LOG2_FLOOR;
        e->T[l] = a - pred[l];
    }
}

/* uniform mid-rise quantizer: n bits, value = step * (q - 2^(n-1) + 0.5) */
static int uq(float x, float step, int n)
{
    int h = 1 << (n - 1);
    float f = mi_divf(x, step) + (float)h;
    int q = f < 0.0f ? -1 : (int)f;
    return clampi(q, 0, 2 * h - 1);
}

static void put_bits(char bb[58][12], int row, int v, int n)
{
    int j;
    for (j = 0; j < n; j++) bb[row][j] = (char)((v >> j) & 1);
}

IMBE_ENC_COLD void imbe_enc_quant(imbe_enc_t *e, char d[88])
{
    char bb[58][12];
    float C[7][11], R[7], G[7];
    const int L = e->Lq;
    const uint8_t *nb = imbe_alloc(L);
    uint8_t o[79][2];
    int i, j, k, l, m, best;

    for (i = 0; i < 58; i++) for (j = 0; j < 12; j++) bb[i][j] = 0;

    /* 0xD74: mi_cosf and mi_divf (m_inline.h) in the loops: no helper calls, which could share L1P lines with this
       function (the same results) */
    /* block DCTs of the residual: C[i][k] = 1/J sum_j T_j cos(pi (k-1) (j-0.5) / J); cos((j-0.5) th) by the
       Chebyshev recurrence */
    l = 1;
    for (i = 1; i <= 6; i++) {
        int J = imbe_block_len(L, i - 1);
        for (k = 1; k <= J; k++) {
            float th = mi_divf((float)M_PI * (float)(k - 1), (float)J), c2 = 2.0f * mi_cosf(th);
            float cprev = mi_cosf(0.5f * th), ccur = cprev, s = 0.0f;   /* cos(-th/2), cos(th/2) */
            for (j = 1; j <= J; j++) {
                float cn;
                s += e->T[l + j - 1] * ccur;
                cn = c2 * ccur - cprev; cprev = ccur; ccur = cn;
            }
            C[i][k] = mi_divf(s, (float)J);
        }
        R[i] = C[i][1];
        l += J;
    }
    /* PRBA vector: G[m] = 1/6 sum_i R_i cos(pi (m-1) (i-0.5) / 6) */
    for (m = 1; m <= 6; m++) {
        float s = 0.0f;
        for (i = 1; i <= 6; i++) s += R[i] * mi_cosf(mi_divf((float)M_PI * (float)(m - 1) * ((float)i - 0.5f), 6.0f));
        G[m] = mi_divf(s, 6.0f);
    }

    /* b1 voicing: band 0 (harmonics 1..3) in the top bit */
    for (k = 0; k < e->K; k++) bb[1][e->K - 1 - k] = (char)e->vb[k];
    /* b2 gain: nearest entry of the nonuniform table */
    best = 0;
    for (k = 1; k < 64; k++) {
        float dk = imbe_gain[k] - G[1], db = imbe_gain[best] - G[1];
        if (dk * dk < db * db) best = k;
    }
    put_bits(bb, 2, best, 6);
    /* b3..b7: G2..G6 */
    for (i = 2; i <= 6; i++) {
        int n = nb[i - 2];
        put_bits(bb, i + 1, uq(G[i], imbe_prba_step(i, n), n), n);
    }
    /* b8..b(L+1): higher-order coefficients, block by block */
    m = 8;
    for (i = 1; i <= 6; i++)
        for (k = 2; k <= imbe_block_len(L, i - 1); k++) {
            int n = nb[m - 3];
            if (n) put_bits(bb, m, uq(C[i][k], imbe_hoc_step(k, n), n), n);
            m++;
        }

    /* pack (inverse of imbe_decode_parms' unpacking) */
    for (i = 0; i < 6; i++) d[i] = (char)((e->b0 >> (7 - i)) & 1);
    d[85] = (char)((e->b0 >> 1) & 1);
    d[86] = (char)(e->b0 & 1);
    d[87] = 0;
    imbe_bit_order(L, o);
    for (i = 0; i < 79; i++) d[6 + i] = bb[o[i][0]][o[i][1]];
}

IMBE_ENC_COLD void imbe_enc_update(imbe_enc_t *e, const char d[88])
{
    imbe_parms_t cur;
    if (imbe_decode_parms(d, &cur, &e->hist) == 0) e->hist = cur;
    e->n_frames++;
}

IMBE_ENC_COLD void imbe_enc_frame(imbe_enc_t *e, float w0, int L, const int *Vl, const float *Ml, float gain, char d[88])
{
    imbe_enc_begin(e, w0, L, Vl, Ml, gain);
    imbe_enc_quant(e, d);
    imbe_enc_update(e, d);
}

/* ---- FEC: Golay(23,12) parity rows of the generator polynomial 0xC75, Hamming(15,11) checks as imbe.c ---- */
static const uint16_t golay_g[12] = { 0x63a, 0x31d, 0x7b4, 0x3da, 0x1ed, 0x6cc, 0x366, 0x1b3, 0x6e3, 0x54b, 0x49f, 0x475 };
static const uint16_t hamming_g[4] = { 0x7f08, 0x78e4, 0x66d2, 0x55b1 };

static int parity16(unsigned v) { v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return (int)(v & 1); }

IMBE_ENC_COLD void imbe_fec_encode(const char d[88], char fr[8][23])
{
    int r, i, j, k = 0;
    unsigned pr;
    for (r = 0; r < 4; r++) {                    /* Golay(23,12): data cols 22..11, parity 10..0 */
        unsigned u = 0, p = 0, blk;
        for (i = 0; i < 12; i++) u = (u << 1) | (unsigned)(d[k++] & 1);
        for (i = 0; i < 12; i++) if ((u >> (11 - i)) & 1) p ^= golay_g[i];
        blk = (u << 11) | p;
        for (j = 0; j < 23; j++) fr[r][j] = (char)((blk >> j) & 1);
    }
    for (r = 4; r < 7; r++) {                    /* Hamming(15,11): data cols 14..4, parity 3..0 */
        unsigned u = 0, blk;
        for (i = 0; i < 11; i++) u = (u << 1) | (unsigned)(d[k++] & 1);
        blk = u << 4;
        for (i = 0; i < 4; i++) blk |= (unsigned)parity16(blk & hamming_g[i] & 0x7ff0u) << (3 - i);
        for (j = 0; j < 15; j++) fr[r][j] = (char)((blk >> j) & 1);
        for (j = 15; j < 23; j++) fr[r][j] = 0;
    }
    for (j = 6; j >= 0; j--) fr[7][j] = d[k++];
    for (j = 7; j < 23; j++) fr[7][j] = 0;
    /* PN whitening of c1..c6, seeded by c0's data bits */
    pr = 0;
    for (j = 22; j >= 11; j--) pr = (pr << 1) | (unsigned)fr[0][j];
    pr = (16u * pr) & 0xFFFFu;
    for (r = 1; r < 7; r++)
        for (j = (r < 4 ? 22 : 14); j >= 0; j--) {
            pr = (173u * pr + 13849u) & 0xFFFFu;
            fr[r][j] ^= (char)(pr >> 15);
        }
}
