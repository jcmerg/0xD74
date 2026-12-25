/* DAPNET's Skyper formats (DAPNET Core SkyperProtocol): rubric names (RIC 4512), rubric news (RIC 4520), time (RIC 2504) */
#ifndef DAPNET_H
#define DAPNET_H
#include <stdint.h>

#define DAPNET_RIC_NAME  4512u
#define DAPNET_RIC_NEWS  4520u
#define DAPNET_RIC_TIME  2504u
#define DAPNET_RUBRICS   95                     /* rubric numbers 1..95 (header byte R + 0x1F printable) */
#define DAPNET_SLOTS     10                     /* news slots 1..10 per rubric */

/* "1", R + 0x1F, "*", name bytes + 1 -> name length, -1 invalid */
int dapnet_rubric_name(const char *t, int n, int *rubric, char *name, int max);
/* R + 0x1F, N + 0x20, text bytes + 1 -> text length, -1 invalid */
int dapnet_rubric_news(const char *t, int n, int *rubric, int *slot, char *text, int max);
/* a rubric page as PAGES.CSV shows it: news "41/3: text", name "41: name" -> length, -1 = not one, write it as received */
int dapnet_csv(uint32_t ric, const char *t, int n, char *out, int max);
/* "HHmmss   ddMMyy" (1..3 spaces) -> {yy, MM, dd, HH, mm, ss}; 0 ok, -1 invalid */
int dapnet_time(const char *t, int n, uint8_t ymdhms[6]);
#endif
