/* Host test for dmr_tx: dmr_tx_test params.bin [bursts.bin] [baseband.wav]
 *  1. AMBE 49 -> 72 bit FEC/interleave round trip through xombe's FEC
 *  2. full call (BS syncs, dup 2) rendered to 48 kHz baseband and received by dmr_rx:
 *     LC header/terminator, voice frames (parameter bits compared with what was sent)
 *  3. MS-sync call written as 33-byte bursts (+ kind byte) for the MMDVMHost checker,
 *     optional baseband WAV of it
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../dmr_rx.h"
#include "../dmr_tx.h"
#include "ambe_xo.h"

static char (*params)[49];
static int nparams, pi_tx;

static void voice_src(void *ctx, char d[49])
{
    (void)ctx;
    memcpy(d, params[pi_tx % nparams], 49);
    pi_tx++;
}

/* RX side: same de-interleave as dmr_rx emit_frames, then xombe's FEC */
static const signed char rW[36] = {0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2};
static const signed char rX[36] = {23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4};
static const signed char rY[36] = {0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3};
static const signed char rZ[36] = {5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0};

static int bit72(const uint8_t *b, int p) { return (b[p >> 3] >> (7 - (p & 7))) & 1; }

static int decode72(const uint8_t *b, int frame, char d[49])
{
    char fr[4][24];
    int i, e;
    memset(fr, 0, sizeof fr);
    for (i = 0; i < 36; i++) {
        int p = frame * 72 + 2 * i;
        fr[(int)rW[i]][(int)rX[i]] = (char)bit72(b, p < 108 ? p : p + 48);
        p++;
        fr[(int)rY[i]][(int)rZ[i]] = (char)bit72(b, p < 108 ? p : p + 48);
    }
    e = ambe_xo_bits(fr, d);
    return e;
}

/* receiver callbacks */
static long rx_frames, rx_match, rx_errs;
static int rx_lc[3];
static uint32_t rx_src, rx_dst;
static int rx_first = -1;

static void on_voice(void *ctx, char fr[4][24], int burst, int frame)
{
    char d[49];
    int e, k;
    (void)ctx; (void)burst; (void)frame;
    e = ambe_xo_bits(fr, d);
    rx_errs += e;
    /* the duplicated stream is decoded twice (both slots): match against any sent frame index near the expected */
    if (rx_first < 0) {
        for (k = 0; k < nparams; k++) if (!memcmp(d, params[k], 49)) { rx_first = k; break; }
    }
    for (k = 0; k < nparams; k++) if (!memcmp(d, params[k], 49)) { rx_match++; break; }
    rx_frames++;
}

static void on_lc(void *ctx, int dt, int flco, int fid, uint32_t dst, uint32_t src)
{
    (void)ctx; (void)fid;
    if (dt == 1 || dt == 2) rx_lc[dt]++;
    rx_src = src; rx_dst = dst;
    if (rx_lc[dt] == 1) printf("  RX LC %s: flco %d dst %u src %u\n", dt == 1 ? "header" : "terminator", flco, dst, src);
}

static int lc2[3], so2[2];
static const dmr_rx_t *rx2;
static void on_lc2(void *ctx, int dt, int flco, int fid, uint32_t dst, uint32_t src)
{
    int k = flco == 0 && dst == 91 && src == 1111111 ? 0 : flco == 3 && dst == 2222222 && src == 9990 ? 1 : 2;
    (void)ctx; (void)dt; (void)fid;
    lc2[k]++;
    if (k < 2) so2[k] |= rx2->lc_so;
}

static void wav_write(const char *fn, const int16_t *x, long n)
{
    FILE *f = fopen(fn, "wb");
    uint32_t data = (uint32_t)(n * 2), riff = 36 + data, sr = 48000, br = 96000, sz16 = 16;
    uint16_t pcm = 1, ch = 1, ba = 2, bps = 16;
    if (!f) return;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&sz16, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
    fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bps, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(x, 2, (size_t)n, f);
    fclose(f);
}

static void setup(dmr_tx_t *t, int bs)
{
    memset(t, 0, sizeof *t);
    t->src = 1234567; t->dst = 9990; t->flco = 0; t->cc = 1; t->dup = getenv("DUP") ? atoi(getenv("DUP")) : 2; t->shift_syms = getenv("SHIFT") ? atoi(getenv("SHIFT")) : 0;
    t->n_wake = 8; t->n_hdr = 3; t->n_term = 2; t->bs_sync = bs;
    t->amp = 1200.0f;                 /* outer level ~ what our receiver sees from the hotspot */
    t->voice = voice_src;
}

int main(int argc, char **argv)
{
    FILE *f;
    long sz;
    int i, bad = 0;
    if (argc < 2) { fprintf(stderr, "usage: dmr_tx_test params.bin [bursts.bin] [baseband.wav]\n"); return 1; }
    f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
    nparams = (int)(sz / 49);
    params = malloc((size_t)nparams * 49);
    if (fread(params, 49, (size_t)nparams, f) != (size_t)nparams) return 1;
    fclose(f);

    /* 0: the standard silence frame's parameter bits */
    {
        static const uint8_t sil[9] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };
        uint8_t b[33];
        char d[49];
        int e;
        memset(b, 0, sizeof b);
        for (i = 0; i < 72; i++) { int p = i; if (sil[i >> 3] >> (7 - (i & 7)) & 1) b[(p < 108 ? p : p + 48) >> 3] |= (uint8_t)(0x80 >> ((p < 108 ? p : p + 48) & 7)); }
        e = decode72(b, 0, d);
        printf("silence frame: ecc errors %d, params = {", e);
        for (i = 0; i < 49; i++) printf("%d%s", d[i], i < 48 ? "," : "};\n");
        /* re-encode and compare with the original 72 bits */
        memset(b, 0, sizeof b);
        dmr_tx_ambe72(d, b, 0);
        for (i = 0; i < 9; i++) if (b[i] != sil[i]) break;
        printf("  re-encoded silence %s the standard frame\n", i == 9 ? "matches" : "DIFFERS from");
        if (i != 9) bad++;
    }

    /* 1: AMBE round trip */
    {
        int n = 0, mism = 0, errs = 0;
        uint8_t b[33];
        char d[49];
        for (i = 0; i < nparams; i++) {
            int f3 = i % 3;
            if (f3 == 0) memset(b, 0, sizeof b);
            dmr_tx_ambe72(params[i], b, f3);
            errs += decode72(b, f3, d);
            if (memcmp(d, params[i], 49)) mism++;
            n++;
        }
        printf("AMBE round trip: %d frames, %d mismatches, %d corrected bits\n", n, mism, errs);
        if (mism || errs) bad++;
    }

    /* 2: modulated call, received by dmr_rx: BS syncs (repeater, duplex hotspot), then MS (simplex hotspot, radio) */
    for (int bs = 1; bs >= 0; bs--) {
        static dmr_tx_t t;
        static dmr_rx_t rx;
        int16_t blk[24];
        int16_t *all;
        long ns = 0, cap = 48000L * 20;
        int nblk;
        all = malloc((size_t)cap * 2);
        rx_frames = rx_match = rx_errs = 0; rx_lc[1] = rx_lc[2] = 0;
        setup(&t, bs);
        dmr_tx_start(&t);
        dmr_rx_init(&rx, on_voice, NULL, NULL);
        rx.lc_cb = on_lc;
        rx.allow_decode = 1;
        for (nblk = 0; nblk < 2 * 2000 * 5; nblk++) {              /* 5 s */
            if (nblk == 2 * 2000 * 4) dmr_tx_stop(&t);              /* stop after 4 s */
            dmr_tx_render(&t, blk, 24);
            for (i = 0; i < 24; i++) blk[i] = (int16_t)(blk[i] - 2800);   /* discriminator DC offset as on the radio */
            rx.allow_decode = 1;
            dmr_rx_process(&rx, blk, 24);
            if (ns + 24 <= cap) { memcpy(all + ns, blk, 48); ns += 24; }
        }
        printf("%s sync: ", bs ? "BS" : "MS");
        printf("TX: %u bursts, %u voice frames, %u units; RX: voice syncs %u, voice bursts %u, data syncs %u, "
               "frames %ld (%ld match a sent frame, ecc corrections %ld), LC hdr %d term %d\n",
               t.n_bursts, t.n_vframes, t.n_units, rx.n_sync_voice, rx.n_voice_bursts, rx.n_sync_data,
               rx_frames, rx_match, rx_errs, rx_lc[1], rx_lc[2]);
        {
            int16_t pk = 0;
            for (i = 0; i < ns; i++) if (abs(all[i] + 2800) > pk) pk = (int16_t)abs(all[i] + 2800);
            printf("  baseband peak %d for outer level %.0f (%.2fx)\n", pk, t.amp, pk / t.amp);
        }
        /* dup 1: our DMO receiver also flywheels voice into the empty other slot (corrected noise); only the sent frames must all arrive */
        if (rx_frames == 0 || (t.dup == 2 ? rx_match != rx_frames : rx_match < (long)t.n_vframes) || rx_lc[1] == 0 || rx_lc[2] == 0 || rx_src != 1234567 || rx_dst != 9990) bad++;
        free(all);
    }

    /* 4: a repeater downlink with a call on each slot (two dup-1 streams 30 ms apart), joined late (no headers):
       each call's embedded LC must arrive (one assembler for both slots mixed their fragments: no LC at all), with its
       service options (slot B: OVCM). DMR2_WAV=file: the downlink as a WAV for hook_sim (filters, SIM_OVCM) */
    {
        static dmr_tx_t ta, tb;
        static dmr_rx_t rx;
        int16_t ba[24], bb[24 + 1440], blk[24];
        int nblk;
        memset(lc2, 0, sizeof lc2);
        setup(&ta, 1); ta.dup = 1; ta.n_wake = 0; ta.n_hdr = 0; ta.dst = 91; ta.src = 1111111;
        setup(&tb, 1); tb.dup = 1; tb.n_wake = 0; tb.n_hdr = 0; tb.flco = 3; tb.dst = 2222222; tb.src = 9990; tb.svc = 0x04;
        FILE *wf = getenv("DMR2_WAV") ? fopen(getenv("DMR2_WAV"), "wb") : NULL;
        static int16_t wav2[48000 * 4];
        long nw = 0;
        rx2 = &rx; so2[0] = so2[1] = 0;
        dmr_tx_start(&ta); dmr_tx_start(&tb);
        dmr_rx_init(&rx, on_voice, NULL, NULL);
        rx.lc_cb = on_lc2;
        memset(bb, 0, sizeof bb);
        for (nblk = 0; nblk < 2 * 2000 * 4; nblk++) {              /* 4 s, no terminators: every LC is embedded */
            dmr_tx_render(&ta, ba, 24);
            dmr_tx_render(&tb, bb + 1440, 24);                      /* slot B: 30 ms later */
            for (i = 0; i < 24; i++) blk[i] = (int16_t)(ba[i] + bb[i] - 2800);
            memmove(bb, bb + 24, 1440 * 2);
            if (wf && nw + 24 <= 48000L * 4) { memcpy(wav2 + nw, blk, 48); nw += 24; }
            rx.allow_decode = 1;
            dmr_rx_process(&rx, blk, 24);
        }
        printf("two slots, late entry: embedded LCs slot A (TG 91) %d, slot B (PC from 9990, OVCM) %d, other %d; "
               "service options A 0x%02x B 0x%02x\n", lc2[0], lc2[1], lc2[2], so2[0], so2[1]);
        if (lc2[0] < 5 || lc2[1] < 5 || lc2[2] || so2[0] != 0 || so2[1] != 0x04) bad++;
        if (wf) { fclose(wf); wav_write(getenv("DMR2_WAV"), wav2, nw); }
    }

    /* 5: the wrong start polarity: learned within the first two seconds of a call with few headers and no idle bursts */
    {
        int bs, nh;
        for (bs = 1; bs >= 0; bs--)
        for (nh = 0; nh <= 8; nh++) {
            static dmr_tx_t t;
            static dmr_rx_t rx;
            int16_t blk[24];
            int nblk;
            rx_frames = 0; rx_lc[1] = rx_lc[2] = 2;
            setup(&t, bs); t.dup = 1; t.n_wake = 0; t.n_hdr = nh;
            dmr_tx_start(&t);
            dmr_rx_init(&rx, on_voice, NULL, NULL);
            rx.lc_cb = on_lc;
            for (nblk = 0; nblk < 2000 * 4; nblk++) {
                dmr_tx_render(&t, blk, 24);
                for (i = 0; i < 24; i++) blk[i] = (int16_t)-blk[i];
                rx.allow_decode = 1;
                dmr_rx_process(&rx, blk, 24);
            }
            printf("%s sync, inverted, %d headers: %u flips, %ld voice frames in 4 s\n", bs ? "BS" : "MS", nh, rx.n_pol_flips, rx_frames);
            if (rx.n_pol_flips != 1 || rx_frames < 85) bad++;
        }
    }

    /* 6: BS syncs keyed burst by burst (some simplex hotspots): noise where a repeater has its CACH, so no timeslot */
    {
        int lvl;
        for (lvl = 0; lvl <= 8000; lvl = lvl ? lvl * 2 : 500) {
            static dmr_tx_t t;
            static dmr_rx_t rx;
            int16_t blk[24];
            int nblk;
            uint32_t r = 1;
            rx_frames = 0; rx_lc[1] = rx_lc[2] = 2;
            setup(&t, 1); t.dup = 1; t.n_wake = 0;
            dmr_tx_start(&t);
            dmr_rx_init(&rx, on_voice, NULL, NULL);
            rx.lc_cb = on_lc;
            for (nblk = 0; nblk < 2000 * 60; nblk++) {
                dmr_tx_render(&t, blk, 24);
                for (i = 0; i < 24; i++) {
                    static int quiet;
                    quiet = blk[i] ? 0 : quiet + 1;
                    if (quiet > 24 && lvl) {
                        int k, s = 0;
                        for (k = 0; k < 4; k++) { r = r * 1664525u + 1013904223u; s += (int)(r >> 16) - 32768; }
                        s = (int)((long)s * lvl / 37837);          /* lvl = the noise's rms */
                        blk[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
                    }
                }
                rx.allow_decode = 1;
                dmr_rx_process(&rx, blk, 24);
            }
            printf("BS sync without CACH, noise %d: timeslots read %u, rejected %u, voice frames %ld\n", lvl, rx.n_cach_ok, rx.n_cach_bad, rx_frames);
            if (rx.n_cach_ok > 2) bad++;
        }
    }

    /* 3: MS-sync call as bursts for MMDVMHost's decoder (+ optional baseband) */
    if (argc > 2) {
        static dmr_tx_t t;
        uint8_t b[33];
        int k, n = 0;
        FILE *o = fopen(argv[2], "wb");
        pi_tx = 0;
        setup(&t, 0);
        dmr_tx_start(&t);
        for (i = 0; i < 8 + 3 + 6 * 10; i++) {
            k = dmr_tx_next_burst(&t, b);
            fputc(k, o); fwrite(b, 1, 33, o); n++;
        }
        dmr_tx_stop(&t);
        while ((k = dmr_tx_next_burst(&t, b)) != DMR_TX_DONE) { fputc(k, o); fwrite(b, 1, 33, o); n++; }
        fclose(o);
        printf("wrote %d MS bursts to %s\n", n, argv[2]);
        if (argc > 3) {
            int16_t *x = malloc(48000 * 2 * 6);
            long m = 0;
            pi_tx = 0;
            setup(&t, 0);
            dmr_tx_start(&t);
            while (m < 48000L * 6) {
                if (m == 48000L * 5) dmr_tx_stop(&t);
                dmr_tx_render(&t, x + m, 24); m += 24;
            }
            wav_write(argv[3], x, m);
            printf("wrote %s\n", argv[3]);
        }
    }
    /* 4: colour code filter: every TX code against wanted = same / other / any, clean and with noise; late entry */
    {
        int cc, mode, noisy, bs;
        for (bs = 1; bs >= 0; bs--)
        for (noisy = 0; noisy < 2; noisy++)
        for (mode = 0; mode < 4; mode++) {            /* 0 match, 1 mismatch, 2 any, 3 match, joined mid-call */
            long fr_min = 1L << 30, fr_max = 0;
            int lc_min = 1 << 30, lc_max = 0, cc_bad = 0;
            for (cc = 0; cc < 16; cc++) {
                static dmr_tx_t t;
                static dmr_rx_t rx;
                int16_t blk[24];
                int nblk;
                unsigned rnd = 12345u + (unsigned)cc;
                rx_frames = 0; rx_lc[1] = rx_lc[2] = 2;       /* no prints */
                setup(&t, bs); t.cc = cc;
                dmr_tx_start(&t);
                dmr_rx_init(&rx, on_voice, NULL, NULL);
                rx.lc_cb = on_lc;
                rx.cc_want = mode == 2 ? -1 : mode == 1 ? (cc + 1 + cc % 15) % 16 : cc;
                if (mode == 1 && rx.cc_want == cc) rx.cc_want = (cc + 1) % 16;
                for (nblk = 0; nblk < 2 * 2000 * 3; nblk++) {
                    if (nblk == 2 * 2000 * 2) dmr_tx_stop(&t);
                    dmr_tx_render(&t, blk, 24);
                    if (mode == 3 && nblk < 4000) continue;
                    for (i = 0; i < 24; i++) {
                        int nz = 0, q;
                        if (noisy) for (q = 0; q < 8; q++) { rnd = rnd * 1103515245u + 12345u; nz += (int)(rnd >> 16 & 1023) - 512; }
                        blk[i] = (int16_t)(blk[i] - 2800 + nz);
                    }
                    dmr_rx_process(&rx, blk, 24);
                }
                if (rx.cc_rx >= 0 && rx.cc_rx != cc) cc_bad++;
                if (rx_frames < fr_min) fr_min = rx_frames;
                if (rx_frames > fr_max) fr_max = rx_frames;
                if (rx_lc[1] + rx_lc[2] - 4 < lc_min) lc_min = rx_lc[1] + rx_lc[2] - 4;
                if (rx_lc[1] + rx_lc[2] - 4 > lc_max) lc_max = rx_lc[1] + rx_lc[2] - 4;
            }
            printf("%s CC 0..15, %s, %s: voice frames %ld..%ld, LCs %d..%d, wrong code decoded %d\n", bs ? "BS" : "MS", noisy ? "noisy" : "clean",
                   mode == 0 ? "wanted = sent" : mode == 1 ? "wanted = other" : mode == 2 ? "any" : "wanted = sent, late entry",
                   fr_min, fr_max, lc_min, lc_max, cc_bad);
            if (mode == 1 ? fr_max || lc_max : !fr_min) bad++;
            if (!noisy && cc_bad) bad++;
        }
    }
    printf(bad ? "FAIL\n" : "PASS\n");
    return bad != 0;
}
