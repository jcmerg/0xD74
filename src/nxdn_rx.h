/*
 * NXDN (4800 bps / 2400 sym/s 4FSK, "NXDN48", conventional RDCH) receiver for the
 * TH-D74 DSP project.
 *
 * Own light front end (the shared DMR one costs ~1000 cycles/sample): the 48 kHz
 * discriminator samples go through a 2400 sym/s RRC (alpha 0.2) matched filter that is
 * evaluated only every 4th sample -> 12 kHz, 5 samples/symbol; the 10-symbol frame sync
 * word (FSW, zero-mean) is correlated on that; fractional symbol timing comes from a
 * parabola through the sync fit and symbols are read by linear interpolation.
 * Each 80 ms frame (192 symbols) is collected as it arrives, then decoded:
 *   descramble -> LICH (parity) -> SACCH (Viterbi K=5, CRC6) ->
 *   FACCH1 x2 (Viterbi, CRC12) or 4 x 72-bit AMBE+2 voice frames.
 * Frame format and codes follow G4KLX MMDVMHost (NXDNLICH, NXDNSACCH, NXDNFACCH1,
 * NXDNAudio, NXDNCRC, NXDNControl scrambler; GPL-2.0-or-later); independent C rewrite.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef NXDN_RX_H
#define NXDN_RX_H
#include <stdint.h>

#define NXDN_SYMS      192        /* symbols per frame (80 ms) */
#define NXDN_SYNC_SYMS 10
#define NXDN_SPS       5          /* samples per symbol at the 12 kHz filter output */
#define NXDN_RB        512        /* filter-output history (42 ms; look-back needed: ~15 ms) */
#define NXDN_FRAME_SAMPLES (NXDN_SYMS * NXDN_SPS)

/* one 20 ms voice frame, 72 bits de-interleaved into the [4][24] ambe_fr layout (as DSD/mbelib) */
typedef void (*nxdn_voice_cb)(void *ctx, char fr[4][24]);
/* call info: kind 0 = header (FACCH1 VCALL), 1 = late entry (SACCH superframe VCALL), 2 = end (TX_REL) */
typedef void (*nxdn_call_cb)(void *ctx, int kind, unsigned src, unsigned dst, int grp, int ran);

typedef struct {
    /* front end */
    float    xin[512];           /* 48 kHz input ring, mirrored (i, i + 256) */
    uint32_t t48;                /* input samples seen */
    float    y[NXDN_RB];         /* matched-filter output, 12 kHz */
    uint32_t t;                  /* output samples produced */
    int      trk;
    float    trk_best;
    uint32_t trk_t;
    /* frame being collected */
    int      active;
    uint32_t ts;                 /* sample time of the last FSW symbol */
    float    g, c;               /* level fit from the FSW (g < 0: inverted) */
    float    frac;               /* fractional timing offset (samples, -0.5..0.5) */
    float    start_c2;
    int      nsym;
    float    sv[NXDN_SYMS - NXDN_SYNC_SYMS];
    int      ready;
    uint32_t ready_ts;
    int      on_grid;
    /* decode split over calls: 0 = idle/frame, 1 = FACCH1, 2 = voice */
    int      stage;
    uint8_t  soft[384];          /* descrambled soft bits 0..K5_Q */
    /* flywheel */
    uint32_t expect;
    int      fly_ok, fly_run;
    /* last frame */
    uint8_t  lich;
    int      lich_ok, option, fct;
    int      ran;
    uint8_t  l3[72];             /* VCALL bits being assembled from the SACCH superframe */
    int      sacch_mask;
    unsigned src, dst;
    int      grp, in_call;
    /* stats */
    uint32_t n_sync, n_fly, n_lich_ok, n_lich_bad, n_sacch_ok, n_sacch_bad;
    uint32_t n_facch_ok, n_facch_bad, n_hdr, n_term, n_vframes, n_late, n_early;
    uint32_t last_ok_t;
    uint32_t dec_cyc_max, stage_cyc_max[3];
    uint32_t (*tsc)(void);
    nxdn_voice_cb voice_cb;
    nxdn_call_cb  call_cb;
    void    *ctx;
} nxdn_rx_t;

void nxdn_rx_init(nxdn_rx_t *n, nxdn_voice_cb vcb, nxdn_call_cb ccb, void *ctx);
void nxdn_rx_process(nxdn_rx_t *n, const int16_t *x, int cnt);   /* 48 kHz discriminator samples */
int  nxdn_rx_service(nxdn_rx_t *n);      /* one decode stage; returns 1 if it did work */
void nxdn_rx_restart(nxdn_rx_t *n);

/* shared with nxdn_tx.c */
extern const uint8_t nxdn_scrambler[48];
/* interleave: de-interleaved bit i sits at frame bit offset + IL(i); punctured coded positions */
#define NXDN_SACCH_IL(i)    (5 * ((i) % 12) + (i) / 12)
#define NXDN_SACCH_PUNC(p)  ((p) % 6 == 5)          /* 72 -> 60 */
#define NXDN_FACCH_IL(i)    (9 * ((i) % 16) + (i) / 16)
#define NXDN_FACCH_PUNC(p)  ((p) % 4 == 1)          /* 192 -> 144 */
#define NXDN_OFS_LICH   20
#define NXDN_OFS_SACCH  36
#define NXDN_OFS_FACCH1 96
#define NXDN_OFS_FACCH2 240
int      nxdn_lich_parity(uint8_t lich);
uint8_t  nxdn_crc6(const uint8_t *bits, int n);     /* bits one per byte */
uint16_t nxdn_crc12(const uint8_t *bits, int n);

#endif
