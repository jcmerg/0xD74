/* Host test for m17_tx / m17_rx: an M17 voice call rendered to 48 kHz baseband and received by
 * dmr_rx (front end) + m17_rx: LSF callsigns, stream frames, Codec2 payload bytes compared with what was sent.
 *   m17_tx_test [-n noise_rms] [-i] [-late seconds] [-z seconds] [baseband.wav] */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "../dmr_rx.h"
#include "../ysf_rx.h"
#include "../m17_rx.h"
#include "../m17_tx.h"

#define NV 480                                  /* Codec2 frames sent (6 s) */
static uint8_t sent[NV + 64][8];
static int ns, nr, nmatch, first_ok = -1;
static uint32_t seed = 4242;
static uint8_t rnd8(void) { seed = seed * 1103515245u + 12345u; return (uint8_t)(seed >> 16); }
static int one_stage;
static FILE *c2f;                               /* -c2 file: real Codec2 3200 frames instead of random bytes */
static void vsrc(void *c, uint8_t c2[8])
{
    (void)c;
    if (c2f && fread(c2, 1, 8, c2f) == 8) { }
    else for (int i = 0; i < 8; i++) c2[i] = rnd8();
    memcpy(sent[ns < NV + 63 ? ns : NV + 63], c2, 8); ns++;
}
static int late_skip;   /* frames the receiver missed at the start (late entry) */
static void vcb(void *c, const uint8_t c2[8])
{
    (void)c;
    while (nr < ns && memcmp(c2, sent[nr], 8) && nr < late_skip + 64) nr++;   /* align after a late start */
    if (nr < ns && !memcmp(c2, sent[nr], 8)) { nmatch++; if (first_ok < 0) first_ok = nr; }
    nr++;
}
static int ncall[3]; static char got_src[12], got_dst[12];
static void ccb(void *c, int k, const char *s, const char *d, uint16_t type)
{
    (void)c;
    if (k >= 0 && k < 3) ncall[k]++;
    if (k < 2) { strcpy(got_src, s); strcpy(got_dst, d); printf("  call %s: %s -> %s type %04X\n", k ? "late entry" : "LSF", s, d, type); }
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
static dmr_rx_t fe; static ysf_rx_t ys; static m17_rx_t mr;
static int rx_on = 1;
static void rx_block(int16_t *b)
{
    for (int i = 0; i < 24; i++) {
        double v = b[i] * (invert ? -1.0 : 1.0) + noise_rms * gauss();
        b[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    if (!rx_on) return;
    dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); m17_rx_block(&mr);
    if (one_stage) { if (!ysf_rx_service(&ys)) m17_rx_service(&mr); }   /* as the DSP hook: one stage per block */
    else while (ysf_rx_service(&ys) | m17_rx_service(&mr));
}

int main(int argc, char **argv)
{
    static m17_tx_t tx;
    static int16_t all[48000 * 20];
    unsigned na = 0;
    int16_t b[24];
    int blocks = 0, stopped = 0, fails = 0, ai = 1, ecd = 0;   /* ecd: 1 = caller in META, 2 = only after the LSF, 3 = encrypted, 4 = empty */
    double late = 0, zs = 0;
    while (ai < argc && argv[ai][0] == '-') {
        if (!strcmp(argv[ai], "-n") && ai + 1 < argc) { noise_rms = atof(argv[ai + 1]); ai += 2; }
        else if (!strcmp(argv[ai], "-late") && ai + 1 < argc) { late = atof(argv[ai + 1]); ai += 2; }
        else if (!strcmp(argv[ai], "-z") && ai + 1 < argc) { zs = atof(argv[ai + 1]); ai += 2; }
        else if (!strcmp(argv[ai], "-e") && ai + 1 < argc) { ecd = atoi(argv[ai + 1]); ai += 2; }
        else if (!strcmp(argv[ai], "-i")) { invert = 1; ai++; }
        else if (!strcmp(argv[ai], "-1")) { one_stage = 1; ai++; }
        else if (!strcmp(argv[ai], "-c2") && ai + 1 < argc) { c2f = fopen(argv[ai + 1], "rb"); ai += 2; }
        else { fprintf(stderr, "usage: m17_tx_test [-n noise] [-i] [-e 1..4] [-late s] [-z s] [baseband.wav]\n"); return 2; }
    }
    dmr_rx_init(&fe, 0, 0, 0); fe.dmr_off = 0;
    ysf_rx_init(&ys, &fe, 0, 0, 0);
    m17_rx_init(&mr, &fe, vcb, ccb, 0);
    if (zs > 0) {
        if (noise_rms == 0) noise_rms = 3000;
        for (long k = 0; k < (long)(zs * 2000); k++) { memset(b, 0, sizeof b); rx_block(b); }
        printf("noise %.0f s: syncs %u, LSF ok %u bad %u, stream %u, LICH ok %u bad %u, dropped %u, calls %d/%d/%d, voice frames %u\n",
               zs, mr.n_sync, mr.n_lsf_ok, mr.n_lsf_bad, mr.n_str, mr.n_lich_ok, mr.n_lich_bad, mr.n_drop,
               ncall[0], ncall[1], ncall[2], mr.n_vframes);
        printf(mr.n_vframes || ncall[0] || ncall[1] ? "FAILED\n" : "PASS\n");
        return mr.n_vframes != 0;
    }
    memset(&tx, 0, sizeof tx);
    m17_call_encode("N0CALL", tx.lsf.src);
    m17_call_encode("M17-672 E", tx.lsf.dst);
    tx.lsf.type[1] = M17_TYPE_VOICE_3200;
    if (ecd && ecd != 2) tx.lsf.type[1] |= ecd == 3 ? M17_TYPE_ECD | 0x08 : M17_TYPE_ECD;
    if (ecd == 1 || ecd == 3) m17_call_encode("K8WTL", tx.lsf.meta);
    tx.n_pre = 1; tx.amp = 8000.0f; tx.voice = vsrc;
    late_skip = (int)(late / 0.02);
    for (int i = 0; i < 400; i++) { memset(b, 0, sizeof b); rx_block(b); }
    m17_tx_start(&tx);
    for (;;) {
        if (!stopped && ns >= NV) { m17_tx_stop(&tx); stopped = 1; }
        if (ecd == 2 && tx.n_frames == 3) { tx.lsf.type[1] |= M17_TYPE_ECD; m17_call_encode("K8WTL", tx.lsf.meta); m17_lsf_set_crc(&tx.lsf); }
        m17_tx_render(&tx, b, 24);
        if (na + 24 <= sizeof all / 2) { memcpy(all + na, b, sizeof b); na += 24; }
        rx_on = blocks * 24 / 48000.0 >= late;
        rx_block(b);
        blocks++;
        if (tx.phase == M17_TX_DONE && !tx.live) break;
        if (blocks > 48000 * 20 / 24) { printf("FAIL: never finished\n"); return 1; }
    }
    rx_on = 1;
    for (int i = 0; i < 600; i++) { memset(b, 0, sizeof b); rx_block(b); }
    printf("tx: frames %u, Codec2 frames %u (%.2f s)\n", tx.n_frames, tx.n_vframes, blocks * 24 / 48000.0);
    printf("rx: syncs %u fly %u, LSF ok %u bad %u, stream %u, LICH ok %u bad %u, dropped %u, late %u, end %u, voice %u, pol %d\n",
           mr.n_sync, mr.n_fly, mr.n_lsf_ok, mr.n_lsf_bad, mr.n_str, mr.n_lich_ok, mr.n_lich_bad, mr.n_drop, mr.n_late,
           mr.n_end, mr.n_vframes, mr.pol);
    printf("voice: %d of %d sent frames received exact (first match at %d)\n", nmatch, ns, first_ok);
    if (strcmp(got_src, ecd == 1 || ecd == 2 ? "K8WTL" : "N0CALL") || strcmp(got_dst, "M17-672 E")) { printf("FAIL: callsigns '%s' '%s'\n", got_src, got_dst); fails++; }
    if (noise_rms == 0 && late == 0) {
        if (mr.n_lsf_ok != 1 || mr.n_end != 1) { printf("FAIL: LSF / end\n"); fails++; }
        if (nmatch != ns) { printf("FAIL: voice\n"); fails++; }
    }
    if (late > 0 && (ncall[1] != 1 || nmatch < ns - late_skip - 24)) { printf("FAIL: late entry\n"); fails++; }
    if (argc > ai) { FILE *w = fopen(argv[ai], "wb"); wav_hdr(w, na); fwrite(all, 2, na, w); fclose(w); }
    printf(fails ? "FAILED\n" : "PASS\n");
    return fails != 0;
}
