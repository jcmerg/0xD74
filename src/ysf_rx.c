/*
 * YSF receiver (see ysf_rx.h).
 */
#include "ysf_rx.h"
#include "golay24.h"
#include "vocoder/imbe.h"
#if YSF_SOFT
#include "k5.h"
#endif
#ifdef YSF_TRACE
#include <stdio.h>
#define TRACE(...) printf(__VA_ARGS__)
#else
#define TRACE(...) do { } while (0)
#endif

#ifdef __TMS320C6X__
#define YSF_COLD __attribute__((section(".ddrtext"), noinline))
#else
#define YSF_COLD
#endif

#define FRAME_SPACING  (YSF_SYMS * DMR_SPS)   /* 4800 samples = 100 ms */
#define FLY_MAX        3                       /* consecutive frames decoded without a detected sync */
#define FLY_MIN_C2     0.50f                   /* sync fit quality needed to flywheel */
#define ASSUME_MAX     5                       /* consecutive bad-FICH frames treated as voice */

static const uint8_t ysf_sync_bytes[5] = {0xD4, 0x71, 0xC9, 0x63, 0x4D};
static const uint8_t whitening[20] = {0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
                                      0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8};
static signed char sync_sym[YSF_SYNC_SYMS];
static int tables_ok;

/* ---------------- small helpers ---------------- */

static int rd(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
static void wr(uint8_t *p, int i, int b)
{
    if (b) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); else p[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}

static int dibit_level(int d) { return d == 1 ? 3 : d == 0 ? 1 : d == 2 ? -1 : -3; }

static int slice_dibit(float v)
{
    if (v >= 2.0f) return 1;       /* +3 */
    if (v >= 0.0f) return 0;       /* +1 */
    if (v >= -2.0f) return 2;      /* -1 */
    return 3;                      /* -3 */
}

YSF_COLD static void build_tables(void) { golay24_init(); tables_ok = 1; }

/* 24-bit Golay(24,12) word (MSB first in 3 bytes) -> 12 data bits; *errs += corrected (shared table, golay24.c) */
static unsigned golay24_decode(const uint8_t *p, int *errs)
{
    return golay24_data(((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2], errs);
}

/* CRC-CCITT as MMDVM checkCCITT162: poly 0x1021, init 0, inverted, big-endian at the end */
static int crc_ok(const uint8_t *p, int n)
{
    uint16_t c = 0;
    int i, b;
    for (i = 0; i < n - 2; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (b = 0; b < 8; b++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
    }
    c = (uint16_t)~c;
    return p[n - 2] == (uint8_t)(c >> 8) && p[n - 1] == (uint8_t)c;
}

#if YSF_SOFT
/* ---------------- soft-decision Viterbi (k5.c, as NXDN and M17) ---------------- */
static uint8_t vsoft[360], vbits[180];

/* slopes of the soft bits (k5_soft) */
#ifndef YSF_SL_H
#define YSF_SL_H 1.5f
#define YSF_SL_L 1.4f
#endif

/* pair i of the interleaver is symbol i / cols + 20 * (i % cols) of the field. The field starts at symbol first after
   the sync and has span symbols in each 72-symbol block of the payload (span 0: contiguous) */
YSF_COLD static void vit_soft(const ysf_rx_t *y, int first, int span, int cols, int pairs, uint8_t *out, int nbits)
{
    const uint8_t *restrict sp = y->soft + 2 * first;
    uint8_t *restrict vp = vsoft;
    int c, i, k, n = 0, left = span;                 /* n = symbol of the field, left = until its block's end */
    k5_touch(vsoft, 2 * pairs);
    for (c = 0; c < cols; c++)
        for (i = c; i < pairs; i += cols) {          /* pairs = 20 * cols */
            vp[2 * i] = sp[2 * n]; vp[2 * i + 1] = sp[2 * n + 1];
            n++;
            if (span && --left == 0) { left = span; n += 72 - span; }
        }
    k5_decode(vsoft, pairs, vbits, nbits);
    for (i = 0; i < nbits >> 3; i++) {               /* nbits: whole bytes */
        unsigned v = 0;
        for (k = 0; k < 8; k++) v = v << 1 | vbits[8 * i + k];
        out[i] = (uint8_t)v;
    }
}

/* the frame's symbols after the sync: hard dibits, packed, and soft bits. Two loops that the DSP can run in parallel */
YSF_COLD static void slice_soft(const float *restrict sv, float c, float ig, uint8_t *restrict bytes, uint8_t *restrict soft)
{
    static uint8_t dib[YSF_SYMS - YSF_SYNC_SYMS];
    uint8_t *restrict dp = dib;
    int k;
    k5_touch(dib, sizeof dib); k5_touch(soft, 2 * (YSF_SYMS - YSF_SYNC_SYMS)); k5_touch(bytes, (YSF_SYMS - YSF_SYNC_SYMS) / 4);
    for (k = 0; k < YSF_SYMS - YSF_SYNC_SYMS; k++) {
        float v = (sv[k] - c) * ig;
        dp[k] = (uint8_t)((v < 0.0f) << 1 | ((v >= 2.0f) | (v < -2.0f)));      /* slice_dibit */
        soft[2 * k] = (uint8_t)k5_soft_h(v, YSF_SL_H);
        soft[2 * k + 1] = (uint8_t)k5_soft_l(v, YSF_SL_L);
    }
    for (k = 0; k < (YSF_SYMS - YSF_SYNC_SYMS) / 4; k++)
        bytes[k] = (uint8_t)(dp[4 * k] << 6 | dp[4 * k + 1] << 4 | dp[4 * k + 2] << 2 | dp[4 * k + 3]);
}
#endif
#if !YSF_SOFT || defined(DBG_FECBENCH)
/* ---------------- Viterbi K=5 r=1/2 (g1 = 1+D3+D4, g2 = 1+D1+D2+D4), as MMDVM ---------------- */
static uint16_t vm_a[16], vm_b[16], *vm_old, *vm_new;
static uint16_t vdec[180];
static int vn;

static void vit_start(void)
{
    int i;
    for (i = 0; i < 16; i++) vm_a[i] = vm_b[i] = 0;
    vm_old = vm_a; vm_new = vm_b; vn = 0;
}

static void vit_step(int s0, int s1)
{
    static const uint8_t bt1[8] = {0, 0, 0, 0, 1, 1, 1, 1};
    static const uint8_t bt2[8] = {0, 1, 1, 0, 0, 1, 1, 0};
    uint16_t d = 0, *t;
    int i;
    for (i = 0; i < 8; i++) {
        int j = 2 * i;
        unsigned metric = (unsigned)((bt1[i] ^ s0) + (bt2[i] ^ s1));
        unsigned m0 = vm_old[i] + metric, m1 = vm_old[i + 8] + (2 - metric);
        int d0 = m0 >= m1;
        vm_new[j] = (uint16_t)(d0 ? m1 : m0);
        m0 = vm_old[i] + (2 - metric); m1 = vm_old[i + 8] + metric;
        {
            int d1 = m0 >= m1;
            vm_new[j + 1] = (uint16_t)(d1 ? m1 : m0);
            d |= (uint16_t)((d1 << (j + 1)) | (d0 << j));
        }
    }
    vdec[vn++] = d;
    t = vm_old; vm_old = vm_new; vm_new = t;
}

static void vit_chainback(uint8_t *out, int nbits)
{
    uint32_t state = 0;
    int n = vn;
    while (nbits-- > 0) {
        int bit;
        --n;
        bit = (vdec[n] >> (state >> 4)) & 1;
        state = ((uint32_t)bit << 7) | (state >> 1);
        wr(out, nbits, bit);
    }
}

/* de-interleave rows of 2-bit pairs: pair index i -> bit 2*(i / cols) + 40*(i % cols) */
static void vit_run(const uint8_t *src, int cols, int pairs)
{
    int i;
    vit_start();
    for (i = 0; i < pairs; i++) {
        int n = 2 * (i / cols) + 40 * (i % cols);
        vit_step(rd(src, n), rd(src, n + 1));
    }
}

#endif

#if defined(DBG_FECBENCH) && YSF_SOFT
/* cycles: case 0 = soft FICH, 1 = soft header DCH, 2 = the hard decoder's FICH, 3 = its header DCH, 4 = a frame sliced, with its soft bits */
YSF_COLD uint32_t ysf_bench(const ysf_rx_t *y, int c, uint32_t (*tsc)(void))
{
#ifdef __TMS320C6X__
    static uint8_t sb[2 * (YSF_SYMS - YSF_SYNC_SYMS)] __attribute__((section(".ddrbss")));
#else
    static uint8_t sb[2 * (YSF_SYMS - YSF_SYNC_SYMS)];
#endif
    uint8_t out[24], fb[115];
    uint32_t t = tsc();
    if (c == 0) vit_soft(y, 0, 0, 5, 100, out, 96);
    else if (c == 1) vit_soft(y, 100, 36, 9, 180, out, 176);
    else if (c == 2) { vit_run(y->frame + 5, 5, 100); vit_chainback(out, 96); }
    else if (c == 3) { vit_run(y->frame + 5, 9, 180); vit_chainback(out, 176); }
    else slice_soft(y->sv, 0.0f, 0.001f, fb, sb);
    return tsc() - t;
}
#endif

/* ---------------- frame decode ---------------- */

YSF_COLD static int decode_fich(ysf_rx_t *y)
{
    uint8_t out[13];
    int errs = 0, i;
    unsigned b0, b1, b2, b3;
    for (i = 0; i < 13; i++) out[i] = 0;
#if YSF_SOFT
    vit_soft(y, 0, 0, 5, 100, out, 96);
#else
    vit_run(y->frame + 5, 5, 100);
    vit_chainback(out, 96);
#endif
    b0 = golay24_decode(out + 0, &errs);
    b1 = golay24_decode(out + 3, &errs);
    b2 = golay24_decode(out + 6, &errs);
    b3 = golay24_decode(out + 9, &errs);
    y->fich[0] = (uint8_t)(b0 >> 4);
    y->fich[1] = (uint8_t)(((b0 << 4) & 0xF0) | ((b1 >> 8) & 0x0F));
    y->fich[2] = (uint8_t)b1;
    y->fich[3] = (uint8_t)(b2 >> 4);
    y->fich[4] = (uint8_t)(((b2 << 4) & 0xF0) | ((b3 >> 8) & 0x0F));
    y->fich[5] = (uint8_t)b3;
    return crc_ok(y->fich, 6);
}

/* header / terminator: CSD1 = dest(10) + src(10) */
YSF_COLD static int decode_hdr_dch(ysf_rx_t *y)
{
    uint8_t out[23];
    int i;
#if YSF_SOFT
    vit_soft(y, 100, 36, 9, 180, out, 176);
#else
    uint8_t dch[45];
    int k;
    for (i = 0; i < 5; i++) for (k = 0; k < 9; k++) dch[i * 9 + k] = y->frame[30 + i * 18 + k];
    for (i = 0; i < 23; i++) out[i] = 0;
    vit_run(dch, 9, 180);
    vit_chainback(out, 176);
#endif
    if (!crc_ok(out, 22)) return 0;
    for (i = 0; i < 20; i++) out[i] ^= whitening[i];
    for (i = 0; i < 10; i++) { y->dst[i] = (char)out[i]; y->src[i] = (char)out[10 + i]; }
    return 1;
}

/* V/D mode 2 data channel: 10 bytes (fn 0 = dest, 1 = src, ...) */
YSF_COLD static int decode_vd2_dch(ysf_rx_t *y, uint8_t out10[10])
{
    uint8_t out[13];
    int i;
#if YSF_SOFT
    vit_soft(y, 100, 20, 5, 100, out, 96);
#else
    uint8_t dch[25];
    int k;
    for (i = 0; i < 5; i++) for (k = 0; k < 5; k++) dch[i * 5 + k] = y->frame[30 + i * 18 + k];
    for (i = 0; i < 13; i++) out[i] = 0;
    vit_run(dch, 5, 100);
    vit_chainback(out, 96);
#endif
    if (!crc_ok(out, 12)) return 0;
    for (i = 0; i < 10; i++) out10[i] = out[i] ^ whitening[i];
    return 1;
}

YSF_COLD static void decode_vd2_voice(ysf_rx_t *y)
{
    uint8_t vch[13];
    char d[49];
    int j, i;
    for (j = 0; j < 5; j++) {
        int off = 30 * 8 + j * 144 + 40, errs = 0;
        for (i = 0; i < 13; i++) vch[i] = 0;
        for (i = 0; i < 104; i++) wr(vch, i, rd(y->frame, off + 4 * (i % 26) + i / 26));
        for (i = 0; i < 13; i++) vch[i] ^= whitening[i];
        for (i = 0; i < 27; i++) {
            int v = rd(vch, 3 * i) + rd(vch, 3 * i + 1) + rd(vch, 3 * i + 2);
            d[i] = (char)(v >= 2);
            if (v == 1 || v == 2) errs++;
        }
        for (i = 0; i < 22; i++) d[27 + i] = (char)rd(vch, 81 + i);
        y->n_vframes++;
        y->n_vch_errs += (uint32_t)errs;
        if (y->voice_cb) y->voice_cb(y->ctx, d, errs > 6 ? 4 : 0);
    }
}

/* ---------------- symbol timing / levels ---------------- */

/* least-squares fit of the sync symbols ending at ts; returns normalised correlation^2 */
static float sync_fit(ysf_rx_t *y, uint32_t ts, float *g, float *c)
{
    float sy = 0, ss = 0, s1 = 0, y1 = 0, yy = 0, n = (float)YSF_SYNC_SYMS, den, cov, vy;
    int k;
    for (k = 0; k < YSF_SYNC_SYMS; k++) {
        float v = DMR_YAT(y->fe, ts - (uint32_t)(YSF_SYNC_SYMS - 1 - k) * DMR_SPS), s = (float)sync_sym[k];
        sy += s * v; ss += s * s; s1 += s; y1 += v; yy += v * v;
    }
    den = n * ss - s1 * s1;
    cov = n * sy - s1 * y1;
    vy = n * yy - y1 * y1;
    if (den <= 0 || vy <= 0) { *g = 0; *c = 0; return 0; }
    *g = cov / den;
    *c = (y1 - *g * s1) / n;
    return cov * cov / (den * vy);
}

YSF_COLD static int start_frame(ysf_rx_t *y, uint32_t t, int search, float min_c2)
{
    float best = -1, g = 0, c = 0;
    int d, best_d = 0;
    for (d = -search; d <= search; d++) {
        float gg, cc, q = sync_fit(y, t + (uint32_t)d, &gg, &cc);
        if (q > best) { best = q; best_d = d; g = gg; c = cc; }
    }
    if (best < min_c2 || g == 0.0f) return 0;
    y->ts = t + (uint32_t)best_d; y->g = g; y->c = c;
    y->nsym = 0; y->active = 1;
    return 1;
}

YSF_COLD static void on_sync(void *ctx, uint32_t t, int sign, float c2)
{
    ysf_rx_t *y = (ysf_rx_t *)ctx;
    (void)sign; (void)c2;
    y->n_sync++;
    TRACE("sync t %u sign %d c2 %.3f active %d nsym %d ready %d fly_ok %d\n", t, sign, c2, y->active, y->nsym, y->ready, y->fly_ok);
    if (y->ready) return;                         /* previous frame not decoded yet */
    if (y->fly_ok) {
        /* established stream: syncs only count on the 100 ms frame grid */
        int32_t de = (int32_t)(t - y->expect);
        if (de < -30 || de > 30) return;
    }
    /* keep the better start: a frame being collected only yields to a stronger sync (payload bits can
       correlate ~0.8 with the sync pattern, e.g. inside a terminator's callsign data) */
    if (y->active && c2 <= y->start_c2) return;
    if (start_frame(y, t, 1, 0.0f)) {
        int32_t de = (int32_t)(y->ts - y->expect);
        y->start_c2 = c2;
        y->on_grid = y->fly_ok && de > -20 && de < 20;
        if (y->on_grid) y->fly_run = 0;
    }
}

void ysf_rx_block(ysf_rx_t *y)
{
    dmr_rx_t *fe = y->fe;
    if (y->active) {
        while (y->nsym < YSF_SYMS - YSF_SYNC_SYMS) {
            uint32_t tt = y->ts + (uint32_t)(y->nsym + 1) * DMR_SPS;
            if ((int32_t)(fe->t - 1 - tt) < 0) break;
            y->sv[y->nsym++] = DMR_YAT(fe, tt);
        }
        if (y->nsym == YSF_SYMS - YSF_SYNC_SYMS) { y->active = 0; y->ready = 1; y->ready_ts = y->ts; }
    } else if (!y->ready && y->fly_ok && (int32_t)(fe->t - (y->expect + 12)) >= 0) {
        y->fly_ok = 0;
        if (y->fly_run < FLY_MAX && (int32_t)(fe->t - y->expect) < 200 &&
            start_frame(y, y->expect, 2, FLY_MIN_C2)) {
            y->start_c2 = FLY_MIN_C2;
            y->on_grid = 1;
            y->fly_run++;
            y->n_fly++;
        }
    }
}

static float ls_g, ls_c;
static void level_refit(ysf_rx_t *y)
{
    /* decision-directed least squares over the payload symbols */
    float sy = 0, ss = 0, s1 = 0, y1 = 0, ig = 1.0f / y->g, n = (float)(YSF_SYMS - YSF_SYNC_SYMS), den;
    int k;
    for (k = 0; k < YSF_SYMS - YSF_SYNC_SYMS; k++) {
        float v = y->sv[k], s = (float)dibit_level(slice_dibit((v - y->c) * ig));
        sy += s * v; ss += s * s; s1 += s; y1 += v;
    }
    den = n * ss - s1 * s1;
    ls_g = y->g; ls_c = y->c;
    if (den > 0) {
        float g = (n * sy - s1 * y1) / den;
        if ((g > 0) == (y->g > 0) && g != 0.0f) { ls_g = g; ls_c = (y1 - g * s1) / n; }
    }
}

/* stage 1: header / terminator callsigns, or V/D2 DCH (FN 0 dest, FN 1 source) */
YSF_COLD static void service_dch(ysf_rx_t *y)
{
    if (y->fi == 0 || y->fi == 2) {
        if (decode_hdr_dch(y)) {
            y->n_csd_ok++; y->have_src = 1;
            if (y->call_cb) y->call_cb(y->ctx, y->fi == 0 ? 0 : 2, y->src, y->dst, y->dgid);
        } else y->n_csd_bad++;
    } else {
        uint8_t o[10];
        if (decode_vd2_dch(y, o)) {
            int i;
            y->n_csd_ok++;
            for (i = 0; i < 10; i++) { if (y->fn == 0) y->dst[i] = (char)o[i]; else y->src[i] = (char)o[i]; }
            if (y->fn == 1) {
                y->have_src = 1;
                if (y->call_cb) y->call_cb(y->ctx, 1, y->src, (const char *)0, y->dgid);
            }
        } else y->n_csd_bad++;
    }
}

/* stage 0: slice the frame (the FICH decode follows as stage 3) */
YSF_COLD static void service_fich(ysf_rx_t *y)
{
    int k;
    float ig;
    y->ready = 0;
    y->want_voice = 0;
    if (!tables_ok) build_tables();
    level_refit(y);
    ig = 1.0f / ls_g;
    for (k = 0; k < 5; k++) y->frame[k] = ysf_sync_bytes[k];
#if YSF_SOFT
    slice_soft(y->sv, ls_c, ig, y->frame + 5, y->soft);
#else
    for (k = 0; k < YSF_SYMS - YSF_SYNC_SYMS; k++) {
        int d = slice_dibit((y->sv[k] - ls_c) * ig), bit = 2 * (k + YSF_SYNC_SYMS);
        wr(y->frame, bit, d >> 1); wr(y->frame, bit + 1, d & 1);
    }
#endif
    TRACE("frame ts %u g %.1f c %.1f -> refit g %.1f c %.1f ", y->ready_ts, y->g, y->c, ls_g, ls_c);
    y->stage = 3;                          /* the FICH decode in the next slice: each half ~40k cycles */
}

/* VW (voice FR mode): the payload's five 144-bit blocks are IMBE frames with P25's FEC (imbe_ecc); in the first
   frame after the header (FN 0, FT 1) the first three hold data (the radio id), so only the last two are voice.
   Within a block, bit 24 r + j of the code word (rows c0..c7 in order, MSB first) is sent at 6 j + (r ^ (j & 1)). */
YSF_COLD static void decode_vw_voice(ysf_rx_t *y)
{
    static const unsigned char rlen[8] = {23, 23, 23, 23, 15, 15, 15, 7};
    char fr[8][23], d[88];
    int off = 30 * 8 + y->vw_j * 144, r = 0, t = 0, i, errs;
    for (i = 0; i < 144; i++) {
        fr[r][rlen[r] - 1 - t] = (char)rd(y->frame, off + 6 * (i % 24) + ((i / 24) ^ (i & 1)));
        if (++t == rlen[r]) { r++; t = 0; }
    }
    errs = imbe_ecc(fr, d, 0);
    y->n_vframes++;
    y->n_vch_errs += (uint32_t)errs;
    if (y->imbe_cb) y->imbe_cb(y->ctx, d, errs);
    y->vw_j++;
}

/* the stage that plays the frame's voice: VW starts at its first voice block */
static int voice_stage(ysf_rx_t *y)
{
    if (y->dt != 3) return 2;
    y->vw_j = y->fn == 0 && y->ft == 1 ? 3 : 0;
    return 4;
}

/* stage 3: decode the FICH, plan the remaining stages */
YSF_COLD static void service_fich_dec(ysf_rx_t *y)
{
    int want_dch = 0;
    if (!decode_fich(y)) {
        TRACE("FICH BAD\n");
        y->n_fich_bad++;
        if (y->on_grid && y->last_vd2 && y->assumed_run < ASSUME_MAX) {
            /* established V/D2 call: the FICH is the weakest part; keep the voice */
            y->assumed_run++; y->n_assumed++;
            y->fn = (y->fn + 1) % (y->ft + 1);
            y->expect = y->ready_ts + FRAME_SPACING; y->fly_ok = 1;
            y->last_ok_t = y->fe->t;
            y->want_voice = 1;
        } else {
            y->last_vd2 = 0;
        }
    } else {
        y->n_fich_ok++;
        y->assumed_run = 0;
        y->last_ok_t = y->fe->t;
        y->expect = y->ready_ts + FRAME_SPACING; y->fly_ok = 1;
        y->fi = y->fich[0] >> 6;
        y->fn = (y->fich[1] >> 3) & 7; y->ft = y->fich[1] & 7;
        y->dt = y->fich[2] & 3;
        y->dgid = y->fich[3] & 0x7F;
        TRACE("FI %d DT %d FN %d FT %d DGID %d\n", y->fi, y->dt, y->fn, y->ft, y->dgid);
        y->last_vd2 = y->fi == 1 && (y->dt == 2 || y->dt == 3);
        if (y->fi == 0 || y->fi == 2) {
            if (y->fi == 0) y->n_hdr++; else { y->n_term++; y->fly_ok = 0; }
            want_dch = 1;
        } else if (y->fi == 1 && y->dt == 2) {
            y->n_vd2++;
            want_dch = y->fn <= 1;
            y->want_voice = 1;
        } else if (y->fi == 1 && y->dt == 3) {
            y->n_vw++;
            y->want_voice = 1;
        } else {
            y->n_other_dt++;                       /* V/D mode 1, data FR: not yet */
        }
    }
    y->stage = want_dch ? 1 : y->want_voice ? voice_stage(y) : 0;
}

int ysf_rx_service(ysf_rx_t *y)
{
    uint32_t t0;
    int st = y->stage;
    if (st == 0 && !y->ready) return 0;
    t0 = y->tsc ? y->tsc() : 0;
    if (st == 0) service_fich(y);
    else if (st == 3) service_fich_dec(y);
    else if (st == 1) { service_dch(y); y->stage = y->want_voice ? voice_stage(y) : 0; }
    else if (st == 4) { decode_vw_voice(y); if (y->vw_j >= 5) y->stage = 0; }
    else { decode_vd2_voice(y); y->stage = 0; }
    if (y->tsc) {
        uint32_t dt = y->tsc() - t0;
        if (dt > y->dec_cyc_max) y->dec_cyc_max = dt;
        if (dt > y->stage_cyc_max[st == 3 ? 0 : st == 4 ? 2 : st]) y->stage_cyc_max[st == 3 ? 0 : st == 4 ? 2 : st] = dt;   /* FICH: both halves; VW: voice */
    }
    return 1;
}

YSF_COLD void ysf_rx_restart(ysf_rx_t *y)
{
    y->active = 0; y->ready = 0; y->stage = 0; y->fly_ok = 0; y->fly_run = 0; y->last_vd2 = 0; y->assumed_run = 0;
}

YSF_COLD int ysf_rx_init(ysf_rx_t *y, dmr_rx_t *fe, ysf_voice_cb vcb, ysf_call_cb ccb, void *ctx)
{
    unsigned i;
    unsigned char *z = (unsigned char *)y;
    for (i = 0; i < sizeof(*y); i++) z[i] = 0;
    y->fe = fe; y->voice_cb = vcb; y->call_cb = ccb; y->ctx = ctx;
    for (i = 0; i < YSF_SYNC_SYMS; i++)
        sync_sym[i] = (signed char)dibit_level((ysf_sync_bytes[i >> 2] >> (6 - 2 * (i & 3))) & 3);
    if (!tables_ok) build_tables();
    return dmr_rx_add_sync(fe, sync_sym, YSF_SYNC_SYMS, 0.86f, on_sync, y);
}
