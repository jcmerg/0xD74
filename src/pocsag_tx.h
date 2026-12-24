/*
 * POCSAG pager transmitter for the TH-D74 DSP project: one alphanumeric page as 48 kHz FM baseband.
 *
 * pocsag_tx_codewords: ITU-R M.584 codeword stream after the preamble: batches of the sync codeword + 16 codewords,
 *   the address codeword in frame RIC & 7 (func: function bits 0..3 = sub-RIC A..D; D is the usual one for text), 7-bit ASCII LSB first with EOT
 *   (func POCSAG_TX_NUM: a numeric page on A, text as pocsag_num.h allows, 4 bits LSB first, filled up with spaces;
 *   len 0: a tone-only page, the address alone), BCH(31,21)
 *   + even parity, idle fill, at least one idle codeword after the message.
 * pocsag_mod_*: 576 preamble bits 1010..., then the codewords MSB first, NRZ 2-FSK, bit 1 = -1.0 (the lower frequency),
 *   +-1.0 = +-4.5 kHz, a short moving average as shaping.
 * pocsag_tx_text: text for a pager: umlauts as DAPNET maps them, other characters outside 0x20..0x7E as '?'.
 *
 * Independent implementation. Freestanding C99 (host + C674x).
 */
#ifndef POCSAG_TX_H
#define POCSAG_TX_H
#include <stdint.h>

#define POCSAG_TX_PREAMBLE 576
#define POCSAG_TX_NUM      4           /* func: a numeric page (function bits 0); 0..3 are text */
#define POCSAG_TX_SHAPE    8           /* moving-average taps at 48 kHz (max., fewer at 2400 bit/s) */
#define POCSAG_TX_CWBUF    64          /* stream: circular codeword buffer (cw[] given to pocsag_mod_init holds 64) */

int pocsag_tx_codewords(uint32_t ric, int func, const char *text, int len, uint32_t *cw, int max);
int pocsag_tx_text(const char *in, int n, char *out, int max);

typedef struct {
    const uint32_t *cw;
    int      ncw, rate, nbits, bit;    /* rate 0 = 512, 1 = 1200, 2 = 2400 bit/s; bits sent */
    uint32_t ph, step;                 /* bit phase in 1/48000 bit, + bit rate per sample */
    float    hist[POCSAG_TX_SHAPE], sum;
    int      hi, taps, tail, done;
    uint32_t mask;                     /* codeword index mask: CWBUF - 1, or all ones for a one-shot page > CWBUF */
} pocsag_mod_t;

void     pocsag_mod_init(pocsag_mod_t *m, const uint32_t *cw, int ncw, int rate);
int      pocsag_mod_render(pocsag_mod_t *m, float *out, int n);   /* samples written; 0 when done */
uint32_t pocsag_tx_ms(int ncw, int rate);                          /* air time incl. preamble */
/* stream: n more codewords, already written at cw[(ncw + i) & (CWBUF - 1)], join the stream (only while left > 0 or
   still in the preamble; ignored once the tail has begun) */
void     pocsag_mod_more(pocsag_mod_t *m, int n);
int      pocsag_mod_room(const pocsag_mod_t *m);                   /* codewords that may be written over (finished) */
int      pocsag_mod_left(const pocsag_mod_t *m);                   /* codewords not yet finished */
void     pocsag_idle_batch(uint32_t out[17]);                      /* sync + 16 idle codewords */

#endif
