/* Host simulation of the normal-mode DSP hook:
 *   hook_sim in48k.wav usbout48k.wav speaker48k.wav [band]
 * The input recording is fed as the internal FM-discriminator channel of band
 * B (default) or A (int32 = s16 << 16); the other band gets low-level noise.
 * Writes the USB stream (status packets) and the speaker channel after
 * d74_txpack (stock AF simulated as the input at a fixed "volume"). */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../vocoder/voc.h"

int16_t *d74_process(void *ring, int16_t *src);
extern int sim_release;
extern uint32_t sim_pgst[];
/* SIM_TXCFG=kind,flco,slot,dst[,CALL]: the ARM's UR-derived TX target (0x80001F80) for simulated DV key-ups */
extern uint32_t sim_pos[11];   /* hook.c (HOST): the ARM's position block; SIM_POS=block,lat,lon (1/10000 min): published there */
void pos_ysf(int32_t lat, int32_t lon, uint8_t o[20]); void pos_m17(int32_t lat, int32_t lon, uint8_t o[14]);
uint32_t sim_txcfg[8];   /* hook.c (HOST): PTT release seen by the stock DV generator */
void d74_txpack(void *frame_struct, int pingpong);
void dmr_test_channels(int32_t *a, int32_t *b);
void d74_txmod_dv_c(void *obj, int16_t *out, void *in);
void d74_txmod_c(void *obj, int16_t *out, void *in, int flag);

static void wav_hdr(FILE *f, long n)
{
    uint32_t data = (uint32_t)(n * 2), riff = 36 + data, sr = 48000, br = 96000, s16 = 16;
    uint16_t pcm = 1, ch = 1, ba = 2, bps = 16;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&s16, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f);
    fwrite(&ba, 2, 1, f); fwrite(&bps, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: hook_sim in.wav usb.wav spk.wav [A|B]\n"); return 1; }
    int band = (argc > 4 && argv[4][0] == 'A') ? 0 : 1;
    FILE *in = fopen(argv[1], "rb");
    char id[4]; uint32_t sz;
    fseek(in, 12, SEEK_SET);
    for (;;) {
        if (fread(id, 1, 4, in) != 4 || fread(&sz, 4, 1, in) != 1) return 1;
        if (!memcmp(id, "data", 4)) break;
        fseek(in, sz, SEEK_CUR);
    }
    FILE *usb = fopen(argv[2], "wb"), *spkf = fopen(argv[3], "wb");
    wav_hdr(usb, 0); wav_hdr(spkf, 0);
    static int32_t ch[2][24], spk[24];
    dmr_test_channels(ch[0], ch[1]);
    char fs[64]; memset(fs, 0, sizeof fs); *(int32_t **)(fs + 24) = spk;
    int16_t blk[24], o16[24];
    long n = 0;
    int ring;
    /* SIM_DVTX=start,len[,file]: a DV transmission over blocks [start, start+len) with a fake
       stock D-STAR generator (random bits, 10 samples/bit, +-1000); the modulator input is
       written to file (int16 raw) for comparison with the USB TX dump */
    long dv0 = -1, dvn = 0, nb = 0;
    /* SIM_MIC=file.raw (8 kHz s16): mic for the DV TX, upsampled to 16 kHz floats (+-1) as the TX callback's input */
    static int16_t mic[8000 * 70];
    long nmic = 0, mpos = 0;
    if (getenv("SIM_MIC")) { FILE *mf = fopen(getenv("SIM_MIC"), "rb"); if (mf) { nmic = (long)fread(mic, 2, sizeof mic / 2, mf); fclose(mf); } }
    FILE *dvf = NULL;
    int dvbit = 0, dvph = 0;
    if (getenv("SIM_TXCFG")) {
        unsigned k = 0, fl = 0, sl = 2, d = 0; char call[16] = "";
        sscanf(getenv("SIM_TXCFG"), "%u,%u,%u,%u,%15s", &k, &fl, &sl, &d, call);
        if (getenv("SIM_VW")) k |= 1u << 29;
        sim_txcfg[0] = 0x54524D44u; sim_txcfg[1] = k | fl << 8 | sl << 16 | (k == 1 && getenv("SIM_TXCC") ? (uint32_t)atoi(getenv("SIM_TXCC")) << 24 | 1u << 28 : 1u << 24); sim_txcfg[2] = d;
        memset(sim_txcfg + 5, ' ', 12); memcpy(sim_txcfg + 5, call, strlen(call) < 12 ? strlen(call) : 12);
        if (getenv("SIM_SRC")) sim_txcfg[3] = (uint32_t)atol(getenv("SIM_SRC"));   /* DMR / NXDN source ID */
        if (getenv("SIM_M17DST")) {   /* M17 (kind 4): destination text after "M17", as the ARM packs it */
            const char *t = getenv("SIM_M17DST");
            sim_txcfg[2] = sim_txcfg[3] = 0;
            for (int i = 0; i < 8 && t[i]; i++) sim_txcfg[2 + i / 4] |= (uint32_t)(uint8_t)t[i] << (8 * (i & 3));
        }
    }
    /* SIM_PAGE=ric,rate,text: a page job in the shared slot (src/arm/pager_tx.c); SIM_FMTX=start,len[,file]: an FM
       transmission over blocks [start, start+len) (stock FM output silent), the modulator input written to file
       (int16 raw, 48 kHz) */
    long fm0 = -1, fmn = 0; FILE *fmf = NULL;
    if (getenv("SIM_PAGE")) {
        extern uint32_t sim_page[32];
        unsigned ric = 0, rate = 1; char txt[101] = "";
        sscanf(getenv("SIM_PAGE"), "%u,%u,%100[^\n]", &ric, &rate, txt);
        sim_page[0] = 0x50475458u; sim_page[1] = 1; sim_page[30] = getenv("SIM_NOMARK") ? 0 : 1; sim_page[2] = ric; sim_page[3] = rate; sim_page[4] = (uint32_t)strlen(txt);
        memcpy(sim_page + 5, txt, strlen(txt));
    }
    /* SIM_PGST=file[,avail2[,end[,flush]]]: pager hotspot ring (hook.c ps_*): the file's 68-byte batches (pgst_gen),
       written as the ring has room; the second half only from block avail2 on; end = 1 sets the end mark once all are
       written; flush = block at which the ARM's flush mark is set */
    static uint8_t pgst_b[64][68]; int pgst_n = 0; long pgst_av2 = 0, pgst_flush = -1; int pgst_end = 0, pgst_put = 0;
    if (getenv("SIM_PGST")) {
        char fn[256] = ""; FILE *pf;
        sscanf(getenv("SIM_PGST"), "%255[^,],%ld,%d,%ld", fn, &pgst_av2, &pgst_end, &pgst_flush);
        if ((pf = fopen(fn, "rb"))) { while (pgst_n < 64 && fread(pgst_b[pgst_n], 1, 68, pf) == 68) pgst_n++; fclose(pf); }
        sim_pgst[0] = getenv("SIM_PGNOMAGIC") ? 0 : 0x50475354u;
    }
    if (getenv("SIM_FMTX")) {
        char fn[256] = "";
        sscanf(getenv("SIM_FMTX"), "%ld,%ld,%255s", &fm0, &fmn, fn);
        if (fn[0]) fmf = fopen(fn, "wb");
    }
    if (getenv("SIM_DVTX")) {
        char fn[256] = "";
        sscanf(getenv("SIM_DVTX"), "%ld,%ld,%255s", &dv0, &dvn, fn);
        if (fn[0]) dvf = fopen(fn, "wb");
    }
    long pos0 = -1; int pos_la = 0, pos_lo = 0;
    if (getenv("SIM_POS")) sscanf(getenv("SIM_POS"), "%ld,%d,%d", &pos0, &pos_la, &pos_lo);
    while (fread(blk, 2, 24, in) == 24) {
        if (nb == pos0) {
            uint8_t b[36] = {0}; uint32_t sum = 0;
            pos_ysf(pos_la, pos_lo, b); pos_m17(pos_la, pos_lo, b + 20);
            memcpy(sim_pos + 1, b, 36);
            for (int i = 1; i < 10; i++) sum += sim_pos[i];
            sim_pos[10] = sum; sim_pos[0] = 0x49534F50u;
        }
        if (nb >= dv0 && nb < dv0 + dvn) {
            sim_release = nb >= dv0 + dvn - (getenv("SIM_REL") ? atol(getenv("SIM_REL")) : 90);
            int16_t tx[24];
            for (int i = 0; i < 24; i++) { if (dvph++ % 10 == 0) dvbit = rand() & 1; tx[i] = dvbit ? 1000 : -1000; }
            if (nmic) {
                float in16[8];
                for (int i = 0; i < 8; i++, mpos++) {      /* 16 kHz: linear interpolation of the 8 kHz file */
                    long j = (mpos / 2) % nmic, j1 = (j + 1) % nmic;
                    in16[i] = ((mpos & 1) ? 0.5f * (mic[j] + mic[j1]) : (float)mic[j]) / 32768.0f;
                }
                d74_txmod_dv_c(NULL, tx, in16);
            } else d74_txmod_dv_c(NULL, tx, NULL);
            if (dvf) fwrite(tx, 2, 24, dvf);
            if (pos0 >= 0) { extern int sim_pos_state(void); static int was = -1; int st = sim_pos_state();
                if (st != was) printf("block %ld: position YSF %d, M17 %d; phase YSF %d, M17 %d\n", nb - dv0, st & 1, st >> 1 & 1, st >> 4 & 15, st >> 8);
                was = st; }
        }
        if (pgst_n) {                                  /* the ARM side of the ring */
            while (pgst_put < pgst_n && sim_pgst[1] - sim_pgst[16] < 8u && (pgst_put < (pgst_n + 1) / 2 || nb >= pgst_av2)) {
                memcpy((uint8_t *)sim_pgst + 128 + (sim_pgst[1] % 8u) * 68u, pgst_b[pgst_put++], 68);
                sim_pgst[1]++;
            }
            if (pgst_end && pgst_put == pgst_n) sim_pgst[2] = sim_pgst[1];
            if (nb == pgst_flush) sim_pgst[3] = sim_pgst[1];
        }
        if (nb >= fm0 && nb < fm0 + fmn) {
            int16_t tx[24] = {0};
            d74_txmod_c(NULL, tx, NULL, 0);
            if (fmf) fwrite(tx, 2, 24, fmf);
        }
        if (getenv("SIM_SLEEP")) {                      /* battery saver asleep from block n for m blocks */
            extern int sim_asleep; long a = 0, m = 0;
            sscanf(getenv("SIM_SLEEP"), "%ld,%ld", &a, &m);
            sim_asleep = nb >= a && nb < a + m;
        }
        nb++;
        for (int i = 0; i < 24; i++) {
            ch[band][i] = -((int32_t)blk[i] << 16);   /* internal channel is inverted vs Detect */
            {   /* other band: quiet by default; SIM_OTHER=N gives uniform +/-N discriminator noise (open FM squelch) */
                static int other = -1;
                if (other < 0) other = getenv("SIM_OTHER") ? atoi(getenv("SIM_OTHER")) : 200;
                ch[1 - band][i] = ((rand() % (2 * other + 1)) - other) << 16;
            }
            spk[i] = (int32_t)blk[i] * 4000;          /* stock AF at some volume */
        }
        fwrite(d74_process(&ring, blk), 2, 24, usb);
        d74_txpack(fs, 0);
        for (int i = 0; i < 24; i++) o16[i] = (int16_t)(spk[i] >> 16);
        fwrite(o16, 2, 24, spkf);
        n += 24;
    }
    wav_hdr(usb, n); wav_hdr(spkf, n); fclose(usb); fclose(spkf);
    if (dvf) fclose(dvf);
    if (getenv("SIM_PAGE")) { extern uint32_t sim_page_st, sim_page_ops;
        printf("page status %08x, key requests %u, done messages %u\n", sim_page_st, sim_page_ops & 0xFFFF, sim_page_ops >> 16); }
    if (pgst_n) printf("pgst wr %u rd %u batches %d put %d\n", sim_pgst[1], sim_pgst[16], pgst_n, pgst_put);
    if (fmf) fclose(fmf);
    printf("simulated %ld samples on band %c\n", n, band ? 'B' : 'A');
    printf("vocoder: frames in %u, prepared %u, underruns %u, playback starts %u, silent %u\n",
           voc_stats.frames_in, voc_stats.frames_prepared, voc_stats.underruns, voc_stats.starts, voc_stats.frames_silent);
    return 0;
}
