/* D-STAR AMBE -> AMBE+2 transcoder (xc.c, on xombe): the TH-D74's stock D-STAR encoder runs during DV TX, each
   72-bit frame it queues becomes a DMR / YSF / NXDN voice frame, one short step per call. P25 takes the decoded
   D-STAR model instead (model-only mode) and re-quantizes it as IMBE (imbe_enc.c). */
#ifndef XC_H
#define XC_H

enum { XC_IDLE = -1, XC_BUSY = 0, XC_VOICE = 1, XC_SILENCE = 2, XC_MODEL = 3 };

/* steps (xc_step's *step): 0 the D-STAR frame's FEC and parameter decode, 1..8 the AMBE+2 quantizer search's
   phases 0..7 (xombe cquant.c: open-loop choice, workspace, forward, pair search, HOC search, last pair search,
   candidates, open vs closed + frame assembly) */
#define XC_STEPS 9

/* the decoded D-STAR model (model-only mode) */
typedef struct {
    float w0;                       /* radians per sample at 8 kHz */
    int   L;                        /* harmonics 1..L */
    int   Vl[57];
    float Ml[57];
} xc_model_t;

void xc_init(void);
int xc_sub(void);                     /* debug: the part the next search step runs (phases 0 and 1) */
/* ring9: 9 bytes as kept in the TH-D74 DV generator ring (bit-reversed, MSB first on air) */
void xc_start(const unsigned char ring9[9]);
int  xc_busy(void);
/* one step per call: XC_BUSY (call again), XC_VOICE (ambe_d[49] filled, mbelib bit order), XC_SILENCE (not a
   voice frame: send DMR silence), XC_MODEL (model-only mode, xc_model()), XC_IDLE (nothing started);
   *step: the step just run */
int  xc_step(char ambe_d[49], int *step);
void xc_set_model_only(int on);
/* level of the AMBE+2 output in dB (0 = as the D-STAR input): the frame's amplitudes are offset before the search */
void xc_set_gain_db(float db);
const xc_model_t *xc_model(void);
/* all steps at once (host tests) */
int  xc_frame(const unsigned char ring9[9], char ambe_d[49]);
#endif
