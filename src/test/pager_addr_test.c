/* pager_tx.c pager_addr: which APRS addressees are pages. ./pager_addr_test -> PASS */
#include <stdio.h>
#include <string.h>
#define PAGER_HOST_TEST
#include "../arm/pager_tx.c"

static int fails, num;
static void tf(const char *a9, int want, uint32_t ric, uint32_t func)
{
    uint8_t a[9]; uint32_t r = 0, f = 9; int got;
    memset(a, 0, 9); memcpy(a, a9, strlen(a9) < 9 ? strlen(a9) : 9);
    got = pager_addr(a, &r, &f);
    if ((got != 0) != want || (want && got != 1 + num) || (want && (r != ric || f != func))) { fails++; printf("FAIL '%s': %d %u %u\n", a9, got, r, f); }
}
static void t(const char *a9, int want, uint32_t ric) { tf(a9, want, ric, 3); }      /* no letter: sub-RIC D */
int main(void)
{
    t("PG1", 1, 1); t("PG2097151", 1, 2097151); t("PG208    ", 1, 208); t("PG0012", 1, 12);
    t("PG0", 0, 0); t("PG2097152", 0, 0); t("PG12AB", 0, 0); t("PGX", 0, 0); t("pg123", 0, 0); t("PG", 0, 0);
    tf("PG208A", 1, 208, 0); tf("PG208B  ", 1, 208, 1); tf("PG208C", 1, 208, 2); tf("PG208D", 1, 208, 3);
    tf("PG123456B", 1, 123456, 1); tf("P1234567B", 1, 1234567, 1); tf("P2097151D", 1, 2097151, 3);
    t("PG208E", 0, 0); t("PG208BB", 0, 0); t("PG208B1", 0, 0); t("PGB", 0, 0); t("PG208 B", 0, 0);
    t("P1234567", 0, 0); t("P123456B", 0, 0); t("P2097152B", 0, 0); t("P1234567E", 0, 0); t("P0000000B", 0, 0);
    /* PG is also a Dutch callsign prefix: PG5B is a station; RIC 5 with a sub-RIC is PG05B */
    t("PG1A", 0, 0); t("PG5B", 0, 0); t("PG2D     ", 0, 0); tf("PG05B", 1, 5, 1); t("PG5", 1, 5);
    num = 1; tf("PG208N", 1, 208, 0); tf("PG05N   ", 1, 5, 0); tf("P1234567N", 1, 1234567, 0); num = 0;   /* numeric, on A */
    num = 2; tf("PG208T", 1, 208, 3); tf("P1234567T", 1, 1234567, 3); num = 0;   /* tone only: the text picks A..D */
    t("PG5T", 0, 0); t("PG208TA", 0, 0);
    { static const char *const s[] = { "A", "b", "D ", "", "E", "AB", "!" }; static const int w[] = { 0, 1, 3, -1, -1, -1, -1 }; int i;
      for (i = 0; i < 7; i++) if (pager_tone(s[i], 0x43) != w[i]) { fails++; printf("FAIL tone '%s'\n", s[i]); } }
    t("PG5N", 0, 0); t("PG208NA", 0, 0);
    t("PG12 3", 0, 0); t("XPG12", 0, 0); t("PG9999999", 0, 0);
    {   /* digits only: a numeric page */
        static const struct { const char *s; int num; } c[] = { { "12345", 1 }, { "0681 123-45", 1 }, { "(0681) 1", 1 },
            { "", 0 }, { " - ", 0 }, { "12a", 0 }, { "+49", 0 }, { "U1", 0 }, { "1*2", 0 }, { "DL1ABC: 12", 0 } };
        unsigned i;
        for (i = 0; i < sizeof c / sizeof c[0]; i++)
            if (pocsag_numeric(c[i].s, 0x43) != c[i].num) { fails++; printf("FAIL numeric '%s'\n", c[i].s); }
    }
    printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
