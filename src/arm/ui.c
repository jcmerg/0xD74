/*
 * Main-screen layout changes for the TH-D74 (V1.11).
 *
 * Single-band mode: the stock firmware hides the inactive band (its LAYOUT
 * becomes 1) and shows a GPS/compass/date pane in its half. Here the pane is
 * replaced by a one-line strip for the hidden band (mode + frequency): at the
 * bottom when A is active, at the top when B is active.
 *
 *  - region tables for "layout 1" of each side (empty in stock) are installed
 *    in the INACTIVE region table (0xC013DB98 side A, 0xC013DBB8 side B);
 *  - the UI's inactive-kind redraw entries for kinds 0xA..0xD (single band,
 *    pane off / GPS alt / GPS speed / date) point at single_strip().
 *
 * Received-call line (instead of a caller-ID pop-up; callerid.c passes the DSP messages on):
 * "RX <src> TG<dst>" while a DMR call is heard, "LH ..." (last heard) after it.
 *  - dual mode, DV layouts 4/5: an 8x16 line under the UR call on the active
 *    band (new idx 4 descriptors in the ACTIVE tables: types 7 / 11);
 *  - single mode: a 12x24 line in the space above the strip (strip table
 *    idx 4 of the hidden side: type 11 when A is active, 7 when B is active).
 * The stock redraw (band switch, layout change) erases it, so the inactive-kind
 * redraw handlers re-post it: single_strip() and dual_inactive().
 *
 * UR-field mode selector (DV channels): the UR call chooses what a DV channel is.
 *   "TG91", "T91"            DMR group call to TG 91
 *   "PC9990", "P1234567"     DMR private call
 *   ".../1", ".../2"         timeslot (default TS2)
 *   "YSF", "YSF12"           YSF V/D mode 2 (DG-ID 12), source = the D-STAR MY callsign
 *   anything else            D-STAR (stock)
 * The active band's UR line then reads "DMR TG91 TS2" / "YSF ALL" instead of the
 * callsign, and the PTT band's target is published for the DSP at 0x80001F80
 * (src/dsp/hook.c txcfg_read(): a DV key-up is DMR / YSF only when the UR says so).
 */
#include <stdint.h>
#include "dapnet.h"

/* ---- stock firmware (Thumb addresses |1) ---- */
#define REDRAW_BITS   ((void (*)(uint16_t *))0xc0025a77u)  /* copy UI redraw-request bits (0xC235E1A0) */
#define PANE_ERASE    ((void (*)(void))0xc002ef3bu)         /* kind 0xA handler: if bit 7, post pane type 0 (erase) */
#define FREQ_POST     ((void (*)(uint32_t))0xc0053ea3u)     /* format band's frequency, post widget type 0 (A) / 3 (B) */
#define WIDGET_INIT   ((void (*)(uint8_t *, int, const char *))0xc00304edu)
#define WIDGET_POST   ((int (*)(uint8_t *))0xc0038265u)
#define DUAL_INACTIVE ((void (*)(void))0xc0053aa9u)         /* stock inactive-band redraw, kinds 1..9 */
#define DISP_REFRESH  ((void (*)(void))0xc0037d4du)         /* msg 0x600021: flush dirty regions to the LCD */
#define LAMP_REQUEST  ((void (*)(uint32_t, uint32_t))0xc003975du)

#define SINGLE_FLAG   (*(volatile uint8_t *)0xC235ABB6u)    /* 1 = single-band display */
#define DISP_SEL      (*(volatile uint8_t *)0xC235E2F8u)    /* active band on screen */

#define INACTIVE_BAND (*(volatile uint8_t *)0xC235DFF3u)
/* UR call, 8 chars (NUL padded) at +0xF of the band's current channel record 0xC235C1A0 + band*0x28 (the table
 * the stock mode getter 0xc0011f18 and record copier 0xc00115ac read). Not 0xC235D378: that is a CAT scratch
 * buffer (zero after boot, only filled while a CAT FO is handled). Not 0xC235AB20: stale copy. */
#define UR_CALL(b)    ((const volatile uint8_t *)(0xC235C1AFu + (b) * 0x28u))

/* shared with the DSP (free shared RAM, uncached on the ARM; layout = txcfg_t in src/dsp/hook.c) */
#define TXCFG         ((volatile uint32_t *)0x80001F80u)
#define TXCFG_MAGIC   0x54524D44u       /* "DMRT" */
#define BAND_CLASS(b) (*(volatile uint8_t *)(0xC235D3C8u + (b) * 0x14u + 2u))   /* 0 FM, 3 DV, 2 DR (H) */

/* ---- region descriptors: x, y (u16), rows, cols, gap, lgap, b8, half-width dots, b10, font
 * font: 0 8x16, 1 12x24, 2 16x32, 3 24x48, 4 6x12 ---- */
typedef struct { uint16_t x, y; uint8_t rows, cols, gap, lgap, b8, half, b10, font; } region_t;

#define STRIP_A_Y  22u     /* B active: hidden A at the top (pane area y 20..78) */
#define STRIP_B_Y  150u    /* A active: hidden B at the bottom (pane area y 118..176) */

static const region_t a_freq = { 52, STRIP_A_Y,      1, 10, 0, 0, 0, 2, 0, 1 };
static const region_t a_mode = {  4, STRIP_A_Y + 4,  1,  6, 0, 0, 0, 0, 0, 0 };
static const region_t b_freq = { 52, STRIP_B_Y,      1, 10, 0, 0, 0, 2, 0, 1 };
static const region_t b_mode = {  4, STRIP_B_Y + 4,  1,  6, 0, 0, 0, 0, 0, 0 };

/* 10 widget slots per side: idx 0 = frequency (type 0 / 3), idx 3 = mode text (type 6 / 10) */
/* single mode: call line in the space between the active band and the strip */
static const region_t a_call = {  4, STRIP_A_Y + 28, 1, 19, 0, 0, 0, 0, 0, 1 };
static const region_t b_call = {  4, 121,            1, 19, 0, 0, 0, 0, 0, 1 };

/* 10 widget slots per side: idx 0 = frequency (type 0 / 3), idx 3 = mode text (type 6 / 10),
 * idx 4 = call line (type 7 / 11) */
const region_t *const strip_a[10] = { &a_freq, 0, 0, &a_mode, &a_call };
const region_t *const strip_b[10] = { &b_freq, 0, 0, &b_mode, &b_call };

/* dual mode, DV layouts: 8x16 call line between the UR call and the frequency, full width
 * (x 36..236); installed as idx 4 of ACTIVE A/B L4/L5. The 6x12 font (4) renders blank for
 * these widget types (seen on HW), so font 0. */
const region_t dv_call_a4 = { 36,  68, 1, 25, 0, 0, 0, 0, 0, 0 };
const region_t dv_call_a5 = { 36, 103, 1, 25, 0, 0, 0, 0, 0, 0 };
const region_t dv_call_b4 = { 36, 128, 1, 25, 0, 0, 0, 0, 0, 0 };
const region_t dv_call_b5 = { 36, 161, 1, 25, 0, 0, 0, 0, 0, 0 };

static char mode_txt[2][8];

static void post_text(int type, const char *s)
{
    uint8_t w[24];
    int i;
    for (i = 0; i < 24; i++) w[i] = 0;
    WIDGET_INIT(w, type, s);
    w[3] = (uint8_t)((w[3] & 0xF8) | 2);
    WIDGET_POST(w);
}

/* ---- the band's memory channel name ---- */
#define VM_STATE(b)   (*(volatile uint8_t *)(0xC235AB73u + (b) * 0x10u))      /* CAT VM: 0 VFO, 1 memory (H) */
#define MEM_CH(b)     (*(volatile uint16_t *)(0xC235D30Cu + (b) * 2u))       /* CAT MR channel (H) */
#define MEM_COUNT     0x471u
#define MEM_NAME(i)   ((const volatile uint8_t *)(0xC0C10000u + (i) * 16u))  /* settings mirror 0x10000 + ch*16 */

static int name_has(const volatile uint8_t *n, const char *p)
{
    for (; *p; p++, n++) { uint8_t c = *n; if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32); if (c != (uint8_t)*p) return 0; }
    return 1;
}

static const volatile uint8_t *band_name(uint32_t band)                 /* 16 chars, 0 = not on a memory channel */
{
    uint32_t i = MEM_CH(band);
    return VM_STATE(band) == 1 && i < MEM_COUNT ? MEM_NAME(i) : 0;
}

/* a setting written as a word in the memory name, so that it travels in the codeplug (MCP-D74, CHIRP): "CC7" = DMR
   colour code 7, "TS1" = timeslot 1, "RAN26" = NXDN RAN 26. Returns the number, -1 = none (or above max) */
static int name_word(uint32_t band, const char *key, int max)
{
    const volatile uint8_t *n = band_name(band);
    int i, k, v, l = 0, prev = ' ';
    if (!n) return -1;
    while (key[l]) l++;
    for (i = 0; i + l < 16 && n[i]; prev = n[i++]) {
        if ((prev >= '0' && prev <= '9') || (prev >= 'A' && prev <= 'Z') || (prev >= 'a' && prev <= 'z')) continue;
        if (!name_has(n + i, key)) continue;
        for (k = i + l, v = 0; k < 16 && k < i + l + 3 && n[k] >= '0' && n[k] <= '9'; k++) v = v * 10 + (n[k] - '0');
        if (k == i + l || v > max) continue;
        if (k < 16 && ((n[k] >= '0' && n[k] <= '9') || (n[k] >= 'A' && n[k] <= 'Z') || (n[k] >= 'a' && n[k] <= 'z'))) continue;
        return v;
    }
    return -1;
}

uint32_t cc_get(void);                                                  /* menu.c: 992 DMR Color Code */
uint32_t agc_get(void);                                                 /* menu.c: 650 Voice AGC */
uint32_t dmrmon_get(void);                          /* menu.c: 651 DMR RX: 0 TG, 1 TS, 2 TG+TS Filter, 3 Monitor */
uint32_t ysftx_get(void);                           /* menu.c: 653 YSF TX: 0 DN, 1 VW */
uint32_t ovcm_get(void);                            /* menu.c: 652 DMR OVCM: 0 Off, 1 On */
static uint32_t dmr_cc(uint32_t band)                                   /* memory name "CCn", else menu 992 */
{
    int c = name_word(band, "CC", 15);
    return c >= 0 ? (uint32_t)c : cc_get() & 15u;
}

/* ---- UR-field mode selector ---- */
typedef struct { int kind, flco, slot; uint32_t dst, dst2; } urmode_t;   /* kind 0 D-STAR, 1 DMR, 2 YSF, 3 NXDN (slot = RAN),
                                                                         4 M17 (dst/dst2 = destination text, 5 chars),
                                                                         5 P25 (dst = talkgroup, or unit ID with flco 1;
                                                                           src = DMR ID) */

static void parse_ur(uint32_t band, urmode_t *m)
{
    char u[9];
    int n = 0, i = 0, nd = 0;
    uint32_t v = 0;
    while (n < 8) { char c = (char)UR_CALL(band)[n]; if (!c) break; u[n++] = c; }
    while (n && u[n - 1] == ' ') n--;
    u[n] = 0;
    m->kind = 0; m->flco = 0; m->slot = 2; m->dst = 0; m->dst2 = 0;
    if (n > 3 && u[0] == 'M' && u[1] == '1' && u[2] == '7') {
        /* M17: "M17ECHO" (the hotspot gateway's echo), "M17672E" (reflector M17-672 E), "M17ALL" (broadcast).
           A bare "M17" is not a target (no accidental broadcast to the linked reflector): stays D-STAR */
        for (i = 3; i < n && i < 8; i++) {
            uint32_t c = (uint8_t)u[i];
            if (i - 3 < 4) m->dst |= c << (8 * (i - 3)); else m->dst2 |= c << (8 * (i - 7));
        }
        m->kind = 4;
        return;
    }
    if (n >= 2 && u[0] == 'U') {
        /* P25 unit-to-unit call: "U" + 1..7 digits (a DMR ID); "U" + anything else stays D-STAR */
        for (i = 1; i < n && u[i] >= '0' && u[i] <= '9'; i++, nd++) v = v * 10u + (uint32_t)(u[i] - '0');
        if (i == n && v - 1u < 16777215u) { m->kind = 5; m->flco = 1; m->dst = v; }
        return;
    }
    if (n > 3 && u[0] == 'P' && u[1] == '2' && u[2] == '5') {
        /* P25: "P2510" = talkgroup 10 (the hotspot gateway's parrot), up to "P2565535". Takes "P25..." from the DMR
           private-call form below (DMR IDs 25xxxxx: write a shorter form or use another target) */
        for (i = 3; i < n && u[i] >= '0' && u[i] <= '9'; i++, nd++) v = v * 10u + (uint32_t)(u[i] - '0');
        if (i == n && nd && v <= 65535u) { m->kind = 5; m->dst = v; }
        return;
    }
    if (n >= 3 && u[0] == 'Y' && u[1] == 'S' && u[2] == 'F') {
        for (i = 3; i < n && u[i] >= '0' && u[i] <= '9'; i++) v = v * 10u + (uint32_t)(u[i] - '0');
        if (i == n && v < 100) { m->kind = 2; m->dst = v; }
        return;
    }
    if (n >= 2 && u[0] == 'N' && (u[1] == 'X' || (u[1] >= '0' && u[1] <= '9'))) {
        /* NXDN: "NX202" / "N26363" talk group, "NXPC4128" / "NXP41280" unit, optional "/r" RAN suffix, else the memory name's
           "RANr" ("N26363/26" has no room), else 1 */
        int ran = name_word(band, "RAN", 63);
        if (ran < 0) ran = 1;
        i = u[1] == 'X' ? 2 : 1;
        if (i == 2 && u[2] == 'P') { m->flco = 3; i = u[3] == 'C' ? 4 : 3; }
        for (; i < n && u[i] >= '0' && u[i] <= '9'; i++, nd++) v = v * 10u + (uint32_t)(u[i] - '0');
        if (!nd || v == 0 || v > 65535u) { m->flco = 0; return; }
        if (i + 2 <= n && u[i] == '/') {
            int r = 0, k = i + 1;
            for (; k < n && u[k] >= '0' && u[k] <= '9'; k++) r = r * 10 + (u[k] - '0');
            if (k != n || k == i + 1 || r > 63) { m->flco = 0; return; }
            ran = r; i = k;
        }
        if (i != n) { m->flco = 0; return; }
        m->kind = 3; m->dst = v; m->slot = ran;
        return;
    }
    if (u[0] == 'T') m->flco = 0; else if (u[0] == 'P') m->flco = 3; else return;
    i = 1;
    if (u[1] == (m->flco ? 'C' : 'G')) i = 2;
    for (; i < n && u[i] >= '0' && u[i] <= '9'; i++, nd++) v = v * 10u + (uint32_t)(u[i] - '0');
    if (!nd || v == 0 || v > 16777215u) return;
    if (i + 2 == n && u[i] == '/' && (u[i + 1] == '1' || u[i + 1] == '2')) { m->slot = u[i + 1] - '0'; i += 2; }
    else if (name_word(band, "TS", 2) == 1) m->slot = 1;                 /* memory name "... TS1" */
    if (i != n) return;
    m->kind = 1; m->dst = v;
}

static char *put_dec(char *p, uint32_t v)
{
    char d[10];
    int n = 0;
    do { d[n++] = (char)('0' + v % 10u); v /= 10u; } while (v && n < 10);
    while (n) *p++ = d[--n];
    return p;
}
static char *put_s(char *p, const char *q) { while (*q) *p++ = *q++; return p; }

/* D-STAR MY callsign (used as the YSF source callsign): settings memory 0x2B0 = selected entry (H),
 * entries of 8 chars + 4 suffix from 0x2B1; RAM mirror 0xC0C00000 + addr */
#define MY_SEL        (*(volatile uint8_t *)0xC0C002B0u)
#define MY_CALL(i)    ((const volatile uint8_t *)(0xC0C002B1u + (uint32_t)(i) * 12u))

uint32_t dmr_my_id(void);                       /* menu.c: Configuration > System > DMR ID, 0 = not set */
uint32_t nxdn_my_id(void);                      /* menu.c: Configuration > System > NXDN ID, 0 = not set */

static uint32_t txcfg_seq;
uint32_t p25_tx_nac(void);                      /* menu.c: menu 998 P25 NAC (fixed, or learned / 0x293) */
void p25_nac_heard(uint32_t nac);               /* menu.c: Auto learns the NAC of received P25 calls */
static uint32_t p25_nac_rx, p25_nac_band;      /* last received P25 NAC + 1 (0 = none) and its band; stored from the
                                                   UI task, only for a band set up to transmit P25 (see ur_update) */
extern uint8_t mmdvm_term, mmdvm_hot;                                   /* mmdvm.c: terminal / hotspot mode in effect */
extern uint8_t mmdvm_host_cc;                                           /* mmdvm.c: the host's DMR colour code */
static uint32_t tx_cc(uint32_t band)                                    /* terminal mode: the MMDVM host's */
{
    return mmdvm_term && mmdvm_host_cc < 16u ? mmdvm_host_cc : dmr_cc(band);
}
static uint32_t irq_off(void);
static void irq_back(uint32_t c);
static void publish_txcfg(uint32_t band, const urmode_t *m)
{
    uint32_t mode = m->kind == 3 ? 3u | (uint32_t)m->flco << 8 | (uint32_t)m->slot << 24        /* NXDN: RAN */
                  : m->kind == 5 ? 5u | p25_tx_nac() << 8 | (uint32_t)m->flco << 20 | 1u << 21  /* P25: NAC, unit call */
                                 : (uint32_t)m->kind | (uint32_t)m->flco << 8 | (uint32_t)m->slot << 16;
    uint32_t c[3];
    const volatile uint8_t *my = MY_CALL(MY_SEL < 6 ? MY_SEL : 0);
    int i;
    for (i = 0; i < 12; i++) {
        uint8_t ch = i < 8 ? my[i] : ' ';
        if (ch < 0x21 || ch > 0x7E) ch = ' ';
        ((uint8_t *)c)[i] = ch;
    }
    uint32_t id = m->kind == 4 ? m->dst2 : m->kind == 3 ? nxdn_my_id() : dmr_my_id();   /* source ID; 0 = not set:
                                                    the key-up stays D-STAR. M17: text 5 */
    if (m->kind == 2 && ysftx_get()) mode |= 1u << 29;                      /* YSF TX (653): VW */
    if (m->kind == 1) mode |= tx_cc(band) << 24 | 1u << 28 | 1u << 29 | (band & 1u) << 30;     /* colour code (bit 28: valid, 0 allowed); the band (29: valid) */
    if (TXCFG[0] == TXCFG_MAGIC && (TXCFG[1] & ~(1u << 31)) == mode && TXCFG[2] == m->dst && TXCFG[3] == id
        && TXCFG[5] == c[0] && TXCFG[6] == c[1] && TXCFG[7] == c[2]) return;
    {   /* bit 31 (simplex channel, no walk) is tx_freq()'s (trim.c), in the DSP-control task: kept, in one step */
        uint32_t i0 = irq_off();
        TXCFG[1] = mode | (TXCFG[0] == TXCFG_MAGIC ? TXCFG[1] & 1u << 31 : 0);
        irq_back(i0);
    }
    TXCFG[2] = m->dst; TXCFG[3] = id;
    TXCFG[5] = c[0]; TXCFG[6] = c[1]; TXCFG[7] = c[2];
    TXCFG[4] = ++txcfg_seq;
    TXCFG[0] = TXCFG_MAGIC;
}

/* ---- per-channel receive modes (layout = rxmode_read() in src/dsp/hook.c) ----
 * Each band monitors only what its channel is for:
 *   DV/DR channel (band A): the UR field: DMR / YSF / NXDN / M17 target -> that mode only, else D-STAR only;
 *   any other channel: a memory name starting "DMR", "YSF", "NXDN", "M17" or "P25" -> that mode only,
 *                      else FM + POCSAG (VFO, unnamed, other names). */
#define RXCFG         ((volatile uint32_t *)0x80001FC0u)
#define RXCFG_MAGIC   0x444D5852u       /* "RXMD" */
enum { RXM_DMR = 1, RXM_YSF, RXM_NXDN, RXM_M17, RXM_DSTAR, RXM_FM, RXM_P25 };

/* Battery saver: the radio task asks each band's mode module for a status (1 idle,
 * 2 busy, 3 undecided) and sleeps when all are idle. The DV/DR module calls a carrier idle once 2 s pass without
 * D-STAR sync, so a YSF/DMR/... carrier on our channel let the radio sleep (S-meter and busy LED dropouts). Its
 * vtable slot +0x20 comes here: on a band set to one of our modes a carrier counts as busy, as the FM module does. */
#define DV_SAVER_ORIG ((int (*)(int))0xc00f23e9u)
#define SAVER_BUSY(b) (*(volatile const uint8_t *)(0xC235CFA8u + (uint32_t)(b) * 0xCu + 1u))   /* 1 carrier */
int dv_saver(int b);
int dv_saver(int b)                                     /* radio task; b = 1 band A, 2 band B */
{
    int r = DV_SAVER_ORIG(b);
    if (r != 2 && (b == 1 || b == 2) && RXCFG[0] == RXCFG_MAGIC) {
        uint32_t m = RXCFG[b] & 0x1Fu;                  /* rx_mode(): [1] band A, [2] band B */
        if (m != RXM_DSTAR && m != RXM_FM && SAVER_BUSY(b) == 1) r = 2;
    }
    return r;
}
static uint32_t rx_mode(uint32_t band)
{
    uint8_t cls = BAND_CLASS(band);
    if (cls == 2 || cls == 3) {
        urmode_t m;
        parse_ur(band, &m);
        return m.kind >= 1 && m.kind <= 4 ? (uint32_t)m.kind : m.kind == 5 ? RXM_P25 : RXM_DSTAR;
    }
    {
        const volatile uint8_t *n = band_name(band);
        if (n) {
            if (name_has(n, "DMR")) return RXM_DMR;
            if (name_has(n, "YSF")) return RXM_YSF;
            if (name_has(n, "NXDN")) return RXM_NXDN;
            if (name_has(n, "M17")) return RXM_M17;
            if (name_has(n, "P25")) return RXM_P25;
        }
    }
    return RXM_FM;
}

/* DMR receive filters (menu 651), per band, both can be DV/DR: the TG of a group-call UR ("TG91") with TG / TG+TS
   Filter, 0 = all calls (no group-call target, private calls); the UR's timeslot ("TG91" TS2, "TG91/1", memory name
   "... TS1") with TS / TG+TS Filter, 0 = both. A private-call UR ("PC262997") with TG / TG+TS Filter: only private calls
   to or from that ID (its answers), flagged by bit 5 (0xD74 12/2026: before, a private call let every call through).
   Returns TG << 8 | TS << 6 | private << 5 for the RXCFG mode word. */
static uint32_t rx_filter(uint32_t band)
{
    uint8_t cls = BAND_CLASS(band);
    uint32_t f = dmrmon_get(), r = 0;
    urmode_t m;
    if (f == 3u || (cls != 2 && cls != 3)) return 0;
    parse_ur(band, &m);
    if (m.kind != 1) return 0;
    if (f != 1u && (m.flco == 0 || m.flco == 3) && m.dst && m.dst <= 0xFFFFFFu) r = m.dst << 8 | (m.flco == 3 ? 0x20u : 0);
    if (f != 0 && (m.slot == 1 || m.slot == 2)) r |= (uint32_t)m.slot << 6;
    return r;
}

/* Pager RX (662): 1 = no POCSAG decoding on this band (Off; Named and the band not on a "PG..." / "POCSAG..." memory) */
uint32_t pgrx_get(void);                                                /* menu.c: 0 Off, 1 On, 2 Named, 3 Monitor */
static uint32_t pg_off(uint32_t band)
{
    uint32_t m = pgrx_get();
    const volatile uint8_t *n;
    if (m == 0) return 1;
    if (m != 2) return 0;
    n = band_name(band);
    return !(n && (name_has(n, "PG") || name_has(n, "POCSAG")));
}
static void publish_rxcfg(void)
{
    uint32_t a = rx_mode(0) | rx_filter(0), b = rx_mode(1) | rx_filter(1);  /* [1], [2]: mode | TS << 6 | TG << 8 */
    uint32_t cc = 0xCC010000u | dmr_cc(1) << 8 | dmr_cc(0)          /* DMR colour code to receive, per band */
                | (agc_get() ? 0x80u | (agc_get() - 1u) << 12 : 0)   /* bit 7: Voice AGC (650), 12-13 level */
                | (ovcm_get() ? 0x4000u : 0)                          /* bit 14: DMR OVCM (652) */
                | pg_off(0) << 5 | pg_off(1) << 6;                    /* bits 5, 6: no pager on band A, B (662) */
    if (RXCFG[0] == RXCFG_MAGIC && RXCFG[1] == a && RXCFG[2] == b && RXCFG[3] == cc) return;
    RXCFG[1] = a; RXCFG[2] = b; RXCFG[3] = cc;
    RXCFG[0] = RXCFG_MAGIC;
}

#define UR_W 15                        /* UR line: 16 cols of 12x24, last one not drawn */
static char ur_txt[2][UR_W + 1];
static int ur_buf;
/* replace the active band's UR call line (idx 3: type 6 / 10) for DMR / YSF channels */
int sd_tg_lookup(uint32_t id, const char **name);                       /* sdlook.c */
static urmode_t ur_last;                                               /* what the UR line shows (for TG names) */
static int ur_last_sel = -1;

static void post_ur(int sel, const urmode_t *m)
{
    char t[40], *p = t, *o;
    int i, n;
    ur_last = *m; ur_last_sel = sel;
    /* the talkgroup's name is shown by the received-call display (ds_call), not here: it overlapped other screens */
    if (m->kind == 1) {
        p = put_s(p, "DMR ");
        p = put_s(p, m->flco ? "PC" : "TG"); p = put_dec(p, m->dst);
        {   /* "DMR TG91 TS2", "TG91 TS2 CC7" (a colour code other than 1 is shown), "TG3112345/2 C7" */
            uint32_t cc = tx_cc((uint32_t)sel);
            char *q = p;
            p = put_s(p, " TS"); *p++ = (char)('0' + m->slot);
            if (cc != 1u) { p = put_s(p, " CC"); p = put_dec(p, cc); }
            if (p - t > UR_W + 4) {
                p = q; *p++ = '/'; *p++ = (char)('0' + m->slot);
                if (cc != 1u) { p = put_s(p, " C"); p = put_dec(p, cc); }
            }
        }
        *p = 0;
        if (p - t > UR_W) { for (i = 0; t[i + 4]; i++) t[i] = t[i + 4]; t[i] = 0; }   /* drop "DMR " */
    } else if (m->kind == 3) {
        p = put_s(p, "NXDN ");
        p = put_s(p, m->flco ? "ID" : "TG"); p = put_dec(p, m->dst);
        if (!nxdn_my_id()) p = put_s(p, " NOID");
        *p = 0;
    } else if (m->kind == 4) {
        /* as the DSP maps it (hook.c m17_tx_setup) */
        char d[6];
        int k;
        for (k = 0; k < 5; k++) d[k] = (char)(((k < 4 ? m->dst : m->dst2) >> (8 * (k & 3))) & 0xFF);
        d[5] = 0;
        p = put_s(p, "M17 ");
        if (d[0] == 'A' && d[1] == 'L' && d[2] == 'L' && !d[3]) p = put_s(p, "@ALL");
        else if (d[0] >= '0' && d[0] <= '9' && d[1] >= '0' && d[1] <= '9' && d[2] >= '0' && d[2] <= '9'
                 && d[3] >= 'A' && d[3] <= 'Z' && !d[4]) {
            p = put_s(p, "M17-"); *p++ = d[0]; *p++ = d[1]; *p++ = d[2]; *p++ = ' '; *p++ = d[3];
        } else p = put_s(p, d);
        *p = 0;
    } else if (m->kind == 5) {
        p = put_s(p, m->flco ? "P25 U" : "P25 TG"); p = put_dec(p, m->dst);
        *p = 0;
    } else if (m->kind == 2) {
        p = put_s(p, ysftx_get() ? "YSF VW " : "YSF ");                     /* menu 653 */
        if (m->dst) { p = put_s(p, "DG"); p = put_dec(p, m->dst); } else p = put_s(p, "ALL");
        *p = 0;
    } else if (m->kind == 0 && mmdvm_term && (BAND_CLASS(sel) == 2 || BAND_CLASS(sel) == 3)) {
        p = put_s(p, "MMDVM TERMINAL");      /* menu 997: this band's key-ups go to the MMDVM host, transmitter off */
        *p = 0;
    } else if (m->kind == 0 && mmdvm_hot && sel == 0 && (BAND_CLASS(sel) == 2 || BAND_CLASS(sel) == 3)) {
        p = put_s(p, "MMDVM HOTSPOT");       /* menu 997: band A is the MMDVM host's D-STAR RF side */
        *p = 0;
    } else return;
    o = ur_txt[ur_buf ^= 1];
    for (n = 0; t[n] && n < UR_W; n++) o[n] = t[n];
    for (; n < UR_W; n++) o[n] = ' ';
    o[UR_W] = 0;
    post_text(sel ? 10 : 6, o);
}

/* UI task loop (pghot.c ui_loop_tick, after the stock pass): the band on screen changed its class without a redraw pass
   of ours (the pager hotspot retunes band A FM <-> DV): the UR line again ("MMDVM HOTSPOT" instead of the bare UR) */
void ui_class_watch(void)
{
    static uint8_t last = 0xFF;
    int sel = DISP_SEL & 1;
    uint8_t c = (uint8_t)(BAND_CLASS(sel) | sel << 4);
    urmode_t m;
    if (c == last) return;
    last = c;
    if (!mmdvm_term && !mmdvm_hot) return;
    parse_ur((uint32_t)sel, &m);
    post_ur(sel, &m);
}

/* Fs task: the TG database answered */

/* after every stock redraw pass (UI task): publish the PTT band's target, override the UR line */
void term_poll(void);                                                   /* trim.c */
void pager_ui_tick(void);                                               /* pager_tx.c: the band back after a page */
/* The call state below (ds, lh, dl, dmr_*, call_*, amp_band, icon_kind) is used by three tasks: the DSP-control task (calls), the
   Fs task (names from the card) and the UI task (redraw). One at a time: who finds it in use leaves the job, and the
   task that has it does it before it lets go. Our own messages never wait; the stock's redraw and icon calls
   (DISP_REFRESH, ICON_POST) can, for room in the caller's pool or in the display task's queue. */
enum { CALL_MSG = 1, CALL_END = 2, CALL_NAME = 4, CALL_SYNC = 8, CALL_REDO = 16, CALL_END1 = 32 };   /* END1: the end before the MSG */
static volatile uint8_t call_redo;         /* the call shown found no room for its messages: again once there is (ui_queue_run) */
static void call_do(uint32_t job, const volatile uint8_t *d);
static void mode_icon_sync(int band);
static void amp_check(void);
void publish_chan(void);
static void ur_update(uint16_t bits)
{
    urmode_t m;
    int sel = DISP_SEL & 1;
    parse_ur((uint32_t)sel, &m);
    if (p25_nac_rx) {
        /* menu 998 Auto learns only from a band in DV/DR mode whose UR is a P25 TX target (the hotspot or repeater
           we talk to), not from P25 heard on an FM memory "P25..." (another system, other NAC) */
        urmode_t pm;
        uint8_t cls = BAND_CLASS(p25_nac_band);
        parse_ur(p25_nac_band, &pm);
        if ((cls == 2 || cls == 3) && pm.kind == 5) p25_nac_heard(p25_nac_rx - 1u);
        p25_nac_rx = 0;
    }
    publish_chan();
    publish_txcfg((uint32_t)sel, &m);
    publish_rxcfg();
    term_poll();
    pager_ui_tick();
    if (bits & 0x7F) post_ur(sel, &m);
    call_do(CALL_SYNC, 0);          /* a channel / UR / mode change can change our icon or close our speaker source */
}

/* ---- received-call line ---- */
static int call_band = -1, call_live;

/* Speaker amplifier for our modes. The amp (task 0xd) runs only while an audio source wants it; a band's source opens
   with the radio task's "band AF open" message 0x00d10801 {_, band} and closes with 0x00d10a01 {band}. In DR mode the
   stock never opens it for YSF / NXDN / P25 / M17 (it only does for D-STAR and FM it detects), so the decoded voice the
   DSP writes to the speaker stays silent. We send the same messages for the call's band while a call is live, unless
   the stock already has that band's source open (mask 0xC235DE7C bit 3 + band), and close only what we opened. */
#define AUDIO_SRC_MASK (*(volatile const uint32_t *)0xC235DE7Cu)
static int amp_band = -1;                      /* the band whose AF source we opened, -1 = none */

/* message {u16 src, u16 dest, u32 event, u16 0, u16 len} + payload, as the stock builder 0xc00c7a92 / sender 0xc00c7b16 */
void arm_trail(uint32_t code, uint32_t a, uint32_t b);                  /* walk.c (debug builds) */
void *msg_get(uint32_t pool, uint32_t size, int spare);                 /* walk.c: never waits, 0 = no room */
int msg_put(uint32_t dest, void *b);
uint32_t msg_room(uint32_t pool);
static int task_msg(uint32_t src, uint32_t dest, uint32_t id, const uint8_t *pl, uint32_t len, int spare)   /* 1 = sent */
{
    uint8_t *b;
    uint32_t i;
    arm_trail(0x44, id, pl[0] | (uint32_t)pl[1] << 8);
    if (!(b = msg_get(0x10, 12 + len, spare))) return 0;
    *(uint16_t *)b = (uint16_t)src; *(uint16_t *)(b + 2) = (uint16_t)dest; *(uint32_t *)(b + 4) = id;
    *(uint16_t *)(b + 8) = 0; *(uint16_t *)(b + 10) = (uint16_t)len;
    for (i = 0; i < len; i++) b[12 + i] = pl[i];
    return msg_put(dest, b);
}
uint32_t af_msgs;                              /* AF open / close messages sent (callerid.c AF_DEBUG) */
static int af_msg(uint32_t id, uint8_t b12, uint8_t b13)
{
    af_msgs++;
    uint8_t pl[4] = { b12, b13, 0, 0 };
    return task_msg(0x10, 0xD, id, pl, 4, 0);
}

static void amp_sync(int want)
{
    /* a mode change (DV -> DR) makes the radio task close the band's source, ours included: open it again */
    if (want >= 0 && want == amp_band && !(AUDIO_SRC_MASK & (1u << (3 + want)))) amp_band = -1;
    if (want == amp_band) return;
    if (amp_band >= 0) { if (!af_msg(0x00D10A01u, (uint8_t)amp_band, 0)) return; amp_band = -1; }   /* no room: next time */
    if (want >= 0 && !(AUDIO_SRC_MASK & (1u << (3 + want)))) { if (af_msg(0x00D10801u, 1, (uint8_t)want)) amp_band = want; }
}

static void amp_check(void) { amp_sync(call_live && call_band >= 0 ? call_band : -1); }
/* received calls are shown by the stock D-STAR call display (ds_call), pages by the stock APRS message pop-up: here only
   the speaker amplifier follows the call */
static void ds_end(void);
static int ds_over;                            /* the end of the call shown could not be sent yet */
static void call_post(void) { if (ds_over) ds_end(); amp_check(); }

/* ---- the stock D-STAR received-call display ----
 * Our calls are posted to task 0x10 as the D-STAR protocol task does for a received header: 0x00ED0002 at the start,
 * 0x00ED0102 kind 1 (MY / suffix / RPT1 / RPT2 / UR) and kind 2 (20-char message), 0x00ED0302 at the end. The stock
 * then shows the caller as for D-STAR (scroll line or pop-up per "RX Callsign Display", active band only), and writes
 * its RX history and SD log at the end. Callsigns: 8 chars, A-Z 0-9 '/' space (0xc0019c18). */
static struct { int live, band, kind; uint8_t my[8], sfx[4], ur[8], rpt[16], msg[20]; } ds;   /* kind: as urmode_t */

/* ---- our band mode icons (modeicon.c) ----
 * In DV and DR a band shows our mode's icon while one of our calls is live on it; in DV also while the channel's UR
 * selects one of our modes. The display task asks od74_mode_kind() each time it draws a band's mode icon (7..10). */
#define ICON_POST  ((void (*)(int, int, int))0xc0037f19u)    /* post (side, icon, variant) to the display task */
#define MODE_ICON  ((void (*)(int))0xc0054159u)               /* stock: pick and post a band's mode icon */
static int icon_kind[2];                                      /* what each band's icon shows now (0 = stock) */
/* Pager channel: an FM / NFM band on which a page was received shows "POC" until its frequency changes, but only while
 * menu 662 lets it receive pages. Set by the DSP-control task (page_done), cleared by mode_icon_sync. */
#define KIND_POC     6
#define BAND_FREQ(b) (*(volatile uint32_t *)(0xC235C1A0u + (b) * 0x28u))   /* current channel RX frequency, Hz */
/* both bands' channels for the DSP, TXCFG words 12 and 13 (hook.c txcfg_t hz): another one = another repeater, whose slot
   timing it must learn first. Also at each key-up (trim.c tx_freq), which can come before the redraw */
void publish_chan(void) { TXCFG[12] = BAND_FREQ(0); TXCFG[13] = BAND_FREQ(1); }
static volatile uint32_t poc_freq[2];                         /* the frequency the last page came on, 0 = none */
static int poc_on(uint32_t band)
{
    return BAND_CLASS(band) <= 1u && poc_freq[band] && poc_freq[band] == BAND_FREQ(band) && !pg_off(band)
        && rx_mode(band) == RXM_FM;
}
/* Stock QSO log (menu 180): one line each time a signal opens an FM / NFM band. Not on a pager channel: there every
 * transmission would be a "QSO" (the pages are in PAGES.CSV). bl @ c00445f8, c004469c -> here; our own key-ups are
 * logged at c00441d0, unchanged. sel: 1 = band A, 2 = B, 0 = the operating band */
#define QSO_BAND ((uint32_t (*)(uint32_t))0xc001154bu)
#define QSO_LOG  ((void (*)(uint32_t, uint32_t))0xc0045289u)
void qso_log_rx(uint32_t sel, uint32_t type)
{
    if (!poc_on(QSO_BAND(sel) & 1u)) QSO_LOG(sel, type);
}
static int mode_kind_now(uint32_t band, int *steady)
{
    int cls = BAND_CLASS(band & 1u);
    *steady = 0;
    if (poc_on(band & 1u)) { *steady = 1; return KIND_POC; }
    if (cls != 2 && cls != 3) return 0;
    if (ds.live && ds.band == (int)(band & 1u)) { *steady = 1; return ds.kind; }   /* steady: not the blinking FM */
    { urmode_t u; parse_ur(band & 1u, &u); if (u.kind >= 1 && u.kind <= 5) return u.kind; }   /* DV and DR: the UR
                                                  target is what the band receives (rx_mode), during a call and after */
    return 0;
}
int od74_mode_kind(uint32_t band, uint32_t icon, int *steady)
{
    (void)icon;
    return mode_kind_now(band, steady);
}
#define CALL_POPUP (*(volatile uint8_t *)0xC235D510u)        /* stock call display state: 2, 3 = pop-up open */
static void mode_icon_sync(int band)                          /* redraw the band's icon if our choice changed */
{
    int st, k;
    if (poc_freq[band] && poc_freq[band] != BAND_FREQ(band)) poc_freq[band] = 0;     /* another channel: FM again */
    k = mode_kind_now((uint32_t)band, &st);
    if (k == icon_kind[band]) return;
    if (CALL_POPUP >= 2) return;      /* the call pop-up covers the icon: forcing it now drew it over the pop-up;
                                         the screen is redrawn when the pop-up closes, and this catches up then */
    icon_kind[band] = k;
    ICON_POST(band ? 1 : 0, 10, 3);                           /* clears the icon state at that rectangle */
    MODE_ICON(band);                                          /* stock re-posts the icon: drawn through ours */
}
static void ds_field(uint8_t *f, int n, const char *q)
{
    int i;
    for (i = 0; i < n; i++) {
        char c = q && *q ? *q++ : ' ';
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (n < 16 && !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/')) c = ' ';
        if (n >= 16 && (c < ' ' || c > '~')) c = ' ';
        f[i] = (uint8_t)c;
    }
}
static int ds_set(uint8_t *f, int n, const char *q)
{
    uint8_t t[20];
    int i, d = 0;
    ds_field(t, n, q);
    for (i = 0; i < n; i++) { if (f[i] != t[i]) d = 1; f[i] = t[i]; }
    return d;
}
/* The large call pop-up (0xc004ff34) has two repeater lines and the message line: for a call of ours they show our own
   text. The record itself keeps "DIRECT" (Direct Reply, menu 612, looks at it) and the
   message with everything in it, for the small pop-up, the scrolling line and the RX history, which have no such lines. */
static struct { char a[17], b[9], name[21]; int chg; } dl;      /* the last byte of each is always 0 */
static int dl_set(char *f, int n, const char *q)
{
    int i, d = 0;
    for (i = 0; i < n; i++) {
        char c = q && *q ? *q++ : 0;
        if (c && (c < ' ' || c > '~')) c = ' ';
        if (f[i] != c) { f[i] = c; d = 1; }
    }
    return d;
}
static void ds_lines(const char *a, const char *b, const char *name)     /* before ds_call */
{
    char r[9];                                            /* b right-aligned: it stands right behind the frequency */
    int i, n = 0;
    while (n < 8 && b[n]) n++;
    for (i = 0; i < 8; i++) r[i] = i < 8 - n ? ' ' : b[i - (8 - n)];
    r[8] = 0;
    dl.chg |= dl_set(dl.a, 16, a); dl.chg |= dl_set(dl.b, 8, r); dl.chg |= dl_set(dl.name, 20, name);
}
#define CALL_REC ((const volatile uint8_t *)0xC235CAD0u)        /* the call shown: +4 MY, +0xC suffix, +0x20 UR */
static int rec_is(int off, const uint8_t *f, int n)
{
    int i;
    for (i = 0; i < n; i++) { uint8_t c = CALL_REC[off + i]; if ((c ? c : ' ') != f[i]) return 0; }
    return 1;
}
static int call_ours(void) { return ds.kind && rec_is(4, ds.my, 8) && rec_is(0xC, ds.sfx, 4) && rec_is(0x20, ds.ur, 8); }
/* bl @ 0xC005002A (c0050506) and 0xC005007E (c005074e), Makefile; the buffers are 39 bytes, zeroed by the caller */
void call_rpt_lines(char *a, char *b)
{
    int i;
    if (!call_ours()) { ((void (*)(char *, char *))0xc0050507u)(a, b); return; }
    for (i = 0; i < 16; i++) a[i] = dl.a[i];
    for (i = 0; i < 8; i++) b[i] = dl.b[i];
}
void call_msg_line(char *m)
{
    int i;
    if (!call_ours()) { ((void (*)(char *))0xc005074fu)(m); return; }
    for (i = 0; i < 20; i++) m[i] = dl.name[i];
}
/* rpt: the RPT1 / RPT2 fields (a D-STAR repeater's callsign only: the stock looks it up), 0 = "DIRECT" as a simplex call */
static void ds_call(int band, const char *my, const char *sfx, const char *ur, const char *rpt, const char *msg)
{
    uint8_t pl[0x3E];
    int i, chg;
    if (ds_over || (ds.live && ds.band != band)) { ds_end(); if (ds_over) { call_redo = 1; return; } }
    chg = !ds.live;
    chg |= ds_set(ds.my, 8, my); chg |= ds_set(ds.sfx, 4, sfx); chg |= ds_set(ds.ur, 8, ur);
    chg |= ds_set(ds.rpt, 16, rpt && rpt[0] ? rpt : "DIRECT  DIRECT");
    i = ds_set(ds.msg, 20, msg);
    if (dl.chg) { dl.chg = 0; i = 1; }
    chg |= i;
    if (!chg) return;
    ds.kind = sfx[0] == 'D' ? 1 : sfx[0] == 'Y' ? 2 : sfx[0] == 'N' ? 3 : sfx[0] == 'M' ? 4 : 5;
    if (!ds.live) {                                        /* RX start: clears the stock's received-call state */
        pl[0] = (uint8_t)(band + 1); pl[1] = 1; pl[2] = 0; pl[3] = 0;
        if (!task_msg(0x0E, 0x10, 0x00ED0002u, pl, 4, 1)) goto again;
        ds.live = 1; ds.band = band; i = 1;
        mode_icon_sync(band);
    }
    for (chg = 0; chg < 0x3E; chg++) pl[chg] = 0;
    pl[0] = (uint8_t)(band + 1); pl[1] = 1;
    for (chg = 0; chg < 8; chg++) { pl[2 + chg] = ds.my[chg]; pl[0x0E + chg] = ds.rpt[chg]; pl[0x16 + chg] = ds.rpt[8 + chg]; pl[0x1E + chg] = ds.ur[chg]; }
    for (chg = 0; chg < 4; chg++) pl[10 + chg] = ds.sfx[chg];
    for (chg = 0; chg < 20; chg++) pl[0x26 + chg] = ds.msg[chg];
    pl[0x3B] = 0x5F; pl[0x3C] = 0x5F; pl[0x3D] = 0;     /* no EMR / BK flag, no code squelch */
    if (!task_msg(0x0E, 0x10, 0x00ED0102u, pl, 0x3E, 1)) goto again;                 /* header: callsigns */
    if (i) { pl[1] = 2; if (!task_msg(0x0E, 0x10, 0x00ED0102u, pl, 0x3E, 1)) goto again; }   /* message line */
    return;
again:                                                     /* no room: all of it later (only DMR is announced again) */
    ds.my[0] = 0; ds.msg[0] = 0; call_redo = 1;
}
static void ds_end(void)
{
    uint8_t pl[4];
    if (!ds.live) { ds_over = 0; return; }
    pl[0] = (uint8_t)(ds.band + 1); pl[1] = 1; pl[2] = 0; pl[3] = 0;   /* as the stock's end pattern (A1) */
    ds_over = !task_msg(0x0E, 0x10, 0x00ED0302u, pl, 4, 0);
    if (ds_over) return;
    ds.live = 0;
    mode_icon_sync(ds.band);
}

/* ---- last heard: one CSV line per received call (sdlook.c appends it to LASTHEARD.CSV) ---- */
#define TIME_GET   ((void (*)(uint8_t *, int))0xc001a89fu)   /* 6 bytes YY MM DD hh mm ss (binary); 1 = read the RTC */
void sd_log_line(const char *s, unsigned n);                            /* sdlook.c */
int sd_dmr_lookup(uint32_t id, const char **call, const char **name);   /* sdlook.c */
int sd_nxdn_lookup(uint32_t id, const char **call, const char **name);
static struct { int live, ysf, band, pc; uint32_t src, dst, freq; uint8_t t0[6]; char call[11], dcall[11]; } lh;   /* ysf: 0 DMR, 1 YSF, 2 NXDN, 3 M17 */

static char *put_2(char *p, unsigned v) { *p++ = (char)('0' + v / 10 % 10); *p++ = (char)('0' + v % 10); return p; }
static char *put_txt(char *p, char *e, const char *q)
{
    while (*q && p < e) { char c = *q++; *p++ = (c == ',' || c < ' ' || c > '~') ? ' ' : c; }
    return p;
}
static void lh_start(int ysf, int band, uint32_t src, uint32_t dst, int pc, const char *call)
{
    int i;
    lh.live = 1; lh.ysf = ysf; lh.band = band; lh.src = src; lh.dst = dst; lh.pc = pc;
    lh.freq = BAND_FREQ(band & 1);
    for (i = 0; i < 10 && call && call[i]; i++) lh.call[i] = call[i];
    lh.call[i] = 0;
    lh.dcall[0] = 0;
    TIME_GET(lh.t0, 1);
}
static void lh_end(void)
{
    static char line[128];
    char *p = line, *e = line + sizeof line - 3;
    uint8_t t1[6];
    const char *call = 0, *name = 0;
    int32_t secs;
    if (!lh.live) return;
    lh.live = 0;
    TIME_GET(t1, 1);
    secs = ((int32_t)t1[3] * 3600 + t1[4] * 60 + t1[5]) - ((int32_t)lh.t0[3] * 3600 + lh.t0[4] * 60 + lh.t0[5]);
    if (secs < 0) secs += 86400;
    *p++ = '2'; *p++ = '0'; p = put_2(p, lh.t0[0]); *p++ = '-'; p = put_2(p, lh.t0[1]); *p++ = '-'; p = put_2(p, lh.t0[2]);
    *p++ = ' '; p = put_2(p, lh.t0[3]); *p++ = ':'; p = put_2(p, lh.t0[4]); *p++ = ':'; p = put_2(p, lh.t0[5]); *p++ = ',';
    p = put_s(p, lh.ysf == 1 ? "YSF," : lh.ysf == 2 ? "NXDN," : lh.ysf == 3 ? "M17," : lh.ysf == 4 ? "P25," : "DMR,");
    p = put_dec(p, lh.freq / 1000000u); *p++ = '.';
    { uint32_t f = lh.freq % 1000000u; int k; for (k = 100000; k; k /= 10) *p++ = (char)('0' + f / (uint32_t)k % 10); }
    *p++ = ',';
    if (!lh.ysf || lh.ysf == 4) { p = put_dec(p, lh.src); sd_dmr_lookup(lh.src, &call, &name); }   /* P25 IDs: DMR IDs */
    else if (lh.ysf == 2) { p = put_dec(p, lh.src); sd_nxdn_lookup(lh.src, &call, &name); }
    *p++ = ',';
    p = put_txt(p, e, (lh.ysf == 1 || lh.ysf == 3) ? lh.call : (call ? call : "")); *p++ = ',';
    p = put_txt(p, e, name ? name : ""); *p++ = ',';
    if (lh.ysf == 3) { p = put_s(p, "TO,"); p = put_txt(p, e, lh.dcall); *p++ = ','; }
    else {
        p = put_s(p, lh.ysf == 1 ? "DG," : lh.pc ? "PC," : "TG,");
        p = put_dec(p, lh.dst); *p++ = ',';
    }
    p = put_dec(p, (uint32_t)secs);
    *p++ = '\r'; *p++ = '\n';
    sd_log_line(line, (unsigned)(p - line));
}

/* another caller (or target) without an end between them: reflectors and busy talkgroups follow within a third of a
   second, the DSP's end comes after a longer gap. The stock's call has to end too, else it goes on under the new name and
   its RX history keeps the last caller only (ds_end without room for its message: ds_call sends it first) */
static void call_change(void) { lh_end(); ds_end(); }

/* current DMR call (for the SD lookup answer, which arrives later from the Fs task) */
static uint32_t dmr_src, dmr_dst;
static int dmr_pc, dmr_p25, dmr_ts;
static uint32_t dmr_nac;                        /* P25 call: NAC + 1 (p25_nac_rx is consumed by ur_update) */              /* dmr_ts: timeslot 1 / 2, 0 = unknown (and P25) */                     /* dmr_p25: the current call is P25 (same IDs, "P25 " prefix) */
static void dmr_ds(int band, const char *call, const char *name)
{
    char my[12], ur[12], msg[32], *p;
    const char *q, *tg = 0;
    int ts = 0;                                           /* DMR timeslot that did not fit in UR */
    char nac[8];
    if (!dmr_pc && !dmr_p25) sd_tg_lookup(dmr_dst, &tg);   /* TGS.DB: BrandMeister DMR talkgroups, not P25 */
    if (dmr_p25 && dmr_nac) {                             /* P25: "Alex (NAC 293)", the NAC in hex as usual */
        static const char hx[] = "0123456789ABCDEF";
        uint32_t v = dmr_nac - 1u;
        nac[0] = 'N'; nac[1] = 'A'; nac[2] = 'C'; nac[3] = ' ';
        nac[4] = hx[(v >> 8) & 15]; nac[5] = hx[(v >> 4) & 15]; nac[6] = hx[v & 15]; nac[7] = 0;
        tg = nac;
    }           /* cached; else ui_tg_name posts again when it arrives */
    if (call && call[0]) { for (p = my, q = call; *q && p < my + 8; ) *p++ = *q++; *p = 0; }
    else *put_dec(my, dmr_src) = 0;
    /* UR as the channel's (parse_ur): DMR "TG91/1", "T2625099", "PC1234567" -> "P1234567"; P25 "P2510", "U1234567" */
    p = ur;
    if (dmr_p25) { p = put_s(p, dmr_pc ? "U" : "P25"); p = put_dec(p, dmr_dst); }
    else {
        char d[10];
        int nd = (int)(put_dec(d, dmr_dst) - d);
        *p++ = dmr_pc ? 'P' : 'T';
        if (nd <= 6) *p++ = dmr_pc ? 'C' : 'G';
        p = put_dec(p, dmr_dst);
        /* no CACH: a simplex hotspot, which MMDVMHost runs on TS2 only */
        ts = dmr_ts ? dmr_ts : 2;
        if ((p - ur) + 2 <= 8) { *p++ = '/'; *p++ = (char)('0' + ts); ts = 0; }   /* else in the message line */
    }
    *p = 0;
    /* message line (20 chars): "Alex (Worldwide)"; the talkgroup's name is cut, never the person's, and is left out
       when fewer than 4 of its chars fit; without a name in DMR.DB the talkgroup's name alone */
    p = msg;
    if (ts) { *p++ = 'T'; *p++ = 'S'; *p++ = (char)('0' + ts); if ((name && name[0]) || (tg && tg[0])) *p++ = ' '; }
    if (name && name[0]) for (q = name; *q && p < msg + 20; ) *p++ = *q++;
    if (tg && tg[0]) {
        int room = 20 - (int)(p - msg) - (p > msg ? 3 : 0);   /* " (" + ")" */
        if (ts && !(name && name[0])) for (q = tg; *q && p < msg + 20; ) *p++ = *q++;   /* "TS2 Worldwide" */
        else if (p == msg) for (q = tg; *q && p < msg + 20; ) *p++ = *q++;
        else if (room >= 4) {
            *p++ = ' '; *p++ = '(';
            for (q = tg; *q && room > 0; room--) *p++ = *q++;
            *p++ = ')';
        }
    }
    *p = 0;
    {   /* pop-up: "Worldwide" / "TG 26299" / "Private Call", then "TS1 CC1" (the DSP takes only this colour code) / "NAC 293", then the name */
        char a[16], b[12];
        const char *l1 = dmr_pc ? "Private Call" : a;
        if (!dmr_pc) {
            if (!dmr_p25 && tg && tg[0]) l1 = tg;
            else *put_dec(put_s(a, "TG "), dmr_dst) = 0;
        }
        b[0] = 0;
        if (!dmr_p25) *put_dec(put_s(put_dec(put_s(b, "TS"), (uint32_t)(dmr_ts ? dmr_ts : 2)), " CC"), RXCFG[3] >> (8 * (band & 1)) & 15u) = 0;
        else if (dmr_nac) *put_s(b, nac) = 0;
        ds_lines(l1, b, name);
    }
    ds_call(band, my, dmr_p25 ? "P25 " : "DMR ", ur, 0, msg);
}

/* from the DSP-message hook (callerid.c): DMR LC payload src[3] dst[3] flco band ... */
static void dmr_msg(const volatile uint8_t *d)
{
    const char *call = 0, *name = 0;
    dmr_src = ((uint32_t)d[0] << 16) | ((uint32_t)d[1] << 8) | d[2];
    dmr_dst = ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5];
    dmr_pc = (d[6] & 0x3F) == 3; dmr_p25 = 0; dmr_ts = d[11] <= 2 ? d[11] : 0;
    if (lh.live && (lh.ysf || lh.src != dmr_src || lh.dst != dmr_dst)) call_change();   /* new call without an end */
    if (!lh.live) lh_start(0, d[7] & 1, dmr_src, dmr_dst, dmr_pc, 0);
    sd_dmr_lookup(dmr_src, &call, &name);         /* cached: names now; else asks the Fs task (ui_dmr_name later) */
    call_band = d[7] & 1; call_live = 1;
    dmr_ds(call_band, call, name);
    call_post();
    DISP_REFRESH();
    LAMP_REQUEST(0, 0);
}

/* P25 (DSP cmd 0x59): src[3] dst[3] lcf band nac[2]: as DMR (P25 source IDs are DMR IDs on the networks) */
static void p25_msg(const volatile uint8_t *d)
{
    const char *call = 0, *name = 0;
    dmr_src = ((uint32_t)d[0] << 16) | ((uint32_t)d[1] << 8) | d[2];
    dmr_dst = ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5];
    dmr_pc = (d[6] & 0x3F) == 3; dmr_p25 = 1; dmr_ts = 0;
    p25_nac_rx = 1u + ((((uint32_t)d[8] << 8) | d[9]) & 0xFFFu); p25_nac_band = d[7] & 1u; dmr_nac = p25_nac_rx;
    if (lh.live && (lh.ysf != 4 || lh.src != dmr_src || lh.dst != dmr_dst)) call_change();
    if (!lh.live) lh_start(4, d[7] & 1, dmr_src, dmr_dst, dmr_pc, 0);
    sd_dmr_lookup(dmr_src, &call, &name);
    call_band = d[7] & 1; call_live = 1;
    dmr_ds(call_band, call, name);
    call_post();
    DISP_REFRESH();
    LAMP_REQUEST(0, 0);
}

/* Fs task: the SD database answered for id */
void ui_dmr_name(uint32_t id, const char *call, const char *name)
{
    (void)call; (void)name;                       /* cached now: names_msg looks it up */
    if (id == dmr_src) call_do(CALL_NAME, 0);
}

/* YSF: source callsign[10] (space padded), band, DG-ID, FICH DT (0 / 2 V/D = "DN", 3 VW, 1 data) */
static void ysf_msg(const volatile uint8_t *d)
{
    int n = 10, i;
    while (n > 0 && (d[n - 1] == ' ' || d[n - 1] == 0)) n--;
    {
        char cs[11];
        for (i = 0; i < n; i++) { char c = (char)d[i]; cs[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
        cs[n] = 0;
        if (!n && lh.live && lh.ysf == 1 && lh.dst == d[11] && lh.band == (d[10] & 1))      /* no name this time: the call's */
            for (i = 0; i < 11; i++) cs[i] = lh.call[i];
        if (lh.live && lh.ysf == 1 && lh.dst == d[11] && n) {          /* another caller (or the first one's name, late) */
            for (i = 0; i < n && cs[i] == lh.call[i]; i++) ;
            if (lh.call[0] && (i < n || lh.call[n])) call_change();
            else for (i = 0; i <= n; i++) lh.call[i] = cs[i];
        }
        if (lh.live && (lh.ysf != 1 || lh.dst != d[11])) call_change();
        if (!lh.live) lh_start(1, d[10] & 1, 0, d[11], 0, cs);
        {   /* UR as the channel's: "YSF10" = DG-ID 10 */
            char ur[10], msg[24], *q = put_s(ur, "YSF");
            *put_dec(q, d[11]) = 0;
            q = put_s(msg, "DG-ID "); q = put_dec(q, d[11]);
            q = put_s(q, d[12] == 3 ? " (VW)" : d[12] == 1 ? " (DATA)" : " (DN)");
            *q = 0;
            {
                char b[12];
                *put_dec(put_s(b, "DG-ID "), d[11]) = 0;
                ds_lines(d[12] == 3 ? "YSF VW" : d[12] == 1 ? "YSF DATA" : "YSF DN", b, 0);
            }
            ds_call(d[10] & 1, cs, "YSF ", ur, 0, msg);
        }
    }
    call_band = d[10] & 1; call_live = 1;
    call_post();
    DISP_REFRESH();
    LAMP_REQUEST(0, 0);
}

/* current NXDN call (for the SD lookup answer, as dmr_src ...) */
static uint32_t nx_src, nx_dst;
static int nx_grp, nx_ran;
static void nxdn_ds(int band)
{
    /* UR as the channel's: "NX202", "NX202/5" (RAN, if not 1), "N26363/6", "NXPC4128", "NXP41280" */
    char my[12], ur[16], ran[8], a[12], msg[24], *q = put_s(ur, nx_grp ? nx_dst > 9999u && nx_ran != 1 && nx_ran < 10 ? "N" : "NX" : nx_dst > 9999u ? "NXP" : "NXPC"), *p;
    const char *call = 0, *name = 0, *s;
    q = put_dec(q, nx_dst);
    if (nx_grp && nx_ran != 1 && (q - ur) + (nx_ran > 9 ? 3 : 2) <= 8) { *q++ = '/'; q = put_dec(q, (uint32_t)nx_ran); }
    *q = 0;
    *put_dec(put_s(ran, "RAN "), (uint32_t)nx_ran) = 0;
    *put_dec(put_s(a, "TG "), nx_dst) = 0;
    sd_nxdn_lookup(nx_src, &call, &name);                 /* NXDN.DB: cached, else ui_nxdn_name posts again when it arrives */
    if (call && call[0]) { for (p = my, s = call; *s && p < my + 8; ) *p++ = *s++; *p = 0; }
    else *put_dec(my, nx_src) = 0;
    p = msg;                                              /* "Kimberly (RAN 1)", at most 12 + 9 cut to the line's 20 */
    if (name && name[0]) { for (s = name; *s && p < msg + 11; ) *p++ = *s++; p = put_s(p, " ("); p = put_s(p, ran); *p++ = ')'; }
    else p = put_s(p, ran);
    *p = 0;
    ds_lines(nx_grp ? a : "Private Call", ran, name);
    ds_call(band, my, "NXDN", ur, 0, msg);
}

/* NXDN: src[2] dst[2] (big-endian), group, band, RAN, kind */
static void nxdn_msg(const volatile uint8_t *d)
{
    nx_src = ((uint32_t)d[0] << 8) | d[1]; nx_dst = ((uint32_t)d[2] << 8) | d[3];
    nx_grp = d[4] != 0; nx_ran = d[6] & 63;
    if (lh.live && (lh.ysf != 2 || lh.src != nx_src || lh.dst != nx_dst)) call_change();
    if (!lh.live) lh_start(2, d[5] & 1, nx_src, nx_dst, !nx_grp, 0);
    call_band = d[5] & 1; call_live = 1;
    nxdn_ds(call_band);
    call_post();
    DISP_REFRESH();
    LAMP_REQUEST(0, 0);
}

/* Fs task: NXDN.DB answered for id (as ui_dmr_name) */
void ui_nxdn_name(uint32_t id)
{
    if (id == nx_src) call_do(CALL_NAME, 0);
}

/* M17 (DSP cmd 0x5F): src[6] dst[6] (base-40, big-endian), band, type hi, type lo, kind (0 LSF, 1 late entry) */
static void m17_call(const volatile uint8_t *in, char *out)    /* base-40 -> text, as libm17 (no 64-bit maths) */
{
    static const char cmap[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";
    uint8_t v[6];
    int i, n = 0, all1 = 1, nz;
    for (i = 0; i < 6; i++) { v[i] = in[i]; if (v[i] != 0xFF) all1 = 0; }
    if (all1) { put_s(out, "@ALL"); return; }
    if (v[0] > 0xEE || (v[0] == 0xEE && (v[1] > 0x6B || (v[1] == 0x6B && v[2] >= 0x28)))) {
        /* >= 40^9: '#' + value - 40^9 (if below 40^9 + 40^8), else reserved */
        int br = 0;
        static const uint8_t b9[6] = { 0xEE, 0x6B, 0x28, 0, 0, 0 };
        if (v[0] > 0xF4 || (v[0] == 0xF4 && (v[1] > 0x61 || (v[1] == 0x61 && v[2] >= 0x09)))) { out[0] = 0; return; }
        for (i = 5; i >= 0; i--) { int d = v[i] - b9[i] - br; br = d < 0; v[i] = (uint8_t)(d + (br ? 256 : 0)); }
        out[n++] = '#';
    }
    for (;;) {
        unsigned r = 0;
        for (nz = 0, i = 0; i < 6; i++) if (v[i]) nz = 1;
        if (!nz || n >= 10) break;
        for (i = 0; i < 6; i++) { unsigned x = (r << 8) | v[i]; v[i] = (uint8_t)(x / 40u); r = x % 40u; }
        out[n++] = cmap[r];
    }
    out[n] = 0;
}
static void m17_msg(const volatile uint8_t *d)
{
    char src[12], dst[12];
    int i, same = 1;
    m17_call(d, src); m17_call(d + 6, dst);
    for (i = 0; src[i] || lh.call[i]; i++) if (src[i] != lh.call[i]) { same = 0; break; }
    for (i = 0; same && (dst[i] || lh.dcall[i]); i++) if (dst[i] != lh.dcall[i]) same = 0;
    if (lh.live && (lh.ysf != 3 || !same)) call_change();
    if (!lh.live) {
        lh_start(3, d[12] & 1, 0, 0, 0, src);
        for (i = 0; i < 10 && dst[i]; i++) lh.dcall[i] = dst[i];
        lh.dcall[i] = 0;
    }
    {   /* UR as the channel's: "M17ALL" (broadcast), "M17ECHO", "M17672E" (reflector M17-672 E), else the callsign */
        char ur[12], *q = ur;
        const char *t = dst;
        if (!dst[0] || dst[0] == '@') t = "ALL";
        if (!dst[0] || dst[0] == '@' || (t[0] == 'E' && t[1] == 'C' && t[2] == 'H' && t[3] == 'O' && !t[4])) q = put_s(q, "M17");
        else if (t[0] == 'M' && t[1] == '1' && t[2] == '7' && t[3] == '-') { q = put_s(q, "M17"); t += 4; }
        for (; *t && q < ur + 8; t++) if (*t != ' ' && *t != '-') *q++ = *t;
        *q = 0;
        {   /* type field: CAN bits 7..10, encryption bits 3..4 */
            char msg[16];
            uint32_t ty = ((uint32_t)d[13] << 8) | d[14];
            q = put_dec(put_s(msg, "CAN "), (ty >> 7) & 15u);
            *q = 0;
            ds_lines((ty >> 3) & 3u ? "M17 ENC" : "M17", msg, 0);
            if ((ty >> 3) & 3u) q = put_s(q, " ENC");
            *q = 0;
            ds_call(d[12] & 1, src, "M17 ", ur, 0, msg);
        }
    }
    call_band = d[12] & 1; call_live = 1;
    call_post();
    DISP_REFRESH();
    LAMP_REQUEST(0, 0);
}

/* ---- POCSAG pages (DSP cmd 0x5E, 16-byte chunks; see src/dsp/hook.c pg_send) ---- */
void sd_page_line(const char *s, unsigned n);                           /* sdlook.c */
uint32_t pager_ric(void);                                               /* menu.c: 995 Pager RIC, 0 = not set */
#define PG_MAX 120
static char pg_text[PG_MAX + 1];
static int pg_len, pg_next = -1, pg_flags;
static uint32_t pg_ric;

/* ---- page -> stock APRS message: list entry, envelope icon, interrupt pop-up (full text), beep ----
 * The list code has no locks and shares the global message-builder pointer 0xC235E1B4 with
 * the stock posting helpers, so the list, the pop-up and the clock belong to the UI task: the DSP-control task only
 * queues them (uq_put), ui_loop_tick runs ui_queue_run. Messages are built here (same layout as c0030404):
 * header {u16 0x10, u16 dest, u32 event, u16 0, u16 len}, payload at +0xC. */
#define REC_TEMPLATE ((const void *)0xc007f284u)                           /* fresh 0x80-byte record */
#define REC_STAMP    ((void (*)(uint8_t *))0xc007f7f5u)                    /* timestamp -> rec + 0x13..0x17 */
#define LIST_DUP     ((int (*)(const uint8_t *))0xc007c905u)               /* 1 = already in the list */
#define LIST_ADD     ((int (*)(const uint8_t *))0xc007c869u)               /* 0 = stored */
#define UNREAD       (*(volatile uint8_t *)0xC235A811u)
#define ICON_MODE    (*(volatile uint8_t *)0xC235DE4Cu)                    /* c0039864(): 1 = icons shown */
#define RADIO_BUSY   ((int (*)(void))0xc0023415u)                          /* != 0: no message beep (TX etc.) */

/* the pop-up's top line ("A nM <call>", where the clock is): its builder c0050ac8 copies the callsign for every kind
   below 18 from the station buffer 0xC2359D6C. The pop-up dispatcher c00514cc clears that buffer for each pop-up and
   only a station pop-up (subtype 6) fills it, so a message pop-up (subtype 5, our pages) showed no sender.
   bl @ 0xC0050B3E (memcpy c00105de, Makefile) -> popup_call: empty -> the message record's sender (0xC235B80D) */
void popup_call(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    const volatile uint8_t *m = (const volatile uint8_t *)0xC235B80Du;
    uint32_t i;
    int msg = !src[0] && m[0];
    for (i = 0; i < n; i++) dst[i] = msg ? m[i] : src[i];
}

static uint8_t *ui_msg(uint32_t event, uint32_t len)
{
    uint8_t *q = msg_get(0x1a, len + 0xc, 0);
    if (!q) return 0;
    *(uint16_t *)q = 0x10; *(uint16_t *)(q + 2) = (uint16_t)(event >> 20); *(uint32_t *)(q + 4) = event;
    *(uint16_t *)(q + 8) = 0; *(uint16_t *)(q + 10) = (uint16_t)len;
    return q;
}

/* the list: index of slots newest first (0xFF end), count; records by slot */
#define LIST_IDX     ((const volatile uint8_t *)0xC235A748u)
#define LIST_CNT     (*(const volatile uint8_t *)0xC235A810u)
#define LIST_READ    ((void (*)(uint8_t *, uint32_t))0xc007ca55u)                /* rec, slot */
#define LIST_DEL     ((int (*)(uint32_t))0xc007ca65u)          /* slot: unread / icon / index / count, as the list's delete */

/* the stock's message pop-up: its record as posted (in the layout of a list record), its state byte (0 = closed, 2 = open
   over the main screen, with its own key table; 1 = inside a menu, whose keys stay), what is shown (5 = a message), the kind */
#define POPUP_REC    ((const uint8_t *)0xC235B80Cu)
#define POPUP(i)     (((const volatile uint8_t *)0xC235DE55u)[i])
/* A key-up closes an open pop-up: the pop-up's own PTT handler (c0051422). That cannot be left out: its key table has no
   handler for the release of PTT, the transmitter would stay on. So a received text's pop-up and beep wait until our
   acknowledgements are out (pager_tx.c sms_held), and a message pop-up that a data key-up of ours closes comes back after it.
   The text is in the list at once. */
int sms_held(void), sms_keyup(void);                     /* pager_tx.c */
static uint8_t held_rec[0x80] __attribute__((aligned(4)));
static uint8_t held_kind, held_text;                     /* UI task: held_rec waits for its pop-up (0 = nothing); a new text, with beep */
/* bl @ c0051428 (c0050970, Makefile), UI task: PTT closes the pop-up */
void popup_ptt(void)
{
    int i;
    if (sms_keyup() && !held_kind && POPUP(0) == 2 && POPUP(1) == 5) {
        for (i = 0; i < 0x80; i++) held_rec[i] = POPUP_REC[i];
        held_kind = POPUP(2); held_text = 0;
    }
    ((void (*)(void))0xc0050971u)();
}
/* each "nM" pop-up moves the list screen's cursor by one, for the new entry on top. bl @ c005089a (c005b36e, Makefile) -> here:
   not again for a pop-up whose entry was counted before (held, or shown a second time) */
#define LIST_MOVED   ((void (*)(uint32_t))0xc005b36fu)
static uint8_t pop_counted;                              /* such pop-ups on their way; UI task */
void popup_moved(uint32_t kind)
{
    if (kind == 6 && pop_counted) { pop_counted--; return; }
    LIST_MOVED(kind);
}
static int msg_popup(const uint8_t *rec, uint8_t kind)   /* 6 "nM" new message, 8 "oM" other message; 1 = posted */
{
    uint8_t *q;
    int i;
    if ((q = ui_msg(0x2102ae01u, 0x54)) != 0) {          /* interrupt pop-up (as c007dddc(rec, 6) -> c00253f4) */
        uint8_t *pl = q + 0xc;
        pl[0] = 0; pl[1] = 5; pl[2] = kind; pl[3] = 0;
        pl[4] = rec[0];
        for (i = 0; i < 9; i++) pl[5 + i] = rec[1 + i];
        pl[14] = rec[0x12]; pl[15] = rec[0x16]; pl[16] = rec[0x17];
        for (i = 0; i < 0x43; i++) pl[17 + i] = rec[0x21 + i];
        msg_put(0x1a, q);
    }
    return q != 0;
}
static void msg_beep(void)                               /* "new message" beep 0x24 (honours APRS RX Beep) */
{
    uint8_t *b;
    if (RADIO_BUSY()) return;
    b = msg_get(0x10, 4 + 0xc, 1);
    if (b) {
        *(uint16_t *)b = 0x10; *(uint16_t *)(b + 2) = 0xd; *(uint32_t *)(b + 4) = 0xd10001u;
        *(uint16_t *)(b + 8) = 0; *(uint16_t *)(b + 10) = 4;
        b[0xc] = 0x24; b[0xd] = b[0xe] = b[0xf] = 0;
        msg_put(0xd, b);
    }
}
static void popup_release(void)                          /* UI task: what waited for the end of our key-ups */
{
    if (sms_held() || msg_room(0x1a) < 256u) return;
    if (!held_kind) return;
    if (held_text || !POPUP(0)) {                        /* one that comes back does not cover a newer one */
        if (msg_popup(held_rec, held_kind) && held_kind == 6) pop_counted++;
        if (held_text) msg_beep();
    }
    held_kind = 0;
}

/* a received message {sender (up to 9 chars), text} -> list entry, envelope icon, pop-up "nM", beep. other: a page for
   somebody else (662 Monitor): only the pop-up, as the stock "oM" (other message). Not in the list: it holds 100 entries
   and never drops an unread one; and only the "nM" pop-up (kind 6) moves the list screen's cursor (c005b36e). hold: pop-up and beep later (popup_release) */
static void msg_to_aprs(const char *from, int fl, const char *txt, int n, int other, int hold)
{
    static uint8_t rec[0x80] __attribute__((aligned(4)));
    uint8_t *q;
    int i;
    for (i = 0; i < 0x20; i++) ((uint32_t *)rec)[i] = ((const uint32_t *)REC_TEMPLATE)[i];   /* (c0027b88 is ARM
                                                    code); by words: the byte loop's code clashed with the programming keys */
    rec[0] = 0x19;                                       /* received message */
    for (i = 0; i < 9; i++) rec[1 + i] = (uint8_t)(i < fl ? from[i] : ' ');
    rec[0x12] = 'M';
    REC_STAMP(rec);
    for (i = 0; i < 0x43; i++) rec[0x21 + i] = 0;
    if (n > 0x43) {                                      /* longer than a stock record: keep the start + ">>" */
        for (i = 0; i < 0x40; i++) rec[0x21 + i] = (uint8_t)txt[i];
        rec[0x21 + 0x40] = ' '; rec[0x21 + 0x41] = '>'; rec[0x21 + 0x42] = '>';
    } else for (i = 0; i < n; i++) rec[0x21 + i] = (uint8_t)txt[i];
    if (other || LIST_DUP(rec)) ;
    else if (LIST_ADD(rec) != 0) {                       /* full, the oldest entry unread: only the pop-up, which says so */
        static const char full[] = ">> (list full)";
        int m = n <= 0x43 - 12 ? n : 0x43 - 14;
        const char *f = n <= 0x43 - 12 ? full + 2 : full;
        while (*f) rec[0x21 + m++] = (uint8_t)*f++;
    } else {
        UNREAD = (uint8_t)(UNREAD + 1);
        if ((q = ui_msg(0x2102af01u, 4)) != 0) {         /* envelope icon (as c007ce08 -> c002548c(3, flag)) */
            q[0xc] = 3; q[0xd] = (uint8_t)(ICON_MODE == 1 && UNREAD != 0);
            msg_put(0x1a, q);
        }
    }
    arm_trail(0x42, (uint32_t)n, (uint32_t)other);
    if (hold) {                                          /* the last one held is shown: of a long text its start */
        for (i = 0; i < 0x80; i++) held_rec[i] = rec[i];
        held_kind = 6; held_text = 1;
        LIST_MOVED(6);
        return;
    }
    msg_popup(rec, other ? 8 : 6);
    if (!other) msg_beep();
}
/* UI task: a page we sent has no entry in the list (pager_tx.c): a pop-up like another station's message, no beep */
void list_full_note(const char to[9])
{
    static uint8_t rec[0x80] __attribute__((aligned(4)));
    static const char txt[] = "Sent, but the message list is full. Read or delete old entries.";
    int i;
    for (i = 0; i < 0x20; i++) ((uint32_t *)rec)[i] = ((const uint32_t *)REC_TEMPLATE)[i];
    rec[0] = 0x19; rec[0x12] = 'M';
    for (i = 0; i < 9; i++) rec[1 + i] = (uint8_t)to[i];
    REC_STAMP(rec);
    for (i = 0; i < 0x43; i++) rec[0x21 + i] = i < (int)sizeof txt - 1 ? (uint8_t)txt[i] : 0;
    msg_popup(rec, 8);
}
/* DSP-control task -> UI task; full: dropped (the page is in PAGES.CSV, DAPNET repeats news and time) */
enum { UQ_PAGE, UQ_OTHER, UQ_NEWS, UQ_ONEWS, UQ_TIME, UQ_SMS, UQ_SMSBAD };       /* UQ_SMS: a text over DMR, ric = the sender */
                                                         /* 662 Monitor: UQ_OTHER a page for somebody else, UQ_ONEWS news of a rubric not selected */
#define UQ_N 8u
static struct { uint32_t ric; uint8_t kind, r, slot, len; char t[PG_MAX]; } uq[UQ_N];
                                                         /* pages: r = sub-RIC; UQ_TIME: t = yy MM dd HH mm ss */
static volatile uint8_t uq_wr, uq_rd;
void ui_wake_dsp(void);                                  /* pghot.c */
static void uq_put(int kind, uint32_t ric, int r, int slot, const char *t, int n)
{
    uint32_t k = uq_wr % UQ_N;
    int i;
    if ((uint8_t)(uq_wr - uq_rd) >= UQ_N) return;
    if (n > PG_MAX) n = PG_MAX;
    uq[k].kind = (uint8_t)kind; uq[k].ric = ric; uq[k].r = (uint8_t)r; uq[k].slot = (uint8_t)slot; uq[k].len = (uint8_t)n;
    for (i = 0; i < n; i++) uq[k].t[i] = t[i];
    __asm__ volatile("" ::: "memory");                   /* the entry before its index */
    uq_wr++;
    ui_wake_dsp();
}
/* a text over DMR (pager_tx.c), or the note that ours was not acknowledged (pop-up only). Longer than a list entry: in parts,
   "1/2 " in front, the last one first, so that they read downwards in the list (newest on top) */
int ui_call_live(void) { return call_live; }
/* the timeslot of the DMR call shown, if it is on that band; 0 = not known, or no DMR call */
int ui_call_slot(int band) { return call_live && call_band == band && ds.kind == 1 && !dmr_p25 ? dmr_ts : 0; }
void sms_show(uint32_t id, const char *t, int n, int note)
{
    static const char *const sms_notes[] = { "Not delivered: no answer.", "Waits: channel in use.", "Delivered.", "Not sent: the last text is still on its way.", "Already on its way." };   /* pager_tx.c SN_ */
    char s[0x43];
    int k, i, l, parts = n <= 0x43 ? 1 : (n + 62) / 63;
    if (note) { const char *m = sms_notes[note - 1]; for (l = 0; m[l]; l++) ; uq_put(UQ_SMSBAD, id, 0, 0, m, l); return; }
    if (parts == 1) { uq_put(UQ_SMS, id, 0, 0, t, n); return; }
    for (k = parts - 1; k >= 0; k--) {
        s[0] = (char)('1' + k); s[1] = '/'; s[2] = (char)('0' + parts); s[3] = ' ';
        l = n - 63 * k; if (l > 63) l = 63;
        for (i = 0; i < l; i++) s[4 + i] = t[63 * k + i];
        uq_put(UQ_SMS, id, 0, 0, s, 4 + l);
    }
}
static void page_to_aprs(uint32_t ric, int func, const char *t, int n, int other)
{
    char from[10], *f = from;
    /* sender column, 9 chars: PG + RIC + sub-RIC A..D, 7 digits without the G (pager_tx.c pager_addr reads it: Reply).
       A (function 0) is a numeric page and shows no letter: the reply is text, unreadable on A, and goes to D */
    func &= 3;
    f = put_s(f, !func ? "PG" : ric > 999999u ? "P" : ric < 10u ? "PG0" : "PG"); f = put_dec(f, ric);
    if (func) *f++ = (char)('A' + func);
    msg_to_aprs(from, (int)(f - from), t, n, other, 0);
}

/* ---- DAPNET Skyper rubrics and time (src/arm/dapnet.c, menus 662..667) ----
 * A selected rubric's news goes to the list as sender = the rubric's name (else "R<nn>"), text "<rubric>/<slot>: <news>".
 * That prefix finds the earlier entry of the same rubric slot, also after a power cycle. The same news again (a hash of
 * the whole text in RAM; after a power cycle the stored start of the text) adds nothing; another text deletes that
 * entry and adds the new one on top (pop-up and beep as for a new message). */
const char *rubric_name(int r); int rubric_selected(int r); void rubric_learn(int r, const char *name, int n);
uint32_t pgclock_get(void);
#define TIME_SET   ((int (*)(const uint8_t *))0xc003b2c9u)       /* binary yy MM dd HH mm ss: 0 set, 2 invalid */
#define UTC_LOCAL  ((void (*)(uint8_t *))0xc003b555u)            /* in place, by the Time Zone setting (GPS sync) */
#define DAPNET_UTC 1                                             /* DAPNET's time page is UTC */
static uint32_t rb_hash[DAPNET_RUBRICS + 1][DAPNET_SLOTS + 1];   /* this power-on: hash of the slot's text, 0 none */
static uint32_t text_hash(const char *t, int n)
{
    uint32_t h = 2166136261u;
    int i;
    for (i = 0; i < n; i++) h = (h ^ (uint8_t)t[i]) * 16777619u;
    return h | 1u;
}
/* 662 Monitor: news of rubrics not selected, per slot: the text's hash (upper 14 bits) and how often it popped up. Twice at
   most: DAPNET repeats the news, and a pop-up can be lost (the next one replaces it, or no UI message was free). Apart
   from rb_hash: a rubric selected later still gets its list entry */
static uint16_t rb_popped[DAPNET_RUBRICS + 1][DAPNET_SLOTS + 1];
static int news_popped(int r, int slot, uint32_t h)     /* -> 1 = enough */
{
    uint16_t *p = &rb_popped[r][slot], v = (uint16_t)(h >> 16 & 0xFFFCu);
    if ((*p & 0xFFFCu) != v) *p = v;                     /* another text */
    if ((*p & 3u) >= 2u) return 1;
    (*p)++;
    return 0;
}
static void rubric_news(int r, int slot, const char *txt, int n, int other)      /* other: pop-up only (662 Monitor) */
{
    static char t[PG_MAX + 8];
    static uint8_t rec[0x80];
    char from[10], *p = t;
    const char *nm = rubric_name(r);
    int fl = 0, i, j, pl, len, found = -1;
    uint32_t h;
    if (nm) while (fl < 9 && nm[fl]) { from[fl] = nm[fl]; fl++; }
    else { from[fl++] = 'R'; if (r > 9) from[fl++] = (char)('0' + r / 10); from[fl++] = (char)('0' + r % 10); }
    p = put_dec(p, (uint32_t)r); *p++ = '/'; p = put_dec(p, (uint32_t)slot); *p++ = ':'; *p++ = ' ';
    pl = (int)(p - t);
    for (i = 0; i < n && p < t + sizeof t; i++) *p++ = txt[i];
    len = (int)(p - t);
    h = text_hash(t, len);
    if (other) { if (!news_popped(r, slot, h)) msg_to_aprs(from, fl, t, len, 1, 0); return; }
    if (rb_hash[r][slot] == h) return;                   /* the same news again */
    for (i = 0; i < LIST_CNT && i < 100 && LIST_IDX[i] != 0xFF; i++) {   /* the entry of this rubric slot */
        LIST_READ(rec, LIST_IDX[i]);
        if (rec[0] != 0x19 && rec[0] != 0x1C) continue;
        for (j = 0; j < pl && rec[0x21 + j] == (uint8_t)t[j]; j++) ;
        if (j == pl) { found = LIST_IDX[i]; break; }
    }
    if (found >= 0 && !rb_hash[r][slot]) {               /* after a power cycle: the stored text, or its start + " >>" */
        int cut = len > 0x43, m = cut ? 0x40 : len;
        const uint8_t *s = rec + 0x21;
        for (j = 0; j < m && s[j] == (uint8_t)t[j]; j++) ;
        if (j == m && (cut ? s[0x40] == ' ' && s[0x41] == '>' && s[0x42] == '>' : len == 0x43 || !s[len])) {
            rb_hash[r][slot] = h; return;
        }
    }
    rb_hash[r][slot] = h;
    if (found >= 0) LIST_DEL((uint32_t)found);
    msg_to_aprs(from, fl, t, len, 0, 0);
}
/* UI task (pghot.c ui_loop_tick, after every message) */
void pager_ui_note(void);                               /* pager_tx.c */
void sd_rubric_tick(void);                              /* sdlook.c */
void hang_check(void);                                  /* walk.c, DEBUG=1 */
void ui_queue_run(void)
{
    hang_check();
    pager_ui_note();
    sd_rubric_tick();
    if (call_redo && msg_room(0x10) >= 2560u) call_do(CALL_REDO, 0);   /* half the pool: it fits now */
    while (uq_rd != uq_wr && msg_room(0x1a) >= 256u) {   /* 1 KB in all, a page takes 128: the rest after these messages */
        uint32_t k = uq_rd % UQ_N;
        if (uq[k].kind == UQ_PAGE || uq[k].kind == UQ_OTHER)
            page_to_aprs(uq[k].ric, uq[k].r, uq[k].t, uq[k].len, uq[k].kind == UQ_OTHER);
        else if (uq[k].kind == UQ_NEWS || uq[k].kind == UQ_ONEWS)
            rubric_news(uq[k].r, uq[k].slot, uq[k].t, uq[k].len, uq[k].kind == UQ_ONEWS);
        else if (uq[k].kind == UQ_SMS || uq[k].kind == UQ_SMSBAD) {
            char from[12], *f = put_s(from, uq[k].ric > 9999999u ? "D" : "DM");
            f = put_dec(f, uq[k].ric);
            msg_to_aprs(from, (int)(f - from), uq[k].t, uq[k].len, uq[k].kind == UQ_SMSBAD, uq[k].kind == UQ_SMS && sms_held());
        }
        else TIME_SET((const uint8_t *)uq[k].t);
        __asm__ volatile("" ::: "memory");               /* done with the entry */
        uq_rd++;
    }
    popup_release();
}
static void dapnet_page(int *shown)
{
    static char t[PG_MAX];
    int r, slot, n, numeric = (pg_flags & 8) != 0;
    uint8_t dt[6];
    if (pg_flags & 0x40) {                               /* uncorrectable codewords: never names, news or the clock */
        if (pg_ric == DAPNET_RIC_NAME || pg_ric == DAPNET_RIC_NEWS || pg_ric == DAPNET_RIC_TIME) *shown = 1;
        return;
    }
    if (pg_ric == DAPNET_RIC_NAME && !numeric) {
        if ((n = dapnet_rubric_name(pg_text, pg_len, &r, t, sizeof t)) > 0) rubric_learn(r, t, n);
        *shown = 1;
    } else if (pg_ric == DAPNET_RIC_NEWS && !numeric) {
        if ((n = dapnet_rubric_news(pg_text, pg_len, &r, &slot, t, sizeof t)) >= 0 && (rubric_selected(r) || pgrx_get() == 3))
            uq_put(rubric_selected(r) ? UQ_NEWS : UQ_ONEWS, 0, r, slot, t, n);
        *shown = 1;
    } else if (pg_ric == DAPNET_RIC_TIME && numeric) {
        if (pgclock_get() && dapnet_time(pg_text, pg_len, dt) == 0) {
            if (DAPNET_UTC) UTC_LOCAL(dt);
            uq_put(UQ_TIME, 0, 0, 0, (const char *)dt, 6);
        }
        *shown = 1;
    }
}

/* one line for PAGES.CSV; DSP-control task only (one line buffer): received pages here, sent ones from pager_tx.c */
void page_csv(int band, int rate, uint32_t ric, int func, const char *type, int bad, const char *text, int n)
{
    static char line[220];
    static const char *const rate_s[3] = { "512", "1200", "2400" };
    char *p, *e = line + sizeof line - 4;
    uint8_t t[6];
    int i;
    uint32_t f = BAND_FREQ(band);
    /* PAGES.CSV: time,band,freq_mhz,bit_rate,ric,function,type (alpha, numeric, tone; sent: by us),errors
       (1 = uncorrectable codewords inside),"text" */
    p = line;
    TIME_GET(t, 1);
    *p++ = '2'; *p++ = '0'; p = put_2(p, t[0]); *p++ = '-'; p = put_2(p, t[1]); *p++ = '-'; p = put_2(p, t[2]);
    *p++ = ' '; p = put_2(p, t[3]); *p++ = ':'; p = put_2(p, t[4]); *p++ = ':'; p = put_2(p, t[5]); *p++ = ',';
    *p++ = band ? 'B' : 'A'; *p++ = ',';
    p = put_dec(p, f / 1000000u); *p++ = '.';
    { uint32_t r = f % 1000000u; int k; for (k = 100000; k; k /= 10) *p++ = (char)('0' + r / (uint32_t)k % 10); }
    *p++ = ',';
    p = put_s(p, rate_s[rate < 3 ? rate : 1]); *p++ = ',';
    p = put_dec(p, ric); *p++ = ',';
    *p++ = (char)('0' + (func & 3)); *p++ = ',';
    p = put_s(p, type); *p++ = ',';
    *p++ = bad ? '1' : '0'; *p++ = ',';
    *p++ = '"';
    for (i = 0; i < n && p < e; i++) {
        char c = text[i];
        if (c == '"') { *p++ = '"'; if (p >= e) break; }
        *p++ = (c < ' ' || c > '~') ? ' ' : c;
    }
    *p++ = '"'; *p++ = '\r'; *p++ = '\n';
    sd_page_line(line, (unsigned)(p - line));
}

extern int pager_rx_band;                       /* pager_tx.c: the band to send pages on */
static void page_done(void)
{
    int band = pg_flags & 1, rate = (pg_flags >> 1) & 3;
    arm_trail(0x41, pg_ric, (uint32_t)pg_flags << 8 | (uint32_t)pg_len);
    if (!pg_len && (!pager_ric() || pager_ric() != pg_ric)) return;   /* tone only: ours alone, noise makes others */
    pager_rx_band = band;
    if (!(pg_flags & 0x40) && poc_freq[band] != BAND_FREQ(band)) { poc_freq[band] = BAND_FREQ(band); call_do(CALL_SYNC, 0); }
    DISP_REFRESH();
    LAMP_REQUEST(0, 0);
    {   /* pop-up / APRS list only for our own RIC (menu 995); not set: every page (testing) */
        uint32_t mine = pager_ric();
        int shown = 0;
        dapnet_page(&shown);                             /* rubric names / news, time: never as plain pages */
        if (!pg_len) {                                   /* with date and time: the list refuses an entry it already has */
            char s[28], *p = put_s(s, "(tone ");
            uint8_t t[6];
            TIME_GET(t, 1);
            *p++ = (char)('A' + (pg_flags >> 4 & 3)); p = put_s(p, ") ");
            p = put_2(p, t[2]); *p++ = '.'; p = put_2(p, t[1]); p = put_s(p, ". ");
            p = put_2(p, t[3]); *p++ = ':'; p = put_2(p, t[4]); *p++ = ':'; p = put_2(p, t[5]);
            uq_put(UQ_PAGE, pg_ric, pg_flags >> 4 & 3, 0, s, (int)(p - s));
        }
        if (!shown && pg_len) {
            uint32_t m = pgrx_get();
            if (mine == pg_ric || (!mine && m != 3)) uq_put(UQ_PAGE, pg_ric, pg_flags >> 4 & 3, 0, pg_text, pg_len);
            else if (m == 3) uq_put(UQ_OTHER, pg_ric, pg_flags >> 4 & 3, 0, pg_text, pg_len);   /* Monitor: the others as "oM" */
        }
    }
    {   /* rubric news and names decoded, everything else as received */
        static char d[PG_MAX + 8];
        int n = (pg_flags & 8) ? -1 : dapnet_csv(pg_ric, pg_text, pg_len, d, sizeof d);
        page_csv(band, rate, pg_ric, pg_flags >> 4 & 3, !pg_len ? "tone" : (pg_flags & 8) ? "numeric" : "alpha",
                 (pg_flags & 0x40) != 0, n < 0 ? pg_text : d, n < 0 ? pg_len : n);
    }
}

void ui_page(const volatile uint8_t *d)
{
    int idx = d[0] & 0x7F, last = (d[0] & 0x80) != 0, i, from, n;
    if (idx == 0) {
        pg_ric = ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 8) | d[4];
        pg_len = d[5] > PG_MAX ? PG_MAX : d[5];
        pg_flags = d[1];
        for (i = 0; i < pg_len; i++) pg_text[i] = ' ';
        for (i = 0; i < 10 && i < pg_len; i++) pg_text[i] = (char)d[6 + i];
        pg_next = 1;
    } else {
        if (idx != pg_next) { pg_next = -1; return; }   /* lost a chunk: drop the page */
        from = 10 + 14 * (idx - 1);
        n = pg_len - from;
        for (i = 0; i < 14 && i < n; i++) pg_text[from + i] = (char)d[2 + i];
        pg_next = idx + 1;
    }
    pg_text[pg_len] = 0;
    if (last && pg_next > 0) { pg_next = -1; page_done(); }
}

/* call ended: keep the line as "last heard" */
static void end_msg(void)
{
    call_redo = 0;
    lh_end();
    ds_end();
    if (call_band < 0 || !call_live) return;
    call_live = 0;
    call_post();
    DISP_REFRESH();
}

/* inactive-kind redraw handler for dual mode (kinds 1..9): stock, then our line */
void dual_inactive(void)
{
    uint16_t bits;
    DUAL_INACTIVE();
    REDRAW_BITS(&bits);
    ur_update(bits);
    if (bits & 0x7F) call_do(CALL_SYNC, 0);     /* active-band elements were redrawn */
}

/* inactive-kind redraw handler for single-band mode (UI task) */
void single_strip(void)
{
    uint16_t bits;
    uint32_t band = INACTIVE_BAND & 1u;
    int i;
    const char *m;
    char *t = mode_txt[band];

    REDRAW_BITS(&bits);
    ur_update(bits);
    if (!(bits & 0x80)) return;
    PANE_ERASE();                       /* clears the pane area and stale dual-mode status icons */
    FREQ_POST(band);
    switch (BAND_CLASS(band)) {
    case 0:  m = poc_on(band) ? "POC" : "FM"; break;
    case 1:  m = poc_on(band) ? "POC" : ""; break;
    case 2:  m = "DR"; break;
    case 3:  { urmode_t u; parse_ur(band, &u); m = u.kind == 1 ? "DMR" : u.kind == 2 ? "YSF" : u.kind == 3 ? "NXD" : u.kind == 4 ? "M17" : u.kind == 5 ? "P25" : "DV"; } break;
    default: m = "";   break;
    }
    t[0] = band ? 'B' : 'A';
    t[1] = ' ';
    for (i = 0; i < 3 && m[i]; i++) t[2 + i] = m[i];
    for (; i < 3; i++) t[2 + i] = ' ';
    t[5] = 0;
    post_text(band ? 10 : 6, t);
    call_do(CALL_SYNC, 0);
}

/* Fs task: the SD database answered for talkgroup id */
void ui_tg_name(uint32_t id, const char *name)
{
    (void)name;
    if (!dmr_pc && id == dmr_dst) call_do(CALL_NAME, 0);
}
static void names_msg(void)                                       /* the current call again, with the names cached now */
{
    const char *c = 0, *n = 0;
    if (!ds.live || !call_live || call_band < 0) return;
    if (ds.kind == 3) nxdn_ds(call_band);
    else if (ds.kind == (dmr_p25 ? 5 : 1)) { sd_dmr_lookup(dmr_src, &c, &n); dmr_ds(call_band, c, n); }
    else return;
    call_post();
    DISP_REFRESH();
}

static volatile uint8_t call_busy, call_jobs, call_cmd;
static uint8_t call_dat[16];                                      /* the DSP message left behind (one at most: the last) */
__attribute__((target("arm"), noinline)) static uint32_t irq_off(void)
{
    uint32_t c, m;
    __asm__ volatile("mrs %0, cpsr\n\torr %1, %0, #0xC0\n\tmsr cpsr_c, %1" : "=r"(c), "=r"(m) :: "memory");
    return c;
}
__attribute__((target("arm"), noinline)) static void irq_back(uint32_t c) { __asm__ volatile("msr cpsr_c, %0" :: "r"(c) : "memory"); }

static void call_show(uint32_t cmd, const uint8_t *m)
{
    switch (cmd) {
    case 0x5A: dmr_msg(m); break;
    case 0x59: p25_msg(m); break;
    case 0x5B: ysf_msg(m); break;
    case 0x5D: nxdn_msg(m); break;
    default:   m17_msg(m); break;
    }
}

/* job: one CALL_* bit; CALL_MSG: cmd << 8 and its data */
static void call_do(uint32_t job, const volatile uint8_t *d)
{
    static uint8_t last[16], last_cmd;                            /* the call shown (its holder's alone) */
    uint32_t c, i, j, cmd;
    uint8_t m[16];
    c = irq_off();
    if (job & CALL_MSG) {
        for (i = 0; i < 16; i++) call_dat[i] = d[i];
        call_cmd = (uint8_t)(job >> 8);
        if (call_jobs & CALL_END) call_jobs = (uint8_t)((call_jobs & ~CALL_END) | CALL_END1);   /* the old call's end first */
    }
    call_jobs |= (uint8_t)job;
    if (call_busy) { irq_back(c); return; }
    call_busy = 1;
    while ((j = call_jobs) != 0) {
        call_jobs = 0; cmd = call_cmd;
        for (i = 0; i < 16; i++) m[i] = call_dat[i];
        irq_back(c);
        if (j & CALL_END1) end_msg();
        if (j & CALL_MSG) {
            for (i = 0; i < 16; i++) last[i] = m[i];
            last_cmd = cmd;
        }
        if ((j & CALL_MSG) || ((j & CALL_REDO) && call_redo && call_live)) {
            call_redo = 0;
            call_show(last_cmd, last);
        }
        if (j & CALL_END) end_msg();
        if (j & CALL_NAME) names_msg();
        if (j & CALL_SYNC) { mode_icon_sync(0); mode_icon_sync(1); call_post(); }
        c = irq_off();
    }
    call_busy = 0;
    irq_back(c);
}
/* DSP-control task */
void ui_dmr(const volatile uint8_t *d)  { call_do(CALL_MSG | 0x5A00u, d); }
void ui_p25(const volatile uint8_t *d)  { call_do(CALL_MSG | 0x5900u, d); }
void ui_ysf(const volatile uint8_t *d)  { call_do(CALL_MSG | 0x5B00u, d); }
void ui_nxdn(const volatile uint8_t *d) { call_do(CALL_MSG | 0x5D00u, d); }
void ui_m17(const volatile uint8_t *d)  { call_do(CALL_MSG | 0x5F00u, d); }
void ui_end(void) { call_do(CALL_END, 0); }
