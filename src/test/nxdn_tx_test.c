/* Host test for nxdn_tx / nxdn_rx: an NXDN48 call rendered to 48 kHz baseband, pair-summed to
 * received by nxdn_rx (own 12 kHz front end): header/terminator IDs, voice bits
 * compared with what was sent (after the FEC, xombe).
 *   nxdn_tx_test [-n noise_rms] [-i] [frames.bin [baseband.wav]]
 *   frames.bin: kind byte + 48-byte frames for the MMDVMHost checker; -i inverts the baseband */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "../dmr_rx.h"
#include "../nxdn_rx.h"
#include "../nxdn_tx.h"
#include "ambe_xo.h"

#define NV 400                                   /* voice frames sent (100 NXDN frames, 8 s) */
static char sent[NV + 64][49];
static int ns, nr, nmatch, first_ok = -1, ecc_total;
static uint32_t seed = 12345;
static int rnd(void) { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) & 1); }

static void vsrc(void *c, char d[49])
{
    (void)c;
    for (int i = 0; i < 49; i++) d[i] = (char)rnd();
    memcpy(sent[ns < NV + 63 ? ns : NV + 63], d, 49); ns++;
}
static void vcb(void *c, char fr[4][24])
{
    char d[49];
    int e;
    (void)c;
    e = ambe_xo_bits(fr, d);
    ecc_total += e;
    if (nr < ns && !memcmp(d, sent[nr], 49)) { nmatch++; if (first_ok < 0) first_ok = nr; }
    nr++;
}
static int ncall[3]; static unsigned got_src, got_dst; static int got_grp = -1, got_ran = -1;
static void ccb(void *c, int k, unsigned s, unsigned d, int g, int ran)
{
    (void)c;
    if (k >= 0 && k < 3) ncall[k]++;
    got_src = s; got_dst = d; got_grp = g; got_ran = ran;
}
static void wav_hdr(FILE *f, unsigned n)
{
    unsigned v; unsigned short s;
    fwrite("RIFF", 1, 4, f); v = 36 + n * 2; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); fwrite(&s, 2, 1, f);
    v = 48000; fwrite(&v, 4, 1, f); v = 96000; fwrite(&v, 4, 1, f); s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); v = n * 2; fwrite(&v, 4, 1, f);
}

static double noise_rms; static int invert;
static uint32_t nseed = 777;
static double gauss(void)
{
    double u1, u2;
    nseed = nseed * 1664525u + 1013904223u; u1 = ((nseed >> 8) + 1.0) / 16777217.0;
    nseed = nseed * 1664525u + 1013904223u; u2 = (nseed >> 8) / 16777216.0;
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

static nxdn_rx_t nx;
static void rx_block(int16_t *b48)
{
    for (int i = 0; i < 24; i++) {
        double v = b48[i] * (invert ? -1.0 : 1.0) + noise_rms * gauss();
        b48[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    nxdn_rx_process(&nx, b48, 24); while (nxdn_rx_service(&nx));
}

int main(int argc, char **argv)
{
    static nxdn_tx_t tx;
    static int16_t all[48000 * 30];
    unsigned na = 0;
    int16_t b[24];
    int blocks = 0, stopped = 0, fails = 0, ai = 1;
    FILE *ff;
    while (ai < argc && argv[ai][0] == '-') {
        if (!strcmp(argv[ai], "-n") && ai + 1 < argc) { noise_rms = atof(argv[ai + 1]); ai += 2; }
        else if (!strcmp(argv[ai], "-i")) { invert = 1; ai++; }
        else if (!strcmp(argv[ai], "-z") && ai + 1 < argc) {
            /* noise only: no call may be reported, no voice frame may reach the vocoder */
            double secs = atof(argv[ai + 1]);
            if (noise_rms == 0) noise_rms = 3000;
            nxdn_rx_init(&nx, vcb, ccb, 0);
            for (long k = 0; k < (long)(secs * 2000); k++) { memset(b, 0, sizeof b); rx_block(b); }
            printf("noise %.0f s: syncs %u lich ok %u sacch ok %u facch ok %u calls %d/%d/%d voice frames %u\n", secs,
                   nx.n_sync, nx.n_lich_ok, nx.n_sacch_ok, nx.n_facch_ok, ncall[0], ncall[1], ncall[2], nx.n_vframes);
            printf(nx.n_vframes || ncall[0] || ncall[1] ? "FAILED\n" : "PASS\n");
            return nx.n_vframes != 0;
        }
        else { fprintf(stderr, "usage: nxdn_tx_test [-n noise] [-i] [frames.bin [baseband.wav]]\n"); return 2; }
    }
    ff = argc > ai ? fopen(argv[ai], "wb") : 0;

    if (ff) {
        static nxdn_tx_t t2; uint8_t fr[48]; int k, n = 0;
        memset(&t2, 0, sizeof t2);
        t2.src = 12345; t2.dst = 202; t2.grp = 1; t2.ran = 1; t2.n_hdr = 2; t2.n_term = 1; t2.voice = vsrc;
        nxdn_tx_start(&t2);
        while ((k = nxdn_tx_next_frame(&t2, fr)) != NXDN_TX_DONE) {
            fputc(k, ff); fwrite(fr, 1, 48, ff);
            if (++n == 10) nxdn_tx_stop(&t2);
        }
        fclose(ff);
        ns = 0; seed = 12345;
    }

    memset(&tx, 0, sizeof tx);
    tx.src = 12345; tx.dst = 202; tx.grp = 1; tx.ran = 1;
    tx.n_pre = 48; tx.n_hdr = 3; tx.n_term = 2; tx.amp = 8000.0f; tx.voice = vsrc;
    nxdn_rx_init(&nx, vcb, ccb, 0);
    for (int i = 0; i < 400; i++) { memset(b, 0, sizeof b); rx_block(b); }
    nxdn_tx_start(&tx);
    for (;;) {
        if (!stopped && ns >= NV) { nxdn_tx_stop(&tx); stopped = 1; }
        nxdn_tx_render(&tx, b, 24);
        if (na + 24 <= sizeof all / 2) { memcpy(all + na, b, sizeof b); na += 24; }
        rx_block(b);
        blocks++;
        if (tx.phase == NXDN_TX_DONE && !tx.live) break;
        if (blocks > 48000 * 30 / 24) { printf("FAIL: never finished\n"); return 1; }
    }
    for (int i = 0; i < 600; i++) {
        nxdn_tx_render(&tx, b, 24);
        if (na + 24 <= sizeof all / 2) { memcpy(all + na, b, sizeof b); na += 24; }
        rx_block(b);
    }
    printf("tx: frames %u voice frames %u (%.2f s)\n", tx.n_frames, tx.n_vframes, blocks * 24 / 48000.0);
    printf("rx: syncs %u fly %u lich ok %u bad %u sacch ok %u bad %u facch ok %u bad %u hdr %u late %u term %u vframes %u\n",
           nx.n_sync, nx.n_fly, nx.n_lich_ok, nx.n_lich_bad, nx.n_sacch_ok, nx.n_sacch_bad, nx.n_facch_ok, nx.n_facch_bad,
           nx.n_hdr, nx.n_late, nx.n_term, nx.n_vframes);
    printf("calls: hdr %d late %d term %d src %u dst %u grp %d ran %d\n", ncall[0], ncall[1], ncall[2], got_src, got_dst, got_grp, got_ran);
    printf("voice: %d of %d sent frames received exact (rx %d, first match at %d, ecc corrections %d)\n",
           nmatch, ns, nr, first_ok, ecc_total);
    if (noise_rms == 0) {
        if (nx.n_hdr != 3) { printf("FAIL: headers\n"); fails++; }
        if (nx.n_term != 2) { printf("FAIL: terminators\n"); fails++; }
        if (nx.n_lich_bad > 2 || nx.n_sacch_bad || nx.n_facch_bad) { printf("FAIL: LICH/SACCH/FACCH errors\n"); fails++; }
        if (nmatch != ns || nr != ns) { printf("FAIL: voice\n"); fails++; }
    }
    if (got_src != 12345 || got_dst != 202 || got_grp != 1 || got_ran != 1) { printf("FAIL: call info\n"); fails++; }
    if (argc > ai + 1) { FILE *w = fopen(argv[ai + 1], "wb"); wav_hdr(w, na); fwrite(all, 2, na, w); fclose(w); }
    printf(fails ? "FAILED\n" : "PASS\n");
    return fails != 0;
}
