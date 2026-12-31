/* What soft decisions would add to the voice of each mode: make voice_gain_test && ./voice_gain_test [mode] [calls] [from] [to] [step]
 * Same weak FM channel as rx_gain_test.c. The receivers run as they are; from their symbols this test decodes the
 * protected voice bits three ways: hard (as now), Chase (the 4 least reliable bits of a word tried both ways, each
 * decoded hard, nearest word wins) and ML (every code word: the limit). Shown: voice frames with a wrong protected bit. */
#define main rx_gain_main
#include "rx_gain_test.c"
#undef main
#include "../p25_rx.c"
#include "../golay24.h"

static const signed char rW[36] = {0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2};
static const signed char rX[36] = {23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4};
static const signed char rY[36] = {0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3};
static const signed char rZ[36] = {5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0};
static const uint8_t yw[20] = {0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F, 0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8};

/* soft bits: > 0 = a one, size = how sure, limited (a click is loud, not sure) */
static void soft2(float v, float *hi, float *lo)
{
    float a = v < 0 ? -v : v, s = a > 2 ? 2 * a - 2 : a, l = a - 2;
    if (s > 2) s = 2;
    if (l > 2) l = 2;
    *hi = v < 0 ? s : -s; *lo = l;
}
static uint32_t cw23[4096], cw15[2048];
static uint32_t gdec(uint32_t w) { uint32_t c; golay24_init(); { int e = 0; c = golay24_data(w << 1, &e); } return cw23[c]; }
static uint32_t hdec(uint32_t w) { char in[15], out[15]; uint32_t c = 0; int j; for (j = 0; j < 15; j++) in[j] = (char)(w >> j & 1); imbe_hamming1511(in, out); for (j = 0; j < 15; j++) c |= (uint32_t)out[j] << j; return c; }
static void tables(void)
{
    uint32_t v, r; int i;
    for (v = 0; v < 4096; v++) { r = v << 11; for (i = 22; i >= 11; i--) if (r >> i & 1) r ^= 0xC75u << (i - 11); cw23[v] = v << 11 | r; }
    for (v = 0; v < 2048; v++) for (r = 0; r < 16; r++) if (hdec(v << 4 | r) == (v << 4 | r)) cw15[v] = v << 4 | r;
}
/* w[j] = soft bit j; n = 23, 24 (with the parity bit 0) or 15; how 0 hard, 1 Chase, 2 ML. Returns the code word without the parity bit */
static uint32_t word(const float *w, int n, int how)
{
    int off = n == 24, m = n == 15 ? 15 : 23, j, k, low[4];
    uint32_t h = 0, best = 0, t; float bc = 1e30f;
    for (j = 0; j < m; j++) if (w[j + off] > 0) h |= 1u << j;
    if (!how) return m == 15 ? hdec(h) : gdec(h);
    for (k = 0; k < 4; k++) { low[k] = -1; for (j = 0; j < m; j++) { int q, u = 0; for (q = 0; q < k; q++) u |= low[q] == j; if (!u && (low[k] < 0 || fabsf(w[j + off]) < fabsf(w[low[k] + off]))) low[k] = j; } }
    for (t = 0; t < (how == 1 ? 16u : m == 15 ? 2048u : 4096u); t++) {
        uint32_t c, x; float cost = 0;
        if (how == 1) { x = h; for (k = 0; k < 4; k++) if (t >> k & 1) x ^= 1u << low[k]; c = m == 15 ? hdec(x) : gdec(x); }
        else c = m == 15 ? cw15[t] : cw23[t];
        for (x = c ^ h; x; x &= x - 1) cost += fabsf(w[__builtin_ctz(x) + off]);
        if (off && (__builtin_popcount(c) & 1) != (w[0] > 0)) cost += fabsf(w[0]);
        if (cost < bc) { bc = cost; best = c; }
    }
    return best;
}

/* decoded protected data of a frame, and the raw one's for the comparison */
typedef struct { uint32_t w[8]; int n; } prot_t;
static prot_t q[4096]; static int nq;
static long nf, wrong[3], hbits, tot;
static void whiten(float *s, int n, unsigned *pn) { int j; for (j = n - 1; j >= 0; j--) { *pn = (173u * *pn + 13849u) & 0xFFFF; if (*pn >> 15) s[j] = -s[j]; } }
static void ambe_words(const float fr[4][24], int how, prot_t *o)
{
    float a[24]; uint32_t c; unsigned pn; int j;
    c = word(fr[0], 24, how); o->w[0] = c >> 11; pn = 16 * o->w[0] & 0xFFFF;
    for (j = 0; j < 23; j++) a[j] = fr[1][j];
    whiten(a, 23, &pn);
    o->w[1] = word(a, 23, how) >> 11; o->n = 2;
}
static void imbe_words(const float fr[8][23], int how, prot_t *o)
{
    float a[23]; uint32_t c; unsigned pn; int j, i;
    c = word(fr[0], 23, how); o->w[0] = c >> 11; pn = 16 * o->w[0] & 0xFFFF;
    for (i = 1; i < 7; i++) { int n = i < 4 ? 23 : 15; for (j = 0; j < n; j++) a[j] = fr[i][j]; whiten(a, n, &pn); o->w[i] = word(a, n, how) >> (n == 23 ? 11 : 4); }
    o->n = 7;
}
static int dist(const prot_t *a, const prot_t *b) { int i, d = 0; for (i = 0; i < a->n; i++) d += __builtin_popcount(a->w[i] ^ b->w[i]); return d; }
/* o[0..2]: the three decodes of one received frame; the sent frame it belongs to = the nearest one to any of them */
static void score(const prot_t o[3])
{
    int i, k, bd = 1 << 30, bi = 0;
    for (i = nq > 60 ? nq - 60 : 0; i < nq; i++) for (k = 0; k < 3; k++) { int d = dist(&o[k], &q[i]); if (d < bd) { bd = d; bi = i; } }
    nf++;
    for (k = 0; k < 3; k++) wrong[k] += dist(&o[k], &q[bi]) != 0;
}
static void amb_fr(const char b[72], float fr[4][24]) { int i; memset(fr, 0, 96 * sizeof(float)); for (i = 0; i < 36; i++) { fr[(int)rW[i]][(int)rX[i]] = b[2 * i] ? 1 : -1; fr[(int)rY[i]][(int)rZ[i]] = b[2 * i + 1] ? 1 : -1; } }
static void amb_src(void *c, char d[49]) { char b[72]; float fr[4][24]; dvs(c, d); dmr_ambe72_bits(d, b); amb_fr(b, fr); ambe_words(fr, 0, &q[nq++]); }
static void amb_score(const float fr[4][24]) { prot_t o[3]; int k; for (k = 0; k < 3; k++) ambe_words(fr, k, &o[k]); score(o); }

/* DMR: the burst's symbols read again at the time the receiver found */
static dmr_rx_t *vr; static float dsy[108];
static void d_ev(void *c, int kind, uint32_t t, float x, float g, float e)
{
    int j; float o = 0;
    (void)c; (void)x; (void)e;
    if (kind != DMR_EV_VOICE_BURST) return;
    for (j = 0; j < 108; j++) dsy[j] = DMR_YAT(vr, t + (uint32_t)(j < 54 ? -(77 - j) * 10 : (j - 53) * 10)) / g;
    { int k; float lo = 0; for (j = 0; j < 108; j++) lo += dsy[j] / 108; o = lo; for (k = 0; k < 5; k++) { float s = 0; for (j = 0; j < 108; j++) s += dsy[j] - o - (float)level_of(slice(dsy[j] - o)); o += s / 108; } }
    for (j = 0; j < 108; j++) dsy[j] -= o;
}
static void d_v(void *c, char f0[4][24], int b, int f)
{
    float fr[4][24]; int i; (void)c; (void)b; (void)f0; memset(fr, 0, sizeof fr);
    for (i = 0; i < 36; i++) soft2(dsy[f * 36 + i], &fr[(int)rW[i]][(int)rX[i]], &fr[(int)rY[i]][(int)rZ[i]]);
    amb_score(fr);
}
/* NXDN: the receiver's own soft bits */
static nxdn_rx_t nx; static int nxk; static uint32_t nxf;
static void n_v(void *c, char f0[4][24])
{
    float fr[4][24]; int i, ofs; (void)c; (void)f0;
    if (nx.ready_ts != nxf) { nxf = nx.ready_ts; nxk = 0; }
    ofs = (nx.option == 1 ? NXDN_OFS_FACCH2 : NXDN_OFS_FACCH1) + 72 * nxk++;
    memset(fr, 0, sizeof fr);
    for (i = 0; i < 36; i++) { fr[(int)rW[i]][(int)rX[i]] = (nx.soft[ofs + 2 * i] - 7) / 3.5f; fr[(int)rY[i]][(int)rZ[i]] = (nx.soft[ofs + 2 * i + 1] - 7) / 3.5f; }
    amb_score(fr);
}
/* YSF DN: 27 bits sent three times: majority (now) against the sum of the soft bits (shown as Chase and ML alike) */
static ysf_rx_t yr; static int yk; static uint32_t yf;
static void y_src(void *c, char d[49]) { int i; dvs(c, d); q[nq].n = 1; q[nq].w[0] = 0; for (i = 0; i < 27; i++) q[nq].w[0] |= (uint32_t)d[i] << i; nq++; }
static void y_v(void *c, const char d[49], int e)
{
    prot_t o[3]; int i, k, n; float g = yr.g, ce = yr.c; static float x[460]; (void)c; (void)e;
    if (yr.ready_ts != yf || yk == 5) {
        yf = yr.ready_ts; yk = 0;
        for (k = 0; k < 3; k++) { float sy = 0, ss = 0, s1 = 0, y1 = 0, den; for (i = 0; i < 460; i++) { float s = (float)level_of(slice((yr.sv[i] - ce) / g)); sy += s * yr.sv[i]; ss += s * s; s1 += s; y1 += yr.sv[i]; } den = 460 * ss - s1 * s1; g = (460 * sy - s1 * y1) / den; ce = (y1 - g * s1) / 460; }
        for (i = 0; i < 460; i++) x[i] = (yr.sv[i] - ce) / g;
    }
    memset(o, 0, sizeof o); o[0].n = o[1].n = o[2].n = 1;
    for (i = 0; i < 27; i++) {
        float s = 0;
        for (k = 0; k < 3; k++) { float b[2]; int p = 3 * i + k; n = 240 + yk * 144 + 40 + 4 * (p % 26) + p / 26; soft2(x[n / 2 - 20], &b[0], &b[1]); s += (yw[p >> 3] >> (7 - (p & 7)) & 1) ? -b[n & 1] : b[n & 1]; }
        o[0].w[0] |= (uint32_t)d[i] << i; o[1].w[0] |= (uint32_t)(s > 0) << i;
    }
    o[2] = o[1]; yk++;
    score(o);
}
/* P25: symbols read again on the receiver's grid */
static p25_rx_t pr;
static void p_src2(void *c, char d[88])
{
    int i, k = 0, j; (void)c;
    for (i = 0; i < 88; i++) d[i] = (char)vbit();
    q[nq].n = 7;
    for (i = 0; i < 7; i++) { int n = i < 4 ? 12 : 11; q[nq].w[i] = 0; for (j = 0; j < n; j++) q[nq].w[i] = q[nq].w[i] << 1 | (uint32_t)d[k++]; }
    nq++;
}
static void p_v(void *c, const char d[88], int e)
{
    float fr[8][23]; prot_t o[3]; int t, k = pr.next_imbe - 1; (void)c; (void)d; (void)e;
    memset(fr, 0, sizeof fr);
    for (t = 0; t < 144; t++) {
        int b = imbe_base[k] + t; float s[2];
        soft2((DMR_YAT(&fe, pr.ts + (uint32_t)(d_sym(b) + 1) * 10) - pr.c) / pr.g, &s[0], &s[1]);
        fr[imbe_row[t]][imbe_col[t]] = s[b & 1];
    }
    for (k = 0; k < 3; k++) imbe_words(fr, k, &o[k]);
    score(o);
}

static void step(const char *m, double cn, int calls)
{
    static dmr_tx_t dt; static nxdn_tx_t nt; static ysf_tx_t yt; static p25_tx_t pt;
    int c, i; long sent = 0;
    nf = 0; wrong[0] = wrong[1] = wrong[2] = 0;
    for (c = 0; c < calls; c++) {
        int16_t b[24];
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)(c + 1); vs = (uint32_t)c + 1; nq = 0;
        chan_init(cn, *m == 'd' ? 1944 : *m == 'n' ? 1050 : *m == 'y' ? 2700 : 1800);
        dmr_rx_init(&fe, *m == 'd' ? d_v : 0, *m == 'd' ? d_ev : 0, 0); vr = &fe; nxf = yf = 1; yk = 0;
        if (*m == 'd') { memset(&dt, 0, sizeof dt); dt.src = 1234567; dt.dst = 9; dt.cc = 1; dt.dup = 1; dt.n_hdr = 2; dt.n_term = 2; dt.amp = AMP; dt.voice = amb_src; dmr_tx_start(&dt); }
        if (*m == 'n') { memset(&nt, 0, sizeof nt); nxdn_rx_init(&nx, n_v, 0, 0); nt.src = 1; nt.dst = 10; nt.grp = 1; nt.ran = 1; nt.n_pre = 48; nt.n_hdr = 4; nt.n_term = 2; nt.amp = AMP; nt.voice = amb_src; nxdn_tx_start(&nt); }
        if (*m == 'y') { memset(&yt, 0, sizeof yt); ysf_rx_init(&yr, &fe, y_v, 0, 0); fe.dmr_off = 1; memset(yt.src, 'A', 10); memset(yt.dst, '*', 10); yt.n_hdr = 4; yt.n_term = 1; yt.amp = AMP; yt.voice = y_src; ysf_tx_start(&yt); }
        if (*m == 'p') { memset(&pt, 0, sizeof pt); p25_rx_init(&pr, &fe, p_v, 0, 0); fe.dmr_off = 1; pt.src = 1; pt.dst = 10; pt.nac = 0x293; pt.n_pre = 240; pt.n_term = 2; pt.amp = AMP; pt.voice = p_src2; p25_tx_start(&pt); }
        for (i = 0; i < 48000 * 25 / 10 / 24; i++) {
            memset(b, 0, sizeof b);
            if (i >= 100) {
                if (*m == 'd') { if (dt.phase != DMR_TX_DONE || dt.unit_live) dmr_tx_render(&dt, b, 24); if (nq >= 90 && !dt.stop_req) dmr_tx_stop(&dt); }
                if (*m == 'n') { if (nt.phase != NXDN_TX_DONE || nt.live) nxdn_tx_render(&nt, b, 24); if (nq >= 80 && !nt.stop_req) nxdn_tx_stop(&nt); }
                if (*m == 'y') { if (yt.phase != YSF_TX_DONE || yt.live) ysf_tx_render(&yt, b, 24); if (nq >= 80 && !yt.stop_req) ysf_tx_stop(&yt); }
                if (*m == 'p') { if (pt.phase != P25_TX_DONE || pt.live) p25_tx_render(&pt, b, 24); if (nq >= 80 && !pt.stop_req) p25_tx_stop(&pt); }
            }
            chan(b, 24, 1);
            if (*m == 'n') { nxdn_rx_process(&nx, b, 24); while (nxdn_rx_service(&nx)) ; continue; }
            fe.allow_decode = 1; dmr_rx_process(&fe, b, 24);
            if (*m == 'y') { ysf_rx_block(&yr); while (ysf_rx_service(&yr)) ; }
            if (*m == 'p') { p25_rx_block(&pr); while (p25_rx_service(&pr)) ; }
        }
        sent += nq;
    }
    if (nf) printf("%-4s %5.1f dB  frames received %5.1f %%, of these damaged: hard %5.1f %%  Chase %5.1f %%  ML %5.1f %%\n",
           m, cn, 100.0 * nf / sent, 100.0 * wrong[0] / nf, 100.0 * wrong[1] / nf, 100.0 * wrong[2] / nf);
}
int main(int argc, char **argv)
{
    static const char *mm[4] = { "dmr", "nxdn", "ysf", "p25" };
    int k, calls = argc > 2 ? atoi(argv[2]) : 30; double a = argc > 3 ? atof(argv[3]) : 3, z = argc > 4 ? atof(argv[4]) : 12, st = argc > 5 ? atof(argv[5]) : 1, x;
    tables();
    for (k = 0; k < 4; k++) if (argc < 2 || !strcmp(argv[1], "all") || !strcmp(argv[1], mm[k])) for (x = a; x <= z + 1e-9; x += st) step(mm[k], x, calls);
    return 0;
}
