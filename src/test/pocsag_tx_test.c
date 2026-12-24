/* POCSAG TX round trip: pocsag_tx -> 48 kHz baseband (+ DC, noise) -> pocsag_rx, all rates and frames.
   ./pocsag_tx_test -> PASS */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../pocsag_tx.h"
#include "../pocsag_rx.h"

static pocsag_msg_t got[16]; static int ngot;
static void on_msg(void *ctx, const pocsag_msg_t *m) { (void)ctx; if (ngot < 16) got[ngot++] = *m; }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static float gauss(void) { float u = (rand() + 1.0f) / ((float)RAND_MAX + 2.0f), v = rand() / ((float)RAND_MAX + 1.0f);
                           return sqrtf(-2 * logf(u)) * cosf(6.2831853f * v); }

/* encode, render (6000 = 4.5 kHz, as tools/pocsag_gen.py), DC -2800, noise sigma 600, decode in blocks of 24 */
static int tx_func = 3;                            /* sub-RIC of roundtrip(): 3 = D */
static void roundtrip(uint32_t ric, const char *text, int rate)
{
    static uint32_t cw[256]; static pocsag_rx_t rx; pocsag_mod_t m; float f[24]; int16_t s[24];
    int n = pocsag_tx_codewords(ric, tx_func, text, (int)strlen(text), cw, 256), k, i, lead;
    CHECK(n > 0, "codewords ric %u", ric);
    if (n <= 0) return;
    ngot = 0; pocsag_rx_init(&rx, on_msg, 0); pocsag_mod_init(&m, cw, n, rate);
    for (lead = 0; lead < 100; lead++) {           /* 50 ms carrier before */
        for (i = 0; i < 24; i++) s[i] = (int16_t)(-2800 + 600 * gauss());
        pocsag_rx_process(&rx, s, 24);
    }
    while ((k = pocsag_mod_render(&m, f, 24)) > 0) {
        for (i = 0; i < k; i++) s[i] = (int16_t)lrintf(6000 * f[i] - 2800 + 600 * gauss());
        pocsag_rx_process(&rx, s, k);
    }
    for (lead = 0; lead < 400; lead++) {
        for (i = 0; i < 24; i++) s[i] = (int16_t)(-2800 + 600 * gauss());
        pocsag_rx_process(&rx, s, 24);
    }
    CHECK(ngot == 1, "ric %u rate %d '%s': %d messages", ric, rate, text, ngot);
    if (ngot < 1) return;
    CHECK(got[0].ric == ric && got[0].func == (tx_func & 3) && got[0].rate == rate && !got[0].bad && !strcmp(got[0].text, text),
          "ric %u/%u func %d rate %d/%d bad %d text '%s' / '%s'", got[0].ric, ric, got[0].func, got[0].rate, rate,
          got[0].bad, got[0].text, text);
}

/* a stream fed 17 codewords at a time renders the same samples as the one-shot page */
static void stream_equals_oneshot(void)
{
    static uint32_t all[64], buf[POCSAG_TX_CWBUF]; static float a[200000], b[200000];
    pocsag_mod_t m; int n = pocsag_tx_codewords(1234567, 3, "STREAM", 6, all, 64), na = 0, nb = 0, k, fed, i;
    CHECK(n == 34, "stream codewords %d", n);
    pocsag_mod_init(&m, all, n, 1);
    while ((k = pocsag_mod_render(&m, a + na, 24)) > 0) na += k;
    pocsag_mod_init(&m, buf, 0, 1);
    for (fed = 0; fed < 17; fed++) buf[fed & (POCSAG_TX_CWBUF - 1)] = all[fed];
    pocsag_mod_more(&m, 17);
    for (;;) {
        if (fed < n && pocsag_mod_left(&m) < 17 && pocsag_mod_room(&m) >= 17) {
            for (i = 0; i < 17; i++) buf[(fed + i) & (POCSAG_TX_CWBUF - 1)] = all[fed + i];
            pocsag_mod_more(&m, 17); fed += 17;
        }
        if ((k = pocsag_mod_render(&m, b + nb, 24)) <= 0) break;
        nb += k;
    }
    CHECK(na == nb && !memcmp(a, b, sizeof(float) * (size_t)na), "stream %d samples, one-shot %d", nb, na);
    {   /* data after the last bit: the tail has begun, more() is ignored */
        pocsag_mod_t t; float x[24]; int c = 0;
        pocsag_mod_init(&t, buf, 0, 1);
        for (i = 0; i < 17; i++) buf[i] = all[i];
        pocsag_mod_more(&t, 17);
        while (t.bit < t.nbits) c += pocsag_mod_render(&t, x, 1);
        pocsag_mod_render(&t, x, 1);
        pocsag_mod_more(&t, 17);
        CHECK(t.ncw == 17 && c > 0, "more() in the tail: ncw %d", t.ncw);
    }
}

/* two pages and an idle batch between them in one stream: both decode */
static void stream_roundtrip(void)
{
    static uint32_t all[128], buf[POCSAG_TX_CWBUF]; static pocsag_rx_t rx;
    pocsag_mod_t m; float f[24]; int16_t s[24]; int n, k, i, fed = 0;
    n = pocsag_tx_codewords(8, 3, "A", 1, all, 64);
    pocsag_idle_batch(all + n); n += 17;
    n += pocsag_tx_codewords(995, 3, "B", 1, all + n, 64);
    ngot = 0; pocsag_rx_init(&rx, on_msg, 0); pocsag_mod_init(&m, buf, 0, 1);
    for (i = 0; i < 100; i++) { for (k = 0; k < 24; k++) s[k] = (int16_t)(-2800 + 600 * gauss()); pocsag_rx_process(&rx, s, 24); }
    for (;;) {
        if (fed < n && pocsag_mod_room(&m) >= 17) {
            for (i = 0; i < 17; i++) buf[(fed + i) & (POCSAG_TX_CWBUF - 1)] = all[fed + i];
            pocsag_mod_more(&m, 17); fed += 17;
        }
        if ((k = pocsag_mod_render(&m, f, 24)) <= 0) break;
        for (i = 0; i < k; i++) s[i] = (int16_t)lrintf(6000 * f[i] - 2800 + 600 * gauss());
        pocsag_rx_process(&rx, s, k);
    }
    for (i = 0; i < 400; i++) { for (k = 0; k < 24; k++) s[k] = (int16_t)(-2800 + 600 * gauss()); pocsag_rx_process(&rx, s, 24); }
    CHECK(ngot == 2 && got[0].ric == 8 && !strcmp(got[0].text, "A") && got[1].ric == 995 && !strcmp(got[1].text, "B"),
          "stream roundtrip: %d messages", ngot);
}

int main(void)
{
    static const uint32_t gold[34] = {   /* tools/pocsag_gen.py: RIC 1234567, func 3, "TEST" */
        0x7CD215D8, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197,
        0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x4B5A1A25,
        0x95A393FC, 0x7CD215D8, 0xCA90047C, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197,
        0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197, 0x7A89C197,
        0x7A89C197, 0x7A89C197 };
    uint32_t cw[64]; char t[64]; int n, r, f, ok = 1, i;
    const char *texts[3] = { "A", "Hello", "0123456789 The quick brown fox jumps over the lazy dog. ABCDEFGHIJKLMNOPQ" };

    n = pocsag_tx_codewords(1234567, 3, "TEST", 4, cw, 64);
    CHECK(n == 34, "codewords %d", n);
    for (i = 0; i < 34 && n == 34; i++) ok &= cw[i] == gold[i];
    CHECK(ok, "codewords differ from pocsag_gen.py");
    CHECK(pocsag_tx_codewords(1234567, 3, "TEST", 4, cw, 20) < 0, "max too small");
    CHECK(pocsag_tx_codewords(8, 3, "", 0, cw, 64) == 17, "empty text: a tone-only page, the address alone");

    n = pocsag_tx_text("Gr\xc3\xbc\xc3\x9f" "e \xc3\x84\xc3\x96\xc3\x9c\xc3\xa4\xc3\xb6 \xe2\x82\xac\x01", 23, t, 64);
    CHECK(n == 14 && !memcmp(t, "Gr}~e [\\]{| ??", 14), "text utf-8 '%.*s' %d", n, t, n);
    n = pocsag_tx_text("\xfc\xdf\xc4", 3, t, 64);      /* Latin-1 */
    CHECK(n == 3 && !memcmp(t, "}~[", 3), "text latin-1 '%.*s'", n, t);
    n = pocsag_tx_text("abcdef", 6, t, 4);
    CHECK(n == 4, "text max %d", n);

    for (r = 0; r < 3; r++)
        for (f = 0; f < 8; f++)
            for (i = 0; i < 3; i++) roundtrip(8 * 1234 + f, texts[i], r);
    /* DAPNET Skyper names / news (characters + 1): 0x7F is a character, '.' (a hyphen) is no sign of damage */
    roundtrip(4520, "H!Tusb\x7f" "f", 1); roundtrip(4512, "1H*B\x7f", 1);
    roundtrip(4520, "H!B...........C", 1);
    tx_func = 1; roundtrip(208, "Sub-RIC B", 1); tx_func = 2; roundtrip(1234567, "Sub-RIC C", 1);
    tx_func = POCSAG_TX_NUM;                           /* a numeric page on A, 5 digits per codeword */
    for (r = 0; r < 3; r++) { roundtrip(208, "1", r); roundtrip(209, "12345", r); roundtrip(210, "(0681) 123-456", r); }
    roundtrip(8 * 1234 + 7, "0123456789 0123456789 0123456789 0123456789 0123456789 0123456789 01", 1);
    tx_func = 3; roundtrip(208, "12345", 1);           /* digits stay text, also on A: the same message codewords as on D */
    for (r = 0; r < 3; r++) for (f = 0; f < 8; f++) { tx_func = f & 3; roundtrip(8 * 1234 + f, "", r); }   /* tone only */
    tx_func = 3;
    {   /* a text page that breaks off behind its address is no tone-only page: noise, or an address with bit errors, follows */
        static pocsag_rx_t rx; pocsag_mod_t m; float f[24]; int16_t s[24]; uint32_t cw[64]; int k, q, tones = 0, n2;
        for (r = 0; r < 300; r++) {
            n2 = pocsag_tx_codewords(208, 3, "TEXT", 4, cw, 64);
            for (i = 0; i < n2; i++) if (cw[i] & 0x80000000u) break;
            for (; i < n2; i++) cw[i] = r & 1 ? pocsag_bch_encode((uint32_t)rand() & 0x7FFFF800u) ^ 0x00100400u : (uint32_t)rand() << 16 ^ (uint32_t)rand();
            ngot = 0; pocsag_rx_init(&rx, on_msg, 0); pocsag_mod_init(&m, cw, n2, 1);
            while ((k = pocsag_mod_render(&m, f, 24)) > 0) { for (i = 0; i < k; i++) s[i] = (int16_t)lrintf(6000 * f[i]); pocsag_rx_process(&rx, s, k); }
            pocsag_rx_restart(&rx);
            for (q = 0; q < ngot; q++) tones += got[q].ric == 208 && !got[q].len;
        }
        CHECK(tones == 0, "%d of 300 broken text pages came out as tone only", tones);
    }
    {   /* noise: no page at all may come out for one given RIC, and tone-only ones stay rare */
        static pocsag_rx_t rx; int16_t s[24]; int tones = 0, b, q;
        ngot = 0; pocsag_rx_init(&rx, on_msg, 0);
        for (b = 0; b < 2000 * 600; b++) {             /* 10 min */
            for (i = 0; i < 24; i++) s[i] = (int16_t)(6000 * gauss());
            pocsag_rx_process(&rx, s, 24);
            for (q = 0; q < ngot; q++) tones += !got[q].len;
            ngot = 0;
        }
        printf("noise, 10 min: %d tone-only pages (any RIC)\n", tones);
        CHECK(tones < 60, "too many from noise");
    }
    { uint32_t a[64], d[64]; int na = pocsag_tx_codewords(208, 0, "12345", 5, a, 64), nd = pocsag_tx_codewords(208, 3, "12345", 5, d, 64), k, df = 0;
      for (k = 0; k < na; k++) df += a[k] != d[k];
      CHECK(na == nd && df == 1, "digits as text on A: %d %d, %d differ", na, nd, df);
      CHECK(pocsag_tx_codewords(208, POCSAG_TX_NUM, "12a", 3, a, 64) < 0, "numeric page with a letter"); }
    roundtrip(1, "min", 1); roundtrip(2097151, "max", 1);
    CHECK(pocsag_tx_ms(34, 1) > 1300 && pocsag_tx_ms(34, 1) < 1500, "air time %u ms", pocsag_tx_ms(34, 1));

    { uint32_t ib[17]; int ok2 = 1; pocsag_idle_batch(ib); for (i = 1; i < 17; i++) ok2 &= ib[i] == 0x7A89C197u;
      CHECK(ib[0] == 0x7CD215D8u && ok2, "idle batch"); }
    stream_equals_oneshot();
    stream_roundtrip();
    printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
