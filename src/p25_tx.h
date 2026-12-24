/*
 * P25 Phase 1 (C4FM) voice transmitter for the TH-D74 DSP project:
 *   preamble (+3 -3 ..., as MMDVM) -> HDU -> LDU1, LDU2, ... -> TDU x n_term
 * HDU: MI 0, ALGID 0x80 (clear), KID 0, MFID 0, talkgroup (unit call: the target's low 16 bits, as MMDVMHost);
 *      RS(36,20,17) + Golay(18,6,8).
 * LDU1: group voice channel user LC (LCF 0x00, talkgroup, source ID) or unit-to-unit voice channel user (LCF 0x03,
 *       24-bit target, source ID); RS(24,12,13) + Hamming(10,6,3).
 * LDU2: encryption sync (MI 0, ALGID 0x80, KID 0); RS(24,16,9) + Hamming(10,6,3). Low speed data 0.
 * NID: NAC + DUID, BCH(63,16) + parity bit. Status symbols "10" (subscriber, inbound).
 * Each LDU's 9 IMBE frames are taken from the voice callback just before their slot goes out (latency about
 * one frame), FEC-encoded (imbe_enc.c), interleaved as MMDVMHost's IMBE_INTERLEAVE.
 *
 * Written from the MMDVMHost / DSD formats; independent of p25_rx.c, which decodes it.
 * Freestanding C99 (host + C674x).
 */
#ifndef P25_TX_H
#define P25_TX_H
#include <stdint.h>

#define P25_TX_NAC_DEFAULT 0x293     /* MMDVMHost default; a hotspot accepts only its own NAC */

enum { P25_TX_IDLE = 0, P25_TX_PRE, P25_TX_HDU, P25_TX_LDU, P25_TX_TERM, P25_TX_DONE };

/* fills d[88] (imbe_d order, one bit per char) with the next 20 ms IMBE frame */
typedef void (*p25_tx_voice_cb)(void *ctx, char d[88]);

typedef struct {
    /* configuration (set before p25_tx_start) */
    uint32_t src;            /* 24-bit source ID (the networks use DMR IDs) */
    uint32_t dst;            /* 16-bit talkgroup, or 24-bit unit ID (unit call) */
    int      unit;           /* 1 = unit-to-unit call (LC format 0x03), 0 = group call (0x00) */
    uint32_t nac;            /* 12 bits */
    int      n_pre;          /* preamble symbols */
    int      n_term;         /* TDUs at the end */
    float    amp;            /* output units for symbol +3 */
    p25_tx_voice_cb voice;
    void    *ctx;
    /* state */
    int      phase, count, stop_req, ldu2, live;
    int      duid;           /* data unit being sent (-1 = preamble) */
    int      nsym, sym, slot;
    uint8_t  D[210];         /* data bits of the current DU (sync, NID, body; no status symbols), MSB first */
    /* modulator */
    float    hist[9];
    int      sub;
    /* stats */
    uint32_t n_frames, n_vframes;
} p25_tx_t;

void p25_tx_start(p25_tx_t *t);
void p25_tx_stop(p25_tx_t *t);       /* finish the current LDU, then the TDUs, then DONE */
/* next transmitted dibit (01 = +3, 00 = +1, 10 = -1, 11 = -3), or -1 when the call is over */
int  p25_tx_next_dibit(p25_tx_t *t);
void p25_tx_render(p25_tx_t *t, int16_t *out, int n);

#endif
