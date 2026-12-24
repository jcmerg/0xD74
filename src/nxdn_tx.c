/*
 * NXDN48 transmitter, see nxdn_tx.h.
 */
#include "nxdn_tx.h"
#include "nxdn_rx.h"
#include "nxdn_rrc.h"
#include "dmr_tx.h"
#include "k5.h"

#ifndef NXDN_TX_COLD
#ifdef __TMS320C6X__
#define NXDN_TX_COLD __attribute__((section(".ddrtext"), noinline))
#else
#define NXDN_TX_COLD
#endif
#endif

static const uint8_t fsw_bytes[3] = { 0xCD, 0xF5, 0x90 };
static const uint8_t preamble[3] = { 0x57, 0x75, 0xFD };   /* MMDVM NXDN_PREAMBLE, 12 symbols */

#define LICH_HDR   0x80          /* RDCH, SACCH non-superframe, FACCH1 in both halves, inbound */
#define LICH_VOICE 0xAC          /* RDCH, SACCH superframe, no steal, inbound */

static int rd(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
static void wr(uint8_t *p, int i, int b)
{
    if (b) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); else p[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}
static void put_val(uint8_t *bits, int from, unsigned v, int len)
{
    int i;
    for (i = 0; i < len; i++) bits[from + i] = (uint8_t)((v >> (len - 1 - i)) & 1);
}

static uint8_t cb_in[100], cb_out[200];

NXDN_TX_COLD static void put_lich(uint8_t *f, uint8_t lich)
{
    int i;
    lich = (uint8_t)((lich & 0xFE) | (nxdn_lich_parity(lich) ? 1 : 0));
    for (i = 0; i < 8; i++) {
        wr(f, NXDN_OFS_LICH + 2 * i, (lich >> (7 - i)) & 1);
        wr(f, NXDN_OFS_LICH + 2 * i + 1, 1);
    }
}

/* SACCH: structure, RAN, 18 data bits -> 60 channel bits */
NXDN_TX_COLD static void put_sacch(nxdn_tx_t *t, uint8_t *f, int structure, const uint8_t *data18)
{
    int i, p, k = 0;
    uint8_t crc;
    put_val(cb_in, 0, (unsigned)structure, 2);
    put_val(cb_in, 2, (unsigned)t->ran, 6);
    for (i = 0; i < 18; i++) cb_in[8 + i] = data18[i];
    crc = nxdn_crc6(cb_in, 26);
    put_val(cb_in, 26, crc, 6);
    for (i = 32; i < 36; i++) cb_in[i] = 0;
    k5_encode(cb_in, 36, cb_out);
    for (p = 0; p < 72; p++) {
        if (NXDN_SACCH_PUNC(p)) continue;
        wr(f, NXDN_OFS_SACCH + NXDN_SACCH_IL(k), cb_out[p]);
        k++;
    }
}

/* FACCH1: 80 data bits -> 144 channel bits at ofs */
NXDN_TX_COLD static void put_facch1(uint8_t *f, int ofs, const uint8_t *data80)
{
    int i, p, k = 0;
    uint16_t crc;
    for (i = 0; i < 80; i++) cb_in[i] = data80[i];
    crc = nxdn_crc12(cb_in, 80);
    put_val(cb_in, 80, crc, 12);
    for (i = 92; i < 96; i++) cb_in[i] = 0;
    k5_encode(cb_in, 96, cb_out);
    for (p = 0; p < 192; p++) {
        if (NXDN_FACCH_PUNC(p)) continue;
        wr(f, ofs + NXDN_FACCH_IL(k), cb_out[p]);
        k++;
    }
}

/* VCALL (type 0x01) / TX_REL (0x08) layer-3 message, 80 bits */
NXDN_TX_COLD static void make_l3(nxdn_tx_t *t, int type, uint8_t *l3)
{
    int i;
    for (i = 0; i < 80; i++) l3[i] = 0;
    put_val(l3, 0, (unsigned)type & 0x3F, 8);
    put_val(l3, 16, t->grp ? 0x20u : 0x80u, 8);          /* call type: 001 group / 100 individual; EHR half duplex */
    put_val(l3, 24, t->src & 0xFFFF, 16);
    put_val(l3, 40, t->dst & 0xFFFF, 16);
}

NXDN_TX_COLD static void frame_start(uint8_t *f)
{
    int i;
    for (i = 0; i < 48; i++) f[i] = 0;
    for (i = 0; i < 3; i++) f[i] = fsw_bytes[i];
}

NXDN_TX_COLD static void scramble(uint8_t *f)
{
    int i;
    for (i = 0; i < 48; i++) f[i] ^= nxdn_scrambler[i];
}

NXDN_TX_COLD int nxdn_tx_next_frame(nxdn_tx_t *t, uint8_t out[48])
{
    static uint8_t l3[80], idle18[18];
    int kind = t->phase, i, k;
    if (kind == NXDN_TX_PRE) kind = t->phase = NXDN_TX_HDR;
    if (kind == NXDN_TX_VOICE && t->stop_req) { kind = t->phase = NXDN_TX_TERM; t->count = 0; }
    frame_start(out);
    switch (kind) {
    case NXDN_TX_HDR:
    case NXDN_TX_TERM:
        put_lich(out, LICH_HDR);
        for (i = 0; i < 18; i++) idle18[i] = 0;
        idle18[3] = 1;                                     /* SACCH_IDLE: message type 0x10 */
        put_sacch(t, out, 0, idle18);
        make_l3(t, kind == NXDN_TX_HDR ? 0x01 : 0x08, l3);
        put_facch1(out, NXDN_OFS_FACCH1, l3);
        put_facch1(out, NXDN_OFS_FACCH2, l3);
        if (++t->count >= (kind == NXDN_TX_HDR ? t->n_hdr : t->n_term)) {
            t->count = 0;
            if (kind == NXDN_TX_HDR) { t->phase = NXDN_TX_VOICE; t->sf = 0; }
            else t->phase = NXDN_TX_DONE;
        }
        break;
    case NXDN_TX_VOICE: {
        char d[49], bits[72];
        put_lich(out, LICH_VOICE);
        make_l3(t, 0x01, l3);
        put_sacch(t, out, 3 - t->sf, l3 + 18 * t->sf);
        for (k = 0; k < 4; k++) {
            for (i = 0; i < 49; i++) d[i] = 0;
            if (t->voice) t->voice(t->ctx, d);
            dmr_ambe72_bits(d, bits);
            for (i = 0; i < 72; i++) wr(out, NXDN_OFS_FACCH1 + 72 * k + i, bits[i]);
            t->n_vframes++;
        }
        t->sf = (t->sf + 1) & 3;
        break;
    }
    default:
        return NXDN_TX_DONE;
    }
    scramble(out);
    t->n_frames++;
    return kind;
}

/* next symbol: preamble, then frames */
static float next_sym(nxdn_tx_t *t)
{
    int d;
    if (t->phase == NXDN_TX_PRE) {
        int k = t->count % 12;
        d = (preamble[k >> 2] >> (6 - 2 * (k & 3))) & 3;
        if (++t->count >= t->n_pre) { t->count = 0; t->phase = NXDN_TX_HDR; }
        return d == 1 ? 3.0f : d == 0 ? 1.0f : d == 2 ? -1.0f : -3.0f;
    }
    if (t->sym >= NXDN_TX_FRAME_SYMS) {
        if (t->phase == NXDN_TX_DONE) { t->live = 0; return 0.0f; }
        nxdn_tx_next_frame(t, t->frame);
        t->sym = 0; t->live = 1;
    }
    d = (rd(t->frame, 2 * t->sym) << 1) | rd(t->frame, 2 * t->sym + 1);
    t->sym++;
    if (t->sym >= NXDN_TX_FRAME_SYMS && t->phase == NXDN_TX_DONE) t->live = 0;
    return d == 1 ? 3.0f : d == 0 ? 1.0f : d == 2 ? -1.0f : -3.0f;
}

void nxdn_tx_render(nxdn_tx_t *t, int16_t *out, int n)
{
    float g = t->amp * ((float)NXDN_RRC_SPS / 3.0f);
    int i, j;
    for (i = 0; i < n; i++) {
        float acc = 0, y;
        if (t->sub == 0) {
            for (j = 8; j > 0; j--) t->hist[j] = t->hist[j - 1];
            t->hist[0] = (t->phase == NXDN_TX_IDLE) ? 0.0f : next_sym(t);
        }
        for (j = 0; j < 9 && t->sub + NXDN_RRC_SPS * j < NXDN_RRC_NTAPS; j++)
            acc += nxdn_rrc_taps[t->sub + NXDN_RRC_SPS * j] * t->hist[j];
        y = acc * g;
        out[i] = (int16_t)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
        if (++t->sub == NXDN_RRC_SPS) t->sub = 0;
    }
}

NXDN_TX_COLD void nxdn_tx_start(nxdn_tx_t *t)
{
    int i;
    t->phase = t->n_pre > 0 ? NXDN_TX_PRE : NXDN_TX_HDR;
    t->count = 0; t->sf = 0; t->stop_req = 0;
    t->sym = NXDN_TX_FRAME_SYMS; t->live = 0; t->sub = 0;
    for (i = 0; i < 9; i++) t->hist[i] = 0;
    t->n_frames = 0; t->n_vframes = 0;
    if (t->n_hdr < 1) t->n_hdr = 1;
    if (t->n_term < 1) t->n_term = 1;
}

NXDN_TX_COLD void nxdn_tx_stop(nxdn_tx_t *t)
{
    t->stop_req = 1;
    if (t->phase == NXDN_TX_PRE || t->phase == NXDN_TX_HDR) { t->phase = NXDN_TX_TERM; t->count = 0; }
}
