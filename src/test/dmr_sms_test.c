/* src/arm/dmr_sms.c: text messages over DMR. ./dmr_sms_test -> PASS
 * Codings against bursts and values heard on air (test vectors of ok-dmrlib and RadioFoundry); the service against a simulated
 * BrandMeister (link acknowledgement, TMS acknowledgement, repeats) with losses. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../arm/dmr_data.c"
#include "../arm/dmr_sms.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static int hex(const char *s, uint8_t *o) { int n = 0; unsigned v; while (sscanf(s + 2 * n, "%2x", &v) == 1) o[n++] = (uint8_t)v; return n; }

#define ME 2631234u
#define BM 262993u
static uint32_t now;
static struct { ds_burst_t b[DS_BURSTS]; int n, pre; uint32_t dst, t; } sent[64];
static int air_res, nsent, busy_air, refuse, n_text, n_rep, rep_ok, text_ans;
static char text[DS_TEXT + 1]; static uint32_t text_src;
int ds_air(const ds_burst_t *b, int n, int pre, uint32_t dst)
{
    if (refuse) return 0;
    memcpy(sent[nsent].b, b, (size_t)n * sizeof *b); sent[nsent].n = n; sent[nsent].pre = pre; sent[nsent].dst = dst; sent[nsent].t = now;
    nsent++; busy_air = 60 * (n + pre) + 200;
    return 1;
}
void ds_text(uint32_t src, const char *t, int n) { memcpy(text, t, (size_t)n); text[n] = 0; text_src = src; n_text++; text_ans = ds_answering(); }
void ds_report(uint32_t dst, int ok) { (void)dst; n_rep++; rep_ok = ok; }
static void run(int ms)
{
    while (ms > 0) {
        now += 50; ms -= 50;
        if (busy_air > 0) { busy_air -= 50; if (busy_air <= 0) ds_air_done(now, air_res); }
        ds_tick(now, ME);
    }
}
static void give(const ds_burst_t *o, int n, int lose)
{
    int i;
    for (i = 0; i < n; i++) { now += 60; if (i != lose) ds_rx(now, ME, 2, 1, o[i].dt, o[i].b); ds_tick(now, ME); }
}
static void reset(void) { memset(&rx, 0, sizeof rx); rx.ans = 1; memset(&rsp, 0, sizeof rsp); memset(tx, 0, sizeof tx); memset(&last_pkt, 0, sizeof last_pkt);
    memset(&last_txt, 0, sizeof last_txt); air = tack_wait = 0; nsent = n_text = n_rep = refuse = busy_air = air_res = 0; now += 100000; }
static int rsp_of(int k, uint8_t h[12]) { return sent[k].n == 1 && ds_bptc_dec(sent[k].b[0].b, h) && (h[0] & 15) == 1; }
static void ack(uint32_t code) { uint8_t h[12] = { 1, 0x40 }; ds_burst_t o; wr24(h + 2, ME); wr24(h + 5, BM); h[8] = 0; h[9] = (uint8_t)code; header(&o, h); give(&o, 1, -1); }
static int bm_text(const char *s, int seq, ds_burst_t *o)      /* as BrandMeister sends it: CR LF in front, N(S) 0 */
{
    uint8_t p[340] = { 0 }; int n = 0, i;
    p[2] = 0xE0; p[4] = (uint8_t)(0x80 | (seq & 31)); p[5] = (uint8_t)(4 | (seq & 0x60)); n = 6;
    p[n] = 13; n += 2; p[n] = 10; n += 2;
    for (i = 0; s[i]; i++) { p[n] = (uint8_t)s[i]; n += 2; }
    p[0] = (uint8_t)((n - 2) >> 8); p[1] = (uint8_t)(n - 2);
    return ds_confirmed(ME, BM, 0, 1, PORT_TMS, (uint32_t)seq, p, n, o);
}

int main(void)
{
    static ds_burst_t o[DS_BURSTS], o2[DS_BURSTS];
    uint8_t a[64], b[64], c[64], h[12];
    int i, j, k, n;
    uint32_t id;
    /* CRC-9 of confirmed rate 3/4 blocks, heard on air (a radio's own transmission) */
    { static const struct { const char *d; int s, c; } v[] = { { "47004d00500054002e004a0047004100", 17, 459 }, { "2e00570047005400500044002e004a00", 16, 138 },
        { "4a0047005400470050004d0047004a00", 15, 46 }, { "4a00470044002e00540047004a002e00", 1, 65 }, { "0100000101004d004d00470054002e00", 0, 409 } };
      for (i = 0; i < 5; i++) { n = hex(v[i].d, a); CHECK((ds_crc9(a, n, (uint32_t)v[i].s) ^ MASK34) == (uint32_t)v[i].c); } }
    /* whole bursts heard on air (a repeater's link: bytes swapped in pairs): three data headers and a rate 3/4 block. Not one bit
       to correct, the headers' CRC right, and coded again the same */
    { static const char *const v[] = { "0a391d32802bb93b9221c163bd1557ff5dd7d5f52d5c5211f0218729d34aaa06006d", "0f39d932282ba139b224016ebd1557ff5dd7d5f5105c9a1132208b2d1b43aa0c006b",
                                       "3b3141203d2865701a3761f6bd1557ff5dd7d5f5185cde1de0314f24db13ba150021", "2f25b5e2b622e2f2d276e5320d9657ff5dd7dcf51fe3a1ef2f2202032df2207200e2" };
      for (i = 0; i < 4; i++) {
        memset(b, 0, sizeof b); hex(v[i], a);
        for (j = 0; j < 34; j += 2) { b[j] = a[j + 1]; b[j + 1] = a[j]; }
        memset(c, 0, 25);
        for (j = 0; j < 196; j++) sb(c, j, gb(b, j < 98 ? j : j + 68));
        if (i < 3) { k = !ds_bptc_dec(c, a); ds_bptc_enc(a, b); CHECK(rd16(a + 10) == dd_crc_header(a)); }
        else { k = ds_t34_dec(c, a); ds_t34_enc(a, b); }
        printf("on-air burst %d: %d errors, %02x %02x\n", i, k, a[0], a[1]);
        CHECK(k == 0 && !memcmp(b, c, 25));
      } }
    /* round trips, with bit errors */
    srand(1);
    for (i = 0; i < 20000; i++) {
        for (j = 0; j < 18; j++) a[j] = (uint8_t)rand();
        ds_bptc_enc(a, b); for (j = 0; j < i % 3; j++) { k = rand() % 196; b[k >> 3] ^= (uint8_t)(0x80 >> (k & 7)); }
        CHECK((ds_bptc_dec(b, c), !memcmp(a, c, 12)));
        ds_t34_enc(a, b); if (i & 1) { k = rand() % 196; b[k >> 3] ^= (uint8_t)(0x80 >> (k & 7)); }
        CHECK(ds_t34_dec(b, c) == (i & 1) && !memcmp(a, c, 18));
    }
    /* addressees */
    CHECK(ds_addr((const uint8_t *)"DM262993 ", &id) && id == BM); CHECK(ds_addr((const uint8_t *)"DM2631234", &id) && id == ME);
    CHECK(ds_addr((const uint8_t *)"DM9\0\0\0\0\0\0", &id) && id == 9);
    { static const char *const no[] = { "DM5ABC   ", "DM       ", "DM0      ", "DL262993 ", "DM26299A ", "DM26 2993", "262993   ", "DM2ABC-7 " };
      for (i = 0; i < 8; i++) CHECK(!ds_addr((const uint8_t *)no[i], &id)); }

    /* our text, all well */
    reset(); CHECK(ds_send(now, BM, "echo hello", 10) == 0 && ds_send(now, BM, "x", 1) == 1);
    run(100); CHECK(nsent == 1 && sent[0].pre == 16 && sent[0].dst == BM && sent[0].b[0].dt == 6 && sent[0].b[1].dt == 8);
    CHECK(ds_bptc_dec(sent[0].b[0].b, h) && h[0] == 0x43 && h[1] >> 4 == 4 && (h[8] & 0x80) && (h[8] & 0x7F) == sent[0].n - 1 && rd24(h + 2) == BM && rd24(h + 5) == ME && (h[9] & 15) == 8);
    k = h[9] >> 4 & 7;
    run(2000); ack(1u << 3 | (uint32_t)k); CHECK(n_rep == 1 && rep_ok == 1);
    run(20000); CHECK(nsent == 1);
    /* it reads back at the other end (a second radio with this code, by hand: the addresses swapped) */
    reset(); ds_send(now, BM, "echo hello", 10); run(100);
    for (i = 0; i < sent[0].n; i++) { now += 60; ds_rx(now, BM, 2, 1, sent[0].b[i].dt, sent[0].b[i].b); }
    CHECK(n_text == 1 && !strcmp(text, "echo hello") && text_src == ME && rsp.on && rsp.code >> 3 == 1);
    /* never answered: DS_TRIES times in all, each a new packet (F set, the next number, the same TMS number), every second one at rate 1/2, then the bad news */
    reset(); ds_send(now, BM, "x", 1); run(60000);
    CHECK(nsent == DS_TRIES && n_rep == 1 && rep_ok == 0);
    ds_bptc_dec(sent[0].b[0].b, a); ds_bptc_dec(sent[3].b[0].b, b); CHECK((a[8] & 0x80) && (b[8] & 0x80) && ((b[9] >> 4) - (a[9] >> 4) & 7) == 3);
    CHECK(sent[0].b[1].dt == 8 && sent[1].b[1].dt == 7 && sent[2].b[1].dt == 8 && sent[3].b[1].dt == 7);
    /* each of them reads back at the other end, also the longest text; the acknowledgement of an earlier try counts too */
    { char l[80]; memset(l, 'q', 67); l[67] = 0; for (j = 0; j < 2; j++) { reset(); ds_send(now, BM, j ? l : "echo", j ? 67 : 4); run(40000); CHECK(nsent == DS_TRIES);
      for (k = 0; k < DS_TRIES; k++) { int s = nsent; n_text = 0; memset(&rx, 0, sizeof rx); memset(&last_pkt, 0, sizeof last_pkt); memset(&rsp, 0, sizeof rsp); air = 0; now += 60000;
        for (i = 0; i < sent[k].n; i++) { now += 60; ds_rx(now, BM, 2, 1, sent[k].b[i].dt, sent[k].b[i].b); }
        CHECK(n_text == 1 && !strcmp(text, j ? l : "echo") && s == nsent && sent[k].n <= DS_BURSTS); } } }
    reset(); ds_send(now, BM, "x", 1); run(2500); k = tx[1].ns; run(4500); CHECK(nsent == 2 && tx[1].ns != k && tx[1].st == TX_WAIT); ack(1u << 3 | (uint32_t)k); CHECK(n_rep == 1 && rep_ok);
    /* refused once, then taken; only the TMS acknowledgement gets through: also delivered */
    reset(); ds_send(now, BM, "x", 1); run(100); ds_bptc_dec(sent[0].b[0].b, h); run(1700); ack(1u << 6 | 1u << 3); run(1000); CHECK(nsent == 2 && !n_rep);
    run(1500); { uint8_t p[5] = { 0, 3, 0xBF, 0, tx[1].seq }; n = ds_confirmed(ME, BM, 0, 1, PORT_TMS, 1, p, 5, o); give(o, n, -1); }
    CHECK(n_rep == 1 && rep_ok == 1); run(200); CHECK(nsent == 3 && rsp_of(2, h) && h[9] == 1 << 3);
    /* another number expected */
    reset(); ds_send(now, BM, "x", 1); run(1800); ack(1u << 6 | 5u << 3 | 6u); run(1000); ds_bptc_dec(sent[1].b[0].b, h); CHECK(nsent == 2 && (h[9] >> 4 & 7) == 7);
    /* refused every time: DS_TRIES times in all; nobody there to hear the key-up: DS_FAILS times; the user's PTT in between does not count */
    reset(); ds_send(now, BM, "x", 1); for (i = 0; i < 20; i++) { run(2500); if (!n_rep) ack(1u << 6 | 1u << 3); } CHECK(nsent == DS_TRIES && n_rep == 1 && !rep_ok);
    reset(); air_res = 4; ds_send(now, BM, "x", 1); run(60000); CHECK(nsent == DS_FAILS && n_rep == 1 && !rep_ok);
    reset(); air_res = DS_LATER; ds_send(now, BM, "x", 1); run(10000); CHECK(!n_rep); air_res = 0; run(3000); ack(1u << 3 | tx[1].ns); CHECK(n_rep == 1 && rep_ok);
    /* another number wanted: a new packet with that one (F set), not a repeat; the next text goes on from there; a timeout takes the next number */
    reset(); ds_send(now, BM, "x", 1); run(2500); CHECK(nsent == 1 && ds_bptc_dec(sent[0].b[0].b, h) && (h[8] & 0x80));
    ack(1u << 6 | 5u << 3 | 6); run(3000); CHECK(nsent == 2 && ds_bptc_dec(sent[1].b[0].b, h) && (h[8] & 0x80) && (h[9] >> 4 & 7) == 7);
    run(4500); CHECK(nsent == 3 && ds_bptc_dec(sent[2].b[0].b, h) && (h[8] & 0x80) && (h[9] >> 4 & 7) == 0); ack(1u << 3 | 0); CHECK(n_rep == 1 && rep_ok);
    nsent = 0; ds_send(now, BM, "y", 1); run(3000); CHECK(nsent >= 1 && ds_bptc_dec(sent[0].b[0].b, h) && (h[8] & 0x80) && (h[9] >> 4 & 7) == 1);
    /* undeliverable: at once */
    reset(); ds_send(now, BM, "x", 1); run(1800); ack(1u << 6 | 4u << 3); CHECK(n_rep == 1 && !rep_ok); run(10000); CHECK(nsent == 1);
    /* the channel never gets free */
    reset(); refuse = 1; ds_send(now, BM, "x", 1); run(119000); CHECK(!n_rep); run(2000); CHECK(n_rep == 1 && !rep_ok && !nsent);

    /* a text for us: link acknowledgement at once, 1.5 s later the TMS one (confirmed, 16 preambles), nothing else */
    reset(); n = bm_text("SMS was received by the System.", 126, o); give(o, n, -1);
    CHECK(n_text == 1 && !strcmp(text, "SMS was received by the System.") && text_src == BM);
    run(200); CHECK(nsent == 1 && rsp_of(0, h) && h[1] == 0x40 && h[9] == 1 << 3 && rd24(h + 2) == BM && sent[0].pre == RSP_NPRE);
    run(3500); CHECK(nsent == 2 && sent[1].n == 4 && sent[1].pre == 16);
    printf("TMS acknowledgement %u ms after the link's\n", sent[1].t - sent[0].t - (60 * 5 + 200)); CHECK(sent[1].t - sent[0].t >= 60 * 5 + 200 + 1500 && sent[1].t - sent[0].t <= 60 * 5 + 200 + 1600);
    { uint8_t d[64]; for (i = 0; i < 3; i++) { ds_t34_dec(sent[1].b[1 + i].b, a); memcpy(d + 16 * i, a + 2, 16); } CHECK(!memcmp(d + 28, "\x00\x04\xBF\x00\x9E\x60", 6) && d[20] == 0x0F && d[21] == 0xA7); }
    ds_bptc_dec(sent[1].b[0].b, h); ack(1u << 3 | (h[9] >> 4 & 7)); run(20000); CHECK(nsent == 2 && n_rep == 0);
    /* as BrandMeister sends it, with the resynchronize flag; and a repeat, without the first-try one */
    for (i = 0; i < 2; i++) {
        reset(); k = bm_text("flags", 5, o2); ds_bptc_dec(o2[0].b, h); h[9] |= 0x80; if (i) h[8] &= 0x7F; header(&o2[0], h);
        CHECK(!ds_busy()); give(o2, k, -1); CHECK(n_text == 1 && !strcmp(text, "flags") && ds_busy()); run(200); CHECK(nsent == 1 && rsp_of(0, h) && h[9] == 1 << 3);
    }
    reset(); ds_send(now, BM, "x", 1); run(1800); { uint8_t p[5] = { 0, 3, 0xBF, 0, tx[1].seq }; k = ds_confirmed(ME, BM, 0, 1, PORT_TMS, 1, p, 5, o2);
        ds_bptc_dec(o2[0].b, h); h[9] |= 0x80; header(&o2[0], h); give(o2, k, -1); } CHECK(n_rep == 1 && rep_ok); run(800); CHECK(!ds_busy());
    reset();
    /* the same packet again (our link acknowledgement got lost), and the same text with a new number: answered, not shown */
    give(o, 0, -1); reset(); give(o, n, -1); run(100); now += 500; give(o, n, -1); CHECK(n_text == 1); run(400);
    k = bm_text("SMS was received by the System.", 127, o2); run(20000); i = nsent; give(o2, k, -1); run(5000); CHECK(n_text == 1 && nsent == i + 2 + 0 * k);
    k = bm_text("another", 3, o2); run(20000); give(o2, k, -1); CHECK(n_text == 2 && !strcmp(text, "another"));
    /* each block lost once, the header, the last one: not acknowledged, asked for again; the repeat arrives */
    for (i = 0; i < n; i++) {
        reset(); give(o, n, i); run(600);
        if (i == 0) CHECK(nsent == 0); else { CHECK(nsent == 1 && rsp_of(0, h) && h[9] == (1 << 6 | 1 << 3)); }
        CHECK(n_text == 0); run(1000); give(o, n, -1); CHECK(n_text == 1); run(300); CHECK(rsp_of(nsent - 1, h) && h[9] == 1 << 3);
    }
    /* somebody else's packet on the other slot, then on the other band, in between: ours arrives */
    for (j = 0; j < 2; j++) {
        reset(); n = bm_text("between", 9, o); k = ds_confirmed(262111, 262112, 0, 1, 4001, 7, (const uint8_t *)"abcdefghijklmnopqrstuvwxyz0123456789", 36, o2);
        for (i = 0; i < n || i < k; i++) { if (i < n) { now += 30; ds_rx(now, ME, 2, 1, o[i].dt, o[i].b); } if (i < k) { now += 30; ds_rx(now, ME, j ? 6 : 1, !j, o2[i].dt, o2[i].b); } }
        CHECK(n_text == 1 && !strcmp(text, "between")); run(200); CHECK(nsent == 1 && rsp_of(0, h) && h[9] == 1 << 3);
    }
    /* on the band we do not transmit on: shown, never answered; nowhere to answer: forgotten */
    reset(); n = bm_text("other band", 9, o); for (i = 0; i < n; i++) { now += 60; ds_rx(now, ME, 6, 0, o[i].dt, o[i].b); } CHECK(n_text == 1); run(5000); CHECK(!nsent && !ds_busy());
    reset(); n = bm_text("no channel", 9, o); for (i = 0; i < n; i++) { now += 60; ds_rx(now, ME, 2, 1, o[i].dt, o[i].b); } rx.on = 0; now += 4000; ds_tick(now, 0); CHECK(!rsp.on);
    { uint32_t v; CHECK(ds_addr((const uint8_t *)"D12345678", &v) && v == 12345678u && !ds_addr((const uint8_t *)"D1234567", &v) && !ds_addr((const uint8_t *)"D99999999", &v)); }
    /* only for us, only from others */
    reset(); n = bm_text("x", 1, o); for (i = 0; i < n; i++) { now += 60; ds_rx(now, ME + 1, 2, 1, o[i].dt, o[i].b); } run(3000); CHECK(!nsent && !n_text);
    /* a position request (LRRP, UDP 4001): the packet is acknowledged, nothing is answered */
    reset(); { uint8_t p[] = { 5, 8, 0x22, 4, 0, 0, 0, 1, 0x51, 0x62 }; n = ds_confirmed(ME, BM, 0, 1, 4001, 9, p, sizeof p, o); give(o, n, -1); run(20000); CHECK(nsent == 1 && rsp_of(0, h) && !n_text); }
    /* ETSI text on UDP 5016 in an unconfirmed rate 1/2 packet, UTF-16BE with umlauts */
    reset(); { uint8_t p[] = { 0, 'G', 0, 'r', 0, 0xFC, 0, 0xDF, 0, 'e', 0x20, 0xAC }, q[12 * 12]; n = dd_udp(ME, 262111, 5016, 3, p, sizeof p, q, 12);
        for (i = 0; i < n; i++) { o[i].dt = i ? 7 : 6; ds_bptc_enc(q + 12 * i, o[i].b); } give(o, n, -1); run(3000); CHECK(n_text == 1 && !strcmp(text, "Gruesse?") && text_src == 262111 && !nsent); }
    /* defined short data, ISO 8859-1, response wanted */
    reset(); { uint8_t q[24] = "Hallo", e[12] = { 0x4D, 0xA2 }; int bits = 20 * 8 - 5 * 8; wr24(e + 2, ME); wr24(e + 5, 262111); e[8] = 3 << 2 | 1; e[9] = (uint8_t)bits;
        dd_put_crc(q, 20); header(o, e); for (i = 0; i < 2; i++) { o[1 + i].dt = 7; ds_bptc_enc(q + 12 * i, o[1 + i].b); } give(o, 3, -1); run(3000);
        CHECK(n_text == 1 && !strcmp(text, "Hallo") && nsent == 1 && rsp_of(0, h) && h[1] == 0xA0); }
    /* the captured TMS forms */
    reset(); { static const uint8_t ahoj[] = { 0x00, 0x0D, 0xE0, 0x01, 0x01, 0x95, 0x44, 0x61, 0x00, 0x68, 0x00, 0x6F, 0x00, 0x6A, 0x00 }; tms(now, 5, ahoj, sizeof ahoj);
        CHECK(n_text == 1 && !strcmp(text, "ahoj")); CHECK(tx[0].st == TX_DUE && !memcmp(tx[0].p, "\x00\x04\xBF\x00\x95\x40", 6)); }
    /* longest texts: ours fits; one of 140 characters comes in whole */
    reset(); { char l[200]; memset(l, 'a', 199); l[199] = 0; ds_send(now, BM, l, 199); run(100); CHECK(nsent == 1 && sent[0].n == 12 && sent[0].n <= DS_BURSTS); l[140] = 0; n = bm_text(l, 2, o); CHECK(n == 1 + 21); reset(); give(o, n, -1); CHECK(n_text == 1 && strlen(text) == 140); }
    /* more than the list gets: "..." at the end; just as long as it holds, or only spaces behind that: none; umlauts count twice */
    { char l[200], w[200]; memset(l, 'a', 199); l[160] = 0; reset(); n = bm_text(l, 2, o); CHECK(n); give(o, n, -1); CHECK(n_text == 1 && !strcmp(text, l));
      l[160] = l[161] = ' '; l[162] = 0; reset(); n = bm_text(l, 2, o); CHECK(n); give(o, n, -1); l[160] = 0; CHECK(n_text == 1 && !strcmp(text, l));
      l[160] = 'a'; l[161] = 0; strcpy(w, l); strcpy(w + DS_TEXT - 3, "..."); reset(); n = bm_text(l, 2, o); CHECK(n); give(o, n, -1); CHECK(n_text == 1 && !strcmp(text, w));
      memset(l, 0xE4, 100); l[100] = 0; reset(); n = bm_text(l, 2, o); give(o, n, -1); CHECK(n_text == 1 && strlen(text) == DS_TEXT && !strcmp(text + DS_TEXT - 5, "ea..."));
      /* the next one is short, or empty: nothing left over from the cut one */
      n = bm_text("short", 3, o); run(20000); give(o, n, -1); CHECK(n_text == 2 && !strcmp(text, "short"));
      reset(); n = bm_text(l, 2, o); give(o, n, -1); n = bm_text("", 3, o); run(20000); give(o, n, -1); CHECK(n_text == 1);
      /* two that differ only behind the cut: both shown; the same one again with a new number: a repeat */
      memset(l, 'a', 199); l[161] = 0; reset(); n = bm_text(l, 2, o); give(o, n, -1); run(20000); l[160] = 'b'; n = bm_text(l, 3, o); give(o, n, -1); CHECK(n_text == 2);
      run(20000); n = bm_text(l, 4, o); give(o, n, -1); CHECK(n_text == 2); }
    /* a text whose acknowledgements are still to come (its pop-up waits for them, pager_tx.c): the link's, then the TMS one; not
       for the answer to that one */
    reset(); n = bm_text("popup", 5, o); CHECK(!ds_answering()); give(o, n, -1); CHECK(n_text == 1 && text_ans && ds_answering()); run(1000); CHECK(nsent == 1 && ds_answering());
    for (i = 0; ds_answering() && i < 100; i++) run(100); printf("pop-up %d ms after the text\n", 1000 + i * 100); CHECK(nsent == 2 && tx[0].st == TX_WAIT && i < 40);
    reset(); ds_rx(now, ME, 2, 1, o[0].dt, o[0].b); CHECK(ds_answering());
    reset(); refuse = 1; ds_send(now, BM, "x", 1); run(1000); CHECK(ds_busy() && !ds_answering()); refuse = 0;     /* the channel is in use */
    /* none wanted (the other band, unconfirmed data): shown at once */
    reset(); for (i = 0; i < n; i++) { now += 60; ds_rx(now, ME, 6, 0, o[i].dt, o[i].b); } CHECK(n_text == 1 && !text_ans);
    /* noise and damaged bursts: no crash, no text */
    reset(); n = bm_text("hello", 1, o);
    for (i = 0; i < 300000; i++) { ds_burst_t z = o[rand() % n]; for (j = rand() % 40; j > 0; j--) { k = rand() % 196; z.b[k >> 3] ^= (uint8_t)(0x80 >> (k & 7)); }
        if (!(rand() % 4)) { uint8_t r[12]; for (j = 0; j < 12; j++) r[j] = (uint8_t)rand(); wr24(r + 2, ME); r[0] &= 0x7F; header(&z, r); }
        now += 60; ds_rx(now, ME, 2, 1, 6 + rand() % 3 == 6 ? z.dt : z.dt, z.b); if (nsent > 60) nsent = 0; if (busy_air > 0) { busy_air -= 60; if (busy_air <= 0) ds_air_done(now, 0); } ds_tick(now, ME); }
    printf("texts after noise: %d (the message itself may come through)\n", n_text); CHECK(!strcmp(text, "hello") || !n_text);
    printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
