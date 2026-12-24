/*
 * Host test of the APRS digipeater rules (src/arm/digi.c).
 *   cc -O1 -Wall -fsanitize=address,undefined -o src/test/digi_test src/test/digi_test.c && src/test/digi_test
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t mem[0x20000];
static uint32_t fake_now = 1000;
static int SET_RD(uint32_t a, uint32_t n, void *d) { memcpy(d, mem + a, n); return 1; }
static int SET_WR(uint32_t a, uint32_t n, const void *s) { memcpy(mem + a, s, n); return 1; }
static void TIME_GET(uint8_t *t, int r)
{
    (void)r;
    t[0] = 26; t[1] = 12; t[2] = 18;
    t[3] = (uint8_t)(fake_now / 3600); t[4] = (uint8_t)(fake_now / 60 % 60); t[5] = (uint8_t)(fake_now % 60);
}
#define MIRROR(a) mem[a]

static uint8_t rx_raw[0x1000];
static uint16_t rx_rawlen;
static int rp_mode = 1;
#define RX_RAW rx_raw
#define RX_RAWLEN rx_rawlen
static int RP_TNCMODE(void) { return rp_mode; }
static void RP_RXFRAME(uint32_t o, uint32_t l) { (void)o; (void)l; }
static int beacons, txerr;
static void RP_BEACON(uint8_t *c, void *x) { (void)c; (void)x; beacons++; }
static uint8_t sent[512];
static uint32_t sent_len;
static int RP_TXRAW(const uint8_t *f, uint32_t n) { memcpy(sent, f, n); sent_len = n; return 0; }
static void RP_TXERR(uint32_t c) { (void)c; txerr++; }

static void APP_RX(void *m, void *c) { (void)m; (void)c; }
static void APP_STAT(void *m, void *c) { (void)m; (void)c; }
static void APP_HOLD(void *m, void *c) { (void)m; (void)c; }
static uint8_t app_mode = 1, app_busy = 0, aprs_tx[12] = { 0, 0, 0x5f, 0x5f, 0x5f, 0x5f, 0x5f, 0x5f, 0x5f, 0, 0, 0x5f };
static int ui_txing;
#define APP_TNCMODE app_mode
#define APP_BUSY app_busy
#define APRS_TX aprs_tx
static int UI_TXING(void) { return ui_txing ? 0xFF : 0; }
static uint32_t DATA_BAND(void) { return 1; }
static uint32_t BAND_POWER(void) { return 0; }
static uint8_t POWER_CODE(uint32_t p) { (void)p; return 2; }
static void CH_INFO(uint32_t b, uint8_t *c) { (void)b; c[10] = 0; }
void digi_arm(uint8_t *cfg, void *ctx);
static uint8_t last_cfg[0x68];
static int TX_REQUEST(uint8_t *r, uint8_t *c, void *x)
{
    (void)x;
    if (r[3] != 0x33) return 3;
    memcpy(last_cfg, c, sizeof last_cfg);
    digi_arm(c, x);                         /* the Rp task runs as soon as the request is posted */
    return 0;
}

#define DIGI_TEST
#include "../arm/digi.c"

/* ---- TNC2 text <-> AX.25 ---- */
static int atoi_n(const char *s, int n);
static int enc_addr(const char *s, int n, uint8_t *o, int *used)
{
    int i = 0, k, ssid = 0;
    *used = n > 0 && s[n - 1] == '*';
    if (*used) n--;
    for (k = 0; k < 6; k++) o[k] = ' ' << 1;
    for (; i < n && s[i] != '-'; i++) o[i] = (uint8_t)(s[i] << 1);
    if (i < n) ssid = atoi_n(s + i + 1, n - i - 1);
    o[6] = (uint8_t)(0x60 | ssid << 1 | (*used ? 0x80 : 0));
    return 1;
}
static int atoi_n(const char *s, int n) { int v = 0; while (n-- > 0) v = v * 10 + (*s++ - '0'); return v; }
static uint32_t tnc2_frame(const char *t, uint8_t *o, uint8_t ctrl)
{
    const char *gt = strchr(t, '>'), *colon = strchr(t, ':'), *p;
    uint32_t len = 0;
    int used, last = -1;
    enc_addr(gt + 1, (int)(strcspn(gt + 1, ",:")), o, &used);
    enc_addr(t, (int)(gt - t), o + 7, &used);
    len = 14;
    p = gt + 1 + strcspn(gt + 1, ",:");
    while (*p == ',') {
        int n = (int)strcspn(p + 1, ",:");
        enc_addr(p + 1, n, o + len, &used);
        last = (int)len;
        len += 7;
        p += 1 + n;
    }
    if (last < 0) o[13] |= 1; else o[last + 6] |= 1;
    o[len++] = ctrl;
    o[len++] = 0xF0;
    memcpy(o + len, colon + 1, strlen(colon + 1));
    return len + (uint32_t)strlen(colon + 1);
}
static void dec_addr(const uint8_t *a, char *o, int star)
{
    int i, s = (a[6] >> 1) & 15;
    for (i = 0; i < 6 && (a[i] >> 1) != ' '; i++) *o++ = (char)(a[i] >> 1);
    if (s) o += sprintf(o, "-%d", s);
    if (star && (a[6] & 0x80)) *o++ = '*';
    *o = 0;
}
static void frame_tnc2(const uint8_t *f, uint32_t len, char *o)
{
    uint32_t p = 14;
    char a[16];
    dec_addr(f + 7, a, 0); o += sprintf(o, "%s>", a);
    dec_addr(f, a, 0); o += sprintf(o, "%s", a);
    if (!(f[13] & 1)) for (;;) { dec_addr(f + p, a, 1); o += sprintf(o, ",%s", a); p += 7; if (f[p - 1] & 1) break; }
    o += sprintf(o, ":");
    memcpy(o, f + p + 2, len - p - 2); o[len - p - 2] = 0;
}

/* ---- settings ---- */
static void setcall(const char *c, const char *ssid)
{
    memset(mem + 0x1200, 0, 9);
    memcpy(mem + 0x1200, c, strlen(c));
    memcpy(mem + 0x1206, ssid, strlen(ssid));
}
static void settings(int my, int check, int digi, const char *alias, int flood, const char *fa, int subst, int trace,
                     const char *ta)
{
    memset(mem + 0x1B00, 0xFF, 64);
    if (my >= 0) dgmy_set((uint32_t)my);
    if (check >= 0) mem[0x1B01] = (uint8_t)check;
    if (digi >= 0) dgdigi_set((uint32_t)digi);
    if (alias) dgalias_set(alias);
    if (flood >= 0) dgflood_set((uint32_t)flood);
    if (fa) dgfalias_set(fa);
    if (subst >= 0) mem[0x1B04] = (uint8_t)subst;      /* raw: 0 ID, 1 NOID, 2 First */
    if (trace >= 0) dgtrace_set((uint32_t)trace);
    if (ta) dgtalias_set(ta);
}
static void reset_state(void)
{
    memset(dupe, 0, sizeof dupe); memset(txq, 0, sizeof txq);
    rxq_r = rxq_w = 0; txf_ready = 0; sent_len = 0; txerr = 0; beacons = 0;
    app_mode = 1; app_busy = 0; ui_txing = 0; rp_mode = 1;
}

/* feed one frame through the Rp capture and the App processing; returns what was transmitted ("" = nothing) */
static int fails, tests;
static const char *hear(const char *tnc2, uint8_t ctrl)
{
    static char out[600];
    rx_rawlen = (uint16_t)tnc2_frame(tnc2, rx_raw, ctrl);
    sent_len = 0;
    digi_rx_hook(0, rx_rawlen);
    digi_app_rx(0, 0);
    out[0] = 0;
    if (sent_len) frame_tnc2(sent, sent_len, out);
    return out;
}
static void expect(const char *name, const char *got, const char *want)
{
    tests++;
    if (strcmp(got, want)) { fails++; printf("FAIL %-44s got  \"%s\"\n%51s want \"%s\"\n", name, got, "", want); }
    else printf("ok   %-44s %s\n", name, want[0] ? want : "(not relayed)");
}

int main(void)
{
    char want[200];
    memset(mem, 0xFF, sizeof mem);
    setcall("N0CALL", "-1");

    /* defaults: erased settings -> everything off, UIcheck 28, First, trace alias TEMP */
    settings(-1, -1, -1, 0, -1, 0, -1, -1, 0);
    reset_state();
    expect("all off: nothing", hear("AB1CD>APRS,WIDE1-1,WIDE2-1:hi", 3), "");
    {
        char b[20]; dgtalias_get(b);
        expect("default UItrace alias", b, "TEMP");
        tests++; if (dgcheck_get() != 28 || dgsubst_get() != 0) { fails++; printf("FAIL defaults check/subst\n"); }
    }

    settings(0, 28, 1, "WIDE1-1", 0, 0, 2, 0, 0); reset_state();
    expect("UIdigi WIDE1-1", hear("AB1CD>APRS,WIDE1-1,WIDE2-1:hi", 3), "AB1CD>APRS,N0CALL-1*,WIDE2-1:hi");
    reset_state();
    expect("UIdigi needs the exact SSID", hear("AB1CD>APRS,WIDE1-2:hi", 3), "");
    settings(0, 28, 1, "RELAY,WIDE1-1", 0, 0, 2, 0, 0); reset_state();
    expect("UIdigi second alias of a list", hear("AB1CD>APRS,WIDE1-1:x", 3), "AB1CD>APRS,N0CALL-1*:x");
    reset_state();
    expect("UIdigi only the next unused hop", hear("AB1CD>APRS,WIDE2-1,WIDE1-1:x", 3), "");
    reset_state();
    expect("UIdigi after a used hop", hear("AB1CD>APRS,K1ABC*,WIDE1-1:x", 3), "AB1CD>APRS,K1ABC*,N0CALL-1*:x");

    settings(1, 28, 0, 0, 0, 0, 2, 0, 0); reset_state();
    expect("Digipeat(MyCall)", hear("AB1CD>APRS,N0CALL-1,WIDE2-1:x", 3), "AB1CD>APRS,N0CALL-1*,WIDE2-1:x");
    reset_state();
    expect("Digipeat(MyCall) wrong SSID", hear("AB1CD>APRS,N0CALL-2:x", 3), "");
    reset_state(); hear("AB1CD>APRS,N0CALL-1:x", 3);
    expect("Digipeat(MyCall) skips UIcheck", hear("AB1CD>APRS,N0CALL-1:x", 3), "AB1CD>APRS,N0CALL-1*:x");

    settings(0, 28, 0, 0, 0, 0, 2, 1, "WIDE"); reset_state();
    expect("UItrace WIDE2-2", hear("AB1CD>APRS,WIDE2-2:x", 3), "AB1CD>APRS,N0CALL-1*,WIDE2-1:x");
    reset_state();
    expect("UItrace X*,WIDE2-1", hear("AB1CD>APRS,X*,WIDE2-1:x", 3), "AB1CD>APRS,X*,N0CALL-1*,WIDE2*:x");
    reset_state();
    expect("UItrace N > n refused (WIDE2-5)", hear("AB1CD>APRS,WIDE2-5:x", 3), "");
    reset_state();
    expect("UItrace no digit refused (WIDE-1)", hear("AB1CD>APRS,WIDE-1:x", 3), "");
    reset_state();
    expect("UItrace WIDE8-8 refused", hear("AB1CD>APRS,WIDE8-8:x", 3), "");
    reset_state();
    expect("UItrace full 8-entry path refused",
           hear("AB1CD>APRS,A*,B*,C*,D*,E*,F*,G*,WIDE2-1:x", 3), "");
    reset_state();
    expect("own packet not relayed", hear("N0CALL-1>APRS,WIDE2-2:x", 3), "");
    reset_state();
    expect("already relayed by us", hear("AB1CD>APRS,N0CALL-1*,WIDE2-1:x", 3), "");
    reset_state();
    expect("non-UI frame not relayed", hear("AB1CD>APRS,WIDE2-2:x", 0x00), "");
    reset_state();
    expect("no path: nothing", hear("AB1CD>APRS:x", 3), "");

    settings(0, 28, 0, 0, 1, "CA", 2, 0, 0); reset_state();
    expect("UIflood First CA3-3", hear("AB1CD>APRS,CA3-3:x", 3), "AB1CD>APRS,N0CALL-1*,CA3-2:x");
    reset_state();
    expect("UIflood First X*,CA3-2", hear("AB1CD>APRS,X*,CA3-2:x", 3), "AB1CD>APRS,X*,CA3-1:x");
    settings(0, 28, 0, 0, 1, "CA", 0, 0, 0); reset_state();
    expect("UIflood ID X*,CA3-2", hear("AB1CD>APRS,X*,CA3-2:x", 3), "AB1CD>APRS,N0CALL-1*,CA3-1:x");
    reset_state();
    expect("UIflood ID X*,Y*,CA3-1", hear("AB1CD>APRS,X*,Y*,CA3-1:x", 3), "AB1CD>APRS,N0CALL-1*,Y*,CA3*:x");
    settings(0, 28, 0, 0, 1, "CA", 1, 0, 0); reset_state();
    expect("UIflood NOID CA3-2", hear("AB1CD>APRS,CA3-2:x", 3), "AB1CD>APRS,CA3-1:x");
    reset_state();
    expect("UIflood alias is call-only (CAX3-2 no)", hear("AB1CD>APRS,CAX3-2:x", 3), "");

    settings(0, 28, 1, "WIDE1-1", 0, 0, 2, 1, "WIDE"); reset_state();
    expect("UIdigi before UItrace", hear("AB1CD>APRS,WIDE1-1,WIDE2-1:x", 3), "AB1CD>APRS,N0CALL-1*,WIDE2-1:x");

    /* UIcheck */
    settings(0, 28, 1, "WIDE1-1", 0, 0, 2, 0, 0); reset_state();
    hear("AB1CD>APRS,WIDE1-1:dupe", 3);
    expect("UIcheck: same packet within 28 s", hear("AB1CD>APRS,WIDE1-1:dupe", 3), "");
    fake_now += 27;
    expect("UIcheck: still blocked at 27 s", hear("AB1CD>APRS,WIDE1-1:dupe", 3), "");
    fake_now += 1;
    expect("UIcheck: free after 28 s", hear("AB1CD>APRS,WIDE1-1:dupe", 3), "AB1CD>APRS,N0CALL-1*:dupe");
    reset_state();
    hear("AB1CD>APRS,WIDE2-2:heard", 3);                     /* heard, not relayed: still recorded */
    expect("UIcheck records frames it did not relay", hear("AB1CD>APRS,WIDE1-1:heard", 3), "");
    reset_state();
    expect("UIcheck compares source + info only", hear("AB1CD>APRS,WIDE1-1:other", 3), "AB1CD>APRS,N0CALL-1*:other");
    settings(0, 0, 1, "WIDE1-1", 0, 0, 2, 0, 0); reset_state();
    hear("AB1CD>APRS,WIDE1-1:z", 3);
    expect("UIcheck 0 = no dupe filter", hear("AB1CD>APRS,WIDE1-1:z", 3), "AB1CD>APRS,N0CALL-1*:z");

    /* channel busy: queued, sent when the channel clears; someone else's relay first cancels ours */
    settings(0, 28, 1, "WIDE1-1", 0, 0, 2, 0, 0); reset_state();
    app_busy = 1;
    expect("busy: held", hear("AB1CD>APRS,WIDE1-1,WIDE2-1:q", 3), "");
    app_busy = 0; sent_len = 0;
    digi_app_stat(0, 0);
    want[0] = 0; if (sent_len) frame_tnc2(sent, sent_len, want);
    expect("busy: sent when clear", want, "AB1CD>APRS,N0CALL-1*,WIDE2-1:q");
    reset_state(); app_busy = 1;
    hear("AB1CD>APRS,WIDE1-1,WIDE2-1:c", 3);
    hear("AB1CD>APRS,K1ABC*,WIDE2-1:c", 3);                  /* another fill-in relayed it */
    app_busy = 0; sent_len = 0; digi_app_stat(0, 0);
    expect("cancelled when relayed by another", sent_len ? "sent" : "", "");
    reset_state(); aprs_tx[1] = 3;                           /* a stock message is pending */
    expect("waits for stock APRS TX", hear("AB1CD>APRS,WIDE1-1:w", 3), "");
    aprs_tx[1] = 0; sent_len = 0; digi_app_stat(0, 0);
    want[0] = 0; if (sent_len) frame_tnc2(sent, sent_len, want);
    expect("then sends", want, "AB1CD>APRS,N0CALL-1*:w");
    reset_state(); fake_now += 1000; app_busy = 1;
    hear("AB1CD>APRS,WIDE1-1:old", 3);
    fake_now += 31; app_busy = 0; sent_len = 0; digi_app_stat(0, 0);
    expect("dropped after 30 s waiting", sent_len ? "sent" : "", "");

    /* modes and our call */
    reset_state(); rp_mode = 2;
    expect("KISS mode: nothing", hear("AB1CD>APRS,WIDE1-1:k", 3), "");
    reset_state(); setcall("NOCALL", "");
    expect("NOCALL: nothing", hear("AB1CD>APRS,WIDE1-1:n", 3), "");
    setcall("N0CALL", "-1");
    reset_state();
    {
        static const char info[] = "AB1CD>APRS,WIDE1-1:a\0b";
        uint8_t f[64]; uint32_t n = tnc2_frame("AB1CD>APRS,WIDE1-1:a", f, 3);
        f[n++] = 0; f[n++] = 'b';
        memcpy(rx_raw, f, n); rx_rawlen = (uint16_t)n; sent_len = 0;
        digi_rx_hook(0, n); digi_app_rx(0, 0);
        tests++; if (sent_len != n || memcmp(sent + 23, "a\0b", 3)) { fails++; printf("FAIL info with NUL kept\n"); }
        else printf("ok   %-44s\n", "info with a NUL byte kept whole");
        (void)info;
    }
    /* the Rp hook: stock beacon for stock kinds, ours for DIGI_KIND */
    {
        uint8_t c[0x68] = { 1 };
        beacons = 0; digi_arm(c, 0);
        tests++; if (beacons != 1) { fails++; printf("FAIL stock kind -> beacon\n"); } else printf("ok   %-44s\n", "stock beacon kinds untouched");
        c[0] = DIGI_KIND; txerr = 0; txf_ready = 0; digi_arm(c, 0);
        tests++; if (txerr != 1) { fails++; printf("FAIL no frame -> error\n"); } else printf("ok   %-44s\n", "our kind without a frame ends the request");
        tests++; if (last_cfg[0] != DIGI_KIND) { fails++; printf("FAIL cfg kind\n"); } else printf("ok   %-44s\n", "request carries our kind");
    }
    /* menus: aliases sanitised and upper-cased; trace alias cleared -> TEMP; substitution order First/ID/NOID */
    {
        char b[64];
        dgalias_set("wide1-1, relay"); dgalias_get(b); expect("alias editor text", b, "WIDE1-1,RELAY");
        dgtalias_set(""); dgtalias_get(b); expect("UItrace alias cleared", b, "TEMP");
        dgsubst_set(0); tests++; if (mem[0x1B04] != 2) { fails++; printf("FAIL subst First\n"); }
        dgsubst_set(1); tests++; if (mem[0x1B04] != 0) { fails++; printf("FAIL subst ID\n"); }
        dgsubst_set(2); tests++; if (mem[0x1B04] != 1 || dgsubst_get() != 2) { fails++; printf("FAIL subst NOID\n"); }
        dgcheck_set(250); tests++; if (dgcheck_get() != 250) { fails++; printf("FAIL check 250\n"); }
    }
    printf("\n%d tests, %d failed\n", tests, fails);
    return fails != 0;
}
