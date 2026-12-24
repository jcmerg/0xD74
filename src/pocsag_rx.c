/*
 * POCSAG receiver, see pocsag_rx.h.
 */
#include "pocsag_rx.h"

#ifdef __TMS320C6X__
#define PG_COLD __attribute__((section(".ddrtext"), noinline))
#define PG_HOT  __attribute__((section(".l2text")))     /* runs every block: L1P misses from DDR cost ~5k cycles */
#define PG_DATA __attribute__((section(".hirx")))   /* link.cmd HIRX, not zeroed: bch_err is written in full first */
#else
#define PG_COLD
#define PG_HOT
#define PG_DATA
#endif

#define FS        9600.0f         /* after the 5:1 boxcar */
#define BCH_G     0x769u          /* x^10 + x^9 + x^8 + x^6 + x^5 + x^3 + 1 */
#define SYNC_MAXD 2               /* bit errors tolerated in the first sync codeword */
#define RESYNC_MAXD 4             /* ... in the sync codeword between batches */

static const float rates[POCSAG_NRATES] = { 512.0f, 1200.0f, 2400.0f };

/* BCH(31,21): syndrome -> error pattern (31-bit word w = codeword >> 1), single and double errors */
static uint32_t bch_err[1024] PG_DATA;
static int bch_ready;

static uint32_t bch_rem(uint32_t w)              /* w: 31 bits, returns w mod g (10 bits) */
{
    int i;
    for (i = 30; i >= 10; i--)
        if (w & (1u << i)) w ^= BCH_G << (i - 10);
    return w & 0x3FF;
}

#ifdef __TI_COMPILER_VERSION__
static int popc(uint32_t v) { return (int)_dotpu4(_bitc4(v), 0x01010101u); }   /* per-byte counts, summed */
#else
static int popc(uint32_t v) { return __builtin_popcount(v); }
#endif

PG_COLD static void bch_tables(void)
{
    int a, b;
    for (a = 0; a < 1024; a++) bch_err[a] = 0xFFFFFFFFu;
    bch_err[0] = 0;
    for (a = 0; a < 31; a++) {
        bch_err[bch_rem(1u << a)] = 1u << a;
        for (b = a + 1; b < 31; b++) bch_err[bch_rem((1u << a) | (1u << b))] = (1u << a) | (1u << b);
    }
    bch_ready = 1;
}

uint32_t pocsag_bch_encode(uint32_t cw)
{
    uint32_t w = (cw >> 1) & 0x7FFFFC00u;           /* 21 info bits at 30..10 */
    w |= bch_rem(w);
    return (w << 1) | (uint32_t)(popc(w) & 1);
}

/* corrects cw in place; returns corrected bits, or -1 if uncorrectable */
static int bch_fix(uint32_t *cw)
{
    uint32_t w = *cw >> 1, e = bch_err[bch_rem(w)];
    int n;
    if (e == 0xFFFFFFFFu) return -1;
    w ^= e;
    n = popc(e);
    if ((popc(w) & 1) != (int)(*cw & 1)) {           /* parity disagrees after the BCH fix */
        if (n == 2) return -1;                       /* >= 3 errors: the "fix" is a miscorrection */
        n++;                                         /* the parity bit itself (or 2 errors found as 1) */
    }
    *cw = (w << 1) | (uint32_t)(popc(w) & 1);
    return n;
}

/* ---------------- message assembly ---------------- */
static void put_bit(pocsag_slicer_t *s, int b)
{
    if (s->nb >= (int)sizeof s->bits * 8) return;
    if (b) s->bits[s->nb >> 3] |= (uint8_t)(0x80 >> (s->nb & 7));
    else s->bits[s->nb >> 3] &= (uint8_t)~(0x80 >> (s->nb & 7));
    s->nb++;
}
static int get_bit(const pocsag_slicer_t *s, int i) { return (s->bits[i >> 3] >> (7 - (i & 7))) & 1; }

PG_COLD static void finish(pocsag_rx_t *p, pocsag_slicer_t *s, int clean)   /* clean: ended by an error-free codeword */
{
    pocsag_msg_t *m = &p->msg;
    int i, n = 0, junk = 0;
    if (!s->in_msg) return;
    s->in_msg = 0;
    m->ric = s->ric; m->func = s->func; m->rate = (int)(s - p->sl); m->errs = s->errs; m->bad = s->bad;
    m->numeric = s->func == 0;
    if (m->numeric) {
        static const char bcd[17] = "0123456789*U -)(";
        for (i = 0; i + 4 <= s->nb && n < POCSAG_TEXT_MAX; i += 4) {
            int d = get_bit(s, i) | get_bit(s, i + 1) << 1 | get_bit(s, i + 2) << 2 | get_bit(s, i + 3) << 3;
            m->text[n++] = bcd[d];
        }
        while (n > 0 && m->text[n - 1] == ' ') n--;    /* padding */
    } else {
        /* DAPNET's Skyper rubric names / news: every character + 1, so 0x7F is a sharp s and '.' a hyphen (dapnet.c) */
        int sky = s->ric == 4512u || s->ric == 4520u;
        for (i = 0; i + 7 <= s->nb && n < POCSAG_TEXT_MAX; i += 7) {
            int c = 0, k;
            for (k = 0; k < 7; k++) c |= get_bit(s, i + k) << k;
            if (c == 0 || c == 0x03 || c == 0x04) break;   /* NUL / ETX / EOT end the text */
            if (sky && c == 0x7F) { m->text[n++] = (char)c; continue; }
            if (c == '\n' || c == '\r') c = ' ';
            if (c < 0x20 || c == 0x7F) { c = '.'; junk++; }
            else if (c == '.' && !sky) junk++;
            m->text[n++] = (char)c;
        }
    }
    m->text[n] = 0; m->len = n;
    {   /* plausibility: miscorrected codewords (>= 3 errors) can still look valid. A page without any
           message codeword is tone only (len 0): in a noisy batch a random word decodes as an address once in ~64, so
           only an error-free address in a batch without a bad codeword so far counts, ended by an error-free codeword
           (else it is a text page that faded away), and the ARM shows only our RIC's */
        int tone = clean && !s->nb && !s->bad && !s->batch_bad && !s->addr_errs;
        if (tone) ;
        else if (s->bad * 4 > s->ncw || junk * 5 > n || n == 0) { s->n_drop++; return; }
    }
    s->n_msg++;
    if (p->cb) p->cb(p->ctx, m);
}

PG_COLD static void codeword(pocsag_rx_t *p, pocsag_slicer_t *s, uint32_t cw)
{
    int c = bch_fix(&cw), i;
    s->n_cw++;
    if (c < 0) {
        s->n_bad++; s->batch_bad++;
        if (s->in_msg) { s->bad++; s->ncw++; for (i = 0; i < 20; i++) put_bit(s, (int)((cw >> (30 - i)) & 1)); }
        return;
    }
    s->n_corr += (uint32_t)c;
    if (cw == POCSAG_IDLE) { finish(p, s, c == 0); return; }
    /* tone-only pages (address, no message) are only trusted from a clean batch: finish() checks batch_bad,
       so a page ended by the next address must see this batch's errors so far */
    if (!(cw & 0x80000000u)) {                          /* address codeword */
        finish(p, s, c == 0);
        if (c >= 2) { s->n_bad++; return; }            /* a wrong address makes a whole false page: be strict */
        s->in_msg = 1; s->nb = 0; s->errs = c; s->bad = 0; s->ncw = 0; s->addr_errs = c;
        s->ric = (((cw >> 13) & 0x3FFFFu) << 3) | (uint32_t)(s->cw_index >> 1);
        s->func = (int)((cw >> 11) & 3);
    } else if (s->in_msg) {                             /* message codeword: 20 payload bits */
        s->errs += c; s->ncw++;
        for (i = 0; i < 20; i++) put_bit(s, (int)((cw >> (30 - i)) & 1));
    }
}

/* sync codeword found (cold) */
PG_COLD static void sync_found(pocsag_slicer_t *s)
{
    s->inv = popc(s->sr ^ POCSAG_SYNC) > SYNC_MAXD;
    s->synced = 1; s->cw_bits = 0; s->cw_index = 0; s->n_sync++; s->batch_bad = 0;
}

/* 32 bits of a codeword collected (cold) */
PG_COLD static void cw_done(pocsag_rx_t *p, pocsag_slicer_t *s)
{
    uint32_t cw = s->inv ? ~s->sr : s->sr;
    if (s->cw_index == 16) {                            /* sync codeword between batches */
        if (popc(cw ^ POCSAG_SYNC) <= RESYNC_MAXD) { s->cw_index = 0; s->n_sync++; s->batch_bad = 0; }
        else { finish(p, s, 0); s->synced = 0; s->nbits = 0; }
        return;
    }
    codeword(p, s, cw);
    s->cw_index++;
}

/* one decided bit (hot: shift + sync search) */
static inline void bit_in(pocsag_rx_t *p, pocsag_slicer_t *s, int b)
{
    s->sr = (s->sr << 1) | (uint32_t)b;
    if (s->nbits < 32) s->nbits++;
    if (!s->synced) {
        if (s->nbits >= 32 && (popc(s->sr ^ POCSAG_SYNC) <= SYNC_MAXD || popc(s->sr ^ ~POCSAG_SYNC) <= SYNC_MAXD))
            sync_found(s);
        return;
    }
    if (++s->cw_bits >= 32) { s->cw_bits = 0; cw_done(p, s); }
}

/* one 9.6 kHz sample into a slicer: integrate-and-dump, DPLL on zero crossings */
PG_HOT __attribute__((noinline)) static void slicer_step(pocsag_rx_t *p, pocsag_slicer_t *s, float v)
{
    if ((v < 0) != (s->prev < 0)) {
        float e = s->phase;                             /* bit boundaries sit at phase 0 */
        if (e >= 0.5f) e -= 1.0f;
        s->phase -= e * (s->synced ? 0.05f : 0.2f);
        if (s->phase < 0) s->phase += 1.0f;
    }
    s->prev = v;
    s->acc += v;
    s->phase += s->step;
    if (s->phase >= 1.0f) {
        s->phase -= 1.0f;
        bit_in(p, s, s->acc < 0);                        /* lower frequency = 1 (polarity found at sync) */
        s->acc = 0;
    }
}

PG_HOT void pocsag_rx_process(pocsag_rx_t *p, const int16_t *x, int n)
{
    int i, k;
#ifdef __TI_COMPILER_VERSION__
#pragma UNROLL(1)
#endif
    for (i = 0; i < n; i++) {
        p->dec_acc += (float)x[i];
        if (++p->dec_n < 5) continue;
        {
            float v = p->dec_acc * 0.2f;
            p->dec_n = 0; p->dec_acc = 0;
            if (!p->dc_init) { p->dc = v; p->dc_init = 1; }
            p->dc += 0.0005f * (v - p->dc);
            v -= p->dc;
#ifdef __TI_COMPILER_VERSION__
#pragma UNROLL(1)
#endif
            for (k = 0; k < POCSAG_NRATES; k++) slicer_step(p, &p->sl[k], v);
        }
    }
}

PG_COLD void pocsag_rx_restart(pocsag_rx_t *p)
{
    int k;
    for (k = 0; k < POCSAG_NRATES; k++) {
        pocsag_slicer_t *s = &p->sl[k];
        if (s->synced) finish(p, s, 0);
        s->synced = 0; s->nbits = 0; s->acc = 0; s->phase = 0;
    }
    p->dc_init = 0; p->dec_n = 0; p->dec_acc = 0;
}

PG_COLD void pocsag_rx_init(pocsag_rx_t *p, pocsag_msg_cb cb, void *ctx)
{
    unsigned i;
    int k;
    unsigned char *z = (unsigned char *)p;
    for (i = 0; i < sizeof(*p); i++) z[i] = 0;
    p->cb = cb; p->ctx = ctx;
    for (k = 0; k < POCSAG_NRATES; k++) p->sl[k].step = rates[k] / FS;
    if (!bch_ready) bch_tables();
}
