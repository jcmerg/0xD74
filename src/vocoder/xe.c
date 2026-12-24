/*
 * Direct AMBE+2 encoder from the mic (xe.h) on xombe (MIT, xombe/): the 16 kHz mic stream is decimated to 8 kHz and
 * encoded by xombe's DMR encoder in steps (xombe/src/enc/stepped.c, bit-identical to xombe_enc_frame_bits).
 */
#include <string.h>
#include "xe.h"
#include "xombe.h"
#include "internal.h"
#include "enc/stepped.h"
#include "common/bits.h"

#ifdef HOST
#define XE_BSS
#define XE_ENC_MEM
#else
#define XE_BSS __attribute__((section(".ddrbss")))
#define XE_ENC_MEM __attribute__((section(".hienc"), aligned(8)))   /* DDR above the image, see link.cmd */
#endif

/* the encoder's state without the D-STAR back end's (xombe__enc_dmr_open_size), checked in xe_init */
#define XE_ENC_BYTES 26624
static unsigned char enc_mem[XE_ENC_BYTES] XE_ENC_MEM;
static xombe_es ES XE_BSS;
static xe_model_t model;
static int model_on;

/* 2:1 decimation, 16 kHz -> 8 kHz: 39-tap low-pass, Kaiser window (beta 7), cutoff 3550 Hz: -3.6 dB at 3.4 kHz,
   -20 dB at 4 kHz, -51 dB at 4.4 kHz */
#define DEC_TAPS 39
static const float dec_h[DEC_TAPS] = {
    9.706634617e-05f, -1.115683329e-05f, -5.950921291e-04f, -3.397655947e-04f, 1.623335764e-03f, 1.792401744e-03f,
    -2.886803727e-03f, -5.363255227e-03f, 3.223411716e-03f, 1.191778591e-02f, -3.219563803e-04f, -2.157416846e-02f,
    -9.459367708e-03f, 3.325302174e-02f, 3.215433246e-02f, -4.470532247e-02f, -8.440215344e-02f, 5.314210137e-02f,
    3.105685515e-01f, 4.437740669e-01f, 3.105685515e-01f, 5.314210137e-02f, -8.440215344e-02f, -4.470532247e-02f,
    3.215433246e-02f, 3.325302174e-02f, -9.459367708e-03f, -2.157416846e-02f, -3.219563803e-04f, 1.191778591e-02f,
    3.223411716e-03f, -5.363255227e-03f, -2.886803727e-03f, 1.792401744e-03f, 1.623335764e-03f, -3.397655947e-04f,
    -5.950921291e-04f, -1.115683329e-05f, 9.706634617e-05f
};
#define RING 64                       /* power of two >= DEC_TAPS, mirrored */
static float ring[2 * RING];
static int rpos, phase;

/* input frames waiting for the encoder: the one being filled, and up to QN - 1 complete ones */
#define QN 3
static int16_t q[QN][XOMBE_FRAME];
static int q_fill, q_n, q_head, q_pos;   /* fill: frame being written; n complete frames from head */
static unsigned dropped;
static int ok;

/* model mode: xombe's log2 amplitudes -> the linear magnitudes the IMBE re-quantizer (imbe_enc.c) was calibrated on
   (the D-STAR model of xc.c, now a host-test reference only, has the same offset) */
#ifndef XE_MODEL_LOG2_OFFSET
#define XE_MODEL_LOG2_OFFSET 0.165f
#endif

static xombe_enc *xe_enc;

/* xe_init in two parts for the TX hook (0xD74): the encoder state (clears its 26 KB), then the stepper and the
   input ring; each runs in a block of its own after the busy key-up block */
void xe_init_a(void)
{
    xombe_enc_cfg c;
    xombe_enc *e;
    xombe_enc_cfg_default(&c);
    c.ns = 1;                         /* noise suppression on, tones off: speech only */
    c.tones = 0;
    c.dmr_quant = XOMBE_ENC_QUANT_OPEN;
    c.outputs = XOMBE_ENC_DMR;
    /* voicing scale 1000 (default 350): the default voices about twice as many bands as DVSI's encoder on the
       same speech (dam.pcm: 6972 vs 3850 bands), so fricatives and their decay, and background, came out as
       harmonics at a wandering pitch, a creak (heard on the air, 12/2026). 1000: 3975 bands, agreement with DVSI
       per band 59 -> 78 %, PESQ dam 3.58 -> 3.44 (DVSI 3.41), chosen by ear */
    c.voicing_scale_permille = 1000;
    ok = xombe__enc_dmr_open_size() <= sizeof(enc_mem);
    e = ok ? xombe__enc_init_dmr_open(enc_mem, &c) : 0;
    ok = 0;                           /* until part b */
    xe_enc = e;
}

void xe_init_b(void)
{
    ok = xe_enc != 0;
    if (ok) { xombe__es_init(&ES, xe_enc); ES.model_on = model_on; }
    memset(ring, 0, sizeof(ring));
    rpos = 0; phase = 0;
    q_fill = 0; q_n = 0; q_head = 0; q_pos = 0; dropped = 0;
}

void xe_init(void)
{
    xe_init_a();
    xe_init_b();
}

void xe_pcm16k(const float *x, int n, float gain)
{
    int i, k;
    for (i = 0; i < n; i++) {
        float v = x[i] * gain, acc = 0.0f;
        const float *w;
        ring[rpos] = v; ring[rpos + RING] = v;
        rpos = (rpos + 1) & (RING - 1);
        if (++phase < 2) continue;
        phase = 0;
        w = &ring[rpos + RING - DEC_TAPS];          /* oldest .. newest */
        for (k = 0; k < DEC_TAPS; k++) acc += dec_h[k] * w[k];
        q[q_fill][q_pos++] = (int16_t)(acc > 32767.0f ? 32767 : acc < -32767.0f ? -32767 : (int)acc);
        if (q_pos == XOMBE_FRAME) {
            q_pos = 0;
            if (q_n == QN - 1) {                        /* full: drop the oldest waiting frame */
                q_head = (q_head + 1) % QN; q_n--; dropped++;
            }
            q_n++;
            q_fill = (q_fill + 1) % QN;
        }
    }
}

int xe_busy(void)
{
    return ok && (xombe__es_busy(&ES) || q_n > 0);
}

int xe_next_kind(void)
{
    if (!ok) return -1;
    if (xombe__es_busy(&ES)) return ES.st;
    return q_n ? 0 : -1;                            /* a new frame: its start (the input push) is a step */
}

int xe_next_part(void)
{
    return ok && xombe__es_busy(&ES) ? xombe__es_part(&ES) : 0;
}

int xe_step(char ambe_d[49], int *kind)
{
    uint8_t bits[7], d[49];
    int r, i;
    *kind = 0;
    if (!ok) return XE_IDLE;
    if (!xombe__es_busy(&ES)) {
        if (!q_n) return XE_IDLE;
        xombe__es_start(&ES, q[q_head]);            /* copies the frame into the encoder's history (a step: kind 0) */
        q_head = (q_head + 1) % QN; q_n--;
        return XE_BUSY;
    }
    *kind = ES.st;
    r = xombe__es_step(&ES, bits);
    if (r == 0) return XE_BUSY;
    if (r == 2) return XE_DELAY;
    if (r == 3) {                                   /* model mode: the model, not the bits */
        const xombe_es_model *m = &ES.model;
        if (!m->voice) return XE_SILENCE;
        model.w0 = 6.28318531f * m->f0;
        model.L = m->L > 56 ? 56 : m->L;
        for (i = 0; i < 57; i++) { model.Vl[i] = 0; model.Ml[i] = 0.0f; }
        for (i = 1; i <= model.L; i++) {
            model.Vl[i] = m->vl[i] != 0;
            model.Ml[i] = exp2f(m->a[i] - XE_MODEL_LOG2_OFFSET);
        }
        return XE_MODEL;
    }
    xombe__unpack49(bits, d);
    for (i = 0; i < 49; i++) ambe_d[i] = (char)d[i];
    return XE_VOICE;
}


unsigned xe_dropped(void) { return dropped; }
void xe_set_model_only(int on) { model_on = on; }
const xe_model_t *xe_model(void) { return &model; }
