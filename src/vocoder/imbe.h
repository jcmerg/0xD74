/*
 * IMBE 7200x4400 (P25 Phase 1 full rate, TIA-102.BABA): frame FEC and parameter decode, see imbe.c.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef IMBE_H
#define IMBE_H
#include <stdint.h>

/* one frame's MBE model: fundamental w0 (radians per sample), L harmonics (9..56), K voicing bands, per harmonic
   l = 1..L the voicing and log2 amplitude. log2a[L + 1] is read by the next frame's prediction */
typedef struct {
    float w0;
    int L, K;
    uint8_t vl[57];
    float log2a[58];
} imbe_parms_t;

/* the decoder's state at a stream start: 30 harmonics, all log2 amplitudes 0 */
void imbe_parms_init(imbe_parms_t *p);

/* fr[8][23] (c0..c3 Golay(23,12) words, bit j of a word at [i][j], data in 22..11; c4..c6 Hamming(15,11), data in
   14..4; c7 7 plain bits) -> 88 data bits d[0..87], one per char. fr is corrected and descrambled in place.
   Returns the corrected bits over all codewords; *errs0 (may be NULL) gets c0's */
int imbe_ecc(char fr[8][23], char d[88], int *errs0);
/* Hamming(15,11) word (bit j at [j], data 14..4) -> corrected; 1 if a bit was fixed */
int imbe_hamming1511(const char *in, char *out);

/* d[88] -> cur, predicted from prev (prev->log2a is extended up to cur->L + 1). 0 = ok, 1 = no voice frame (a
   silence or invalid pitch code): cur is not written */
int imbe_decode_parms(const char *d, imbe_parms_t *cur, imbe_parms_t *prev);

/* ---- shared with the encoder (imbe_enc.c) ---- */
/* pitch code b0 0..207 -> harmonics; voicing bands */
int imbe_harmonics(int b0);
static inline int imbe_bands(int L) { return L < 37 ? (L + 2) / 3 : 12; }
/* length of block i (0..5) of the L log amplitudes */
static inline int imbe_block_len(int L, int i) { return L / 6 + (i >= 6 - L % 6); }
/* bits of b3..b(L+1): imbe_alloc(L)[m - 3] */
const uint8_t *imbe_alloc(int L);
/* step of the uniform quantizer of G2..G6 (i = 2..6) with n bits, and of C(i,k) (k = 2..10) with n bits */
static inline float imbe_prba_step(int i, int n);
static inline float imbe_hoc_step(int k, int n);
/* bit order: o[j] = (vector m, bit n) of data bit d[6 + j], j = 0..78 */
void imbe_bit_order(int L, uint8_t o[79][2]);
/* the prediction of the log2 amplitudes 1..L from prev (eqs 75-79): pred[l] */
void imbe_predict(imbe_parms_t *prev, int L, float pred[57]);

extern const float imbe_gain[64];
extern const float imbe_step_by_bits[10];
extern const float imbe_prba_sd[5];
extern const float imbe_hoc_sd[9];
extern const uint8_t imbe_alloc_tab[1512];
extern const float imbe_prba_cos[6][5];
extern const float imbe_blk_cos[55];

static inline float imbe_prba_step(int i, int n) { return imbe_step_by_bits[n - 1] * imbe_prba_sd[i - 2]; }
static inline float imbe_hoc_step(int k, int n) { return imbe_step_by_bits[n - 1] * imbe_hoc_sd[k - 2]; }

#endif
