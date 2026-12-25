/*
 * Digital TX frequency trim (TH-D74 V1.11).
 *
 * A reference 1 ppm off is 430 Hz at 433 MHz. FM and D-STAR don't mind, but MMDVM hotspots decode DMR/YSF/NXDN/M17
 * 4FSK badly that far off (YSF at the test hotspot: 0.2-0.6% BER within +-50 Hz, broken up at -100 Hz). The trim
 * moves the TX frequency of digital key-ups only, on every channel (VFO, memory, simplex):
 *
 *  - TX on (c00c5610) sends the TX frequency to the RF sub-MPU through c00632c4(hz, band) -> c00ac994 ('N' PLL
 *    word, 'E' + 10-digit Hz). The BL at 0xC00C561E comes to tx_freq(), which adds the trim when the key-up is
 *    digital: the PTT band is DV/DR and its UR call is a DMR/YSF/NXDN/M17 target (TXCFG, the same block the
 *    DSP uses to decide what to transmit).
 *
 * Menu Configuration > System > 996 "Digital TX Trim": -1000 .. +1000 Hz in 50 Hz steps, 0 Hz by default, for every
 * channel: it corrects this radio's own reference. A hotspot that is off itself is corrected there (RXOffset).
 * Up to V2.07 the first option was Auto: the DSP measured a DMR downlink against the discriminator's DC on idle noise.
 * Too inexact (two YSF calls of one hotspot 20 s apart gave +400 and -800 Hz; YSF wants +-75 Hz), and a value learned
 * from one hotspot broke YSF at another (12/2026).
 *
 * Menu plumbing: item 204 is a kind-0 list item. Its editor is
 * the new list-editor descriptor 130, appended to a copy of the 130 stock descriptors (0xC003ED5C; 5 literal
 * references repointed). The item -> editor lookup c003dea0 and the option-text getter c0003d54 (T1 strings) are
 * replaced through their first 8 bytes (ldr r3,[pc,#0]; bx r3; .word fn|1); ours fall back to the stock tables.
 */
#include <stdint.h>

#ifndef TRIM_HOST_TEST
#define SET_RD   ((int (*)(uint32_t, uint32_t, void *))0xc0010825u)
#define SET_WR   ((int (*)(uint32_t, uint32_t, const void *))0xc00108dbu)
#define MEMCPY   ((void (*)(void *, const void *, uint32_t))0xc00105dfu)
#define LANG     ((int (*)(void))0xc000fd59u)                              /* 1 = Japanese */
#define TX_SET   ((void (*)(uint32_t, uint32_t))0xc00632c5u)               /* stock: TX frequency to the sub-MPU */

#define TXCFG         ((volatile uint32_t *)0x80001F80u)                    /* ui.c publish_txcfg */
#define TXCFG_MAGIC   0x54524D44u
#define DISP_SEL      (*(volatile uint8_t *)0xC235E2F8u)                    /* active (PTT) band */
#define BAND_CLASS(b) (*(volatile uint8_t *)(0xC235D3C8u + (b) * 0x14u + 2u))   /* 0 FM, 3 DV, 2 DR */
#define LAMP_REQUEST  ((void (*)(uint32_t, uint32_t))0xc003975du)
#define TX_OFF        ((void (*)(void))0xc00c5899u)
/* a band's (1 A, 2 B) receive frequency in the radio task's channel state, as the stock TX getter c00c8a28 finds its
   neighbour, the transmit frequency with the shift applied; the second bank while c00c8dfa says 2 */
#define RF_BANK       ((uint32_t (*)(uint32_t))0xc00c8dfbu)
#define RX_HZ(b)      (*(volatile uint32_t *)(0xC2356730u + (b) * 0x24u + (RF_BANK(b) == 2u ? 0x130u : 0xA0u)))
#endif

/* settings 0x10EC: {u8 sel, u8 ~sel, s16 unused (up to V2.07: Auto's learned Hz)}. sel bits 0..5: 1..41 = -1000 + (n-1)*50 Hz,
   0 (Auto up to V2.07, or never set) = 0 Hz; menu 997 "MMDVM": bits 7..6 = 00 Off, 01 Terminal,
   11 Hotspot (the settings page has no other free bytes). 10 = Off too: DMR Simplex up to V2.10, now taken from the
   channel (tx_freq) */
#define TRIM_ADDR  0x10ECu
#define TRIM_NOPT  41
#define TRIM_ZERO  20                          /* option 0 Hz */
#define TRIM_STEP  50
#define SEL_TRIM   0x3Fu
#define SEL_TERM    0x40u
#define SEL_HS      0xC0u
typedef struct { uint8_t sel, nsel; int16_t unused; } trim_set_t;

static void trim_read(trim_set_t *t)
{
    SET_RD(TRIM_ADDR, 4, t);
    if ((uint8_t)~t->nsel != t->sel || (t->sel & SEL_TRIM) > TRIM_NOPT) { t->sel = 0; t->unused = 0x7FFF; }
}
static void trim_write(trim_set_t *t)
{
    t->nsel = (uint8_t)~t->sel;
    SET_WR(TRIM_ADDR, 4, t);
}

void arm_trail(uint32_t code, uint32_t a, uint32_t b);                       /* walk.c (crash trail) */
static uint8_t tx_lamp;                         /* digital TX on (tx_freq .. tx_off) */
uint32_t trim_get(void) { trim_set_t t; trim_read(&t); return t.sel & SEL_TRIM ? (t.sel & SEL_TRIM) - 1u : TRIM_ZERO; }   /* option */
int32_t tx_trim_hz(void) { return ((int32_t)trim_get() - TRIM_ZERO) * TRIM_STEP; }

void mmdvm_term_update(uint32_t set);           /* mmdvm.c */
uint32_t term_setting(void);
void term_poll(void) { mmdvm_term_update(term_setting()); }                  /* UI task (ui.c ur_update) */

static int digital_keyup(void)
{
    uint32_t kind = TXCFG[1] & 0xFFu, cls = BAND_CLASS(DISP_SEL & 1u);
    return TXCFG[0] == TXCFG_MAGIC && kind >= 1 && kind <= 5 && (cls == 2 || cls == 3);
}

/* backlight during digital TX: stock lights the display on key release and turns it off 10 s later (timer 0x8f),
   so a longer key-up went dark mid-transmission. c003975c(0, 1) lights it without the auto-off timer; TX off
   (c00c5898) restarts the timer, so it stays lit for the whole TX and 10 s after, as after a key press. */

uint32_t tx_trim_used;                          /* last applied trim (debug: ZR) */
extern uint8_t rf_inhibit, rf_blocked;
void mmdvm_tx_off(void);                         /* mmdvm.c: hotspot TX latch */           /* mmdvm.c: terminal-mode TX with the transmitter off */
void tx_freq(uint32_t hz, uint32_t band)        /* replaces bl c00632c4 @ 0xC00C561E (TX on) */
{
    int dig;
    /* DMR: a repeater or duplex hotspot always sends on another frequency than it receives. Without a transmit shift it
       is a simplex hotspot or a radio, which never answers the walk (walk.c): TXCFG mode bit 31. Here, because the DSP
       reads it when the ARM turns its TX on, which comes after this. The band from DISP_SEL, as TXCFG's: the stock's
       c00aaa7e is only the unit the radio task handled last, in this task (0xF) it may be the other band */
    if (rf_inhibit || hz != RX_HZ((DISP_SEL & 1u) + 1u)) TXCFG[1] &= ~(1u << 31);
    else TXCFG[1] |= 1u << 31;
    if (rf_inhibit) { rf_blocked++; return; }   /* interlock: no TX frequency/PLL in terminal mode */
    dig = digital_keyup();
    int32_t t = dig ? tx_trim_hz() : 0;
    tx_trim_used = (uint32_t)t;
    arm_trail(1, band | (uint32_t)dig << 8, (uint32_t)t);
    TX_SET((uint32_t)((int32_t)hz + t), band);
    if (dig) { LAMP_REQUEST(0, 1); tx_lamp = 1; }
}
void tx_off(void)                               /* replaces bl c00c5898 @ 0xC00C582C (back to RX) */
{
    arm_trail(2, 0, 0);
    TX_OFF();
    rf_inhibit = 0;
    mmdvm_tx_off();
    if (tx_lamp) { tx_lamp = 0; LAMP_REQUEST(0, 0); }
}

/* ---- menu item 204 "Digital TX Trim": list editor 130 ---- */
void trim_set(uint32_t v)
{
    trim_set_t t;
    trim_read(&t);
    t.sel = (uint8_t)((t.sel & SEL_HS) | ((v < TRIM_NOPT ? v : TRIM_ZERO) + 1u));
    trim_write(&t);
}

#ifndef TRIM_HOST_TEST                          /* the rest: menu plumbing */
/* ---- menu item 205 "MMDVM" (997): list editor 131: Off / Terminal (mmdvm.c: D-STAR to and from an MMDVM host on
   USB/Bluetooth, transmitter off) / Hotspot (mmdvm.c: the same host link with the transmitter on: band A is the host's
   D-STAR RF side) ---- */
uint32_t term_setting(void)                     /* 0 off, 1 MMDVM Terminal, 2 MMDVM Hotspot */
{
    trim_set_t t;
    trim_read(&t);
    return (t.sel & SEL_HS) == SEL_HS ? 2u : (t.sel & SEL_HS) == SEL_TERM ? 1u : 0u;
}
uint32_t hs_get(void) { return term_setting(); }
void hs_set(uint32_t v)
{
    trim_set_t t;
    trim_read(&t);
    t.sel = (uint8_t)((t.sel & SEL_TRIM) | (v == 2u ? SEL_HS : v == 1u ? SEL_TERM : 0u));
    trim_write(&t);
    mmdvm_term_update(term_setting());
}
#define T1_HS 0x7100
__attribute__((aligned(4))) const int16_t hs_opts[3] = { 1, T1_HS, T1_HS + 1 };      /* 1 = the stock's "Off" */

/* menu item 207 "DMR Color Code" (992): list editor 132, value in menu.c */
#define T1_CC 0x7200
__attribute__((aligned(4))) const int16_t cc_opts[16] = {
    T1_CC, T1_CC + 1, T1_CC + 2, T1_CC + 3, T1_CC + 4, T1_CC + 5, T1_CC + 6, T1_CC + 7,
    T1_CC + 8, T1_CC + 9, T1_CC + 10, T1_CC + 11, T1_CC + 12, T1_CC + 13, T1_CC + 14, T1_CC + 15 };

/* digipeater (digi.c): On/Off lists use the stock T1 texts 1 "Off" / 2 "On"; UIcheck 0..250 s; substitution */
uint32_t dgmy_get(void); void dgmy_set(uint32_t v); uint32_t dgcheck_get(void); void dgcheck_set(uint32_t v);
uint32_t dgdigi_get(void); void dgdigi_set(uint32_t v); uint32_t dgflood_get(void); void dgflood_set(uint32_t v);
uint32_t dgsubst_get(void); void dgsubst_set(uint32_t v); uint32_t dgtrace_get(void); void dgtrace_set(uint32_t v);
uint32_t agc_get(void); void agc_set(uint32_t v);
uint32_t dmrmon_get(void); void dmrmon_set(uint32_t v);
uint32_t ovcm_get(void); void ovcm_set(uint32_t v);
uint32_t pgrate_get(void); void pgrate_set(uint32_t v); uint32_t pgcall_get(void); void pgcall_set(uint32_t v);
__attribute__((aligned(4))) const int16_t onoff_opts[2] = { 1, 2 };
#define T1_SUBST 0x7300
__attribute__((aligned(4))) const int16_t subst_opts[3] = { T1_SUBST, T1_SUBST + 1, T1_SUBST + 2 };
__attribute__((aligned(4))) const int16_t agc_opts[4] = { 1, T1_SUBST + 3, T1_SUBST + 4, T1_SUBST + 5 };
__attribute__((aligned(4))) const int16_t dmrmon_opts[4] = { T1_SUBST + 6, T1_SUBST + 8, T1_SUBST + 9, T1_SUBST + 7 };
__attribute__((aligned(4))) const int16_t pgrate_opts[3] = { T1_SUBST + 10, T1_SUBST + 11, T1_SUBST + 12 };
__attribute__((aligned(4))) const int16_t ysftx_opts[2] = { T1_SUBST + 13, T1_SUBST + 14 };
/* Pager RX (662): Off, On (stock texts 1, 2), Named, Monitor; Rubric 1..10 (670..679): Off and the rubrics whose name
   was learned, plus every selected one (rb_list, rebuilt by each rubric getter; the shared descriptor max follows it) */
#define T1_RB   0x7500
#define T1_PGRX 0x7600
uint32_t pgrx_get(void); void pgrx_set(uint32_t v); uint32_t pgclock_get(void); void pgclock_set(uint32_t v);
uint32_t pos_get(void); void pos_set(uint32_t v);
uint32_t ysftx_get(void); void ysftx_set(uint32_t v);
uint32_t rubric_get(int k); void rubric_set(int k, uint32_t v); const char *rubric_name(int r); int rubric_selected(int r);
__attribute__((aligned(4))) const int16_t pgrx_opts[4] = { 1, 2, T1_PGRX, T1_PGRX + 1 };
__attribute__((aligned(4))) int16_t rb_opts[96];
static uint8_t rb_vals[96];
extern uint8_t le_desc[];
static int rb_build(void)                       /* -> number of options */
{
    int r, n = 0, d;
    rb_opts[n] = T1_RB; rb_vals[n++] = 0;
    for (r = 1; r <= 95; r++)
        if (rubric_name(r) || rubric_selected(r)) { rb_opts[n] = (int16_t)(T1_RB + r); rb_vals[n++] = (uint8_t)r; }
    for (d = 147; d <= 156; d++) ((volatile uint8_t *)le_desc)[d * 20 + 1] = (uint8_t)(n - 1);
    return n;
}
static uint32_t rb_get(int k)
{
    int i, n = rb_build();
    uint32_t v = rubric_get(k);
    for (i = 0; i < n; i++) if (rb_vals[i] == v) return (uint32_t)i;
    return 0;
}
static void rb_set(int k, uint32_t i) { rubric_set(k, i < 96 ? rb_vals[i] : 0); }
#define RB_GS(k) uint32_t rb##k##_get(void) { return rb_get(k); } void rb##k##_set(uint32_t v) { rb_set(k, v); }
RB_GS(0) RB_GS(1) RB_GS(2) RB_GS(3) RB_GS(4) RB_GS(5) RB_GS(6) RB_GS(7) RB_GS(8) RB_GS(9)
#define T1_CHECK 0x7400
#define CHECK_MAX 250
#define C10(n) T1_CHECK + (n), T1_CHECK + (n) + 1, T1_CHECK + (n) + 2, T1_CHECK + (n) + 3, T1_CHECK + (n) + 4, \
                T1_CHECK + (n) + 5, T1_CHECK + (n) + 6, T1_CHECK + (n) + 7, T1_CHECK + (n) + 8, T1_CHECK + (n) + 9
#define C50(n) C10(n), C10((n) + 10), C10((n) + 20), C10((n) + 30), C10((n) + 40)
__attribute__((aligned(4))) const int16_t check_opts[CHECK_MAX + 1] = { C50(0), C50(50), C50(100), C50(150), C50(200),
                                                                        T1_CHECK + 250 };

#define T1_OURS 0x7000
__attribute__((aligned(4))) const int16_t trim_opts[TRIM_NOPT] = {
#define O8(n) T1_OURS + (n), T1_OURS + (n) + 1, T1_OURS + (n) + 2, T1_OURS + (n) + 3, \
              T1_OURS + (n) + 4, T1_OURS + (n) + 5, T1_OURS + (n) + 6, T1_OURS + (n) + 7
    O8(0), O8(8), O8(16), O8(24), O8(32), T1_OURS + 40
};

/* list-editor descriptors: copy of the 130 stock ones (20 B each) + ours, 130 (trim), 131 (hotspot), 132 (colour code):
   {u8 min, u8 max, u8 default, u8 0x5f, get(), set(v), extra, s16 *options} */
#ifndef MENU_SRC
#error "MENU_SRC: firmware image to copy the stock descriptors from"
#endif
__asm__(
    "    .section .rodata.le_desc, \"a\"\n"
    "    .balign 4\n"
    "    .global le_desc\n"
    "le_desc:\n"
    "    .incbin \"" MENU_SRC "\", 0x3ed5c, 2600\n"
    "    .byte 0, 40, 20, 0x5f\n"
    "    .word trim_get, trim_set, 0, trim_opts\n"
    "    .byte 0, 2, 0, 0x5f\n"
    "    .word hs_get, hs_set, 0, hs_opts\n"
    "    .byte 0, 15, 1, 0x5f\n"
    "    .word cc_get, cc_set, 0, cc_opts\n"
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word dgmy_get, dgmy_set, 0, onoff_opts\n"          /* 133 Digipeat(MyCall) */
    "    .byte 0, 250, 28, 0x5f\n"
    "    .word dgcheck_get, dgcheck_set, 0, check_opts\n"    /* 134 UIcheck */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word dgdigi_get, dgdigi_set, 0, onoff_opts\n"      /* 135 UIdigipeat */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word dgflood_get, dgflood_set, 0, onoff_opts\n"    /* 136 UIflood */
    "    .byte 0, 2, 0, 0x5f\n"
    "    .word dgsubst_get, dgsubst_set, 0, subst_opts\n"    /* 137 UIfloodSubstitution */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word dgtrace_get, dgtrace_set, 0, onoff_opts\n"    /* 138 UItrace */
    "    .byte 0, 3, 2, 0x5f\n"
    "    .word agc_get, agc_set, 0, agc_opts\n"              /* 139 Voice AGC (menu.c): Off, Low, Normal, High */
    "    .byte 0, 3, 0, 0x5f\n"
    "    .word dmrmon_get, dmrmon_set, 0, dmrmon_opts\n"    /* 140 DMR RX (menu.c): TG, TS, TG+TS Filter, Monitor */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word ovcm_get, ovcm_set, 0, onoff_opts\n"          /* 141 DMR OVCM (menu.c): Off, On */
    "    .byte 0, 2, 0, 0x5f\n"
    "    .word pgrate_get, pgrate_set, 0, pgrate_opts\n"    /* 142 Pager TX Rate (menu.c): 512, 1200, 2400 */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word pgcall_get, pgcall_set, 0, onoff_opts\n"      /* 143 Pager TX Call (menu.c): Off, On */
    "    .byte 0, 3, 1, 0x5f\n"
    "    .word pgrx_get, pgrx_set, 0, pgrx_opts\n"          /* 144 Pager RX (menu.c): Off, On, Named, Monitor */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word pgclock_get, pgclock_set, 0, onoff_opts\n"  /* 145 Pager Clock (menu.c): Off, On */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word ysftx_get, ysftx_set, 0, ysftx_opts\n"      /* 146 YSF TX (menu.c): DN, VW */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb0_get, rb0_set, 0, rb_opts\n"              /* 147 Rubric 1 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb1_get, rb1_set, 0, rb_opts\n"              /* 148 Rubric 2 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb2_get, rb2_set, 0, rb_opts\n"              /* 149 Rubric 3 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb3_get, rb3_set, 0, rb_opts\n"              /* 150 Rubric 4 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb4_get, rb4_set, 0, rb_opts\n"              /* 151 Rubric 5 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb5_get, rb5_set, 0, rb_opts\n"              /* 152 Rubric 6 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb6_get, rb6_set, 0, rb_opts\n"              /* 153 Rubric 7 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb7_get, rb7_set, 0, rb_opts\n"              /* 154 Rubric 8 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb8_get, rb8_set, 0, rb_opts\n"              /* 155 Rubric 9 (max: rb_build) */
    "    .byte 0, 0, 0, 0x5f\n"
    "    .word rb9_get, rb9_set, 0, rb_opts\n"              /* 156 Rubric 10 (max: rb_build) */
    "    .byte 0, 1, 0, 0x5f\n"
    "    .word pos_get, pos_set, 0, onoff_opts\n"          /* 157 YSF/M17 Position (menu.c): Off, On */
    "    .text\n");

/* item -> list editor (replaces c003dea0): stock {u16 item, u16 editor} pairs at 0xC003DECC, 0xFFFF end, else 0 */
uint32_t le_lookup(uint32_t item)
{
    const volatile uint16_t *p = (const volatile uint16_t *)0xc003deccu;
    if (item == 204) return 130;
    if (item == 205) return 131;
    if (item == 207) return 132;
    if (item == 217) return 139;
    if (item == 218) return 140;
    if (item == 219) return 141;
    if (item == 220) return 146;                                /* 653 */
    if (item == 221) return 157;                                /* 654 */
    if (item >= 222 && item <= 225) return 142 + (item - 222);  /* 660..663 */
    if (item >= 226 && item <= 235) return 147 + (item - 226);  /* 670..679 */
    if (item >= 208 && item <= 216) {
        static const uint8_t dg_ed[9] = { 133, 134, 135, 0, 136, 0, 137, 138, 0 };
        return dg_ed[item - 208];
    }
    for (; p[0] != 0xFFFFu; p += 2)
        if (p[0] == item) return p[1] & 0xFFu;
    return 0;
}

/* option text (replaces c0003d54): ours for T1_OURS..+81, else the stock T1 table (40 B: EN 20, JP 20) */
static char *put_hz(char *p, int32_t hz)
{
    char d[6];
    int n = 0;
    uint32_t v;
    *p++ = hz < 0 ? '-' : '+';
    v = (uint32_t)(hz < 0 ? -hz : hz);
    do { d[n++] = (char)('0' + v % 10u); v /= 10u; } while (v && n < 6);
    while (n) *p++ = d[--n];
    *p++ = ' '; *p++ = 'H'; *p++ = 'z';
    return p;
}
void t1_text(char *dst, int idx)
{
    char t[20], *p = t;
    int i;
    if (idx >= T1_HS && idx <= T1_HS + 1) {
        static const char *const hs_txt[2] = { "Terminal", "Hotspot" };
        const char *s = hs_txt[idx - T1_HS];
        for (i = 0; i < 20; i++) { dst[i] = *s; if (*s) s++; }
        return;
    }
    if (idx >= T1_SUBST && idx <= T1_SUBST + 14) {  /* UIfloodSubstitution; Voice AGC; DMR RX; Pager TX Rate; YSF TX */
        static const char sub_txt[15][20] = { "First", "ID", "NOID", "Low", "Normal", "High", "TG Filter", "Monitor",
                                              "TS Filter", "TG+TS Filter", "512", "1200", "2400", "DN", "VW" };
        MEMCPY(dst, sub_txt[idx - T1_SUBST], 20);
        return;
    }
    if (idx >= T1_PGRX && idx <= T1_PGRX + 1) {
        const char *s = idx == T1_PGRX ? "Named" : "Monitor";
        for (i = 0; i < 20; i++) { dst[i] = *s; if (*s) s++; }
        return;
    }
    if (idx >= T1_RB && idx <= T1_RB + 95) {    /* "Off", "41", "41 DX-Info" */
        int v = idx - T1_RB;
        const char *nm = rubric_name(v);
        if (!v) { *p++ = 'O'; *p++ = 'f'; *p++ = 'f'; }
        else {
            if (v > 9) *p++ = (char)('0' + v / 10);
            *p++ = (char)('0' + v % 10);
            if (nm) { *p++ = ' '; for (i = 0; i < 17 && nm[i] && p < t + 19; i++) *p++ = nm[i]; }
        }
        while (p < t + 20) *p++ = 0;
        for (i = 0; i < 20; i++) dst[i] = t[i];
        return;
    }
    if (idx >= T1_CHECK && idx <= T1_CHECK + CHECK_MAX) {
        int v = idx - T1_CHECK, n = 0;
        char d[3];
        do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) *p++ = d[--n];
        *p++ = ' '; *p++ = 's'; *p++ = 'e'; *p++ = 'c';
        while (p < t + 20) *p++ = 0;
        for (i = 0; i < 20; i++) dst[i] = t[i];
        return;
    }
    if (idx >= T1_CC && idx <= T1_CC + 15) {
        int v = idx - T1_CC;
        for (i = 0; i < 20; i++) dst[i] = 0;
        if (v > 9) { *dst++ = '1'; v -= 10; }
        *dst = (char)('0' + v);
        return;
    }
    if (idx < T1_OURS || idx >= T1_OURS + TRIM_NOPT) {
        MEMCPY(dst, (const char *)0xc0003d88u + idx * 40 + (LANG() == 1 ? 20 : 0), 20);
        return;
    }
    if (idx == T1_OURS + TRIM_ZERO) {
        *p++ = '0'; *p++ = ' '; *p++ = 'H'; *p++ = 'z';
    } else p = put_hz(p, (idx - T1_OURS - TRIM_ZERO) * TRIM_STEP);
    while (p < t + 20) *p++ = 0;
    for (i = 0; i < 20; i++) dst[i] = t[i];
}
#endif /* TRIM_HOST_TEST */
