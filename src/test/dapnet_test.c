/* src/arm/dapnet.c: DAPNET Skyper rubric and time formats. ./dapnet_test -> PASS */
#include <stdio.h>
#include <string.h>
#include "../arm/dapnet.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void news(const char *s, int want_r, int want_n, const char *want)
{
    char out[100]; int r = -9, sl = -9, k = dapnet_rubric_news(s, (int)strlen(s), &r, &sl, out, sizeof out);
    if (!want) { CHECK(k == -1, "news '%s' accepted (%d)", s, k); return; }
    CHECK(k == (int)strlen(want) && r == want_r && sl == want_n && !memcmp(out, want, strlen(want)),
          "news '%s': k %d r %d n %d '%.*s'", s, k, r, sl, k > 0 ? k : 0, out);
}
static void name(const char *s, int want_r, const char *want)
{
    char out[40]; int r = -9, k = dapnet_rubric_name(s, (int)strlen(s), &r, out, sizeof out);
    if (!want) { CHECK(k == -1, "name '%s' accepted (%d)", s, k); return; }
    CHECK(k == (int)strlen(want) && r == want_r && !memcmp(out, want, strlen(want)), "name '%s': k %d r %d", s, k, r);
}
static void tm(const char *s, int ok, int y, int mo, int d, int h, int mi, int se)
{
    uint8_t v[6] = { 0 }; int k = dapnet_time(s, (int)strlen(s), v);
    if (!ok) { CHECK(k == -1, "time '%s' accepted", s); return; }
    CHECK(k == 0 && v[0] == y && v[1] == mo && v[2] == d && v[3] == h && v[4] == mi && v[5] == se,
          "time '%s': %d %d-%d-%d %d:%d:%d", s, k, v[0], v[1], v[2], v[3], v[4], v[5]);
}
static void csv(uint32_t ric, const char *s, const char *want)
{
    char out[100]; int k = dapnet_csv(ric, s, (int)strlen(s), out, sizeof out);
    if (!want) { CHECK(k == -1, "csv '%s' decoded (%d)", s, k); return; }
    CHECK(k == (int)strlen(want) && !memcmp(out, want, strlen(want)), "csv '%s': k %d '%.*s'", s, k, k > 0 ? k : 0, out);
}
int main(void)
{
    csv(4520, "H!Fejohfo.Ofdlbsibvtfo", "41/1: Edingen-Neckarhausen");
    csv(4520, "~*Bcd", "95/10: Abc"); csv(4520, "\x20!Bcd", "1/1: Abc");
    csv(4512, "1H*EY.Jogp", "41: DX-Info");
    csv(4520, "\x1f!Bcd", 0); csv(4512, "2H*EY", 0);       /* not in the format: as received */
    csv(4521, "H!Bcd", 0); csv(2504, "193500   161018", 0);  /* other RICs: as received */
    { char o[8]; int k = dapnet_csv(4520, "~*Bcdefghi", 10, o, 7); CHECK(k == 7 && !memcmp(o, "95/10: ", 7), "csv full: %d", k); }
    news("H!Fejohfo.Ofdlbsibvtfo", 41, 1, "Edingen-Neckarhausen");
    news("\x20!Bcd", 1, 1, "Abc");                 /* rubric 1 */
    news("~*Bcd", 95, 10, "Abc");                  /* rubric 95, slot 10 */
    news("H!B!C", 41, 1, "A B");                   /* 0x21 -> space */
    news("H!B C", 41, 1, "A B");                   /* 0x20 (would be 0x1F) -> space */
    news("\x1f!Bcd", 0, 0, 0); news("\x7f!Bcd", 0, 0, 0);
    news("H\x20" "Bcd", 0, 0, 0); news("H+Bcd", 0, 0, 0); news("H!", 0, 0, 0); news("H", 0, 0, 0);
    news("H!Tusb\x7f" "f", 41, 1, "Strasse");        /* sharp s (0x7E + 1) -> ss */
    news("H!B.C", 41, 1, "A-B");                   /* '-' + 1 = '.' */
    name("1H*EY.Jogp", 41, "DX-Info");
    name("2H*EY.Jogp", 0, 0); name("1H+EY", 0, 0); name("1H*", 0, 0); name("1\x7f*EY", 0, 0);
    tm("193500   161018", 1, 18, 10, 16, 19, 35, 0);
    tm("193500 161018", 1, 18, 10, 16, 19, 35, 0);
    tm("000000  010126", 1, 26, 1, 1, 0, 0, 0);
    tm("243500   161018", 0, 0, 0, 0, 0, 0, 0); tm("196000   161018", 0, 0, 0, 0, 0, 0, 0);
    tm("193560   161018", 0, 0, 0, 0, 0, 0, 0); tm("193500   161318", 0, 0, 0, 0, 0, 0, 0);
    tm("193500   001018", 0, 0, 0, 0, 0, 0, 0); tm("193500   321018", 0, 0, 0, 0, 0, 0, 0);
    tm("1935   161018", 0, 0, 0, 0, 0, 0, 0); tm("193500161018", 0, 0, 0, 0, 0, 0, 0);
    tm("120000   310118", 1, 18, 1, 31, 12, 0, 0); tm("120000   290224", 1, 24, 2, 29, 12, 0, 0);
    tm("120000   310218", 0, 0, 0, 0, 0, 0, 0); tm("120000   290223", 0, 0, 0, 0, 0, 0, 0);
    tm("120000   310418", 0, 0, 0, 0, 0, 0, 0);
    tm("1935a0   161018", 0, 0, 0, 0, 0, 0, 0); tm("193500    161018", 0, 0, 0, 0, 0, 0, 0);
    printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
