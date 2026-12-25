/*
 * POCSAG pager receiver for the TH-D74 DSP project.
 *
 * Input: 48 kHz FM-discriminator samples (2FSK, +-4.5 kHz NRZ). Chain:
 *   5-sample boxcar -> 9.6 kHz, slow DC tracker ->
 *   three bit slicers in parallel (512 / 1200 / 2400 bit/s): integrate-and-dump
 *   with a zero-crossing DPLL -> 32-bit shift register ->
 *   frame sync codeword 0x7CD215D8 (either polarity, <= 2 bit errors) ->
 *   batches of 16 codewords, BCH(31,21) + parity, up to 2 errors corrected ->
 *   address (RIC = 18 address bits << 3 | frame) / message codewords ->
 *   numeric (4-bit BCD) or alphanumeric (7-bit ASCII) text.
 * The protocol follows ITU-R M.584; independent implementation.
 *
 * Freestanding C99 (host + C674x).
 */
#ifndef POCSAG_RX_H
#define POCSAG_RX_H
#include <stdint.h>

#define POCSAG_TEXT_MAX 120
#define POCSAG_NRATES   3          /* 512, 1200, 2400 bit/s */

typedef struct {
    uint32_t ric;                  /* 21-bit receiver identity code */
    int      func;                 /* function bits 0..3 */
    int      rate;                 /* 0 = 512, 1 = 1200, 2 = 2400 bit/s */
    int      numeric;              /* text decoded as numeric (BCD) */
    int      errs;                 /* corrected bit errors */
    int      bad;                  /* uncorrectable codewords inside the message */
    int      len;
    char     text[POCSAG_TEXT_MAX + 1];
} pocsag_msg_t;

typedef void (*pocsag_msg_cb)(void *ctx, const pocsag_msg_t *m);

typedef struct {
    /* bit slicer */
    float    phase, step, acc, prev;
    uint32_t sr;                   /* last 32 bits, newest in bit 0 */
    int      nbits;
    /* codeword framing */
    int      synced, inv;          /* in a batch; inverted polarity */
    int      cw_bits, cw_index;    /* bits into the current codeword, codeword index in the batch (0..15) */
    uint32_t cw;
    int      missed_syncs;
    /* message being assembled */
    int      in_msg;
    uint32_t ric;
    int      func, errs, bad, ncw, addr_errs, batch_bad;
    int      nb;                   /* payload bits so far */
    /* the text, made as the codewords come (all of it at the page's end took 22k cycles in one block) */
    int      ch, chn;              /* character being received, its bits so far */
    int      n, junk, end;         /* characters, implausible ones, 1 = NUL / ETX / EOT seen */
    char     text[POCSAG_TEXT_MAX + 1];
    /* stats */
    uint32_t n_sync, n_cw, n_corr, n_bad, n_msg, n_drop;
} pocsag_slicer_t;

typedef struct {
    int      dec_n;                /* boxcar position 0..4 */
    float    dec_acc;
    float    dc;
    int      dc_init;
    pocsag_slicer_t sl[POCSAG_NRATES];
    pocsag_msg_t msg;              /* last completed message (callback argument) */
    pocsag_msg_cb cb;
    void    *ctx;
} pocsag_rx_t;

void pocsag_rx_init(pocsag_rx_t *p, pocsag_msg_cb cb, void *ctx);
void pocsag_rx_process(pocsag_rx_t *p, const int16_t *x, int n);
void pocsag_rx_restart(pocsag_rx_t *p);

/* shared with the test signal generator */
#define POCSAG_SYNC 0x7CD215D8u
#define POCSAG_IDLE 0x7A89C197u
uint32_t pocsag_bch_encode(uint32_t cw);   /* fills BCH check bits 10..1 and even parity bit 0 */

#endif
