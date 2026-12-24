/* src/arm/pgst.c: ring and retune state (./pgst_test) */
#include <stdio.h>
#include <string.h>
#include "../arm/pgst.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    uint32_t hdr[16] = {0}, dsp[16] = {0};
    uint8_t slots[8 * 68], b[68], copy[sizeof slots], rec[0x28], out[0x28];
    pgt_t t;
    int i;

    pgst_open(hdr, dsp);
    CHECK(hdr[0] == PGST_MAGIC && pgst_space(hdr, dsp) == 8 && !pgst_pending(hdr, dsp), "open");
    CHECK(!pgst_synced(hdr, dsp), "not synced before the DSP saw the open");
    dsp[3] = hdr[4];
    CHECK(pgst_synced(hdr, dsp), "synced");
    for (i = 0; i < 8; i++) { memset(b, i + 1, 68); CHECK(pgst_put(hdr, dsp, slots, b) == 0, "put %d", i); }
    memcpy(copy, slots, sizeof slots); memset(b, 0xEE, 68);
    CHECK(pgst_put(hdr, dsp, slots, b) == 5 && !memcmp(copy, slots, sizeof slots), "9th put: full, slots unchanged");
    CHECK(pgst_space(hdr, dsp) == 0 && pgst_pending(hdr, dsp) == 8, "full");
    dsp[0] += 3;
    CHECK(pgst_space(hdr, dsp) == 3 && pgst_pending(hdr, dsp) == 5, "space after the DSP took 3");
    CHECK(pgst_put(hdr, dsp, slots, b) == 0 && slots[0] == 0xEE && slots[67] == 0xEE, "slot 0 reused");
    pgst_end(hdr); CHECK(hdr[2] == hdr[1], "end mark");
    pgst_flush(hdr); CHECK(hdr[3] == hdr[1], "flush mark");
    hdr[1] = 0xFFFFFFFEu; dsp[0] = 0xFFFFFFFEu; hdr[2] = hdr[3] = 0;
    for (i = 0; i < 4; i++) CHECK(pgst_put(hdr, dsp, slots, b) == 0, "wrap put %d", i);
    CHECK(hdr[1] == 2u && pgst_pending(hdr, dsp) == 4 && pgst_space(hdr, dsp) == 4, "wrap");
    pgst_flush(hdr); CHECK(hdr[3] == 2u, "flush value 2");
    hdr[1] = 0; dsp[0] = 0; hdr[3] = 0; pgst_flush(hdr); CHECK(hdr[3] == 0, "flush at wr 0: nothing written, no mark");
    pgst_close(hdr); CHECK(hdr[0] == 0, "close");
    { uint32_t g = hdr[4]; pgst_open(hdr, dsp); CHECK(hdr[4] == g + 1 && !pgst_synced(hdr, dsp), "reopen: new gen"); }

    memset(rec, 0, sizeof rec);
    CHECK(pgt_clean(rec), "clean");
    rec[9] = 0x19; CHECK(!pgt_clean(rec), "DV is not clean (the hotspot band A goes to FM)");
    rec[9] = 0x09; CHECK(pgt_clean(rec), "FM, fine bits 9: clean");
    rec[9] = 0;
    pgt_start(&t, 439987500u, 100);
    CHECK(t.st == PGT_FQ, "start");
    CHECK(pgt_step(&t, 439987500u, rec, 150, out) == 0 && t.st == PGT_READY, "right frequency, clean: ready");
    rec[10] = 0x80;
    pgt_start(&t, 439987500u, 100);
    CHECK(pgt_step(&t, 439987500u, rec, 150, out) == 1 && out[10] == 0 && t.st == PGT_FO, "tone: FO, %02x", out[10]);
    CHECK(pgt_step(&t, 439987500u, rec, 160, out) == 0 && t.st == PGT_FO, "FO pending");
    rec[10] = 0;
    CHECK(pgt_step(&t, 439987500u, rec, 170, out) == 0 && t.st == PGT_READY, "FO done");
    rec[10] = 0x05; rec[0] = 0x12; rec[9] = 0x34;
    pgt_start(&t, 439987500u, 100);
    CHECK(pgt_step(&t, 439987500u, rec, 150, out) == 1 && out[10] == 0x04 && out[0] == 0x12 && out[9] == 0x34,
          "shift: FO with bit 2 kept, rest unchanged");
    rec[10] = 0; rec[9] = 0x69;                   /* NFM (mode 6), fine bits 9 */
    pgt_start(&t, 439987500u, 100);
    CHECK(pgt_step(&t, 439987500u, rec, 150, out) == 1 && out[9] == 0x09 && out[10] == 0, "NFM: FO to FM, %02x", out[9]);
    rec[9] = 0x09;
    CHECK(pgt_step(&t, 439987500u, rec, 160, out) == 0 && t.st == PGT_READY, "FM now: ready");
    rec[10] = 0;
    pgt_start(&t, 439987500u, 100);
    CHECK(pgt_step(&t, 439975000u, rec, 600, out) == 0 && t.st == PGT_FQ, "25 kHz step: still waiting");
    CHECK(pgt_step(&t, 439975000u, rec, 1100, out) == 0 && t.st == PGT_FAIL, "25 kHz step: fail after 1 s");
    rec[10] = 0x80;
    pgt_start(&t, 439987500u, 100);
    pgt_step(&t, 439987500u, rec, 150, out);
    CHECK(pgt_step(&t, 439987500u, rec, 1200, out) == 0 && t.st == PGT_FAIL, "tone not cleared within 1 s: fail");
    CHECK(pgt_step(&t, 439987500u, rec, 1300, out) == 0 && t.st == PGT_FAIL, "fail stays");

    printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
