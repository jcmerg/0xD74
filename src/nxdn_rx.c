/*
 * NXDN receiver, see nxdn_rx.h.
 */
#include "nxdn_rx.h"
#include "k5.h"
#include "nxdn_rrc.h"

#ifdef __TMS320C6X__
#define NX_COLD __attribute__((section(".ddrtext"), noinline))
#define NX_HOT  __attribute__((section(".l2text")))   /* per sample: L2 */
#else
#define NX_COLD
#define NX_HOT
#endif

#ifdef NXDN_TRACE
#include <stdio.h>
#define TRACE(...) printf(__VA_ARGS__)
#else
#define TRACE(...) do { } while (0)
#endif

#define FLY_MAX     4                 /* frames decoded on the grid without a detected FSW */
#define FLY_MIN_C2  0.45f
#define SYNC_THR    0.86f
#define YAT(n, tt)  ((n)->y[(uint32_t)(tt) & (NXDN_RB - 1)])
#define LICH_SOFT   3                 /* LICH symbols are always +-3: max inner-level symbols tolerated */

/* scrambler over the 384-bit frame (MMDVMHost NXDNControl): only the first bit of a dibit = symbol sign */
const uint8_t nxdn_scrambler[48] = {
    0x00, 0x00, 0x00, 0x82, 0xA0, 0x88, 0x8A, 0x00, 0xA2, 0xA8, 0x82, 0x8A, 0x82, 0x02,
    0x20, 0x08, 0x8A, 0x20, 0xAA, 0xA2, 0x82, 0x08, 0x22, 0x8A, 0xAA, 0x08, 0x28, 0x88,
    0x28, 0x28, 0x00, 0x0A, 0x02, 0x82, 0x20, 0x28, 0x82, 0x2A, 0xAA, 0x20, 0x22, 0x80,
    0xA8, 0x8A, 0x08, 0xA0, 0xAA, 0x02 };

static const uint8_t fsw_bytes[3] = { 0xCD, 0xF5, 0x90 };   /* 20 bits */
static signed char fsw_sym[NXDN_SYNC_SYMS];

/* DSD/dmr_rx AMBE de-interleave: channel dibit i -> ambe_fr[W][X] (as DSD/mbelib; first bit), fr[Y][Z] (second) */
static const signed char rW[36] = {0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2};
static const signed char rX[36] = {23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4};
static const signed char rY[36] = {0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3};
static const signed char rZ[36] = {5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0};

static int dibit_level(int d) { return d == 1 ? 3 : d == 0 ? 1 : d == 2 ? -1 : -3; }

int nxdn_lich_parity(uint8_t lich)
{
    /* as MMDVMHost CNXDNLICH::getParity */
    uint8_t h = lich & 0xF0;
    return h == 0x80 || h == 0xB0;
}

uint8_t nxdn_crc6(const uint8_t *bits, int n)
{
    uint8_t crc = 0x3F;
    int i;
    for (i = 0; i < n; i++) {
        int b2 = (crc & 0x20) != 0;
        crc = (uint8_t)(crc << 1);
        if ((bits[i] & 1) ^ b2) crc ^= 0x27;
    }
    return crc & 0x3F;
}

uint16_t nxdn_crc12(const uint8_t *bits, int n)
{
    uint16_t crc = 0x0FFF;
    int i;
    for (i = 0; i < n; i++) {
        int b2 = (crc & 0x0800) != 0;
        crc = (uint16_t)(crc << 1);
        if ((bits[i] & 1) ^ b2) crc ^= 0x080F;
    }
    return crc & 0x0FFF;
}

/* ---------------- channel decoders on the soft frame ---------------- */
static uint8_t cbuf[2 * 100], dbits[100];

/* SACCH: 60 bits -> 26 data bits (+CRC6); returns 1 if the CRC holds */
NX_COLD static int decode_sacch(nxdn_rx_t *n, uint8_t out26[26])
{
    int i, p, k = 0;
    for (p = 0; p < 72; p++) {
        if (NXDN_SACCH_PUNC(p)) cbuf[p] = K5_ERASE;
        else { cbuf[p] = n->soft[NXDN_OFS_SACCH + NXDN_SACCH_IL(k)]; k++; }
    }
    k5_decode(cbuf, 36, dbits, 32);
    {
        uint8_t crc = 0;
        for (i = 0; i < 6; i++) crc = (uint8_t)((crc << 1) | dbits[26 + i]);
        if (crc != nxdn_crc6(dbits, 26)) return 0;
    }
    for (i = 0; i < 26; i++) out26[i] = dbits[i];
    return 1;
}

/* FACCH1 at bit offset ofs: 144 bits -> 80 data bits (+CRC12) */
NX_COLD static int decode_facch1(nxdn_rx_t *n, int ofs, uint8_t out80[80])
{
    int i, p, k = 0;
    for (p = 0; p < 192; p++) {
        if (NXDN_FACCH_PUNC(p)) cbuf[p] = K5_ERASE;
        else { cbuf[p] = n->soft[ofs + NXDN_FACCH_IL(k)]; k++; }
    }
    k5_decode(cbuf, 96, dbits, 92);
    {
        uint16_t crc = 0;
        for (i = 0; i < 12; i++) crc = (uint16_t)((crc << 1) | dbits[80 + i]);
        if (crc != nxdn_crc12(dbits, 80)) return 0;
    }
    for (i = 0; i < 80; i++) out80[i] = dbits[i];
    return 1;
}

static unsigned l3_bits(const uint8_t *b, int from, int len)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < len; i++) v = (v << 1) | (b[from + i] & 1);
    return v;
}

NX_COLD static void emit_voice(nxdn_rx_t *n, int ofs)
{
    char fr[4][24];
    int i;
    for (i = 0; i < 96; i++) ((char *)fr)[i] = 0;
    for (i = 0; i < 36; i++) {
        fr[(int)rW[i]][(int)rX[i]] = (char)(n->soft[ofs + 2 * i] > K5_ERASE);
        fr[(int)rY[i]][(int)rZ[i]] = (char)(n->soft[ofs + 2 * i + 1] > K5_ERASE);
    }
    n->n_vframes++;
    if (n->voice_cb) n->voice_cb(n->ctx, fr);
}

/* VCALL / TX_REL layer-3 message (bits one per byte) */
NX_COLD static void l3_call(nxdn_rx_t *n, const uint8_t *l3, int kind)
{
    unsigned type = l3_bits(l3, 2, 6);
    if (type != 0x01 && type != 0x08) return;
    n->grp = !l3[16];                                  /* octet 2 bit 7: 1 = individual */
    n->src = l3_bits(l3, 24, 16);
    n->dst = l3_bits(l3, 40, 16);
    if (type == 0x08) {
        n->n_term++;
        n->in_call = 0;
        if (n->call_cb) n->call_cb(n->ctx, 2, n->src, n->dst, n->grp, n->ran);
        n->fly_ok = 0;
    } else {
        if (kind == 0) n->n_hdr++; else n->n_late++;
        n->in_call = 1;
        if (n->call_cb) n->call_cb(n->ctx, kind, n->src, n->dst, n->grp, n->ran);
    }
}

/* ---------------- timing / levels ---------------- */
NX_COLD static float sync_fit(nxdn_rx_t *n, uint32_t ts, float *g, float *c)
{
    float sy = 0, ss = 0, s1 = 0, y1 = 0, yy = 0, nn = (float)NXDN_SYNC_SYMS, den, cov, vy;
    int k;
    for (k = 0; k < NXDN_SYNC_SYMS; k++) {
        float v = YAT(n, ts - (uint32_t)(NXDN_SYNC_SYMS - 1 - k) * NXDN_SPS), s = (float)fsw_sym[k];
        sy += s * v; ss += s * s; s1 += s; y1 += v; yy += v * v;
    }
    den = nn * ss - s1 * s1;
    cov = nn * sy - s1 * y1;
    vy = nn * yy - y1 * y1;
    if (den <= 0 || vy <= 0) { *g = 0; *c = 0; return 0; }
    *g = cov / den;
    *c = (y1 - *g * s1) / nn;
    return cov * cov / (den * vy);
}

NX_COLD static int start_frame(nxdn_rx_t *n, uint32_t t, int search, float min_c2)
{
    float best = -1, g = 0, c = 0;
    int d, best_d = 0;
    for (d = -search; d <= search; d++) {
        float gg, cc, q = sync_fit(n, t + (uint32_t)d, &gg, &cc);
        if (q > best) { best = q; best_d = d; g = gg; c = cc; }
    }
    if (best < min_c2 || g == 0.0f) return 0;
    {   /* fractional timing: parabola through the fit quality at best_d - 1, best_d, best_d + 1 */
        float gg, cc, qm = sync_fit(n, t + (uint32_t)(best_d - 1), &gg, &cc), qp = sync_fit(n, t + (uint32_t)(best_d + 1), &gg, &cc);
        float den = qm - 2.0f * best + qp;
        n->frac = den < -1e-6f ? 0.5f * (qm - qp) / den : 0.0f;
        if (n->frac > 0.5f) n->frac = 0.5f; else if (n->frac < -0.5f) n->frac = -0.5f;
    }
    n->ts = t + (uint32_t)best_d; n->g = g; n->c = c;
    n->nsym = 0; n->active = 1;
    return 1;
}

NX_COLD static void on_sync(void *ctx, uint32_t t, int sign, float c2)
{
    nxdn_rx_t *n = (nxdn_rx_t *)ctx;
    (void)sign;
    n->n_sync++;
    TRACE("nxdn sync t %u c2 %.3f active %d ready %d fly %d\n", t, c2, n->active, n->ready, n->fly_ok);
    if (n->ready) return;
    if (n->fly_ok) {
        int32_t de = (int32_t)(t - n->expect);
        if (de < -15 || de > 15) return;
    }
    if (n->active && c2 <= n->start_c2) return;
    if (start_frame(n, t, 1, 0.0f)) {
        int32_t de = (int32_t)(n->ts - n->expect);
        n->start_c2 = c2;
        n->on_grid = n->fly_ok && de > -10 && de < 10;
        if (n->on_grid) n->fly_run = 0;
    }
}

/* the 8 LICH symbols right after the FSW are always +-3 and carry a parity bit: a frame that fails both checks is not
   collected (saves the whole decode stage for the ~30 false FSW matches per second on noise) */
NX_COLD static int lich_plausible(const nxdn_rx_t *n)   /* ~30 calls/s: DDR is fine */
{
    float ig = 1.0f / n->g;
    int k, inner = 0;
    uint8_t lich = 0;
    for (k = 0; k < 8; k++) {
        float u = (n->sv[k] - n->c) * ig;
        int b = 2 * (k + NXDN_SYNC_SYMS), hi = u < 0;
        if (u < 2.0f && u > -2.0f) inner++;
        hi ^= (nxdn_scrambler[b >> 3] >> (7 - (b & 7))) & 1;
        lich = (uint8_t)((lich << 1) | hi);
    }
    return inner <= LICH_SOFT && nxdn_lich_parity(lich) == (lich & 1);
}

static inline void nxdn_rx_block(nxdn_rx_t *n)   /* hot: inlined into nxdn_rx_process (L2) */
{
    if (n->active) {
        while (n->nsym < NXDN_SYMS - NXDN_SYNC_SYMS) {
            uint32_t tt = n->ts + (uint32_t)(n->nsym + 1) * NXDN_SPS;
            float f = n->frac;
            uint32_t t0 = f < 0 ? tt - 1 : tt;
            if (f < 0) f += 1.0f;
            if ((int32_t)(n->t - 2 - t0) < 0) break;
            n->sv[n->nsym++] = YAT(n, t0) + f * (YAT(n, t0 + 1) - YAT(n, t0));
            if (n->nsym == 8 && !n->on_grid && !lich_plausible(n)) {   /* false FSW on noise: drop it early */
                n->active = 0; n->n_early++;
                return;
            }
        }
        if (n->nsym == NXDN_SYMS - NXDN_SYNC_SYMS) { n->active = 0; n->ready = 1; n->ready_ts = n->ts; }
    } else if (!n->ready && n->fly_ok && (int32_t)(n->t - (n->expect + 6)) >= 0) {
        n->fly_ok = 0;
        if (n->fly_run < FLY_MAX && (int32_t)(n->t - n->expect) < 100 &&
            start_frame(n, n->expect, 2, FLY_MIN_C2)) {
            n->start_c2 = FLY_MIN_C2;
            n->on_grid = 1;
            n->fly_run++;
            n->n_fly++;
        }
    }
}

/* front end: matched filter at 12 kHz, FSW correlator, peak picker */
static float fsw_symf[NXDN_SYNC_SYMS], fsw_ien;
NX_HOT void nxdn_rx_process(nxdn_rx_t *n, const int16_t *x, int cnt)
{
    int i, k;
    for (i = 0; i < cnt; i++) {
        unsigned xi = n->t48 & 255u;
        float v = (float)x[i];
        n->xin[xi] = v; n->xin[xi + 256] = v;
        n->t48++;
        if (n->t48 & 3u) continue;
        {
            /* symmetric 161-tap FIR over w[0] = x[t-160] .. w[160] = x[t] */
            const float *w = &n->xin[xi + 256 - (NXDN_RRC_NTAPS - 1)], *lo = w, *hi = w + NXDN_RRC_NTAPS - 1;
            float a0 = 0, a1 = 0, a2 = 0, a3 = 0, acc;
#ifdef __TI_COMPILER_VERSION__
#pragma UNROLL(1)
#endif
            for (k = 0; k < (NXDN_RRC_NTAPS - 1) / 2; k += 4) {
                a0 += nxdn_rrc_taps[k]     * (lo[k]     + hi[-k]);
                a1 += nxdn_rrc_taps[k + 1] * (lo[k + 1] + hi[-k - 1]);
                a2 += nxdn_rrc_taps[k + 2] * (lo[k + 2] + hi[-k - 2]);
                a3 += nxdn_rrc_taps[k + 3] * (lo[k + 3] + hi[-k - 3]);
            }
            acc = (a0 + a1) + (a2 + a3) + nxdn_rrc_taps[(NXDN_RRC_NTAPS - 1) / 2] * w[(NXDN_RRC_NTAPS - 1) / 2];
            YAT(n, n->t) = acc;
        }
        if (n->t >= 64) {
            /* Pearson correlation with the (zero-mean) FSW over the last 10 symbols */
            uint32_t t = n->t;
            float ca = 0, sa = 0, qa = 0, ea;
#ifdef __TI_COMPILER_VERSION__
#pragma UNROLL(1)
#endif
            for (k = 0; k < NXDN_SYNC_SYMS; k++) {
                float u = YAT(n, t - (uint32_t)(NXDN_SYNC_SYMS - 1 - k) * NXDN_SPS);
                ca += fsw_symf[k] * u; sa += u; qa += u * u;
            }
            ea = qa - sa * sa * (1.0f / NXDN_SYNC_SYMS);
            if (ea > 1e-3f && ca * ca * fsw_ien > SYNC_THR * SYNC_THR * ea) {
                float c2 = ca * ca * fsw_ien / ea;
                if (!n->trk || c2 > n->trk_best) { n->trk_best = c2; n->trk_t = t; }
                n->trk = 1;
            }
            if (n->trk && (t - n->trk_t) > 3) { n->trk = 0; on_sync(n, n->trk_t, 1, n->trk_best); }
        }
        n->t++;
    }
    nxdn_rx_block(n);                 /* symbol collection / flywheel: once per call is enough */
}

/* soft bits of one symbol (normalised to +-1/+-3): first bit = sign (1 = negative), second = outer */
static void sym_soft(float v, uint8_t *hi, uint8_t *lo)
{
    float a = v < 0 ? -v : v;
    float h = (float)K5_ERASE * (1.0f - 0.5f * v);
    float l = (float)K5_ERASE * (1.0f + (a - 2.0f));
    *hi = (uint8_t)(h <= 0 ? 0 : h >= (float)K5_Q ? K5_Q : (int)(h + 0.5f));
    *lo = (uint8_t)(l <= 0 ? 0 : l >= (float)K5_Q ? K5_Q : (int)(l + 0.5f));
}

/* stage 0: levels, soft bits, descramble, LICH, SACCH */
NX_COLD static void service_frame(nxdn_rx_t *n)
{
    float g = n->g, c = n->c, ig;
    int k, inner = 0, i;
    uint8_t lich = 0, s26[26];
    n->ready = 0;
    if ((n->t - n->last_ok_t) > 3u * NXDN_FRAME_SAMPLES) { n->in_call = 0; n->sacch_mask = 0; }
    /* decision-directed level refit over the payload */
    {
        float sy = 0, ss = 0, s1 = 0, y1 = 0, nn = (float)(NXDN_SYMS - NXDN_SYNC_SYMS), den;
        ig = 1.0f / g;
        for (k = 0; k < NXDN_SYMS - NXDN_SYNC_SYMS; k++) {
            float v = n->sv[k], u = (v - c) * ig;
            float s = u >= 2.0f ? 3.0f : u >= 0.0f ? 1.0f : u >= -2.0f ? -1.0f : -3.0f;
            sy += s * v; ss += s * s; s1 += s; y1 += v;
        }
        den = nn * ss - s1 * s1;
        if (den > 0) {
            float g2 = (nn * sy - s1 * y1) / den;
            if ((g2 > 0) == (g > 0) && g2 != 0.0f) { g = g2; c = (y1 - g2 * s1) / nn; }
        }
    }
    ig = 1.0f / g;
    for (k = 0; k < NXDN_SYNC_SYMS; k++) {
        int d = (fsw_bytes[k >> 2] >> (6 - 2 * (k & 3))) & 3;
        n->soft[2 * k] = (uint8_t)((d >> 1) ? K5_Q : 0);
        n->soft[2 * k + 1] = (uint8_t)((d & 1) ? K5_Q : 0);
    }
    for (k = 0; k < NXDN_SYMS - NXDN_SYNC_SYMS; k++) {
        int b = 2 * (k + NXDN_SYNC_SYMS);
        float u = (n->sv[k] - c) * ig;
        sym_soft(u, &n->soft[b], &n->soft[b + 1]);
        if ((nxdn_scrambler[b >> 3] >> (7 - (b & 7))) & 1) n->soft[b] = (uint8_t)(K5_Q - n->soft[b]);
        if (k < 8 && (u < 2.0f && u > -2.0f)) inner++;
    }
    for (i = 0; i < 8; i++) lich = (uint8_t)((lich << 1) | (n->soft[NXDN_OFS_LICH + 2 * i] > K5_ERASE));
    n->stage = 0;
    if (inner > LICH_SOFT || nxdn_lich_parity(lich) != (lich & 1)) {
        n->n_lich_bad++;
        TRACE("nxdn frame ts %u: LICH bad %02x inner %d\n", n->ready_ts, lich, inner);
        if (!n->on_grid || !n->lich_ok) return;      /* keep a running call on the previous LICH */
        lich = n->lich;
    } else {
        n->n_lich_ok++;
        n->lich = lich; n->lich_ok = 1;
    }
    n->fct = (lich >> 4) & 3;
    n->option = (lich >> 2) & 3;
    if (((lich >> 6) & 3) == 0 || n->fct == 1) return;  /* control channel / UDCH data: not handled */
    if (decode_sacch(n, s26)) {
        int st = (int)l3_bits(s26, 0, 2);
        n->n_sacch_ok++;
        n->ran = (int)l3_bits(s26, 2, 6);
        if (n->fct == 2) {                             /* superframe: 4 x 18 bits of VCALL */
            int part = 3 - st;
            if (st == 3) n->sacch_mask = 0;
            else if (!n->on_grid || n->sacch_mask != (1 << part) - 1) n->sacch_mask = 0x10;   /* out of order: wait for part 1 */
            for (i = 0; i < 18; i++) n->l3[part * 18 + i] = s26[8 + i];
            if (!(n->sacch_mask & 0x10)) n->sacch_mask |= 1 << part;
            if (n->sacch_mask == 0xF && !n->in_call) l3_call(n, n->l3, 1);
        }
    } else {
        n->n_sacch_bad++;
        if (!n->on_grid && !n->in_call) return;
    }
    n->last_ok_t = n->t;
    n->expect = n->ready_ts + NXDN_FRAME_SAMPLES; n->fly_ok = 1;
    TRACE("nxdn frame ts %u lich %02x fct %d opt %d ran %d\n", n->ready_ts, lich, n->fct, n->option, n->ran);
    if (n->option == 3) n->stage = n->in_call ? 2 : 0; /* 4 voice frames: only inside a confirmed call (a CRC6
                                                          alone passes on noise once in 64 frames) */
    else n->stage = 1;                                 /* FACCH1 in one or both halves */
}

/* stage 1: FACCH1(s); voice in the other half */
NX_COLD static void service_facch(nxdn_rx_t *n)
{
    static uint8_t l3[80];
    int ok = 0;
    if (n->option == 0 || n->option == 1) ok = decode_facch1(n, NXDN_OFS_FACCH1, l3);
    if (!ok && (n->option == 0 || n->option == 2)) ok = decode_facch1(n, NXDN_OFS_FACCH2, l3);
    if (ok) { n->n_facch_ok++; l3_call(n, l3, 0); } else n->n_facch_bad++;
    if (!n->in_call) return;
    if (n->option == 1) { emit_voice(n, NXDN_OFS_FACCH2); emit_voice(n, NXDN_OFS_FACCH2 + 72); }
    if (n->option == 2) { emit_voice(n, NXDN_OFS_FACCH1); emit_voice(n, NXDN_OFS_FACCH1 + 72); }
}

int nxdn_rx_service(nxdn_rx_t *n)
{
    uint32_t t0;
    int st = n->stage, k;
    if (st == 0 && !n->ready) return 0;
    t0 = n->tsc ? n->tsc() : 0;
    if (st == 0) service_frame(n);
    else if (st == 1) { service_facch(n); n->stage = 0; }
    else { for (k = 0; k < 4; k++) emit_voice(n, NXDN_OFS_FACCH1 + 72 * k); n->stage = 0; }
    if (n->tsc) {
        uint32_t dt = n->tsc() - t0;
        if (dt > n->dec_cyc_max) n->dec_cyc_max = dt;
        if (dt > n->stage_cyc_max[st]) n->stage_cyc_max[st] = dt;
    }
    return 1;
}

NX_COLD void nxdn_rx_restart(nxdn_rx_t *n)
{
    n->active = 0; n->ready = 0; n->stage = 0; n->fly_ok = 0; n->fly_run = 0;
}

NX_COLD void nxdn_rx_init(nxdn_rx_t *n, nxdn_voice_cb vcb, nxdn_call_cb ccb, void *ctx)
{
    unsigned i;
    float e = 0;
    unsigned char *z = (unsigned char *)n;
    for (i = 0; i < sizeof(*n); i++) z[i] = 0;
    n->voice_cb = vcb; n->call_cb = ccb; n->ctx = ctx;
    for (i = 0; i < NXDN_SYNC_SYMS; i++) {
        fsw_sym[i] = (signed char)dibit_level((fsw_bytes[i >> 2] >> (6 - 2 * (i & 3))) & 3);
        fsw_symf[i] = (float)fsw_sym[i]; e += fsw_symf[i] * fsw_symf[i];
    }
    fsw_ien = 1.0f / e;
}
