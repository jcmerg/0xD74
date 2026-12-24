/*
 * D-STAR AMBE -> DMR AMBE+2 transcoder (xc.h) on xombe (MIT, xombe/): xombe's parameter-space D-STAR -> DMR
 * transcoder, one step per call (xombe__xc_rev_step: the D-STAR frame's FEC and parameter decode, then the
 * AMBE+2 quantizer search in steps). No PCM: the D-STAR model is re-quantized directly.
 */
#include <math.h>
#include <string.h>
#include "xc.h"
#include "xombe.h"
#include "dstar/xc_state.h"

#ifdef HOST
#define XC_BSS
#else
#define XC_BSS __attribute__((section(".ddrbss")))
#endif

/* model-only mode: xombe's log2 amplitudes -> the linear amplitudes the IMBE re-quantizer was calibrated on (the
   D-STAR model of the transcoder this replaced, mbelib-neo's): on recorded speech xombe's are 0.165 higher (log2)
   on average, harmonic for harmonic (sd 0.24), with the same pitch (0.1 %) and voicing (99.9 %) */
#define XC_MODEL_LOG2_OFFSET 0.165f

static xombe_xc_rev X XC_BSS;
static xombe_cq_ws WS XC_BSS;
static unsigned char in9[9];
static int busy, model_only;
static xc_model_t model;

void xc_init(void)
{
    xombe__xc_rev_init(&X, &WS);
    xombe__xc_rev_step_reset();
    busy = 0;
}

int xc_busy(void) { return busy; }
int xombe__cq_step_sub(void);
int xc_sub(void) { return xombe__cq_step_sub(); }
void xc_set_model_only(int on) { model_only = on; }
void xc_set_gain_db(float db) { xombe__xc_rev_gain_log2 = db * (1.0f / 6.0206f); }
const xc_model_t *xc_model(void) { return &model; }

void xc_start(const unsigned char ring9[9])
{
    int i, k;
    for (i = 0; i < 9; i++) {                /* ring bytes are bit-reversed (sent MSB first) */
        unsigned char b = ring9[i], r = 0;
        for (k = 0; k < 8; k++) r |= (unsigned char)(((b >> k) & 1) << (7 - k));
        in9[i] = r;
    }
    busy = 1;
}

/* the decoded D-STAR set as the IMBE re-quantizer's model */
static int take_model(void)
{
    const xombe_set *s = xombe__xc_rev_set(&X);
    uint8_t vh[XOMBE_LMAX + 1];
    int l;
    if (s->cls != XOMBE_CLASS_VOICE || s->L < 1) return 0;
    X.d.rules->harm_voicing(s->vb, s->f0, s->L, vh);
    model.w0 = 2.0f * 3.14159265f * s->f0;
    model.L = s->L > 56 ? 56 : s->L;
    for (l = 0; l < 57; l++) { model.Vl[l] = 0; model.Ml[l] = 0.0f; }
    for (l = 1; l <= model.L; l++) {
        model.Vl[l] = vh[l] != 0;
        model.Ml[l] = exp2f(s->a[l] - XC_MODEL_LOG2_OFFSET);
    }
    return 1;
}

int xc_step(char ambe_d[49], int *step)
{
    uint8_t out[9], d49[49];
    int done, i;
    *step = 0;
    if (!busy) return XC_IDLE;
    done = xombe__xc_rev_step(&X, in9, 0, out, d49, step);
    if (model_only) {                        /* P25: the decode step only, no AMBE+2 search */
        if (!done) xombe__xc_rev_step_reset();
        busy = 0;
        return take_model() ? XC_MODEL : XC_SILENCE;
    }
    if (!done) return XC_BUSY;
    busy = 0;
    if (X.out == XOMBE_XC_OUT_VOICE || X.out == XOMBE_XC_OUT_PULSE || X.out == XOMBE_XC_OUT_TONE) {
        for (i = 0; i < 49; i++) ambe_d[i] = (char)d49[i];
        return XC_VOICE;
    }
    return XC_SILENCE;
}

int xc_frame(const unsigned char ring9[9], char ambe_d[49])
{
    int r, st;
    xc_start(ring9);
    while ((r = xc_step(ambe_d, &st)) == XC_BUSY) ;
    return r;
}
