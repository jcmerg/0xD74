/*
 * NXDN48 (conventional, RDCH) transmitter for the TH-D74 DSP project: voice calls as
 * a mobile (inbound) station:
 *   preamble -> header frames (FACCH1 VCALL x2, SACCH idle, non-superframe) ->
 *   voice frames (SACCH superframe carrying VCALL, 4 x 72-bit AMBE+2) ->
 *   terminator frames (FACCH1 TX_REL x2)
 * -> 2400 sym/s 4FSK, RRC (alpha 0.2) shaped 48 kHz baseband for the FM modulator.
 *
 * Encoding is the inverse of nxdn_rx.c and follows G4KLX MMDVMHost (NXDNLICH,
 * NXDNSACCH, NXDNFACCH1, NXDNAudio, NXDNCRC; GPL-2.0-or-later); independent C rewrite.
 * Freestanding C99 (host + C674x).
 */
#ifndef NXDN_TX_H
#define NXDN_TX_H
#include <stdint.h>

#define NXDN_TX_FRAME_SYMS 192          /* 80 ms */

enum { NXDN_TX_IDLE = 0, NXDN_TX_PRE, NXDN_TX_HDR, NXDN_TX_VOICE, NXDN_TX_TERM, NXDN_TX_DONE };

/* fills d[49] (ambe_d bit order as DSD/mbelib) with the next 20 ms frame */
typedef void (*nxdn_tx_voice_cb)(void *ctx, char d[49]);

typedef struct {
    /* configuration (set before nxdn_tx_start) */
    unsigned src, dst;        /* 16-bit unit / group IDs */
    int      grp;             /* 1 = group call */
    int      ran;             /* radio access number 0..63 */
    int      n_pre;           /* preamble symbols (multiple of 12 recommended) */
    int      n_hdr, n_term;   /* header / terminator frames */
    float    amp;             /* output units for symbol +3 */
    nxdn_tx_voice_cb voice;
    void    *ctx;
    /* state */
    int      phase, count, sf, stop_req;
    uint8_t  frame[48];       /* current frame bits (MSB first) */
    int      sym;             /* next symbol of the frame, NXDN_TX_FRAME_SYMS = need a new one */
    int      live;
    /* modulator */
    float    hist[9];
    int      sub;
    /* stats */
    uint32_t n_frames, n_vframes;
} nxdn_tx_t;

void nxdn_tx_start(nxdn_tx_t *t);
void nxdn_tx_stop(nxdn_tx_t *t);     /* finish the current frame, then terminators, then DONE */
/* build the next frame (advances the call state); returns its kind (NXDN_TX_*) */
int  nxdn_tx_next_frame(nxdn_tx_t *t, uint8_t out[48]);
void nxdn_tx_render(nxdn_tx_t *t, int16_t *out, int n);

#endif
