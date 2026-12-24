/*
 * "DMR ID" menu item for the TH-D74 (V1.11): Configuration > System > 993 (new item 201, after 999 Reset).
 *
 *  - the menu item table (201 x 16 B at 0xC012F138, code follows it) is relocated to menu_items[202]
 *    (stock bytes + item 201); its 6 literal references and 2 adr instructions are redirected, the
 *    item-count bounds raised by one and the System subgroup grown from 3 to 4 items;
 *  - item 201 is a stock text-entry item (kind 3) using the free editor descriptor 41 with a
 *    digits-only key map / character set and our get/set;
 *  - its label comes from a hook on the label getter 0xC0000238 (label indices cannot reach the
 *    patch area);
 *  - the value is stored at settings 0x10F0 as {id, ~id} (unused bytes of settings page 0x1000;
 *    saved to flash by the stock settings writer; erased / foreign data reads as "not set").
 */
#include <stdint.h>

#define SET_RD   ((int (*)(uint32_t, uint32_t, void *))0xc0010825u)        /* addr, len, dst */
#define SET_WR   ((int (*)(uint32_t, uint32_t, const void *))0xc00108dbu)  /* addr, len, src; posts the flash save */
#define MEMCPY   ((void (*)(void *, const void *, uint32_t))0xc00105dfu)
#define LANG     ((int (*)(void))0xc000fd59u)                              /* 1 = Japanese */
#define DMRID_ADDR 0x10F0u
#define DMRID_MAX  16777215u

/* ---- relocated menu item table: the stock 201 entries + item 201 "DMR ID" ---- */
#ifndef MENU_SRC
#error "MENU_SRC: firmware image to copy the stock item table from"
#endif
__asm__(
    "    .section .rodata.menu_items, \"a\"\n"
    "    .balign 4\n"
    "    .global menu_items\n"
    "menu_items:\n"
    "    .incbin \"" MENU_SRC "\", 0x12f138, 3216\n"     /* 201 x 16 B */
    /* item 201: label 0x7F01 (t0_label), kind 3 (text entry), visible, no enable check,
       row formatter 0xc013016f (stock kind-3: shows get()) */
    "    .hword 0x7F01\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 202: "NXDN ID" (label 0x7F02), same kind */
    "    .hword 0x7F02\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 203: "Pager RIC" (label 0x7F03), same kind */
    "    .hword 0x7F03\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 204: "Digital TX Trim" (label 0x7F04), kind 0 = list editor (130, trim.c), row formatter 0xc013014f
       (stock kind-0: shows the current option's text) */
    "    .hword 0x7F04\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 205: "Hotspot / Terminal" (label 0x7F05), kind 0 = list editor 131 (trim.c): DMR Duplex / DMR Simplex /
       MMDVM Terminal */
    "    .hword 0x7F05\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 206: "P25 NAC" (label 0x7F06), kind 3 (text entry, editor 47: hex) */
    "    .hword 0x7F06\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 207: "DMR Color Code" (label 0x7F07), kind 0 = list editor 132 (trim.c): 0..15. Shown as 992 (below) */
    "    .hword 0x7F07\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* items 208..216: APRS > 59x "Digipeater" (digi.c), menus 590..598 */
    /* item 208 (590): Digipeat(MyCall), list editor 133 */
    "    .hword 0x7F09\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 209 (591): UIcheck, list editor 134 */
    "    .hword 0x7F0A\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 210 (592): UIdigipeat, list editor 135 */
    "    .hword 0x7F0B\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 211 (593): UIdigi Aliases, text editor 48 */
    "    .hword 0x7F0C\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 212 (594): UIflood, list editor 136 */
    "    .hword 0x7F0D\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 213 (595): UIflood Alias, text editor 49 */
    "    .hword 0x7F0E\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 214 (596): UIfloodSubstitution, list editor 137 */
    "    .hword 0x7F0F\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 215 (597): UItrace, list editor 138 */
    "    .hword 0x7F10\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 216 (598): UItrace Alias, text editor 50 */
    "    .hword 0x7F11\n"
    "    .byte 3, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013016f\n"
    /* item 217 (650): Digital > Digital Audio > "Voice AGC", list editor 139 (trim.c): Off / On */
    "    .hword 0x7F13\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 218 (651): Digital > Digital Audio > "DMR RX", list editor 140 (trim.c): TG Filter / Monitor */
    "    .hword 0x7F14\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 219 (652): Digital > Digital Audio > "DMR OVCM", list editor 141 (trim.c): Off / On */
    "    .hword 0x7F15\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 220 (653): Digital > Digital Audio > "YSF TX", list editor 146 (trim.c): DN / VW */
    "    .hword 0x7F1B\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 221 (654): Digital > Digital Audio > "YSF/M17 Position", list editor 157 (trim.c): Off / On */
    "    .hword 0x7F27\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 222 (660): "Pager TX Rate", list editor 142: 512 / 1200 / 2400 bit/s (66x "Pager" submenu) */
    "    .hword 0x7F16\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 223 (661): "Pager TX Call", list editor 143: Off / On (the sender's callsign in front of the text) */
    "    .hword 0x7F17\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 224 (662): "Pager RX", list editor 144: Off / On / Named / Monitor */
    "    .hword 0x7F19\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 225 (663): "Pager Clock", list editor 145: Off / On (DAPNET time page sets the clock) */
    "    .hword 0x7F1A\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 226 (670): "Rubric 1", list editor 147: Off / the learned rubrics */
    "    .hword 0x7F1D\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 227 (671): "Rubric 2", list editor 148: Off / the learned rubrics */
    "    .hword 0x7F1E\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 228 (672): "Rubric 3", list editor 149: Off / the learned rubrics */
    "    .hword 0x7F1F\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 229 (673): "Rubric 4", list editor 150: Off / the learned rubrics */
    "    .hword 0x7F20\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 230 (674): "Rubric 5", list editor 151: Off / the learned rubrics */
    "    .hword 0x7F21\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 231 (675): "Rubric 6", list editor 152: Off / the learned rubrics */
    "    .hword 0x7F22\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 232 (676): "Rubric 7", list editor 153: Off / the learned rubrics */
    "    .hword 0x7F23\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 233 (677): "Rubric 8", list editor 154: Off / the learned rubrics */
    "    .hword 0x7F24\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 234 (678): "Rubric 9", list editor 155: Off / the learned rubrics */
    "    .hword 0x7F25\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    /* item 235 (679): "Rubric 10", list editor 156: Off / the learned rubrics */
    "    .hword 0x7F26\n"
    "    .byte 0, 0, 0, 0\n"
    "    .hword 0\n"
    "    .word 0\n"
    "    .word 0xc013014f\n"
    "    .text\n");

/* text-editor item -> descriptor id map (stock pairs at 0xc005e614 + ours), 0xFFFF terminated */
__attribute__((aligned(4))) const uint16_t str_map[] = { 153, 1, 61, 8, 95, 15, 97, 16, 100, 11, 108, 17, 109, 18, 112, 19,
                             201, 41, 202, 42, 203, 43, 206, 47, 211, 48, 213, 49, 216, 50, 0xFFFF, 0 };

/* digits-only key map (11 keys x 19 B multi-tap lists: keys 0..9, then the extra key) and
   character set (page 1 = the one stock uses for ASCII) */
static const char dig_keys[11][19] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "" };
#define EMPTY_KEYS ((const void *)0xc011ea70u)
const void *const dig_cs1[6] = { EMPTY_KEYS, dig_keys, EMPTY_KEYS, EMPTY_KEYS, EMPTY_KEYS, EMPTY_KEYS };
typedef struct { const char *chars; uint16_t count, first; } cs_page_t;
#define EMPTY_CS { (const char *)0xc011f87cu, 0, 0 }
const cs_page_t dig_cs2[6] = { EMPTY_CS, { "0123456789", 10, '0' }, EMPTY_CS, EMPTY_CS, EMPTY_CS, EMPTY_CS };
/* hex: keys 2 / 3 multi-tap to A-C / D-F (as on the stock callsign keypad) */
static const char hex_keys[11][19] = { "0", "1", "2ABC", "3DEF", "4", "5", "6", "7", "8", "9", "" };
const void *const hex_cs1[6] = { EMPTY_KEYS, hex_keys, EMPTY_KEYS, EMPTY_KEYS, EMPTY_KEYS, EMPTY_KEYS };
const cs_page_t hex_cs2[6] = { EMPTY_CS, { "0123456789ABCDEF", 16, '0' }, EMPTY_CS, EMPTY_CS, EMPTY_CS, EMPTY_CS };

/* ---- value ---- */
uint32_t dmr_my_id(void)                        /* 0 = not set; any task */
{
    uint32_t v[2];
    SET_RD(DMRID_ADDR, 8, v);
    return (v[1] == ~v[0] && v[0] - 1u < DMRID_MAX) ? v[0] : 0;
}

void dmrid_get(char *buf)                       /* editor / menu row: decimal, empty when not set */
{
    uint32_t id = dmr_my_id();
    char d[10];
    int n = 0;
    if (!id) { buf[0] = 0; return; }
    while (id && n < 10) { d[n++] = (char)('0' + id % 10u); id /= 10u; }
    while (n) *buf++ = d[--n];
    *buf = 0;
}

void dmrid_set(const char *buf)                 /* editor commit */
{
    uint32_t v = 0, w[2];
    int n = 0;
    while (n < 8 && buf[n] >= '0' && buf[n] <= '9') v = v * 10u + (uint32_t)(buf[n++] - '0');
    if (n && v - 1u < DMRID_MAX) { w[0] = v; w[1] = ~v; }
    else { w[0] = 0xFFFFFFFFu; w[1] = 0xFFFFFFFFu; }   /* empty / out of range: not set */
    SET_WR(DMRID_ADDR, 8, w);
}

/* NXDN ID (16-bit unit ID, Configuration > System > 994) and the P25 NAC setting (998): settings 0x10F8 as
   {w, ~w}, w = NXDN ID (bits 0..15, 0 = not set) | P25 NAC word << 16. The NAC word was always 0 in the older
   {id, ~id} format, which reads as "Auto, nothing learned"; erased flash (no valid pair) reads the same. */
#define NXDNID_ADDR 0x10F8u
#define P25_FIXED   0x8000u                     /* NAC word bit 15: fixed NAC (bits 0..11); else Auto, bits 0..11 =
                                                   the learned NAC (0 = none) */
#define P25_NAC_DEFAULT 0x293u                  /* MMDVMHost default */
#define PG_RATE_F   (3u << 12)                  /* NAC word bits 12..13: Pager TX Rate (660) 0 = 1200, 1 = 512, 2 = 2400,
                                                   so an erased / older word reads 1200 */
#define PG_CALL_OFF (1u << 14)                  /* NAC word bit 14: Pager TX Call (661) Off; On in an erased / older word */
#define PG_BITS     (PG_RATE_F | PG_CALL_OFF)
static void nx_read(uint32_t *id, uint32_t *nacw)
{
    uint32_t v[2];
    SET_RD(NXDNID_ADDR, 8, v);
    if (v[1] != ~v[0]) { *id = 0; *nacw = 0; return; }
    *id = v[0] & 0xFFFFu; *nacw = v[0] >> 16;
}
static void nx_write(uint32_t id, uint32_t nacw)
{
    uint32_t w[2];
    w[0] = (id & 0xFFFFu) | (nacw & 0xFFFFu) << 16; w[1] = ~w[0];
    SET_WR(NXDNID_ADDR, 8, w);
}
uint32_t nxdn_my_id(void)
{
    uint32_t id, nw;
    nx_read(&id, &nw);
    return id - 1u < 65535u ? id : 0;
}
void nxdnid_get(char *buf)
{
    uint32_t id = nxdn_my_id();
    char d[6];
    int n = 0;
    if (!id) { buf[0] = 0; return; }
    while (id && n < 6) { d[n++] = (char)('0' + id % 10u); id /= 10u; }
    while (n) *buf++ = d[--n];
    *buf = 0;
}
void nxdnid_set(const char *buf)
{
    uint32_t v = 0, id, nw;
    int n = 0;
    while (n < 5 && buf[n] >= '0' && buf[n] <= '9') v = v * 10u + (uint32_t)(buf[n++] - '0');
    nx_read(&id, &nw);
    nx_write(n && v - 1u < 65535u ? v : 0, nw);          /* empty / out of range: not set */
}

/* P25 NAC (998): "Auto" = the NAC of the last P25 call heard (0x293 until one is), or a fixed hex value */
uint32_t p25_tx_nac(void)
{
    uint32_t id, nw, n;
    nx_read(&id, &nw);
    n = nw & 0xFFFu;
    return (nw & P25_FIXED) ? n : n ? n : P25_NAC_DEFAULT;
}
void p25_nac_heard(uint32_t nac)                /* UI task; written only when it changes (flash wear) */
{
    uint32_t id, nw;
    nac &= 0xFFFu;
    nx_read(&id, &nw);
    if ((nw & P25_FIXED) || !nac || (nw & 0xFFFu) == nac) return;
    nx_write(id, (nw & PG_BITS) | nac);
}
static const char hexd[16] = { '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F' };
#define ED_TEXT ((char *)0xc235a8dcu)            /* the text editor's buffer (filled by get() on open) */
void nac_get(char *buf)                         /* menu row: "Auto" or 3 hex digits; editor: empty for Auto */
{
    uint32_t id, nw;
    nx_read(&id, &nw);
    if (!(nw & P25_FIXED)) {
        if (buf == ED_TEXT) { buf[0] = 0; return; }  /* the editor opens empty: type a NAC, or ENT keeps Auto */
        buf[0] = 'A'; buf[1] = 'u'; buf[2] = 't'; buf[3] = 'o'; buf[4] = 0; return;
    }
    buf[0] = hexd[(nw >> 8) & 15]; buf[1] = hexd[(nw >> 4) & 15]; buf[2] = hexd[nw & 15]; buf[3] = 0;
}
void nac_set(const char *buf)                   /* 1..4 hex digits <= FFF: fixed; anything else (empty, "Auto"): Auto */
{
    uint32_t v = 0, id, nw;
    int n = 0;
    for (;; n++) {
        char c = buf[n];
        int x = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (x < 0 || n >= 4) break;
        v = v * 16u + (uint32_t)x;
    }
    nx_read(&id, &nw);
    if (n && !buf[n] && v <= 0xFFFu) nx_write(id, (nw & PG_BITS) | P25_FIXED | v);
    else if (nw & P25_FIXED) nx_write(id, nw & PG_BITS);   /* back to Auto (learn again) */
}
/* Pager TX (660 / 661, src/arm/pager_tx.c): list editors 142 (512, 1200, 2400) and 143 (Off, On) */
uint32_t pgrate_get(void)                       /* 0 = 512, 1 = 1200, 2 = 2400 bit/s */
{
    uint32_t id, nw, f;
    nx_read(&id, &nw);
    f = (nw & PG_RATE_F) >> 12;
    return f == 1 ? 0 : f == 2 ? 2 : 1;
}
void pgrate_set(uint32_t v)
{
    uint32_t id, nw;
    nx_read(&id, &nw);
    nx_write(id, (nw & ~PG_RATE_F) | (v == 0 ? 1u : v == 2 ? 2u : 0) << 12);
}
uint32_t pgcall_get(void) { uint32_t id, nw; nx_read(&id, &nw); return nw & PG_CALL_OFF ? 0 : 1u; }
void pgcall_set(uint32_t v) { uint32_t id, nw; nx_read(&id, &nw); nx_write(id, (nw & ~PG_CALL_OFF) | (v ? 0 : PG_CALL_OFF)); }

/* Pager RX (662), Pager Clock (663), Pager Hotspot (664), Rubric 1..10 (670..679), in the free settings bytes
 * 0x1780..0x17FF; erased / foreign data reads RX On, clock Off, hotspot Off, rubrics Off.
 *  0x1780 {w, ~w}: bits 0-1 RX 0 On, 1 Off, 2 Named, 3 On (Skyper up to V2.07); bit 2 clock On; bit 3 unused; bit 5 YSF/M17 Position (654) On;
 *          bit 4 RX Monitor (bits 0-1 then 0: V2.04 reads On).
 *  0x1788: rubric numbers r[10] (0 Off, 1..95), 0xD7, check (XOR of r[] ^ 0x5A).
 *  0x1794: per rubric slot {u8 rubric, char name[9]}: the learned name, kept over power-off (100 B, to 0x17F7). */
#define PGRX_ADDR  0x1780u
#define RBSEL_ADDR 0x1788u
#define RBN_ADDR   0x1794u
#define RB_MAX     95u
#define RB_SLOTS   10
#define RBN_LEN    9
static uint32_t pgrx_word(void)
{
    uint32_t v[2];
    SET_RD(PGRX_ADDR, 8, v);
    return v[1] == ~v[0] ? v[0] : 0;
}
static void pgrx_write(uint32_t v)
{
    uint32_t w[2];
    if (v == pgrx_word()) return;               /* unchanged: no flash write */
    w[0] = v; w[1] = ~v;
    SET_WR(PGRX_ADDR, 8, w);
}
uint32_t pgrx_get(void)                         /* menu order: 0 Off, 1 On, 2 Named, 3 Monitor */
{
    uint32_t w = pgrx_word(), m = w & 3u;
    if (w & 16u) return 3;
    return m == 1 ? 0 : m == 2 ? 2u : 1u;
}
void pgrx_set(uint32_t v) { uint32_t m = v == 0 ? 1u : v == 2 ? 2u : v == 3 ? 16u : 0; pgrx_write((pgrx_word() & ~19u) | m); }
uint32_t pgclock_get(void) { return pgrx_word() >> 2 & 1u; }
void pgclock_set(uint32_t v) { pgrx_write((pgrx_word() & ~4u) | (v ? 4u : 0)); }
uint32_t pos_get(void) { return pgrx_word() >> 5 & 1u; }                         /* list editor 157: Off, On (pos.c) */
void pos_set(uint32_t v) { pgrx_write((pgrx_word() & ~32u) | (v ? 32u : 0)); }

static void rbsel_read(uint8_t r[12])
{
    int k;
    uint8_t x = 0x5A;
    SET_RD(RBSEL_ADDR, 12, r);
    for (k = 0; k < RB_SLOTS; k++) x ^= r[k];
    if (r[10] != 0xD7 || r[11] != x) for (k = 0; k < RB_SLOTS; k++) r[k] = 0;
    for (k = 0; k < RB_SLOTS; k++) if (r[k] > RB_MAX) r[k] = 0;
}
uint32_t rubric_get(int k)
{
    uint8_t r[12];
    if (k < 0 || k >= RB_SLOTS) return 0;
    rbsel_read(r);
    return r[k];
}
int rubric_selected(int r)
{
    uint8_t s[12];
    int k;
    if (r < 1) return 0;
    rbsel_read(s);
    for (k = 0; k < RB_SLOTS; k++) if (s[k] == (uint8_t)r) return 1;
    return 0;
}

/* names: RAM cache (all rubrics; kept over power-off in RUBRICS.TXT on the SD card, sdlook.c; up to 17 chars: "95 " + 17 fill a menu option) + the persisted record
   per slot (9 chars, as many as the list's sender column shows) */
#define RBC_LEN    17
static char rb_cache[RB_MAX + 1][RBC_LEN + 1];
static uint8_t rb_heard[RB_MAX + 1];            /* heard on the air since power-on */
typedef struct { uint8_t r; char name[RBN_LEN]; } rbname_t;
static void rbname_read(int k, rbname_t *n) { SET_RD(RBN_ADDR + 10u * (uint32_t)k, 10, n); }
static void rbname_store(int k, int r, const char *name)
{
    rbname_t n, o;
    int i;
    n.r = (uint8_t)r;
    for (i = 0; i < RBN_LEN; i++) n.name[i] = name[i];
    rbname_read(k, &o);
    for (i = 0; i < RBN_LEN && o.name[i] == n.name[i]; i++) ;
    if (o.r == n.r && i == RBN_LEN) return;     /* unchanged: no flash write */
    SET_WR(RBN_ADDR + 10u * (uint32_t)k, 10, &n);
}
void rubric_set(int k, uint32_t v)
{
    uint8_t r[12];
    int i;
    uint8_t x = 0x5A;
    if (k < 0 || k >= RB_SLOTS) return;
    if (v > RB_MAX) v = 0;
    rbsel_read(r);
    if (r[k] == (uint8_t)v && r[10] == 0xD7) return;
    r[k] = (uint8_t)v;
    for (i = 0; i < RB_SLOTS; i++) x ^= r[i];
    r[10] = 0xD7; r[11] = x;
    SET_WR(RBSEL_ADDR, 12, r);
    if (v && rb_cache[v][0]) rbname_store(k, (int)v, rb_cache[v]);
}
/* the rubric's name (terminated; up to 17 chars if heard since power-on; else 9 from a slot's record, or
   the file's name), else 0 */
const char *rubric_name(int r)
{
    static char n[RBN_LEN + 1];
    rbname_t rec;
    uint8_t s[12];
    int k, i;
    if (r < 1 || r > (int)RB_MAX) return 0;
    if (rb_cache[r][0] && rb_heard[r]) return rb_cache[r];
    rbsel_read(s);
    for (k = 0; k < RB_SLOTS; k++) {
        if (s[k] != (uint8_t)r) continue;
        rbname_read(k, &rec);
        if (rec.r != (uint8_t)r || !rec.name[0] || (uint8_t)rec.name[0] == 0xFF) continue;
        for (i = 0; i < RBN_LEN; i++) n[i] = rec.name[i];
        n[RBN_LEN] = 0;
        for (i = 0; i < RBN_LEN && n[i] == rb_cache[r][i]; i++) if (!n[i]) break;
        if (i == RBN_LEN || n[i] == rb_cache[r][i]) return rb_cache[r];   /* the same, in full length */
        return n;                               /* the file is older: learned while the card was out */
    }
    return rb_cache[r][0] ? rb_cache[r] : 0;    /* from the file */
}
const char *rubric_cache(int r) { return rb_cache[r]; } /* sdlook.c: RUBRICS.TXT, r = 1..RB_MAX */
/* a whole name at once, interrupts off: the Fs task (the file's names) and the DSP-control task (names heard) both
   write entries. file: a name from the file, never over one that was heard (but over one from another card).
   1 = the entry changed. ARM code: Thumb has no mrs / msr. */
__attribute__((target("arm"), noinline)) int rubric_cache_put(int r, const char name[RBC_LEN + 1], int file)
{
    uint32_t c, t;
    int i, changed = 0;
    __asm__ volatile("mrs %0, cpsr\n\torr %1, %0, #0xC0\n\tmsr cpsr_c, %1" : "=r"(c), "=r"(t) :: "memory");
    if (!file) rb_heard[r] = 1;
    if (!file || !rb_heard[r]) for (i = 0; i <= RBC_LEN; i++) {
        changed |= rb_cache[r][i] != name[i];
        rb_cache[r][i] = name[i];
    }
    __asm__ volatile("msr cpsr_c, %0" :: "r"(c) : "memory");
    return changed;
}
void sd_rubric_heard(int changed);                             /* sdlook.c */
void rubric_learn(int r, const char *name, int len)     /* RIC 4512 */
{
    int i, k;
    char t[RBC_LEN + 1];
    uint8_t s[12];
    if (r < 1 || r > (int)RB_MAX) return;
    while (len > 0 && name[len - 1] == ' ') len--;
    if (len <= 0) return;                       /* a blank name never replaces a learned one */
    for (i = 0; i < RBC_LEN; i++) t[i] = i < len ? name[i] : 0;
    t[RBC_LEN] = 0;
    sd_rubric_heard(rubric_cache_put(r, t, 0));
    rbsel_read(s);
    for (k = 0; k < RB_SLOTS; k++) if (s[k] == (uint8_t)r) rbname_store(k, r, t);
}

/* Pager RIC (21-bit POCSAG address, Configuration > System > 995): settings 0x10E4 as {ric, ~ric}.
   Set: only pages to this RIC become APRS-list messages with pop-up / beep (ui.c). 0 = not set: all pages do. */
#define RIC_ADDR 0x10E4u
#define RIC_MAX  2097151u
#define RIC_MASK 0x1FFFFFu
/* bits 24..27 of the same word: DMR colour code ^ 1 (992), so the older {ric, ~ric} format and erased flash read as
   colour code 1 (older firmware reads a word with another colour code as "no RIC");
   bit 28: Voice AGC (650) off, so it is on in an erased / older word */
#define AGC_OFF (1u << 28)
static uint32_t ric_word(void)
{
    uint32_t v[2];
    SET_RD(RIC_ADDR, 8, v);
    return v[1] == ~v[0] ? v[0] : 0;
}
static void ric_write(uint32_t v)
{
    uint32_t w[2];
    w[0] = v; w[1] = ~v;
    SET_WR(RIC_ADDR, 8, w);
}
uint32_t pager_ric(void) { uint32_t v = ric_word() & RIC_MASK; return v - 1u < RIC_MAX ? v : 0; }
/* bits 29-30: the AGC's level, 0 Normal (so an erased word, and one from the On/Off version, reads Normal), 1 Low,
   2 High; DMR RX (651): bit 31 talkgroup filter, bit 23 timeslot filter, so an erased / older word reads Monitor;
   DMR OVCM (652): bit 22, off in an erased / older word; YSF TX (653): bit 21 = VW, so an erased / older word reads DN */
#define AGC_LVL (3u << 29)
#define AGC_BITS (AGC_OFF | AGC_LVL)
#define DMR_TG   (1u << 31)
#define DMR_TS   (1u << 23)
#define DMR_OVCM (1u << 22)
#define YSF_VW   (1u << 21)
#define DIG_BITS (DMR_TG | DMR_TS | DMR_OVCM | YSF_VW)
uint32_t cc_get(void) { return (ric_word() >> 24 & 15u) ^ 1u; }          /* list editor 132 */
void cc_set(uint32_t v) { ric_write((ric_word() & (RIC_MASK | AGC_BITS | DIG_BITS)) | ((v & 15u) ^ 1u) << 24); }
uint32_t agc_get(void)                                                       /* list editor 139: Off, Low, Normal, High */
{
    uint32_t w = ric_word(), l = w >> 29 & 3u;
    return w & AGC_OFF ? 0 : l == 1u ? 1 : l == 2u ? 3 : 2;
}
void agc_set(uint32_t v)
{
    uint32_t w = ric_word() & ~AGC_BITS;
    ric_write(v == 0 ? w | AGC_OFF : w | (v == 1u ? 1u : v == 3u ? 2u : 0) << 29);
}
uint32_t dmrmon_get(void)                       /* list editor 140: TG Filter, TS Filter, TG+TS Filter, Monitor */
{
    uint32_t w = ric_word();
    return w & DMR_TG ? (w & DMR_TS ? 2u : 0) : (w & DMR_TS ? 1u : 3u);
}
void dmrmon_set(uint32_t v)
{
    static const uint32_t b[4] = { DMR_TG, DMR_TS, DMR_TG | DMR_TS, 0 };
    ric_write((ric_word() & ~(DMR_TG | DMR_TS)) | b[v & 3u]);
}
uint32_t ovcm_get(void) { return ric_word() & DMR_OVCM ? 1u : 0; }              /* list editor 141: Off, On */
void ovcm_set(uint32_t v) { ric_write((ric_word() & ~DMR_OVCM) | (v ? DMR_OVCM : 0)); }
uint32_t ysftx_get(void) { return ric_word() & YSF_VW ? 1u : 0; }               /* list editor 146: DN, VW */
void ysftx_set(uint32_t v) { ric_write((ric_word() & ~YSF_VW) | (v ? YSF_VW : 0)); }
void ric_get(char *buf)
{
    uint32_t id = pager_ric();
    char d[8];
    int n = 0;
    if (!id) { buf[0] = 0; return; }
    while (id && n < 8) { d[n++] = (char)('0' + id % 10u); id /= 10u; }
    while (n) *buf++ = d[--n];
    *buf = 0;
}
void ric_set(const char *buf)
{
    uint32_t v = 0;
    int n = 0;
    while (n < 7 && buf[n] >= '0' && buf[n] <= '9') v = v * 10u + (uint32_t)(buf[n++] - '0');
    ric_write((ric_word() & (0x0F000000u | AGC_BITS | DIG_BITS)) | (n && v - 1u < RIC_MAX ? v : 0));
}

/* ---- menu number of item 207 ----
 * The stock number is the position in the submenu, with Reset (item 200, third) hard-wired to 999. Item 207 is the
 * tenth and would read 999 too: it gets 992, the number Reset's position leaves unused. Typing 992 / 999 goes to
 * item 207 / Reset (before, 999 opened the last item). */
#define CC_ITEM    207u
#define MENU_GROUP ((int (*)(void))0xc01301edu)
#define MENU_STATE ((volatile uint8_t *)0xc235de43u)   /* [0] submenu, [2] item cursor, [4] 0x5f = submenu list */
#define cur_item() (*((volatile uint16_t *(*)(void))0xc001cc9du)())
void menu_num(void *w, uint32_t n, char *text)          /* replaces bl c00304ec @ 0xC012EE5E (number drawn) */
{
    if (cur_item() == CC_ITEM) text[2] = '2';
    ((void (*)(void *, uint32_t, char *))0xc00304edu)(w, n, text);
}
void menu_digit(uint32_t d)                              /* replaces bl c012ea98 for keys 2 and 9 */
{
    if (MENU_GROUP() == 8 && MENU_STATE[0] == 9 && MENU_STATE[4] != 0x5f) d = d == 2 ? 9 : d == 9 ? 2 : d;
    ((void (*)(uint32_t))0xc012ea99u)(d);
}
void menu_voice(uint32_t a, uint32_t group, uint32_t sub, uint32_t n)   /* replaces bl c010febe @ 0xC013B0E2 */
{
    if (cur_item() == CC_ITEM) n = 2;
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))0xc010febfu)(a, group, sub, n);
}

/* ---- label getter hook (0xC0000238: ldr r3,[pc,#0]; bx r3; .word t0_label|1) ---- */
static const char t0_ext[40][20] = { "DMR", "DMR ID", "NXDN ID", "Pager RIC", "Digital TX Trim", "Hotspot / Terminal", "P25 NAC",
                                      "DMR Color Code", "Digipeater", "Digipeat(MyCall)", "UIcheck", "UIdigipeat",
                                      "UIdigi Aliases", "UIflood", "UIflood Alias", "UIfloodSubstitution", "UItrace",
                                      "UItrace Alias", "Digital Audio", "Voice AGC", "DMR RX", "DMR OVCM",
                                      "Pager TX Rate", "Pager TX Call", "Pager", "Pager RX", "Pager Clock",
                                      "YSF TX", "Rubrics", "Rubric 1", "Rubric 2", "Rubric 3", "Rubric 4",
                                      "Rubric 5", "Rubric 6", "Rubric 7", "Rubric 8", "Rubric 9", "Rubric 10",
                                      "YSF/M17 Position" };
void t0_label(char *dst, int idx)
{
    const char *s = (idx >= 0x7F00 && idx < 0x7F28) ? t0_ext[idx - 0x7F00]
                  : (const char *)0xc000026cu + idx * 0x28 + (LANG() == 1 ? 0x14 : 0);
    MEMCPY(dst, s, 0x14);
}

/* ---- digits never multi-tap: after each key in our editor, the next key starts a new character ----
 * The editor's key handler 0xc005f5c8 leaves state[1] = 2 ("multi-tap pending": the same key again
 * cycles inside its list in the same cell). Our lists are single digits, so "33" would stay "3".
 * State 3 (stock: set after a character was chosen with the dial) makes the next key advance first.
 * Installed by retargeting the only call, bl @ 0xc005eba2. */
#define ED_STATE  ((volatile uint8_t *)0xc2214c1au)          /* [0] editor id, [1] entry state, [3] cursor */
#define ED_BUF    ((volatile char *)0xc235a8dcu)            /* editor characters */
#define ED_KEY    ((int (*)(uint32_t, uint32_t))0xc005f5c9u)
int ed_key(uint32_t key, uint32_t arg)
{
    int r = ED_KEY(key, arg);
    if (ED_STATE[0] >= 41 && ED_STATE[0] <= 43 && ED_STATE[1] == 2) ED_STATE[1] = 3;
    if (ED_STATE[0] == 47 && ED_STATE[1] == 2) {             /* hex: only keys 2 / 3 multi-tap (2ABC, 3DEF) */
        char c = ED_BUF[ED_STATE[3]];
        if (!(c == '2' || c == '3' || (c >= 'A' && c <= 'F'))) ED_STATE[1] = 3;
    }
    return r;
}

/* ---- text-editor descriptors: the stock table (0xC0060240, 47 x 20 B) relocated with slot 47 appended ----
   {u8 maxlen, u8 jpflag, u8 jp2, u8 0, get(buf), set(buf), keymap pages, charset pages}. Slots 41..43 were empty in
   stock (DMR ID, NXDN ID, Pager RIC); 47 = P25 NAC. 9 literal references and one adr are repointed (Makefile). */
__asm__(
    "    .section .rodata.ed_desc, \"a\"\n"
    "    .balign 4\n"
    "    .global ed_desc\n"
    "ed_desc:\n"
    "    .incbin \"" MENU_SRC "\", 0x60240, 820\n"          /* slots 0..40 */
    "    .byte 8, 0x7f, 0x7f, 0\n"
    "    .word dmrid_get, dmrid_set, dig_cs1, dig_cs2\n"     /* 41 */
    "    .byte 5, 0x7f, 0x7f, 0\n"
    "    .word nxdnid_get, nxdnid_set, dig_cs1, dig_cs2\n"   /* 42 */
    "    .byte 7, 0x7f, 0x7f, 0\n"
    "    .word ric_get, ric_set, dig_cs1, dig_cs2\n"         /* 43 */
    "    .incbin \"" MENU_SRC "\", 0x605b0, 60\n"           /* slots 44..46 */
    "    .byte 4, 0x7f, 0x7f, 0\n"
    "    .word nac_get, nac_set, hex_cs1, hex_cs2\n"         /* 47 */
    /* 48..50: digipeater aliases (digi.c) with the stock key maps / character sets of editors 18 (A-Z 0-9 - ,)
       and 19 (A-Z 0-9) */
    "    .byte 39, 0x7f, 0x7f, 0\n"
    "    .word dgalias_get, dgalias_set, 0xc011f804, 0xc0120020\n"    /* 48 */
    "    .byte 5, 0x7f, 0x7f, 0\n"
    "    .word dgfalias_get, dgfalias_set, 0xc011f834, 0xc0120080\n"  /* 49 */
    "    .byte 5, 0x7f, 0x7f, 0\n"
    "    .word dgtalias_get, dgtalias_set, 0xc011f834, 0xc0120080\n"  /* 50 */
    "    .text\n");

/* ---- APRS group: a 10th submenu, 59x "Digipeater" = items 208..216 ----
 * The APRS submenu array (9 x 8 B at 0xC015033C) is copied with the new entry; the group entry's pointer and count are
 * patched (Makefile). The stock group-from-item function c01301fa (largest group whose first item <= item) would put
 * items 208.. in Configuration: replaced by menu_group (ldr r3,[pc,#4]; bx r3; nop; .word menu_group). */
__asm__(
    "    .section .rodata.aprs_subs, \"a\"\n"
    "    .balign 4\n"
    "    .global aprs_subs\n"
    "aprs_subs:\n"
    "    .incbin \"" MENU_SRC "\", 0x15033c, 72\n"
    "    .hword 208, 0x7F08\n"
    "    .byte 9, 0, 0, 0\n"
    "    .text\n");
/* ---- Digital group: a 6th submenu, 65x "Digital Audio" = items 217..221, a 7th, 66x "Pager" = items 222..225, and an
 * 8th, 67x "Rubrics" = items 226..235 (a submenu holds at most 10 items) ----
 * The Digital submenu array (5 x 8 B at 0xC0150384) is copied with the new entries; the group entry's pointer and count
 * are patched (Makefile); menu_group puts items 217..235 in group 5. */
__asm__(
    "    .section .rodata.dig_subs, \"a\"\n"
    "    .balign 4\n"
    "    .global dig_subs\n"
    "dig_subs:\n"
    "    .incbin \"" MENU_SRC "\", 0x150384, 40\n"
    "    .hword 217, 0x7F12\n"
    "    .byte 5, 0, 0, 0\n"
    "    .hword 222, 0x7F18\n"
    "    .byte 4, 0, 0, 0\n"            /* 660..663 */
    "    .hword 226, 0x7F1C\n"
    "    .byte 10, 0, 0, 0\n"
    "    .text\n");
#define MENU_GROUPS ((const volatile uint16_t *)0xc012f07cu)   /* 9 x 12 B, first item at +0 */
#define MENU_CUR_GROUP (*(volatile uint8_t *)0xc235e332u)
int menu_group(void)
{
    uint32_t item = cur_item();
    int g = 8;
    if (item >= 208 && item <= 216) g = 4;
    else if (item >= 217 && item <= 235) g = 5;
    else while (g > 0 && MENU_GROUPS[g * 6] > item) g--;
    MENU_CUR_GROUP = (uint8_t)g;
    ((void (*)(uint32_t))0xc0037d79u)(5);
    ((void (*)(void))0xc002eb4du)();
    return 1;
}
