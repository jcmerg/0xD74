/* trim.c: menu 996 Digital TX Trim. ./trim_test -> PASS */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#define TRIM_HOST_TEST
static uint8_t nv[4];
static uint32_t TXCFG[8] = { 0x54524D44u, 2 }, sent;
static uint8_t DISP_SEL, bcls[2] = { 3, 3 };
#define TXCFG_MAGIC 0x54524D44u
#define SET_RD(a, n, p) memcpy(p, nv, n)
#define SET_WR(a, n, p) memcpy(nv, p, n)
#define TX_SET(hz, b) (sent = (hz))
#define BAND_CLASS(b) bcls[b]
#define LAMP_REQUEST(a, b) ((void)0)
#define TX_OFF() ((void)0)
static uint32_t rx_hzs[3] = { 0, 435000000u, 435000000u };  /* the bands (1 A, 2 B) receive here */
#define rx_hz rx_hzs[1]
#define RX_HZ(b) rx_hzs[b]
#include "../arm/trim.c"
uint8_t rf_inhibit, rf_blocked;
void mmdvm_tx_off(void) {}
void mmdvm_term_update(uint32_t s) { (void)s; }
uint32_t term_setting(void) { return 0; }
void arm_trail(uint32_t c, uint32_t a, uint32_t b) { (void)c; (void)a; (void)b; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int tx(void) { const uint32_t f = 433650000u; tx_freq(f, 0); tx_off(); return (int)(sent - f); }
static void raw(int sel, int nsel, int w) { nv[0] = (uint8_t)sel; nv[1] = (uint8_t)nsel; nv[2] = (uint8_t)w; nv[3] = (uint8_t)(w >> 8); }
int main(void)
{
    uint32_t v;
    raw(0xFF, 0xFF, 0xFFFF); CHECK(trim_get() == 20 && tx() == 0, "erased: %d", tx());
    raw(0, 0xFF, -179); CHECK(trim_get() == 20 && tx() == 0, "Auto with a learned value: %d", tx());
    raw(21, 0xFF ^ 21, -179); CHECK(trim_get() == 20 && tx() == 0, "V2.07's 0 Hz: %d", tx());
    raw(41, 0xFF ^ 41, 0); CHECK(trim_get() == 40 && tx() == 1000, "V2.07's +1000 Hz: %d", tx());
    raw(1, 0xFF ^ 1, 0); CHECK(trim_get() == 0 && tx() == -1000, "V2.07's -1000 Hz: %d", tx());
    raw(0xC0, 0x3F, 0);                                    /* 997 MMDVM Hotspot in the same byte stays */
    for (v = 0; v < 41; v++) { trim_set(v); CHECK(trim_get() == v && tx() == -1000 + 50 * (int)v && (nv[0] & 0xC0) == 0xC0 && nv[1] == (uint8_t)~nv[0], "option %u: %d", v, tx()); }
    trim_set(99); CHECK(tx() == 0, "bad option");
    trim_set(30); TXCFG[1] = 0; CHECK(tx() == 0, "D-STAR shifted"); TXCFG[1] = 2; bcls[0] = 0; CHECK(tx() == 0, "FM shifted");
    /* TXCFG bit 31: no DMR walk on a channel that sends where it receives */
    rx_hz = 433650000u; TXCFG[1] = 1; tx(); CHECK(TXCFG[1] == (1u | 1u << 31), "simplex channel: %08x", TXCFG[1]);
    rx_hz = 441250000u; tx(); CHECK(TXCFG[1] == 1, "repeater channel: %08x", TXCFG[1]);
    DISP_SEL = 1; rx_hzs[2] = 433650000u; tx(); CHECK(TXCFG[1] == (1u | 1u << 31), "band B simplex: %08x", TXCFG[1]);
    DISP_SEL = 0; tx(); CHECK(TXCFG[1] == 1, "back on band A, repeater: %08x", TXCFG[1]);
    rx_hz = 433650000u;
    tx(); rf_inhibit = 1; tx(); CHECK(TXCFG[1] == 1, "terminal mode: %08x", TXCFG[1]);
    puts(fails ? "FAILED" : "PASS");
    return fails != 0;
}
