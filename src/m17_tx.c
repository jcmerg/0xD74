/*
 * M17 voice transmitter, see m17_tx.h.
 */
#include "m17_tx.h"
#include "m17_rrc.h"
#include "k5.h"

#ifndef M17_TX_COLD
#ifdef __TMS320C6X__
#define M17_TX_COLD __attribute__((section(".ddrtext"), noinline))
#else
#define M17_TX_COLD
#endif
#endif

static uint8_t t3[M17_PLD_BITS], cin[260], cout[520];

static void sync_syms(uint16_t w, int8_t *o)
{
    int i;
    for (i = 0; i < 8; i++) o[i] = (int8_t)m17_sym((w >> (14 - 2 * i)) & 3);
}

void m17_tx_type3_to_syms(const uint8_t *in, int8_t *out)
{
    int i;
    for (i = 0; i < M17_PLD_SYMS; i++) {
        int b1 = in[m17_intrl(2 * i)] ^ m17_rand_bit(2 * i);
        int b0 = in[m17_intrl(2 * i + 1)] ^ m17_rand_bit(2 * i + 1);
        out[i] = (int8_t)m17_sym(b1 << 1 | b0);
    }
}

/* convolutional code + puncturing: nbits input bits (+ 4 flush) -> out_len punctured bits */
M17_TX_COLD static void conv_punct(const uint8_t *bits, int nbits, uint8_t *out, int out_len, int lsf)
{
    int i, k = 0;
    for (i = 0; i < nbits; i++) cin[i] = bits[i];
    for (i = 0; i < 4; i++) cin[nbits + i] = 0;
    k5_encode(cin, nbits + 4, cout);
    for (i = 0; i < 2 * (nbits + 4) && k < out_len; i++)
        if (lsf ? m17_p1(i) : m17_p2(i)) out[k++] = cout[i];
}

static void bytes_to_bits(const uint8_t *b, int nbytes, uint8_t *bits)
{
    int i;
    for (i = 0; i < nbytes * 8; i++) bits[i] = (uint8_t)((b[i >> 3] >> (7 - (i & 7))) & 1);
}

M17_TX_COLD int m17_tx_next_frame(m17_tx_t *t, int8_t out[M17_SYMS])
{
    static uint8_t bits[260];
    int kind = t->phase, i;
    switch (kind) {
    case M17_TX_PRE:
        for (i = 0; i < M17_SYMS; i++) out[i] = (int8_t)((i & 1) ? -3 : 3);
        if (++t->count >= t->n_pre) { t->count = 0; t->phase = M17_TX_LSF; }
        break;
    case M17_TX_LSF:
        sync_syms(M17_SYNC_LSF, out);
        bytes_to_bits((const uint8_t *)&t->lsf, 30, bits);
        conv_punct(bits, 240, t3, M17_PLD_BITS, 1);
        m17_tx_type3_to_syms(t3, out + 8);
        if (++t->count >= (t->n_lsf > 0 ? t->n_lsf : 1)) { t->count = 0; t->phase = M17_TX_STREAM; t->fn = 0; }
        break;
    case M17_TX_STREAM: {
        uint8_t lich[6], pl[18];
        uint16_t fn = t->fn;
        if (t->stop_req) fn |= 0x8000u;
        sync_syms(M17_SYNC_STR, out);
        m17_lich_chunk(&t->lsf, t->fn % 6, lich);
        m17_lich_encode(lich, t3);
        pl[0] = (uint8_t)(fn >> 8); pl[1] = (uint8_t)fn;
        for (i = 0; i < 16; i++) pl[2 + i] = 0;
        if (t->fn < t->n_lead || !t->voice) {
            static const uint8_t sil[8] = { 0x01, 0x00, 0x09, 0x43, 0x9C, 0xE4, 0x21, 0x08 };   /* Codec2 3200 silence */
            for (i = 0; i < 8; i++) { pl[2 + i] = sil[i]; pl[10 + i] = sil[i]; }
        } else { t->voice(t->ctx, pl + 2); t->voice(t->ctx, pl + 10); }
        t->n_vframes += 2;
        bytes_to_bits(pl, 18, bits);
        conv_punct(bits, 144, t3 + 96, M17_PLD_BITS - 96, 0);
        m17_tx_type3_to_syms(t3, out + 8);
        t->fn = (uint16_t)((t->fn + 1) & 0x7FFF);
        if (fn & 0x8000u) t->phase = M17_TX_EOT;
        break;
    }
    case M17_TX_EOT:
        for (i = 0; i < M17_SYMS; i += 8) sync_syms(M17_SYNC_EOT, out + i);
        t->phase = M17_TX_DONE;
        break;
    default:
        return M17_TX_DONE;
    }
    t->n_frames++;
    return kind;
}

void m17_tx_render(m17_tx_t *t, int16_t *out, int n)
{
    float g = t->amp * (10.0f / 3.0f);
    int i, j;
    for (i = 0; i < n; i++) {
        float acc = 0, y;
        if (t->sub == 0) {
            float s = 0;
            for (j = 8; j > 0; j--) t->hist[j] = t->hist[j - 1];
            if (t->phase != M17_TX_IDLE) {
                if (t->si >= M17_SYMS) {
                    if (t->phase == M17_TX_DONE) t->live = 0;
                    else { m17_tx_next_frame(t, t->sym); t->si = 0; t->live = 1; }
                }
                if (t->si < M17_SYMS) s = (float)t->sym[t->si++];
                if (t->si >= M17_SYMS && t->phase == M17_TX_DONE) t->live = 0;
            }
            t->hist[0] = s;
        }
        for (j = 0; j < 9 && t->sub + 10 * j < M17_RRC_NTAPS; j++) acc += m17_rrc_taps[t->sub + 10 * j] * t->hist[j];
        y = acc * g;
        out[i] = (int16_t)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
        if (++t->sub == 10) t->sub = 0;
    }
}

M17_TX_COLD void m17_tx_start(m17_tx_t *t)
{
    int i;
    m17_lsf_set_crc(&t->lsf);
    t->phase = t->n_pre > 0 ? M17_TX_PRE : M17_TX_LSF;
    t->count = 0; t->stop_req = 0; t->fn = 0;
    t->si = M17_SYMS; t->live = 0; t->sub = 0;
    for (i = 0; i < 9; i++) t->hist[i] = 0;
    t->n_frames = 0; t->n_vframes = 0;
}

M17_TX_COLD void m17_tx_stop(m17_tx_t *t)
{
    t->stop_req = 1;
    if (t->phase == M17_TX_PRE || t->phase == M17_TX_LSF) {
        /* nothing sent yet that a receiver could follow: still send the LSF + one (last) stream frame */
    }
}
