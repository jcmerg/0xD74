/*
 * Yaesu System Fusion (YSF / C4FM) receiver for the TH-D74 DSP project.
 *
 * Runs on the DMR receiver's front end (same 4800 sym/s RRC matched filter
 * and sample ring, see dmr_rx.h): the YSF frame sync is registered as an
 * extra correlator pattern; after a sync the frame's 460 remaining symbols
 * are sampled from the ring as they arrive, then decoded in one go:
 *   FICH (Viterbi K=5 r1/2, Golay(24,12) x4, CRC-CCITT) ->
 *   header/terminator DCH (callsigns) or V/D mode 2 ("DN") DCH + 5 x VCH
 *   (49-bit AMBE+2 parameters, triple-repetition protected part).
 * Frame format and codes follow G4KLX MMDVMHost (YSFFICH.cpp, YSFPayload.cpp,
 * YSFConvolution.cpp, GPL-2.0-or-later); this is an independent C rewrite.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef YSF_RX_H
#define YSF_RX_H
#include <stdint.h>
#include "dmr_rx.h"

#define YSF_SYMS      480        /* symbols per frame (100 ms) */
#define YSF_SYNC_SYMS 20

/* one 20 ms voice frame: 49 AMBE+2 parameter bits (ambe_d bit order as DSD/mbelib) */
typedef void (*ysf_voice_cb)(void *ctx, const char d[49], int errs);
/* VW (voice FR mode): an IMBE frame's 88 data bits after its FEC (as P25), errs = corrected bits */
typedef void (*ysf_imbe_cb)(void *ctx, const char d[88], int errs);
/* callsign info: kind 0 = header, 1 = V/D2 in-call (late entry), 2 = terminator;
   src/dst are 10 chars, space padded (not NUL terminated); either may be NULL */
typedef void (*ysf_call_cb)(void *ctx, int kind, const char *src, const char *dst, int dgid);

/* 1 = soft-decision Viterbi for the FICH and the data channel (callsigns). Off: host experiment (test/rx_gain_test.c),
   its cost on the DSP is not measured */
#ifndef YSF_SOFT
#define YSF_SOFT 0
#endif

typedef struct {
    dmr_rx_t *fe;                /* front end owning the sample ring */
    /* frame being collected */
    int      active;
    uint32_t ts;                 /* sample time of the last sync symbol */
    float    g, c;               /* level fit from the sync (g < 0: inverted) */
    float    start_c2;           /* sync quality of the frame being collected */
    int      nsym;               /* payload symbols collected (0..460) */
    float    sv[YSF_SYMS - YSF_SYNC_SYMS];
    int      ready;              /* complete frame waiting for ysf_rx_service() */
    uint32_t ready_ts;
    /* decode is split over blocks: 0 = idle, 1 = DCH pending, 2 = voice pending, 3 = FICH decode pending,
       4 = VW voice pending (one IMBE frame per call, vw_j next) */
    int      stage, want_voice, vw_j;
    uint8_t  frame[120];         /* sliced frame being decoded: sync(5) FICH(25) payload(90) */
#if YSF_SOFT
    uint8_t  soft[2 * (YSF_SYMS - YSF_SYNC_SYMS)];   /* soft bits of the symbols after the sync (k5.h) */
#endif
    /* flywheel over missed syncs */
    uint32_t expect;
    int      fly_ok, fly_run;
    int      on_grid;            /* frame being collected started on the expected grid */
    int      last_vd2, assumed_run;   /* last_vd2: the call is voice (V/D mode 2 or VW), FICH loss is bridged */
    /* last FICH */
    uint8_t  fich[6];
    int      fi, dt, fn, ft, dgid;
    char     src[10], dst[10];
    int      have_src;
    /* stats */
    uint32_t n_sync, n_fly, n_fich_ok, n_fich_bad, n_hdr, n_term, n_vd2, n_vw, n_other_dt;
    uint32_t n_csd_ok, n_csd_bad, n_vframes, n_vch_errs, n_assumed;
    uint32_t last_ok_t;          /* front-end time of the last good FICH */
    uint32_t dec_cyc_max;        /* worst single ysf_rx_service() call (one stage) */
    uint32_t stage_cyc_max[3];   /* per stage: FICH, DCH, voice */
    uint32_t (*tsc)(void);
    ysf_voice_cb voice_cb;
    ysf_imbe_cb  imbe_cb;        /* VW voice; set after ysf_rx_init (0: VW is not played) */
    ysf_call_cb  call_cb;
    void    *ctx;
} ysf_rx_t;

/* registers the YSF sync on fe (call after dmr_rx_init) */
int  ysf_rx_init(ysf_rx_t *y, dmr_rx_t *fe, ysf_voice_cb vcb, ysf_call_cb ccb, void *ctx);
/* after each dmr_rx_process(fe, ...): collect symbols that have arrived */
void ysf_rx_block(ysf_rx_t *y);
/* decode one stage of a completed frame (FICH / DCH / voice, one per call);
   returns 1 if it did work (heavy) */
int  ysf_rx_service(ysf_rx_t *y);
void ysf_rx_restart(ysf_rx_t *y);

#endif
