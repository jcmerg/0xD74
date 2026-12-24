/* 1024-point real FFT on TI DSPLIB's DSPF_sp_fftSPxSP (512 complex points) for xombe's analysis spectrum.
   On the DSP the hand-scheduled DSPF_sp_fftSPxSP.s runs, on the host DSPLIB's natural C version (_cn.c). */
#ifndef XOMBE_FFT_TI_H
#define XOMBE_FFT_TI_H

#define XOMBE_TI_TW512_LEN 1020         /* floats, DSPLIB tw_gen layout for N = 512 */
#define XOMBE_TI_ALIGN8 __attribute__((aligned(8)))

extern const float xombe__ti_tw512[XOMBE_TI_TW512_LEN];

/* forward complex FFT, N complex points, x and y interleaved re/im, 8-byte aligned, not overlapping; x is destroyed */
void DSPF_sp_fftSPxSP(int N, float *ptr_x, float *ptr_w, float *ptr_y, unsigned char *brev, int n_min, int offset,
                      int n_max);
void DSPF_sp_fftSPxSP_cn(int N, float *ptr_x, float *ptr_w, float *ptr_y, unsigned char *brev, int n_min, int offset,
                         int n_max);

#endif
