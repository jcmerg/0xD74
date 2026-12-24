/*
 * Staged Codec2 3200 decoder for the TH-D74 DSP (M17 receive): the work of codec2_decode_3200 for one 20 ms frame,
 * split into small stages (one per 0.5 ms DSP block) using Codec2's own functions (vendored subset in this
 * directory, LGPL-2.1), then 8 kHz -> 48 kHz interpolation for the speaker path.
 *
 *   stage 0: unpack, decode / interpolate Wo, energy, LSPs; LSP -> LPC for both 10 ms halves
 *   stage 1/4: half h: LPC -> harmonic amplitudes (aks_to_M2: 512-point real FFT) + LPC correction
 *   stage 2/5: half h: phase synthesis + post filter
 *   stage 3/6: half h: synthesis (512-point inverse FFT, overlap-add), ear protection -> 80 PCM samples
 * Encoder (M17 TX): codec2_encode_3200 in 23 small stages (staged FFTs, direct DFT in the pitch estimator), close
 * to but not bit-exact with codec2_encode (src/test/c2s_test compares the frames and the decoded audio).
 * The two 512-point FFTs per 10 ms of the LPC polynomials are direct 11-tap DFTs, the post filter's powf a
 * polynomial, and the 512-point inverse FFT a direct sum at the 160 samples the overlap-add uses: not bit-exact
 * with codec2_decode_3200 any more (src/test/c2s_test reports the SNR against it).
 */
#ifndef C2S_H
#define C2S_H
#include <stdint.h>

#define C2S_FRAME_BYTES 8
#define C2S_QLEN        8            /* queued 20 ms frames (160 ms) */
#define C2S_PCM         512          /* 8 kHz output ring (power of 2, 64 ms) */
#define C2S_PREBUF      320          /* samples buffered before playback starts (40 ms) */

typedef struct c2s c2s_t;

c2s_t   *c2s_create(void);            /* one instance (static storage); 0 on failure */
void     c2s_reset(c2s_t *d);         /* new call: clear queues, decoder memories */
int      c2s_push(c2s_t *d, const uint8_t bits[C2S_FRAME_BYTES]);   /* 0 if the queue is full */
int      c2s_step(c2s_t *d);          /* run one decode stage if work is pending; 1 if it did */
int      c2s_render48(c2s_t *d, int16_t *out, int n);  /* n 48 kHz samples; returns 1 while playing */
int      c2s_stage(const c2s_t *d);   /* stage c2s_step runs next (0 = start of a frame) */
#define  C2S_KINDS 10
int      c2s_stage_kind(int stage);   /* 0 unpack, 1 LSP->LPC, 2-5 amplitudes a-d, 6 phase, 7 post filter,
                                         8 synthesis bins + overlap-add, 9 inverse DFT chunk */
int      c2s_busy(const c2s_t *d);    /* frames queued or being decoded, or audio still buffered */
uint32_t c2s_stat(const c2s_t *d, int which);   /* 0 frames in, 1 frames decoded, 2 underruns, 3 drops */

/* encoder (M17 TX), codec2_encode_3200 in 10 stages; shares the decoder's work space (half duplex) */
void     c2s_enc_start(c2s_t *d);     /* key-up: encoder memories reset, the decoder stops */
void     c2s_enc_stop(c2s_t *d);
void     c2s_enc_pcm16k(c2s_t *d, const float *x, int n, float gain);   /* 16 kHz input x gain (16-bit scale) */
int      c2s_enc_step(c2s_t *d);      /* run one encoder stage if a frame is pending; 1 if it did */
int      c2s_enc_stage(const c2s_t *d);   /* stage c2s_enc_step runs next, -1 = idle */
int      c2s_enc_stage_kind(int stage);   /* 0 fft, 1 pitch (nlp), 2 refine, 3 amplitudes + voicing, 4 lsp, 5 pack */
int      c2s_enc_pop(c2s_t *d, uint8_t bits[C2S_FRAME_BYTES]);   /* 1 = a 20 ms frame was returned */
uint32_t c2s_enc_stat(c2s_t *d, int which);   /* 0 frames, 1 dropped, 2 pops while empty, 3 input peak (reset) */
void     c2s_enc_frame8k(c2s_t *d, const int16_t pcm[160], uint8_t bits[C2S_FRAME_BYTES]);   /* direct: tests */

/* direct (unstaged) decode of one frame into 160 samples: for tests */
void     c2s_decode_frame(c2s_t *d, const uint8_t bits[C2S_FRAME_BYTES], int16_t pcm[160]);

#endif
