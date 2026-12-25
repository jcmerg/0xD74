/*
 * Real-time AMBE+2 voice output (see voc.h).
 *
 * AMBE+2 (DMR, YSF, NXDN) = xombe (MIT, ../vocoder/xombe): FEC, parameter decode, concealment and synthesis, each
 * half frame (80 samples) in nine steps (xombe_dec_half_step), one per preparation stage; an air frame's FEC and the
 * enhancement of a voice set are blocks of their own, so a frame takes up to 24 blocks of its 40.
 * P25 (IMBE): imbe.c dequantizes the 88 data bits (TIA-102.BABA) into an MBE model that
 * xombe's model decoder (dec/model.c) smooths, conceals and synthesizes in the same nine steps.
 *
 * Real-time structure: the NEXT frame is prepared while the current one plays, in small steps, at most one per
 * 0.5 ms block and never in a block that already did a burst decode. Two PCM banks: one playing, one being
 * prepared.
 */
#ifdef HOST
#include <stdio.h>
#include <stdlib.h>
#endif
#include "mini_libc.h"
#include "imbe.h"
#include "xombe.h"
#include "voc.h"

#define N        160
#define QLEN     16
#define FIFO     32
/* queued frames (besides the prepared one) before playback. 2 left too little reserve for DMR: a burst arriving
   late (receiver jitter, repeater/radio clock drift) emptied the queue before the next frame was prepared, and each
   such underrun played 0.5 ms blocks of silence, heard as clicks (2026-12-19, TG91 capture: 18 underruns with 2,
   none with 3). One more frame costs 20 ms of latency. */
#define START_Q  3
/* YSF delivers 5 frames at once every 100 ms: hold playback 40 ms after a stream's first
   frame so the next burst arrives with margin (decode-stage latency, clock drift) */
#define START_HOLD_PARAMS 80    /* blocks of 0.5 ms */
static int start_hold;
/* int16 -> output: the level of the radio's own D-STAR decoder for the same speech (terminal mode, recorded key-up
   played both ways 2026-12-17), about 11 dB of headroom. */
#define OUT_GAIN 2.0f

#ifdef HOST
#define L2TEXT
#define L2DATA
#else
#define L2TEXT __attribute__((section(".l2text")))
#define L2DATA __attribute__((section(".l2bss")))
#endif

typedef struct { int valid; } bank_t;    /* valid: 0 muted, 2 xombe PCM */

static bank_t bank[2];
static int rb;                            /* rendering bank; 1-rb is being prepared */
static imbe_parms_t cur, prev;            /* IMBE: the frame being dequantized and the prediction memory */
static void imbe_reset(void);
static char q[QLEN][4][24];
static signed char q_raw[QLEN];          /* >= 0: entry holds 49 decoded parameter bits + this error count */
static uint8_t q_imbe[QLEN];             /* 1: entry holds 88 IMBE (P25) data bits */
static int q_head, q_tail;
static int frame_pos = N, playing;
static float fifo[FIFO];
static int f_head, f_cnt;
/* 8 -> 48 kHz: polyphase low-pass (72 taps, Kaiser-windowed sinc at 3.8 kHz, beta 6; gain 6 folded in), in place of
   linear interpolation: -0.5 / -3.0 / -9.0 / -80.7 / -75.6 dB at 3 / 3.5 / 4 / 6 / 8 kHz (linear -4.1 dB at 3 kHz, images
   only 13..25 dB down). Flat to 4 kHz (96 taps) let the decoder's 3.5-4 kHz noise in quiet passages through as
   crackle; 3.8 kHz is the compromise (2026-12-20, by ear and quiet-passage HF energy). 0.75 ms delay. */
static const float up6[6][12] = {
    {-0.0007430f, 0.0053294f, -0.0162018f, 0.0355061f, -0.0660077f, 0.1282802f, 0.9394956f, -0.0245050f, -0.0070445f, 0.0102826f, -0.0065364f, 0.0024602f},
    {-0.0012801f, 0.0078415f, -0.0245067f, 0.0582163f, -0.1242654f, 0.3188289f, 0.8598504f, -0.1250183f, 0.0393130f, -0.0109016f, 0.0017208f, 0.0001433f},
    {-0.0015622f, 0.0087720f, -0.0281087f, 0.0705968f, -0.1646618f, 0.5235141f, 0.7134625f, -0.1695761f, 0.0656037f, -0.0240519f, 0.0069449f, -0.0011910f},
    {-0.0011910f, 0.0069449f, -0.0240519f, 0.0656037f, -0.1695761f, 0.7134625f, 0.5235141f, -0.1646618f, 0.0705968f, -0.0281087f, 0.0087720f, -0.0015622f},
    {0.0001433f, 0.0017208f, -0.0109016f, 0.0393130f, -0.1250183f, 0.8598504f, 0.3188289f, -0.1242654f, 0.0582163f, -0.0245067f, 0.0078415f, -0.0012801f},
    {0.0024602f, -0.0065364f, 0.0102826f, -0.0070445f, -0.0245050f, 0.9394956f, 0.1282802f, -0.0660077f, 0.0355061f, -0.0162018f, 0.0053294f, -0.0007430f},
};
static float up_hist[24];                /* the last 12 samples at 8 kHz, twice: up_hist[up_pos..+11] newest first */
static int up_pos;
static int up_tail;                      /* samples still ringing out of the filter after the stream */
static void up_reset(void) { int j; for (j = 0; j < 24; j++) up_hist[j] = 0.0f; up_pos = 0; up_tail = 0; }
/* one 8 kHz sample in, six 48 kHz samples out. In DDR and not unrolled: ~400 MACs per 0.5 ms block */
__attribute__((noinline)) static void up_sample(float x, int16_t *o)
{
    int k, j;
    const float *h;
    up_pos = up_pos ? up_pos - 1 : 11;
    up_hist[up_pos] = up_hist[up_pos + 12] = x;
    up_tail = 12;
    h = up_hist + up_pos;
    for (k = 0; k < 6; k++) {
        float v = 0.0f;
        for (j = 0; j < 12; j++) v += up6[k][j] * h[j];
        o[k] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v + (v < 0 ? -0.5f : 0.5f));
    }
}

/* preparation state of the next frame */
enum { P_IDLE, P_DEC2, P_READY, P_XO1, P_XO2 };
static int pstate, p_errs2;
static char p_ambe_d[88];                 /* 88 IMBE data bits */
static int p_imbe;
#ifdef HOST
#define XO_STATE
#else
#define XO_STATE __attribute__((section(".hirx")))   /* link.cmd HIRX, not zeroed: xombe_dec_init clears it */
#endif
static xombe_dec_mem xo_mem XO_STATE;
static xombe_dec *xo;
static int16_t xo_pcm[2][N];             /* per bank */
static uint8_t xo_in[XOMBE_FRAME_BYTES]; /* the frame being decoded: a 72-bit air frame, or 49 voice bits */
static xombe_model xo_model;             /* or an IMBE frame's model, dequantized here (P25) */
static const uint8_t *xo_src;            /* xo_in or xo_model */
static int xo_imbe;                      /* xo is the model decoder (P25), not DMR's */
static int xo_bits;                      /* xo_src holds voice bits or a model, not an air frame */
static unsigned xo_flags;                /* their error rule, as xombe's DMR FEC computes it for air frames */
static uint32_t xo_eps_r;                /* their running error rate (Q24), as xombe's DMR FEC keeps it */
/* DMR's AMBE interleave (DSD, ISC licence, as dmr_rx.c): air dibit i went to fr[rW][rX] (its high bit) and
   fr[rY][rZ]; read back here into the 72-bit air frame xombe takes */
static const signed char rW[36] = {0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2};
static const signed char rX[36] = {23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4};
static const signed char rY[36] = {0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3};
static const signed char rZ[36] = {5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0};

static void xo_reset(void) { xo = xombe_dec_init(&xo_mem, XOMBE_DMR); xo_eps_r = 0; xo_imbe = 0; }

voc_stats_t voc_stats;
uint32_t (*voc_tsc)(void);
int voc_test_deterministic;

int voc_is_imbe(void) { return p_imbe; }

static int q_count(void) { return (q_tail - q_head + QLEN) % QLEN; }

void voc_init(void)
{
    imbe_reset();
    xo_reset();
    q_head = q_tail = 0;
    frame_pos = N; playing = 0; pstate = P_IDLE; rb = 0; start_hold = 0;
    f_head = f_cnt = 0; up_reset();
    bank[0].valid = bank[1].valid = 0;
}

void voc_push_frame(char fr[4][24])
{
    int nt = (q_tail + 1) % QLEN, i;
#ifdef HOST
    {   /* SIM_FRDUMP=file: every received DMR voice frame as voc_compare's record (2 bytes, 96 bits) */
        static FILE *df;
        if (!df && getenv("SIM_FRDUMP")) df = fopen(getenv("SIM_FRDUMP"), "wb");
        if (df) { fputc(0, df); fputc(0, df); fwrite(fr, 1, 96, df); fflush(df); }
    }
#endif
    voc_stats.frames_in++;
    if (nt == q_head) return;
    for (i = 0; i < 96; i++) ((char *)q[q_tail])[i] = ((char *)fr)[i];
    q_raw[q_tail] = -1; q_imbe[q_tail] = 0;
    q_tail = nt;
}

/* before the push of a stream that delivers several air frames at once (NXDN: 4 every 80 ms): the start hold, as with
   YSF. Without it 10 ms were left to play when the next 4 came, just what preparing a frame takes (5 ms gaps) */
void voc_hold_start(void)
{
    if (!playing && q_head == q_tail && start_hold == 0) start_hold = START_HOLD_PARAMS;
}

/* already-decoded 49-bit AMBE+2 parameter vector (YSF V/D mode 2):
   skips the DMR 72-bit ECC stage; errs > 3 makes the decoder repeat the last frame */
void voc_push_params(const char d[49], int errs)
{
    int nt = (q_tail + 1) % QLEN, i;
    voc_stats.frames_in++;
    if (nt == q_head) return;
    if (!playing && q_head == q_tail && start_hold == 0) start_hold = START_HOLD_PARAMS;
    for (i = 0; i < 49; i++) ((char *)q[q_tail])[i] = d[i];
    q_raw[q_tail] = (signed char)(errs > 100 ? 100 : errs); q_imbe[q_tail] = 0;
    q_tail = nt;
}

/* IMBE 7200x4400 data bits (P25 Phase 1, after imbe_ecc): errs > 5 repeats the last frame */
void voc_push_imbe(const char d[88], int errs)
{
    int nt = (q_tail + 1) % QLEN, i;
    voc_stats.frames_in++;
    if (nt == q_head) return;
    if (!playing && q_head == q_tail && start_hold == 0) start_hold = START_HOLD_PARAMS;
    for (i = 0; i < 88; i++) ((char *)q[q_tail])[i] = d[i];
    q_raw[q_tail] = (signed char)(errs > 100 ? 100 : errs); q_imbe[q_tail] = 1;
    q_tail = nt;
}

L2TEXT static float rand01(void) { return voc_test_deterministic ? 0.5f : (float)m_rand() * (1.0f / 32767.0f); }
static uint32_t tsc(void) { return voc_tsc ? voc_tsc() : 0; }

/* stage 1: the next queued frame: AMBE+2 to xombe's steps, IMBE's 88 data bits to stage 2 */
static void stage_dec1(void)
{
    char (*fr)[24] = q[q_head];
    p_imbe = q_imbe[q_head];
    if (!p_imbe) {                                      /* AMBE+2: xombe, from the air frame or the voice bits */
        const char *c = (const char *)fr;
        int i;
        if (xo_imbe) xo_reset();                        /* the stream changed from P25 */
        xo_src = xo_in;
        for (i = 0; i < XOMBE_FRAME_BYTES; i++) xo_in[i] = 0;
        xo_bits = q_raw[q_head] >= 0;
        if (xo_bits) {
            int e = q_raw[q_head];
            for (i = 0; i < 49; i++) if (c[i]) xo_in[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
            /* xombe's DMR rule (fec/stats.c) on the one error count these streams report */
            xo_eps_r = (uint32_t)((893u * (uint64_t)xo_eps_r + ((uint64_t)e << 24) + 470u) / 940u);
            xo_flags = (e > 3 ? XOMBE_FLAG_BF : 0u) | (xo_eps_r >= 1610613u ? XOMBE_FLAG_HB : 0u);
            xombe_dec_set_errors(xo, e, 0);
            p_errs2 = e;
        } else {
            for (i = 0; i < 36; i++) {
                if (fr[(int)rW[i]][(int)rX[i]]) xo_in[(2 * i) >> 3] |= (uint8_t)(0x80 >> ((2 * i) & 7));
                if (fr[(int)rY[i]][(int)rZ[i]]) xo_in[(2 * i + 1) >> 3] |= (uint8_t)(0x80 >> ((2 * i + 1) & 7));
            }
            p_errs2 = 0;                                /* counted after the decode */
        }
        q_head = (q_head + 1) % QLEN;
        pstate = P_XO1;
        return;
    }
    {
        int i;
        for (i = 0; i < 88; i++) p_ambe_d[i] = ((char *)fr)[i];
        p_errs2 = q_raw[q_head];
        /* the model decoder's init (clears its state) here, not with the dequantization: one step each */
        if (!xo_imbe) { xo = xombe__dec_init_model(&xo_mem); xo_imbe = 1; }
    }
    q_head = (q_head + 1) % QLEN;
    voc_stats.errs2_sum += (uint32_t)p_errs2;
    pstate = P_DEC2;
}


/* xombe: one step of a half frame (FEC, parameters and concealment come with the first half's step 0) into the bank
   being prepared; returns the step run */
static int stage_xo(int half)
{
    int16_t *pcm = xo_pcm[1 - rb] + half * (N / 2);
    int step, r = xombe_dec_half_step(xo, xo_src, xo_bits, xo_bits ? xo_flags : 0, half, N / 2, pcm, &step);
    if (r == 0) return step;
    if (r < 0) {                                        /* out of order (cannot happen): restart the stream */
        xo_reset();
        bank[1 - rb].valid = 0;
        pstate = P_READY;
        return step;
    }
    if (!half) {
        xombe_decision dc;
        xombe_dec_decision_get(xo, &dc);
        if (!xo_bits && dc.e0 >= 0) voc_stats.errs2_sum += (uint32_t)(dc.e0 + dc.e1);
        if (dc.conceal == XOMBE_CONCEAL_MUTE) voc_stats.frames_silent++;
        pstate = P_XO2;
        return step;
    }
    bank[1 - rb].valid = 2;
    voc_stats.frames_prepared++;
    pstate = P_READY;
    return step;
}

/* IMBE prediction memory at a stream start (30 harmonics, all amplitudes log2 0) */
static void imbe_reset(void)
{
    imbe_parms_init(&prev);
    cur = prev;
}

/* stage 2: IMBE dequantization (imbe.c, TIA-102.BABA) into the model xombe synthesizes; a bad frame (invalid,
   silence code, or more than 5 corrected bits) goes to xombe's concealment: repeat, then mute */
#define IMBE_A_OFS (-1.937f)    /* log2 amplitude offset: the old IMBE path's level / 4 (2026-12-20, 1671 frames),
                                   so P25 plays at SPK_AMBE like AMBE+2 and has int16 headroom (the old path clipped) */
static void stage_dec2(void)
{
    int bad = imbe_decode_parms(p_ambe_d, &cur, &prev), l;
    if (bad || p_errs2 > 5) {
        cur = prev;
        xo_model.cls = XOMBE_MODEL_BAD;
    } else {
        xo_model.cls = XOMBE_MODEL_VOICE;
        xo_model.L = cur.L;
        xo_model.f0 = cur.w0 * (float)(0.5 / M_PI);
        for (l = 1; l <= cur.L; l++) {
            xo_model.a[l] = cur.log2a[l] + IMBE_A_OFS;
            xo_model.vl[l] = cur.vl[l];
        }
        prev = cur;
    }
    xombe_dec_set_errors(xo, p_errs2, 0);
    xo_src = (const uint8_t *)&xo_model;
    xo_bits = 1; xo_flags = 0;
    pstate = P_XO1;
}

#ifdef DBG_LOAD
uint32_t voc_step_max[32];               /* debug: worst cycles of a frame's 1st, 2nd, ... preparation step (0 = the queue) */
static int voc_step_n;
#define STEP_MAX(dt) do { if (voc_step_n < 32 && (dt) > voc_step_max[voc_step_n]) voc_step_max[voc_step_n] = (dt); voc_step_n++; } while (0)
#else
#define STEP_MAX(dt) ((void)0)
#endif
/* one preparation stage (if any is pending); returns 1 if work was done */
__attribute__((noinline)) static int prep_step(void)
{
    uint32_t t0 = tsc(), dt;
    if (pstate == P_XO1 || pstate == P_XO2) {
        /* worst cycles per xombe step: stage_max[0..2] = steps 0 (FEC, parameters), 1..2 (set, shape), 3..4
           (unvoiced), setup_cycles_max = steps 5..7 (voiced); step 8 (output) only in prep_cycles_max. A step has to fit in
           one 0.5 ms block (139k cycles) with the front end and the stock code: a late block replays stale audio,
           heard as a click (2026-12-20: 110k steps, low voices with many harmonics, clicked every YSF frame) */
        int step = stage_xo(pstate == P_XO2);
#ifdef DBG_IMBE_CYC   /* stage_max[2] ("dec3") = the IMBE dequantization alone; xombe steps 1..4 share [1] */
        uint32_t *m = step == 0 ? &voc_stats.stage_max[0] : step <= 4 ? &voc_stats.stage_max[1]
                    : step <= 7 ? &voc_stats.setup_cycles_max : 0;
#else
        uint32_t *m = step == 0 ? &voc_stats.stage_max[0] : step <= 2 ? &voc_stats.stage_max[1]
                    : step <= 4 ? &voc_stats.stage_max[2] : step <= 7 ? &voc_stats.setup_cycles_max : 0;
#endif
        dt = tsc() - t0;
        if (m && dt > *m) *m = dt;
        STEP_MAX(dt);
        if (dt > voc_stats.prep_cycles_max) voc_stats.prep_cycles_max = dt;
        return 1;
    }
    if (pstate == P_IDLE || pstate == P_DEC2) {
#ifdef DBG_IMBE_CYC
        int st = pstate == P_IDLE ? 0 : 2;
#else
        int st = pstate == P_IDLE ? 0 : 1;
#endif
        if (pstate == P_IDLE) { if (q_head == q_tail) return 0; stage_dec1(); }
        else stage_dec2();
        dt = tsc() - t0;
        if (dt > voc_stats.stage_max[st]) voc_stats.stage_max[st] = dt;
#ifdef DBG_LOAD
        if (st == 0) voc_step_n = 0;
#endif
        STEP_MAX(dt);
        dt = tsc() - t0;
        if (dt > voc_stats.prep_cycles_max) voc_stats.prep_cycles_max = dt;
        return 1;
    }
    return 0;
}

/* render ns (<= 4) samples of the rendering bank starting at frame_pos */
L2TEXT static void render(float *out, int ns)
{
    bank_t *b = &bank[rb];
    int n;
    if (b->valid == 2) {
        for (n = 0; n < ns; n++) out[n] = (float)xo_pcm[rb][frame_pos + n] * (1.0f / OUT_GAIN);
        frame_pos += ns;
        return;
    }
    {                                       /* a muted frame: DVSI's mute noise, which D-STAR plays as well: at the int16
                                               output 0 on two thirds of the samples, +-1 on the rest */
        for (n = 0; n < ns; n++) {
            float u = rand01();
            out[n] = (u < (1.0f / 6.0f) ? -1.0f : u > (5.0f / 6.0f) ? 1.0f : 0.0f) * (1.0f / OUT_GAIN);
        }
        frame_pos += ns;
        return;
    }
}

#ifdef HOST
void voc_test_frame(char fr[4][24], float out[160])
{
    int n;
    voc_push_frame(fr);
    while (pstate != P_READY) prep_step();
    rb = 1 - rb; frame_pos = 0; pstate = P_IDLE;
    for (n = 0; n < N; n += 4) render(out + n, 4);
}
#endif

L2TEXT int voc_block(int16_t out48[24], int heavy_busy)
{
    int i;
    if (!heavy_busy && (playing || q_count() >= 1)) prep_step();
    if (start_hold > 0) start_hold--;
    if (!playing && pstate == P_READY && q_count() >= START_Q && start_hold == 0) {
        playing = 1; f_head = f_cnt = 0; frame_pos = N;
        voc_stats.starts++;
    }
    if (playing) {
        while (f_cnt < 8) {
            if (frame_pos >= N) {
                if (pstate == P_READY) {            /* switch to the prepared frame */
                    rb = 1 - rb; frame_pos = 0; pstate = P_IDLE;
                } else {
                    if (pstate == P_IDLE && q_head == q_tail && f_cnt < 4) {
                        playing = 0;               /* stream ended */
                        imbe_reset();
                        xo_reset();
                    } else if (f_cnt < 4) {
                        voc_stats.underruns++;     /* next frame not ready in time */
                    }
                    break;
                }
            }
            {
                float tmp[4];
                int ns = N - frame_pos < 4 ? N - frame_pos : 4, k;
                render(tmp, ns);
                for (k = 0; k < ns; k++) { fifo[(f_head + f_cnt) % FIFO] = tmp[k]; f_cnt++; }
            }
        }
    }
    if (f_cnt >= 4) {
        for (i = 0; i < 4; i++) {
            up_sample(fifo[f_head] * OUT_GAIN, out48 + i * 6);
            f_head = (f_head + 1) % FIFO; f_cnt--;
        }
        return 1;
    }
    if (up_tail > 0) {                    /* let the filter ring out (cutting it was a click at every stream end) */
        int t = up_tail;
        for (i = 0; i < 4; i++) up_sample(0.0f, out48 + i * 6);
        up_tail = t > 4 ? t - 4 : 0;
        return 1;                         /* still output: the caller zeroes an inactive block */
    }
    for (i = 0; i < 24; i++) out48[i] = 0;
    return playing;
}
