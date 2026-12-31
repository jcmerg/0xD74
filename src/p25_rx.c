/*
 * P25 Phase 1 (C4FM) voice receiver (see p25_rx.h).
 * Freestanding C99 (host + C674x).
 */
#include "p25_rx.h"
#include "vocoder/imbe.h"

#ifndef P25_COLD
#if defined(__TMS320C6X__) || defined(_TMS320C6X)
#define P25_COLD __attribute__((section(".ddrtext")))
#else
#define P25_COLD
#endif
#endif

#define SYNC_THR   0.80f            /* correlator threshold (every sync is then checked by the NID's BCH code) */
#define NID_MAXD   8                /* BCH(63,16) d = 23: accept up to 8 differing bits */
#define FLY_MAX    3                /* LDUs bridged without a detected sync */
#define NID_SYMS   33               /* symbols after the sync holding the NID (incl. one status symbol) */
#define TM_D       2                /* early/late sample offset for timing tracking (0.2 symbol) */
#define TM_THR     0.08f            /* normalised error for a 1-sample (0.1 symbol) step: ~0.6 sample off */

/* 0x5575F5FF77FF as symbols, first sent first */
static const signed char sync_sym[P25_SYNC_SYMS] = {
    3, 3, 3, 3, 3, -3, 3, 3, -3, -3, 3, 3, -3, -3, -3, -3, 3, -3, 3, -3, -3, -3, -3, -3 };

/* NID generator rows: info bit i (0 = NAC MSB .. 15 = DUID LSB) -> 64-bit NID (63-bit codeword << 1, bit 0 = 0) */
static const uint64_t nid_g[16] = {
    0x8000CD930BDD3B2AULL, 0x4000AB5A8E33A6BEULL, 0x2000983E4CC4E874ULL, 0x10004C1F2662743AULL,
    0x0800EB9C98EC0136ULL, 0x0400B85D47AB3BB0ULL, 0x02005C2EA3D59DD8ULL, 0x01002E1751EACEECULL,
    0x0080170BA8F56776ULL, 0x0040C616DFA78890ULL, 0x0020630B6FD3C448ULL, 0x00103185B7E9E224ULL,
    0x000818C2DBF4F112ULL, 0x0004C1F2662743A2ULL, 0x0002AD6A38CE9AFAULL, 0x00019B2617BA7656ULL };
static const uint8_t duids[7] = { P25_LDU1, P25_LDU2, P25_TDU, P25_TDULC, P25_HDU, P25_TSDU, P25_PDU };

/* LDU field starts in the de-statused bit stream D (D[0..47] = sync) */
static const uint16_t imbe_base[9] = { 112, 256, 440, 624, 808, 992, 1176, 1360, 1536 };
static const uint16_t lc_base[6] = { 400, 584, 768, 952, 1136, 1320 };
/* bit t of an IMBE slot -> imbe_fr[row][col] (bit order as DSD/mbelib) */
static const uint8_t imbe_row[144] = {
    0, 1, 2, 3, 4, 5, 1, 0, 3, 2, 5, 4, 0, 1, 2, 3, 4, 6, 1, 0, 3, 2, 6, 4,
    0, 1, 2, 3, 4, 6, 1, 0, 3, 2, 6, 4, 0, 1, 2, 3, 4, 6, 1, 0, 3, 2, 6, 4,
    0, 1, 2, 3, 4, 6, 1, 0, 3, 2, 6, 4, 0, 1, 2, 3, 4, 6, 1, 0, 3, 2, 6, 5,
    0, 1, 2, 3, 5, 6, 1, 0, 3, 2, 6, 5, 0, 1, 2, 3, 5, 6, 1, 0, 3, 2, 6, 5,
    0, 1, 2, 3, 5, 6, 1, 0, 3, 2, 7, 5, 0, 1, 2, 3, 5, 7, 1, 0, 3, 2, 7, 5,
    0, 1, 2, 4, 5, 7, 1, 0, 4, 3, 7, 5, 0, 2, 3, 4, 5, 7, 2, 1, 4, 3, 7, 5 };
static const uint8_t imbe_col[144] = {
    22, 21, 20, 19, 10,  1, 20, 21, 18, 19,  0,  9, 20, 19, 18, 17,  8, 14, 18, 19, 16, 17, 13,  7,
    18, 17, 16, 15,  6, 12, 16, 17, 14, 15, 11,  5, 16, 15, 14, 13,  4, 10, 14, 15, 12, 13,  9,  3,
    14, 13, 12, 11,  2,  8, 12, 13, 10, 11,  7,  1, 12, 11, 10,  9,  0,  6, 10, 11,  8,  9,  5, 14,
    10,  9,  8,  7, 13,  4,  8,  9,  6,  7,  3, 12,  8,  7,  6,  5, 11,  2,  6,  7,  4,  5,  1, 10,
     6,  5,  4,  3,  9,  0,  4,  5,  2,  3,  6,  8,  4,  3,  2,  1,  7,  5,  2,  3,  0,  1,  4,  6,
     2,  1,  0, 14,  5,  3,  0,  1, 13, 22,  2,  4,  0, 22, 21, 12,  3,  1, 21, 22, 11, 20,  0,  2 };

/* ---------------- helpers ---------------- */

static int level_of(int d) { return d == 1 ? 3 : d == 0 ? 1 : d == 2 ? -1 : -3; }
static int slice(float v) { return v > 2.0f ? 1 : v > 0.0f ? 0 : v > -2.0f ? 2 : 3; }

/* data bit d of the de-statused stream (d >= 48): symbol j after the sync */
static int d_sym(int d)
{
    int m = d >> 1;                                 /* data symbol number from the frame start */
    return m + m / 35 - P25_SYNC_SYMS;              /* + status symbols before it */
}
static int d_bit(const p25_rx_t *p, int d) { return (p->dib[d_sym(d)] >> (1 - (d & 1))) & 1; }
static int d_ready(const p25_rx_t *p, int d) { return d_sym(d) < p->nsym; }

static int pc32(uint32_t x)
{
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    return (int)((((x + (x >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24);
}
static int nid_dist(uint64_t nid, unsigned info)
{
    uint64_t e = 0, x;
    int i;
    for (i = 0; i < 16; i++) if (info & (0x8000u >> i)) e ^= nid_g[i];
    x = (nid ^ e) & ~1ULL;                          /* bit 0 (the extra bit) is not part of the code */
    return pc32((uint32_t)x) + pc32((uint32_t)(x >> 32));
}
static int duid_valid(int d) { int i; for (i = 0; i < 7; i++) if (duids[i] == d) return 1; return 0; }

/* Hamming(10,6,3) hex word at D[base..base+9]: returns the 6 data bits, -1 if uncorrectable; *fix = 1 if corrected */
static int hex_word(const p25_rx_t *p, int base, int *fix)
{
    int b[10], i, s, p0, p1, p2, p3;
    for (i = 0; i < 10; i++) b[i] = d_bit(p, base + i);
    p0 = b[0] ^ b[1] ^ b[2] ^ b[5]; p1 = b[0] ^ b[1] ^ b[3] ^ b[5];
    p2 = b[0] ^ b[2] ^ b[3] ^ b[4]; p3 = b[1] ^ b[2] ^ b[3] ^ b[4];
    s = (p0 != b[6]) | (p1 != b[7]) << 1 | (p2 != b[8]) << 2 | (p3 != b[9]) << 3;
    *fix = s != 0;
    switch (s) {
    case 0x0: case 0x1: case 0x2: case 0x4: case 0x8: break;          /* clean, or a parity bit */
    case 0x7: b[0] ^= 1; break;
    case 0xB: b[1] ^= 1; break;
    case 0xD: b[2] ^= 1; break;
    case 0xE: b[3] ^= 1; break;
    case 0xC: b[4] ^= 1; break;
    case 0x3: b[5] ^= 1; break;
    default: return -1;
    }
    return b[0] << 5 | b[1] << 4 | b[2] << 3 | b[3] << 2 | b[4] << 1 | b[5];
}
/* hex word h (0..23) of the LC / ES field */
static int lc_hex(const p25_rx_t *p, int h, int *fix) { return hex_word(p, lc_base[h >> 2] + 10 * (h & 3), fix); }

/* ---------------- levels / timing ---------------- */

static float sync_fit(p25_rx_t *p, uint32_t ts, float *g, float *c)
{
    float sy = 0, ss = 0, s1 = 0, y1 = 0, yy = 0, n = (float)P25_SYNC_SYMS, den, cov, vy;
    int k;
    for (k = 0; k < P25_SYNC_SYMS; k++) {
        float v = DMR_YAT(p->fe, ts - (uint32_t)(P25_SYNC_SYMS - 1 - k) * DMR_SPS), s = (float)sync_sym[k];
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

P25_COLD static void du_reset(p25_rx_t *p);
P25_COLD static int start_du(p25_rx_t *p, uint32_t t, int search, float min_c2)
{
    float best = -1, g = 0, c = 0;
    int d, best_d = 0;
    for (d = -search; d <= search; d++) {
        float gg, cc, q = sync_fit(p, t + (uint32_t)d, &gg, &cc);
        if (q > best) { best = q; best_d = d; g = gg; c = cc; }
    }
    if (best < min_c2 || g == 0.0f) return 0;
    p->ts = t + (uint32_t)best_d; p->g = g; p->c = c;
    p->start_c2 = best;
    du_reset(p);
    return 1;
}

/* flywheel: no sync where the next DU should be. Timing and levels carry on from the previous DU (a fit on the
   missing sync would be noise) */
P25_COLD static void start_fly(p25_rx_t *p, uint32_t t)
{
    p->ts = t; p->start_c2 = 0.0f;
    du_reset(p);
    p->fly = 1;
}

P25_COLD static void du_reset(p25_rx_t *p)
{
    p->nsym = 0; p->want = 0; p->active = 1; p->fly = 0;
    p->bs_y = p->bs_sy = p->bs_ss = p->bs_s1 = 0; p->bs_n = 0; p->tm_e = p->tm_q = 0;
    p->nid_done = 0; p->duid = -1; p->next_imbe = 0; p->lc_done = 0; p->es_done = 0;
}

/* ---------------- decode steps ---------------- */

P25_COLD static void call_end(p25_rx_t *p)
{
    if (p->in_call && p->call_cb) p->call_cb(p->ctx, 2, p->lc_lcf, p->lc_src, p->lc_dst, p->call_nac);
    p->in_call = 0; p->expect = 0; p->fly_run = 0; p->lc_seen = 0; p->encrypted = 0; p->enc_vote = 0;
}

static int du_body(int duid)                       /* symbols after the sync */
{
    switch (duid) {
    case P25_HDU:   return 396 - P25_SYNC_SYMS;
    case P25_TDU:   return 72 - P25_SYNC_SYMS;
    case P25_LDU1: case P25_LDU2: return P25_LDU_SYMS - P25_SYNC_SYMS;
    case P25_TSDU:  return 180 - P25_SYNC_SYMS;
    case P25_TDULC: return 216 - P25_SYNC_SYMS;
    default:        return 0;                      /* PDU: variable length, not followed */
    }
}

P25_COLD static void decode_nid(p25_rx_t *p)
{
    uint64_t nid = 0;
    unsigned info;
    int d, nac, duid, dist, i, k, best = 99, bduid = -1, bnac = 0;
    for (d = 48; d < 112; d++) nid = (nid << 1) | (uint64_t)d_bit(p, d);
    info = (unsigned)(nid >> 48);
    nac = (int)(info >> 4); duid = (int)(info & 15u);
    dist = nid_dist(nid, info);
    if (duid_valid(duid) && dist <= NID_MAXD) { best = dist; bduid = duid; bnac = nac; }
    else {
        /* errors in the info bits: try every DUID with the received NAC and the call's NAC */
        for (k = 0; k < (p->in_call ? 2 : 1); k++) {
            int n = k ? p->call_nac : nac;
            for (i = 0; i < 7; i++) {
                int e = nid_dist(nid, (unsigned)(n << 4 | duids[i]));
                if (e < best) { best = e; bduid = duids[i]; bnac = n; }
            }
        }
        if (best > NID_MAXD) bduid = -1;
    }
    p->nid_done = 1;
    if (bduid < 0 && p->in_call && (p->last_duid == P25_LDU1 || p->last_duid == P25_LDU2 || p->last_duid == P25_HDU)) {
        /* in a voice call: the next DU is the other LDU (as MMDVMHost guesses) */
        bduid = p->last_duid == P25_LDU1 ? P25_LDU2 : P25_LDU1; bnac = p->call_nac; best = 99;
        p->n_nid_guess++;
    }
    if (bduid < 0 || !du_body(bduid)) {
        p->n_nid_bad++;
        p->active = 0;
        if (p->fly) p->fly_run = FLY_MAX;           /* flywheel landed on nothing: stop bridging */
        return;
    }
    if (best <= NID_MAXD) { p->n_nid_ok++; p->last_ok_t = p->fe->t; }
    p->duid = bduid; p->nac = bnac; p->nid_dist = best;
    p->want = du_body(bduid);
    switch (bduid) {
    case P25_LDU1: p->n_ldu1++; break;
    case P25_LDU2: p->n_ldu2++; break;
    case P25_HDU:  p->n_hdu++; break;
    case P25_TDU:  p->n_tdu++; break;
    case P25_TDULC: p->n_tdulc++; break;
    default: p->n_other++; break;
    }
    if (bduid == P25_LDU1 || bduid == P25_LDU2) {
        if (!p->in_call) { p->in_call = 1; p->call_nac = bnac; p->encrypted = 0; p->enc_vote = 0; p->lc_seen = 0; }
    } else if (bduid == P25_HDU) {
        if (p->in_call) call_end(p);
        p->in_call = 1; p->call_nac = bnac; p->encrypted = 0; p->enc_vote = 0; p->lc_seen = 0;   /* new call */
    } else if (bduid == P25_TDU || bduid == P25_TDULC) {
        call_end(p);
    }
    p->last_duid = bduid;
}

P25_COLD static void decode_imbe(p25_rx_t *p, int k)
{
    char fr[8][23], d[88];
    int t, r, c, base = imbe_base[k], errs;
    for (r = 0; r < 8; r++) for (c = 0; c < 23; c++) fr[r][c] = 0;
    for (t = 0; t < 144; t++) fr[imbe_row[t]][imbe_col[t]] = (char)d_bit(p, base + t);
    errs = imbe_ecc(fr, d, 0);
    p->n_imbe++; p->n_imbe_errs += (uint32_t)errs;
    if (p->encrypted) { p->n_enc++; return; }
    if (p->voice_cb) p->voice_cb(p->ctx, d, errs);
}

#if P25_RS
/* ---- RS(24,12,13) over GF(64), x^6 + x + 1, generator roots a^1..a^12 (the inverse of p25_tx.c rs_encode) ---- */
static uint8_t gf_exp[126], gf_log[64];
#ifndef RS_MAXW
#define RS_MAXW 8                   /* words repaired in all */
#define RS_MAXD 12                  /* 2 x errors + erasures */
#endif
#ifndef LC_EARLY
#define LC_EARLY 0                  /* 1 = an LC whose Hamming words are clean does not wait for the parity words (~58 ms
                                       sooner, but a word the Hamming code repaired wrongly shows a wrong ID) */
#endif
P25_COLD static void gf_init(void)
{
    int i, v = 1;
    for (i = 0; i < 63; i++) {
        gf_exp[i] = gf_exp[i + 63] = (uint8_t)v; gf_log[v] = (uint8_t)i;
        v <<= 1; if (v & 64) v ^= 0x43;
    }
}
static int gm(int a, int b) { return a && b ? gf_exp[gf_log[a] + gf_log[b]] : 0; }
static int gdiv(int a, int b) { return a ? gf_exp[gf_log[a] + 63 - gf_log[b]] : 0; }

P25_COLD static int rs_syndromes(const uint8_t w[24], uint8_t s[12])
{
    int i, j, any = 0;
    for (i = 0; i < 12; i++) {
        int v = 0;
        for (j = 0; j < 24; j++) v = (v ? gf_exp[gf_log[v] + i + 1] : 0) ^ w[j];
        s[i] = (uint8_t)v; any |= v;
    }
    return any;
}

/* w[0] = highest degree; er: bit j = word j is an erasure. Repairs w and returns the number of words changed or
   erased, -1 if there is no codeword near enough. At most 8 words in all, so that noise hardly ever makes one */
P25_COLD static int rs_repair(uint8_t w[24], uint32_t er)
{
    uint8_t s[12], lam[13] = {1}, b[13], t[13], om[12];
    int i, j, k, L, ne = 0, nf = 0;
    for (j = 0; j < 24; j++) if (er >> j & 1) {      /* erasure locator */
        int x = gf_exp[23 - j];
        if (++ne > 8) return -1;
        for (k = ne; k >= 1; k--) lam[k] ^= (uint8_t)gm(lam[k - 1], x);
    }
    if (!rs_syndromes(w, s)) return ne;
    for (k = 0; k < 13; k++) b[k] = lam[k];
    for (L = ne, i = ne; i < 12; i++) {              /* Berlekamp-Massey from there */
        int d = 0;
        for (k = 0; k <= i; k++) d ^= gm(lam[k], s[i - k]);
        for (k = 12; k >= 1; k--) b[k] = b[k - 1];
        b[0] = 0;
        if (!d) continue;
        for (k = 0; k < 13; k++) t[k] = lam[k] ^ (uint8_t)gm(d, b[k]);
        if (2 * L <= i + ne) {
            L = i + 1 + ne - L;
            for (k = 0; k < 13; k++) b[k] = (uint8_t)gdiv(lam[k], d);
        }
        for (k = 0; k < 13; k++) lam[k] = t[k];
    }
    if (L > RS_MAXW || 2 * L - ne > RS_MAXD) return -1;
    for (k = L + 1; k < 13; k++) if (lam[k]) return -1;
    for (i = 0; i < 12; i++) { int v = 0; for (k = 0; k <= i; k++) v ^= gm(lam[k], s[i - k]); om[i] = (uint8_t)v; }
    for (j = 0; j < 24; j++) {                       /* roots and values (Forney, first root a^1) */
        int xi = j < 23 ? 40 + j : 0, v = 0, o = 0, dv = 0, p = 0;
        for (k = 0; k < 13; k++) {
            int e = lam[k] ? gf_exp[gf_log[lam[k]] + p] : 0;
            v ^= e;
            if (k & 1) dv ^= e;                      /* x * lambda'(x) */
            if (k < 12 && om[k]) o ^= gf_exp[gf_log[om[k]] + p];
            p += xi; if (p >= 63) p -= 63;       /* no %: the DSP cannot divide */
        }
        if (v) continue;
        if (!dv) return -1;
        w[j] ^= (uint8_t)gm(gdiv(o, dv), gf_exp[xi]);
        nf++;
    }
    return nf == L && !rs_syndromes(w, s) ? nf : -1;
}

/* the 12 data words of a suspect LC, repaired with its parity words */
P25_COLD static int lc_words_rs(const p25_rx_t *p, uint8_t w[24])
{
    uint32_t er = 0;
    int h, fix;
    if (!gf_exp[0]) gf_init();
    for (h = 0; h < 24; h++) {
        int v = lc_hex(p, h, &fix);
        if (v < 0) { er |= 1u << h; v = 0; }
        w[h] = (uint8_t)v;
    }
    return rs_repair(w, er) >= 0;
}
#endif

#if defined(DBG_FECBENCH) && P25_RS
/* cycles of one repair at its limit: case 0 = 6 wrong words, 1 = 4 erasures and 4 wrong, 2 = nothing wrong */
P25_COLD uint32_t p25_bench(int c, uint32_t (*tsc)(void))
{
    uint8_t w[24];
    uint32_t t, er = 0;
    int i, ok;
    if (!gf_exp[0]) gf_init();
    for (i = 0; i < 24; i++) w[i] = 0;               /* the zero word is a codeword */
    if (c == 0) for (i = 0; i < 6; i++) w[4 * i] = (uint8_t)(i + 9);
    if (c == 1) { er = 0x000F00u; w[9] = 5; w[11] = 33; for (i = 0; i < 4; i++) w[12 + 3 * i] = (uint8_t)(i + 7); }
    t = tsc(); ok = rs_repair(w, er); t = tsc() - t;
    return ok < 0 ? 0xFFFFFFFFu : t;
}
#endif

/* LDU1 Link Control: hex words 0..11 (the RS parity words 12..23 are not checked). With P25_RS the
   LC waits for them (lc_done 2) and is checked and repaired */
P25_COLD static void decode_lc(p25_rx_t *p)
{
    uint8_t L[9];
    uint32_t bits = 0;
    int h, nb = 0, fixes = 0, i = 0, lcf;
    uint32_t src, dst;
#if P25_RS
    uint8_t rw[24];
    int late = p->lc_done == 2;
    if (late && !lc_words_rs(p, rw)) {                  /* the signal faded in the parity words? Then only 12 clean data words count */
        for (h = 0; h < 12; h++) { int fix, w = lc_hex(p, h, &fix); if (w < 0 || fix) { p->n_lc_bad++; return; } rw[h] = (uint8_t)w; }
    }
#endif
    for (h = 0; h < 12; h++) {
        int fix, w;
#if P25_RS
        if (late) { w = rw[h]; fix = 0; }
        else {
            w = lc_hex(p, h, &fix);
            if (w < 0 || fix || !LC_EARLY) { p->lc_done = 2; return; }
        }
#else
        w = lc_hex(p, h, &fix);
        if (w < 0) { p->n_lc_bad++; return; }
#endif
        fixes += fix;
        bits = bits << 6 | (uint32_t)w; nb += 6;
        while (nb >= 8) { L[i++] = (uint8_t)(bits >> (nb - 8)); nb -= 8; }
    }
    lcf = L[0] & 0x3F;
    if (lcf == 0x00) dst = (uint32_t)L[4] << 8 | L[5];
    else if (lcf == 0x03) dst = (uint32_t)L[3] << 16 | (uint32_t)L[4] << 8 | L[5];
    else { p->n_lc_bad++; return; }
    src = (uint32_t)L[6] << 16 | (uint32_t)L[7] << 8 | L[8];
    /* trust a clean LC, or one repeating the previous */
    if (fixes && !(p->lc_seen && src == p->lc_src && dst == p->lc_dst && lcf == p->lc_lcf)) {
        p->lc_src = src; p->lc_dst = dst; p->lc_lcf = lcf; p->lc_seen = 1;
        p->n_lc_bad++;
        return;
    }
    p->n_lc_ok++;
    p->lc_src = src; p->lc_dst = dst; p->lc_lcf = lcf; p->lc_seen = 2;
    if (p->call_cb) p->call_cb(p->ctx, 0, lcf, src, dst, p->nac);
}

/* LDU2 encryption sync: ALGID = ES byte 9 = hex word 12 (6 bits) + the top 2 bits of hex word 13. The mute
   follows only two LDU2s in a row that agree (a garbled ES must not mute a clear call) */
P25_COLD static void decode_es(p25_rx_t *p)
{
    int f1, f2, a = lc_hex(p, 12, &f1), b = lc_hex(p, 13, &f2), enc;
    if (a < 0 || b < 0) { p->enc_vote = 0; return; }
    enc = ((a << 2) | (b >> 4)) != 0x80;
    if (enc == p->encrypted) { p->enc_vote = 0; return; }
    if (++p->enc_vote >= 2) { p->encrypted = enc; p->enc_vote = 0; }
}

/* next pending step of the current DU; returns 1 if one ran */
P25_COLD static int du_step(p25_rx_t *p)
{
    if (!p->nid_done) {
        if (p->nsym < NID_SYMS) return 0;
        decode_nid(p);
        return 1;
    }
    if (p->duid == P25_LDU1 || p->duid == P25_LDU2) {
        if (p->duid == P25_LDU1 && !p->lc_done && d_ready(p, lc_base[2] + 39)) { p->lc_done = 1; decode_lc(p); return 1; }
#if P25_RS
        if (p->lc_done == 2 && d_ready(p, lc_base[5] + 39)) { decode_lc(p); p->lc_done = 1; return 1; }
#endif
        if (p->duid == P25_LDU2 && !p->es_done && d_ready(p, lc_base[3] + 19)) { decode_es(p); p->es_done = 1; return 1; }
        if (p->next_imbe < 9 && d_ready(p, imbe_base[p->next_imbe] + 143)) { decode_imbe(p, p->next_imbe++); return 1; }
    }
    return 0;
}

/* all symbols in and every step done: close the DU, set up the next sync's expected time */
P25_COLD static void du_close(p25_rx_t *p)
{
    p->active = 0;
    if (p->in_call && (p->duid == P25_LDU1 || p->duid == P25_LDU2 || p->duid == P25_HDU)) {
        p->expect = p->ts + (uint32_t)(p->want + P25_SYNC_SYMS) * DMR_SPS;
        if (!p->fly) p->fly_run = 0;
    } else p->expect = 0;
}

P25_COLD static void finish_du(p25_rx_t *p)
{
    while (p->active && du_step(p)) ;
    if (p->active && p->nid_done && p->nsym >= p->want) du_close(p);
}

P25_COLD static void on_sync(void *ctx, uint32_t t, int sign, float c2)
{
    p25_rx_t *p = (p25_rx_t *)ctx;
    (void)sign;
    p->n_sync++;
    if (p->active) {
        if (p->nid_done) {
            /* a valid DU is being collected: payload can look like a sync; only its end makes room */
            if (p->nsym < p->want) return;
            finish_du(p);
        } else if (c2 <= p->start_c2) return;      /* keep the better start until the NID tells */
    }
    if (start_du(p, t, 1, 0.0f)) p->start_c2 = c2 > p->start_c2 ? c2 : p->start_c2;
}

void p25_rx_block(p25_rx_t *p)
{
    dmr_rx_t *fe = p->fe;
    if (p->active) {
        int lim = p->want ? p->want : NID_SYMS;
        while (p->nsym < lim) {
            uint32_t tt = p->ts + (uint32_t)(p->nsym + 1) * DMR_SPS;
            float v, s;
            int dib;
            if ((int32_t)(fe->t - 1 - (tt + TM_D)) < 0) break;
            v = DMR_YAT(fe, tt);
            dib = slice((v - p->c) / p->g);
            p->dib[p->nsym++] = (uint8_t)dib;
            /* decision-directed level refit and early/late timing per 36-symbol status block */
            s = (float)level_of(dib);
            p->bs_y += v; p->bs_sy += s * v; p->bs_ss += s * s; p->bs_s1 += s;
            p->tm_e += s * (DMR_YAT(fe, tt + TM_D) - DMR_YAT(fe, tt - TM_D)); p->tm_q += s * s;
            if (++p->bs_n == 36) {
                /* sampling before the pulse peak -> the later sample is larger (times the symbol's sign) */
                float e = p->tm_q > 0.0f ? p->tm_e / (p->g * p->tm_q) : 0.0f;
                if (e > TM_THR) { p->ts++; p->n_tadj++; } else if (e < -TM_THR) { p->ts--; p->n_tadj++; }
                p->tm_e = p->tm_q = 0;
                float n = 36.0f, den = n * p->bs_ss - p->bs_s1 * p->bs_s1;
                if (den > 1.0f) {
                    float g = (n * p->bs_sy - p->bs_s1 * p->bs_y) / den, r = g / p->g;
                    if (r > 0.7f && r < 1.4f) {
                        p->g = 0.5f * (p->g + g);
                        p->c = 0.5f * (p->c + (p->bs_y - g * p->bs_s1) / n);
                    }
                }
                p->bs_y = p->bs_sy = p->bs_ss = p->bs_s1 = 0; p->bs_n = 0;
            }
        }
    } else if (p->in_call && p->expect && (int32_t)(fe->t - 1 - (p->expect + 12)) >= 0) {
        /* no sync where the next DU should start: flywheel (the NID check decides) */
        uint32_t e = p->expect;
        p->expect = 0;
        if (p->fly_run < FLY_MAX && (int32_t)(fe->t - e) < 200) {
            start_fly(p, e); p->fly_run++; p->n_fly++;
        } else call_end(p);
    }
}

int p25_rx_service(p25_rx_t *p)
{
    int r;
    if (!p->active) return 0;
    r = du_step(p);
    if (p->active && p->nid_done && p->nsym >= p->want && !r) {
        /* nothing left but closing (all steps done) */
        if (p->next_imbe >= 9 || (p->duid != P25_LDU1 && p->duid != P25_LDU2)) du_close(p);
    }
    return r;
}

P25_COLD void p25_rx_restart(p25_rx_t *p)
{
    p->active = 0; p->in_call = 0; p->expect = 0; p->fly_run = 0; p->lc_seen = 0; p->encrypted = 0;
    p->last_duid = -1;
}

P25_COLD int p25_rx_init(p25_rx_t *p, dmr_rx_t *fe, p25_voice_cb vcb, p25_call_cb ccb, void *ctx)
{
    uint8_t *z = (uint8_t *)p;
    unsigned i;
    for (i = 0; i < sizeof *p; i++) z[i] = 0;
    p->fe = fe; p->voice_cb = vcb; p->call_cb = ccb; p->ctx = ctx;
    p25_rx_restart(p);
    p->aux = dmr_rx_add_sync(fe, sync_sym, P25_SYNC_SYMS, SYNC_THR, on_sync, p);
    return p->aux;
}
