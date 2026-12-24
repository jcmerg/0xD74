/*
 * POCSAG pages sent from the radio.
 *
 * An APRS message to "PG<RIC>" (Reply on a received page, a new message, or Re-send in the list), with a letter A..D
 * behind it for the sub-RIC (function bits 0..3; none = D; a 7-digit RIC then without the G, "P1234567B": the field has
 * 9 characters), goes out once as an
 * alphanumeric POCSAG page (letter N: a numeric page on A, digits only, without the callsign;
 * letter T: a tone-only page, the text A..D is its sub-RIC) to that RIC instead of APRS:
 *   UI task, bl @ 0xC007D2F2 (c007de88, the only builder of a sent-message record) -> pg_msg_new;
 *            bl @ 0xC003A094 (c007d3d6, re-send a stored record)                  -> pg_msg_resend.
 *     The record goes into the list already acknowledged ('*', no message number): stock never retries it and never
 *     transmits it as APRS. The page job goes to the DSP (shared RAM 0x80001D00, src/dsp/hook.c px_*); if the band of
 *     the last received page is not the operation band, the A/B key is posted (it toggles; no retune).
 *   DSP-control task, cmd 0x69 from the DSP (callerid.c) -> pager_dsp: {KEY} presses PTT through the stock key flow
 *     (as walk.c / mmdvm.c) once the page band is the operation band and the radio is idle; {DONE, result} releases
 *     it (result != 0: the deny beep). The DSP is the timer: no key-up within 2.5 s, a DV key-up, or a TX that ends
 *     under the page all end in DONE. pager_poll (every other DSP message) toggles the band back once the TX is over.
 * Refused with the deny beep, no record: another page still running, the page band not FM / NFM, MMDVM terminal / hotspot
 * mode, the radio transmitting.
 * Text: "MYCALL: text" with menu 654 On (default), the bare text with Off; bit rate: menu 653.
 */
#include <stdint.h>
#include "../pocsag_num.h"

/* "PG" + 1..7 digits, "PG" + 2..7 digits + A..D (one digit: PG5B is a Dutch callsign, RIC 5 is PG05B) or "P" + 7 digits + A..D, the rest of the 9-character addressee NUL or space:
   RIC 1..2097151, function 0..3 -> 1 (no letter: 3 = D); the letter N, a numeric page on A: -> 2, function 0; T, a tone-only page: -> 3 (the text picks the sub-RIC, pager_tone) */
int pager_addr(const uint8_t *a, uint32_t *ric, uint32_t *func)
{
    uint32_t v = 0;
    int i = 2, k = 2, r = 1;
    if (a[0] != 'P') return 0;
    if (a[1] >= '0' && a[1] <= '9') i = k = 1;
    else if (a[1] != 'G') return 0;
    while (i < 9 && a[i] >= '0' && a[i] <= '9') { v = v * 10u + (uint32_t)(a[i] - '0'); i++; }
    if (i == k) return 0;
    *func = 3;
    if (i < 9 && i - k >= 2 && a[i] >= 'A' && a[i] <= 'D') *func = (uint32_t)(a[i++] - 'A');
    else if (i < 9 && i - k >= 2 && a[i] == 'N') { *func = 0; i++; r = 2; }
    else if (i < 9 && i - k >= 2 && a[i] == 'T') { i++; r = 3; }
    else if (k == 1) return 0;
    if (k == 1 && i != 9) return 0;             /* "P": only the 7-digit form, not a callsign */
    for (; i < 9; i++) if (a[i] && a[i] != ' ') return 0;
    if (v < 1u || v > 2097151u) return 0;
    *ric = v;
    return r;
}

/* tone-only page: the text is the sub-RIC's letter alone (the message screen sends no empty text) -> 0..3, else -1 */
int pager_tone(const char *t, int n)
{
    int i, c = n > 0 ? t[0] & ~0x20 : 0;
    for (i = 1; i < n && t[i]; i++) if (t[i] != ' ') return -1;
    return c >= 'A' && c <= 'D' ? c - 'A' : -1;
}

#ifndef PAGER_HOST_TEST

#define PJ             ((volatile uint32_t *)0x80001D00u)  /* job for the DSP (hook.c PG_ADDR), uncached here */
#define PJ_MAGIC       0x50475458u                          /* "PGTX" */
#define PJ_TEXT        100
#define PJ_KEYMARK     30                                   /* word: our key-up's seq (hook.c px_keymark) */
#define PJ_STATUS      31                                   /* word: the DSP's seq << 8 | result */
#define OP_BAND        (*(volatile uint8_t *)0xC235ABB5u)  /* operation (PTT) band: 0 = A, 1 = B */
#define BAND_CLASS(b)  (*(volatile uint8_t *)(0xC235D3C8u + (b) * 0x14u + 2u))   /* 0 FM, 1 NFM, 2 DR, 3 DV, 4.. SSB/CW/AM */
#define TXING(u)       (PTT_STATE(u) == 2)                  /* 1 = receive (seen on the radio), 2 = TX on */
#define PTT_STATE(u)   (*(volatile uint8_t *)(0xC235D6B4u + (u) * 8u + 4u))     /* radio unit 1 = A, 2 = B */
#define KEYREC_PTT     (*(volatile uint8_t *)0xC235A221u)  /* key flow: last state of key 0x19 */
#define MSG_DONE       ((void (*)(void))0xc001ada1u)
#define MSG_UI_ALLOC   ((int (*)(uint32_t, uint32_t, void **))0xc001c649u)
#define MSG_SEND_UI    ((void (*)(uint32_t, void *))0xc001c4f3u)
#define REC_TEMPLATE   ((const uint8_t *)0xc007f284u)
#define REC_STAMP      ((void (*)(uint8_t *))0xc007f7f5u)
#define LIST_ADD       ((int (*)(const uint8_t *))0xc007c869u)               /* 0 = stored */
#define LIST_NOTIFY    ((void (*)(void))0xc0025579u)
#define REC_BY_IDX     ((void (*)(uint8_t *, uint32_t))0xc007ca55u)   /* rec, list slot (as c007d3d6 reads it) */
#define MY_CALL        ((void (*)(char *))0xc004c999u)                        /* 0x1200 + 0x1206, not terminated */
#define ORIG_NEW       ((int (*)(const uint8_t *, const char *, const char *, void *))0xc007de89u)
#define ORIG_RESEND    ((int (*)(uint32_t, void *))0xc007d3d7u)
#define EV_AB_KEY      0x21021302u                                            /* UI: A/B key (c008d9ac, toggles) */
#define AB_TOGGLE      ((void (*)(void *, void *))0xc008d9adu)    /* the A/B key's handler (msg unused, UI ctx) */

void inject_ptt(int state);                     /* walk.c */
void arm_trail(uint32_t code, uint32_t a, uint32_t b);   /* walk.c: crash trail (CRASHLOG builds) */
#define PSTATE()       ((uint32_t)PTT_STATE(1) | (uint32_t)PTT_STATE(2) << 8 | (uint32_t)OP_BAND << 16)
void stock_beep(uint8_t id);                    /* walk.c */
extern uint8_t walk_beep_deny;
extern uint8_t mmdvm_term, mmdvm_hot;           /* mmdvm.c */
uint32_t pgrate_get(void);                      /* menu.c: 653, 0 = 512, 1 = 1200, 2 = 2400 */
uint32_t pgcall_get(void);                      /* menu.c: 654 */
int pager_rx_band = -1;                         /* ui.c: band of the last page received (0 = A), -1 none yet */

enum { PJ_IDLE, PJ_ARMED, PJ_KEYED, PJ_RESTORE, PJ_SETUP };
static volatile uint8_t pj_state, pj_band, pj_toggled, pj_stream;   /* pj_stream: the job is the pager hotspot's */
static volatile uint8_t pj_fm;                  /* the page band was switched NFM -> FM for this page (back after it) */
int pghot_set_mode(int band, uint8_t mode);     /* pghot.c: stock-FO-style mode change of a VFO band (UI task), 1 = done */
void pghot_job_end(uint8_t res);                /* pghot.c */
void pghot_poll(void);
int pghot_key_ok(void);

/* PJ_IDLE -> PJ_SETUP with interrupts off: the UI task (a page from the list), the Com task and the DSP-control task
   (the hotspot) may start a job at the same time. ARM code: Thumb has no mrs / msr. */
__attribute__((target("arm"), noinline)) static int pj_claim(void)
{
    uint32_t c, t;
    int ok;
    __asm__ volatile("mrs %0, cpsr\n\torr %1, %0, #0xC0\n\tmsr cpsr_c, %1" : "=r"(c), "=r"(t) :: "memory");
    ok = pj_state == PJ_IDLE;
    if (ok) pj_state = PJ_SETUP;
    __asm__ volatile("msr cpsr_c, %0" :: "r"(c) : "memory");
    return ok;
}
static uint32_t pj_seq, pj_keyreq;
static char pj_text[PJ_TEXT];                   /* the page as sent, for PAGES.CSV (ui.c page_csv) */
static int pj_len, pj_rate, pj_func;
static uint32_t pj_ric;
static volatile uint8_t pj_full;                /* the sent page got no list entry: 1 on the air, 2 sent, tell the user */
static char pj_to[9];
void list_full_note(const char to[9]);          /* ui.c */
void ui_wake_dsp(void);                         /* pghot.c */
void page_csv(int band, int rate, uint32_t ric, int func, const char *type, int bad, const char *text, int n);
static void *pj_ctx;                            /* the UI ctx (as the A/B key handler gets it), from our UI hooks */

static void ab_key(void)                        /* post the A/B key to the UI (it toggles the operation band) */
{
    uint8_t *q = 0;
    MSG_UI_ALLOC(0x1a, 4 + 0xc, (void **)&q);
    MSG_DONE();
    if (!q || q == (uint8_t *)-1) return;
    *(uint16_t *)q = 0x10; *(uint16_t *)(q + 2) = (uint16_t)(EV_AB_KEY >> 20); *(uint32_t *)(q + 4) = EV_AB_KEY;
    *(uint16_t *)(q + 8) = 0; *(uint16_t *)(q + 10) = 4;
    q[12] = q[13] = q[14] = q[15] = 0;
    MSG_SEND_UI(0x1a, q); MSG_DONE();
}

/* refused: deny beep, 0x7F (the UI shows the send as failed) */
static int refuse_(uint32_t why) { arm_trail(0x27, why, PSTATE()); stock_beep(walk_beep_deny); return 0x7F; }
#define refuse() refuse_(__LINE__)

/* checks, job to the DSP, band switch; 0 = started. addr: pager_addr's result (2 = a numeric page, 3 = tone only) */
static int page_start(uint32_t ric, uint32_t func, int addr, const char *text, int tlen, void *ctx)
{
    char t[PJ_TEXT];
    int n = 0, i;
    uint32_t w[(PJ_TEXT + 3) / 4];
    /* no page received since power-on: the operation band if it is FM / NFM, else the other band */
    int band = pager_rx_band >= 0 ? pager_rx_band & 1 : BAND_CLASS(OP_BAND & 1) <= 1 ? OP_BAND & 1 : (OP_BAND & 1) ^ 1;
    if (BAND_CLASS(band) > 1 || mmdvm_term || mmdvm_hot || TXING(1) || TXING(2) || (addr == 2 && !pocsag_numeric(text, tlen)) || (addr == 3 && pager_tone(text, tlen) < 0) || !pj_claim())
        return refuse();
    pj_stream = 0; pj_full = 0;
    if (addr == 3) { func = (uint32_t)pager_tone(text, tlen); tlen = 0; }
    if (addr == 1 && pgcall_get()) {                         /* "MYCALL: ", the callsign without its SSID (as DAPNET) */
        char c[12];
        for (i = 0; i < 12; i++) c[i] = 0;
        MY_CALL(c);
        for (i = 0; i < 10 && c[i] && c[i] != ' ' && c[i] != '-'; i++) t[n++] = c[i];
        if (n) { t[n++] = ':'; t[n++] = ' '; }
    }
    for (i = 0; i < tlen && text[i] && n < PJ_TEXT; i++) t[n++] = text[i];
    for (i = 0; i < (int)(sizeof w / 4); i++) w[i] = 0;
    for (i = 0; i < n; i++) { pj_text[i] = t[i]; w[i >> 2] |= (uint32_t)(uint8_t)t[i] << (8 * (i & 3)); }
    pj_ric = ric; pj_func = (int)func; pj_rate = (int)pgrate_get(); pj_len = n;
    pj_seq = (PJ[1] + 1u) & 0xFFu;              /* never the seq the DSP saw last (also after a reboot of the ARM) */
    if (!pj_seq) pj_seq = 1;
    PJ[0] = 0;                                  /* the DSP reads the whole job: no magic while it changes */
    PJ[PJ_KEYMARK] = 0;
    PJ[2] = ric | (func ^ 3u) << 24 | (addr == 2 ? 1u << 26 : 0); PJ[3] = (uint32_t)pj_rate; PJ[4] = (uint32_t)n;
    for (i = 0; i < (int)(sizeof w / 4); i++) PJ[5 + i] = w[i];
    PJ[1] = pj_seq;
    pj_band = (uint8_t)band;
    pj_toggled = 0;
    if ((OP_BAND & 1) != band) {                /* the page band becomes the operation band (UI task: as the A/B key) */
        arm_trail(0x20, band, PSTATE());
        pj_ctx = ctx;
        AB_TOGGLE(0, ctx);
        arm_trail(0x21, band, PSTATE());
        if ((OP_BAND & 1) != band) { pj_state = PJ_IDLE; return refuse(); }
        pj_toggled = 1;
    }
    /* POCSAG wants the full FM deviation: an NFM VFO band goes to FM for the page (the PTT waits for it) and back */
    pj_fm = BAND_CLASS(band) == 1 && pghot_set_mode(band, 0) ? 1 : 0;
    pj_state = PJ_ARMED; pj_keyreq = 0;
    PJ[0] = PJ_MAGIC;
    return 0;
}

/* bl @ 0xC007D2F2: c007de88(addressee[9], text, reply id, ctx) */
int pg_msg_new(const uint8_t *a, const char *text, const char *rid, void *ctx)
{
    static uint8_t rec[0x80];
    uint32_t ric, func;
    int i, r, ad = pager_addr(a, &ric, &func);
    if (!ad) return ORIG_NEW(a, text, rid, ctx);
    for (i = 0; i < 0x80; i++) rec[i] = REC_TEMPLATE[i];
    rec[0] = 0x1D;                              /* sent message */
    for (i = 0; i < 9; i++) rec[1 + i] = a[i] ? a[i] : ' ';
    for (i = 0x0A; i < 0x12; i++) rec[i] = 0;   /* no message number: no ack can match it */
    rec[0x12] = '*';                            /* acknowledged: stock never retries it */
    REC_STAMP(rec);
    for (i = 0; i < 0x43; i++) rec[0x21 + i] = 0;
    for (i = 0; i < 0x43 && text[i]; i++) rec[0x21 + i] = (uint8_t)text[i];
    if ((r = page_start(ric, func, ad, text, 0x43, ctx)) != 0) return r;
    if (LIST_ADD(rec) == 0) LIST_NOTIFY();
    else {                                      /* the list is full: say so once the page is out (pager_ui_note) */
        for (i = 0; i < 9; i++) pj_to[i] = (char)rec[1 + i];
        pj_full = 1;
    }
    return 0;
}

/* bl @ 0xC003A094: c007d3d6(list slot, ctx), Re-send of a stored record */
int pg_msg_resend(uint32_t idx, void *ctx)
{
    static uint8_t rec[0x80];
    uint32_t ric, func;
    int ad = 0;
    REC_BY_IDX(rec, idx);
    if (rec[0] == 0x1D) ad = pager_addr(rec + 1, &ric, &func);
    if (!ad) return ORIG_RESEND(idx, ctx);
    return page_start(ric, func, ad, (const char *)rec + 0x21, 0x43, ctx);
}

static void pj_done(uint8_t res)
{
    if (pj_state == PJ_KEYED) inject_ptt(0);
    if (pj_state == PJ_ARMED || pj_state == PJ_KEYED) {
        if (pj_stream) pghot_job_end(res);      /* the PC sends, not the user: no deny beep */
        else if (res) stock_beep(walk_beep_deny);
        else page_csv(pj_band, pj_rate, pj_ric, pj_func, "sent", 0, pj_text, pj_len);
        if (pj_full) pj_full = !res && !pj_stream ? 2 : 0;
        pj_state = (pj_toggled || pj_fm) ? PJ_RESTORE : PJ_IDLE;
        if (pj_full) ui_wake_dsp();
    }
}

/* pager hotspot (pghot.c, Com / DSP-control task): a stream job on the PTT band (no A/B switch: there is no UI request
   to take a context from); 0 started, 2 refused (not band A in FM / NFM, not the MMDVM hotspot mode), 5 busy */
int pager_hot_start(void)
{
    int band = OP_BAND & 1;
    if (BAND_CLASS(band) > 1 || band != 0 || !mmdvm_hot) return 2;   /* band A of the MMDVM hotspot, retuned to FM */
    if (TXING(1) || TXING(2) || !pj_claim()) return 5;
    if (!pghot_key_ok()) { pj_state = PJ_IDLE; return 5; }   /* not the hotspot mode, the band moved: not now */
    pj_stream = 1; pj_fm = 0;
    pj_seq = (PJ[1] + 1u) & 0xFFu;
    if (!pj_seq) pj_seq = 1;
    PJ[0] = 0;
    PJ[PJ_KEYMARK] = 0;
    PJ[2] = 0; PJ[3] = 1u | 0x100u; PJ[4] = 0;   /* RIC 0, 1200 bit/s, stream (hook.c PS_STREAM) */
    PJ[1] = pj_seq;
    pj_band = (uint8_t)band; pj_toggled = 0; pj_keyreq = 0;
    pj_state = PJ_ARMED;
    PJ[0] = PJ_MAGIC;
    arm_trail(0x29, band, PSTATE());
    return 0;
}

void pager_hot_abort(void) { if (pj_stream) pj_done(4); }   /* DSP-control task (pghot_poll) */
int pager_hot_idle(void) { return pj_state == PJ_IDLE; }

/* DSP-control task: cmd 0x69 {op, result, seq, DSP state} */
void pager_dsp(const volatile uint8_t *d)
{
    if (d[2] != (uint8_t)pj_seq) return;
    if (d[0] == 1) {                            /* KEY */
        arm_trail(0x22, pj_state | d[3] << 8, PSTATE());
        /* pressed, but the DSP still has no key-up after 0.5 s: the press was lost (e.g. the radio task was still
           switching bands): release and press again */
        if (pj_state == PJ_KEYED && ++pj_keyreq >= 10u && !TXING(1) && !TXING(2)) {
            inject_ptt(0); pj_keyreq = 0; pj_state = PJ_ARMED;
            return;
        }
        if (pj_state == PJ_ARMED && pj_stream && !pghot_key_ok()) { pj_done(4); return; }   /* hotspot mode left, band moved */
        if (pj_state == PJ_ARMED && (OP_BAND & 1) == pj_band && !TXING(1) && !TXING(2) && (!pj_fm || BAND_CLASS(pj_band) == 0)) {
            if (KEYREC_PTT) inject_ptt(0);      /* key record still "pressed" (a TOT): resync, as mmdvm.c */
            PJ[PJ_KEYMARK] = pj_seq;            /* this key-up is the page (any other one is not) */
            inject_ptt(1);
            pj_state = PJ_KEYED;
        }
    } else if (d[0] == 2) { if (pj_state == PJ_ARMED || pj_state == PJ_KEYED) arm_trail(0x28, d[1], PSTATE()); pj_done(d[1]); }
}

/* every other DSP message (callerid.c): a DONE the mailbox lost (the DSP's status word has it too) */
void sd_rubric_tick(void);                      /* sdlook.c */
void pager_poll(void)
{
    pghot_poll();
    sd_rubric_tick();
    if ((pj_state == PJ_ARMED || pj_state == PJ_KEYED) && (PJ[PJ_STATUS] >> 8 & 0xFFu) == pj_seq)
        pj_done((uint8_t)PJ[PJ_STATUS]);
}

/* UI task, after every message (ui.c ui_queue_run): the note about the full list, once the page is over */
void pager_ui_note(void)
{
    if (pj_full != 2 || pj_state != PJ_IDLE || TXING(1) || TXING(2)) return;
    pj_full = 0;
    list_full_note(pj_to);
}

/* UI task, after every stock redraw pass (ui.c ur_update): the band back once the TX is over, as the A/B key does
   (a posted A/B key event is dropped while the message screens are open) */
void pager_ui_tick(void)
{
    if (pj_state != PJ_RESTORE || TXING(1) || TXING(2)) return;
    if (pj_fm) { pghot_set_mode(pj_band, 6); pj_fm = 0; }   /* FM -> NFM again */
    if (pj_toggled) {
        arm_trail(0x23, pj_band, PSTATE());
        if ((OP_BAND & 1) == pj_band) { if (pj_ctx) AB_TOGGLE(0, pj_ctx); else ab_key(); }
        arm_trail(0x24, pj_band, PSTATE());
        pj_toggled = 0;
    }
    pj_state = PJ_IDLE;
}

#endif
