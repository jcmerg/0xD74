/*
 * M17 frame-layer coding, see m17.h.
 */
#include "m17.h"
#include "golay24.h"

#ifdef __TMS320C6X__
#define M17_COLD __attribute__((section(".ddrtext"), noinline))
#define M17_DATA __attribute__((section(".ddrbss")))
#else
#define M17_COLD
#define M17_DATA
#endif

static const uint8_t rand_seq[46] = {
    0xD6, 0xB5, 0xE2, 0x30, 0x82, 0xFF, 0x84, 0x62, 0xBA, 0x4E, 0x96, 0x90, 0xD8, 0x98, 0xDD, 0x5D, 0x0C, 0xC8, 0x52, 0x43,
    0x91, 0x1D, 0xF8, 0x6E, 0x68, 0x2F, 0x35, 0xDA, 0x14, 0xEA, 0xCD, 0x76, 0x19, 0x8D, 0xD5, 0x80, 0xD1, 0x33, 0x87, 0x13,
    0x57, 0x18, 0x2D, 0x29, 0x78, 0xC3 };
static const uint8_t p1[61] = {
    1,1,0,1,1,1,0,1,1,1,0,1,1,1,0,1,1, 1,0,1,1,1,0,1,1,1,0,1,1,1,0,1,1, 1,0,1,1,1,0,1,1,1,0,1,1,1,0,1,1,
    1,0,1,1,1,0,1,1,1,0,1,1 };
static const uint16_t golay_enc[12] = { 0x8eb, 0x93e, 0xa97, 0xdc6, 0x367, 0x6cd, 0xd99, 0x3da, 0x7b4, 0xf68, 0x63b, 0xc75 };
static const char cmap[41] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";

int m17_rand_bit(int i) { return (rand_seq[i >> 3] >> (7 - (i & 7))) & 1; }
int m17_p1(int i) { return p1[i % 61]; }

uint16_t m17_crc(const uint8_t *p, int n)
{
    uint32_t crc = 0xFFFF;
    int i, j;
    for (i = 0; i < n; i++) {
        crc ^= (uint32_t)p[i] << 8;
        for (j = 0; j < 8; j++) { crc <<= 1; if (crc & 0x10000u) crc = (crc ^ 0x5935u) & 0xFFFFu; }
    }
    return (uint16_t)crc;
}
void m17_lsf_set_crc(m17_lsf_t *l)
{
    uint16_t c = m17_crc((const uint8_t *)l, 28);
    l->crc[0] = (uint8_t)(c >> 8); l->crc[1] = (uint8_t)c;
}
int m17_lsf_crc_ok(const m17_lsf_t *l)
{
    uint16_t c = m17_crc((const uint8_t *)l, 28);
    return l->crc[0] == (uint8_t)(c >> 8) && l->crc[1] == (uint8_t)c;
}

/* ---------------- Golay(24,12) ---------------- */
/* kept out of line (noinline) */
__attribute__((noinline)) static uint16_t gol_check(uint16_t d)
{
    uint16_t c = 0;
    int i;
    for (i = 0; i < 12; i++) if (d & (1u << i)) c ^= golay_enc[i];
    return c;
}
uint32_t m17_golay24_encode(uint16_t d) { d &= 0xFFF; return ((uint32_t)d << 12) | gol_check(d); }

int m17_golay24_decode(uint32_t cw, uint16_t *d)   /* same code as YSF / DMR: shared table (golay24.c) */
{
    return golay24_strict(cw & 0xFFFFFFu, d);
}

/* ---------------- LICH ---------------- */
void m17_lich_chunk(const m17_lsf_t *l, int cnt, uint8_t o[6])
{
    const uint8_t *b = (const uint8_t *)l;          /* dst src type meta crc = 30 bytes, chunks of 5 */
    int i;
    for (i = 0; i < 5; i++) o[i] = b[cnt * 5 + i];
    o[5] = (uint8_t)(cnt << 5);
}
void m17_lich_encode(const uint8_t in[6], uint8_t bits[96])
{
    uint32_t d[4];
    int k, i;
    d[0] = (uint16_t)((in[0] << 4) | (in[1] >> 4));
    d[1] = (uint16_t)(((in[1] & 0x0F) << 8) | in[2]);
    d[2] = (uint16_t)((in[3] << 4) | (in[4] >> 4));
    d[3] = (uint16_t)(((in[4] & 0x0F) << 8) | in[5]);
    for (k = 0; k < 4; k++) {
        uint32_t cw = m17_golay24_encode((uint16_t)d[k]);
        for (i = 0; i < 24; i++) bits[k * 24 + i] = (uint8_t)((cw >> (23 - i)) & 1);
    }
}
int m17_lich_decode(const uint8_t bits[96], uint8_t o[6], int *errs)
{
    uint16_t d[4];
    int k, i, e, tot = 0;
    for (k = 0; k < 4; k++) {
        uint32_t cw = 0;
        for (i = 0; i < 24; i++) cw = (cw << 1) | (bits[k * 24 + i] & 1);
        e = m17_golay24_decode(cw, &d[k]);
        if (e < 0) return -1;
        tot += e;
    }
    o[0] = (uint8_t)(d[0] >> 4); o[1] = (uint8_t)(((d[0] & 0xF) << 4) | (d[1] >> 8)); o[2] = (uint8_t)d[1];
    o[3] = (uint8_t)(d[2] >> 4); o[4] = (uint8_t)(((d[2] & 0xF) << 4) | (d[3] >> 8)); o[5] = (uint8_t)d[3];
    if (errs) *errs = tot;
    return (o[5] >> 5) <= 5 ? (o[5] >> 5) : -1;
}

/* ---------------- callsigns ----------------
 * base-40 on the 6-byte big-endian value with byte-wise long division / multiply-add: no 64-bit arithmetic
 * (the C674x compiler mis-schedules some 64-bit operations). 40^9 = 0xEE6B28000000. */
static const uint8_t b40_9[6] = { 0xEE, 0x6B, 0x28, 0x00, 0x00, 0x00 };          /* 40^9 */
static const uint8_t b40_98[6] = { 0xF4, 0x61, 0x09, 0x00, 0x00, 0x00 };         /* 40^9 + 40^8 */
static int cmp6(const uint8_t *a, const uint8_t *b)
{
    int i;
    for (i = 0; i < 6; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}
static void sub6(uint8_t *a, const uint8_t *b)                                    /* a -= b (a >= b) */
{
    int i, br = 0;
    for (i = 5; i >= 0; i--) { int v = a[i] - b[i] - br; br = v < 0; a[i] = (uint8_t)(v + (br ? 256 : 0)); }
}
static void add6(uint8_t *a, const uint8_t *b)
{
    int i, c = 0;
    for (i = 5; i >= 0; i--) { int v = a[i] + b[i] + c; c = v >> 8; a[i] = (uint8_t)v; }
}
static int divmod40(uint8_t *a)                                                   /* a /= 40, returns a % 40 */
{
    unsigned r = 0;
    int i;
    for (i = 0; i < 6; i++) { unsigned v = (r << 8) | a[i]; a[i] = (uint8_t)(v / 40u); r = v % 40u; }
    return (int)r;
}
static int is_zero6(const uint8_t *a) { int i; for (i = 0; i < 6; i++) if (a[i]) return 0; return 1; }

void m17_call_decode(const uint8_t in[6], char *out)
{
    uint8_t v[6];
    int i, n = 0, all1 = 1;
    for (i = 0; i < 6; i++) { v[i] = in[i]; if (in[i] != 0xFF) all1 = 0; }
    if (all1) { out[0] = '@'; out[1] = 'A'; out[2] = 'L'; out[3] = 'L'; out[4] = 0; return; }
    if (cmp6(v, b40_9) >= 0) {                      /* '#' addresses / reserved */
        if (cmp6(v, b40_9) > 0 && cmp6(v, b40_98) < 0) { out[n++] = '#'; sub6(v, b40_9); }
        else { out[0] = 0; return; }
    }
    while (!is_zero6(v) && n < 9) out[n++] = cmap[divmod40(v)];
    out[n] = 0;
}

int m17_has_ecd(const m17_lsf_t *l)
{
    return (l->type[1] & M17_TYPE_META_MASK) == M17_TYPE_ECD && !is_zero6(l->meta) && cmp6(l->meta, b40_9) < 0;
}
const uint8_t *m17_caller(const m17_lsf_t *l) { return m17_has_ecd(l) ? l->meta : l->src; }

int m17_call_encode(const char *in, uint8_t out[6])
{
    uint8_t v[6] = { 0, 0, 0, 0, 0, 0 };
    int len = 0, i, j, k, start = 0;
    while (in[len]) len++;
    while (len > 0 && in[len - 1] == ' ') len--;
    if (len == 4 && in[0] == '@' && in[1] == 'A' && in[2] == 'L' && in[3] == 'L') {
        for (i = 0; i < 6; i++) out[i] = 0xFF;
        return 0;
    }
    if (len > 9 || len == 0) return -1;
    if (in[0] == '#') start = 1;
    for (i = len - 1; i >= start; i--) {
        char c = in[i];
        unsigned carry;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        for (j = 0; j < 40 && cmap[j] != c; j++) ;
        if (j == 40) return -1;
        carry = (unsigned)j;                        /* v = v * 40 + j */
        for (k = 5; k >= 0; k--) { unsigned t = v[k] * 40u + carry; v[k] = (uint8_t)t; carry = t >> 8; }
    }
    if (is_zero6(v)) return -1;
    if (start) add6(v, b40_9);
    for (i = 0; i < 6; i++) out[i] = v[i];
    return 0;
}
