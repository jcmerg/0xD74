/* Direct AMBE+2 encoder (xe.c, on xombe): the 16 kHz mic stream, decimated to 8 kHz, is encoded by xombe's DMR
   encoder (noise suppression, open-loop quantizer) in short steps, one per DSP block. It replaced the D-STAR ->
   AMBE+2 transcoder (xc.c, now a host-test reference only): speech is analysed once, not through the stock D-STAR
   encoder first. DMR / YSF / NXDN take its AMBE+2 frames, P25 its model (model mode) for the IMBE re-quantizer. */
#ifndef XE_H
#define XE_H

enum { XE_IDLE = -1, XE_BUSY = 0, XE_VOICE = 1, XE_DELAY = 2, XE_MODEL = 3, XE_SILENCE = 4 };

#define XE_STEP_KINDS 24            /* xombe__es_step's stages (enc/stepped.c), for the cycle statistics */

/* model mode (P25): the frame's MBE model, for the IMBE re-quantizer (imbe_enc.c) */
typedef struct {
    float w0;                       /* radians per sample at 8 kHz */
    int   L;                        /* harmonics 1..L */
    int   Vl[57];
    float Ml[57];
} xe_model_t;

/* at each key-up: clears the encoder (the window table is built by the first voice frame's steps) */
void xe_init(void);
void xe_init_a(void);   /* xe_init in two parts, a then b (both before any other xe_ call) */
void xe_init_b(void);
/* n samples of the 16 kHz mic stream (float, +-1 full scale) times gain, decimated 2:1 into 160-sample frames */
void xe_pcm16k(const float *x, int n, float gain);
int  xe_busy(void);                 /* a frame is being encoded or waits */
/* one step: XE_BUSY (call again), XE_VOICE (ambe_d[49] holds the next frame, voice or silence, AMBE+2 bit order),
   XE_DELAY (the encoder's first frames: nothing to send yet), XE_IDLE (no input waiting); *kind: the stage just
   run (0..XE_STEP_KINDS-1) */
int  xe_step(char ambe_d[49], int *kind);
/* the stage the next xe_step will run (0..XE_STEP_KINDS-1), -1 when no input waits */
int  xe_next_kind(void);
/* the part of that stage the next step runs (0..3, xombe__es_part), for a per-part cost estimate */
int  xe_next_part(void);
/* frames dropped because the input ran ahead of the encoder (statistics, since xe_init) */
unsigned xe_dropped(void);
/* model mode for the next xe_init (P25): xe_step returns XE_MODEL (xe_model() holds a voice frame's model) or
   XE_SILENCE (a silence frame) instead of XE_VOICE */
void xe_set_model_only(int on);
const xe_model_t *xe_model(void);
#endif
