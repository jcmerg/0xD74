/*
 * DMR (ETSI TS 102 361) receiver core for the TH-D74 DSP project.
 * Input: FM-discriminator samples, 48 kHz, int16 (any block size, e.g. 24).
 * Output: callback per 72-bit AMBE+2 voice frame (already de-interleaved
 * into the [4][24] ambe_fr layout, as DSD/mbelib).
 *
 * Freestanding C99: no malloc, no libm, no stdio -> builds for host and C674x.
 */
#ifndef DMR_RX_H
#define DMR_RX_H
#include <stdint.h>

#define DMR_SPS        10            /* samples per symbol at 48 kHz */
#define DMR_RB         2048          /* sample history ring (power of 2); max look-back ~1600 incl. decode deferral */
#define DMR_MAXPEND    16
#define DMR_MAXAUX     3             /* extra sync patterns (other 4800 sym/s modes: YSF, M17, P25) */

/* 1 = the link control's bit errors are repaired with its Hamming codes. Off: host experiment (test/rx_gain_test.c),
   its cost on the DSP is not measured */
#ifndef DMR_FEC
#define DMR_FEC 0
#endif
#ifndef DMR_FEC_ROW7
#define DMR_FEC_ROW7 1               /* wrong bits tolerated in the embedded LC's parity row */
#endif

#define DMR_YAT(rx, tt) ((rx)->y[(uint32_t)(tt) & (DMR_RB - 1)])

typedef void (*dmr_voice_cb)(void *ctx, char ambe_fr[4][24], int burst /*0=A..5=F*/, int frame /*0..2*/);
/* a data header, rate 1/2 or rate 3/4 block (data type 6, 7, 8): the burst's bits, one per byte; payload 0..97 and 118..215 */
typedef void (*dmr_data_cb)(void *ctx, int dt, const unsigned char *bits);
typedef void (*dmr_event_cb)(void *ctx, int kind, uint32_t t, float corr, float gain, float rms_err);
/* full Link Control from a Voice LC Header (dt 1) or Terminator with LC (dt 2), RS(12,9) verified */
typedef void (*dmr_lc_cb)(void *ctx, int dt, int flco, int fid, uint32_t dst, uint32_t src);

/* extra sync pattern detected: t = sample time of its last symbol (best sample phase),
   sign = +1 normal / -1 inverted, c2 = normalised correlation squared */
typedef void (*dmr_aux_cb)(void *ctx, uint32_t t, int sign, float c2);

enum { DMR_EV_SYNC_VOICE = 1, DMR_EV_SYNC_DATA = 2, DMR_EV_VOICE_BURST = 3, DMR_EV_SUPERFRAME_END = 4 };

typedef struct {
    uint32_t due;        /* sample time at which all needed samples exist */
    uint32_t ts;         /* expected time of last sync-field symbol */
    int16_t  search;     /* +/- timing search (samples) */
    int8_t   burst;      /* 0 = A (has sync), 1..5 = B..F (flywheel), -1 = data burst */
    int8_t   used;
    int8_t   ms;         /* the sync that started it: 0 BS-sourced, 1 MS-sourced */
    uint32_t sf;         /* superframe id */
    int8_t   have_lv;    /* g,b valid */
    float    g, b;       /* symbol scale / offset from the superframe's sync */
    int8_t   st, d;      /* voice burst: 1 = timing (d samples) and levels found, the symbols are next */
} dmr_pend_t;

typedef struct {
    float    xin[256];           /* raw input ring for the FIR, mirrored (i, i+128) */
    float    ph[DMR_SPS][48];    /* per-phase symbol rings (mirrored) for the sync correlator */
    /* running window sums per phase (sum, sum of squares): [0] the last 24 symbols, [1 + a] aux pattern a's length.
       Updated with each new symbol in double (a float residual after a loud symbol leaves the window would look
       like variance during silence), recomputed exactly once per 24 symbols */
    double   ph_s[DMR_SPS][1 + DMR_MAXAUX], ph_q[DMR_SPS][1 + DMR_MAXAUX];
    float    y[DMR_RB];          /* matched-filter output ring */
    uint32_t t;                  /* number of filtered samples produced */
    /* sync peak tracking */
    int      trk;
    float    trk_best;
    uint32_t trk_t;
    int      trk_sign;
    int      trk_ms;
    /* pending burst decodes */
    dmr_pend_t pend[DMR_MAXPEND];
    /* stats */
    uint32_t n_sync_voice, n_sync_data, n_voice_bursts, n_frames;
    uint32_t n_lc_ok, n_lc_bad;
    uint8_t  emb[2][128];            /* embedded LC fragments of voice bursts B..E, as received (4 x 32 bits), per slot */
    int      emb_n[2];               /* fragments collected, -1 = wait for a first one */
    uint32_t emb_t[2];               /* time of the slot's last fragment (its place on the 60 ms grid) */
    uint32_t n_elc_ok, n_elc_bad;
    dmr_lc_cb lc_cb;
    dmr_data_cb data_cb;
    int      busy;               /* set when a burst decode ran in the last process() call */
    int      sync_only;          /* 1 = count syncs only, never schedule burst decodes (probe use) */
    int      allow_decode;       /* caller token: 0 = defer due burst decodes to a later call */
    /* automatic input polarity: "voice" syncs repeating at 60 ms on one slot are
       really data/idle syncs seen inverted */
    float    pol;                /* +1 / -1 applied to the input */
    int      inv_score, inv_run;
    uint32_t pos_ts[2], neg_ts[2];   /* last two same-sign sync times (both slots) */
    int      pos_n, neg_n;
    int      pol_ok;             /* the last syncs prove pol: data syncs closer than a superframe, or voice syncs a superframe apart */
    int      pol_n;              /* how much of that was seen in a row (dmr_rx.c pol_proof) */
    uint32_t n_pol_flips;
    /* multi-mode front end: extra sync patterns correlated on the same matched-filter
       output (right-aligned in 24 taps, zero-mean, zero padded) */
    int      n_aux;
    float    aux_sym[DMR_MAXAUX][24];
    float    aux_thr2e[DMR_MAXAUX];  /* thr^2 * pattern energy */
    float    aux_ien[DMR_MAXAUX];    /* 1 / pattern energy */
    int      aux_head[DMR_MAXAUX];   /* 24 - pattern length */
    float    aux_ilen[DMR_MAXAUX];   /* 1 / pattern length */
    int      aux_trk[DMR_MAXAUX], aux_sign[DMR_MAXAUX];
    float    aux_best[DMR_MAXAUX];
    uint32_t aux_t[DMR_MAXAUX];
    dmr_aux_cb aux_cb[DMR_MAXAUX];
    uint8_t  aux_on[DMR_MAXAUX];     /* 0 = pattern not correlated (caller sets per channel mode) */
    void    *aux_ctx[DMR_MAXAUX];
    int      dmr_off;                /* 1 = DMR sync detection disabled (front end only) */
    /* CACH TACT of the burst whose sync was seen last (downlink only): tc = 1 -> that burst is TS2 */
    uint32_t cach_ts;            /* sample time of that burst's last sync symbol */
    int      cach_tc;
    int      cach_new;           /* set on every parity-checked TACT; the caller clears it */
    int      cach_sure;          /* that TACT came with pol_ok. Inverted, all its bits flip, the parity still holds and TS1 and TS2 swap */
    uint32_t n_cach_ok, n_cach_bad;
    uint32_t lc_ts;              /* sample time (last sync symbol) of the data burst whose LC lc_cb reports */
    int      lc_so;              /* that LC's service options (bit 2, 0x04: OVCM, open voice channel mode) */
    /* colour code: from the slot type of data bursts and the EMB of voice bursts B..F. Both timeslots of a carrier
       share it. cc_want >= 0: voice and link control of any other colour code are dropped (the caller sets it) */
    int      cc_want;            /* -1 = any */
    int      cc_rx;              /* received colour code, -1 = unknown */
    int      cc_alt;             /* a different one seen once (two in a row change cc_rx) */
    uint32_t cc_t;               /* sample time it was last confirmed */
    uint32_t n_cc_drop;          /* bursts dropped for it */
#ifdef DBG_SMS
    uint16_t dg[4];              /* data bursts read: slot type not readable, CSBK (3), header / blocks (6-8), others */
#endif
    uint32_t (*tsc)(void);       /* optional cycle counter for profiling */
    uint32_t dec_cyc_max;        /* worst burst-decode cycles */
    dmr_voice_cb voice_cb;
    dmr_event_cb event_cb;
    void    *ctx;
} dmr_rx_t;

void dmr_rx_init(dmr_rx_t *rx, dmr_voice_cb vcb, dmr_event_cb ecb, void *ctx);
void dmr_rx_process(dmr_rx_t *rx, const int16_t *x, int n);
void dmr_rx_restart(dmr_rx_t *rx);   /* after skipping input (idle band) */
/* a clean 33-byte burst from an MMDVM host (terminal mode): voice (burst 0 = A .. 5 = F) -> voice_cb; a data burst
   (voice = 0) with an LC header / terminator -> lc_cb */
void dmr_rx_bits(dmr_rx_t *rx, const uint8_t b[33], int voice, int burst);
/* register an extra sync pattern (symbols +-3/+-1, oldest first, len <= 24); returns its index (aux_on[]), -1 on error */
int  dmr_rx_add_sync(dmr_rx_t *rx, const signed char *sym, int len, float thr, dmr_aux_cb cb, void *ctx);

#endif
