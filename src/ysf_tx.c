/*
 * YSF V/D mode 2 and voice FR mode (VW) transmitter, see ysf_tx.h.
 */
#include "ysf_tx.h"
#include "dmr_rrc.h"
#include "vocoder/imbe_enc.h"

#ifndef YSF_COLD
#define YSF_COLD
#endif

static const uint8_t sync_bytes[5] = {0xD4, 0x71, 0xC9, 0x63, 0x4D};
static const uint8_t whitening[20] = {0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
                                      0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8};

static int rd(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
static void wr(uint8_t *p, int i, int b)
{
    if (b) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); else p[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}

/* Golay(23,12), generator 0xC75, plus an even parity bit -> 24 bits (as MMDVM ENCODING_TABLE_24128) */
static uint32_t golay24_encode(uint32_t data)
{
    uint32_t c = data << 11, r = c;
    int i, p = 0;
    for (i = 22; i >= 11; i--) if (r & (1u << i)) r ^= 0xC75u << (i - 11);
    c |= r & 0x7FF;
    for (i = 0; i < 23; i++) p ^= (int)((c >> i) & 1);
    return (c << 1) | (uint32_t)p;
}

/* CRC-CCITT as MMDVM addCCITT162: poly 0x1021, init 0, inverted, big-endian in the last 2 bytes */
static void crc_add(uint8_t *p, int n)
{
    uint16_t c = 0;
    int i, b;
    for (i = 0; i < n - 2; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (b = 0; b < 8; b++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
    }
    c = (uint16_t)~c;
    p[n - 2] = (uint8_t)(c >> 8); p[n - 1] = (uint8_t)c;
}

/* K=5 r=1/2 (g1 = 1+D3+D4, g2 = 1+D1+D2+D4) over nbits of in (tail zeros included by the caller),
   interleaved: pair i -> bits 2*(i/cols) + 40*(i%cols) of out */
static void conv_interleave(const uint8_t *in, int nbits, int cols, uint8_t *out)
{
    int i, d1 = 0, d2 = 0, d3 = 0, d4 = 0;
    for (i = 0; i < nbits; i++) {
        int d = rd(in, i), n = 2 * (i / cols) + 40 * (i % cols);
        wr(out, n, (d + d3 + d4) & 1);
        wr(out, n + 1, (d + d1 + d2 + d4) & 1);
        d4 = d3; d3 = d2; d2 = d1; d1 = d;
    }
}

/* FICH: FI, CS 2, CM 0 (group), BN 0, BT 0, FN, FT, DT 2 (V/D mode 2) / 3 (voice FR), MR 0 (direct), DG-ID */
static void put_fich(ysf_tx_t *t, int fi, int fn, int ft)
{
    uint8_t f[6], g[13], c[25];
    uint32_t b[4];
    int i;
    f[0] = (uint8_t)((fi << 6) | (2 << 4));
    f[1] = (uint8_t)((fn << 3) | ft);
    f[2] = t->vw ? 3 : 2;
    f[3] = (uint8_t)(t->dgid & 0x7F);
    crc_add(f, 6);
    b[0] = ((uint32_t)f[0] << 4) | (f[1] >> 4);
    b[1] = ((uint32_t)(f[1] & 0x0F) << 8) | f[2];
    b[2] = ((uint32_t)f[3] << 4) | (f[4] >> 4);
    b[3] = ((uint32_t)(f[4] & 0x0F) << 8) | f[5];
    for (i = 0; i < 13; i++) g[i] = 0;
    for (i = 0; i < 4; i++) {
        uint32_t w = golay24_encode(b[i]);
        g[3 * i] = (uint8_t)(w >> 16); g[3 * i + 1] = (uint8_t)(w >> 8); g[3 * i + 2] = (uint8_t)w;
    }
    for (i = 0; i < 25; i++) c[i] = 0;
    conv_interleave(g, 100, 5, c);                  /* 96 bits + 4 tail zeros */
    for (i = 0; i < 25; i++) t->frame[5 + i] = c[i];
}

/* 20 bytes (a, b) -> a data FR channel's 45 */
static void code_csd(const char *a, const char *b, uint8_t c[45])
{
    uint8_t o[23];
    int i;
    for (i = 0; i < 10; i++) { o[i] = (uint8_t)(a ? a[i] : ' '); o[10 + i] = (uint8_t)(b ? b[i] : ' '); }
    for (i = 0; i < 20; i++) o[i] ^= whitening[i];
    crc_add(o, 22);
    o[22] = 0;
    for (i = 0; i < 45; i++) c[i] = 0;
    conv_interleave(o, 180, 9, c);                  /* 176 bits + 4 tail zeros */
}

/* header / terminator: CSD1 (dest + src) in bytes 0..8, CSD2 (downlink + uplink, spaces) in 9..17 of each block */
static void put_csd(ysf_tx_t *t, const char *a, const char *b, int half)
{
    uint8_t c[45];
    int i, k;
    code_csd(a, b, c);
    for (i = 0; i < 5; i++) for (k = 0; k < 9; k++) t->frame[30 + i * 18 + half * 9 + k] = c[i * 9 + k];
}

/* V/D mode 2 DCH: 10 bytes, spread as 5 bytes at the start of each 18-byte block */
static void put_vd2_dch(ysf_tx_t *t, const char *s)
{
    uint8_t o[13], c[25];
    int i, k;
    for (i = 0; i < 10; i++) o[i] = (uint8_t)(s[i] ^ whitening[i]);
    crc_add(o, 12);
    o[12] = 0;
    for (i = 0; i < 25; i++) c[i] = 0;
    conv_interleave(o, 100, 5, c);                  /* 96 bits + 4 tail zeros */
    for (i = 0; i < 5; i++) for (k = 0; k < 5; k++) t->frame[30 + i * 18 + k] = c[i * 5 + k];
}

/* VCH j: 27 protected bits x3, 22 bits, 1 zero; whitened; interleaved 26 x 4 */
static void put_vch(ysf_tx_t *t, int j, const char d[49])
{
    uint8_t v[13];
    int i, off = 30 * 8 + j * 144 + 40;
    for (i = 0; i < 13; i++) v[i] = 0;
    for (i = 0; i < 27; i++) { wr(v, 3 * i, d[i]); wr(v, 3 * i + 1, d[i]); wr(v, 3 * i + 2, d[i]); }
    for (i = 0; i < 22; i++) wr(v, 81 + i, d[27 + i]);
    for (i = 0; i < 13; i++) v[i] ^= whitening[i];
    for (i = 0; i < 104; i++) wr(t->frame, off + 4 * (i % 26) + i / 26, rd(v, i));
}

/* VW: voice block t->slot of the frame, an IMBE frame with its FEC. Bit 24 r + j of the code word (rows c0..c7, MSB
   first) is sent at 6 j + (r ^ (j & 1)), as ysf_rx.c decode_vw_voice reads it */
YSF_COLD static void put_vw_block(ysf_tx_t *t)
{
    static const uint8_t rlen[8] = {23, 23, 23, 23, 15, 15, 15, 7};
    char d[88], fr[8][23];
    int i, r = 0, k = 0, off = 30 * 8 + t->slot * 144;
    if (t->imbe) t->imbe(t->ctx, d); else for (i = 0; i < 88; i++) d[i] = imbe_null[i];
    imbe_fec_encode(d, fr);
    for (i = 0; i < 144; i++) {
        wr(t->frame, off + 6 * (i % 24) + ((i / 24) ^ (i & 1)), fr[r][rlen[r] - 1 - k]);
        if (++k == rlen[r]) { r++; k = 0; }
    }
    t->slot++;
    t->n_vframes++;
}

static const char spaces[10] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
/* DCH DT1 without a position: a short data record (start byte, type 22 61, two data bytes) closed by 03 and the
   8-bit sum of everything before and including it, then spaces; Yaesu radios need a valid record there before
   they show the source callsign (urfd-ng sends the same record for the same reason) */
static const char dt1_none[10] = {0x52, 0x22, 0x61, 0x5F, 0x27, 0x03, 0x5E, ' ', ' ', ' '};

/* field fn of the V/D mode 2 DCH rotation: 0 dest, 1 src, 2 down, 3 up, 4 Rem1+2, 5 Rem3+4 (radio ID), 6 DT1, 7 DT2 */
static const char *dch_field(ysf_tx_t *t, int fn, char tmp[10])
{
    int i;
    if (fn == 0) return t->dst;
    if (fn == 1) return t->src;
    if (t->rid[0] && fn == 5) {
        for (i = 0; i < 5; i++) { tmp[i] = ' '; tmp[5 + i] = t->rid[i]; }
        return tmp;
    }
    if (t->has_pos && fn >= 6) return (const char *)t->pos + 10 * (fn - 6);
    if (t->rid[0] && fn == 6) return dt1_none;
    return spaces;
}

YSF_COLD int ysf_tx_next_frame(ysf_tx_t *t, uint8_t out[120])
{
    int i, kind;
    if (t->phase == YSF_TX_VOICE && t->stop_req) { t->phase = YSF_TX_TERM; t->count = 0; }
    kind = t->phase;
    if (kind == YSF_TX_IDLE || kind == YSF_TX_DONE) return YSF_TX_DONE;
    for (i = 0; i < 120; i++) t->frame[i] = 0;
    for (i = 0; i < 5; i++) t->frame[i] = sync_bytes[i];
    if (kind == YSF_TX_HDR || kind == YSF_TX_TERM) {
        t->slot = 5;
        put_fich(t, kind == YSF_TX_HDR ? 0 : 2, 0, t->vw ? 0 : 6 + t->has_pos);
        put_csd(t, t->dst, t->src, 0);
        put_csd(t, spaces, spaces, 1);
        if (++t->count >= (kind == YSF_TX_HDR ? t->n_hdr : t->n_term)) {
            t->count = 0;
            t->phase = kind == YSF_TX_HDR ? (t->stop_req ? YSF_TX_TERM : YSF_TX_VOICE) : YSF_TX_DONE;
            t->fn = 0;
        }
    } else if (t->vw) {
        /* FN 0 / FT 1 with the radio ID in the first three blocks, FN 1 / FT 1, then FN 0 / FT 0 */
        t->slot = 0;
        put_fich(t, 1, t->fn == 1, t->fn < 2);
        if (t->fn == 0) {
            char id[10];
            for (i = 0; i < 5; i++) { id[i] = ' '; id[5 + i] = t->rid[0] ? t->rid[i] : ' '; }
            code_csd(spaces, id, t->frame + 30);
            t->slot = 3;
        }
        if (t->fn < 2) t->fn++;
        if (out) while (t->slot < 5) put_vw_block(t);      /* else next_sym fills each block when its turn comes */
    } else {
        char d[49];
        int j;
        put_fich(t, 1, t->fn, 6 + t->has_pos);
        char tmp[10];
        put_vd2_dch(t, dch_field(t, t->fn, tmp));
        for (j = 0; j < 5; j++) {
            if (t->voice) t->voice(t->ctx, d); else for (i = 0; i < 49; i++) d[i] = 0;
            put_vch(t, j, d);
            t->n_vframes++;
        }
        t->fn = (t->fn + 1) % (7 + t->has_pos);
    }
    t->n_frames++;
    if (out) for (i = 0; i < 120; i++) out[i] = t->frame[i];
    return kind;
}

YSF_COLD void ysf_tx_start(ysf_tx_t *t)
{
    int i;
    t->phase = t->n_hdr > 0 ? YSF_TX_HDR : YSF_TX_VOICE;
    t->count = 0; t->fn = 0; t->stop_req = 0; t->slot = 5;
    if (t->rid[0]) for (i = 0; i < 5; i++) { t->dst[i] = '*'; t->dst[5 + i] = t->rid[i]; }   /* as Yaesu radios */
    t->sym = YSF_TX_FRAME_SYMS; t->live = 0;
    for (i = 0; i < 9; i++) t->hist[i] = 0;
    t->sub = 0;
    t->n_frames = 0; t->n_vframes = 0;
}

YSF_COLD void ysf_tx_stop(ysf_tx_t *t)
{
    if (t->phase != YSF_TX_IDLE && t->phase != YSF_TX_DONE) t->stop_req = 1;
}

static float next_sym(ysf_tx_t *t)
{
    int b, d;
    if (t->sym >= YSF_TX_FRAME_SYMS) {
        if (ysf_tx_next_frame(t, 0) == YSF_TX_DONE) { t->live = 0; return 0.0f; }
        t->sym = 0; t->live = 1;
    }
    if (t->slot < 5 && t->sym >= 120 + 72 * t->slot) put_vw_block(t);
    b = 2 * t->sym++;
    d = (rd(t->frame, b) << 1) | rd(t->frame, b + 1);
    return d == 1 ? 3.0f : d == 0 ? 1.0f : d == 2 ? -1.0f : -3.0f;
}

void ysf_tx_render(ysf_tx_t *t, int16_t *out, int n)
{
    float g = t->amp * (10.0f / 3.0f);
    int i, j;
    for (i = 0; i < n; i++) {
        float acc = 0, y;
        if (t->sub == 0) {
            for (j = 8; j > 0; j--) t->hist[j] = t->hist[j - 1];
            t->hist[0] = (t->phase == YSF_TX_IDLE) ? 0.0f : next_sym(t);
        }
        for (j = 0; j < 9 && t->sub + 10 * j < DMR_RRC_NTAPS; j++) acc += dmr_rrc_taps[t->sub + 10 * j] * t->hist[j];
        y = acc * g;
        out[i] = (int16_t)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
        if (++t->sub == 10) t->sub = 0;
    }
}
