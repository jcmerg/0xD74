/*
 * M17 voice receiver, see m17_rx.h.
 */
#include "m17_rx.h"
#include "k5.h"

#ifdef __TMS320C6X__
#define M17_COLD __attribute__((section(".ddrtext"), noinline))
#else
#define M17_COLD
#endif


#define FRAME_SAMPLES (M17_SYMS * DMR_SPS)   /* 1920 = 40 ms */
#define FLY_MAX     4
#define FLY_MIN_C2  0.45f
#define SYNC_THR    0.90f                    /* 8-symbol pattern: frames are validated by CRC / Golay anyway */
#define PRE_MIN     0.85f                    /* >= 7 of 8 preamble symbols */

static signed char lsf_sym[M17_SYNC_SYMS];

/* ---------------- levels / timing ---------------- */
static float sync_fit(m17_rx_t *m, uint32_t ts, float *g, float *c)
{
    float sy = 0, ss = 0, s1 = 0, y1 = 0, yy = 0, nn = (float)M17_SYNC_SYMS, den, cov, vy;
    int k;
    for (k = 0; k < M17_SYNC_SYMS; k++) {
        float v = DMR_YAT(m->fe, ts - (uint32_t)(M17_SYNC_SYMS - 1 - k) * DMR_SPS), s = (float)lsf_sym[k];
        sy += s * v; ss += s * s; s1 += s; y1 += v; yy += v * v;
    }
    den = nn * ss - s1 * s1; cov = nn * sy - s1 * y1; vy = nn * yy - y1 * y1;
    if (den <= 0 || vy <= 0) { *g = 0; *c = 0; return 0; }
    *g = cov / den; *c = (y1 - *g * s1) / nn;
    return cov * cov / (den * vy);
}

M17_COLD static int start_frame(m17_rx_t *m, uint32_t t, int search, float min_c2)
{
    float best = -1, g = 0, c = 0, pre = 0;
    int d, best_d = 0, k;
    for (d = -search; d <= search; d++) {
        float gg, cc, q = sync_fit(m, t + (uint32_t)d, &gg, &cc);
        if (q > best) { best = q; best_d = d; g = gg; c = cc; }
    }
    if (best < min_c2 || g == 0.0f) return 0;
    m->ts = t + (uint32_t)best_d; m->g = g; m->c = c;
    /* preamble (+3 -3 ... ending -3) right before an LSF sync, in the LSF-fit's units: count the symbols
       that are outer (|u| > 1.5) with the expected sign */
    for (k = 0; k < 8; k++) {
        float u = (DMR_YAT(m->fe, m->ts - 80u - (uint32_t)(7 - k) * DMR_SPS) - c) / g;
        if (((k & 1) ? -u : u) > 1.5f) pre += 1.0f;
    }
    m->pre = pre / 8.0f;
    m->nsym = 0; m->active = 1;
    return 1;
}

M17_COLD static void on_sync(void *ctx, uint32_t t, int sign, float c2)
{
    m17_rx_t *m = (m17_rx_t *)ctx;
    (void)sign;
    m->n_sync++;
    if (m->ready) return;
    if (m->fly_ok) {
        int32_t de = (int32_t)(t - m->expect);
        if (de < -30 || de > 30) return;
    }
    if (m->active && c2 <= m->start_c2) return;
    if (start_frame(m, t, 1, 0.0f)) {
        int32_t de = (int32_t)(m->ts - m->expect);
        m->start_c2 = c2;
        m->on_grid = m->fly_ok && de > -20 && de < 20;
        if (m->on_grid) m->fly_run = 0;
    }
}

void m17_rx_block(m17_rx_t *m)
{
    dmr_rx_t *fe = m->fe;
    if (m->active) {
        while (m->nsym < M17_PLD_SYMS) {
            uint32_t tt = m->ts + (uint32_t)(m->nsym + 1) * DMR_SPS;
            if ((int32_t)(fe->t - 1 - tt) < 0) break;
            m->sv[m->nsym++] = DMR_YAT(fe, tt);
        }
        if (m->nsym == M17_PLD_SYMS) {
            m->active = 0; m->ready = 1; m->ready_ts = m->ts;
            m->fg = m->g; m->fc = m->c; m->fpre = m->pre; m->fgrid = m->on_grid;
        }
    } else if (!m->ready && m->fly_ok && (int32_t)(fe->t - (m->expect + 12)) >= 0) {
        m->fly_ok = 0;
        if (m->fly_run < FLY_MAX && (int32_t)(fe->t - m->expect) < 200 && start_frame(m, m->expect, 2, FLY_MIN_C2)) {
            m->start_c2 = FLY_MIN_C2; m->on_grid = 1; m->fly_run++; m->n_fly++;
        }
    }
}

/* ---------------- decode ---------------- */
/* slopes of the soft bits (k5_soft) */
#ifndef M17_SL_H
#define M17_SL_H 1.5f
#define M17_SL_L 1.4f
#endif

static uint8_t db[244];
#ifndef M17_VIT_CHUNK
#define M17_VIT_CHUNK 32         /* Viterbi steps per DSP block (~25k cycles measured-scale: 780/step one-shot) */
#endif

static void bits_to_bytes(const uint8_t *bits, int n, uint8_t *out)
{
    int i;
    for (i = 0; i < n / 8; i++) out[i] = 0;
    for (i = 0; i < n; i++) if (bits[i]) out[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
}

static void str_end(m17_rx_t *m)
{
    m->in_call = 0; m->fly_ok = 0; m->lich_mask = 0;
    m->n_end++;
    if (m->call_cb) m->call_cb(m->ctx, 2, m->src, m->dst, 0);
}

M17_COLD static void set_call(m17_rx_t *m, int kind)
{
    uint16_t type = (uint16_t)(m->lsf.type[0] << 8 | m->lsf.type[1]);
    m17_call_decode(m17_caller(&m->lsf), m->src);
    m17_call_decode(m->lsf.dst, m->dst);
    m->in_call = 1;
    if (kind == 1) m->n_late++;
    if (m->call_cb) m->call_cb(m->ctx, kind, m->src, m->dst, type);
}

/* stage 0: frame type, soft bits, derandomize, deinterleave, LICH */
M17_COLD static void service_frame(m17_rx_t *m)
{
    float gn, ig;
    int k, lsf;
    m->ready = 0;
    if ((m->fe->t - m->last_ok_t) > 3u * FRAME_SAMPLES) { m->in_call = 0; m->lich_mask = 0; }
    if (!m->fgrid && m->fly_ok) {                   /* the previous frame's result may have come after this sync */
        int32_t de = (int32_t)(m->ready_ts - m->expect);
        if (de > -20 && de < 20) { m->fgrid = 1; m->fly_run = 0; }
    }
    if (m->pol) lsf = (m->fg > 0) == (m->pol > 0);
    else lsf = m->fpre >= PRE_MIN;
    m->kind = lsf ? 0 : 1;
    gn = lsf ? m->fg : -m->fg;
    ig = 1.0f / gn;
    k5_touch(m->t3, sizeof m->t3);
    for (k = 0; k < M17_PLD_SYMS; k++) {
        uint8_t hi, lo;
        float v = (m->sv[k] - m->fc) * ig;
        hi = (uint8_t)k5_soft_h(v, M17_SL_H); lo = (uint8_t)k5_soft_l(v, M17_SL_L);
        if (m17_rand_bit(2 * k)) hi = (uint8_t)(K5_Q - hi);
        if (m17_rand_bit(2 * k + 1)) lo = (uint8_t)(K5_Q - lo);
        m->t3[m17_intrl(2 * k)] = hi;
        m->t3[m17_intrl(2 * k + 1)] = lo;
    }
    m->stage = 1;
    if (!lsf) {
        uint8_t hb[96], l6[6];
        int errs = 0, cnt;
        m->n_str++;
        for (k = 0; k < 96; k++) hb[k] = (uint8_t)(m->t3[k] > K5_ERASE);
        cnt = m17_lich_decode(hb, l6, &errs);
        m->lich_cnt = cnt;
        if (cnt < 0) {
            m->n_lich_bad++;
            if (!(m->fgrid && m->in_call)) { m->stage = 0; m->n_drop++; return; }   /* not a stream frame */
            return;
        }
        m->n_lich_ok++;
        /* collect the chunk even when doubtful: the rebuilt LSF must still pass its CRC-16 */
        for (k = 0; k < 5; k++) m->lich_buf[cnt * 5 + k] = l6[k];
        m->lich_mask |= 1 << cnt;
        if (m->lich_mask == 0x3F) {                      /* in a call: only for the caller's name, if the LSF had none in META */
            m17_lsf_t *l = (m17_lsf_t *)m->lich_buf;
            if ((!m->in_call || (!m17_has_ecd(&m->lsf) && m17_has_ecd(l))) && m17_lsf_crc_ok(l)) {
                m->lsf = *l; m->pol = m->fg > 0 ? -1 : 1; set_call(m, 1);
            }
            m->lich_mask = 0;
        }
        if (!m->in_call && errs > 2) { m->stage = 0; m->n_drop++; return; }   /* random words pass 4 Golay checks
                                                                                ~9% of the time: no Viterbi/polarity */
        if (!m->pol) m->pol = m->fg > 0 ? -1 : 1;        /* stream sync = negated LSF pattern */
    }
}

/* stage 1: depuncture, start the Viterbi */
M17_COLD static void service_vit_start(m17_rx_t *m)
{
    int i, k = 0;
    if (m->kind == 0) {
        for (i = 0; i < 488; i++) m->cs[i] = m17_p1(i) ? m->t3[k++] : K5_ERASE;
        k5_begin(&m->vit, 244);
    } else {
        for (i = 0; i < 296; i++) m->cs[i] = m17_p2(i) ? m->t3[96 + k++] : K5_ERASE;
        k5_begin(&m->vit, 148);
    }
}

/* stage 3: traceback; LSF: CRC; stream: frame number + 2 Codec2 frames */
M17_COLD static void service_viterbi(m17_rx_t *m)
{
    if (m->kind == 0) {
        k5_end(&m->vit, db, 240);
        bits_to_bytes(db, 240, (uint8_t *)&m->lsf);
        if (!m17_lsf_crc_ok(&m->lsf)) { m->n_lsf_bad++; return; }
        m->n_lsf_ok++;
        m->pol = m->fg > 0 ? 1 : -1;
        m->last_ok_t = m->fe->t;
        m->expect = m->ready_ts + FRAME_SAMPLES; m->fly_ok = 1;
        set_call(m, 0);
    } else {
        uint8_t pl[18];
        k5_end(&m->vit, db, 144);
        bits_to_bytes(db, 144, pl);
        m->fn = (uint16_t)(pl[0] << 8 | pl[1]);
        m->last_ok_t = m->fe->t;
        m->expect = m->ready_ts + FRAME_SAMPLES; m->fly_ok = 1;
        if (m->voice_cb && m->in_call) {               /* voice only inside an identified call */
            m->voice_cb(m->ctx, pl + 2); m->voice_cb(m->ctx, pl + 10);
            m->n_vframes += 2;
        }
        if ((m->fn & 0x8000u) && m->in_call) str_end(m);
    }
}

int m17_rx_service(m17_rx_t *m)
{
    uint32_t t0;
    int st = m->stage;
    if (st == 0 && !m->ready) return 0;
    t0 = m->tsc ? m->tsc() : 0;
    if (st == 0) service_frame(m);                                   /* -> stage 1, or 0 if dropped */
    else if (st == 1) { service_vit_start(m); m->stage = 2; }
    else if (st == 2) { if (k5_run(&m->vit, m->cs, M17_VIT_CHUNK)) m->stage = 3; }
    else { service_viterbi(m); m->stage = 0; }
    if (m->tsc) {
        uint32_t dt = m->tsc() - t0;
        if (dt > m->dec_cyc_max) m->dec_cyc_max = dt;
        if (dt > m->stage_cyc_max[st]) m->stage_cyc_max[st] = dt;
    }
    return 1;
}

M17_COLD void m17_rx_restart(m17_rx_t *m)
{
    m->active = 0; m->ready = 0; m->stage = 0; m->fly_ok = 0; m->fly_run = 0;
}

M17_COLD int m17_rx_init(m17_rx_t *m, dmr_rx_t *fe, m17_voice_cb vcb, m17_call_cb ccb, void *ctx)
{
    unsigned i;
    unsigned char *z = (unsigned char *)m;
    for (i = 0; i < sizeof(*m); i++) z[i] = 0;
    m->fe = fe; m->voice_cb = vcb; m->call_cb = ccb; m->ctx = ctx;
    for (i = 0; i < M17_SYNC_SYMS; i++) lsf_sym[i] = (signed char)m17_sym((M17_SYNC_LSF >> (14 - 2 * i)) & 3);
    return dmr_rx_add_sync(fe, lsf_sym, M17_SYNC_SYMS, SYNC_THR, on_sync, m);
}
