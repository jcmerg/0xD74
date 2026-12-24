/* Speech AGC for the decoded digital voice (DMR, YSF, NXDN, P25, M17): a port of tcd's AGC (urfd-ng tcd/AGC.h). */
#ifndef AGC_H
#define AGC_H
#include <stdint.h>

void agc_reset(void);                  /* a new call: unity gain, levels learned again */
void agc_block(int16_t v[24]);         /* one 0.5 ms block at 48 kHz, in place */
void agc_stats(uint32_t w[6]);
void agc_level(int l);                 /* menu 650: 0 Low, 1 Normal (+8 dB over Low), 2 High (+14 dB) */
void agc_offset(float db);             /* the codec's output is this much hotter than AMBE+2's: the target follows */

#endif
