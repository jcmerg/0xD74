/*
 * IMBE 7200x4400 (P25 Phase 1 full rate) frame FEC and parameter decode for the TH-D74 DSP, after TIA-102.BABA.
 * The decoded model goes to xombe's synthesis (voc.c); the encoder (imbe_enc.c) runs this decoder for its
 * prediction history.
 *
 * FEC: c0..c3 Golay(23,12) (xombe's decoder, generator 0xC75), c4..c6 Hamming(15,11), c7 plain; c1..c6 whitened by
 * the PN sequence p(n) = 173 p(n-1) + 13849 mod 2^16, p(0) = 16 x c0's data bits, one bit (p >> 15) per code bit.
 *
 * Freestanding C99 (host + C674x).
 */
#include "mini_libc.h"
#include "imbe.h"

int xombe__golay23_decode(uint32_t received, uint32_t *codeword);   /* xombe (src/fec/golay.c) */

/* Hamming(15,11) parity checks: syndrome bit (3 - i) = parity of (word & ham_rows[i]); a single error at bit j
   gives column j of the four rows */
static const uint16_t ham_rows[4] = { 0x7f08, 0x78e4, 0x66d2, 0x55b1 };

static unsigned parity(unsigned v) { v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return v & 1u; }

int imbe_hamming1511(const char *in, char *out)
{
    unsigned w = 0, s = 0, c;
    int i, j, fixed = 0;
    for (j = 14; j >= 0; j--) w = (w << 1) | (unsigned)(in[j] & 1);
    for (i = 0; i < 4; i++) s |= parity(w & ham_rows[i]) << (3 - i);
    for (j = 0; s && j < 15; j++) {
        for (c = 0, i = 0; i < 4; i++) c |= ((ham_rows[i] >> j) & 1u) << (3 - i);
        if (c == s) { w ^= 1u << j; fixed = 1; break; }
    }
    for (j = 0; j < 15; j++) out[j] = (char)((w >> j) & 1);
    return fixed;
}

/* Golay(23,12) word -> corrected codeword; returns the corrected data bits (parity-bit corrections do not count:
   the frame-repeat threshold in voc.c is set on this count) */
static int golay(const char *b, uint32_t *cw)
{
    uint32_t w = 0, x;
    int j, e = 0;
    for (j = 22; j >= 0; j--) w = (w << 1) | (uint32_t)(b[j] & 1);
    xombe__golay23_decode(w, cw);
    for (x = (w ^ *cw) >> 11; x; x &= x - 1) e++;
    return e;
}

int imbe_ecc(char fr[8][23], char d[88], int *errs0)
{
    uint32_t cw;
    unsigned pn;
    int i, j, k = 0, errs, e;
    char out[15];

    e = golay(fr[0], &cw);
    for (j = 0; j < 23; j++) fr[0][j] = (char)((cw >> j) & 1);
    if (errs0) *errs0 = e;
    errs = e;
    pn = (16u * (cw >> 11)) & 0xFFFFu;
    for (i = 1; i < 7; i++)
        for (j = (i < 4 ? 22 : 14); j >= 0; j--) {
            pn = (173u * pn + 13849u) & 0xFFFFu;
            fr[i][j] ^= (char)(pn >> 15);
        }
    for (i = 0; i < 4; i++) {
        if (i) {
            errs += golay(fr[i], &cw);
            for (j = 0; j < 23; j++) fr[i][j] = (char)((cw >> j) & 1);
        }
        for (j = 11; j >= 0; j--) d[k++] = (char)((cw >> (11 + j)) & 1);
    }
    for (i = 4; i < 7; i++) {
        errs += imbe_hamming1511(fr[i], out);
        for (j = 0; j < 15; j++) fr[i][j] = out[j];
        for (j = 14; j >= 4; j--) d[k++] = out[j];
    }
    for (j = 6; j >= 0; j--) d[k++] = fr[7][j];
    return errs;
}

void imbe_parms_init(imbe_parms_t *p)
{
    int l;
    p->w0 = 0.09378f; p->L = 30; p->K = 10;
    for (l = 0; l < 57; l++) p->vl[l] = 0;
    for (l = 0; l < 58; l++) p->log2a[l] = 0.0f;
}

int imbe_harmonics(int b0)
{
    float w0 = (4.0f * (float)M_PI) / ((float)b0 + 39.5f);
    return (int)(0.9254f * (float)(int)((float)M_PI / w0 + 0.25f));
}

const uint8_t *imbe_alloc(int L)
{
    /* row L starts after rows 9..L-1 of l - 1 entries each */
    return imbe_alloc_tab + ((L - 9) * (L + 6)) / 2;
}

/* data bits d[6..84]: b2's top three bits, then the bits of b3..b(L+1) from the most significant level down (at
   each level the vectors in order), with b1 (voicing, top bit first) and b2's bits 2, 1 placed at d[48] (the start
   of the Hamming-coded part), and b2's bit 0 last */
void imbe_bit_order(int L, uint8_t o[79][2])
{
    const uint8_t *nb = imbe_alloc(L);
    int K = imbe_bands(L), top = 0, j = 0, s = 0, n, m;
    for (m = 0; m < L - 1; m++) if (nb[m] > top) top = nb[m];
    for (n = 5; n >= 3; n--) { o[j][0] = 2; o[j][1] = (uint8_t)n; j++; }
    for (n = top - 1; n >= 0; n--)
        for (m = 0; m < L - 1; m++) {
            if (nb[m] <= n) continue;
            if (s++ == 39) {
                int k;
                for (k = K - 1; k >= 0; k--) { o[j][0] = 1; o[j][1] = (uint8_t)k; j++; }
                o[j][0] = 2; o[j][1] = 2; j++;
                o[j][0] = 2; o[j][1] = 1; j++;
            }
            o[j][0] = (uint8_t)(m + 3); o[j][1] = (uint8_t)n; j++;
        }
    o[j][0] = 2; o[j][1] = 0;
}

void imbe_predict(imbe_parms_t *prev, int L, float pred[57])
{
    float rho = L <= 15 ? 0.4f : L <= 24 ? 0.03f * (float)L - 0.05f : 0.7f, mean = 0.0f, r = (float)prev->L / (float)L;
    int l;
    prev->log2a[0] = 0.0f;
    for (l = prev->L + 1; l <= L + 1 && l < 58; l++) prev->log2a[l] = prev->log2a[prev->L];
    for (l = 1; l <= L; l++) {
        float f = r * (float)l, dl;
        int k = (int)f;
        dl = f - (float)k;
        pred[l] = (1.0f - dl) * prev->log2a[k] + dl * prev->log2a[k + 1];
        mean += pred[l];
    }
    mean /= (float)L;
    for (l = 1; l <= L; l++) pred[l] = rho * (pred[l] - mean);
}

int imbe_decode_parms(const char *d, imbe_parms_t *cur, imbe_parms_t *prev)
{
    uint8_t o[79][2];
    uint16_t b[58];
    const uint8_t *nb;
    float G[7], R[7], C[11], pred[57];
    int b0, L, K, i, j, k, l, m;

    for (b0 = 0, i = 0; i < 6; i++) b0 = (b0 << 1) | (d[i] & 1);
    b0 = (b0 << 2) | ((d[85] & 1) << 1) | (d[86] & 1);
    if (b0 > 207) return 1;                       /* 216..219 silence, the rest invalid */
    L = imbe_harmonics(b0);
    if (L < 9 || L > 56) return 1;
    K = imbe_bands(L);
    nb = imbe_alloc(L);

    for (m = 0; m < 58; m++) b[m] = 0;
    imbe_bit_order(L, o);
    for (j = 0; j < 79; j++) b[o[j][0]] |= (uint16_t)((d[6 + j] & 1) << o[j][1]);

    cur->w0 = (4.0f * (float)M_PI) / ((float)b0 + 39.5f);
    cur->L = L; cur->K = K;
    for (l = 1; l <= L; l++) {                    /* band (l - 1) / 3, the last band takes the rest; band 0 = top bit */
        int band = (l - 1) / 3 < K - 1 ? (l - 1) / 3 : K - 1;
        cur->vl[l] = (uint8_t)((b[1] >> (K - 1 - band)) & 1);
    }

    /* PRBA vector G1..G6: gain (b2), G2..G6 (b3..b7); R = its 6-point inverse DCT */
    G[1] = imbe_gain[b[2] & 63];
    for (i = 2; i <= 6; i++) {
        int n = nb[i - 2];
        G[i] = imbe_prba_step(i, n) * ((float)b[i + 1] - (float)(1 << (n - 1)) + 0.5f);
    }
    for (i = 1; i <= 6; i++) {
        float s = G[1];
        for (m = 2; m <= 6; m++) s += 2.0f * G[m] * imbe_prba_cos[i - 1][m - 2];
        R[i] = s;
    }

    /* blocks: C(i,1) = R_i, C(i,k) from b8.. in block order; T = each block's inverse DCT, then the prediction */
    imbe_predict(prev, L, pred);
    m = 8; l = 1;
    for (i = 1; i <= 6; i++) {
        int J = imbe_block_len(L, i - 1);
        C[1] = R[i];
        for (k = 2; k <= J; k++, m++) {
            int n = nb[m - 3];
            C[k] = n ? imbe_hoc_step(k, n) * ((float)b[m] - (float)(1 << (n - 1)) + 0.5f) : 0.0f;
        }
        for (j = 1; j <= J; j++, l++) {
            /* cos((k - 1) th), th = pi (j - 0.5) / J (table), by the recurrence c(k) = 2 cos(th) c(k-1) - c(k-2) */
            float c1 = imbe_blk_cos[J * (J - 1) / 2 + j - 1], cp = 1.0f, cc = c1, s = C[1];
            for (k = 2; k <= J; k++) {
                float cn = 2.0f * c1 * cc - cp;
                s += 2.0f * C[k] * cc;
                cp = cc; cc = cn;
            }
            cur->log2a[l] = s + pred[l];
        }
    }
    cur->log2a[0] = 0.0f;
    for (l = L + 1; l < 58; l++) cur->log2a[l] = cur->log2a[L];
    return 0;
}
