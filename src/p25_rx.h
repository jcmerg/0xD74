/*
 * P25 Phase 1 (C4FM) voice receiver for the TH-D74 DSP project.
 *
 * Runs on the DMR receiver's front end (same 4800 sym/s RRC matched filter and sample ring, see dmr_rx.h): the
 * 48-bit frame sync is registered as an extra correlator pattern; after a sync the data unit's symbols are
 * sliced as they arrive (level fit from the all-outer-symbol sync, refitted per 36-symbol status block), the NID
 * is validated against the BCH(63,16,23) code (any NAC), and then, per DUID:
 *   LDU1 / LDU2: 9 IMBE 7200x4400 frames (de-interleaved to imbe_fr[8][23] as DSD/mbelib, FEC in imbe.c), handed out
 *                one per service call as their symbols arrive; LDU1 Link Control (Hamming(10,6) hex words:
 *                LCF, talkgroup, source); LDU2 encryption ALGID (not 0x80 = encrypted: voice muted);
 *   TDU / TDULC: end of call.
 * Status symbols (every 36th frame symbol) are skipped. A missed sync is bridged on the 864-symbol LDU grid when
 * the NID at the expected position decodes (or, in a call, by the LDU1/LDU2 alternation), up to 3 LDUs.
 * Frame layout from TIA-102.BAAA (as G4KLX MMDVMHost and DSD implement it); this is an
 * independent C implementation.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef P25_RX_H
#define P25_RX_H
#include <stdint.h>
#include "dmr_rx.h"

#define P25_SYNC_SYMS 24
#define P25_LDU_SYMS  864            /* 180 ms */
#define P25_MAX_BODY  (P25_LDU_SYMS - P25_SYNC_SYMS)

enum { P25_HDU = 0x0, P25_TDU = 0x3, P25_LDU1 = 0x5, P25_TSDU = 0x7, P25_LDU2 = 0xA, P25_PDU = 0xC, P25_TDULC = 0xF };

/* one 20 ms IMBE frame: 88 data bits (imbe_d bit order as DSD/mbelib) after FEC, errs = corrected bits (> 5: repeat) */
typedef void (*p25_voice_cb)(void *ctx, const char d[88], int errs);
/* kind 0 = Link Control (LDU1; lcf 0x00 group: dst = TG, 0x03 unit-to-unit: dst = target ID), 2 = end of call */
typedef void (*p25_call_cb)(void *ctx, int kind, int lcf, uint32_t src, uint32_t dst, int nac);

/* 1 = a Link Control with bit errors is repaired with its Reed-Solomon parity. Off: host experiment
   (test/rx_gain_test.c), its cost on the DSP is not measured */
#ifndef P25_RS
#define P25_RS 0
#endif

typedef struct {
    dmr_rx_t *fe;
    int      aux;                    /* our index in fe->aux_on[] */
    /* data unit being collected */
    int      active;
    uint32_t ts;                     /* sample time of the last sync symbol */
    float    g, c;                   /* level fit (g < 0: inverted) */
    float    start_c2;
    int      nsym, want;             /* symbols after the sync collected / needed (0 = NID pending) */
    int      fly;                    /* this DU was started by the flywheel (no sync seen) */
    uint8_t  dib[P25_MAX_BODY];      /* sliced dibits after the sync (status symbols included) */
    float    bs_y, bs_sy, bs_ss, bs_s1;   /* level refit sums over the current 36-symbol block */
    float    tm_e, tm_q;             /* symbol timing: early/late error over the block, normaliser */
    int      bs_n;
    /* decode progress of this DU */
    int      duid, nac, nid_dist, nid_done;
    int      next_imbe, lc_done, es_done;   /* lc_done: 1 = done, 2 = waits for the parity words (P25_RS) */
    /* call state */
    int      in_call, encrypted, enc_vote, last_duid, call_nac;
    uint32_t expect;                 /* expected sample time of the next sync's last symbol */
    int      fly_run;
    uint32_t lc_src, lc_dst; int lc_lcf, lc_seen;
    /* stats */
    uint32_t n_sync, n_nid_ok, n_nid_bad, n_nid_guess, n_fly, n_ldu1, n_ldu2, n_hdu, n_tdu, n_tdulc, n_other;
    uint32_t n_imbe, n_imbe_errs, n_lc_ok, n_lc_bad, n_enc, n_overrun, n_tadj;
    uint32_t last_ok_t;              /* front-end time of the last valid NID */
    p25_voice_cb voice_cb;
    p25_call_cb  call_cb;
    void    *ctx;
} p25_rx_t;

/* registers the P25 sync on fe (after dmr_rx_init); returns the aux index (fe->aux_on[]), -1 on error */
int  p25_rx_init(p25_rx_t *p, dmr_rx_t *fe, p25_voice_cb vcb, p25_call_cb ccb, void *ctx);
/* after each dmr_rx_process(fe, ...): collect and slice the symbols that have arrived (light) */
void p25_rx_block(p25_rx_t *p);
/* one decode step (NID / one IMBE frame / LC); returns 1 if it did work */
int  p25_rx_service(p25_rx_t *p);
void p25_rx_restart(p25_rx_t *p);

#endif
