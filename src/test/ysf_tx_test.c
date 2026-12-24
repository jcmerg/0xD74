/* Host test for ysf_tx: a V/D mode 2 call rendered to 48 kHz baseband and received by
 * dmr_rx + ysf_rx: header/terminator callsigns, FICH counts, voice bits compared with what was sent.
 *   ysf_tx_test [frames.bin [baseband.wav]]   (frames.bin: 120-byte frames for the MMDVMHost checker) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../dmr_rx.h"
#include "../ysf_rx.h"
#include "../ysf_tx.h"

#define NV 500                                   /* voice frames sent (100 YSF frames) */
static char sent[NV + 64][49];
static int ns, nr, nmatch, first_ok = -1;
static uint32_t seed = 12345;
static int rnd(void) { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) & 1); }

static void vsrc(void *c, char d[49])
{
    (void)c;
    for (int i = 0; i < 49; i++) d[i] = (char)rnd();
    memcpy(sent[ns < NV + 63 ? ns : NV + 63], d, 49); ns++;
}
static void vcb(void *c, const char d[49], int e)
{
    (void)c; (void)e;
    if (nr < ns && !memcmp(d, sent[nr], 49)) { nmatch++; if (first_ok < 0) first_ok = nr; }
    nr++;
}
static int ncall[3]; static char got_src[11], got_dst[11];
static void ccb(void *c, int k, const char *s, const char *d, int g)
{
    (void)c; (void)g;
    if (k >= 0 && k < 3) ncall[k]++;
    if (s) { memcpy(got_src, s, 10); got_src[10] = 0; }
    if (d) { memcpy(got_dst, d, 10); got_dst[10] = 0; }
}
static void wav_hdr(FILE *f, unsigned n)
{
    unsigned v; unsigned short s;
    fwrite("RIFF", 1, 4, f); v = 36 + n * 2; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); fwrite(&s, 2, 1, f);
    v = 48000; fwrite(&v, 4, 1, f); v = 96000; fwrite(&v, 4, 1, f); s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); v = n * 2; fwrite(&v, 4, 1, f);
}

/* VW (voice FR mode): random IMBE frames through the modulator and ysf_rx; the FICH order of a Yaesu radio (FN 0 / FT 1
   with 2 voice frames, FN 1 / FT 1, then FN 0 / FT 0) and the radio ID in the first frame's data block; the frames
   built whole (out != 0) equal the ones filled block by block while sending */
static char vsent[NV + 64][88];
static int vns, vnr, vmatch, vseq[8], vnf;
static void isrc(void *c, char d[88])
{
    (void)c;
    for (int i = 0; i < 88; i++) d[i] = (char)rnd();
    memcpy(vsent[vns < NV + 63 ? vns : NV + 63], d, 88); vns++;
}
static void icb(void *c, const char d[88], int e)
{
    (void)c;
    if (vnr < vns && !e && !memcmp(d, vsent[vnr], 88)) vmatch++;
    vnr++;
}
static void vw_setup(ysf_tx_t *t)
{
    memset(t, 0, sizeof *t);
    memcpy(t->src, "N0CALL    ", 10); memcpy(t->dst, "**********", 10); memcpy(t->rid, "AbC12", 5);
    t->n_hdr = 4; t->n_term = 1; t->amp = 8000.0f; t->vw = 1; t->dgid = 35; t->imbe = isrc;
}
static int test_vw(void)
{
    static dmr_rx_t fe; static ysf_rx_t ys; static ysf_tx_t tx, t2;
    static uint8_t fr[(NV + 64) / 5 + 8][120];
    int16_t b[24];
    int fails = 0, stopped = 0, n = 0, seen = 0, k, bad = 0, i;
    uint32_t last = 0;
    seed = 777; vw_setup(&tx);
    memset(got_src, 0, sizeof got_src);
    dmr_rx_init(&fe, 0, 0, 0); ysf_rx_init(&ys, &fe, vcb, ccb, 0); ys.imbe_cb = icb;
    for (i = 0; i < 400; i++) { memset(b, 0, sizeof b); dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); while (ysf_rx_service(&ys)); }
    ysf_tx_start(&tx);
    for (i = 0; i < 48000 * 30 / 24 && !(tx.phase == YSF_TX_DONE && !tx.live); i++) {
        int s0 = tx.slot, f0 = (int)tx.n_frames;
        if (!stopped && vns >= NV) { ysf_tx_stop(&tx); stopped = 1; }
        ysf_tx_render(&tx, b, 24);
        if ((int)tx.n_frames == f0 && tx.slot > s0 + 1) bad++;          /* at most one IMBE block per call */
        if (tx.slot >= 5 && (int)tx.n_frames != seen && n < (int)(sizeof fr / 120)) { seen = (int)tx.n_frames; memcpy(fr[n++], tx.frame, 120); }
        dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); while (ysf_rx_service(&ys));
        if (ys.n_fich_ok != last) { last = ys.n_fich_ok; if (ys.fi == 1 && vnf < 8) vseq[vnf++] = ys.dt * 100 + ys.fn * 10 + ys.ft; }
    }
    for (i = 0; i < 600; i++) { memset(b, 0, sizeof b); ysf_tx_render(&tx, b, 24); dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); while (ysf_rx_service(&ys)); }
    printf("VW: %d frames, %d voice sent, %d received, %d bit-exact; hdr %u term %u vw %u fich bad %u; src '%s' DT/FN/FT",
           n, vns, vnr, vmatch, ys.n_hdr, ys.n_term, ys.n_vw, ys.n_fich_bad, got_src);
    for (i = 0; i < vnf && i < 5; i++) printf(" %d", vseq[i]);
    printf("\n");
    if (vnr != vns || vmatch != vns || vns < NV) { printf("FAIL: VW voice\n"); fails++; }
    if (ys.n_hdr != 4 || ys.n_term != 1 || ys.n_fich_bad || strcmp(got_src, "N0CALL    ") || ys.dgid != 35) { printf("FAIL: VW header\n"); fails++; }
    if (vnf < 4 || vseq[0] != 301 || vseq[1] != 311 || vseq[2] != 300 || vseq[3] != 300) { printf("FAIL: VW FICH order\n"); fails++; }
    if (bad) { printf("FAIL: %d calls filled more than one voice block\n", bad); fails++; }
    /* the same call built whole */
    seed = 777; vns = 0; vw_setup(&t2); ysf_tx_start(&t2);
    for (k = 0; k < n; k++) {
        uint8_t o[120];
        if (k == n - 1) ysf_tx_stop(&t2);
        ysf_tx_next_frame(&t2, o);
        if (memcmp(o, fr[k], 120)) { printf("FAIL: VW frame %d differs\n", k); fails++; break; }
    }
    {   FILE *f = getenv("VW_FRAMES") ? fopen(getenv("VW_FRAMES"), "wb") : 0;      /* for a check by another decoder */
        if (f) { fwrite(fr, 120, (size_t)n, f); fclose(f); }
    }
    return fails;
}

int main(int argc, char **argv)
{
    static dmr_rx_t fe; static ysf_rx_t ys; static ysf_tx_t tx;
    static int16_t all[48000 * 30];
    unsigned na = 0;
    int16_t b[24];
    int blocks = 0, stopped = 0, fails = 0;
    FILE *ff = argc > 1 ? fopen(argv[1], "wb") : 0;

    /* frames for the MMDVMHost checker: one pass of the frame builder with its own voice source */
    if (ff) {
        static ysf_tx_t t2; uint8_t fr[120]; int k, n = 0;
        memset(&t2, 0, sizeof t2);
        memcpy(t2.src, "N0CALL    ", 10); memcpy(t2.dst, "**********", 10); t2.dgid = 0;
        t2.n_hdr = 2; t2.n_term = 1; t2.voice = vsrc;
        ysf_tx_start(&t2);
        while ((k = ysf_tx_next_frame(&t2, fr)) != YSF_TX_DONE) {
            fputc(k, ff); fwrite(fr, 1, 120, ff);
            if (++n == 16) ysf_tx_stop(&t2);
        }
        fclose(ff);
        ns = 0; seed = 12345;
    }

    memset(&tx, 0, sizeof tx);
    memcpy(tx.src, "N0CALL    ", 10); memcpy(tx.dst, "**********", 10); tx.dgid = 0;
    tx.n_hdr = 3; tx.n_term = 2; tx.amp = 8000.0f; tx.voice = vsrc;
    dmr_rx_init(&fe, 0, 0, 0); ysf_rx_init(&ys, &fe, vcb, ccb, 0);
    /* 200 ms of silence, the call, 300 ms of silence */
    for (int i = 0; i < 400; i++) { memset(b, 0, sizeof b); dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); while (ysf_rx_service(&ys)); }
    ysf_tx_start(&tx);
    for (;;) {
        if (!stopped && ns >= NV) { ysf_tx_stop(&tx); stopped = 1; }
        ysf_tx_render(&tx, b, 24);
        if (na + 24 <= sizeof all / 2) { memcpy(all + na, b, sizeof b); na += 24; }
        dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); while (ysf_rx_service(&ys));
        blocks++;
        if (tx.phase == YSF_TX_DONE && !tx.live) break;
        if (blocks > 48000 * 30 / 24) { printf("FAIL: never finished\n"); return 1; }
    }
    for (int i = 0; i < 600; i++) {
        ysf_tx_render(&tx, b, 24);
        if (na + 24 <= sizeof all / 2) { memcpy(all + na, b, sizeof b); na += 24; }
        dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); while (ysf_rx_service(&ys));
    }
    printf("tx: frames %u voice frames %u (%.2f s)\n", tx.n_frames, tx.n_vframes, blocks * 24 / 48000.0);
    printf("rx: syncs %u fich ok %u bad %u hdr %u term %u vd2 %u csd ok %u bad %u vframes %u vch errs %u\n",
           ys.n_sync, ys.n_fich_ok, ys.n_fich_bad, ys.n_hdr, ys.n_term, ys.n_vd2, ys.n_csd_ok, ys.n_csd_bad,
           ys.n_vframes, ys.n_vch_errs);
    printf("calls: hdr %d late %d term %d src '%s' dst '%s'\n", ncall[0], ncall[1], ncall[2], got_src, got_dst);
    printf("voice: %d of %d sent frames received bit-exact (rx %d, first match at %d)\n", nmatch, ns, nr, first_ok);
    if (ys.n_hdr != 3) { printf("FAIL: headers\n"); fails++; }
    if (ys.n_term != 2) { printf("FAIL: terminators\n"); fails++; }
    if (ys.n_fich_bad || ys.n_csd_bad) { printf("FAIL: FICH/CSD errors\n"); fails++; }
    if (strcmp(got_src, "N0CALL    ") || strcmp(got_dst, "**********")) { printf("FAIL: callsigns\n"); fails++; }
    if (nmatch != ns || nr != ns) { printf("FAIL: voice\n"); fails++; }
    if (argc > 2) { FILE *w = fopen(argv[2], "wb"); wav_hdr(w, na); fwrite(all, 2, na, w); fclose(w); }
    fails += test_vw();
    printf(fails ? "FAILED\n" : "PASS\n");
    return fails != 0;
}
