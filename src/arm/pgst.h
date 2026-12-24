/*
 * Pager hotspot: the ARM side of the POCSAG batch ring in
 * shared RAM (src/dsp/hook.c ps_*) and the retune check after the host's SET_FREQ. No stock calls: host-testable.
 *   hdr  0x80001140: magic "PGST", wr, end, flush, gen (ARM; gen: changes with every open)
 *   dsp  0x80001180: rd, DSP ms clock, last flush applied, gen seen (DSP; it sets rd = wr on a new gen)
 *   slots 0x800011C0: 8 x 68 bytes
 */
#ifndef PGST_H
#define PGST_H
#include <stdint.h>

#define PGST_MAGIC 0x50475354u
#define PGST_SLOTS 8u
#define PGST_BATCH 68u

void    pgst_open(volatile uint32_t *hdr, const volatile uint32_t *dsp);     /* magic on, ring empty (wr = rd) */
void    pgst_close(volatile uint32_t *hdr);                                   /* magic off */
int     pgst_synced(const volatile uint32_t *hdr, const volatile uint32_t *dsp); /* the DSP saw this open */
int     pgst_put(volatile uint32_t *hdr, const volatile uint32_t *dsp, volatile uint8_t *slots, const uint8_t *b);  /* 0, 5 full */
uint8_t pgst_space(const volatile uint32_t *hdr, const volatile uint32_t *dsp);   /* free slots 0..8 */
int     pgst_pending(const volatile uint32_t *hdr, const volatile uint32_t *dsp); /* batches not yet taken */
void    pgst_end(volatile uint32_t *hdr);                                     /* the host's SET_MODE 0 */
void    pgst_flush(volatile uint32_t *hdr);                                   /* drop what the DSP has not taken */

/* retune after SET_FREQ: frequency via the stock FQ event (the caller posts it), then tone / CTCSS / DCS / cross /
   reverse / shift off via the stock FO event with out_rec */
enum { PGT_NONE, PGT_FQ, PGT_FO, PGT_READY, PGT_FAIL };
typedef struct { uint8_t st; uint32_t hz, t0; } pgt_t;
#define PGT_TIMEOUT_MS 1000u
#define PGT_MODE_FM  0u                         /* band record +9 high nibble (as CAT MD): 0 FM, 6 NFM (seen on the radio) */
#define PGT_MODE_NFM 6u
int  pgt_clean(const uint8_t rec[0x28]);                                      /* FM, simplex, no tone */
void pgt_start(pgt_t *t, uint32_t hz, uint32_t ms);
/* -> 1: post FO with out_rec; t->st is the new state */
int  pgt_step(pgt_t *t, uint32_t band_hz, const uint8_t rec[0x28], uint32_t ms, uint8_t out_rec[0x28]);
#endif
