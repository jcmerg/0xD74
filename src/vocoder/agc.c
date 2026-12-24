/*
 * Speech AGC for the decoded digital voice: a port of tcd's AGC (urfd-ng tcd/AGC.h, single band, noise gate, peak
 * limiter), with the settings tcd uses for digital sources (tcd/Configure.h): target -16 dBFS, attack 50 ms,
 * release 500 ms, at most +30 / -24 dB, gate -55 dBFS, gate floor 0 dB (no amplification with the gate closed).
 *
 * Licence: tcd/AGC.h in urfd-ng was written by the same author as this file, who contributes this port to 0xD74
 * under 0xD74's licence (GPL-2.0-or-later, LICENSE); it is not covered by urfd-ng's GPL-3.0.
 *
 * The algorithm is tcd's, per 20 ms frame of 160 samples at 8 kHz: speech level L from the louder 10 ms half of the
 * 75 Hz high-passed frame; noise floor and voicing (normalized autocorrelation, 80-400 Hz pitch) in a 300 Hz
 * high-passed copy; asymmetric level tracking (fast up, down only on clearly voiced speech); boost scaled by the
 * distance to the noise floor; gate with 240 ms hold and a -6 dB/frame fade; peak limiter; linear gain ramps.
 *
 * What differs on the radio:
 *  - it runs per 0.5 ms block of 24 samples at 48 kHz (the vocoder's output, linear interpolation of its 8 kHz
 *    samples): the analysis takes every 6th sample (5, 11, 17, 23: exactly the 8 kHz samples), and the
 *    autocorrelation is summed sample by sample (~650 MAC per block instead of 13k at the frame end);
 *  - the frame's gain is decided at its end and applied to the next frame (tcd: to the same one, 20 ms earlier);
 *    the gain ramps toward it across that frame, block by block;
 *  - the peak limiter works per block, on the 48 kHz samples about to be played (they go out one block later);
 *  - the 75 Hz high-pass only feeds the measurement; the audio keeps its spectrum (the vocoder has no DC or hum);
 *  - one stream at a time, reset at the start of each call.
 */
#include "agc.h"
#ifdef HOST
#include <stdio.h>
#include <stdlib.h>
#endif
#include "mini_libc.h"

#ifdef HOST
#define COLD_AGC
#define HOT_AGC
#define AGC_BSS
#else
#define COLD_AGC __attribute__((section(".ddrtext"), noinline))
/* per block: L2. From DDR its code came through a cold L1P every block (~12k cycles a block, measured 2026-12-20) */
#define HOT_AGC  __attribute__((section(".l2text")))
#define AGC_BSS  __attribute__((section(".hibss")))        /* HIBSS (NOLOAD, not in the image) */
#endif

#define MIN_LAG     20          /* 400 Hz */
#define MAX_LAG     100         /* 80 Hz */
#define NLAG        (MAX_LAG - MIN_LAG + 1)
#define HLEN        (MAX_LAG + 4) /* 300 Hz high-passed samples: the block's 4 and MAX_LAG before them */
#define FRAME       160
#define MIN_SUB     20
#define MIN_WINDOWS 6

/* the vocoder's speech sits ~31 dB below the level tcd's absolute thresholds (target, gate) are made for: its
   upper envelope is about -40 dBFS on a TG91 capture (OUT_GAIN keeps the radio's D-STAR level, the volume and AF
   scaling come after). The measurement is lifted by IN_DB, so tcd's settings apply unchanged and a typical speaker
   gets about +2 dB (median over that capture). */
#define IN_DB       31.0f
#define TARGET_DB   (-16.0f + 3.0f)     /* + ENVELOPE_OFFSET */
#define UP_DB       30.0f
#define DOWN_DB     24.0f
#define ATTACK      0.329679954f        /* 1 - exp(-20 / 50) */
#define RELEASE     0.0392105608f       /* 1 - exp(-20 / 500) */
#define GATE_DB     (-55.0f)
#define GATE_FLOOR  1.0f

typedef struct { float b0, b1, b2, a1, a2; } biquad_t;
static const biquad_t hp75 = { 0.970563868f, -1.94112774f, 0.970563868f, -1.93944294f, 0.942812532f };
static const biquad_t vhp[2] = { { 0.811224959f, -1.62244992f, 0.811224959f, -1.59972172f, 0.645178119f },
                                 { 0.905310711f, -1.81062142f, 0.905310711f, -1.78525721f, 0.835985636f } };

static struct {
    float hp1x, hp1y, hp2[2], vz[2][2];
    float hist[HLEN];
    float c[NLAG], el[NLAG];
    float sq[2], sqb[2];
    int n, blk;
    int frames, voiced_frames;
    float level, noise;
    float min_cur, min_win[MIN_WINDOWS];
    int min_count, min_idx, min_frames;
    float applied, target;
    int open, hold;
} A AGC_BSS;

/* per status window, open frames only: count, gain mean / min / max (dB), level mean, gain histogram in 6 dB bins
   from < -6 dB up to >= +36 dB */
static struct { uint32_t open, shut, hist[9]; float gsum, gmin, gmax, lsum; } S;

static int16_t tenth(float x) { x *= 10.0f; return (int16_t)(x < -32000.0f ? -32000.0f : x > 32000.0f ? 32000.0f : x); }

COLD_AGC void agc_stats(uint32_t w[6])
{
    float n = S.open ? (float)S.open : 1.0f;
    unsigned i;
    w[0] = (S.open & 0xFFFF) | S.shut << 16;
    w[1] = (uint16_t)tenth(S.gsum / n) | (uint32_t)(uint16_t)tenth(S.gmax) << 16;
    w[2] = (uint16_t)tenth(S.gmin) | (uint32_t)(uint16_t)tenth(S.lsum / n) << 16;
    w[3] = (S.hist[0] & 0x3FF) | (S.hist[1] & 0x3FF) << 10 | (S.hist[2] & 0x3FF) << 20;
    w[4] = (S.hist[3] & 0x3FF) | (S.hist[4] & 0x3FF) << 10 | (S.hist[5] & 0x3FF) << 20;
    w[5] = (S.hist[6] & 0x3FF) | (S.hist[7] & 0x3FF) << 10 | (S.hist[8] & 0x3FF) << 20;
    for (i = 0; i < sizeof S / 4; i++) ((uint32_t *)&S)[i] = 0;
}

/* menu 650's level: the target above TARGET_DB. Measured on the radio (2026-12-20, TG 26332 and TG 91, five
   speakers): with +0 dB speech came out 7..20 dB below no AGC, with +8 dB 3..7 dB below (typical speakers; very loud
   ones down to -24 dB). Normal (+13 dB) puts a typical speaker near the level without AGC; Low 8 dB below, High 6 dB
   above. */
static float lvl_db = 13.0f;
void agc_level(int l) { lvl_db = l <= 0 ? 5.0f : l == 1 ? 13.0f : 19.0f; }
/* the target is for AMBE+2 (xombe); Codec2 (M17) decodes hotter and is scaled down after the AGC (hook.c inj_update,
   C2_AGC_DB), so its target is raised by that much: else the AGC took it to the AMBE+2 level first and the scaling
   then left M17 that much too quiet */
static float ofs_db;
void agc_offset(float db) { ofs_db = db; }

static inline __attribute__((always_inline)) float run(const biquad_t *f, float x, float z[2])
{
    float y = f->b0 * x + z[0];
    z[0] = f->b1 * x - f->a1 * y + z[1];
    z[1] = f->b2 * x - f->a2 * y;
    return y;
}

static float db(float ms) { float v = 4.34294482f * mi_logf(ms * (1.0f / (32767.0f * 32767.0f)) + 1e-12f) + IN_DB; return v < -90.0f ? -90.0f : v; }
static float maxf(float a, float b) { return a > b ? a : b; }
static float minf(float a, float b) { return a < b ? a : b; }

COLD_AGC void agc_reset(void)
{
    uint32_t *p = (uint32_t *)&A;
    unsigned i;
    for (i = 0; i < sizeof A / 4; i++) p[i] = 0;
    A.noise = -90.0f;
    A.applied = A.target = 1.0f;
}

/* one block's four 8 kHz samples into the frame's sums. The autocorrelation runs over the four samples at once,
   so each lag's sums are loaded and stored once per block instead of once per sample. hist is linear, oldest first:
   shifted by 4 per block, the block's samples at HLEN - 4 .. HLEN - 1, and lag MIN_LAG + k of sample i at
   HLEN - 4 + i - MIN_LAG - k. */
HOT_AGC static void analyse4(const float s[4])
{
    float v[4];
    int i, k;
    const float *h;
    for (i = 0; i < 4; i++) {
        float x;
        A.hp1y = 0.971382159f * (s[i] - A.hp1x) + 0.942764317f * A.hp1y;
        A.hp1x = s[i];
        x = run(&hp75, A.hp1y, A.hp2);
        v[i] = run(&vhp[1], run(&vhp[0], x, A.vz[0]), A.vz[1]);
        A.sq[A.n >= FRAME / 2] += x * x;
        A.sqb[A.n >= FRAME / 2] += v[i] * v[i];
        A.n++;
    }
    for (i = 0; i < HLEN - 4; i++) A.hist[i] = A.hist[i + 4];
    for (i = 0; i < 4; i++) A.hist[HLEN - 4 + i] = v[i];
    h = &A.hist[HLEN - 4 - MIN_LAG];
    for (k = 0; k < NLAG; k++, h--) {
        A.c[k] += v[0] * h[0] + v[1] * h[1] + v[2] * h[2] + v[3] * h[3];
        A.el[k] += h[0] * h[0] + h[1] * h[1] + h[2] * h[2] + h[3] * h[3];
    }
}

/* the frame's decision (tcd ProcessCore without the audio pass): the target gain for the next frame */
COLD_AGC static void decide(void)
{
    const float L = db(maxf(A.sq[0], A.sq[1]) * (2.0f / FRAME)), E = db(maxf(A.sqb[0], A.sqb[1]) * (2.0f / FRAME));
    float e0 = A.sqb[0] + A.sqb[1], r = 0.0f, snr, gain_db, gain;
    int k, voiced, speech;

    if (e0 >= 1.0f * FRAME)                        /* voicing: highest normalized autocorrelation, compared squared */
        for (k = 0; k < NLAG; k++)
            if (A.c[k] > 0.0f && A.el[k] > 0.0f && A.c[k] * A.c[k] > r * r * e0 * A.el[k])
                r = A.c[k] * mi_sqrtf(1.0f / (e0 * A.el[k]));
    if (r > 1.0f) r = 1.0f;

    if (A.frames == 0) { A.level = TARGET_DB; A.min_cur = E; }
    if (E < A.noise) A.noise += 0.5f * (E - A.noise);
    else if (E - A.noise < 6.0f && r < 0.6f) A.noise += 0.2f * (E - A.noise);
    A.min_cur = minf(A.min_cur, E);
    if (++A.min_frames >= MIN_SUB) {
        A.min_win[A.min_idx] = A.min_cur;
        A.min_idx = (A.min_idx + 1) % MIN_WINDOWS;
        if (A.min_count < MIN_WINDOWS) A.min_count++;
        A.min_frames = 0;
        A.min_cur = E;
        if (A.min_count == MIN_WINDOWS) {
            float m = A.min_win[0];
            for (k = 1; k < MIN_WINDOWS; k++) m = minf(m, A.min_win[k]);
            A.noise = maxf(A.noise, m);
        }
    }
    A.frames++;

    snr = E - A.noise;
    voiced = r >= 0.6f;
    speech = E >= GATE_DB && (snr >= 9.0f || (voiced && snr >= 3.0f));
    if (speech) {
        float d = maxf(L - A.level, -10.0f), a = 0.0f;
        if (d > 10.0f) a = 0.5f;
        else if (d > 0.0f) a = ATTACK;
        else if (voiced && A.voiced_frames < 10 && snr >= 15.0f) a = maxf(RELEASE, 0.3f);
        else if (voiced && snr >= 25.0f) a = RELEASE;
        else if (r >= 0.4f && snr >= 10.0f) a = 0.2f * RELEASE;
        A.level += a * d;
        if (voiced && snr >= 15.0f) A.voiced_frames++;
    }

    gain_db = TARGET_DB + lvl_db + ofs_db - A.level;
    if (gain_db > UP_DB) gain_db = UP_DB;
    if (gain_db < -DOWN_DB) gain_db = -DOWN_DB;
    if (gain_db > 0.0f) gain_db *= maxf(0.0f, minf(1.0f, (A.level - A.noise) * (1.0f / 20.0f)));
    gain = mi_expf(gain_db * 0.115129255f);

    if (speech) { A.open = 1; A.hold = 0; }
    else if (A.open && ++A.hold > 12) A.open = 0;
    if (A.open) A.target = gain;
    else A.target = minf(maxf(minf(gain, GATE_FLOOR), A.applied * 0.5f), A.applied);
    if (A.open) {                                   /* statistics for the status packets (agc_stats) */
        int b = (int)((gain_db + 12.0f) * (1.0f / 6.0f));
        S.hist[b < 0 ? 0 : b > 8 ? 8 : b]++;
        S.gsum += gain_db; S.lsum += A.level;
        if (S.open == 0 || gain_db > S.gmax) S.gmax = gain_db;
        if (S.open == 0 || gain_db < S.gmin) S.gmin = gain_db;
        S.open++;
    } else S.shut++;

#ifdef HOST
    {   /* AGC_TRACE=1: one line per frame (L, E, noise, voicing, level, gate, gain) */
        static int tr = -1;
        if (tr < 0) tr = getenv("AGC_TRACE") != 0;
        if (tr) fprintf(stderr, "agc L %6.1f E %6.1f N %6.1f r %.2f lvl %6.1f %s gain %+5.1f dB\n", L, E, A.noise, r,
                        A.level, A.open ? "open" : "shut", 8.68588964f * mi_logf(A.target));
    }
#endif
    for (k = 0; k < NLAG; k++) A.c[k] = A.el[k] = 0.0f;
    A.sq[0] = A.sq[1] = A.sqb[0] = A.sqb[1] = 0.0f;
    A.n = 0;
}

HOT_AGC void agc_block(int16_t v[24])
{
    float peak = 1.0f, lim, gs, ge, step;
    int i;
    { float s4[4] = { (float)v[5], (float)v[11], (float)v[17], (float)v[23] }; analyse4(s4); }
    for (i = 0; i < 24; i++) peak = maxf(peak, (float)(v[i] < 0 ? -v[i] : v[i]));
#ifdef HOST
    if (getenv("AGC_TRACE")) { static float pk; pk = maxf(pk, peak); if (A.blk == FRAME / 4 - 1) { fprintf(stderr, "pk %5.0f ", pk); pk = 0; } }
#endif
    /* toward the target by the frame's end, then limited so this block cannot clip */
    ge = A.applied + (A.target - A.applied) / (float)(FRAME / 4 - A.blk);
    lim = 32000.0f / peak;
    gs = minf(A.applied, lim);
    ge = minf(ge, lim);
    step = (ge - gs) * (1.0f / 24.0f);
    for (i = 0; i < 24; i++) {
        float s = (float)v[i] * (gs + step * (float)(i + 1));
        v[i] = (int16_t)(s > 32767.0f ? 32767.0f : s < -32767.0f ? -32767.0f : s);
    }
    A.applied = ge;
    if (++A.blk >= FRAME / 4) { A.blk = 0; decide(); }
}
