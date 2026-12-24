/*
 * IMBE 7200x4400 (P25 Phase 1 full rate) parameter encoder for the TH-D74 DSP: an MBE model (pitch, per-harmonic
 * voicing and magnitudes, here from xombe's encoder (xe.c model mode)) -> 88 IMBE data bits, and the
 * frame FEC. The quantizers are the inverse of imbe.c's decoder; the prediction history is kept by running
 * that decoder on every frame sent, so it tracks what a receiver reconstructs.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef IMBE_ENC_H
#define IMBE_ENC_H

#include "imbe.h"

typedef struct {
    imbe_parms_t hist;           /* decoder model of the last frame sent (prediction history) */
    /* between stages */
    int   b0, Lq, K;
    unsigned char vb[12];        /* voicing per band, band 0 = lowest harmonics */
    float T[57];                 /* prediction residual, harmonics 1..Lq */
    unsigned n_frames;
} imbe_enc_t;

void imbe_enc_init(imbe_enc_t *e);
/* stage 1: model -> pitch code, voicing, prediction residual. w0 in radians per sample (8 kHz), harmonics 1..L,
   Vl[l] != 0 = voiced, Ml[l] = magnitude times gain */
void imbe_enc_begin(imbe_enc_t *e, float w0, int L, const int *Vl, const float *Ml, float gain);
/* stage 2: block DCTs and quantizers -> d[88] (imbe_d order, one bit per char) */
void imbe_enc_quant(imbe_enc_t *e, char d[88]);
/* stage 3: decode d into the prediction history */
void imbe_enc_update(imbe_enc_t *e, const char d[88]);
/* all three stages */
void imbe_enc_frame(imbe_enc_t *e, float w0, int L, const int *Vl, const float *Ml, float gain, char d[88]);

/* FEC: 88 data bits -> fr[8][23] in imbe_ecc's layout (Golay(23,12) c0..c3, Hamming(15,11) c4..c6, c7 plain,
   PN whitening of c1..c6): the exact inverse of imbe_ecc() */
void imbe_fec_encode(const char d[88], char fr[8][23]);

/* MMDVMHost's P25_NULL_IMBE (04 0C FD 7B FB 7D F2 7B 3D 9E 45) as 88 bits: low-level filler frame */
extern const char imbe_null[88];

#endif
