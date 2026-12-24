/* Real-time AMBE+2 (3600x2450) and IMBE voice output for the TH-D74 DSP.
 * xombe decode and synthesis in steps, rendered just-in-time:
 * 4 samples @ 8 kHz per 0.5 ms block, upsampled x6 to 48 kHz. */
#ifndef VOC_H
#define VOC_H
#include <stdint.h>

void voc_init(void);
void voc_push_frame(char fr[4][24]);
void voc_push_params(const char d[49], int errs);   /* 49 decoded bits (YSF/NXDN) */
void voc_hold_start(void);              /* before a push: streams that come several frames at once */
void voc_push_imbe(const char d[88], int errs);     /* 88 IMBE data bits (P25 Phase 1, after imbe_ecc) */
/* One 0.5 ms block. heavy_busy != 0 forbids a frame prepare in this block
 * (another heavy job already ran). Fills out48[24]; returns 1 if voice active. */
int  voc_block(int16_t out48[24], int heavy_busy);
int  voc_is_imbe(void);                              /* the frames playing are IMBE (P25), not AMBE+2 */

typedef struct {
    uint32_t frames_in, frames_prepared, frames_silent, underruns, errs2_sum;
    uint32_t prep_cycles_max;            /* decode stage */
    uint32_t setup_cycles_max;           /* oscillator setup stage */
    uint32_t stage_max[3];               /* dec1 (ECC), dec2 (params), dec3 (enhance+header) */
    uint32_t starts;                     /* playback (re)starts */
} voc_stats_t;
extern voc_stats_t voc_stats;
extern uint32_t (*voc_tsc)(void);         /* optional cycle counter */

/* host test hooks */
void voc_test_frame(char fr[4][24], float out[160]);
extern int voc_test_deterministic;

#endif
