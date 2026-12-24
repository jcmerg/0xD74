/*
 * DMR transmitter core (see dmr_tx.h).
 */
#include "dmr_tx.h"
#include "dmr_rrc.h"

#ifndef TX_COLD
#ifdef HOST
#define TX_COLD
#else
#define TX_COLD __attribute__((section(".ddrtext")))
#endif
#endif

/* ---------------- bit helpers (burst = 33 bytes, MSB first) ---------------- */
static void putb(uint8_t *p, int i, int v)
{
    if (v) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
    else   p[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}
static int getb(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }

static void put_bits(uint8_t *p, int pos, uint64_t v, int n)
{
    int i;
    for (i = 0; i < n; i++) putb(p, pos + i, (int)((v >> (n - 1 - i)) & 1));
}

/* ---------------- codes ---------------- */
/* Golay(20,8): parity for data bit k (LSB first); 12 parity bits = (c & 0xFF) << 4 | c >> 12 */
static const uint16_t golay2087_rows[8] = { 0xB08E, 0xE093, 0x70A9, 0x60DC, 0x7036, 0xD06C, 0x90D9, 0xA03D };
/* QR(16,7): codeword for data bit k (LSB first) */
static const uint16_t qr1676_rows[7] = { 0x0273, 0x04E5, 0x09C9, 0x11E2, 0x21B7, 0x411E, 0x804F };

#define SYNC_MS_VOICE 0x7F7D5DD57DFDull
#define SYNC_MS_DATA  0xD5D7F77FD757ull
#define SYNC_BS_VOICE 0x755FD7DF75F7ull
#define SYNC_BS_DATA  0xDFF57D75DF5Dull

TX_COLD static void slot_type(uint8_t *b, int cc, int dt)
{
    unsigned v = (unsigned)((cc & 15) << 4 | (dt & 15)), c = 0, k;
    uint32_t w;
    for (k = 0; k < 8; k++) if (v >> k & 1) c ^= golay2087_rows[k];
    w = (uint32_t)v << 12 | (c & 0xFF) << 4 | (c >> 12);
    put_bits(b, 98, w >> 10, 10);
    put_bits(b, 156, w & 0x3FF, 10);
}

TX_COLD static void emb(uint8_t *b, int cc, int pi, int lcss)
{
    unsigned v = (unsigned)((cc & 15) << 3 | (pi & 1) << 2 | (lcss & 3)), c = 0, k;
    for (k = 0; k < 7; k++) if (v >> k & 1) c ^= qr1676_rows[k];
    put_bits(b, 108, c >> 8, 8);
    put_bits(b, 148, c & 0xFF, 8);
}

static uint16_t crc_ccitt(const uint8_t *p, int n)
{
    uint16_t c = 0;
    int i, k;
    for (i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (k = 0; k < 8; k++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return (uint16_t)~c;
}

/* GF(256), x^8+x^4+x^3+x^2+1 */
static unsigned gmul(unsigned a, unsigned b)
{
    unsigned r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a <<= 1; if (a & 0x100) a ^= 0x11D;
        b >>= 1;
    }
    return r;
}

TX_COLD static void rs129(const uint8_t *m, uint8_t par[3])
{
    int i;
    par[0] = par[1] = par[2] = 0;
    for (i = 0; i < 9; i++) {
        unsigned d = m[i] ^ par[2];
        par[2] = (uint8_t)(par[1] ^ gmul(14, d));
        par[1] = (uint8_t)(par[0] ^ gmul(56, d));
        par[0] = (uint8_t)gmul(64, d);
    }
}

static void ham15113(uint8_t *d)
{
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    d[12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
    d[13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
    d[14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
}
static void ham1393(uint8_t *d)
{
    d[9]  = d[0] ^ d[1] ^ d[3] ^ d[5] ^ d[6];
    d[10] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7];
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    d[12] = d[0] ^ d[2] ^ d[4] ^ d[5] ^ d[8];
}
static void ham16114(uint8_t *d)
{
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    d[12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
    d[13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
    d[14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
    d[15] = d[0] ^ d[2] ^ d[5] ^ d[6] ^ d[8] ^ d[9] ^ d[10];
}

static uint8_t s_m[196];   /* scratch (static: keep DSP stack use small) */

/* BPTC(196,96): 12 bytes -> info bits 0..97 and 166..263 of the burst */
TX_COLD static void bptc19696(const uint8_t in[12], uint8_t *b)
{
    static const uint8_t ranges[9][2] = { {4, 11}, {16, 26}, {31, 41}, {46, 56}, {61, 71}, {76, 86}, {91, 101}, {106, 116}, {121, 131} };
    uint8_t col[13];
    int r, a, c, pos = 0;
    for (a = 0; a < 196; a++) s_m[a] = 0;
    for (r = 0; r < 9; r++)
        for (a = ranges[r][0]; a <= ranges[r][1]; a++, pos++) s_m[a] = (uint8_t)((in[pos >> 3] >> (7 - (pos & 7))) & 1);
    for (r = 0; r < 9; r++) ham15113(s_m + r * 15 + 1);
    for (c = 0; c < 15; c++) {
        for (a = 0; a < 13; a++) col[a] = s_m[c + 1 + a * 15];
        ham1393(col);
        for (a = 0; a < 13; a++) s_m[c + 1 + a * 15] = col[a];
    }
    for (a = 0; a < 196; a++) {
        int i = (a * 181) % 196;            /* raw[i] = deinterleaved[a] */
        putb(b, i < 98 ? i : i + 68, s_m[a]);
    }
}

/* ---------------- AMBE+2 (3600x2450) FEC + DMR interleave ---------------- */
static const int golay_gen[12] = { 0x63a, 0x31d, 0x7b4, 0x3da, 0x1ed, 0x6cc, 0x366, 0x1b3, 0x6e3, 0x54b, 0x49f, 0x475 };
/* DSD interleave (same tables as dmr_rx.c) */
static const signed char rW[36] = {0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2};
static const signed char rX[36] = {23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4};
static const signed char rY[36] = {0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3};
static const signed char rZ[36] = {5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0};

/* data bits at in[22..11] (MSB first) -> parity in[10..0] (ambe_fr bit order, as DSD/mbelib) */
static void golay23(char *in)
{
    int i, par = 0;
    for (i = 0; i < 12; i++) if (in[22 - i]) par ^= golay_gen[i];
    for (i = 0; i < 11; i++) in[i] = (char)((par >> i) & 1);
}

/* 49 AMBE+2 parameter bits -> 72 channel bits in transmit order (DMR/NXDN 72-bit frame) */
TX_COLD void dmr_ambe72_bits(const char d[49], char out[72])
{
    char fr[4][24];
    unsigned pr, foo = 0;
    int i, j, k;
    for (i = 0; i < 96; i++) ((char *)fr)[i] = 0;
    for (j = 0; j < 12; j++) fr[0][23 - j] = d[j];
    golay23(&fr[0][1]);
    for (i = 1, k = 0; i < 24; i++) k ^= fr[0][i];
    fr[0][0] = (char)k;                                   /* Golay(24,12) even parity */
    for (j = 0; j < 12; j++) fr[1][22 - j] = d[12 + j];
    golay23(&fr[1][0]);
    for (j = 0; j < 11; j++) fr[2][10 - j] = d[24 + j];
    for (j = 0; j < 14; j++) fr[3][13 - j] = d[35 + j];
    /* scramble C1 with the PRNG seeded from C0's data bits (mbe_demodulateAmbe3600x2450Data) */
    for (i = 23; i >= 12; i--) foo = (foo << 1) | (unsigned)fr[0][i];
    pr = 16 * foo;
    for (j = 22, k = 1; j >= 0; j--, k++) {
        pr = (173 * pr + 13849) & 0xFFFF;
        fr[1][j] ^= (char)(pr >> 15);
    }
    for (i = 0; i < 36; i++) {
        out[2 * i] = fr[(int)rW[i]][(int)rX[i]];
        out[2 * i + 1] = fr[(int)rY[i]][(int)rZ[i]];
    }
}

TX_COLD void dmr_tx_ambe72(const char d[49], uint8_t *b, int frame)
{
    char bits[72];
    int i;
    dmr_ambe72_bits(d, bits);
    for (i = 0; i < 72; i++) {
        int p = frame * 72 + i;                           /* payload bit (0..215) */
        putb(b, p < 108 ? p : p + 48, bits[i]);
    }
}

/* ---------------- call setup ---------------- */
TX_COLD static void make_lc(dmr_tx_t *t)
{
    uint8_t d[128];
    int a, b, crc = 0;
    t->lc[0] = (uint8_t)(t->flco & 0x3F);
    t->lc[1] = 0;                 /* FID: standard */
    t->lc[2] = (uint8_t)t->svc;   /* service options */
    t->lc[3] = (uint8_t)(t->dst >> 16); t->lc[4] = (uint8_t)(t->dst >> 8); t->lc[5] = (uint8_t)t->dst;
    t->lc[6] = (uint8_t)(t->src >> 16); t->lc[7] = (uint8_t)(t->src >> 8); t->lc[8] = (uint8_t)t->src;
    for (a = 0; a < 9; a++) crc += t->lc[a];
    crc %= 31;
    for (a = 0; a < 128; a++) d[a] = 0;
    d[106] = (uint8_t)(crc & 1); d[90] = (uint8_t)(crc >> 1 & 1); d[74] = (uint8_t)(crc >> 2 & 1);
    d[58] = (uint8_t)(crc >> 3 & 1); d[42] = (uint8_t)(crc >> 4 & 1);
    {
        static const uint8_t rg[7][2] = { {0, 11}, {16, 27}, {32, 42}, {48, 58}, {64, 74}, {80, 90}, {96, 106} };
        int r;
        b = 0;
        for (r = 0; r < 7; r++)
            for (a = rg[r][0]; a < rg[r][1]; a++, b++) d[a] = (uint8_t)((t->lc[b >> 3] >> (7 - (b & 7))) & 1);
    }
    for (a = 0; a < 112; a += 16) ham16114(d + a);
    for (a = 0; a < 16; a++) d[a + 112] = d[a] ^ d[a + 16] ^ d[a + 32] ^ d[a + 48] ^ d[a + 64] ^ d[a + 80] ^ d[a + 96];
    for (a = 0, b = 0; a < 128; a++) {
        t->emb[a] = d[b];
        b += 16;
        if (b > 127) b -= 127;
    }
}

void dmr_tx_start(dmr_tx_t *t)
{
    int i;
    make_lc(t);
    t->phase = t->n_wake > 0 ? DMR_TX_WAKE : t->n_hdr > 0 ? DMR_TX_HDR : DMR_TX_VOICE;
    t->count = 0; t->vburst = 0; t->stop_req = 0;
    t->unit_sym = 0; t->unit_dup = 0; t->unit_live = 0; t->hold = t->pre_syms;
    t->sub = 0;
    for (i = 0; i < 9; i++) t->hist[i] = 0;
    if (t->dup < 1) t->dup = 1;
}

void dmr_tx_stop(dmr_tx_t *t)
{
    if (t->phase != DMR_TX_IDLE && t->phase != DMR_TX_DONE && t->phase != DMR_TX_TERM) {
        t->stop_req = 1;
        t->phase = t->n_term > 0 ? DMR_TX_TERM : DMR_TX_DONE;
        t->count = 0;
    }
}

/* silence frame (decoded from the standard DMR AMBE+2 silence 0xB9E881526173002A6B) */
static const char silence49[49] = {
    1,1,1,1,1,0,0,0,0,0,0,0, 0,0,0,1,1,0,1,0,1,0,0,1, 1,0,0,1,1,1,1,1,1,0,0, 0,1,1,0,0,1,1,1,0,0,0,0,0,1 };

/* CSBK burst from the 10 message bytes in m (CRC, BPTC, slot type, sync) */
TX_COLD static void wake_burst(dmr_tx_t *t, uint8_t *m, uint8_t *b)
{
    uint16_t c = (uint16_t)(crc_ccitt(m, 10) ^ 0xA5A5);
    int i;
    for (i = 0; i < 33; i++) b[i] = 0;
    m[10] = (uint8_t)(c >> 8); m[11] = (uint8_t)c;
    bptc19696(m, b);
    slot_type(b, t->cc, 3);
    put_bits(b, 108, t->bs_sync ? SYNC_BS_DATA : SYNC_MS_DATA, 48);
}

/* sum of the 132 symbol levels (+3 +1 -1 -3 for dibits 01 00 10 11) */
TX_COLD static int burst_level_sum(const uint8_t *b)
{
    static const signed char lv[4] = { 1, 3, -1, -3 };
    int k, s = 0;
    for (k = 0; k < 132; k++) s += lv[getb(b, 2 * k) << 1 | getb(b, 2 * k + 1)];
    return s;
}

/* |sum of symbol levels| of the wake burst with balance byte bal (measurement tag mode):
   one BPTC encode, so callers spread the search over blocks */
TX_COLD int dmr_tx_wake_sum(dmr_tx_t *t, int bal)
{
    dmr_tx_t u = *t;
    uint8_t b[33];
    int s;
    u.phase = DMR_TX_WAKE; u.bal = bal; u.n_wake = 1000000;
    dmr_tx_next_burst(&u, b);
    s = burst_level_sum(b);
    return s < 0 ? -s : s;
}

TX_COLD int dmr_tx_next_burst(dmr_tx_t *t, uint8_t *b)
{
    int i, kind = t->phase, sync_data = t->bs_sync ? 0 : 1;
    uint8_t m[12];
    (void)sync_data;
    for (i = 0; i < 33; i++) b[i] = 0;
    switch (t->phase) {
    case DMR_TX_WAKE: {
        for (i = 0; i < 12; i++) m[i] = 0;
        m[0] = (uint8_t)(0x80 | (t->csbko ? t->csbko : 0x38));   /* LB, CSBKO (default BS_Dwn_Act) */
        m[1] = 0;                                   /* FID */
        m[4] = (uint8_t)(t->dst >> 16); m[5] = (uint8_t)(t->dst >> 8); m[6] = (uint8_t)t->dst;   /* BS address */
        m[7] = (uint8_t)(t->src >> 16); m[8] = (uint8_t)(t->src >> 8); m[9] = (uint8_t)t->src;
        if (t->tag) { m[2] = (uint8_t)t->tag; m[3] = (uint8_t)t->bal; }   /* measurement tag, mean balance */
        wake_burst(t, m, b);
        t->ctl = 0x43;
        if (++t->count >= t->n_wake) {
            t->count = 0; t->phase = t->n_hdr > 0 ? DMR_TX_HDR : DMR_TX_VOICE;
            /* a duplex hotspot starts its slot clock a fixed delay after hearing the wake-up, so which of its
               slots our 60 ms burst cadence hits is set here: one extra 30 ms unit moves us to the other slot */
            if (t->dup == 1) t->hold = t->shift_syms;
        }
        break;
    }
    case DMR_TX_HDR:
    case DMR_TX_TERM: {
        uint8_t par[3], mask = t->phase == DMR_TX_HDR ? 0x96 : 0x99;
        int dt = t->phase == DMR_TX_HDR ? 1 : 2;
        for (i = 0; i < 9; i++) m[i] = t->lc[i];
        rs129(m, par);
        m[9] = par[2] ^ mask; m[10] = par[1] ^ mask; m[11] = par[0] ^ mask;
        bptc19696(m, b);
        slot_type(b, t->cc, dt);
        put_bits(b, 108, t->bs_sync ? SYNC_BS_DATA : SYNC_MS_DATA, 48);
        t->ctl = (uint8_t)(0x40 | dt);
        if (t->phase == DMR_TX_HDR) {
            if (++t->count >= t->n_hdr) { t->count = 0; t->phase = DMR_TX_VOICE; t->vburst = 0; }
        } else if (++t->count >= t->n_term) { t->count = 0; t->phase = DMR_TX_DONE; }
        break;
    }
    case DMR_TX_VOICE: {
        char d[49];
        int f, v = t->vburst;
        for (f = 0; f < 3; f++) {
            if (t->voice) t->voice(t->ctx, d);
            else for (i = 0; i < 49; i++) d[i] = silence49[i];
            dmr_tx_ambe72(d, b, f);
            t->n_vframes++;
        }
        if (v == 0) put_bits(b, 108, t->bs_sync ? SYNC_BS_VOICE : SYNC_MS_VOICE, 48);
        else {
            static const int lcss[6] = { 0, 1, 3, 3, 2, 0 };
            emb(b, t->cc, 0, lcss[v]);
            if (v <= 4) for (i = 0; i < 32; i++) putb(b, 116 + i, t->emb[(v - 1) * 32 + i]);
        }
        t->ctl = (uint8_t)(v ? v : 0x20);
        t->vburst = (v + 1) % 6;
        break;
    }
    default:
        return DMR_TX_DONE;
    }
    t->n_bursts++;
    return kind;
}

/* ---------------- modulator ---------------- */
static float next_sym(dmr_tx_t *t)
{
    float v = 0;
    int i = t->unit_sym;
    if (i == 0) {
        /* a stop takes effect at the next 30 ms unit, not the next pair: the first terminator goes out in
           whichever slot comes next (the radio un-keys ~40 ms after PTT release), the second in the other */
        /* dup 1: a stop waits for our own slot (unit_dup 0), so the terminators stay in the call's slot */
        if (t->hold > 0 && t->unit_dup == 0 && !t->stop_req) { t->hold--; return 0.0f; }   /* inserted carrier symbol */
        if (t->unit_dup == 0 || (t->stop_req == 1 && t->dup == 2)) {
            t->unit_live = dmr_tx_next_burst(t, t->burst) != DMR_TX_DONE;
            if (t->stop_req == 1) t->stop_req = 2;
        }
        else if (t->dup == 1) t->unit_live = 0;          /* other slot: carrier only */
        t->n_units++;
    }
    if (t->unit_live && i >= DMR_TX_GUARD) {
        int k = 2 * (i - DMR_TX_GUARD), d = getb(t->burst, k) << 1 | getb(t->burst, k + 1);
        static const float lv[4] = { 1.0f, 3.0f, -1.0f, -3.0f };
        v = lv[d];
    }
    if (++t->unit_sym == DMR_TX_UNIT_SYMS) {
        t->unit_sym = 0;
        if (++t->unit_dup >= 2) t->unit_dup = 0;
    }
    return v;
}

void dmr_tx_render(dmr_tx_t *t, int16_t *out, int n)
{
    float g = t->amp * (10.0f / 3.0f);
    int i, j;
    for (i = 0; i < n; i++) {
        float acc = 0, y;
        if (t->sub == 0) {
            for (j = 8; j > 0; j--) t->hist[j] = t->hist[j - 1];
            t->hist[0] = (t->phase == DMR_TX_IDLE) ? 0.0f : next_sym(t);
        }
        for (j = 0; j < 9 && t->sub + 10 * j < DMR_RRC_NTAPS; j++) acc += dmr_rrc_taps[t->sub + 10 * j] * t->hist[j];
        y = acc * g;
        out[i] = (int16_t)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
        if (++t->sub == 10) t->sub = 0;
    }
}
