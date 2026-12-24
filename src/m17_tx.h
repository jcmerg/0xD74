/*
 * M17 voice transmitter for the TH-D74 DSP project:
 *   preamble (+3/-3) -> Link Setup Frame -> stream frames (LICH + FN + 2 x Codec2 3200 frames)
 *   -> End-of-Transmission marker
 * -> 4800 sym/s 4FSK, RRC (alpha 0.5) shaped 48 kHz baseband for the FM modulator.
 * Coding per the M17 spec (see m17.h); independent implementation. Freestanding C99.
 */
#ifndef M17_TX_H
#define M17_TX_H
#include <stdint.h>
#include "m17.h"

enum { M17_TX_IDLE = 0, M17_TX_PRE, M17_TX_LSF, M17_TX_STREAM, M17_TX_EOT, M17_TX_DONE };

/* fills c2[8] with the next 20 ms Codec2 3200 frame */
typedef void (*m17_tx_voice_cb)(void *ctx, uint8_t c2[8]);

typedef struct {
    /* configuration (set before m17_tx_start) */
    m17_lsf_t lsf;            /* dst, src, type filled by the caller; CRC is set by m17_tx_start */
    int      n_pre;           /* preamble frames (40 ms each) */
    int      n_lsf;           /* LSF frames (0 = 1). NB MMDVMHost decodes only the first LSF it hears; if that one fails
                                 its CRC it goes to late entry and ignores repeats */
    int      n_lead;          /* stream frames of Codec2 silence before the voice: a receiver that missed the LSF
                                 rebuilds it from 6 LICH chunks (240 ms) during these, so the first word survives */
    float    amp;             /* output units for symbol +3 */
    m17_tx_voice_cb voice;
    void    *ctx;
    /* state */
    int      phase, count, stop_req;
    uint16_t fn;
    int8_t   sym[M17_SYMS];   /* current frame's symbols */
    int      si;              /* next symbol, M17_SYMS = need a new frame */
    int      live;
    /* modulator */
    float    hist[9];
    int      sub;
    /* stats */
    uint32_t n_frames, n_vframes;
} m17_tx_t;

void m17_tx_start(m17_tx_t *t);
void m17_tx_stop(m17_tx_t *t);           /* the next stream frame is the last (FN bit 15), then EOT, then DONE */
/* build the next frame's 192 symbols (advances the state); returns its kind (M17_TX_*) */
int  m17_tx_next_frame(m17_tx_t *t, int8_t out[M17_SYMS]);
void m17_tx_render(m17_tx_t *t, int16_t *out, int n);

/* building blocks shared with tests: type-3 bits (368) -> 184 symbols (interleave, randomize, map) */
void m17_tx_type3_to_syms(const uint8_t t3[M17_PLD_BITS], int8_t out[M17_PLD_SYMS]);

#endif
