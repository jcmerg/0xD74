/* Pager hotspot: ring and retune state (pgst.h). */
#include "pgst.h"

void pgst_open(volatile uint32_t *hdr, const volatile uint32_t *dsp)
{
    hdr[0] = 0;
    hdr[1] = dsp[0]; hdr[2] = 0; hdr[3] = 0;          /* empty: wr = the DSP's rd (it sets rd = wr on the new gen) */
    hdr[4] = hdr[4] + 1u ? hdr[4] + 1u : 1u;
    hdr[0] = PGST_MAGIC;
}

int pgst_synced(const volatile uint32_t *hdr, const volatile uint32_t *dsp) { return dsp[3] == hdr[4]; }

void pgst_close(volatile uint32_t *hdr) { hdr[0] = 0; }

int pgst_pending(const volatile uint32_t *hdr, const volatile uint32_t *dsp)
{
    uint32_t n = hdr[1] - dsp[0];
    return n > PGST_SLOTS ? 0 : (int)n;                /* a stale rd after a DSP restart: treat as empty */
}

uint8_t pgst_space(const volatile uint32_t *hdr, const volatile uint32_t *dsp)
{
    return (uint8_t)(PGST_SLOTS - (uint32_t)pgst_pending(hdr, dsp));
}

int pgst_put(volatile uint32_t *hdr, const volatile uint32_t *dsp, volatile uint8_t *slots, const uint8_t *b)
{
    uint32_t wr = hdr[1], i;
    volatile uint8_t *s;
    if (!pgst_space(hdr, dsp)) return 5;
    s = slots + (wr % PGST_SLOTS) * PGST_BATCH;
    for (i = 0; i < PGST_BATCH; i++) s[i] = b[i];
    hdr[1] = wr + 1u;                                  /* after the data: the DSP reads wr first */
    return 0;
}

void pgst_end(volatile uint32_t *hdr) { hdr[2] = hdr[1]; }

void pgst_flush(volatile uint32_t *hdr) { if (hdr[1]) hdr[3] = hdr[1]; }   /* 0 = no flush (wr 0: nothing written) */

int pgt_clean(const uint8_t rec[0x28]) { return (rec[10] & ~0x04u) == 0 && (rec[9] >> 4) == PGT_MODE_FM; }

void pgt_start(pgt_t *t, uint32_t hz, uint32_t ms) { t->st = PGT_FQ; t->hz = hz; t->t0 = ms; }

int pgt_step(pgt_t *t, uint32_t band_hz, const uint8_t rec[0x28], uint32_t ms, uint8_t out_rec[0x28])
{
    int i;
    if (t->st != PGT_FQ && t->st != PGT_FO) return 0;
    if (band_hz == t->hz && pgt_clean(rec)) { t->st = PGT_READY; return 0; }
    if (ms - t->t0 >= PGT_TIMEOUT_MS) { t->st = PGT_FAIL; return 0; }
    if (t->st == PGT_FQ && band_hz == t->hz) {         /* frequency in place: tone, CTCSS, DCS, cross, reverse, shift off */
        for (i = 0; i < 0x28; i++) out_rec[i] = rec[i];
        out_rec[10] = (uint8_t)(rec[10] & 0x04u);
        if ((rec[9] >> 4) == PGT_MODE_NFM) out_rec[9] = (uint8_t)((rec[9] & 0x0Fu) | PGT_MODE_FM << 4);   /* NFM -> FM */
        t->st = PGT_FO;
        return 1;
    }
    return 0;
}
