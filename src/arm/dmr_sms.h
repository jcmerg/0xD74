/* Text messages over DMR (Motorola TMS over confirmed packet data, as BrandMeister's text service uses it): coding of the
   bursts, packets, acknowledgements and retries. No hardware here: the radio's side is pager_tx.c and ui.c, the test
   src/test/dmr_sms_test.c. */
#ifndef DMR_SMS_H
#define DMR_SMS_H
#include <stdint.h>

#define DS_BURSTS  24                           /* the longest packet of ours (67 characters: header + 12 blocks) and room */
#define DS_TEXT    160                          /* characters kept of a received text; a longer one ends in "..." */
typedef struct { uint8_t dt, b[25]; } ds_burst_t;       /* data type, the burst's 196 payload bits, MSB first */

/* addressee "DM<radio ID>", or "D" and 8 digits (9 characters, NUL or space filled) -> 1 */
int  ds_addr(const uint8_t *a, uint32_t *id);
/* a received data burst (data type 6, 7 or 8), now in ms; ch: band << 2 | slot (0 = not known); ans: 0 = came in on a band we
   do not transmit on, no acknowledgements for it */
void ds_rx(uint32_t now, uint32_t me, int ch, int ans, int dt, const uint8_t b[25]);
/* often: starts what is due */
void ds_tick(uint32_t now, uint32_t me);
/* something is under way or due: ds_tick must go on being called */
int  ds_busy(void);
/* a key-up of ours is to be expected at once: an acknowledgement is due or a packet on the air, or one is coming in. Not: another
   try, when nobody answers, and a text of ours that waits for a free channel */
int  ds_answering(void);
/* send a text: 0 = queued, 1 = one is still on its way */
int  ds_send(uint32_t now, uint32_t dst, const char *text, int n);
/* the packet given to ds_air is over: 0 = it went out, DS_LATER = not begun (the user's PTT), else it failed */
#define DS_LATER 5
void ds_air_done(uint32_t now, int res);

/* the radio's side: put a packet on the air with n_pre preambles, 1 = started; a text has come; how our text ended */
int  ds_air(const ds_burst_t *b, int n, int n_pre, uint32_t dst);
void ds_text(uint32_t src, const char *t, int n);
void ds_report(uint32_t dst, int ok);

void ds_bptc_enc(const uint8_t in[12], uint8_t out[25]);
int  ds_bptc_dec(const uint8_t in[25], uint8_t out[12]);        /* 1 = all checks right (after correction) */
void ds_t34_enc(const uint8_t in[18], uint8_t out[25]);
int  ds_t34_dec(const uint8_t in[25], uint8_t out[18]);         /* bit errors corrected */
uint32_t ds_crc9(const uint8_t *d, int n, uint32_t serial);
/* confirmed packet with one UDP datagram, rate 3/4 -> bursts, 0 = too long */
int  ds_confirmed(uint32_t dst, uint32_t src, uint32_t ns, int first, uint32_t port, uint32_t ip_id, const uint8_t *p, int n, ds_burst_t *o);
#endif
