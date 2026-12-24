#ifndef POS_H
#define POS_H
#include <stdint.h>
#define POS_LAT_MAX 54000000                    /* 90 degrees in 1/10000 minutes */
#define POS_LON_MAX 108000000
/* shared RAM, ARM writes only: magic, YSF DT1 + DT2 (20 bytes), M17 META (14 bytes, 2 zero), sum of the 9 words */
#define POSB      ((volatile uint32_t *)0x80001E00u)                       /* uncached here; hook.c POS_ADDR */
#define POS_MAGIC 0x49534F50u                   /* "POSI" */
int  pos_parse_rmc(const char *s, int hide, int32_t *lat, int32_t *lon);   /* 1/10000 minutes; 0 = no valid position */
void pos_ysf(int32_t lat, int32_t lon, uint8_t o[20]);
void pos_m17(int32_t lat, int32_t lon, uint8_t o[14]);
void pos_keyup(void);
void pos_tick(void);
#endif
