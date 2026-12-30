/* Text messages over DMR, see dmr_sms.h. Formats: ETSI TS 102 361-1 (BPTC B.1.1, trellis B.2.4, confirmed data 8.2.2.2,
 * responses 8.2.2.3, defined short data 9.2.12, CRC-9 B.3.10) and -3 (IP bearer, text on UDP 5016); Motorola's TMS and what
 * BrandMeister expects (16 preambles, a confirmed TMS acknowledgement about 1.5 s after the link's) as measured by the
 * MIT-licensed RadioFoundry (docs/spec/dmr-data.md 5.1.1).
 *
 * Sending: one text at a time, a confirmed packet; the other side's link acknowledgement (or its TMS one) = delivered, else
 * again, DS_TRIES times in all. Receiving: a confirmed packet to our ID is acknowledged (whole or not at all: the sender then
 * repeats it), a TMS text also by a TMS acknowledgement. Only texts are looked at: requests for our position or for anything
 * else are acknowledged on the link and otherwise ignored. */
#include "dmr_sms.h"
#include "dmr_data.h"

#define PORT_TMS   4007u
#define PORT_ETSI  5016u
#define RSP_DUE    60u                          /* ms: link acknowledgement after the packet's last block */
#define RSP_OLD    3000u                        /* not on the air by then: the sender has given up on it */
#define TACK_GAP   1500u                        /* TMS acknowledgement after our link one */
#define ACK_WAIT   3000u                        /* the other side's link acknowledgement */
#define RETRY_GAP  500u
#define RX_GAP     400u                         /* no block for so long: the rest of the packet is lost */
#define DS_TRIES   4
#define TACK_TRIES 2
#define DS_LIMIT(i) ((i) ? DS_TRIES : TACK_TRIES)
#define DS_FAILS   2                            /* key-ups nobody answered (a walk has 6 wake-ups of its own) */
#define FAIL_GAP   3000u
#define NOAIR_MS   120000u                      /* the channel never got free, or PTT did not work */
#define RSP_NPRE   4
#define PKT_NPRE   16

/* SMSLOG=1 (never in a release): what became of our own packets and the answers to them, only while one is on its way; no IDs, no text */
enum { DL_SENT = 1, DL_AIR, DL_HDR_BAD, DL_HDR_OTHER, DL_ANSWER, DL_STRAY, DL_TIMEOUT, DL_END, DL_WAITING, DL_HELD };
#ifdef SMS_LOG
void ds_log(uint32_t now, int ev, uint32_t a);                             /* pager_tx.c */
static int log_on(void);
#define DS_LOG(ev, a) do { if (log_on()) ds_log(now, ev, (uint32_t)(a)); } while (0)
#else
#define DS_LOG(ev, a) ((void)0)
#endif

static uint32_t rd24(const uint8_t *p) { return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]; }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void wr24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 16); p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)v; }
static int gb(const uint8_t *p, int i) { return p[i >> 3] >> (7 - (i & 7)) & 1; }
static void sb(uint8_t *p, int i, int v) { if (v) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); }

/* ---- BPTC(196,96): bit 0 unused, 13 rows of 15; rows 0-8 Hamming(15,11), columns Hamming(13,9) ---- */
/* syndrome of a single error at each place of a row; a column's places are the last 13 of them */
static const uint8_t ham[15] = { 9, 11, 15, 7, 14, 5, 10, 13, 3, 6, 12, 1, 2, 4, 8 };
static int syn(const uint8_t *m, int step, const uint8_t *h, int n)
{
    int i, s = 0;
    for (i = 0; i < n; i++) if (m[i * step]) s ^= h[i];
    return s;
}
static int fix(uint8_t *m, int step, const uint8_t *h, int n)          /* 1 = was right */
{
    int i, s = syn(m, step, h, n);
    if (!s) return 1;
    for (i = 0; i < n; i++) if (h[i] == s) { m[i * step] ^= 1; break; }
    return 0;
}
static uint8_t bm[196];
/* the data bits' places: row 0 has 8 (3 reserved in front), rows 1-8 have 11 */
#define BPTC_DATA(r, c, k) for (r = 0, k = 0; r < 9; r++) for (c = r ? 0 : 3; c < 11; c++, k++)

void ds_bptc_enc(const uint8_t in[12], uint8_t out[25])
{
    int r, c, k, i, s;
    for (i = 0; i < 196; i++) bm[i] = 0;
    BPTC_DATA(r, c, k) bm[1 + r * 15 + c] = (uint8_t)gb(in, k);
    for (r = 0; r < 9; r++) for (s = syn(bm + 1 + r * 15, 1, ham, 11), i = 0; i < 4; i++) bm[1 + r * 15 + 11 + i] = (uint8_t)(s >> i & 1);
    for (c = 0; c < 15; c++) for (s = syn(bm + 1 + c, 15, ham + 2, 9), i = 0; i < 4; i++) bm[1 + c + (9 + i) * 15] = (uint8_t)(s >> i & 1);
    for (i = 0; i < 25; i++) out[i] = 0;
    for (i = 0; i < 196; i++) sb(out, i * 181 % 196, bm[i]);
}
int ds_bptc_dec(const uint8_t in[25], uint8_t out[12])
{
    int r, c, k, i, ok = 0;
    for (i = 0; i < 196; i++) bm[i] = (uint8_t)gb(in, i * 181 % 196);
    for (k = 0; k < 4 && !ok; k++) {
        ok = 1;
        for (c = 0; c < 15; c++) ok &= fix(bm + 1 + c, 15, ham + 2, 13);
        for (r = 0; r < 9; r++) ok &= fix(bm + 1 + r * 15, 1, ham, 15);
    }
    for (i = 0; i < 12; i++) out[i] = 0;
    BPTC_DATA(r, c, k) sb(out, k, bm[1 + r * 15 + c]);
    return ok;
}

/* ---- rate 3/4 trellis: 48 tribits and a 0 -> 49 points of two dibits, interleaved ---- */
static const uint8_t t34_next[8][8] = {
    { 0, 8, 4, 12, 2, 10, 6, 14 }, { 4, 12, 2, 10, 6, 14, 0, 8 }, { 1, 9, 5, 13, 3, 11, 7, 15 }, { 5, 13, 3, 11, 7, 15, 1, 9 },
    { 3, 11, 7, 15, 1, 9, 5, 13 }, { 7, 15, 1, 9, 5, 13, 3, 11 }, { 2, 10, 6, 14, 0, 8, 4, 12 }, { 6, 14, 0, 8, 4, 12, 2, 10 } };
static const uint8_t t34_bits[16] = { 0x2, 0xA, 0x7, 0xF, 0xE, 0x6, 0xB, 0x3, 0xD, 0x5, 0x8, 0x0, 0x1, 0x9, 0x4, 0xC };
/* the point whose first / second dibit goes out as dibit j (0..97): four runs of every fourth point */
static int t34_il(int j) { int g = j < 26 ? 0 : (j - 26) / 24 + 1, k = g ? (j - 26) % 24 : j; return 2 * (g + 4 * (k / 2)) + (k & 1); }

void ds_t34_enc(const uint8_t in[18], uint8_t out[25])
{
    uint8_t raw[98];
    int t, j, s = 0, x;
    for (t = 0; t < 49; t++) {
        x = t < 48 ? gb(in, 3 * t) << 2 | gb(in, 3 * t + 1) << 1 | gb(in, 3 * t + 2) : 0;
        j = t34_bits[t34_next[s][x]];
        raw[2 * t] = (uint8_t)(j >> 2); raw[2 * t + 1] = (uint8_t)(j & 3);
        s = x;
    }
    for (j = 0; j < 25; j++) out[j] = 0;
    for (j = 0; j < 98; j++) { x = raw[t34_il(j)]; sb(out, 2 * j, x >> 1); sb(out, 2 * j + 1, x & 1); }
}
int ds_t34_dec(const uint8_t in[25], uint8_t out[18])
{
    static uint8_t from[49][8];
    static const uint8_t ones[16] = { 0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4 };
    uint8_t raw[98];
    int m[8], n[8], t, j, s, x, rx, d, tot;
    for (j = 0; j < 98; j++) raw[t34_il(j)] = (uint8_t)(gb(in, 2 * j) << 1 | gb(in, 2 * j + 1));
    for (s = 0; s < 8; s++) m[s] = s ? 1000 : 0;
    for (t = 0; t < 49; t++) {
        rx = raw[2 * t] << 2 | raw[2 * t + 1];
        for (x = 0; x < 8; x++) {
            n[x] = 10000;
            for (s = 0; s < 8; s++) {
                d = m[s] + ones[t34_bits[t34_next[s][x]] ^ rx];
                if (d < n[x]) { n[x] = d; from[t][x] = (uint8_t)s; }
            }
        }
        for (x = 0; x < 8; x++) m[x] = n[x];
    }
    tot = m[0];
    for (j = 0; j < 18; j++) out[j] = 0;
    for (x = 0, t = 48; t > 0; t--) {
        x = from[t][x];                         /* the tribit of step t - 1 */
        sb(out, 3 * t - 3, x >> 2 & 1); sb(out, 3 * t - 2, x >> 1 & 1); sb(out, 3 * t - 1, x & 1);
    }
    return tot;
}

uint32_t ds_crc9(const uint8_t *d, int n, uint32_t serial)              /* without the rate's mask */
{
    uint32_t c = 0;
    int i, b;
    for (i = 0; i < 8 * n + 7; i++) {
        b = i < 8 * n ? gb(d, i) : (int)(serial >> (6 - (i - 8 * n)) & 1u);
        c = (c << 1 & 0x1FFu) ^ (((c >> 8 & 1u) ^ (uint32_t)b) ? 0x59u : 0);
    }
    return c ^ 0x1FFu;
}
#define MASK34 0x1FFu
#define MASK12 0x0F0u

/* ---- packets ---- */
static void header(ds_burst_t *o, uint8_t *h)
{
    uint32_t c = dd_crc_header(h);
    h[10] = (uint8_t)(c >> 8); h[11] = (uint8_t)c;
    o->dt = 6;
    ds_bptc_enc(h, o->b);
}
static int confirmed(int half, uint32_t dst, uint32_t src, uint32_t ns, int first, uint32_t port, uint32_t ip_id, const uint8_t *p, int n, ds_burst_t *o)
{
    static uint8_t q[(DS_BURSTS - 1) * 16];
    uint8_t h[12], k[18];
    int per = half ? 10 : 16, len = 28 + n, blocks = (len + 4 + per - 1) / per, body = blocks * per - 4, i, j;
    uint32_t c;
    if (blocks + 1 > DS_BURSTS) return 0;
    dd_datagram(dst, src, port, ip_id, p, n, q);
    for (i = len; i < body; i++) q[i] = 0;
    dd_put_crc(q, body);
    h[0] = 0x43;                                /* to a radio, response wanted, confirmed */
    h[1] = (uint8_t)(0x40 | (body - len));      /* IP; at most 15 bytes of padding */
    wr24(h + 2, dst); wr24(h + 5, src);
    h[8] = (uint8_t)((first ? 0x80 : 0) | blocks);
    h[9] = (uint8_t)((ns & 7u) << 4 | 8u);      /* the only fragment */
    header(o, h);
    for (i = 0; i < blocks; i++) {
        c = ds_crc9(q + per * i, per, (uint32_t)i) ^ (half ? MASK12 : MASK34);
        k[0] = (uint8_t)(i << 1 | (int)(c >> 8)); k[1] = (uint8_t)c;
        for (j = 0; j < per; j++) k[2 + j] = q[per * i + j];
        o[1 + i].dt = half ? 7 : 8;
        if (half) ds_bptc_enc(k, o[1 + i].b); else ds_t34_enc(k, o[1 + i].b);
    }
    return 1 + blocks;
}
int ds_confirmed(uint32_t dst, uint32_t src, uint32_t ns, int first, uint32_t port, uint32_t ip_id, const uint8_t *p, int n, ds_burst_t *o)
{
    return confirmed(0, dst, src, ns, first, port, ip_id, p, n, o);
}

/* ---- the text service ---- */
#define RX_MAX 720                              /* 45 blocks of 16 */
static struct {
    uint8_t on, ch, ans, conf, rate, total, got, pad, sap, ns, sdd, full;
    uint32_t src, t;
    uint8_t have[8], d[RX_MAX];
} rx;                                           /* the packet being received */
static struct { uint8_t on, sap, code; uint32_t dst, t; } rsp;            /* our link response */
enum { TX_FREE, TX_DUE, TX_AIR, TX_WAIT };
static struct {
    uint8_t st, tries, fails, ns, seq, used;     /* used: the packet numbers it went out with, a bit each */
    uint8_t n, p[6 + 2 * 0x43];
    uint32_t dst, t, due, t0, ip_id;
} tx[2];                                        /* [0] TMS acknowledgement, [1] our text */
#ifdef SMS_LOG
static int log_on(void) { return tx[0].st || tx[1].st; }
static uint32_t log_t;
#endif
static int air;                                 /* on the air: 0 nothing, 1 the response, 2 + i: tx[i] */
static int tack_wait;                           /* tx[0] is due after our link response */
static uint32_t ns_next, ip_id, tms_seq;
static struct { uint32_t src, crc, t; uint8_t on; } last_pkt;             /* acknowledged last: a repeat is not delivered again */
static struct { uint32_t src, h, t; uint8_t on; } last_txt;               /* same text again with a new number: also a repeat */

int ds_addr(const uint8_t *a, uint32_t *id)
{
    uint32_t v = 0;
    int i, k;
    if (a[0] != 'D') return 0;
    k = a[1] == 'M' ? 2 : 1;                    /* D and 8 digits: the longest IDs fill the field */
    for (i = k; i < 9 && a[i] >= '0' && a[i] <= '9'; i++) v = v * 10u + (uint32_t)(a[i] - '0');
    if (i == k || !v || (k == 1 && (i != 9 || v > 0xFFFFFFu))) return 0;
    for (; i < 9; i++) if (a[i] && a[i] != ' ') return 0;
    *id = v;
    return 1;
}

#ifdef SMS_LOG
static uint32_t end_now;
#define LOG_END() do { uint32_t now = end_now; DS_LOG(DL_END, ok | i << 8); } while (0)
#else
#define LOG_END() ((void)0)
#endif
static void tx_end(int i, int ok) { LOG_END(); tx[i].st = TX_FREE; if (i) ds_report(tx[i].dst, ok); }
static void tx_put(int i, uint32_t now, uint32_t dst, uint32_t due)     /* tx[i].p, .n filled */
{
    if (!ns_next && !ip_id) { ns_next = now >> 6 & 7u; ip_id = now & 0xFFFFu; }   /* not the same numbers after each start */
    tx[i].dst = dst; tx[i].ns = (uint8_t)(ns_next++ & 7u); tx[i].ip_id = ++ip_id;
    tx[i].tries = 0; tx[i].fails = 0; tx[i].used = 0; tx[i].t0 = now; tx[i].due = due; tx[i].st = TX_DUE;
}
/* another try. Not as a repeat (F clear, the same number): BrandMeister left every one of those unanswered (2026-12-26), and the
   same bits hit the same weak spot again: a hotspot with 0.5 % bit errors spoiled the same block four times out of four. So a new packet, the
   TMS number in it stays; and every second one at rate 1/2, whose blocks a hotspot repairs far better than those of rate 3/4
   (which come first because a MOTOTRBO radio takes confirmed data only like that) */
static void tx_again(int i) { tx[i].ns = (uint8_t)(ns_next++ & 7u); tx[i].ip_id = ++ip_id; }
int ds_send(uint32_t now, uint32_t dst, const char *text, int n)
{
    uint8_t *p = tx[1].p;
    int i;
    if (tx[1].st) return 1;
    if (n > 0x43) n = 0x43;
    for (i = 0; i < n && text[i]; i++) { p[6 + 2 * i] = (uint8_t)text[i]; p[7 + 2 * i] = 0; }   /* UTF-16LE */
    if (!tms_seq) tms_seq = now >> 4;
    tx[1].seq = (uint8_t)(++tms_seq & 0x1Fu);
    p[0] = 0; p[1] = (uint8_t)(4 + 2 * i);
    p[2] = 0xE0; p[3] = 0;                      /* text, acknowledgement wanted; no address */
    p[4] = (uint8_t)(0x80 | tx[1].seq); p[5] = 4;
    tx[1].n = (uint8_t)(6 + 2 * i);
    tx_put(1, now, dst, now);
    return 0;
}

static void tack(uint32_t now, uint32_t dst, uint32_t seq, int after_rsp)
{
    uint8_t *p = tx[0].p;
    if (!rx.ans || air == 2) return;                       /* the last one is going out: the sender asks again */
    p[0] = 0; p[1] = 3; p[2] = 0xBF; p[3] = 0; p[4] = (uint8_t)(seq & 0x1Fu);
    if (seq > 0x1Fu) { p[1] = 4; p[4] |= 0x80; p[5] = (uint8_t)(seq & 0x60u); }
    tx[0].n = (uint8_t)(2 + p[1]);
    tx_put(0, now, dst, now + TACK_GAP);
    tack_wait = after_rsp;
}

/* a text's characters -> what the message list can show. What no longer fits only leaves a mark and its hash: deliver() */
static struct { uint32_t h; uint8_t cut; } over;
static int put_c(char *o, int n, char c)
{
    if (n < DS_TEXT) { o[n] = c; return n + 1; }
    over.h = (over.h ^ (uint8_t)c) * 16777619u;
    if (c != ' ') over.cut = 1;
    return n;
}
static int put_uni(char *o, int n, uint32_t c)
{
    static const struct { uint16_t c; char a, b; } de[] = { { 0xE4, 'a', 'e' }, { 0xF6, 'o', 'e' }, { 0xFC, 'u', 'e' }, { 0xC4, 'A', 'e' },
        { 0xD6, 'O', 'e' }, { 0xDC, 'U', 'e' }, { 0xDF, 's', 's' }, { 0x2018, '\'', 0 }, { 0x2019, '\'', 0 }, { 0x201C, '"', 0 },
        { 0x201D, '"', 0 }, { 0x201E, '"', 0 }, { 0x2013, '-', 0 }, { 0x2014, '-', 0 }, { 0xA0, ' ', 0 } };
    unsigned i;
    if (c == '\r' || c == '\n' || c == '\t') { if (!n || o[n - 1] == ' ') return n; c = ' '; }
    if (c < 0x20 || c == 0x7F || c == 0xFEFF || (c >= 0xDC00 && c < 0xE000)) return n;     /* second half of a pair: one '?' */
    for (i = 0; i < sizeof de / sizeof de[0]; i++) if (de[i].c == c) {
        n = put_c(o, n, de[i].a);
        return de[i].b ? put_c(o, n, de[i].b) : n;
    }
    return put_c(o, n, c < 0x7F ? (char)c : '?');
}
static void deliver(uint32_t now, uint32_t src, char *t, int n)         /* t: DS_TEXT characters */
{
    uint32_t h = 2166136261u, rest = over.h;
    int i, cut = over.cut;
    over.h = 0; over.cut = 0;                   /* for the next text */
    while (n && t[n - 1] == ' ') n--;
    if (!n && !cut) return;
    for (i = 0; i < n; i++) h = (h ^ (uint8_t)t[i]) * 16777619u;
    if (cut) {                                  /* the hash is of all of it: texts that differ only behind the cut are two */
        h = (h ^ rest) * 16777619u;
        if (n > DS_TEXT - 3) n = DS_TEXT - 3;
        for (i = 0; i < 3; i++) t[n++] = '.';
    }
    i = last_txt.on && last_txt.src == src && last_txt.h == h && now - last_txt.t < 60000u;
    last_txt.on = 1; last_txt.src = src; last_txt.h = h; last_txt.t = now;
    if (!i) ds_text(src, t, n);
}
static void utf16(uint32_t now, uint32_t src, const uint8_t *p, int n, int le)
{
    static char t[DS_TEXT];
    int i, k = 0;
    if (n >= 2 && rd16(p) == 0xFEFFu) le = 0; else if (n >= 2 && rd16(p) == 0xFFFEu) { le = 1; p += 2; n -= 2; }
    for (i = 0; i + 1 < n; i += 2) {
        uint32_t c = le ? (uint32_t)p[i + 1] << 8 | p[i] : rd16(p + i);
        if (!c) break;
        k = put_uni(t, k, c);
    }
    deliver(now, src, t, k);
}
static void tms(uint32_t now, uint32_t src, const uint8_t *p, int n)
{
    int end, i;
    uint32_t seq = 0;
    if (n < 4) return;
    end = (int)rd16(p) + 2; i = 4 + p[3];
    if (end > n) end = n;
    if ((p[2] & 0x80) && i < end) {
        seq = p[i] & 0x1Fu;
        if ((p[i] & 0x80) && i + 1 < end) seq |= p[i + 1] & 0x60u;
    }
    if ((p[2] & 0x1F) == 0x1F) {                /* the acknowledgement of our text */
        if (tx[1].st && tx[1].st != TX_AIR && tx[1].dst == src && tx[1].tries && seq == tx[1].seq) tx_end(1, 1);
        return;
    }
    if (p[2] & 0x1F) return;                    /* not a plain text */
    if (p[2] & 0x80) while (i < end && (p[i++] & 0x80)) ;           /* number and coding, each with an extension bit */
    if (p[2] & 0x40) tack(now, src, seq, rsp.on);
    utf16(now, src, p + i, end - i, 1);
}
static void datagram(uint32_t now, uint32_t src, const uint8_t *p, int n)
{
    uint32_t port;
    int off, len;
    if (rx.sap == 4) {                          /* IPv4 / UDP */
        if (n < 28 || (p[0] >> 4) != 4 || p[9] != 17) return;
        off = 4 * (p[0] & 15); len = (int)rd16(p + 2);
        if (off < 20 || len > n || len < off + 8) return;
        port = rd16(p + off + 2);
        p += off + 8; n = len - off - 8;
    } else {                                    /* compressed header: IPv4 ID, address IDs, port IDs or ports */
        uint32_t s, d;
        if (n < 5) return;
        s = p[3] & 0x7Fu; d = p[4] & 0x7Fu;
        off = 5 + (s ? 0 : 2) + (d ? 0 : 2);
        if (n < off) return;
        port = d == 1 ? PORT_ETSI : d == 98 ? PORT_TMS : d ? 0 : rd16(p + off - 2);
        p += off; n -= off;
    }
    if (port == PORT_TMS) tms(now, src, p, n);
    else if (port == PORT_ETSI) utf16(now, src, p, n, 0);
}
static void short_data(uint32_t now, uint32_t src, const uint8_t *p, int bits)     /* ETSI defined short data */
{
    static char t[DS_TEXT];
    int i, k = 0, f = rx.sdd;
    if (f >= 0x13 && f <= 0x15) { utf16(now, src, p, bits / 8, f == 0x15); return; }
    if (f < 2 || f > 0x12) return;              /* binary, BCD */
    if (f == 2) for (i = 0; i + 7 <= bits; i += 7) {
        uint32_t c = 0; int b;
        for (b = 0; b < 7; b++) c = c << 1 | (uint32_t)gb(p, i + b);
        if (c) k = put_uni(t, k, c);
    } else for (i = 0; i < bits / 8; i++) {     /* ISO 8859, UTF-8 */
        uint32_t c = p[i];
        if (f == 0x12 && c >= 0xC0) {
            int m = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            c &= 0x3Fu >> m;
            while (m-- && i + 1 < bits / 8) c = c << 6 | (p[++i] & 0x3Fu);
        }
        if (c) k = put_uni(t, k, c);
    }
    deliver(now, src, t, k);
}

static void respond(uint32_t now, uint32_t dst, int code) { if (!rx.ans) return; rsp.on = 1; rsp.sap = rx.sap; rsp.code = (uint8_t)code; rsp.dst = dst; rsp.t = now; }
static void rx_end(uint32_t now)
{
    int per = rx.conf ? (rx.rate == 8 ? 16 : 10) : rx.rate == 8 ? 18 : 12, body = rx.total * per - 4, i, ok, again;
    uint32_t c;
    rx.on = 0;
    for (ok = 1, i = 0; i < rx.total; i++) ok &= rx.have[i >> 3] >> (i & 7) & 1;
    ok &= rx.rate != 0 && body + 4 <= RX_MAX;
    c = ok ? rd24(rx.d + body + 1) : 0;         /* only as a mark for repeats */
    if (ok) { uint32_t v = dd_crc_packet(rx.d, body); for (i = 0; i < 4; i++) ok &= rx.d[body + i] == (uint8_t)(v >> (8 * i)); }
    if (!ok) { if (rx.conf) respond(now, rx.src, 1 << 6 | 1 << 3); return; }     /* not received: the whole packet again */
    again = last_pkt.on && last_pkt.src == rx.src && last_pkt.crc == c && now - last_pkt.t < 20000u;
    last_pkt.on = 1; last_pkt.src = rx.src; last_pkt.crc = c; last_pkt.t = now;
    if (rx.conf) respond(now, rx.src, 1 << 3 | rx.ns);
    if (again && rx.conf) return;               /* our acknowledgement got lost */
    if (rx.sap == 10) { if (rx.full) respond(now, rx.src, 1 << 3); short_data(now, rx.src, rx.d, 8 * body - rx.pad); }
    else if (rx.sap == 4 || rx.sap == 3) datagram(now, rx.src, rx.d, body - rx.pad);
}
/* the other side's answer to a packet of ours */
static void response(uint32_t now, uint32_t src, int code)
{
    int i, cl = code >> 3;                      /* class (2 bits), type (3 bits); then the status */
    DS_LOG(DL_ANSWER, code | tx[0].st << 8 | tx[1].st << 12);
    for (i = 0; i < 2; i++) {
        if (!tx[i].st || tx[i].st == TX_AIR || !tx[i].tries || tx[i].dst != src) continue;
        if (cl == 1) { if (tx[i].used >> (code & 7) & 1) { tx_end(i, 1); return; } }
        else if (tx[i].st == TX_WAIT) {
            if (cl == (1 << 3 | 4) || cl == (1 << 3 | 6)) { tx_end(i, 0); return; }        /* undeliverable, not allowed */
            if (tx[i].tries >= DS_LIMIT(i)) { tx_end(i, 0); return; }
            tx_again(i);
            if (cl == (1 << 3 | 5)) { tx[i].ns = (uint8_t)((code + 1) & 7); ns_next = tx[i].ns + 1u; tx[1 - i].used &= (uint8_t)~(1u << tx[i].ns); }     /* it expects another number (after our restart) */
            tx[i].st = TX_DUE; tx[i].due = now + RETRY_GAP;                                  /* parts or all of it missing: all again */
            return;
        }
    }
    DS_LOG(DL_STRAY, code);
}
/* packets of the other band or slot come in between ours: only what is on ours (slot 0 = not known) belongs to it */
static int same_ch(int ch) { return ((rx.ch ^ ch) & 4) == 0 && (!(rx.ch & 3) || !(ch & 3) || ((rx.ch ^ ch) & 3) == 0); }
void ds_rx(uint32_t now, uint32_t me, int ch, int ans, int dt, const uint8_t b[25])
{
    uint8_t h[18];
    int i, k, per;
#ifdef SMS_LOG
    end_now = now;
#endif
    if (!me) return;
    if (dt == 6) {
        uint32_t dst, src;
        if (rx.on && (same_ch(ch) || now - rx.t > RX_GAP)) rx_end(now);     /* a new header: the last packet lost its end */
        ds_bptc_dec(b, h);
        if (rd16(h + 10) != dd_crc_header(h)) { DS_LOG(DL_HDR_BAD, ch); return; }
        dst = rd24(h + 2); src = rd24(h + 5);
        if ((h[0] & 0x80) || dst != me || !src || src == me) { DS_LOG(DL_HDR_OTHER, h[0]); return; }
        k = h[0] & 15;
        if (k == 1) { response(now, src, h[9]); return; }
        if ((k != 2 && k != 3 && k != 13) || rx.on) return;
        rx.ch = (uint8_t)ch; rx.ans = (uint8_t)ans;
        for (i = 0; i < 8; i++) rx.have[i] = 0;
        rx.src = src; rx.t = now; rx.got = 0; rx.rate = 0;
        rx.conf = k == 3; rx.sap = h[1] >> 4; rx.full = 0;
        if (k == 13) {
            rx.total = (uint8_t)((h[0] & 0x30) | (h[1] & 15)); rx.pad = h[9]; rx.sdd = h[8] >> 2; rx.full = h[0] >> 6 & 1;
        } else {
            rx.total = h[8] & 0x7F; rx.pad = (uint8_t)((h[0] & 0x10) | (h[1] & 15)); rx.ns = h[9] >> 4 & 7;
            /* h[9] bit 7 (resynchronize N(S)) is set in all of BrandMeister's packets, h[8] bit 7 (first try) not in repeats: neither
               matters, a packet counts when all its blocks are there */
        }
        rx.on = rx.total >= 1 && rx.total <= 64;
        return;
    }
    if (!rx.on || (dt != 7 && dt != 8)) return;
    if (now - rx.t > RX_GAP) { rx_end(now); return; }
    if (!same_ch(ch)) return;
    rx.t = now;
    if (!rx.rate) rx.rate = (uint8_t)dt;
    if (dt != rx.rate) return;
    per = dt == 8 ? 18 : 12;
    if (rx.total * (rx.conf ? per - 2 : per) > RX_MAX) { rx.on = 0; return; }
    k = rx.got++;
    if (dt == 8) ds_t34_dec(b, h); else ds_bptc_dec(b, h);
    i = 0;
    if (rx.conf) {
        uint32_t c = ds_crc9(h + 2, per - 2, h[0] >> 1) ^ (dt == 8 ? MASK34 : MASK12);
        i = 2;
        if (c == ((uint32_t)(h[0] & 1) << 8 | h[1]) && (h[0] >> 1) < rx.total) {
            k = h[0] >> 1;                      /* its place, whatever got lost before it */
            rx.have[k >> 3] |= (uint8_t)(1 << (k & 7));
        } else k = -1;
    } else if (k < rx.total) rx.have[k >> 3] |= (uint8_t)(1 << (k & 7));
    if (k >= 0) { uint8_t *d = rx.d + k * (per - i); int j; for (j = 0; j < per - i; j++) d[j] = h[i + j]; }
    if (rx.got >= rx.total || k == rx.total - 1) rx_end(now);
}

int ds_answering(void) { return rx.on || rsp.on || air || tx[0].st == TX_DUE; }
int ds_busy(void) { return rx.on || rsp.on || air || tx[0].st || tx[1].st; }
void ds_air_done(uint32_t now, int res)
{
    int a = air;
    air = 0;
#ifdef SMS_LOG
    end_now = now;
#endif
    DS_LOG(DL_AIR, res | a << 8);
    if (a == 1) {
        rsp.on = 0;
        if (tack_wait && tx[0].st == TX_DUE) tx[0].due = now + TACK_GAP;
        tack_wait = 0;
    } else if (a >= 2 && tx[a - 2].st == TX_AIR) {
        if (res == DS_LATER) { tx[a - 2].st = TX_DUE; tx[a - 2].due = now + RETRY_GAP; }     /* was not on the air */
        else if (res) {
            if (++tx[a - 2].fails >= DS_FAILS) tx_end(a - 2, 0);
            else { tx[a - 2].st = TX_DUE; tx[a - 2].due = now + FAIL_GAP; }
        }
        else { tx[a - 2].st = TX_WAIT; tx[a - 2].t = now; tx[a - 2].tries++; }
    }
}
void ds_tick(uint32_t now, uint32_t me)
{
    static ds_burst_t o[DS_BURSTS];
    int i, n;
#ifdef SMS_LOG
    end_now = now;
#endif
    if (rx.on && now - rx.t > RX_GAP) rx_end(now);
    for (i = 0; i < 2; i++) {
#ifdef SMS_LOG
        if (tx[i].st == TX_WAIT && now - log_t >= 500u) { log_t = now; DS_LOG(DL_WAITING, now - tx[i].t); }
#endif
        if (tx[i].st == TX_WAIT && now - tx[i].t >= ACK_WAIT) {
            DS_LOG(DL_TIMEOUT, tx[i].tries | i << 8);
            if (tx[i].tries >= DS_LIMIT(i)) tx_end(i, 0);
            else { tx_again(i); tx[i].st = TX_DUE; tx[i].due = now; }
        }
        if (tx[i].st == TX_DUE && now - tx[i].t0 >= NOAIR_MS) tx_end(i, 0);
    }
    if (rsp.on && !air && now - rsp.t > RSP_OLD) { rsp.on = 0; tack_wait = 0; }
    if (air || rx.on || !me) return;
    if (rsp.on) {
        uint8_t h[12];
        if (now - rsp.t < RSP_DUE) return;
        h[0] = 1; h[1] = (uint8_t)(rsp.sap << 4); wr24(h + 2, rsp.dst); wr24(h + 5, me); h[8] = 0; h[9] = rsp.code;
        header(o, h);
        air = 1;                                /* before the call: it may be over at once */
        if (!ds_air(o, 1, RSP_NPRE, rsp.dst)) air = 0;
        return;
    }
    if (tx[0].st == TX_WAIT || tx[1].st == TX_WAIT) return;             /* one packet at a time */
    for (i = 0; i < 2; i++) {
        if (tx[i].st != TX_DUE || (int32_t)(now - tx[i].due) < 0) continue;
        tx[i].used |= (uint8_t)(1u << tx[i].ns);
        n = confirmed(tx[i].tries & 1, tx[i].dst, me, tx[i].ns, 1, PORT_TMS, tx[i].ip_id, tx[i].p, tx[i].n, o);
        air = 2 + i; tx[i].st = TX_AIR;
        if (!ds_air(o, n, PKT_NPRE, tx[i].dst)) {
            air = 0; tx[i].st = TX_DUE;
#ifdef SMS_LOG
            if (now - log_t >= 2000u) { log_t = now; DS_LOG(DL_HELD, tx[i].tries | i << 8); }
#endif
        } else DS_LOG(DL_SENT, tx[i].tries | i << 8 | n << 16);
        return;
    }
}
