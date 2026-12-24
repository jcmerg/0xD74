/* POCSAG pager transmitter (see pocsag_tx.h). Independent implementation of ITU-R M.584. */
#include "pocsag_tx.h"
#include "pocsag_rx.h"
#include "pocsag_num.h"

/* DSP: linked after all other code (src/dsp/link.cmd .pgtext), so it does not move the vocoders' code */
#ifdef __TI_COMPILER_VERSION__
#define PGT __attribute__((section(".pgtext")))
#else
#define PGT
#endif

#define EOT        0x04u

PGT static uint32_t digit(char c)                  /* a numeric page's 4-bit code */
{
    return c >= '0' && c <= '9' ? (uint32_t)(c - '0') : c == '-' ? 13u : c == ')' ? 14u : c == '(' ? 15u : 12u;
}

PGT int pocsag_tx_codewords(uint32_t ric, int func, const char *text, int len, uint32_t *cw, int max)
{
    static uint32_t slot[2 * 8 * 16];              /* codewords without syncs: up to 16 batches (static: the DSP calls
                                                      this from the TX callback, on a small stack) */
    int ns = 0, n = 0, i, nbits = 0, c, tlen = len, num = func == POCSAG_TX_NUM, w = num ? 4 : 7;
    if (num && !pocsag_numeric(text, len)) return -1;
    if (num) while (len % 5) len++;                /* whole codewords, spaces behind the text */
    uint32_t acc = 0;
    while (ns < 2 * (int)(ric & 7u)) slot[ns++] = POCSAG_IDLE;
    slot[ns++] = pocsag_bch_encode(((ric >> 3) & 0x3FFFFu) << 13 | ((uint32_t)func & 3u) << 11);
    for (i = 0; len && i < len + !num; i++) {      /* (len 0: tone only) the text, then EOT; 7 (4) bits LSB first, 20 per codeword */
        uint32_t ch = num ? digit(i < tlen ? text[i] : ' ') : i < len ? (uint8_t)text[i] & 0x7Fu : EOT;
        for (c = 0; c < w; c++) {
            acc = acc << 1 | (ch >> c & 1u);
            if (++nbits == 20) {
                if (ns >= (int)(sizeof slot / sizeof slot[0]) - 1) return -1;
                slot[ns++] = pocsag_bch_encode(0x80000000u | acc << 11); acc = 0; nbits = 0;
            }
        }
    }
    if (ns + 1 + 1 + 15 > (int)(sizeof slot / sizeof slot[0])) return -1;   /* tail: partial, idle, fill */
    if (nbits) slot[ns++] = pocsag_bch_encode(0x80000000u | acc << (11 + 20 - nbits));
    slot[ns++] = POCSAG_IDLE;
    while (ns % 16) slot[ns++] = POCSAG_IDLE;
    if (ns + ns / 16 > max) return -1;
    for (i = 0; i < ns; i++) {
        if (i % 16 == 0) cw[n++] = POCSAG_SYNC;
        cw[n++] = slot[i];
    }
    return n;
}

/* Latin-1 code of a German character -> DAPNET's 7-bit replacement */
PGT static char de_map(uint32_t u)
{
    switch (u) {
    case 0xC4: return '['; case 0xD6: return '\\'; case 0xDC: return ']';
    case 0xE4: return '{'; case 0xF6: return '|';  case 0xFC: return '}'; case 0xDF: return '~';
    default:   return u >= 0x20 && u < 0x7F ? (char)u : '?';
    }
}

PGT int pocsag_tx_text(const char *in, int n, char *out, int max)
{
    int i = 0, o = 0;
    while (i < n && o < max) {
        uint32_t b = (uint8_t)in[i++];
        if (b >= 0xC0 && i < n && ((uint8_t)in[i] & 0xC0) == 0x80) {      /* UTF-8 sequence */
            uint32_t u = b < 0xE0 ? (b & 0x1Fu) << 6 | ((uint8_t)in[i] & 0x3Fu) : 0x100;
            while (i < n && ((uint8_t)in[i] & 0xC0) == 0x80) i++;
            b = u;
        }
        out[o++] = de_map(b);                      /* Latin-1 or ASCII */
    }
    return o;
}

static const uint32_t bps[3] = { 512u, 1200u, 2400u };
static const int taps[3] = { 8, 8, 5 };

PGT void pocsag_mod_init(pocsag_mod_t *m, const uint32_t *cw, int ncw, int rate)
{
    int i;
    if (rate < 0 || rate > 2) rate = 1;
    m->cw = cw; m->ncw = ncw; m->rate = rate;
    m->nbits = POCSAG_TX_PREAMBLE + 32 * ncw; m->bit = 0;
    m->ph = 0; m->step = bps[rate];
    m->taps = taps[rate]; m->hi = 0; m->sum = 0; m->tail = taps[rate]; m->done = 0;
    m->mask = ncw > POCSAG_TX_CWBUF ? 0xFFFFFFFFu : POCSAG_TX_CWBUF - 1u;
    for (i = 0; i < POCSAG_TX_SHAPE; i++) m->hist[i] = 0;
}

PGT static float level(const pocsag_mod_t *m)          /* bit 1 = -1.0 */
{
    int b = m->bit, v;
    if (b < POCSAG_TX_PREAMBLE) v = !(b & 1);      /* 1010... */
    else { b -= POCSAG_TX_PREAMBLE; v = (int)(m->cw[(uint32_t)(b >> 5) & m->mask] >> (31 - (b & 31)) & 1u); }
    return v ? -1.0f : 1.0f;
}

PGT int pocsag_mod_render(pocsag_mod_t *m, float *out, int n)
{
    int k = 0;
    while (k < n && !m->done) {
        float x;
        if (m->bit < m->nbits) {
            x = level(m);
            m->ph += m->step;
            if (m->ph >= 48000u) { m->ph -= 48000u; m->bit++; }   /* exact: bit rate / 48 kHz */
        } else {
            x = 0.0f;                              /* let the filter settle back to the carrier */
            if (--m->tail <= 0) m->done = 1;
        }
        m->sum += x - m->hist[m->hi]; m->hist[m->hi] = x;
        if (++m->hi >= m->taps) m->hi = 0;
        out[k++] = m->sum / (float)m->taps;
    }
    return k;
}

PGT uint32_t pocsag_tx_ms(int ncw, int rate)
{
    if (rate < 0 || rate > 2) rate = 1;
    return ((uint32_t)(POCSAG_TX_PREAMBLE + 32 * ncw) * 1000u + bps[rate] - 1) / bps[rate];
}

PGT int pocsag_mod_left(const pocsag_mod_t *m)
{
    int b = m->bit - POCSAG_TX_PREAMBLE, done = b <= 0 ? 0 : b >> 5;   /* finished codewords */
    return m->ncw - done;
}

PGT int pocsag_mod_room(const pocsag_mod_t *m) { return POCSAG_TX_CWBUF - pocsag_mod_left(m); }

PGT void pocsag_mod_more(pocsag_mod_t *m, int n)
{
    if (n <= 0 || m->done || (m->ncw && m->bit >= m->nbits)) return;   /* the tail has begun */
    m->ncw += n; m->nbits += 32 * n; m->mask = POCSAG_TX_CWBUF - 1u;
}

PGT void pocsag_idle_batch(uint32_t out[17])
{
    int i;
    out[0] = 0x7CD215D8u;
    for (i = 1; i < 17; i++) out[i] = 0x7A89C197u;
}
