/*
 * Standalone APRS digipeater for the TH-D74 (V1.11):
 * APRS > 59x Digipeater: 590 Digipeat(MyCall), 591 UIcheck, 592 UIdigipeat, 593 UIdigi Aliases, 594 UIflood,
 * 595 UIflood Alias, 596 UIfloodSubstitution, 597 UItrace, 598 UItrace Alias.
 *
 * Our own code.
 *
 *  Rp task (radio/TNC, 2 KB stack, keep it small):
 *   digi_rx_hook   bl @ 0xC010B4B0 (c010b518: a received frame, FCS checked by the DSP, copied raw to 0xC232254C):
 *                  in APRS mode with a digi function on, copy the raw frame into rxq
 *   digi_arm       bl @ 0xC010B416 (c010ce44: APRS mode builds and sends a beacon on every TNC PTT request):
 *                  for our request (cfg kind DIGI_KIND) send our frame instead (c010b2fc), else stock
 *  App/UI task (4 KB stack):
 *   digi_app_rx    bl @ 0xC004416E (c003a1f0, event 0xEE0202 = received frame)
 *   digi_app_stat  bl @ 0xC0044166 (c003a1d0, event 0xEE0702 = DCD changed)
 *   digi_holdoff   bl @ 0xC014D1E8 (c003a412, end of the busy hold-off timer; stock sends pending APRS TX here)
 *                  -> stock first, then digi_run: decide on the queued frames (dupe check, path rewrite), and
 *                  start one transmission when the channel and the stock APRS TX are idle, through the stock
 *                  TNC PTT request c002859a (as KISS TX does): DCD Sense, TX Delay, power, data band all stock.
 *
 * Settings: 64 bytes at 0x1B00 (never written by a stock reset; erased bytes 0xFF read as the defaults).
 */
#include <stdint.h>

#ifndef DIGI_TEST
#define SET_RD   ((int (*)(uint32_t, uint32_t, void *))0xc0010825u)        /* addr, len, dst */
#define SET_WR   ((int (*)(uint32_t, uint32_t, const void *))0xc00108dbu)  /* addr, len, src; posts the flash save */
#define TIME_GET ((void (*)(uint8_t *, int))0xc001a89fu)                   /* YY MM DD hh mm ss; 1 = read the RTC */
#define MIRROR(a) (*(volatile const uint8_t *)(0xC0C00000u + (a)))          /* settings RAM copy (Rp-side reads) */

/* struct copies compile to memcpy: the stock one (dst, src, n; used by t0_label too) */
void *memcpy(void *d, const void *s, unsigned n)
{
    ((void (*)(void *, const void *, uint32_t))0xc00105dfu)(d, s, n);
    return d;
}
#endif

/* ---------------------------------------------------------------- settings */
#define DG_ADDR   0x1B00u
#define DG_MY     0u            /* Digipeat(MyCall): 1 = On */
#define DG_CHECK  1u            /* UIcheck seconds 0..250 (0 = no dupe check), else 28 */
#define DG_DIGI   2u            /* UIdigipeat */
#define DG_FLOOD  3u            /* UIflood */
#define DG_SUBST  4u            /* UIfloodSubstitution 0 ID, 1 NOID, 2 First, else First */
#define DG_TRACE  5u            /* UItrace */
#define DG_ALIAS  8u            /* UIdigi Aliases: 39 chars + NUL, comma separated, up to 4 */
#define DG_FALIAS 48u           /* UIflood Alias: 5 chars + NUL */
#define DG_TALIAS 56u           /* UItrace Alias: 5 chars + NUL, empty = "TEMP" */
#define DG_SIZE   64u
#define ALIAS_LEN 39u
#define SHORT_LEN 5u

typedef struct {
    uint8_t my, check, digi, flood, subst, trace;
    char alias[ALIAS_LEN + 1], falias[SHORT_LEN + 1], talias[SHORT_LEN + 1];
} dg_t;

static int dg_char(char c, int comma) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || (comma && c == ','); }
static void dg_str(char *d, const uint8_t *s, uint32_t n, int comma)
{
    uint32_t i;
    for (i = 0; i < n && dg_char((char)s[i], comma); i++) d[i] = (char)s[i];
    d[i] = 0;
}
static void dg_load(dg_t *g)
{
    uint8_t r[DG_SIZE];
    SET_RD(DG_ADDR, DG_SIZE, r);
    g->my = r[DG_MY] == 1;
    g->check = r[DG_CHECK] <= 250 ? r[DG_CHECK] : 28;
    g->digi = r[DG_DIGI] == 1;
    g->flood = r[DG_FLOOD] == 1;
    g->subst = r[DG_SUBST] <= 2 ? r[DG_SUBST] : 2;
    g->trace = r[DG_TRACE] == 1;
    dg_str(g->alias, r + DG_ALIAS, ALIAS_LEN, 1);
    dg_str(g->falias, r + DG_FALIAS, SHORT_LEN, 0);
    dg_str(g->talias, r + DG_TALIAS, SHORT_LEN, 0);
    if (!g->talias[0]) { g->talias[0] = 'T'; g->talias[1] = 'E'; g->talias[2] = 'M'; g->talias[3] = 'P'; g->talias[4] = 0; }
}
static void dg_put(uint32_t off, uint8_t v) { SET_WR(DG_ADDR + off, 1, &v); }
static uint8_t dg_get(uint32_t off) { uint8_t v; SET_RD(DG_ADDR + off, 1, &v); return v; }

/* menu glue: list editors 133..138 (trim.c), text editors 48..50 (menu.c) */
uint32_t dgmy_get(void) { return dg_get(DG_MY) == 1; }
void dgmy_set(uint32_t v) { dg_put(DG_MY, v == 1); }
uint32_t dgcheck_get(void) { uint8_t v = dg_get(DG_CHECK); return v <= 250 ? v : 28; }
void dgcheck_set(uint32_t v) { dg_put(DG_CHECK, (uint8_t)(v <= 250 ? v : 28)); }
uint32_t dgdigi_get(void) { return dg_get(DG_DIGI) == 1; }
void dgdigi_set(uint32_t v) { dg_put(DG_DIGI, v == 1); }
uint32_t dgflood_get(void) { return dg_get(DG_FLOOD) == 1; }
void dgflood_set(uint32_t v) { dg_put(DG_FLOOD, v == 1); }
/* shown in this order: First, ID, NOID */
uint32_t dgsubst_get(void) { uint8_t v = dg_get(DG_SUBST); return v == 0 ? 1 : v == 1 ? 2 : 0; }
void dgsubst_set(uint32_t v) { dg_put(DG_SUBST, (uint8_t)(v == 1 ? 0 : v == 2 ? 1 : 2)); }
uint32_t dgtrace_get(void) { return dg_get(DG_TRACE) == 1; }
void dgtrace_set(uint32_t v) { dg_put(DG_TRACE, v == 1); }

static void txt_get(uint32_t off, uint32_t n, int comma, char *buf)
{
    uint8_t r[ALIAS_LEN];
    SET_RD(DG_ADDR + off, n, r);
    dg_str(buf, r, n, comma);
}
static void txt_set(uint32_t off, uint32_t n, int comma, const char *buf)
{
    uint8_t w[ALIAS_LEN + 1];
    uint32_t i, k = 0;
    for (i = 0; buf[i] && k < n; i++) {
        char c = buf[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (dg_char(c, comma)) w[k++] = (uint8_t)c;      /* the editor may leave spaces: dropped */
    }
    while (k <= n) w[k++] = 0;
    SET_WR(DG_ADDR + off, n + 1, w);
}
void dgalias_get(char *buf) { txt_get(DG_ALIAS, ALIAS_LEN, 1, buf); }
void dgalias_set(const char *buf) { txt_set(DG_ALIAS, ALIAS_LEN, 1, buf); }
void dgfalias_get(char *buf) { txt_get(DG_FALIAS, SHORT_LEN, 0, buf); }
void dgfalias_set(const char *buf) { txt_set(DG_FALIAS, SHORT_LEN, 0, buf); }
void dgtalias_get(char *buf)
{
    txt_get(DG_TALIAS, SHORT_LEN, 0, buf);
    if (!buf[0]) { buf[0] = 'T'; buf[1] = 'E'; buf[2] = 'M'; buf[3] = 'P'; buf[4] = 0; }
}
void dgtalias_set(const char *buf)       /* cleared: "TEMP" */
{
    txt_set(DG_TALIAS, SHORT_LEN, 0, buf);
    if (!MIRROR(DG_ADDR + DG_TALIAS)) txt_set(DG_TALIAS, SHORT_LEN, 0, "TEMP");
}

/* ---------------------------------------------------------------- Rp task: capture */
#ifndef DIGI_TEST
#define RX_RAW    ((const volatile uint8_t *)0xC232254Cu)
#define RX_RAWLEN (*(volatile const uint16_t *)0xC232354Cu)
#define RP_TNCMODE ((int (*)(void))0xc00c8a11u)                  /* Rp: 1 APRS, 2 KISS */
#define RP_RXFRAME ((void (*)(uint32_t, uint32_t))0xc010b519u)
#define RP_BEACON  ((void (*)(uint8_t *, void *))0xc010ce45u)
#define RP_TXRAW   ((int (*)(const uint8_t *, uint32_t))0xc010b2fdu)   /* 0x7F = DSP ring full */
#define RP_TXERR   ((void (*)(uint32_t))0xc010b841u)                    /* posts 0xEE0B02 {unit, code} to the App */
#endif

#define FR_MIN 17u
#define FR_MAX 400u               /* 10 addresses + ctrl + PID + 328 info */
#define RQ_N   4u
typedef struct { uint16_t len; uint8_t b[FR_MAX]; } frame_t;
static frame_t rxq[RQ_N];
static volatile uint32_t rxq_w, rxq_r;         /* written by Rp / App only */
#define DIGI_KIND 0xD1u                         /* our cfg kind (stock beacon kinds are 1..6) */
static frame_t txf;                             /* the frame of our pending TNC PTT request */
static volatile uint8_t txf_ready;              /* App sets (before the request), Rp clears */

static int digi_any_on(void)
{
    return MIRROR(DG_ADDR + DG_MY) == 1 || MIRROR(DG_ADDR + DG_DIGI) == 1 || MIRROR(DG_ADDR + DG_FLOOD) == 1 ||
           MIRROR(DG_ADDR + DG_TRACE) == 1;
}

void digi_rx_hook(uint32_t off, uint32_t len)
{
    uint32_t n, i;
    frame_t *f;
    RP_RXFRAME(off, len);
    if (RP_TNCMODE() != 1 || !digi_any_on()) return;
    n = RX_RAWLEN;
    if (n < FR_MIN || n > FR_MAX || rxq_w - rxq_r >= RQ_N) return;
    f = &rxq[rxq_w % RQ_N];
    for (i = 0; i < n; i++) f->b[i] = RX_RAW[i];
    f->len = (uint16_t)n;
    __asm__ volatile("" ::: "memory");
    rxq_w++;
}

void digi_arm(uint8_t *cfg, void *ctx)
{
    if (cfg[0] != DIGI_KIND) { RP_BEACON(cfg, ctx); return; }
    if (!txf_ready || RP_TXRAW(txf.b, txf.len) == 0x7F) RP_TXERR(0x7F);   /* the UI ends the request as for KISS */
    txf_ready = 0;
}

/* ---------------------------------------------------------------- App task: digipeater */
#ifndef DIGI_TEST
#define APP_RX    ((void (*)(void *, void *))0xc003a1f1u)
#define APP_STAT  ((void (*)(void *, void *))0xc003a1d1u)
#define APP_HOLD  ((void (*)(void *, void *))0xc003a413u)
#define APP_TNCMODE  (*(volatile const uint8_t *)(0xC235DE48u + 4))   /* 0 off, 1 APRS, 2 KISS */
#define APP_BUSY     (*(volatile const uint8_t *)(0xC235DE48u + 7))   /* 0 clear, 1 busy, 2 hold-off */
#define APRS_TX      ((volatile const uint8_t *)0xC235DD38u)          /* stock APRS TX state */
#define UI_TXING     ((int (*)(void))0xc0023415u)                     /* 0xFF while transmitting */
#define DATA_BAND    ((uint32_t (*)(void))0xc004c207u)
#define BAND_POWER   ((uint32_t (*)(void))0xc0012d8du)
#define POWER_CODE   ((uint8_t (*)(uint32_t))0xc004484fu)
#define CH_INFO      ((void (*)(uint32_t, uint8_t *))0xc0011bc5u)
#define TX_REQUEST   ((int (*)(uint8_t *, uint8_t *, void *))0xc002859bu)   /* 0 = started */
#endif

typedef struct { uint8_t a[7]; } addr_t;
typedef struct {
    addr_t dst, src, path[8];
    uint32_t n;                     /* path entries */
    uint8_t ctrl, pid;
    const uint8_t *info;
    uint32_t ninfo;
} ax_t;

#define H_BIT 0x80u

static int ax_parse(const uint8_t *b, uint32_t len, ax_t *f)
{
    uint32_t p = 14, i;
    for (i = 0; i < 7; i++) { f->dst.a[i] = b[i]; f->src.a[i] = b[7 + i]; }
    f->n = 0;
    if (!(b[13] & 1)) {
        for (;;) {
            if (f->n == 8 || p + 7 > len) return 0;          /* > 8 digipeaters, or truncated: not ours */
            for (i = 0; i < 7; i++) f->path[f->n].a[i] = b[p + i];
            p += 7;
            if (f->path[f->n++].a[6] & 1) break;
        }
    }
    if (p + 2 > len) return 0;
    f->ctrl = b[p];
    f->pid = b[p + 1];
    f->info = b + p + 2;
    f->ninfo = len - p - 2;
    return (f->ctrl & ~0x10u) == 0x03u;                       /* UI frames only */
}

static uint32_t ax_build(const ax_t *f, uint8_t *o)
{
    uint32_t p = 0, i, k;
    for (i = 0; i < 7; i++) o[p++] = f->dst.a[i];
    for (i = 0; i < 7; i++) o[p++] = f->src.a[i];
    o[6] &= (uint8_t)~1u;
    o[13] = (uint8_t)((o[13] & ~1u) | (f->n == 0));
    for (k = 0; k < f->n; k++) {
        for (i = 0; i < 7; i++) o[p++] = f->path[k].a[i];
        o[p - 1] = (uint8_t)((o[p - 1] & ~1u) | (k + 1 == f->n));
    }
    o[p++] = f->ctrl;
    o[p++] = f->pid;
    for (i = 0; i < f->ninfo; i++) o[p++] = f->info[i];
    return p;
}

/* "CALL-SSID" -> address (byte 6: 0x60 | SSID << 1); returns 0 if it is not a callsign */
static int ax_addr(const char *s, uint32_t n, addr_t *a)
{
    uint32_t i = 0, k, ssid = 0;
    for (k = 0; k < 6; k++) a->a[k] = ' ' << 1;
    for (; i < n && s[i] && s[i] != '-'; i++) {
        if (i >= 6) return 0;
        a->a[i] = (uint8_t)(s[i] << 1);
    }
    if (!i) return 0;
    if (i < n && s[i] == '-') {
        i++;
        if (i >= n || s[i] < '0' || s[i] > '9') return 0;
        for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) ssid = ssid * 10u + (uint32_t)(s[i] - '0');
        if (ssid > 15) return 0;
    }
    if (i < n && s[i]) return 0;
    a->a[6] = (uint8_t)(0x60u | ssid << 1);
    return 1;
}
static int call_eq(const addr_t *a, const addr_t *b)
{
    int i;
    for (i = 0; i < 6; i++) if ((a->a[i] & 0xFEu) != (b->a[i] & 0xFEu)) return 0;
    return 1;
}
static int addr_eq(const addr_t *a, const addr_t *b) { return call_eq(a, b) && (a->a[6] & 0x1Eu) == (b->a[6] & 0x1Eu); }
static uint32_t ssid(const addr_t *a) { return (uint32_t)(a->a[6] >> 1) & 15u; }

static int my_call(addr_t *a)
{
    uint8_t c[9];
    char s[10];
    uint32_t i, k = 0;
    SET_RD(0x1200, 6, c);
    SET_RD(0x1206, 3, c + 6);
    for (i = 0; i < 6 && c[i] && c[i] != ' ' && c[i] != 0xFF; i++) s[k++] = (char)c[i];
    for (i = 6; i < 9 && c[i] && c[i] != ' ' && c[i] != 0xFF; i++) s[k++] = (char)c[i];
    s[k] = 0;
    if (!k || (k == 6 && s[0] == 'N' && s[1] == 'O' && s[2] == 'C' && s[3] == 'A' && s[4] == 'L' && s[5] == 'L')) return 0;
    if (!ax_addr(s, k, a)) return 0;
    a->a[6] |= H_BIT;                                  /* always inserted as "used" */
    return 1;
}

static uint16_t crc16(uint16_t c, const uint8_t *p, uint32_t n)
{
    int k;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++) c = (uint16_t)(c & 1 ? (c >> 1) ^ 0x8408u : c >> 1);
    }
    return c;
}

/* seconds (monotonic enough for a 250 s window; the RTC keeps running when the radio is off) */
static uint32_t now_s(void)
{
    uint8_t t[6];
    TIME_GET(t, 1);
    return (((uint32_t)t[0] * 12u + t[1]) * 31u + t[2]) * 86400u + t[3] * 3600u + t[4] * 60u + t[5];
}

/* UIcheck: 32 x {hash, time}; the oldest is replaced when full */
#define DUPE_N 32u
static struct { uint16_t h; uint8_t used; uint32_t t; } dupe[DUPE_N];
static int dupe_seen(uint16_t h, uint32_t now)
{
    uint32_t i;
    for (i = 0; i < DUPE_N; i++)
        if (dupe[i].used && now - dupe[i].t >= dupe[i].used) dupe[i].used = 0;
    for (i = 0; i < DUPE_N; i++) if (dupe[i].used && dupe[i].h == h) return 1;
    return 0;
}
static void dupe_add(uint16_t h, uint32_t now, uint32_t secs)
{
    uint32_t i, o = 0;
    for (i = 0; i < DUPE_N; i++) {
        if (!dupe[i].used) { o = i; break; }
        if (now - dupe[i].t > now - dupe[o].t) o = i;
    }
    dupe[o].h = h; dupe[o].t = now; dupe[o].used = (uint8_t)secs;
}

/* frames waiting for the channel */
#define TQ_N 4u
#define TQ_MAXAGE 30u
static struct { frame_t f; uint16_t h1, h2; uint8_t used; uint32_t t; } txq[TQ_N];
static uint32_t txf_time;
uint32_t digi_count[4];         /* debug (ZR): frames heard, relayed (queued), dupes, sent */

static void txq_put(const ax_t *f, uint16_t h1, uint16_t h2, uint32_t now)
{
    uint32_t i;
    for (i = 0; i < TQ_N; i++) if (!txq[i].used) break;
    if (i == TQ_N) return;                                    /* full: dropped */
    txq[i].f.len = (uint16_t)ax_build(f, txq[i].f.b);
    txq[i].h1 = h1; txq[i].h2 = h2; txq[i].t = now; txq[i].used = 1;
    digi_count[1]++;
}
/* the same packet (source + info) heard again with another path before we sent ours: someone relayed it */
static void txq_cancel(uint16_t h1, uint16_t h2)
{
    uint32_t i;
    for (i = 0; i < TQ_N; i++)
        if (txq[i].used == 1 && txq[i].h1 == h1 && txq[i].h2 != h2) { txq[i].used = 0; return; }
}

static void path_insert(ax_t *f, uint32_t pos, const addr_t *a)
{
    uint32_t k;
    for (k = f->n; k > pos; k--) f->path[k] = f->path[k - 1];
    f->path[pos] = *a;
    f->n++;
}
static void path_decrement(addr_t *a)
{
    uint32_t n = ssid(a) - 1u;
    a->a[6] = (uint8_t)((a->a[6] & ~0x1Eu) | n << 1);
    if (!n) a->a[6] |= H_BIT;
}
/* UIflood / UItrace: alias ("WIDE") matches "WIDEn-N" by call, with 1 <= N <= n <= 7 and room to insert */
static int flood_match(const ax_t *f, uint32_t idx, const char *alias)
{
    addr_t a, t = f->path[idx];
    int i = 5;
    uint32_t k, n = ssid(&t);
    if (f->n >= 8 || !alias[0]) return 0;
    while (i > 0 && (t.a[i] >> 1) == ' ') i--;
    k = (uint32_t)(t.a[i] >> 1) - '0';
    if (k < 1 || k > 7 || n < 1 || n > k) return 0;
    t.a[i] = ' ' << 1;
    if (!ax_addr(alias, SHORT_LEN, &a)) return 0;
    return call_eq(&a, &t);
}

static void digi_frame(const frame_t *fr, const dg_t *g, const addr_t *me, uint32_t now)
{
    ax_t f;
    uint32_t idx, i;
    uint16_t h1, h2;
    if (!ax_parse(fr->b, fr->len, &f) || !f.n) return;        /* no path: nothing to relay */
    digi_count[0]++;
    for (idx = 0; idx < f.n && (f.path[idx].a[6] & H_BIT); idx++) ;
    h1 = crc16(crc16(0xFFFF, f.src.a, 6), (const uint8_t[]){ (uint8_t)(f.src.a[6] & 0x1Eu) }, 1);
    h1 = crc16(h1, f.info, f.ninfo);
    h2 = crc16(0xFFFF, f.path[0].a, f.n * 7u);
    /* Digipeat(MyCall): the next hop is us (call and SSID); no dupe check */
    if (g->my && idx < f.n && addr_eq(me, &f.path[idx])) {
        f.path[idx].a[6] |= H_BIT;
        txq_put(&f, h1, h2, now);
        return;
    }
    if (!(g->digi || g->flood || g->trace)) return;
    if (addr_eq(me, &f.src)) return;                          /* our own packet */
    for (i = 0; i < idx; i++) if (addr_eq(me, &f.path[i])) return;   /* already relayed by us */
    if (dupe_seen(h1, now)) { digi_count[2]++; txq_cancel(h1, h2); return; }
    if (g->check) dupe_add(h1, now, g->check);
    if (idx >= f.n) return;
    if (g->digi) {
        const char *s = g->alias;
        while (*s) {
            uint32_t n = 0;
            addr_t a;
            while (s[n] && s[n] != ',') n++;
            if (ax_addr(s, n, &a) && addr_eq(&a, &f.path[idx])) {
                uint8_t ext = f.path[idx].a[6] & 1u;
                f.path[idx] = *me;
                f.path[idx].a[6] = (uint8_t)((f.path[idx].a[6] & ~1u) | ext);
                txq_put(&f, h1, h2, now);
                return;
            }
            s += n;
            if (*s == ',') s++;
        }
    }
    if (g->flood && flood_match(&f, idx, g->falias)) {
        if (g->subst != 1) {                                  /* ID / First: our call in front */
            if (idx == 0) { path_insert(&f, 0, me); idx++; }
            else if (g->subst == 0) f.path[0] = *me;          /* ID: replaces the first entry */
        }
        path_decrement(&f.path[idx]);
        txq_put(&f, h1, h2, now);
        return;
    }
    if (g->trace && flood_match(&f, idx, g->talias)) {
        path_insert(&f, idx, me);
        path_decrement(&f.path[idx + 1]);
        txq_put(&f, h1, h2, now);
        return;
    }
}

static void digi_run(void *ctx)
{
    static uint8_t req[12], cfg[0x68], ch[0x30];
    dg_t g;
    addr_t me;
    uint32_t now, i, best;
    int have_me;
    if (rxq_r == rxq_w && !txq[0].used && !txq[1].used && !txq[2].used && !txq[3].used) return;
    now = now_s();
    dg_load(&g);
    have_me = my_call(&me);
    while (rxq_r != rxq_w) {
        if (have_me && APP_TNCMODE == 1) digi_frame(&rxq[rxq_r % RQ_N], &g, &me, now);
        __asm__ volatile("" ::: "memory");
        rxq_r++;
    }
    for (i = 0; i < TQ_N; i++)
        if (txq[i].used && (now - txq[i].t > TQ_MAXAGE || APP_TNCMODE != 1)) txq[i].used = 0;
    if (txf_ready) {
        if (UI_TXING() == 0xFF || now - txf_time < 10u) return;
        txf_ready = 0;                                        /* the request never reached the TNC */
    }
    /* the channel and the stock APRS TX (beacons, messages, acks first) must be idle */
    if (APP_TNCMODE != 1 || APP_BUSY != 0 || UI_TXING() == 0xFF) return;
    if (APRS_TX[0] || APRS_TX[1] || APRS_TX[0xB] != 0x5F || !APRS_TX[2] || !APRS_TX[3] || !APRS_TX[4] ||
        !APRS_TX[5] || !APRS_TX[7]) return;
    for (best = TQ_N, i = 0; i < TQ_N; i++)
        if (txq[i].used && (best == TQ_N || now - txq[i].t > now - txq[best].t)) best = i;
    if (best == TQ_N) return;
    /* the TNC PTT request, as stock KISS TX builds it (c007e7b4), with our kind */
    {
        uint32_t band = DATA_BAND(), pw = BAND_POWER();
        uint8_t fl;
        for (i = 0; i < sizeof ch; i++) ch[i] = 0;
        CH_INFO(band, ch);
        for (i = 0; i < sizeof req; i++) req[i] = 0;
        req[0] = (uint8_t)band; req[1] = 5; req[2] = 1; req[3] = 0x33;
        for (i = 0; i < sizeof cfg; i++) cfg[i] = 0;
        cfg[0] = DIGI_KIND;
        fl = ch[10];
        cfg[2] = fl & 0x80 ? 1 : fl & 0x40 ? 2 : fl & 0x20 ? 3 : fl & 0x10 ? 5 : 0;
        cfg[3] = ch[11]; cfg[4] = ch[12]; cfg[5] = ch[13];
        cfg[6] = POWER_CODE(pw);
    }
    txf = txq[best].f;
    txf_time = now;
    __asm__ volatile("" ::: "memory");
    txf_ready = 1;
    if (TX_REQUEST(req, cfg, ctx) != 0) { txf_ready = 0; return; }   /* try again at the next event */
    txq[best].used = 0;
    digi_count[3]++;
}

void digi_app_rx(void *msg, void *ctx) { APP_RX(msg, ctx); digi_run(ctx); }
void digi_app_stat(void *msg, void *ctx) { APP_STAT(msg, ctx); digi_run(ctx); }
void digi_holdoff(void *ctx, void *b) { APP_HOLD(ctx, b); digi_run(ctx); }
