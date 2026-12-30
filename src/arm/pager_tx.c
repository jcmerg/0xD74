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
 * An addressee "DM<radio ID>" is a text over DMR instead (dmr_sms.c, below): the same job and key flow, on the operation band's
 * DMR channel, the DSP sends the ready-made bursts.
 * Text: "MYCALL: text" with menu 654 On (default), the bare text with Off; bit rate: menu 653.
 */
#include <stdint.h>
#include "../pocsag_num.h"
#include "dmr_sms.h"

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

/* DMR: is our timeslot taken? m: the DSP's view of the PTT band (DSP_CH, 4 bits: voice bursts of the last 2 s), live: a call is on
   the display, on: its timeslot on that band, 0 = not known. A call heard on the other slot must not hold back a text; one on ours
   does from its header to its end, also while no voice burst is read */
static int slot_busy(uint32_t m, int slot, int live, int on)
{
    if (m & (1u | (slot == 1 ? 2u : 4u))) return 1;
    return live && (!on || on == slot);
}

/* a text wanted while one is on its way: 1 = the same one again (Send or Re-TX pressed once more): it is on its way already */
static int same_text(uint32_t dst, const char *text, uint32_t dst0, const char *t0)
{
    int i;
    if (dst != dst0) return 0;
    for (i = 0; i < 0x43; i++) { if (text[i] != t0[i]) return 0; if (!text[i]) break; }
    return 1;
}

#ifndef PAGER_HOST_TEST

#define PJ             ((volatile uint32_t *)0x80001D00u)  /* job for the DSP (hook.c PG_ADDR), uncached here */
#define PJ_MAGIC       0x50475458u                          /* "PGTX" */
#define PJ_TEXT        100
#define PGR_NOTFM      3                                    /* hook.c: the band is in the wrong mode */
#define PGR_NOKEY      2                                    /* hook.c: no key-up came */
#define PJ_KEYMARK     30                                   /* word: our key-up's seq (hook.c px_keymark) */
#define PJ_STATUS      31                                   /* word: the DSP's seq << 8 | result */
#define OP_BAND        (*(volatile uint8_t *)0xC235ABB5u)  /* operation (PTT) band: 0 = A, 1 = B */
#define BAND_CLASS(b)  (*(volatile uint8_t *)(0xC235D3C8u + (b) * 0x14u + 2u))   /* 0 FM, 1 NFM, 2 DR, 3 DV, 4.. SSB/CW/AM */
#define TXING(u)       (PTT_STATE(u) == 2)                  /* 1 = receive (seen on the radio), 2 = TX on */
#define PTT_STATE(u)   (*(volatile uint8_t *)(0xC235D6B4u + (u) * 8u + 4u))     /* radio unit 1 = A, 2 = B */
#define KEYREC_PTT     (*(volatile uint8_t *)0xC235A221u)  /* key flow: last state of key 0x19 */
void *msg_get(uint32_t pool, uint32_t size, int spare);                     /* walk.c */
int msg_put(uint32_t dest, void *b);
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
static volatile uint8_t pj_user;                /* the user pressed PTT during a data job: the key-up is theirs */
static volatile uint8_t pj_dmr;                 /* the job is DMR data (dmr_sms.c), on a DV / DR band */
static volatile uint8_t pj_fm;                  /* the page band was switched NFM -> FM for this page (back after it) */
int pghot_set_mode(int band, uint8_t mode);     /* pghot.c: stock-FO-style mode change of a VFO band (UI task), 1 = done */
void pghot_job_end(uint8_t res);                /* pghot.c */
void pghot_poll(void);
int pghot_key_ok(void);
void pager_poll(void);
void pager_dmr_user(void);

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
    uint8_t *q = msg_get(0x1a, 4 + 0xc, 0);
    if (!q) return;
    *(uint16_t *)q = 0x10; *(uint16_t *)(q + 2) = (uint16_t)(EV_AB_KEY >> 20); *(uint32_t *)(q + 4) = EV_AB_KEY;
    *(uint16_t *)(q + 8) = 0; *(uint16_t *)(q + 10) = 4;
    q[12] = q[13] = q[14] = q[15] = 0;
    msg_put(0x1a, q);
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
    pj_stream = 0; pj_full = 0; pj_dmr = 0;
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

/* ---- texts over DMR ----
 * The bursts go to the DSP through the MMDVM terminal's queue area (free outside of that mode), DS_BURSTS records of 26 bytes
 * (data type, 196 bits), the job through the pages' one: rate word PJ_DMR | preambles << 16, ric = the destination, [5] the
 * records' sum. All of dmr_sms.c runs in the DSP-control task; the UI task only leaves a text in sms_req. */
#define SB             ((volatile uint8_t *)0x80001400u)    /* hook.c SB_ADDR */
#define PJ_DMR         0x200u
#define TXCFG          ((volatile uint32_t *)0x80001F80u)   /* ui.c publish_txcfg: magic, mode (kind in bits 0-7, 1 = DMR), dst, src */
#define DD_ST          (*(volatile uint32_t *)0x80001EC0u)  /* hook.c: changes when a position went out behind a call */
#define DSP_MS         (*(volatile uint32_t *)0x80001EC4u)  /* hook.c: its clock, every 50 ms */
#define DMR_ON()       (TXCFG[0] == 0x54524D44u && (TXCFG[1] & 0xFFu) == 1u && BAND_CLASS(OP_BAND & 1) >= 2 && BAND_CLASS(OP_BAND & 1) <= 3)
#define DSP_CH         (*(volatile uint32_t *)0x80001EC8u)  /* hook.c ch_state: voice per band and slot, downlink */
#define CARRIER(b)     (*(volatile const uint8_t *)(0xC235CFA8u + ((b) + 1u) * 0xCu + 1u) == 1)    /* band 0 = A (ui.c SAVER_BUSY) */
#define BAND_HZ(b)     (*(const volatile uint32_t *)(0xC235C1A0u + (b) * 0x28u))    /* pghot.c BAND_REC */
#define DSP_TICK       (*(volatile uint32_t *)0x80001EBCu)  /* hook.c TICK_ADDR: 1 = call us every 50 ms, 2 = every second */
#define PTT_HELD()     (!(*(volatile uint32_t *)0x01E26020u >> 7 & 1u))     /* walk.c GPIO01_IN */
uint32_t dmr_my_id(void);                       /* menu.c */
int ui_call_live(void);                         /* ui.c */
int ui_call_slot(int band);
void sms_show(uint32_t id, const char *t, int n, int note);                /* ui.c */
enum { SN_BAD = 1, SN_WAITS, SN_SENT, SN_OTHER, SN_AGAIN };                          /* its notes: ui.c sms_notes */
static struct { uint32_t dst; char t[0x43]; } sms_req;
static volatile uint8_t sms_full;               /* the text got no list entry: say so once it is delivered */
static char sms_to[9];
static volatile uint8_t sms_new, sms_busy;      /* a text for the DSP-control task; one is on its way */
static volatile uint8_t sms_note;               /* UI task -> DSP-control task: show this note */
static uint32_t sms_no;                         /* SN_OTHER: whom the refused text was for */
static uint8_t sms_waits, sms_told;             /* the user was told that the text waits; ... that, or that it is on its way: tell the end, too */

/* 0 = taken, SMS_AGAIN = the very text that is on its way already (no refusal, and not sent twice), else refused */
#define SMS_AGAIN 0x100
static int sms_start(uint32_t dst, const char *text)                       /* UI task */
{
    int i, n = 0;
    if (mmdvm_term || mmdvm_hot || !DMR_ON() || !dmr_my_id() || dst == dmr_my_id() || dst > 0xFFFFFFu) return refuse();
    if (sms_new || sms_busy) {
        if (same_text(dst, text, sms_req.dst, sms_req.t)) { sms_note = SN_AGAIN; return SMS_AGAIN; }
        sms_no = dst; __asm__ volatile("" ::: "memory"); sms_note = SN_OTHER;
        return refuse();
    }
    for (i = 0; i < 0x43; i++) { sms_req.t[i] = n == i && text[i] ? text[i] : 0; if (sms_req.t[i]) n++; }
    if (!n) return refuse();
    sms_req.dst = dst; sms_full = 0;
    __asm__ volatile("" ::: "memory");
    sms_new = 1;
    DSP_TICK = 1;                               /* after sms_new (tick_ask) */
    return 0;
}
/* somebody talks on our slot of the PTT band, whether the RX filter (651) lets us hear them or not */
static int voice_on(void)
{
    return slot_busy(DSP_CH >> (4 * (OP_BAND & 1)) & 15u, (TXCFG[1] >> 16 & 0xFFu) == 1u ? 1 : 2, ui_call_live(), ui_call_slot(OP_BAND & 1));
}
/* a signal that is no DMR repeater's (that one may be on the air for the other slot): another mode, a simplex station */
static int other_signal(void) { return CARRIER(OP_BAND & 1) && !(DSP_CH >> (4 * (OP_BAND & 1)) & 8u); }
static uint32_t pj_hz, pj_ch;                   /* the channel a data job was started on */
static uint32_t ch_now(void) { return (TXCFG[1] & 0xFF0000u) ^ TXCFG[2]; }
static int pj_moved(void) { return !DMR_ON() || (OP_BAND & 1) != pj_band || BAND_HZ(pj_band) != pj_hz || ch_now() != pj_ch; }
/* the channel has to stand still before a text goes out: turning the dial or the MODE key past a DMR channel must not key up there
   (and a key-up while the key is still down made the stock play a DTMF tone) */
#define SETTLE_MS 2000u
static uint32_t set_t, set_hz, set_ch;
static void settle_tick(void)
{
    uint32_t hz = BAND_HZ(OP_BAND & 1) ^ (uint32_t)(OP_BAND & 1), ch = DMR_ON() ? ch_now() : 0xFFFFFFFFu;
    if (hz != set_hz || ch != set_ch) { set_hz = hz; set_ch = ch; set_t = DSP_MS; }
}
static uint32_t air_wait;                       /* a text waits for such a signal to go since then, 0 = no; 10 s at most: with an open
                                                   squelch it never goes */
/* our text has to wait: say so once, else the sent mark in the list and silence look like a refusal */
static void held(void) { if (sms_busy && !sms_waits) { sms_waits = sms_told = 1; sms_show(sms_req.dst, 0, 0, SN_WAITS); } }
int ds_air(const ds_burst_t *b, int n, int n_pre, uint32_t dst)
{
    uint32_t sum = 0;
    int i, k;
    if (mmdvm_term || mmdvm_hot || !DMR_ON() || TXING(1) || TXING(2) || PTT_HELD() || n < 1 || n > DS_BURSTS) return 0;
    if (n > 1) {                                /* a call is running: only the acknowledgements, for which somebody waits */
        if (DSP_MS - set_t < SETTLE_MS) return 0;
        if (voice_on()) { held(); return 0; }
        if (!other_signal()) air_wait = 0;
        else { if (!air_wait) air_wait = DSP_MS | 1u; if (DSP_MS - air_wait + 1u < 10001u) { held(); return 0; } }
        air_wait = 0;
    }
    if (!pj_claim()) return 0;
    pj_stream = 0; pj_full = pj_full == 2 ? 2 : 0; pj_fm = 0; pj_toggled = 0; pj_dmr = 1;
    pj_seq = (PJ[1] + 1u) & 0xFFu;
    if (!pj_seq) pj_seq = 1;
    PJ[0] = 0; PJ[PJ_KEYMARK] = 0;
    for (i = 0; i < n; i++) for (k = 0; k < 26; k++) {
        uint8_t v = k ? b[i].b[k - 1] : b[i].dt;
        SB[26 * i + k] = v; sum = sum * 31u + v;
    }
    PJ[2] = dst; PJ[3] = PJ_DMR | (uint32_t)n_pre << 16; PJ[4] = (uint32_t)n; PJ[5] = sum;
    PJ[1] = pj_seq;
    pj_band = OP_BAND & 1; pj_keyreq = 0; pj_user = 0;
    pj_hz = BAND_HZ(pj_band); pj_ch = ch_now();
    pj_state = PJ_ARMED;
    PJ[0] = PJ_MAGIC;
    arm_trail(0x2A, (uint32_t)n, PSTATE());
    return 1;
}
#ifdef SMS_LOG
/* SMSLOG=1 (diagnostic build): the last 64 steps of our own texts, each with the DSP's receive counters (hook.c sms_log); in RAM only,
   read with tools/smslog.py */
struct sms_log { uint32_t magic, n; struct { uint32_t t, ev, dsp[12]; } e[64]; } sms_log = { 0x4C534D53u, 0, { { 0 } } };
void ds_log(uint32_t now, int ev, uint32_t a)
{
    const volatile uint32_t *m = (const volatile uint32_t *)0x80001B80u;
    int i, k = (int)(sms_log.n & 63u);
    sms_log.e[k].t = now; sms_log.e[k].ev = (uint32_t)ev << 24 | (a & 0xFFFFFFu);
    for (i = 0; i < 12; i++) sms_log.e[k].dsp[i] = m[i];
    sms_log.n++;
}
#endif
/* no message pop-up while our own data key-ups go out: they would close it (ui.c popup_release). For the due ones HOLD_MS at
   most (a busy channel, nobody answers), but never while the radio transmits */
#define HOLD_MS 10000u
static volatile uint8_t sms_hold;               /* set and cleared in the DSP-control task */
static uint32_t hold_t;
int sms_held(void) { return sms_hold; }         /* UI task */
int sms_keyup(void) { return sms_hold && !PTT_HELD(); }        /* UI task, at a PTT press: ours, not the user's */
static void hold(void) { if (!sms_hold) { hold_t = DSP_MS; sms_hold = 1; } __asm__ volatile("" ::: "memory"); }
void ds_text(uint32_t src, const char *t, int n)
{
    if (ds_answering()) hold();                 /* before the text is in the queue */
    sms_show(src, t, n, 0);
}
static void hold_tick(void)
{
    if (!sms_hold || TXING(1) || TXING(2) || PTT_HELD() || (pj_dmr && pj_state == PJ_KEYED)) return;
    if (ds_answering() && DSP_MS - hold_t < HOLD_MS) return;
    sms_hold = 0;
    ui_wake_dsp();
}
void ds_report(uint32_t dst, int ok)
{
    sms_busy = 0; air_wait = 0;
    if (ok) {
        if (sms_told && !sms_full) sms_show(dst, 0, 0, SN_SENT);      /* list full: that note says it, too */
        sms_waits = sms_told = 0;
        if (sms_full && !pj_full) { int i; for (i = 0; i < 9; i++) pj_to[i] = sms_to[i]; pj_full = 2; ui_wake_dsp(); }
        sms_full = 0;
        return;
    }
    sms_full = 0; sms_waits = sms_told = 0;
    if (!mmdvm_term && !mmdvm_hot) stock_beep(walk_beep_deny);
    sms_show(dst, 0, 0, SN_BAD);
}
/* ---- the position without a call, every so many minutes (654), only with the PTT band on a DMR channel ----
 * The UI task makes the packet (pos.c, the stock sentence builders run there), this task sends it. One try: a repeater that
 * does not answer gets no more than the walk's own wake-ups, then the next interval. */
#define BCN_FIRST 60000u                        /* the first one so long after the channel came up; also after a missing fix */
#define BCN_NPRE  16
uint32_t pos_key(void), posiv_min(void);        /* menu.c: 654 */
extern volatile uint8_t bcn_st;                 /* pos.c */
extern uint8_t bcn_pkt[];
extern int bcn_n;
extern uint32_t bcn_dst, bcn_ms, bcn_sent_dst;
static uint32_t bcn_due, bcn_t, bcn_iv, bcn_last, bcn_hz, bcn_ch;     /* bcn_last: the last report, also behind a call */
static uint8_t bcn_any;                         /* there was one */
static uint8_t bcn_on;                          /* counting */
static volatile uint8_t bcn_air;
/* The [BCN] key: the position now. Command 0x11's checks (0xC0141408) come one after the other: key lock, open windows, then
   this one (behind the stock's own, whose place it has), then "is APRS on"; so with 654 Off, or with the PTT band not on
   a DMR channel, the key does what it always did (the APRS beacon). r[7]: 3 = done, the usual key tone */
#define BCN_KEY_MS 10000u                       /* no free channel, no position for so long: the refusal tone */
static volatile uint8_t bcn_key_req;            /* UI task -> DSP-control task */
static uint8_t bcn_man;                         /* the running report was asked for with the key */
static uint32_t man_t, man_hz, man_ch;
static int bcn_can(void) { return DMR_ON() && pos_key() && dmr_my_id() && !mmdvm_term && !mmdvm_hot; }
void bcn_key(const uint8_t *q, uint8_t *r)
{
    ((void (*)(const uint8_t *, uint8_t *))0xc0033839u)(q, r);
    if (r[7] || q[2] != 1 || !bcn_can()) return;                        /* q[2]: 1 = a key, 5 = only asked whether it would do */
    r[7] = 3;
    bcn_key_req = 1;
    __asm__ volatile("" ::: "memory");
    DSP_TICK = 1;                               /* after bcn_key_req (tick_ask) */
}
static void man_end(int ok) { bcn_man = 0; if (bcn_st > 1) bcn_st = 0; if (!ok && !mmdvm_term && !mmdvm_hot) stock_beep(walk_beep_deny); }
static int bcn_wanted(void) { return posiv_min() && !mmdvm_term && !mmdvm_hot; }
static void bcn_tick(uint32_t now)
{
    static ds_burst_t o[8];
    static uint32_t dd_seen;
    static uint8_t dd_init;
    uint32_t iv = posiv_min() * 60000u;
    int i, k;
    if (bcn_key_req) {
        bcn_key_req = 0;
        if (!bcn_man) { bcn_man = 1; man_t = now; man_hz = BAND_HZ(OP_BAND & 1); man_ch = ch_now(); if (!bcn_air && bcn_st > 1) bcn_st = 0; }
    }
    if (bcn_air) return;                        /* the key while a report runs: this one is it (bcn_done) */
    if (DD_ST != dd_seen) { if (dd_init) { if (bcn_man) man_end(1); bcn_last = now; bcn_any = 1; bcn_due = now + iv; } dd_seen = DD_ST; }     /* one went out behind a call */
    dd_init = 1;
    if (bcn_man && (PTT_HELD() || TXING(1) || TXING(2))) man_t = now;       /* waits for the user's call, and goes with it or after it */
    if (bcn_man && (!bcn_can() || man_hz != BAND_HZ(OP_BAND & 1) || man_ch != ch_now() || now - man_t > BCN_KEY_MS)) man_end(0);
    if (bcn_man) ;                              /* now */
    else if (!bcn_wanted() || !DMR_ON()) { bcn_on = 0; if (bcn_st > 1) bcn_st = 0; return; }
    else if (!bcn_on || iv != bcn_iv || bcn_hz != BAND_HZ(OP_BAND & 1) || bcn_ch != ch_now()) {
        bcn_on = 1; bcn_iv = iv; bcn_hz = BAND_HZ(OP_BAND & 1); bcn_ch = ch_now();      /* another channel */
        if (bcn_st > 1) bcn_st = 0;
        bcn_due = now + BCN_FIRST;
        if (bcn_any && now - bcn_last < iv && iv - (now - bcn_last) > BCN_FIRST) bcn_due = bcn_last + iv;
    }
    if (!bcn_man && (int32_t)(now - bcn_due) < 0) return;
    if (bcn_st == 2 && now - bcn_t > 30000u) bcn_st = 0;                /* waited for a free channel: a fresh one */
    if (bcn_st == 0) { bcn_t = now; bcn_st = 1; ui_wake_dsp(); return; }
    if (bcn_st == 1) { if (now - bcn_t > 5000u) { bcn_t = now; ui_wake_dsp(); } return; }
    if (bcn_st == 3 && bcn_man) { man_end(0); return; }
    if (bcn_st == 3) { bcn_st = 0; bcn_due = now + BCN_FIRST; return; }
    if (!bcn_man && ui_call_live()) return;     /* by itself: never into a call the user hears, whatever its slot */
    if (ds_busy() || voice_on() || other_signal() || bcn_n < 1 || bcn_n > 8) return;
    for (i = 0; i < bcn_n; i++) {
        o[i].dt = i ? 7 : 6;
        for (k = 0; k < 25; k++) o[i].b[k] = 0;
        ds_bptc_enc(bcn_pkt + 12 * i, o[i].b);
    }
    bcn_air = 1;                                /* before the call: it may be over at once */
    if (!ds_air(o, bcn_n, BCN_NPRE, bcn_dst)) bcn_air = 0;
}
static void bcn_done(uint32_t now, int res)     /* res 5: the user talks first */
{
    bcn_air = 0; bcn_st = 0;
    if (res != DS_LATER) { bcn_last = now; bcn_any = 1; }
    bcn_due = now + (res == DS_LATER ? BCN_FIRST : bcn_iv);
    if (bcn_man && res != DS_LATER) man_end(!res);      /* not begun (the user talks): again after that */
    if (!res) { bcn_ms = now ? now : 1; bcn_sent_dst = bcn_dst; }
}
void posiv_changed(void) { DSP_TICK = 1; }      /* menu.c: so that the count starts on a quiet channel too */

/* after the user took over from a data job, their own release ends the call. A touch too short for the stock debounce posts
   neither a press nor a release, and the job's own press would stay: once the button is up for HAND_MS, let go */
#define HAND_MS 300u
static uint8_t hand;
static uint32_t hand_t;
static void hand_tick(void)
{
    if (!hand) return;
    if (pj_state == PJ_KEYED) { hand = 0; return; }     /* the next job: it has put the key record right itself */
    if (PTT_HELD()) { hand_t = DSP_MS; return; }
    if (DSP_MS - hand_t < HAND_MS) return;
    hand = 0;
    if (KEYREC_PTT) inject_ptt(0);
}

static void tick_ask(void)                      /* 0 first: a request the UI task makes meanwhile stays */
{
    DSP_TICK = 0;
    if (sms_new || ds_busy() || sms_hold || hand || bcn_key_req || bcn_man) DSP_TICK = 1;
    else if (bcn_wanted()) DSP_TICK = bcn_st || bcn_air ? 1 : 2;
}
static void sms_tick(void)
{
    pager_dmr_user();
    hand_tick();
    settle_tick();
    if (sms_new) {
        sms_busy = 1; sms_waits = sms_told = 0; sms_new = 0;
        if (ds_send(DSP_MS, sms_req.dst, sms_req.t, 0x43)) sms_busy = 0;
    }
    if (sms_note) {
        int k = sms_note;
        sms_note = 0;
        if (sms_busy) {                         /* else it has just gone through */
            if (k == SN_AGAIN) { sms_told = 1; if (!TXING(1) && !TXING(2) && (voice_on() || other_signal())) { k = SN_WAITS; sms_waits = 1; } }
            sms_show(k == SN_OTHER ? sms_no : sms_req.dst, 0, 0, k);
        }
    }
    ds_tick(DSP_MS, DMR_ON() ? TXCFG[3] : 0);
    hold_tick();
    bcn_tick(DSP_MS);
    tick_ask();
}
/* cmd 0x6A from the DSP, a received data burst in two messages: {part | band << 1 | slot << 2 | number << 4, data type, 13 bytes}, {.., -, 12 bytes};
   data type 0: only the call DSP_TICK asked for */
void pager_dmr_rx(const volatile uint8_t *d)
{
    static uint8_t b[25], id, id_band, dt;
    int i;
    if (!(d[0] & 1) && !d[1]) { pager_poll(); return; }
    if (!(d[0] & 1)) { id = d[0]; id_band = id >> 1; dt = d[1]; for (i = 0; i < 13; i++) b[i] = d[2 + i]; return; }
    if ((d[0] & 0xFEu) != id) return;
    id = 0xFF;
    for (i = 0; i < 12; i++) b[13 + i] = d[2 + i];
    if (mmdvm_term || mmdvm_hot) return;
    ds_rx(DSP_MS, dmr_my_id(), (id_band & 1) << 2 | (id_band >> 1 & 3), !((id_band ^ OP_BAND) & 1), dt, b);
    tick_ask();
}
int pager_dmr_keyed(void) { return pj_dmr && pj_state == PJ_KEYED && !pj_user; }        /* walk.c: PTT counts as held */

/* bl @ 0xC007D2F2: c007de88(addressee[9], text, reply id, ctx) */
int pg_msg_new(const uint8_t *a, const char *text, const char *rid, void *ctx)
{
    static uint8_t rec[0x80];
    uint32_t ric, func;
    int i, r, ad = pager_addr(a, &ric, &func);
    int sms = !ad && ds_addr(a, &ric);
    if (!ad && !sms) return ORIG_NEW(a, text, rid, ctx);
    for (i = 0; i < 0x80; i++) rec[i] = REC_TEMPLATE[i];
    rec[0] = 0x1D;                              /* sent message */
    for (i = 0; i < 9; i++) rec[1 + i] = a[i] ? a[i] : ' ';
    for (i = 0x0A; i < 0x12; i++) rec[i] = 0;   /* no message number: no ack can match it */
    rec[0x12] = '*';                            /* acknowledged: stock never retries it */
    REC_STAMP(rec);
    for (i = 0; i < 0x43; i++) rec[0x21 + i] = 0;
    for (i = 0; i < 0x43 && text[i]; i++) rec[0x21 + i] = (uint8_t)text[i];
    if ((r = sms ? sms_start(ric, text) : page_start(ric, func, ad, text, 0x43, ctx)) != 0) return r == SMS_AGAIN ? 0 : r;      /* again: no second list entry */
    if (LIST_ADD(rec) == 0) LIST_NOTIFY();
    else {                                      /* the list is full: say so once the page is out (pager_ui_note) */
        for (i = 0; i < 9; i++) (sms ? sms_to : pj_to)[i] = (char)rec[1 + i];
        if (sms) sms_full = 1; else pj_full = 1;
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
    if (rec[0] == 0x1D && !ad && ds_addr(rec + 1, &ric)) {
        int r = sms_start(ric, (const char *)rec + 0x21);
        return r == SMS_AGAIN ? 0 : r;
    }
    if (!ad) return ORIG_RESEND(idx, ctx);
    return page_start(ric, func, ad, (const char *)rec + 0x21, 0x43, ctx);
}

static void pj_dmr_end(uint8_t res) { arm_trail(0x2B, res, PSTATE()); if (bcn_air) bcn_done(DSP_MS, res); else ds_air_done(DSP_MS, res); }
/* A data job makes way while it is keyed but not on the air (its walk listens): the button itself goes down, and the key-up that
   follows is the user's call (hook.c px_keyup: no key mark); or the band or channel changed, where the walk's next key-up
   would be something else, on FM a carrier with the microphone. DSP-control task, before the walk's next step */
void pager_dmr_user(void)
{
    int user;
    if (!pj_dmr || pj_state != PJ_KEYED) return;
    user = pj_user;
    if (!user) {
        if (TXING(1) || TXING(2)) return;
        user = PTT_HELD();
        if (!user && !pj_moved()) return;
    }
    PJ[PJ_KEYMARK] = 0;
    if (!user) inject_ptt(0);
    else { hand = 1; hand_t = DSP_MS; DSP_TICK = 1; }
    pj_state = PJ_IDLE;
    pj_dmr_end(DS_LATER);
}
/* DSP-control task, at every TX request (mmdvm.c term_tx_prep), before the DSP sees the key-up: with the button down it is the user's */
void pager_dmr_txreq(void)
{
    if (!pj_dmr || pj_state != PJ_KEYED || TXING(1) || TXING(2) || !PTT_HELD()) return;
    pj_user = 1;
    PJ[PJ_KEYMARK] = 0;
}

static void pj_done(uint8_t res)
{
    int dmr = pj_dmr;                           /* before pj_state: then the UI task may start a page */
    if (dmr && pj_user && pj_state == PJ_KEYED) { pager_dmr_user(); return; }
    if (pj_state == PJ_KEYED) inject_ptt(0);
    if (pj_state == PJ_ARMED || pj_state == PJ_KEYED) {
        if (pj_dmr) ;                           /* below */
        else if (pj_stream) pghot_job_end(res); /* the PC sends, not the user: no deny beep */
        else if (res) stock_beep(walk_beep_deny);
        else page_csv(pj_band, pj_rate, pj_ric, pj_func, "sent", 0, pj_text, pj_len);
        if (pj_full && !pj_dmr) pj_full = !res && !pj_stream ? 2 : 0;
        pj_state = (pj_toggled || pj_fm) ? PJ_RESTORE : PJ_IDLE;
        if (pj_full) ui_wake_dsp();
        if (dmr) pj_dmr_end(res == PGR_NOKEY || res == PGR_NOTFM ? DS_LATER : res);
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
    pj_stream = 1; pj_fm = 0; pj_dmr = 0;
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
    if (d[0] == 1 && pj_dmr && pj_state == PJ_ARMED && (PTT_HELD() || pj_moved())) { pj_done(5); return; }    /* the user talks first */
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
            if (pj_dmr) { hold(); DSP_TICK = 1; }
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
    sms_tick();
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
