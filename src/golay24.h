/*
 * Golay(24,12) decoder shared by YSF (FICH) and M17 (LICH): Golay(23,12), generator 0xC75 (as MMDVM's tables),
 * plus an even-parity bit. One 2048-entry syndrome table (8 KB). Freestanding C99 (host + C674x).
 */
#ifndef GOLAY24_H
#define GOLAY24_H
#include <stdint.h>

void golay24_init(void);
/* cw24: 12 data bits (23..12), 11 check bits, parity (bit 0). Returns the 12 data bits; *errs = corrected
   bits in the 23-bit part (parity bit ignored, as YSF) */
unsigned golay24_data(uint32_t cw24, int *errs);
/* strict: corrected bits incl. the parity bit, -1 if more than 3 (as an exact weight<=3 decoder) */
int      golay24_strict(uint32_t cw24, uint16_t *data12);

#endif
