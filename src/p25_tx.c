/*
 * P25 Phase 1 voice transmitter, see p25_tx.h.
 */
#include "p25_tx.h"
#include "dmr_rrc.h"
#include "vocoder/imbe_enc.h"

enum { DU_HDU = 0x0, DU_TDU = 0x3, DU_LDU1 = 0x5, DU_LDU2 = 0xA };

static const uint8_t sync_bytes[6] = { 0x55, 0x75, 0xF5, 0xFF, 0x77, 0xFF };
/* data-bit offsets (status symbols removed, sync = bits 0..47) */
static const uint16_t imbe_base[9] = { 112, 256, 440, 624, 808, 992, 1176, 1360, 1536 };
static const uint16_t lc_base[6] = { 400, 584, 768, 952, 1136, 1320 };
/* MMDVMHost IMBE_INTERLEAVE: logical bit i (c0 MSB first .. c7) is sent as bit il[i] of the 144-bit slot */
static const uint8_t il[144] = {
    0,  7, 12, 19, 24, 31, 36, 43, 48, 55, 60, 67, 72, 79, 84, 91,  96, 103, 108, 115, 120, 127, 132, 139,
    1,  6, 13, 18, 25, 30, 37, 42, 49, 54, 61, 66, 73, 78, 85, 90,  97, 102, 109, 114, 121, 126, 133, 138,
    2,  9, 14, 21, 26, 33, 38, 45, 50, 57, 62, 69, 74, 81, 86, 93,  98, 105, 110, 117, 122, 129, 134, 141,
    3,  8, 15, 20, 27, 32, 39, 44, 51, 56, 63, 68, 75, 80, 87, 92,  99, 104, 111, 116, 123, 128, 135, 140,
    4, 11, 16, 23, 28, 35, 40, 47, 52, 59, 64, 71, 76, 83, 88, 95, 100, 107, 112, 119, 124, 131, 136, 143,
    5, 10, 17, 22, 29, 34, 41, 46, 53, 58, 65, 70, 77, 82, 89, 94, 101, 106, 113, 118, 125, 130, 137, 142 };

#define STATUS_DIBIT 2               /* "10": subscriber unit, inbound */

static int rd(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
static void wr(uint8_t *p, int i, int b)
{
    if (b) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); else p[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}
static void put(uint8_t *p, int at, uint32_t v, int n)
{
    int i;
    for (i = 0; i < n; i++) wr(p, at + i, (int)((v >> (n - 1 - i)) & 1));
}

/* frame symbol of data bit d (one status symbol after every 35 data symbols) */
static int sym_of(int d) { int h = d >> 1; return h + h / 35; }

/* ---- FEC ---- */
static uint8_t gf_mul(uint8_t a, uint8_t b)          /* GF(64), x^6 + x + 1 */
{
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        b >>= 1; a <<= 1;
        if (a & 0x40) a ^= 0x43;
    }
    return r;
}

/* systematic RS over GF(64), generator roots a^1..a^nroots (as MMDVMHost's RS634717 encode matrices):
   w[0..k-1] data (first = highest degree) -> w[k..k+nroots-1] parity */
static void rs_encode(uint8_t *w, int k, int nroots)
{
    uint8_t g[17], rem[16], a = 1;
    int i, j;
    g[0] = 1;
    for (i = 1; i <= nroots; i++) g[i] = 0;
    for (i = 1; i <= nroots; i++) {
        a = gf_mul(a, 2);
        for (j = i; j >= 1; j--) g[j] ^= gf_mul(g[j - 1], a);
    }
    for (j = 0; j < nroots; j++) rem[j] = 0;
    for (i = 0; i < k; i++) {
        uint8_t f = w[i] ^ rem[0];
        for (j = 0; j < nroots - 1; j++) rem[j] = rem[j + 1];
        rem[nroots - 1] = 0;
        if (f) for (j = 0; j < nroots; j++) rem[j] ^= gf_mul(f, g[j + 1]);
    }
    for (j = 0; j < nroots; j++) w[k + j] = rem[j];
}

/* bytes -> 6-bit words, MSB first */
static void to_hex(const uint8_t *b, int nwords, uint8_t *w)
{
    int i, k;
    for (i = 0; i < nwords; i++) {
        int v = 0;
        for (k = 0; k < 6; k++) { int bit = 6 * i + k; v = (v << 1) | ((b[bit >> 3] >> (7 - (bit & 7))) & 1); }
        w[i] = (uint8_t)v;
    }
}

/* 24 hex words -> Hamming(10,6,3) each, 4 per LC/ES region */
static void put_hexwords(uint8_t *D, const uint8_t *w)
{
    int h;
    for (h = 0; h < 24; h++) {
        int v = w[h], d0 = (v >> 5) & 1, d1 = (v >> 4) & 1, d2 = (v >> 3) & 1, d3 = (v >> 2) & 1, d4 = (v >> 1) & 1, d5 = v & 1;
        int p = ((d0 ^ d1 ^ d2 ^ d5) << 3) | ((d0 ^ d1 ^ d3 ^ d5) << 2) | ((d0 ^ d2 ^ d3 ^ d4) << 1) | (d1 ^ d2 ^ d3 ^ d4);
        put(D, lc_base[h / 4] + 10 * (h % 4), (uint32_t)((v << 4) | p), 10);
    }
}

/* Golay(23,12) generator 0xC75 + even parity -> 24 bits (data in the top 12) */
static uint32_t golay24(uint32_t data)
{
    uint32_t c = data << 11, r = c;
    int i, p = 0;
    for (i = 22; i >= 11; i--) if (r & (1u << i)) r ^= 0xC75u << (i - 11);
    c |= r & 0x7FF;
    for (i = 0; i < 23; i++) p ^= (int)((c >> i) & 1);
    return (c << 1) | (uint32_t)p;
}

/* NID: BCH(63,16) of (NAC, DUID), generator 0xCD930BDD3B2B, + parity bit (1 for LDUs, as MMDVMHost) */
static void put_nid(uint8_t *D, uint32_t nac, int duid)
{
    const uint64_t g = 0xCD930BDD3B2BULL;
    uint64_t info = ((uint64_t)(nac & 0xFFF) << 4) | (uint64_t)duid, r = info << 47, cw;
    int i;
    for (i = 62; i >= 47; i--) if ((r >> i) & 1) r ^= g << (i - 47);
    cw = (info << 47) | r;
    cw = (cw << 1) | (uint64_t)(duid == DU_LDU1 || duid == DU_LDU2);
    put(D, 48, (uint32_t)(cw >> 32), 32);
    put(D, 80, (uint32_t)cw, 32);
}

/* ---- data units ---- */
static void build_du(p25_tx_t *t, int duid)
{
    int i;
    for (i = 0; i < (int)sizeof t->D; i++) t->D[i] = 0;
    for (i = 0; i < 6; i++) t->D[i] = sync_bytes[i];
    put_nid(t->D, t->nac, duid);
    t->duid = duid; t->sym = 0; t->slot = 9;
    if (duid == DU_HDU) {
        uint8_t b[15] = { 0 }, w[36];
        b[10] = 0x80;                                    /* ALGID: clear; MI, MFID, KID 0 */
        b[13] = (uint8_t)(t->dst >> 8); b[14] = (uint8_t)t->dst;
        to_hex(b, 20, w);
        rs_encode(w, 20, 16);
        for (i = 0; i < 36; i++) put(t->D, 112 + 18 * i, golay24(w[i]) & 0x3FFFF, 18);
        t->nsym = 396;
    } else if (duid == DU_LDU1 || duid == DU_LDU2) {
        uint8_t b[12] = { 0 }, w[24];
        if (duid == DU_LDU1) {                           /* LCF 0x00 group / 0x03 unit voice, MFID 0, service options 0 */
            if (t->unit) { b[0] = 0x03; b[3] = (uint8_t)(t->dst >> 16); }
            b[4] = (uint8_t)(t->dst >> 8); b[5] = (uint8_t)t->dst;
            b[6] = (uint8_t)(t->src >> 16); b[7] = (uint8_t)(t->src >> 8); b[8] = (uint8_t)t->src;
            to_hex(b, 12, w);
            rs_encode(w, 12, 12);
        } else {                                         /* ES: MI 0, ALGID 0x80, KID 0 */
            b[9] = 0x80;
            to_hex(b, 16, w);
            rs_encode(w, 16, 8);
        }
        put_hexwords(t->D, w);                           /* low speed data: 0 (valid with parity 0) */
        t->nsym = 864; t->slot = 0;
    } else {
        t->nsym = 72;                                    /* TDU */
    }
    t->n_frames++;
}

static void fill_slot(p25_tx_t *t, int k)
{
    char d[88], fr[8][23];
    static const uint8_t len[8] = { 23, 23, 23, 23, 15, 15, 15, 7 };
    int r, j, i = 0;
    if (t->voice) t->voice(t->ctx, d);
    else for (j = 0; j < 88; j++) d[j] = imbe_null[j];
    imbe_fec_encode(d, fr);
    for (r = 0; r < 8; r++)
        for (j = len[r] - 1; j >= 0; j--, i++) wr(t->D, imbe_base[k] + il[i], fr[r][j]);
    t->n_vframes++;
}

/* start the next data unit; 0 = call over */
static int next_du(p25_tx_t *t)
{
    for (;;) switch (t->phase) {
    case P25_TX_PRE:
        t->phase = P25_TX_HDU;
        if (t->n_pre > 0) { t->duid = -1; t->nsym = t->n_pre; t->sym = 0; t->slot = 9; return 1; }
        break;
    case P25_TX_HDU:
        build_du(t, DU_HDU);
        t->phase = P25_TX_LDU; t->ldu2 = 0;
        return 1;
    case P25_TX_LDU:
        if (t->stop_req) { t->phase = P25_TX_TERM; t->count = 0; break; }
        build_du(t, t->ldu2 ? DU_LDU2 : DU_LDU1);
        t->ldu2 ^= 1;
        return 1;
    case P25_TX_TERM:
        if (t->count < t->n_term) { t->count++; build_du(t, DU_TDU); return 1; }
        t->phase = P25_TX_DONE;
        return 0;
    default:
        return 0;
    }
}

int p25_tx_next_dibit(p25_tx_t *t)
{
    int s, k;
    if (t->sym >= t->nsym && !next_du(t)) { t->live = 0; return -1; }
    t->live = 1;
    s = t->sym++;
    if (t->duid < 0) return (s & 1) ? 3 : 1;             /* preamble +3 -3 */
    if (t->slot < 9 && s == sym_of(imbe_base[t->slot])) fill_slot(t, t->slot++);
    if (s % 36 == 35) return STATUS_DIBIT;
    k = 2 * (s - s / 36);
    return (rd(t->D, k) << 1) | rd(t->D, k + 1);
}

void p25_tx_start(p25_tx_t *t)
{
    int i;
    t->phase = P25_TX_PRE;
    t->count = 0; t->stop_req = 0; t->ldu2 = 0; t->live = 0;
    t->duid = -1; t->nsym = 0; t->sym = 0; t->slot = 9;
    if (!t->nac) t->nac = P25_TX_NAC_DEFAULT;
    for (i = 0; i < 9; i++) t->hist[i] = 0;
    t->sub = 0;
    t->n_frames = 0; t->n_vframes = 0;
}

void p25_tx_stop(p25_tx_t *t)
{
    if (t->phase != P25_TX_IDLE && t->phase != P25_TX_DONE) t->stop_req = 1;
}

void p25_tx_render(p25_tx_t *t, int16_t *out, int n)
{
    float g = t->amp * (10.0f / 3.0f);
    int i, j;
    for (i = 0; i < n; i++) {
        float acc = 0, y;
        if (t->sub == 0) {
            float v = 0.0f;
            for (j = 8; j > 0; j--) t->hist[j] = t->hist[j - 1];
            if (t->phase != P25_TX_IDLE && t->phase != P25_TX_DONE) {
                int d = p25_tx_next_dibit(t);
                v = d == 1 ? 3.0f : d == 0 ? 1.0f : d == 2 ? -1.0f : d == 3 ? -3.0f : 0.0f;
            }
            t->hist[0] = v;
        }
        for (j = 0; j < 9 && t->sub + 10 * j < DMR_RRC_NTAPS; j++) acc += dmr_rrc_taps[t->sub + 10 * j] * t->hist[j];
        y = acc * g;
        out[i] = (int16_t)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
        if (++t->sub == 10) t->sub = 0;
    }
}
