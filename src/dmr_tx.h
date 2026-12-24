/*
 * DMR (ETSI TS 102 361) transmitter core for the TH-D74 DSP project:
 * MS-sourced bursts (wake-up CSBK, Voice LC header, voice superframes with
 * embedded LC, terminator) -> 4FSK symbols -> RRC-shaped 48 kHz baseband for
 * the FM modulator.
 *
 * Burst layouts follow ETSI TS 102 361-1 as implemented by G4KLX MMDVMHost
 * (BPTC19696, DMRSlotType/Golay2087, DMREMB/QR1676, DMREmbeddedData, RS129,
 * DMRCSBK; GPL-2.0-or-later); AMBE+2 FEC/interleave is the inverse of mbelib /
 * DSD (see dmr_rx.c). Independent C rewrite.
 *
 * Timing: the stream is cut into 30 ms units of 144 symbols (12 guard + 132
 * burst). dup = 2 sends every burst in two consecutive units, so whatever
 * slot phase a duplex hotspot picks, one copy lands in TS2 (and one in TS1)
 * without the radio ever hearing the downlink. dup = 1 sends one burst per
 * 60 ms (other unit silent), as a simplex/DMO MS does.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef DMR_TX_H
#define DMR_TX_H
#include <stdint.h>

#define DMR_TX_UNIT_SYMS 144
#define DMR_TX_GUARD     12

enum { DMR_TX_IDLE = 0, DMR_TX_WAKE, DMR_TX_HDR, DMR_TX_VOICE, DMR_TX_TERM, DMR_TX_DONE };

/* fills d[49] (ambe_d bit order as DSD/mbelib, one bit per char) with the next 20 ms frame */
typedef void (*dmr_tx_voice_cb)(void *ctx, char d[49]);

typedef struct {
    /* configuration (set before dmr_tx_start) */
    uint32_t src, dst;
    int      flco;           /* 0 = group call, 3 = unit to unit */
    int      svc;            /* LC service options (0; tests: 0x04 OVCM) */
    int      cc;             /* colour code 0..15 */
    int      dup;            /* 1 or 2 (see above) */
    int      n_wake, n_hdr, n_term;
    int      bs_sync;        /* test only: BS-sourced syncs instead of MS */
    int      csbko;          /* wake-up CSBK opcode (0 = 0x38 BS_Dwn_Act; 0x3D = preamble, does not wake a hotspot) */
    int      tag;            /* measurement only: nonzero -> wake CSBK bytes 2,3 = tag, bal */
    int      bal;            /* see dmr_tx_wake_sum(): chosen so the burst's mean symbol level is ~0 */
    float    amp;            /* output units for symbol +3 (DC-equivalent) */
    dmr_tx_voice_cb voice;
    void    *ctx;
    /* state */
    int      phase, count, vburst, stop_req;
    uint8_t  lc[9];
    uint8_t  emb[128];       /* embedded LC, column-packed, one bit per byte */
    uint8_t  burst[33];      /* current burst (packed, MSB first) */
    int      unit_sym;       /* symbol index within the current 30 ms unit */
    int      unit_dup;       /* copy index of the current burst */
    int      unit_live;      /* current unit carries a burst */
    int      shift_syms;     /* dup 1: silent symbols inserted after the wake-up. A duplex hotspot starts its slot clock a
                                fixed delay after the wake CSBK that activated it; this places our bursts inside one of its
                                slots (which one, and how cleanly, depends on that delay: 144 symbols = one slot) */
    int      pre_syms;       /* silent symbols before the first burst (phase against a downlink already heard) */
    int      hold;           /* silent symbols still to insert */
    /* modulator */
    float    hist[9];
    int      sub;            /* sample phase within the symbol, 0..9 */
    /* stats */
    uint32_t n_bursts, n_vframes, n_units;
    uint8_t  ctl;            /* MMDVM control byte of `burst` (0x41 LC header, 0x42 terminator, 0x43 CSBK, 0x20 voice
                                sync, 0x01..0x05 voice B..F): MMDVM terminal mode sends the bursts to the host */
} dmr_tx_t;

void dmr_tx_start(dmr_tx_t *t);
void dmr_tx_stop(dmr_tx_t *t);      /* finish: terminator bursts, then DONE */
/* build the next burst (advances the call state); returns its kind (DMR_TX_*) or DMR_TX_DONE */
int  dmr_tx_next_burst(dmr_tx_t *t, uint8_t *out);
/* render n baseband samples (48 kHz) */
int  dmr_tx_wake_sum(dmr_tx_t *t, int bal);
void dmr_tx_render(dmr_tx_t *t, int16_t *out, int n);

/* building blocks (exposed for tests) */
void dmr_tx_ambe72(const char d[49], uint8_t *burst, int frame);   /* frame 0..2 into a voice burst */
void dmr_ambe72_bits(const char d[49], char out[72]);              /* channel bit order (also NXDN) */

#endif
