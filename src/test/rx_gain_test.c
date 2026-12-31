/* Weak-signal comparison of the YSF and P25 receivers and the DMR link control (YSF_SOFT, P25_RS, DMR_FEC): make rx_gain && ./rx_gain_old; ./rx_gain_new
 * Calls from our transmitters are frequency modulated, get white noise, a 12 kHz wide IF filter and a discriminator
 * (so with its clicks near the threshold). Both programs see the same noise. C/N is measured in the IF bandwidth.
 *   rx_gain_xxx [dmr|nxdn|ysf|m17|p25] [calls per step] [from dB] [to dB] [step dB] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../dmr_rx.h"
#include "../ysf_rx.h"
#include "../ysf_tx.h"
#include "../p25_rx.h"
#include "../p25_tx.h"
#include "../dmr_tx.h"
#include "../nxdn_rx.h"
#include "../nxdn_tx.h"
#include "../m17_rx.h"
#include "../m17_tx.h"

#define AMP   3000.0f
#define NT    97
static uint64_t rs;
static double uni(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return ((double)(rs >> 11) + 0.5) / 9007199254740992.0; }
static uint32_t vs = 1;
static int vbit(void) { vs = vs * 1103515245u + 12345u; return (int)(vs >> 16 & 1); }
static void gauss(double *a, double *b) { double r = sqrt(-2 * log(uni())), p = 2 * M_PI * uni(); *a = r * cos(p); *b = r * sin(p); }

/* ---- channel ---- */
static double taps[NT], hi[NT], hq[NT], ph, li, lq, sigma, dev;
static int hp;
static void chan_init(double cn_db, double dev_hz)
{
    double e = 0, sum = 0;
    int i;
    for (i = 0; i < NT; i++) {
        double x = i - (NT - 1) / 2.0, w = 0.42 - 0.5 * cos(2 * M_PI * i / (NT - 1)) + 0.08 * cos(4 * M_PI * i / (NT - 1));
        taps[i] = (x == 0 ? 2 * 6000.0 / 48000 : sin(2 * M_PI * 6000.0 / 48000 * x) / (M_PI * x)) * w; sum += taps[i];
    }
    for (i = 0; i < NT; i++) { taps[i] /= sum; e += taps[i] * taps[i]; hi[i] = hq[i] = 0; }
    sigma = sqrt(pow(10, -cn_db / 10) / e / 2);            /* per component, before the filter */
    dev = dev_hz; ph = 0; li = 1; lq = 0; hp = 0;
}
static void chan(int16_t *b, int n, int carrier)
{
    int i, k;
    for (i = 0; i < n; i++) {
        double a, q, si = 0, sq = 0, v;
        ph += 2 * M_PI * dev * b[i] / AMP / 48000; if (ph > M_PI) ph -= 2 * M_PI; if (ph < -M_PI) ph += 2 * M_PI;
        gauss(&a, &q);
        hi[hp] = carrier * cos(ph) + sigma * a; hq[hp] = carrier * sin(ph) + sigma * q;
        for (k = 0; k < NT; k++) { int j = hp - k; if (j < 0) j += NT; si += taps[k] * hi[j]; sq += taps[k] * hq[j]; }
        if (++hp == NT) hp = 0;
        v = atan2(sq * li - si * lq, si * li + sq * lq) * 48000 / (2 * M_PI) * AMP / dev;
        li = si; lq = sq;
        b[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

static dmr_rx_t fe;

/* ---- YSF V/D mode 2: 4 headers, 14 voice frames, 1 terminator ---- */
static int y_hdr, y_any, y_wrong, y_nv;
static void yv(void *c, const char d[49], int e) { (void)c; (void)d; (void)e; y_nv++; }
static void yvs(void *c, char d[49]) { int i; (void)c; for (i = 0; i < 49; i++) d[i] = (char)vbit(); }
static void yc(void *c, int k, const char *s, const char *d, int g)
{
    (void)c; (void)g; (void)d;
    if (!s) return;
    if (memcmp(s, "N0CALL    ", 10)) { y_wrong++; return; }
    if (k == 0) y_hdr = 1;
    y_any = 1;
}
static void ysf_step(double cn, int calls)
{
    static ysf_rx_t y; static ysf_tx_t t;
    long fich = 0, sent = 0, csd = 0, hdr = 0, any = 0, wrong = 0, nv = 0, nvs = 0;
    int c, i, k;
    for (c = 0; c < calls; c++) {
        int16_t b[24];
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)(c + 1); vs = (uint32_t)c + 1;
        chan_init(cn, 2700);
        dmr_rx_init(&fe, 0, 0, 0); ysf_rx_init(&y, &fe, yv, yc, 0); fe.dmr_off = 1;
        memset(&t, 0, sizeof t);
        memcpy(t.src, "N0CALL    ", 10); memcpy(t.dst, "**********", 10);
        t.n_hdr = 4; t.n_term = 1; t.amp = AMP; t.voice = yvs;
        y_hdr = y_any = y_wrong = y_nv = 0;
        ysf_tx_start(&t);
        for (i = 0; i < 48000 * 21 / 10 / 24; i++) {
            k = i >= 100 && !(t.phase == YSF_TX_DONE && !t.live);
            memset(b, 0, sizeof b);
            if (k) { ysf_tx_render(&t, b, 24); if (t.n_vframes >= 70 && !t.stop_req) ysf_tx_stop(&t); }
            chan(b, 24, 1);
            dmr_rx_process(&fe, b, 24); ysf_rx_block(&y); while (ysf_rx_service(&y)) ;
        }
        fich += y.n_fich_ok; sent += t.n_frames; csd += y.n_csd_ok; hdr += y_hdr; any += y_any; wrong += y_wrong; nv += y_nv; nvs += t.n_vframes;
    }
    printf("YSF %5.1f dB  FICH %5.1f %%  caller from the header %5.1f %%  caller in the call %5.1f %%  wrong caller %ld  voice frames played %5.1f %%\n",
           cn, 100.0 * fich / sent, 100.0 * hdr / calls, 100.0 * any / calls, wrong, 100.0 * nv / nvs);
}

/* ---- P25: HDU, 8 LDUs (4 with a Link Control) ---- */
static uint32_t p_src, p_dst; static int p_ok, p_bad;
static void pvs(void *c, char d[88]) { int i; (void)c; for (i = 0; i < 88; i++) d[i] = (char)vbit(); }
static void pc(void *c, int k, int lcf, uint32_t s, uint32_t d, int nac)
{
    (void)c; (void)nac;
    if (k == 0) { if (lcf == 0 && s == p_src && d == p_dst) p_ok++; else p_bad++; }
}
static void p25_step(double cn, int calls)
{
    static p25_rx_t p; static p25_tx_t t;
    long ok = 0, bad = 0, any = 0, ldu1 = 0, errs = 0, nim = 0;
    int c, i;
    for (c = 0; c < calls; c++) {
        int16_t b[24];
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)(c + 1); vs = (uint32_t)c + 1;
        chan_init(cn, 1800);
        dmr_rx_init(&fe, 0, 0, 0); p25_rx_init(&p, &fe, 0, pc, 0); fe.dmr_off = 1;
        memset(&t, 0, sizeof t);
        t.src = p_src = 1000000u + (uint32_t)(uni() * 8000000); t.dst = p_dst = 1u + (uint32_t)(uni() * 65000);
        t.nac = 0x293; t.n_pre = 240; t.n_term = 2; t.amp = AMP; t.voice = pvs;
        p_ok = p_bad = 0;
        p25_tx_start(&t);
        for (i = 0; i < 48000 * 18 / 10 / 24; i++) {
            memset(b, 0, sizeof b);
            if (i >= 100 && !(t.phase == P25_TX_DONE && !t.live)) {
                p25_tx_render(&t, b, 24);
                if (t.n_vframes >= 70 && !t.stop_req) p25_tx_stop(&t);
            }
            chan(b, 24, 1);
            dmr_rx_process(&fe, b, 24); p25_rx_block(&p); while (p25_rx_service(&p)) ;
        }
        ldu1 += 4; ok += p_ok; bad += p_bad; any += p_ok > 0; errs += p.n_imbe_errs; nim += p.n_imbe;
    }
    printf("P25 %5.1f dB  LC right %5.1f %%  caller in the call %5.1f %%  wrong LC %ld  (IMBE bits corrected per frame %.1f)\n",
           cn, 100.0 * ok / ldu1, 100.0 * any / calls, bad, nim ? (double)errs / nim : 0.0);
}

/* ---- DMR: a radio's call (one slot): 2 headers, about 2 s of voice, 2 terminators ---- */
static int d_hdr, d_emb, d_bad, d_term; static dmr_rx_t *d_rx; static uint32_t d_elc;
static void dvs(void *c, char d[49]) { int i; (void)c; for (i = 0; i < 49; i++) d[i] = (char)vbit(); }
static void dv(void *c, char fr[4][24], int b, int f) { (void)c; (void)fr; (void)b; (void)f; }
static void dl(void *c, int dt, int flco, int fid, uint32_t dst, uint32_t src)
{
    int e = d_rx->n_elc_ok != d_elc;
    (void)c; (void)fid; d_elc = d_rx->n_elc_ok;
    if (flco || src != p_src || dst != p_dst) { d_bad++; return; }
    if (e) d_emb++; else if (dt == 1) d_hdr++; else d_term++;
}
static void dmr_step(double cn, int calls)
{
    static dmr_rx_t r; static dmr_tx_t t;
    long hdr = 0, emb = 0, term = 0, bad = 0, start = 0, any = 0;
    int c, i;
    for (c = 0; c < calls; c++) {
        int16_t b[24];
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)(c + 1); vs = (uint32_t)c + 1;
        chan_init(cn, 1944);
        dmr_rx_init(&r, dv, 0, 0); r.lc_cb = dl; d_rx = &r; d_elc = 0;
        memset(&t, 0, sizeof t);
        t.src = p_src = 1000000u + (uint32_t)(uni() * 8000000); t.dst = p_dst = 1u + (uint32_t)(uni() * 65000);
        t.cc = 1; t.dup = 1; t.n_hdr = 2; t.n_term = 2; t.amp = AMP; t.voice = dvs;
        d_hdr = d_emb = d_bad = d_term = 0;
        dmr_tx_start(&t);
        for (i = 0; i < 48000 * 27 / 10 / 24; i++) {
            memset(b, 0, sizeof b);
            if (i >= 100 && !(t.phase == DMR_TX_DONE && !t.unit_live)) {
                dmr_tx_render(&t, b, 24);
                if (t.n_vframes >= 18 * 6 && !t.stop_req) dmr_tx_stop(&t);
            }
            chan(b, 24, 1);
            r.allow_decode = 1;
            dmr_rx_process(&r, b, 24);
        }
        hdr += d_hdr; emb += d_emb; term += d_term; bad += d_bad; start += d_hdr > 0; any += d_hdr + d_emb > 0;
    }
    printf("DMR %5.1f dB  header LC %5.1f %%  embedded LC %5.1f %%  terminator %5.1f %%  caller at the start %5.1f %%  in the call %5.1f %%  wrong LC %ld\n",
           cn, 50.0 * hdr / calls, 100.0 * emb / calls / 6, 50.0 * term / calls, 100.0 * start / calls, 100.0 * any / calls, bad);
}

/* ---- NXDN: 2 header frames, 20 voice frames (5 superframes), 2 terminators ---- */
static int n_hdr, n_any, n_bad;
static void nvv(void *c, char fr[4][24]) { (void)c; (void)fr; }
static void nc(void *c, int k, unsigned s, unsigned d, int g, int ran)
{
    (void)c; (void)ran;
    if (s != p_src || d != p_dst || !g) { n_bad++; return; }
    if (k == 0) n_hdr = 1;
    if (k < 2) n_any = 1;
}
static void nxdn_step(double cn, int calls)
{
    static nxdn_rx_t r; static nxdn_tx_t t;
    long sok = 0, sent = 0, hdr = 0, any = 0, bad = 0, nv = 0, nvs = 0;
    int c, i;
    for (c = 0; c < calls; c++) {
        int16_t b[24];
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)(c + 1); vs = (uint32_t)c + 1;
        chan_init(cn, 1050);
        nxdn_rx_init(&r, nvv, nc, 0);
        memset(&t, 0, sizeof t);
        t.src = p_src = 1u + (uint32_t)(uni() * 65000); t.dst = p_dst = 1u + (uint32_t)(uni() * 65000); t.grp = 1; t.ran = 1;
        t.n_pre = 48; t.n_hdr = 2; t.n_term = 2; t.amp = AMP; t.voice = dvs;
        n_hdr = n_any = n_bad = 0;
        nxdn_tx_start(&t);
        for (i = 0; i < 48000 * 22 / 10 / 24; i++) {
            memset(b, 0, sizeof b);
            if (i >= 100 && !(t.phase == NXDN_TX_DONE && !t.live)) { nxdn_tx_render(&t, b, 24); if (t.n_vframes >= 80 && !t.stop_req) nxdn_tx_stop(&t); }
            chan(b, 24, 1);
            nxdn_rx_process(&r, b, 24); while (nxdn_rx_service(&r)) ;
        }
        sok += r.n_sacch_ok; sent += t.n_frames; hdr += n_hdr; any += n_any; bad += n_bad; nv += r.n_vframes; nvs += t.n_vframes;
    }
    printf("NXDN %5.1f dB  SACCH %5.1f %%  caller from the header %5.1f %%  caller in the call %5.1f %%  wrong caller %ld  voice frames played %5.1f %%\n",
           cn, 100.0 * sok / sent, 100.0 * hdr / calls, 100.0 * any / calls, bad, 100.0 * nv / nvs);
}

/* ---- M17: LSF, 50 stream frames, EOT ---- */
static uint8_t mq[256][8]; static int mn, m_lsf, m_any, m_bad, m_nv, m_good;
static void mvs(void *c, uint8_t d[8]) { int i, k; (void)c; for (i = 0; i < 8; i++) for (d[i] = 0, k = 0; k < 8; k++) d[i] = (uint8_t)(d[i] << 1 | vbit()); memcpy(mq[mn++ & 255], d, 8); }
static void mv(void *c, const uint8_t d[8]) { int i; (void)c; m_nv++; for (i = mn > 12 ? mn - 12 : 0; i < mn; i++) if (!memcmp(d, mq[i & 255], 8)) { m_good++; break; } }
static void mc(void *c, int k, const char *s, const char *d, uint16_t type)
{
    (void)c; (void)type; (void)d;
    if (k > 1) return;
    if (strcmp(s, "N0CALL")) { m_bad++; return; }
    if (!k) m_lsf = 1;
    m_any = 1;
}
static void m17_step(double cn, int calls)
{
    static m17_rx_t r; static m17_tx_t t;
    long lsf = 0, any = 0, bad = 0, nv = 0, good = 0, nvs = 0;
    int c, i;
    for (c = 0; c < calls; c++) {
        int16_t b[24];
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)(c + 1); vs = (uint32_t)c + 1;
        chan_init(cn, 2400);
        dmr_rx_init(&fe, 0, 0, 0); m17_rx_init(&r, &fe, mv, mc, 0); fe.dmr_off = 1;
        memset(&t, 0, sizeof t);
        m17_call_encode("N0CALL", t.lsf.src); memset(t.lsf.dst, 0xFF, 6); t.lsf.type[1] = M17_TYPE_VOICE_3200;
        t.n_pre = 2; t.amp = AMP; t.voice = mvs;
        mn = m_lsf = m_any = m_bad = m_nv = m_good = 0;
        m17_tx_start(&t);
        for (i = 0; i < 48000 * 24 / 10 / 24; i++) {
            memset(b, 0, sizeof b);
            if (i >= 100 && !(t.phase == M17_TX_DONE && !t.live)) { m17_tx_render(&t, b, 24); if (mn >= 98 && !t.stop_req) m17_tx_stop(&t); }
            chan(b, 24, 1);
            dmr_rx_process(&fe, b, 24); m17_rx_block(&r); while (m17_rx_service(&r)) ;
        }
        lsf += m_lsf; any += m_any; bad += m_bad; nv += m_nv; good += m_good; nvs += mn;
    }
    printf("M17 %5.1f dB  caller from the LSF %5.1f %%  caller in the call %5.1f %%  wrong caller %ld  voice frames played %5.1f %%, without an error %5.1f %%\n",
           cn, 100.0 * lsf / calls, 100.0 * any / calls, bad, 100.0 * nv / nvs, 100.0 * good / nvs);
}

int main(int argc, char **argv)
{
    const char *m = argc > 1 ? argv[1] : "all";
    int calls = argc > 2 ? atoi(argv[2]) : 100;
    double a = argc > 3 ? atof(argv[3]) : 2, z = argc > 4 ? atof(argv[4]) : 12, st = argc > 5 ? atof(argv[5]) : 1, x;
    printf("YSF_SOFT %d, P25_RS %d, DMR_FEC %d, %d calls per step\n", YSF_SOFT, P25_RS, DMR_FEC, calls);
    if (!strcmp(m, "dmr") || !strcmp(m, "all")) for (x = a; x <= z + 1e-9; x += st) dmr_step(x, calls);
    if (!strcmp(m, "nxdn") || !strcmp(m, "all")) for (x = a; x <= z + 1e-9; x += st) nxdn_step(x, calls);
    if (!strcmp(m, "ysf") || !strcmp(m, "all")) for (x = a; x <= z + 1e-9; x += st) ysf_step(x, calls);
    if (!strcmp(m, "m17") || !strcmp(m, "all")) for (x = a; x <= z + 1e-9; x += st) m17_step(x, calls);
    if (!strcmp(m, "p25") || !strcmp(m, "all")) for (x = a; x <= z + 1e-9; x += st) p25_step(x, calls);
    return 0;
}
