/* Own position in YSF and M17 calls (src/arm/pos.c): $GPRMC parsing, the hidden digits of menu 402, and both on-air
 * records decoded again over the whole globe.   ./pos_test   (exit 0 = pass) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define POS_HOST_TEST
#include "../arm/pos.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* decoder of the Yaesu record, written from YSFGateway's rules -> 1/100 minutes; 0 = refused */
static int ysf_dec(const uint8_t *b, int32_t *lat, int32_t *lon)
{
    unsigned sum = 0, d, m, x, i;
    for (i = 0; i < 19; i++) sum += b[i];
    if (b[18] != 3 || b[19] != (sum & 255) || b[1] != 0x22 || b[2] != 0x62) return 0;
    for (i = 5; i < 11; i++) if (((b[i] & 0xF0) != 0x50 && (b[i] & 0xF0) != 0x30) || (b[i] & 15) > 9) return 0;
    d = (b[5] & 15) * 10u + (b[6] & 15); m = (b[7] & 15) * 1000u + (b[8] & 15) * 100u + (b[9] & 15) * 10u + (b[10] & 15);
    if (d > 89 || m > 5999) return 0;
    *lat = (int32_t)(d * 6000 + m); if ((b[8] & 0xF0) == 0x30) *lat = -*lat;
    x = b[11];
    if ((b[9] & 0xF0) == 0x50) {
        if (x >= 0x76 && x <= 0x7F) d = x - 0x76; else if (x >= 0x6C && x <= 0x75) d = 100 + x - 0x6C;
        else if (x >= 0x26 && x <= 0x6B) d = 110 + x - 0x26; else return 0;
    } else { if (x < 0x26 || x > 0x7F) return 0; d = 10 + x - 0x26; }
    x = b[12];
    if (x >= 0x58 && x <= 0x61) m = x - 0x58; else if (x >= 0x26 && x <= 0x57) m = 10 + x - 0x26; else return 0;
    if (b[13] < 0x1C || b[13] > 0x7F) return 0;
    *lon = (int32_t)(d * 6000 + m * 100 + b[13] - 0x1C); if ((b[10] & 0xF0) == 0x50) *lon = -*lon;
    return 1;
}
static double s24(const uint8_t *p) { int32_t v = p[0] << 16 | p[1] << 8 | p[2]; return v & 0x800000 ? v - 0x1000000 : v; }

int main(void)
{
    int32_t a, o, a2, o2;
    uint8_t y[20], m[14];
    long n = 0;
    CHECK(pos_parse_rmc("$GPRMC,120000.00,A,5007.1234,N,00830.5678,E,0.0,,241226,,,A*00", 0, &a, &o));
    CHECK(a == (50 * 60 + 7) * 10000 + 1200 && o == (8 * 60 + 30) * 10000 + 5600);
    CHECK(pos_parse_rmc("$GPRMC,,A,3351.50,S,07039.99,W,,,,,,A*00", 1, &a, &o) && a == -((33 * 60 + 51) * 10000 + 5000) && o == -((70 * 60 + 39) * 10000 + 9000));
    CHECK(pos_parse_rmc("$GPRMC,,A,3351.50,S,07039.99,W", 4, &a, &o) && a == -33 * 600000 && o == -70 * 600000);
    CHECK(pos_parse_rmc("$GPRMC,,A,3351.50,S,07039.99,W", 3, &a, &o) && a == -(33 * 600000 + 500000) && o == -(70 * 600000 + 300000));
    CHECK(!pos_parse_rmc("$GPRMC,120000,V,5007.12,N,00830.56,E,,,,,,N*00", 0, &a, &o));      /* no fix */
    CHECK(!pos_parse_rmc("$GPRMC,120000,V,,,,,,,241226,,,N*00", 0, &a, &o));
    CHECK(!pos_parse_rmc("$GPRMC,120000,A,,N,,E,,,,,,A*00", 0, &a, &o));
    CHECK(!pos_parse_rmc("$GPGGA,120000,A,5007.12,N,00830.56,E", 0, &a, &o));
    CHECK(!pos_parse_rmc("$GPRMC,120000,A,5067.12,N,00830.56,E", 0, &a, &o));
    CHECK(!pos_parse_rmc("$GPRMC,120000,A,9100.00,N,00830.56,E", 0, &a, &o));
    CHECK(!pos_parse_rmc("$GPRMC,120000,A,5007.12", 0, &a, &o));
    CHECK(!pos_parse_rmc("", 0, &a, &o));
    for (a = -53999999; a < 54000000; a += 1234567) for (o = -107999999; o < 108000000; o += 345677) {
        double la, lo;
        pos_ysf(a, o, y); n++;
        if (!ysf_dec(y, &a2, &o2) || a2 != a / 100 || o2 != o / 100) { printf("FAIL: YSF %d %d\n", a, o); fails++; if (fails > 9) return 1; }
        pos_m17(a, o, m);
        la = s24(m + 3) * 54000000.0 / 8388607.0; lo = s24(m + 6) * 108000000.0 / 8388607.0;
        if (la - a > 10 || a - la > 10 || lo - o > 20 || o - lo > 20 || !(m[1] & 0x80)) { printf("FAIL: M17 %d %d -> %f %f\n", a, o, la, lo); fails++; if (fails > 9) return 1; }
    }
    pos_ysf(54000000, 108000000, y); CHECK(ysf_dec(y, &a2, &o2));
    pos_m17(54000000, -108000000, m); CHECK(s24(m + 3) == 8388607 && s24(m + 6) == -8388607);
    printf("%ld positions\n%s\n", n, fails ? "FAILED" : "PASS");
    return fails != 0;
}
