/*
 * TH-D74 DSP hook (0xD74): multi-mode digital voice receiver and transmitter on both bands.
 *
 * Entry d74_process(ring, src) runs once per 0.5 ms block (called via entry.asm d74_hook on a private stack from the
 * USB-feeder call sites, which execute every block in every mode). Inputs are the internal codec channels of the RX
 * frame struct 0x118273F0: ch0 = band A FM discriminator, ch1 = band B (int32 x24).
 *
 *  - per band: DMR, YSF, NXDN, M17, P25 and POCSAG receivers (DMR, YSF, M17 and P25 share the 4800 sym/s front end
 *    dmr_rx), as the band's receive mode from the ARM (RXCFG) selects; their state lives in HIRX DDR (link.cmd),
 *    cleared by init_all. At most one decode stage per block across both bands;
 *  - the vocoder (AMBE+2 and IMBE on xombe, Codec2 for M17) is owned by the band whose voice arrives first; released
 *    360 ms after its last frame;
 *  - the decoded voice goes into the stock mixer's band AF input (inj_update, entry.asm af_gate_a / af_gate_b): the
 *    stock applies balance, volume and beeps and mixes in the other band;
 *  - caller IDs (cmds 0x59..0x5D, 0x5F) and pages (0x5E) go to the ARM through the DSP->ARM mailbox (class 0);
 *  - TX: d74_txmod_c / d74_txmod_dv_c (below) replace the stock TX chain's output with the DMR / YSF / NXDN / M17 /
 *    P25 baseband on key-ups to such a target;
 *  - USB audio passes through untouched except for status packets (DMR_STATUS, default on):
 *   type 2: syncs voice A+B, voice bursts A+B, avg cycles/block; extra = max cycles/block
 *   type 3: TSC ticks per 1000 blocks, data syncs A+B, frames A+B
 *   type 4: voc frames_in, prepared, underruns; extra = max decode-stage cycles
 *   type 5: voc errs2_sum, frames_silent, stack bytes used; extra = max setup-stage cycles
 *   type 7: speaker gain*65536, AF rms, det rms
 *   type 8: band A syncs voice, data, voice bursts; extra = owner+1 | presentA<<4 | presentB<<5
 *   type 9: band B syncs voice, data, voice bursts; extra = flipsA | flipsB<<8 | (polA<0)<<16 | (polB<0)<<17
 *   type 3 extra / type 7 extra: worst YSF decode-stage cycles / 16 (FICH | DCH << 16 / voice | ann_sent << 16)
 *   type 6: YSF syncs A|B<<16, FICH ok A|B<<16, FICH bad A|B<<16; extra = voice frames A+B | flywheel frames A+B <<16
 *   type 1: YSF last source callsign (10 chars) + band + DG-ID; extra = FI | DT<<8 | FN<<16 | (CSD ok count)<<24
 *   type 0: tagged records (0xA50000xx, see status_tick; tools/dmr_pkt.py decodes them)
 */
#ifdef DBG_CLICK   /* debug: speaker gain jumps (open-flag toggles, jumps > 10 %, largest ratio) */
static unsigned dbg_toggles, dbg_jumps; static float dbg_maxratio = 1.0f, dbg_lastg; static int dbg_lastopen = -1;
#endif
#include <stdint.h>
#ifdef HOST
#include <stdio.h>
#include <stdlib.h>
#endif
#include "../dmr_rx.h"
#include "../ysf_rx.h"
#include "../vocoder/voc.h"
#include "../vocoder/agc.h"
#include "../dmr_tx.h"
#include "../ysf_tx.h"
#include "../p25_tx.h"
#include "../vocoder/imbe_enc.h"
#include "../nxdn_rx.h"
#include "../nxdn_tx.h"
#include "../pocsag_rx.h"
#include "../pocsag_tx.h"
#include "../m17_rx.h"
#include "../m17_tx.h"
#include "../p25_rx.h"
#include "../codec2/c2s.h"

#ifndef DMR_STATUS
#define DMR_STATUS 1
#endif

#ifdef HOST
#define DDRBSS
#define HIRX
#define HISTACK
#define COLD
static uint32_t read_tsc(void) { static uint32_t t; return t += 1000; }
static void start_tsc(void) {}
static int32_t *host_ch[2];
void dmr_test_channels(int32_t *a, int32_t *b) { host_ch[0] = a; host_ch[1] = b; }
#define CHAN(b) (host_ch[b])
#else
#define DDRBSS __attribute__((section(".ddrbss")))
#define HIRX   __attribute__((section(".hirx")))     /* DDR above the image window, not loaded: zeroed by its init */
#define HISTACK __attribute__((section(".histack"), aligned(8)))   /* link.cmd HIFREE: not loaded, not zeroed */
#define COLD   __attribute__((section(".ddrtext"), noinline))
#include <c6x.h>                             /* TI cl6x: the time-stamp counter register directly */
static uint32_t read_tsc(void) { return TSCL; }
static void start_tsc(void) { TSCL = 0; }
/* word-wise when aligned (xombe's encoder clears and copies KB-sized buffers every frame: byte loops cost it ~1.5
   cycles a byte) */
COLD void *memset(void *d, int c, unsigned n)
{
    unsigned char *p = d;
    if (!(((uint32_t)p | n) & 3)) {
        uint32_t v = (uint8_t)c * 0x01010101u, *w = (uint32_t *)d;
        n >>= 2;
        for (; n >= 4; n -= 4, w += 4) { w[0] = v; w[1] = v; w[2] = v; w[3] = v; }
        while (n--) *w++ = v;
        return d;
    }
    while (n--) *p++ = (unsigned char)c;
    return d;
}
COLD void *memcpy(void *d, const void *s, unsigned n)
{
    unsigned char *p = d; const unsigned char *q = s;
    if (!(((uint32_t)p | (uint32_t)q | n) & 3)) {
        uint32_t *w = (uint32_t *)d; const uint32_t *r = (const uint32_t *)s;
        n >>= 2;
        for (; n >= 4; n -= 4, w += 4, r += 4) {
            uint32_t a = r[0], b = r[1], c2 = r[2], e = r[3];
            w[0] = a; w[1] = b; w[2] = c2; w[3] = e;
        }
        while (n--) *w++ = *r++;
        return d;
    }
    while (n--) *p++ = *q++;
    return d;
}
/* xombe's encoder shifts its input history (~5 KB) once a frame: words when aligned */
COLD void *memmove(void *d, const void *s, unsigned n)
{
    unsigned char *p = d; const unsigned char *q = s;
    if (p == q || !n) return d;
    if (((uint32_t)p | (uint32_t)q | n) & 3) {
        if (p < q) while (n--) *p++ = *q++;
        else { p += n; q += n; while (n--) *--p = *--q; }
    } else {
        uint32_t *pw = (uint32_t *)d; const uint32_t *qw = (const uint32_t *)s; unsigned w = n >> 2;
        if (pw < qw) {
            for (; w >= 4; w -= 4, pw += 4, qw += 4) {
                uint32_t a = qw[0], b = qw[1], c = qw[2], e = qw[3];
                pw[0] = a; pw[1] = b; pw[2] = c; pw[3] = e;
            }
            while (w--) *pw++ = *qw++;
        }
        else { pw += w; qw += w; while (w--) *--pw = *--qw; }
    }
    return d;
}
COLD int memcmp(const void *a, const void *b, unsigned n)
{
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
#define CHAN(b) (((int32_t **)0x118273F0)[b])
#endif

#define PKT_BITS     208
#define PKT_GAP      16
#define QLEN         24
#define AMP          12000
#define STATUS_EVERY 1000          /* blocks = 0.5 s */
#define STACK_WORDS  4096                /* 16 KB: the receive path and the vocoder decoder */
#define STACK_FILL   0xA5C3F00Du
#define HOLD_BLOCKS  720           /* 360 ms */
#ifndef SPK_TRIM
#define SPK_TRIM     0.7f
#endif
/* SPK_INJECT: our decoded voice goes into the stock mixer's band AF input (entry.asm af_gate_a / af_gate_b),
   as D-STAR voice does: the stock applies balance, volume and beeps and mixes in the other
   band. 0: the older way, spk_override writes over the finished speaker output (the other band is lost). The host
   build (hook_sim) keeps the older way: it has no stock mixer. */
#ifndef SPK_INJECT
#ifdef HOST
#define SPK_INJECT 0
#else
#define SPK_INJECT 1
#endif
#endif
#if SPK_INJECT
COLD static void inj_update(int gband);
#endif
/* On air the decoded voice is scaled to the stock AF; these keep that loudness near what it was before 2026-12-17, when
   the decoder's level was corrected and lowered (voc.c OUT_GAIN, the 0.5 log2(L) term in ambe3600x2450.c): AMBE+2 was
   26 dB hotter (with clipping, 3 dB given up for clean peaks), IMBE 7 / 2. Codec2 (M17) is unchanged. */
#ifndef SPK_AMBE
#define SPK_AMBE 14.0f
#endif
#define C2_LVL 5.5f                /* Codec2 (M17): its decoder output is 4x lower than before (codec2/c2s.c C2S_OUT_GAIN
                                      0.5 instead of 2, against clipping), and 2.8 dB lower without the bass boost
                                      (C2S_BASS, measured on speech): the speaker scale makes up for both */
#define C2_AGC_DB 8.12f            /* 20 log10(SPK_AMBE / C2_LVL): how much hotter Codec2's output stays than AMBE+2's
                                      for the same speaker level, so the AGC target follows (agc_offset) */
#define SPK_IMBE 3.5f
#ifndef BURST_OK_ERR
#define BURST_OK_ERR 0.30f         /* max mean squared slicing error for a voice burst to claim the vocoder */
#endif

uint32_t d74_stack[STACK_WORDS] HISTACK
#ifndef HOST
    __attribute__((aligned(8)))
#endif
    ;

static dmr_rx_t rxB HIRX;          /* DDR (measured: same speed as L2; L2 now hosts vocoder hot code), above the */
static dmr_rx_t rxA HIRX;          /* image window (link.cmd HIRX): dmr_rx_init() zeroes them */
static dmr_rx_t *const rxs[2] = { &rxA, &rxB };
/* downlink slot timing per band (TSC of the last TS2 burst's sync end, TSC of the last BS sync with a good TACT) */
#define TSC_PER_SAMPLE 5800.19f           /* 139204600 ticks per 1000 blocks of 24 samples */
#define TSC_PER_SYM    58001.9f
#define TSC_PER_60MS   16704547u           /* 288 symbols */
static uint32_t dl_ts2_tsc[2] DDRBSS, dl_last_tsc[2] DDRBSS, dl_last_ms[2] DDRBSS;
COLD static uint32_t now_ms(void);
/* milliseconds since boot from the TSC (called every block by the RX and TX hooks; TSCL wraps after 15 s) */
static uint32_t clk_tsc DDRBSS, clk_acc DDRBSS, clk_ms DDRBSS;
#ifdef DBG_PERIOD
static void dbg_period(uint32_t t0);
#endif
#ifdef DBG_DMA
static uint32_t dbg_blk_t0;
#endif
COLD static void spk_prefill_tick(void);
COLD static uint32_t now_ms(void)
{
    uint32_t t = read_tsc();
    spk_prefill_tick();
#ifdef DBG_DMA
    dbg_blk_t0 = t;
#endif
#ifdef DBG_PERIOD
    dbg_period(t);        /* here, not in d74_process: that one is in L2, debug code stays out of it */
#endif
    clk_acc += t - clk_tsc; clk_tsc = t;
    clk_ms += clk_acc / 278400u; clk_acc %= 278400u;
    return clk_ms;
}
static int      dl_ok[2] DDRBSS;
static uint32_t dl_heard_ms[2] DDRBSS;      /* last TACT whose polarity was not proven yet: somebody is there (walk_tick) */
static uint32_t ch_hz[2] DDRBSS;            /* each band's receive frequency as the receivers last saw it (rxmode_read), 0 = unknown */
/* our own last DMR transmission: the downlink-equivalent TS2 reference it was sent against (kept within 1 s of
   the TSC so it survives TSCL wraps) and the ms of its last block. A hotspot we activated keeps that phase */
static uint32_t own_ts2_tsc DDRBSS, own_end_ms DDRBSS;
static int      own_ok DDRBSS;
static uint32_t own_hz DDRBSS;              /* the PTT band's channel at that call */
#ifdef TX_WAKE_SWEEP
static uint32_t wk_cal_n DDRBSS;
#endif
#ifdef TX_B_SWEEP
static uint32_t b_cal_n DDRBSS;
#endif
#ifdef TX_DL_SWEEP
static uint32_t dl_cal_n DDRBSS;                 /* calibration: downlink-phased key-up n uses (n % 8) x TX_DL_SWEEP symbols */
#endif

static ysf_rx_t ysfA DDRBSS, ysfB DDRBSS;  /* zeroed by their init in init_all; not HIRX: no room there with YSF_SOFT */
static ysf_rx_t *const ysfs[2] = { &ysfA, &ysfB };

/* NXDN48 (2400 sym/s): own light front end per band (12 kHz matched filter), see nxdn_rx.h */
static nxdn_rx_t nxA HIRX, nxB HIRX;     /* link.cmd HIRX: zeroed by their init in init_all */
static nxdn_rx_t *const nxs[2] = { &nxA, &nxB };

/* M17 per band on the 4800 sym/s front end (third extra sync pattern); Codec2 voice through the staged decoder */
static m17_rx_t m17A HIRX, m17B HIRX;     /* link.cmd HIRX: zeroed by their init in init_all */
static m17_rx_t *const m17s[2] = { &m17A, &m17B };

/* P25 Phase 1 per band on the 4800 sym/s front end (third extra sync pattern); IMBE voice through the vocoder */
static p25_rx_t p25A HIRX, p25B HIRX;     /* link.cmd HIRX: zeroed by their init in init_all */
static p25_rx_t *const p25s[2] = { &p25A, &p25B };
static int aux_ysf = -1, aux_m17 = -1;     /* front-end extra-pattern slots (p25s[b]->aux for P25) */
static c2s_t *c2d;
static int c2_mode;                       /* speaker fed from Codec2 (M17 call) instead of the AMBE vocoder */
static uint32_t c2_cyc_max[10], c2_cyc_sum, c2_cyc_n;  /* Codec2 stage cost: worst per stage kind (c2s.h), mean */
static uint32_t c2_last_block;
/* lost-frame concealment: when the next M17 frame is overdue, the last good Codec2 frame again, at
   most C2_REPEAT frames (60 ms), then silence; never after the stream's end frame */
#define C2_REPEAT 3
static uint8_t c2_prev[8];
static int c2_rep = C2_REPEAT;

COLD static int m17_band(int b, int may_decode)          /* per block: symbol collection + one decode stage */
{
    m17_rx_block(m17s[b]);
    return may_decode && m17_rx_service(m17s[b]);
}

/* POCSAG pager receiver per band; completed pages are queued and sent to the ARM in 16-byte chunks (cmd 0x5E) */
static pocsag_rx_t pgA HIRX, pgB HIRX;     /* link.cmd HIRX: zeroed by their init in init_all */
static pocsag_rx_t *const pgs[2] = { &pgA, &pgB };
#define PGQ 4
static struct { pocsag_msg_t m; int band; } pgq[PGQ] DDRBSS;
static int pgq_head, pgq_tail, pg_chunk;
static uint32_t pg_pages, pg_dropped, pg_chunks;
/* debug control word in shared RAM (written with thd74dbg poke): {magic "CTRL", flags};
   bit 0 = NXDN RX off, bit 1 = POCSAG RX off */
#define DBGCTL_ADDR 0x80001FA0u
static int nxdn_on = 1, pocsag_on = 1, m17_on = 1;
static int pg_off[2];                         /* menu 662 Pager RX: no pager decoding on this band (RXCFG [3] bits 5, 6) */
/* M17 TX mic source (0 = the TX callback's input, 1 = 0x11827370, 2 = 0x11827390) and gain code (0 = x32768, else
   x32768 * 2^((v - 8) / 2)): debug control word bits 8-9 (0 = default source 1, 1 -> 0, 2 -> 2) and 12-15 */
static int mic_src = 1, mic_gain_code, m17_npre_ovr, m17_nlsf_ovr, m17_nlead_ovr;   /* + M17 preamble frames: bits
                                          16-20, LSF frames: bits 21-25, silent lead-in frames: bits 26-30 (0 = default,
                                          31 = none) */
COLD static void dbgctl_read(void)
{
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint32_t *m = (const volatile uint32_t *)DBGCTL_ADDR;
    int w;
    *l1dibar = DBGCTL_ADDR; *l1diwc = 2;
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    nxdn_on = !(m[0] == 0x4C525443u && (m[1] & 1));
    pocsag_on = !(m[0] == 0x4C525443u && (m[1] & 2));
    m17_on = !(m[0] == 0x4C525443u && (m[1] & 4));
    {
        int v = m[0] == 0x4C525443u ? (int)((m[1] >> 8) & 3) : 0;
        mic_src = v == 0 ? 1 : v == 1 ? 0 : 2;
        mic_gain_code = m[0] == 0x4C525443u ? (int)((m[1] >> 12) & 15) : 0;
        m17_npre_ovr = m[0] == 0x4C525443u ? (int)((m[1] >> 16) & 31) : 0;
        m17_nlsf_ovr = m[0] == 0x4C525443u ? (int)((m[1] >> 21) & 31) : 0;
        m17_nlead_ovr = m[0] == 0x4C525443u ? (int)((m[1] >> 26) & 31) : 0;
    }
#endif
}

/* Per-band receive mode, published by the ARM at RXCFG_ADDR = {magic "RXMD", mode A, mode B} (user's rule,
   2026-12-11: a channel monitors only what it is set for). Band A in DV: from the UR field; FM / analog channels:
   from the memory name prefix ("DMR", "YSF", "NXDN", "M17", "P25"), else FM + pager. No block (older ARM) = RXM_AUTO. */
#define RXCFG_ADDR  0x80001FC0u
#define RXCFG_MAGIC 0x444D5852u           /* "RXMD" */
/* speech AGC on our decoded voice (menu 650 "Voice AGC"): RXCFG[3] bit 7 from the ARM; older ARM firmware: off */
static int agc_on;
static uint32_t rx_tg[2];                  /* DMR RX talkgroup filter per band (RXCFG), 0 = all calls */
static int rx_ts[2];                       /* DMR RX timeslot filter per band (RXCFG): 1, 2; 0 = both */
static int rx_ovcm;                        /* DMR OVCM (menu 652, RXCFG [3] bit 14): calls with OVCM pass the TG filter */
static int rx_pc[2];                       /* rx_tg is a private call's ID: only private calls to or from it */
static uint32_t rx_own_id;                 /* our DMR ID (the ARM's TX config), 0 = not known */
enum { RXM_AUTO = 0, RXM_DMR, RXM_YSF, RXM_NXDN, RXM_M17, RXM_DSTAR, RXM_FM, RXM_P25, RXM_N };
#define RXM_DIGITAL(m) (((m) >= RXM_DMR && (m) <= RXM_M17) || (m) == RXM_P25)   /* our decoders own the audio */
static uint8_t rxm[2];                    /* current mode per band */
static volatile int dstar_ok[2] = { 1, 1 };   /* stock D-STAR decoder may run on band A / B (read by dstar_dec_a) */
static uint32_t n_dstar_run, n_dstar_skip, n_rxm_change;
uint32_t dstar_frames[2], dstar_cyc_max[2];
extern volatile int term_call;            /* MMDVM terminal playback on band A (hs_tick / term_dec, below) */
COLD int term_dec(void *st, void *out);   /* debug (peek): voice frames out, worst decoder call (cycles) per band */
extern volatile int hot_mode;             /* MMDVM hotspot: band A RF D-STAR to and from the host (hs_tick, below) */
extern volatile int hot_tap;              /* hotspot RX tap on band A (hot_mode unless HS[61] bit 0, debug) */
COLD void hr_voice(const int16_t *s);     /* hotspot RX taps (below) */
COLD void hr_sd(int fr, uint32_t w, int d3);
COLD void hr_event(int ev, const uint8_t *h);
COLD int hot_dec(void *st, void *out, void *p28, void *p32, void *tmp);
extern volatile int trm_busy;             /* MMDVM terminal, our modes: a host-frame decode stage ran this block */
extern uint8_t trm_on, trm_kind;          /* host call of our modes playing on band A / its MMDVM command */
COLD void trm_tick(void);
COLD void trm_pcm_put(void);
#define WANT_DMR(b)  (rxm[b] == RXM_AUTO || rxm[b] == RXM_DMR)
#define WANT_YSF(b)  (rxm[b] == RXM_AUTO || rxm[b] == RXM_YSF)
#define WANT_NXDN(b) (rxm[b] == RXM_AUTO || rxm[b] == RXM_NXDN)
#define WANT_M17(b)  (rxm[b] == RXM_AUTO || rxm[b] == RXM_M17)
#define WANT_PG(b)   ((rxm[b] == RXM_AUTO || rxm[b] == RXM_FM) && !pg_off[b])
#define WANT_P25(b)  (rxm[b] == RXM_AUTO || rxm[b] == RXM_P25)
#define WANT_FE(b)   (WANT_DMR(b) || WANT_YSF(b) || WANT_M17(b) || WANT_P25(b))   /* the shared 4800 sym/s front end */
COLD static void band_restart(int b);
COLD static void walk_tick(void);                /* walk the repeater (below) */
COLD static void hs_tick(void);                  /* MMDVM terminal: host D-STAR frames (below) */
COLD static void term_tx_tap(int dv);             /* MMDVM terminal: our D-STAR TX frames -> host (below) */

COLD static void rxmode_read(void)
{
    uint8_t nm[2];
    uint32_t hz[2];
    int b;
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint32_t *m = (const volatile uint32_t *)RXCFG_ADDR;
    int w;
    *l1dibar = RXCFG_ADDR; *l1diwc = 4;
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    for (b = 0; b < 2; b++) {                 /* [1], [2]: band mode (bits 0-4) | private-call filter << 5 | DMR filter
                                                 timeslot << 6 (0: both) | filter TG << 8 (0: all calls) */
        nm[b] = m[0] == RXCFG_MAGIC && (m[1 + b] & 0x1Fu) < RXM_N ? (uint8_t)(m[1 + b] & 0x1Fu) : RXM_AUTO;
        rx_tg[b] = m[0] == RXCFG_MAGIC ? m[1 + b] >> 8 : 0;
        rx_pc[b] = m[0] == RXCFG_MAGIC && (m[1 + b] >> 5 & 1u);
        rx_ts[b] = m[0] == RXCFG_MAGIC ? (int)(m[1 + b] >> 6 & 3u) : 0;
    }
    {   /* our DMR ID (TX config [3], 0x80001F80 + 12, written by the ARM): private calls to us pass a private-call
           filter (the answer to a call can come from another ID: BrandMeister's parrot answers PC 262997 from 9990) */
        volatile uint32_t *t = (volatile uint32_t *)0x80001F80u;
        *l1dibar = 0x80001F80u; *l1diwc = 16;
        for (w = 0; w < 10000 && *l1diwc; w++) ;
        rx_own_id = t[0] == 0x54524D44u ? t[3] & 0xFFFFFFu : 0;
        for (b = 0; b < 2; b++) hz[b] = t[0] == 0x54524D44u ? t[12 + b] : 0;      /* txcfg_t hz */
    }
    {   /* [3]: DMR colour code per band (0xCC01 << 16 | B << 8 | A); older ARM firmware: none, any is received */
        uint32_t c = m[0] == RXCFG_MAGIC ? m[3] : 0;
        for (b = 0; b < 2; b++) rxs[b]->cc_want = c >> 16 == 0xCC01u ? (int)(c >> (8 * b) & 15u) : -1;
        agc_on = c >> 16 == 0xCC01u && (c >> 7 & 1u);
        rx_ovcm = c >> 16 == 0xCC01u && (c >> 14 & 1u);
        for (b = 0; b < 2; b++) pg_off[b] = c >> 16 == 0xCC01u && (c >> (5 + b) & 1u);   /* bits 4-6 were 0 before */
        if (agc_on) agc_level((int)(c >> 12 & 3u));         /* 0 Low, 1 Normal, 2 High */
    }
#else
    {
        const char *e = getenv("SIM_RXM");    /* "A,B" */
        int a = 0, c = 0;
        if (e) sscanf(e, "%d,%d", &a, &c);
        for (b = 0; b < 2; b++) rxs[b]->cc_want = getenv("SIM_CC") ? atoi(getenv("SIM_CC")) : -1;
        for (b = 0; b < 2; b++) rx_tg[b] = getenv("SIM_TG") ? (uint32_t)atoi(getenv("SIM_TG")) : 0;
        for (b = 0; b < 2; b++) rx_ts[b] = getenv("SIM_TS") ? atoi(getenv("SIM_TS")) : 0;
        rx_ovcm = getenv("SIM_OVCM") && atoi(getenv("SIM_OVCM"));
        if (getenv("SIM_PGOFF")) sscanf(getenv("SIM_PGOFF"), "%d,%d", &pg_off[0], &pg_off[1]);   /* "A,B" */
        agc_on = getenv("SIM_AGC") && atoi(getenv("SIM_AGC"));
        if (agc_on) agc_level(atoi(getenv("SIM_AGC")) - 1);  /* SIM_AGC 1 Low, 2 Normal, 3 High */
        nm[0] = (uint8_t)(a >= 0 && a < RXM_N ? a : 0); nm[1] = (uint8_t)(c >= 0 && c < RXM_N ? c : 0);
    }
    { extern uint32_t sim_txcfg[16]; for (b = 0; b < 2; b++) hz[b] = sim_txcfg[12 + b]; }
#endif
    /* another channel, maybe with the same mode: another repeater, so its downlink timing and proven polarity are void
       (tx_align compares the channel itself: a key-up can come before we get here) */
    for (b = 0; b < 2; b++) {
        if (!hz[b] || hz[b] == ch_hz[b]) continue;
        if (ch_hz[b]) {
            dl_ok[b] = 0;
            if (nm[b] == rxm[b] && rxm[b] == RXM_DMR && !(b == 0 && trm_on)) band_restart(b);
        }
        ch_hz[b] = hz[b];
    }
    for (b = 0; b < 2; b++)
        if (nm[b] != rxm[b] && !(b == 0 && trm_on)) { rxm[b] = nm[b]; band_restart(b); n_rxm_change++; }
    for (b = 0; b < 2; b++) dstar_ok[b] = !RXM_DIGITAL(rxm[b]);   /* band on a DMR/YSF/NXDN/M17/P25 channel: no D-STAR */
}

static int inited, owner = -1;
static uint32_t blocks, last_frame[2], last_sync[2], nsync_seen[2];
static int burst_ok[2];
/* last verified Link Control per band */
static uint32_t lc_src[2], lc_dst[2], lc_info[2], lc_count[2];
/* caller-ID announcement to the ARM (DSP->ARM mailbox, class 0, cmd 0x5A) */
static int ann_pending;
static uint8_t ann_payload[16], ann_cmd = 0x5A, ann_len = 12;
static char ann_call[10];
static uint32_t ann_src, ann_dst, ann_last_block, ann_sent, ann_busy, ann_tick;
static uint32_t ann_lc_t;          /* sample time of the shown call's last LC: its slot keeps the display (on_lc) */
static uint32_t ann_held;          /* debug: LCs of the other slot's call not shown while the shown call lasts */
static int ann_band;
static uint8_t ann_phase;
#define ANN_REPEAT 3000            /* re-announce every 1.5 s while the call is present (display alternates TG / ID) */
static uint8_t ipc_seq_seen;
static uint32_t ipc_quiet;
#define ANN_NEW_CALL_GAP 4000      /* 2 s without LC = new call -> announce again */
#define ANN_END_GAP 2000           /* 1 s without voice or caller-ID data = call ended -> cmd 0x5C */
static int ann_shown;              /* a call announcement reached the ARM and has not been ended */
#define ANN_FORCE 200              /* pending > 100 ms without a quiet stock-IPC gap: send when the mailbox is free */
static uint32_t ann_free_block, ipc_changes;
static int16_t s16[2][24], vocbuf[24], outbuf[24];
#if !SPK_INJECT
static float e_band[2];                    /* band energy this block (the older speaker path's level) */
#endif
static int idle_run[2], skipping[2];

/* band with an M17 call in progress (vocoder owner first), -1 if none: while it lasts, only that band's M17
   decoder and the Codec2 decoder get decode stages (one heavy stage per DSP block in total) and the NXDN front
   ends (own 12 kHz filter, ~14k cycles per block) pause. Both bands keep their 4800 sym/s front ends (DMR / YSF
   / M17 detection) and POCSAG running. */
static int i_m17, m17b_prev = -1;
static uint32_t m17_changes;              /* m17_call_band() transitions (debug) */
COLD static int m17_call_band(void)
{
    int b;
    if (!m17_on) return -1;
    for (i_m17 = 0; i_m17 < 2; i_m17++) {
        b = i_m17 == 0 ? (owner >= 0 ? owner : 0) : (owner >= 0 ? 1 - owner : 1);
        /* in a call and a frame decoded within the last 4 frames (160 ms): a lost end cannot hold the other band */
        if (m17s[b]->in_call && (uint32_t)(rxs[b]->t - m17s[b]->last_ok_t) < 4u * 1920u) return b;
    }
    return -1;
}

COLD static int m17_tx_hold(void);         /* TX section */
COLD static void m17_tx_status(void);
COLD static int m17_call_update(void)
{
    int b, k;
    trm_tick();                                       /* MMDVM terminal: host frames of our modes (below) */
    b = m17_call_band();
    /* DMR sync detection off on a band carrying an M17 call or YSF (good FICH within 200 ms): false DMR syncs on
       their continuous frames trip the DMR auto-polarity check (same-sign syncs 60 ms apart), which inverts the
       band's input and loses the M17 / YSF stream mid-call (seen on the radio 2026-12-11) */
    for (k = 0; k < 2; k++) {
        int off = k == b || (ysfs[k]->n_fich_ok && (uint32_t)(rxs[k]->t - ysfs[k]->last_ok_t) < 9600u) || !WANT_DMR(k);
        if (off && !rxs[k]->dmr_off) rxs[k]->trk = 0;
        rxs[k]->dmr_off = off;
    }
    if (m17b_prev >= 0 && b < 0) {                    /* M17 call over: the paused front ends start afresh */
        nxdn_rx_restart(nxs[0]); nxdn_rx_restart(nxs[1]);
    }
    if (b != m17b_prev) m17_changes++;
    m17b_prev = b;
    return b;
}

/* restart all receivers of a band (after idle skipping) */
COLD static void band_restart(int b)
{
    dmr_rx_t *r = rxs[b];
    dmr_rx_restart(r); ysf_rx_restart(ysfs[b]); m17_rx_restart(m17s[b]); nxdn_rx_restart(nxs[b]);
    p25_rx_restart(p25s[b]);
    pocsag_rx_restart(pgs[b]); skipping[b] = 0;
    /* correlate only the sync patterns this channel wants (each costs ~24 MACs per sample) */
    if (aux_ysf >= 0) r->aux_on[aux_ysf] = (uint8_t)WANT_YSF(b);
    if (aux_m17 >= 0) r->aux_on[aux_m17] = (uint8_t)WANT_M17(b);
    if (p25s[b]->aux >= 0) r->aux_on[p25s[b]->aux] = (uint8_t)WANT_P25(b);
}

/* good syncs / headers seen on a band, all modes (presence detection) */
COLD static uint32_t band_syncs(int b)
{
    const dmr_rx_t *r = rxs[b];
    return r->n_sync_voice + r->n_sync_data + ysfs[b]->n_fich_ok + nxs[b]->n_sacch_ok + m17s[b]->n_lich_ok + m17s[b]->n_lsf_ok
         + p25s[b]->n_nid_ok;
}

static int nxdn_band(int b, int may_decode)        /* NXDN front end + one decode stage; 1 = a stage ran */
{
    nxdn_rx_process(nxs[b], s16[b], 24);
    return may_decode && nxdn_rx_service(nxs[b]);
}
static uint32_t n_skipped[2];
#define IDLE_VAR    50.0f      /* squelched/off band: constant DC +/-2 LSB (var ~1) */
#define IDLE_BLOCKS 100        /* 50 ms of flat input before skipping (POCSAG 512 bit/s holds one level for > 10 ms) */

/* speaker */
static volatile int spk_valid;
/* stock audio muted: a band on a DMR/YSF/NXDN/M17-only channel has signal that we are not voicing (its stock
   audio is the raw digital signal: DV "FM auto detect", or FM demod of a DMR/M17 carrier), and no FM/D-STAR
   channel is receiving at the same time (the speaker is one mix of both bands) */
static volatile int spk_mute;
static uint32_t n_mute_on;
static float e_af = -1.0f, e_det = -1.0f, spk_gain;
#if !SPK_INJECT
static float e_det_blk;
static int spk_band;                       /* the band whose voice plays (its detector energy is e_det_blk) */
#endif
static float voc_lvl = 1.0f;                     /* on-air speaker scale of the codec playing (spk_override) */

/* DMR TX (d74_txmod, FM-mode modulator hook): per transmission stats for the status packets */
static uint32_t tx_rel, tx_after, tx_rel_back;
static uint32_t tx_al_mode DDRBSS, tx_al_age DDRBSS, tx_al_n DDRBSS, tx_al_blk DDRBSS;   /* key-up alignment: 0 wake, 1 downlink | dl calib index << 8 | pre syms << 16 */
static uint8_t  tx_al_b DDRBSS;          /* band whose downlink the last key-up looked at */
static uint32_t tx_al_pre DDRBSS;
#ifdef TX_FINDUR
static uint32_t ur_r = 3, ur_a, ur_n, ur_hit[9];
#endif
#ifdef DMR_XCODE
/* TX voice FIFO stats; worst cycles of P25's IMBE stages (0 quantize, 1 history update) */
static uint32_t xq_under, xq_drop, xq_frames, ienc_cyc_max[2];
#include "../vocoder/xe.h"
/* direct encoder stats: cycles per xe_step() call by stage, steps per frame, frames, input drops */
static uint32_t xe_cyc_max[XE_STEP_KINDS], xe_cyc_sum[XE_STEP_KINDS], xe_cyc_n[XE_STEP_KINDS], xe_steps, xe_steps_max,
                xe_frames;
/* TX: further encoder steps in a block only while the DV TX hook (stock generator + ours, from tx_blk_t0) should
   stay within this many cycles (one block: 139205; xe_run) */
#ifndef XE_TX_BUDGET
#define XE_TX_BUDGET 115000u
#endif
#define XE_BENCH_BUDGET 40000u          /* DBG_XEBENCH: per receive block, from the bench's own start */
static uint32_t tx_blk_t0;              /* TSC at the start of the DV TX hook (d74_txmod_dv_c) */
#ifdef DBG_XEBENCH
static uint32_t mp_res[6];             /* memory probe (xe_bench_block) */
#endif
#ifdef DBG_TXCYC
static uint32_t txc_proc_d, txc_proc_t0;   /* d74_process: the last block's duration, its start (DBG_TXCYC) */
#endif
#ifdef XOMBE_OD_PROF
unsigned od_pf_sum[20], od_pf_n[20];   /* the encoder's kernel profile (xombe internal.h OD_PF), summed >> 4;
                                          16..19: pitch_track's parts (enc/pitch.c) */
COLD unsigned od_tsc(void) { return read_tsc(); }
#endif
#endif          /* DMR_XCODE */
#ifdef DBG_TXCYC
static uint32_t txs_on, txs_blk, txs_cyc16, txs_gap16;   /* the last digital call's TX hook calls and their time */
#endif
static uint32_t tx_n, tx_blocks, tx_peak, tx_bursts, tx_amp_used, tx_gs, tx_clamped, tx_lim, tx_dmr_peak;
static int tx_setting = -1, tx_dv, tx_pol, tx_dc;

/* status packets */
static uint8_t q[QLEN][PKT_BITS / 8] DDRBSS;
static int q_head, q_tail, tx_pos = -1;
/* enqueue3 only fills packets (q_tail..q_fill); crc_pump seals one per block and moves q_tail. A status batch queues
   ~48 packets in one block, and their CRCs there made that block ~0.15 ms late every 2 s: a click from the speaker
   (2026-12-19: block interval 0.60-0.69 ms after each batch, 0.54 ms otherwise; mic recording clicked every 2 s). */
static int q_fill;
static uint16_t seq;
static uint32_t cyc_max, cyc_sum, tsc_mark;
/* profiling: per-part cycle sums (per status window) and maxima */
static uint32_t pr_sum[4], pr_max[4];
#ifdef DBG_USB_SPK
static int16_t spk_cap[24] DDRBSS;     /* debug: final speaker AF of the last txpack (see spk_capture) */
static uint32_t spk_cap_n DDRBSS, dbg_tp_calls DDRBSS, dbg_tp_zero DDRBSS, dbg_tp_multi DDRBSS, dbg_valid_lost DDRBSS,
                dbg_valid_miss DDRBSS, dbg_was_active DDRBSS;
#endif
#ifdef DBG_PERIOD
/* debug: interval between d74_process calls (nominal 139205 TSC), per status window: max, min, > 1.5x, > 3x */
static uint32_t dbg_last_t0 DDRBSS, dbg_per_max DDRBSS, dbg_per_min DDRBSS, dbg_late DDRBSS, dbg_late3 DDRBSS;
#endif   /* 0 = rx A, 1 = rx B, 2 = voc_block, 3 = txpack */
/* per-component cost, both bands per block: 0 4800 sym/s front end (filter + sync search), 1 YSF, 2 M17,
   3 NXDN (front end + stage), 4 POCSAG */
#define NCP 5
static uint32_t cp_blk[NCP], cp_sum[NCP], cp_max[NCP];

static inline __attribute__((always_inline)) float fsqrt(float x)
{
    union { float f; uint32_t u; } v;
    float y;
    if (x <= 0) return 0;
    v.f = x; v.u = 0x5F3759DFu - (v.u >> 1); y = v.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return x * y;
}

/* ---------------- cold helpers (DDR) ---------------- */
COLD static uint16_t crc16(const uint8_t *p, int n)
{
    uint16_t c = 0xFFFF;
    int i, b;
    for (i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (b = 0; b < 8; b++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}

COLD static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

COLD static void enqueue3(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t extra)
{
    int nt = (q_fill + 1) % QLEN;
    uint8_t *p;
    if (nt == q_head) return;
    p = q[q_fill];
    put32(p, 0x5DA17E36u);
    p[4] = (uint8_t)(type << 4); p[5] = 0;
    p[6] = (uint8_t)(seq >> 8); p[7] = (uint8_t)seq;
    seq++;
    put32(p + 8, a); put32(p + 12, b); put32(p + 16, c); put32(p + 20, extra);
    q_fill = nt;
}

/* seal the oldest filled packet: CRC, then hand it to the transmitter (every block, from cp_account) */
COLD static void crc_pump(void)
{
    uint8_t *p;
    uint16_t k;
    if (q_tail == q_fill) return;
    p = q[q_tail];
    k = crc16(p + 4, 20);
    p[24] = (uint8_t)(k >> 8); p[25] = (uint8_t)k;
    if (++q_tail == QLEN) q_tail = 0;         /* (no modulo: the TI build's code had a programming-key byte pair) */
}

/* end of block: per-component totals (COLD: keeps the L2 hot path small) */
COLD static void stack_scan_step(void);
static void px_tick(void);
static void on_data(void *ctx, int dt, const unsigned char *bits);
COLD static void cp_account(void)
{
    int j;
    for (j = 0; j < NCP; j++) { cp_sum[j] += cp_blk[j]; if (cp_blk[j] > cp_max[j]) cp_max[j] = cp_blk[j]; cp_blk[j] = 0; }
    walk_tick();                                     /* every block (here: keeps the call out of the L2 hot path) */
    px_tick();
    stack_scan_step();
    crc_pump();
    hs_tick();
    trm_pcm_put();
}

#ifdef DBG_LOAD
/* debug: DSP load for the ARM (tools read it), words 20.. of the pager line at 0x80001190, once a second, from 20 s
   after boot: "LOAD", worst block, worst POCSAG part, longest block interval (cycles, a block is 139205), longest run
   of late blocks (> 1.05 x) << 16 | longest run of blocks with the stock's mailbox busy flag set, late blocks, then
   the last second's mean per block: all, POCSAG */
COLD __attribute__((noinline)) static void load_meas(uint32_t t0, uint32_t dt, uint32_t pg)
{
    static uint32_t last, mx, mxpg, mxiv, run, mxrun, brun, mxbrun, late, sum, sumpg, n;
    volatile uint32_t *o = (volatile uint32_t *)0x80001190u;
    uint32_t iv = t0 - last;
    int i;
    last = t0;
    if (blocks < 40000u) {
        mx = mxpg = mxiv = run = mxrun = brun = mxbrun = late = sum = sumpg = n = 0;
        return;
    }
    if (dt > mx) mx = dt;
    if (pg > mxpg) mxpg = pg;
    if (iv > mxiv) mxiv = iv;
    if (iv > 146165u) { late++; if (++run > mxrun) mxrun = run; } else run = 0;
    if (*(volatile uint32_t *)0x11833870u) { if (++brun > mxbrun) mxbrun = brun; } else brun = 0;
    sum += dt >> 4; sumpg += pg >> 4;
    if (++n < 2048u) return;
    o[1] = mx; o[2] = mxpg; o[3] = mxiv;
    o[4] = (mxrun > 0xFFFFu ? 0xFFFFu : mxrun) << 16 | (mxbrun > 0xFFFFu ? 0xFFFFu : mxbrun);
    o[5] = late; o[6] = sum >> 7; o[7] = sumpg >> 7;
    o[0] = 0x4C4F4144u;
    *(volatile uint32_t *)0x01844040u = 0x80001180u; *(volatile uint32_t *)0x01844044u = 16;
    for (i = 0; i < 10000 && *(volatile uint32_t *)0x01844044u; i++) ;
    sum = sumpg = n = 0;
}
#endif

#ifdef DBG_PROF
/* debug build (make dsp DSP_DBG=-DDBG_PROF): cycles per block of the parts outside the profile's total:
   0 inj_update, 1 ann_poll, 2 tail after the total (cp_account .. packet bits), 3 head before t0
   (m17_call_update, m17_tx_hold), 4 the whole d74_process (entry to return) */
static uint32_t prof_entry, prof_sum[5], prof_max[5];
#define PROF_ACC(i, d) do { uint32_t d_ = (d); prof_sum[i] += d_; if (d_ > prof_max[i]) prof_max[i] = d_; } while (0)
#endif

#ifdef DBG_FECBENCH
/* measurement build (make dsp FEC=1 FECBENCH=1): the error correction's worst case per step, run while no digital signal
   is there and nothing is sent, one step every 128 ms, so mostly with cold caches as in use. Status words 0xA5000080 + step:
   last, worst, runs << 8 | step */
#define FB_N 11
static uint32_t tx_last_tsc;
uint32_t ysf_bench(const ysf_rx_t *y, int c, uint32_t (*tsc)(void));
uint32_t p25_bench(int c, uint32_t (*tsc)(void));
uint32_t dmr_bench(int c, uint32_t (*tsc)(void));
static uint32_t fb_last[FB_N] DDRBSS, fb_max[FB_N] DDRBSS, fb_n[FB_N] DDRBSS;
static uint32_t fb_asleep DDRBSS, fb_flat[2] DDRBSS;
/* why a receiver stands still (YSF silent until a power cycle, 2026-12-31): 0xA500008F every 2 s: blocks since the DSP's start;
   blocks asleep (battery saver) | flag now << 16 | receivers held now << 17; blocks with a flat input (squelched) A | B << 16 of the last 2 s */
COLD static void fb_state(int asleep, int held)
{
    int b;
    fb_asleep += (uint32_t)asleep;
    for (b = 0; b < 2; b++) if (idle_run[b] >= IDLE_BLOCKS) fb_flat[b]++;
    if (blocks % 4000u != 1900u) return;
    enqueue3(0, 0xA500008Fu, blocks, fb_asleep | (uint32_t)asleep << 16 | (uint32_t)held << 17, fb_flat[0] | fb_flat[1] << 16);
    fb_asleep = fb_flat[0] = fb_flat[1] = 0;
}
COLD static void fb_step(void)
{
    uint32_t t;
    int i;
    if (blocks & 255u || blocks < 40000u) return;     /* 20 s after boot */
    i = (int)((blocks >> 8) % FB_N);
    t = i < 5 ? ysf_bench(&ysfA, i, read_tsc) : i < 8 ? p25_bench(i - 5, read_tsc) : dmr_bench(i - 8, read_tsc);
    fb_last[i] = t; fb_n[i]++;
    if (t > fb_max[i]) fb_max[i] = t;
    enqueue3(0, 0xA5000080u + (uint32_t)i, fb_last[i], fb_max[i], fb_n[i] << 8 | (uint32_t)i);
}
#endif

/* stack high-water mark: the lowest word that lost its fill. Swept 16 words per block (cp_account) instead of all
   at once in the status tick: the whole scan read ~1800 words of DDR in one block (60-74k cycles every 2 s,
   measured 2026-12-20) */
static uint32_t su_pos, su_min = STACK_WORDS;          /* initialized data */
COLD static void stack_scan_step(void)
{
    int n;
    for (n = 0; n < 16; n++, su_pos++) {
        if (su_pos >= su_min) { su_pos = 0; return; }  /* nothing lower: start the next sweep */
        if (d74_stack[su_pos] != STACK_FILL) { su_min = su_pos; su_pos = 0; return; }
    }
}
COLD static uint32_t stack_used(void) { return (STACK_WORDS - su_min) * 4u; }

/* worst YSF decode-stage cycles of both bands, /16, saturated to 16 bits */
COLD static uint32_t ysf_stage16(int st)
{
    uint32_t m = ysfA.stage_cyc_max[st] > ysfB.stage_cyc_max[st] ? ysfA.stage_cyc_max[st] : ysfB.stage_cyc_max[st];
    m >>= 4;
    return m > 0xFFFF ? 0xFFFF : m;
}

#ifdef DBG_CRASH
/* debug: crash recorder. A ring of the last events in DDR that neither the image nor init touches (the free tail of
   HIENC, 0xC20C7800), each write pushed out of the caches at once, so a radio reset leaves the record of what ran just
   before it. At the next boot it is reported over USB (0xA5000062 header, 0xA5000063 events, 4 per status period).
   Events: 1 key-up (TX kind, walk state), 3 caller-ID message (cmd, src), 4 RX block over budget (cycles, block),
   5 TX call over budget (cycles, TX block). Heartbeats: the RX hook's ms / blocks / key-ups, the TX hook's ms */
#define CR_ADDR  0xC20C7800u
#define CR_MAGIC 0xC4A5D074u
#define CR_N     32
#define CR_ARM_ADDR 0x80001C00u           /* the ARM's crash trail (src/arm/walk.c arm_trail): 52 words */
#define CR_ARM_W    52
typedef struct { uint32_t magic, boots, rx_ms, tx_ms, rx_blocks, tx_n, n, arm_ms; uint32_t ev[CR_N][4];
                 uint32_t arm[CR_ARM_W]; } crash_rec_t;
static crash_rec_t cr_prev DDRBSS;                 /* the record found at boot */
static int cr_have DDRBSS, cr_pos DDRBSS;
COLD static void cr_wb(const volatile void *p, uint32_t bytes)
{
    int i;
    *(volatile uint32_t *)0x01844000u = (uint32_t)p;              /* L2WBAR / L2WWC: also writes back L1D */
    *(volatile uint32_t *)0x01844004u = (bytes + 3u) >> 2;
    for (i = 0; i < 10000 && *(volatile uint32_t *)0x01844004u; i++) ;
}
COLD static void cr_boot(void)
{
    volatile crash_rec_t *r = (volatile crash_rec_t *)CR_ADDR;
    uint32_t b = 0;
    int i, k;
    *(volatile uint32_t *)0x01844010u = CR_ADDR; *(volatile uint32_t *)0x01844014u = sizeof(crash_rec_t) >> 2;   /* L2WIBAR / L2WIWC */
    for (i = 0; i < 10000 && *(volatile uint32_t *)0x01844014u; i++) ;
    if (r->magic == CR_MAGIC) {
        cr_have = 1; b = r->boots;
        cr_prev.boots = r->boots; cr_prev.rx_ms = r->rx_ms; cr_prev.tx_ms = r->tx_ms; cr_prev.rx_blocks = r->rx_blocks;
        cr_prev.tx_n = r->tx_n; cr_prev.n = r->n; cr_prev.arm_ms = r->arm_ms;
        for (i = 0; i < CR_N; i++) for (k = 0; k < 4; k++) cr_prev.ev[i][k] = r->ev[i][k];
        for (i = 0; i < CR_ARM_W; i++) cr_prev.arm[i] = r->arm[i];
    }
    for (i = 0; i < CR_N; i++) for (k = 0; k < 4; k++) r->ev[i][k] = 0;
    for (i = 0; i < CR_ARM_W; i++) r->arm[i] = 0;
    r->arm_ms = 0;
    r->boots = b + 1; r->rx_ms = 0; r->tx_ms = 0; r->rx_blocks = 0; r->tx_n = 0; r->n = 0;
    r->magic = CR_MAGIC;
    cr_wb(r, sizeof(crash_rec_t));
}
COLD static void cr_ev(uint32_t code, uint32_t a, uint32_t b)
{
    volatile crash_rec_t *r = (volatile crash_rec_t *)CR_ADDR;
    volatile uint32_t *e = r->ev[r->n % CR_N];
    e[0] = clk_ms; e[1] = code; e[2] = a; e[3] = b;
    r->n++;
    cr_wb(e, 16); cr_wb(&r->n, 4);
}
COLD static void cr_beat_rx(uint32_t dt)
{
    volatile crash_rec_t *r = (volatile crash_rec_t *)CR_ADDR;
    if (dt > 139205u) cr_ev(4, dt, blocks);
    if ((blocks & 31) == 0) { r->rx_ms = clk_ms; r->rx_blocks = blocks; r->tx_n = tx_n; cr_wb(&r->rx_ms, 16); }
    if ((blocks & 31) == 16) {                     /* the ARM's trail, fresh from shared RAM */
        const volatile uint32_t *a = (const volatile uint32_t *)CR_ARM_ADDR;
        int i;
        *(volatile uint32_t *)0x01844048u = CR_ARM_ADDR; *(volatile uint32_t *)0x0184404Cu = CR_ARM_W;   /* L1DIBAR */
        for (i = 0; i < 10000 && *(volatile uint32_t *)0x0184404Cu; i++) ;
        for (i = 0; i < CR_ARM_W; i++) r->arm[i] = a[i];
        r->arm_ms = clk_ms;
        cr_wb(r->arm, sizeof r->arm); cr_wb(&r->arm_ms, 4);
    }
}
COLD static void cr_beat_tx(uint32_t d)
{
    volatile crash_rec_t *r = (volatile crash_rec_t *)CR_ADDR;
    if (d > 139205u) cr_ev(5, d, tx_blocks);
    if ((tx_blocks & 31) == 0) { r->tx_ms = clk_ms; cr_wb(&r->tx_ms, 4); }
}
COLD static void cr_report(void)
{
    static int sent;
    int i;
    if (!cr_have || sent >= CR_N + 24 + 1) return;
    if (sent == 0) enqueue3(0, 0xA5000062u, cr_prev.boots, cr_prev.rx_ms | cr_prev.tx_n << 24, cr_prev.tx_ms);
    for (i = 0; i < 4 && sent < CR_N; i++, sent++) {
        const uint32_t *e = cr_prev.ev[(cr_prev.n + (uint32_t)sent) % CR_N];
        enqueue3(0, 0xA5000063u, e[0] | (uint32_t)sent << 24, e[1] << 24 | (e[2] & 0xFFFFFFu), e[3]);
    }
    if (i < 4 && sent >= CR_N && sent < CR_N + 24) {   /* then the ARM's trail, oldest first (0xA5000064) */
        uint32_t an = cr_prev.arm[1];
        for (; i < 4 && sent < CR_N + 24; i++, sent++) {
            uint32_t k = (an + (uint32_t)(sent - CR_N)) % 24u;
            enqueue3(0, 0xA5000064u, (uint32_t)(sent - CR_N) | (an & 0xFFFFFFu) << 8, cr_prev.arm[4 + 2 * k], cr_prev.arm[5 + 2 * k]);
        }
    }
    if (sent == CR_N + 24) {
        enqueue3(0, 0xA5000065u, cr_prev.arm[0], cr_prev.arm[2], cr_prev.arm_ms);
        enqueue3(0, 0xA5000062u, cr_prev.boots, cr_prev.rx_ms | cr_prev.tx_n << 24, cr_prev.tx_ms);
        sent++;
    }
}
/* the same record to the ARM, which appends it to /KENWOOD/TH-D74/0XD74/CRASH.LOG (src/arm/sdlook.c): class 0 cmd
   0x68 {kind, index, 0, 0, three u32 LE}: kind 0 header (boot #, RX alive ms, TX alive ms), 4 header 2 (key-ups,
   ARM handler calls, ARM trail copied at ms), 1 event (ms, code << 24 | a, b), 2 ARM trail entry (index, word, b),
   3 end. From 20 s after boot (the card is mounted by then), one message per quiet IPC slot (ann_poll) */
COLD static int mb_send(uint8_t cmd, const uint8_t *payload, int len);
static int cr_sd_pos DDRBSS;
COLD static int cr_sd_busy(void) { return cr_have && cr_sd_pos <= CR_N + 24 + 2 && clk_ms > 20000u; }
/* slot idx of the SD report: 0 header, 1 header 2, 2.. events, 2+CR_N.. ARM trail, then the end mark; 1 = nothing to send */
COLD static int cr_sd_empty(int idx)
{
    if (idx >= 2 && idx < 2 + CR_N) {
        const uint32_t *e = cr_prev.ev[(cr_prev.n + (uint32_t)(idx - 2)) % CR_N];
        return e[1] < 1u || e[1] > 5u || e[1] == 2u;   /* unused slot, or garbage (a bit flipped in DDR while off) */
    }
    if (idx >= 2 + CR_N && idx < 2 + CR_N + 24)
        return cr_prev.arm[0] != 0x4C415254u || !cr_prev.arm[4 + 2 * ((cr_prev.arm[1] + (uint32_t)(idx - 2 - CR_N)) % 24u)];
    return 0;
}
/* a skip loop and an if chain on purpose, no for(;;) with continue: that form was once compiled without the idx == 1
   and event branches (CRASH.LOG showed every slot as an ARM trail entry, 2026-12-21) */
COLD static void cr_sd_send(void)
{
    uint8_t m[16];
    uint32_t w[3] = {0, 0, 0};
    int i, kind, idx = cr_sd_pos;
    while (cr_sd_empty(idx)) idx++;
    if (idx == 0) {
        kind = 0; w[0] = cr_prev.boots; w[1] = cr_prev.rx_ms; w[2] = cr_prev.tx_ms;
    } else if (idx == 1) {
        kind = 4; w[0] = cr_prev.tx_n; w[1] = cr_prev.arm[0] == 0x4C415254u ? cr_prev.arm[2] : 0; w[2] = cr_prev.arm_ms;
    } else if (idx < 2 + CR_N) {
        const uint32_t *e = cr_prev.ev[(cr_prev.n + (uint32_t)(idx - 2)) % CR_N];
        kind = 1; w[0] = e[0]; w[1] = e[1] << 24 | (e[2] & 0xFFFFFFu); w[2] = e[3];
    } else if (idx < 2 + CR_N + 24) {
        uint32_t k = (cr_prev.arm[1] + (uint32_t)(idx - 2 - CR_N)) % 24u;
        kind = 2; w[0] = (uint32_t)(idx - 2 - CR_N); w[1] = cr_prev.arm[4 + 2 * k]; w[2] = cr_prev.arm[5 + 2 * k];
    } else {
        kind = 3; w[0] = cr_prev.boots;
    }
    m[0] = (uint8_t)kind; m[1] = (uint8_t)idx; m[2] = 0; m[3] = 0;
    for (i = 0; i < 12; i++) m[4 + i] = (uint8_t)(w[i >> 2] >> (8 * (i & 3)));
    if (mb_send(0x68, m, 16)) cr_sd_pos = kind == 3 ? CR_N + 24 + 3 : idx + 1;
}
#define CR_EV(c, a, b) cr_ev(c, a, b)
#else
#define CR_EV(c, a, b) ((void)0)
#endif

COLD static void status_tick(uint32_t t0, int presA, int presB)
{
    uint32_t k = blocks / STATUS_EVERY;
    if (k % 4 == 0) {
        enqueue3(2, rxA.n_sync_voice + rxB.n_sync_voice, rxA.n_voice_bursts + rxB.n_voice_bursts, cyc_sum / STATUS_EVERY, cyc_max);
        enqueue3(3, t0 - tsc_mark, rxA.n_sync_data + rxB.n_sync_data, rxA.n_frames + rxB.n_frames,
                 ysf_stage16(0) | (ysf_stage16(1) << 16));
        enqueue3(4, voc_stats.frames_in, voc_stats.frames_prepared, voc_stats.underruns, voc_stats.prep_cycles_max);
        enqueue3(5, voc_stats.errs2_sum, voc_stats.frames_silent, stack_used(), voc_stats.setup_cycles_max);
        enqueue3(7, (uint32_t)(spk_gain * 65536.0f), (uint32_t)fsqrt(e_af > 0 ? e_af : 0), (uint32_t)fsqrt(e_det > 0 ? e_det : 0),
                 ysf_stage16(2) | ((ann_sent & 0xFFFF) << 16));
        enqueue3(8, rxA.n_sync_voice, rxA.n_sync_data, rxA.n_voice_bursts,
                 (uint32_t)(owner + 1) | ((uint32_t)presA << 4) | ((uint32_t)presB << 5));
        enqueue3(9, rxB.n_sync_voice, rxB.n_sync_data, rxB.n_voice_bursts,
                 (rxA.n_pol_flips & 0xFF) | ((rxB.n_pol_flips & 0xFF) << 8) | ((uint32_t)(rxA.pol < 0) << 16) | ((uint32_t)(rxB.pol < 0) << 17));
        /* type 10: avg cycles/block rx A, rx B, voc_block; extra = avg txpack
           type 11: max cycles rx A, rx B, voc_block; extra = max txpack
           type 12: worst burst-decode cycles A, B; extra 0 */
#ifdef DBG_USB_SPK
        /* type 0 / 0xA50000F0: txpack calls, blocks with 0 | >1 packs << 16, voice blocks lost | packs without voice << 16 */
        enqueue3(0, 0xA50000F0u, dbg_tp_calls, (dbg_tp_zero & 0xFFFF) | (dbg_tp_multi << 16),
                 (dbg_valid_lost & 0xFFFF) | (dbg_valid_miss << 16));
#endif

#ifdef DBG_CLICK
        {   /* debug: does the speaker gain jump? open-flag toggles, source switches, largest block-to-block ratio */
            enqueue3(0, 0xA50000EBu, dbg_toggles, dbg_jumps, (uint32_t)(dbg_maxratio * 1000.0f));
            dbg_maxratio = 1.0f;
        }
#endif
        if (agc_on) {   /* type 0 / 0xA50000E0..E1: speech AGC (menu 650), see agc_stats() */
            uint32_t w[6];
            agc_stats(w);
            enqueue3(0, 0xA50000E0u, w[0], w[1], w[2]);
            enqueue3(0, 0xA50000E1u, w[3], w[4], w[5]);
        }
        enqueue3(10, pr_sum[0] / STATUS_EVERY, pr_sum[1] / STATUS_EVERY, pr_sum[2] / STATUS_EVERY, pr_sum[3] / STATUS_EVERY);
        /* type 0 / 0xA5000028: mean cycles per block (both bands): front end, YSF, M17
           type 0 / 0xA5000029: mean NXDN, POCSAG, total (all of d74_process)
           type 0 / 0xA500002A: worst block >> 4, 16 bits each: front end | YSF, M17 | NXDN, POCSAG | total */
        enqueue3(0, 0xA5000028u, cp_sum[0] / STATUS_EVERY, cp_sum[1] / STATUS_EVERY, cp_sum[2] / STATUS_EVERY);
        /* type 0 / 0xA5000030: receive modes: mode A | mode B << 8 | stock D-STAR on << 16 | muted << 17
           | mute onsets (6) << 18 | changes << 24,
           stock D-STAR receiver calls run, skipped */
        enqueue3(0, 0xA5000030u, (uint32_t)rxm[0] | (uint32_t)rxm[1] << 8 | (uint32_t)(dstar_ok[0] | dstar_ok[1] << 1) << 16 | (uint32_t)spk_mute << 17 | (n_mute_on & 0x3F) << 18 | (n_rxm_change & 0xFF) << 24,
                 n_dstar_run, n_dstar_skip);
    }
    /* the batch is spread over the four 0.5 s ticks: in one block it made that block ~0.15 ms late (a click from the
       speaker every 2 s) and overflowed the 24-packet queue */
    if (k % 4 == 1) {
        m17_tx_status();
        /* type 0 / 0xA500002B (band A) / 2C (band B): M17 receiver state: n_str | n_drop << 16, n_lich_bad | n_end << 16,
           n_fly (12) | n_late (8) << 12 | stage (3) << 20 | ready << 23 | active << 24 | in_call << 25 | fly_ok << 26
           | (call band + 1) (2) << 27 | m17 call changes (3) << 29 */
        {
            int bb;
            for (bb = 0; bb < 2; bb++) {
                const m17_rx_t *m = m17s[bb];
                enqueue3(0, 0xA500002Bu + (uint32_t)bb, (m->n_str & 0xFFFF) | m->n_drop << 16, (m->n_lich_bad & 0xFFFF) | m->n_end << 16,
                         (m->n_fly & 0xFFF) | (m->n_late & 0xFF) << 12 | (uint32_t)(m->stage & 7) << 20 | (uint32_t)(m->ready & 1) << 23
                         | (uint32_t)(m->active & 1) << 24 | (uint32_t)(m->in_call & 1) << 25 | (uint32_t)(m->fly_ok & 1) << 26
                         | (uint32_t)((m17b_prev + 1) & 3) << 27 | (m17_changes & 7) << 29);
            }
        }
        enqueue3(0, 0xA5000029u, cp_sum[3] / STATUS_EVERY, cp_sum[4] / STATUS_EVERY, cyc_sum / STATUS_EVERY);
        enqueue3(0, 0xA500002Au, (cp_max[0] >> 4 & 0xFFFF) | (cp_max[1] >> 4) << 16, (cp_max[2] >> 4 & 0xFFFF) | (cp_max[3] >> 4) << 16,
                 (cp_max[4] >> 4 & 0xFFFF) | (cyc_max >> 4) << 16);
        enqueue3(11, pr_max[0], pr_max[1], pr_max[2], pr_max[3]);
        enqueue3(12, rxA.dec_cyc_max, rxB.dec_cyc_max, n_skipped[0], n_skipped[1]);
        /* type 14: last LC band A: src, dst, flco|fid<<8|dt<<16; extra = count | ok/bad in type 15
           type 15: same for band B */
        enqueue3(14, lc_src[0], lc_dst[0], lc_info[0], lc_count[0] | (ann_sent << 16) | (ann_busy << 24));
        /* type 15 extra: LC count B (8 bits) | caller-ID state: pending<<8, shown<<9, cmd-0x5A<<10 (2 bits),
           ipc_quiet (sat. 255)<<16, stock IPC messages in the last 2 s / 16 (sat. 255)<<24 */
        enqueue3(15, lc_src[1], lc_dst[1], lc_info[1],
                 (lc_count[1] & 0xFF) | ((uint32_t)(ann_pending != 0) << 8) | ((uint32_t)(ann_shown != 0) << 9)
                 | ((uint32_t)((ann_cmd - 0x5A) & 3) << 10) | ((ipc_quiet > 255 ? 255u : ipc_quiet) << 16)
                 | (((ipc_changes >> 4) > 255 ? 255u : (ipc_changes >> 4)) << 24));
        ipc_changes = 0;
#ifndef HOST
        {   /* type 0: ARM caller-ID debug record @0x80001F00 (written by src/arm/callerid.c) */
            volatile uint32_t *dbg = (volatile uint32_t *)0x80001F00u;
            volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
            int w;
            *l1dibar = 0x80001F00u; *l1diwc = 16;          /* invalidate the 64 B in L1D */
            for (w = 0; w < 10000 && *l1diwc; w++) ;
            if (dbg[0] == 0xC1D0DB60u) {
                enqueue3(0, dbg[1], dbg[2], dbg[3], dbg[4]);
                enqueue3(0, 0xA5000001u, dbg[5], dbg[6], dbg[7]);   /* HW snapshot: GPIO OUT_DATA 0-2 */
                enqueue3(0, 0xA5000002u, dbg[8], dbg[9], dbg[10]);  /* GPIO OUT_DATA 3-4, T2 TCR */
                enqueue3(0, 0xA5000003u, dbg[11], dbg[12], 0);      /* T3 TCR, caller-ID end-message diag */
                enqueue3(0, 0xA500000Fu, dbg[13], dbg[14], dbg[15]); /* ARM AF_DEBUG: speaker-path changes */
            } else enqueue3(0, 0xFFFFFFFFu, dbg[0], 0, 0);
        }
#endif
    }
    if (k % 4 == 2) {
        /* type 0 / 0xA5000020: NXDN syncs A|B<<16, LICH ok A|B<<16, SACCH ok | voice frames << 16 (both bands)
           type 0 / 0xA5000021: last call src | dst << 16, FACCH ok | bad << 16, worst stage cycles >> 4 */
        enqueue3(0, 0xA5000022u, (uint32_t)nxdn_on | (uint32_t)pocsag_on << 1 | (uint32_t)m17_on << 2, 0, 0);
        /* type 0 / 0xA5000024: M17 syncs A|B<<16, LSF ok | LICH ok << 16 (both bands), Codec2 frames in | decoded << 16
           type 0 / 0xA5000025: Codec2 underruns | drops << 16, worst M17 decode stage >> 4, c2_mode */
#ifdef DBG_M17_LSF
        {   /* type 0 / 0xA5000016..17: band B's last LSF: type, meta[14], src[6] (raw bytes, big-endian words) */
            const uint8_t *l = (const uint8_t *)&m17B.lsf;
#define BE4(p) ((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | (uint32_t)(p)[2] << 8 | (p)[3])
            enqueue3(0, 0xA5000016u, (uint32_t)l[12] << 24 | (uint32_t)l[13] << 16 | (uint32_t)l[14] << 8 | l[15],
                     BE4(l + 16), BE4(l + 20));
            enqueue3(0, 0xA5000017u, BE4(l + 24), (uint32_t)l[28] << 24 | (uint32_t)l[29] << 16 | (uint32_t)l[6] << 8 | l[7],
                     BE4(l + 8));
#undef BE4
        }
#endif
        enqueue3(0, 0xA5000024u, (m17A.n_sync & 0xFFFF) | (m17B.n_sync << 16),
                 ((m17A.n_lsf_ok + m17B.n_lsf_ok) & 0xFFFF) | ((m17A.n_lich_ok + m17B.n_lich_ok) << 16),
                 c2d ? (c2s_stat(c2d, 0) & 0xFFFF) | (c2s_stat(c2d, 1) << 16) : 0xFFFFFFFFu);
        enqueue3(0, 0xA5000025u, c2d ? (c2s_stat(c2d, 2) & 0xFFFF) | (c2s_stat(c2d, 3) << 16) : 0,
                 (m17A.dec_cyc_max > m17B.dec_cyc_max ? m17A.dec_cyc_max : m17B.dec_cyc_max) >> 4, (uint32_t)c2_mode);
        /* type 0 / 0xA5000026 / 27: Codec2 worst cycles per stage kind (c2s_stage_kind) >> 4, 16 bits each:
           kinds 0|1, 2|3, 4|5; then 6|7, 8|9, mean | (stages run & 0xFFFF) */
        enqueue3(0, 0xA5000026u, (c2_cyc_max[0] >> 4 & 0xFFFF) | (c2_cyc_max[1] >> 4) << 16,
                 (c2_cyc_max[2] >> 4 & 0xFFFF) | (c2_cyc_max[3] >> 4) << 16, (c2_cyc_max[4] >> 4 & 0xFFFF) | (c2_cyc_max[5] >> 4) << 16);
        enqueue3(0, 0xA5000027u, (c2_cyc_max[6] >> 4 & 0xFFFF) | (c2_cyc_max[7] >> 4) << 16,
                 (c2_cyc_max[8] >> 4 & 0xFFFF) | (c2_cyc_max[9] >> 4) << 16,
                 ((c2_cyc_n ? c2_cyc_sum / c2_cyc_n : 0) >> 4 & 0xFFFF) | (c2_cyc_n & 0xFFFF) << 16);
        /* type 0 / 0xA5000023: POCSAG syncs (all rates) A | B << 16, codewords | uncorrectable << 16 (both bands),
           pages decoded | dropped (queue full) << 16 | chunks sent << 24 */
        {
            uint32_t sa = 0, sb = 0, cw = 0, bad = 0; int k;
            for (k = 0; k < POCSAG_NRATES; k++) {
                sa += pgA.sl[k].n_sync; sb += pgB.sl[k].n_sync;
                cw += pgA.sl[k].n_cw + pgB.sl[k].n_cw; bad += pgA.sl[k].n_bad + pgB.sl[k].n_bad;
            }
            enqueue3(0, 0xA5000023u, (sa & 0xFFFF) | sb << 16, (cw & 0xFFFF) | bad << 16,
                     (pg_pages & 0xFFFF) | (pg_dropped & 0xFF) << 16 | (pg_chunks & 0xFF) << 24);
        }
        enqueue3(0, 0xA5000020u, (nxA.n_sync & 0xFFFF) | (nxB.n_sync << 16), (nxA.n_lich_ok & 0xFFFF) | (nxB.n_lich_ok << 16),
                 ((nxA.n_sacch_ok + nxB.n_sacch_ok) & 0xFFFF) | ((nxA.n_vframes + nxB.n_vframes) << 16));
        {
            nxdn_rx_t *nl = nxB.n_hdr + nxB.n_late > 0 ? &nxB : &nxA;
            uint32_t m = (nxA.dec_cyc_max > nxB.dec_cyc_max ? nxA.dec_cyc_max : nxB.dec_cyc_max) >> 4;
            enqueue3(0, 0xA5000021u, (nl->src & 0xFFFF) | (nl->dst << 16),
                     ((nxA.n_facch_ok + nxB.n_facch_ok) & 0xFFFF) | ((nxA.n_facch_bad + nxB.n_facch_bad) << 16), m);
        }
        enqueue3(6, ysfA.n_sync | (ysfB.n_sync << 16), ysfA.n_fich_ok | (ysfB.n_fich_ok << 16),
                 ysfA.n_fich_bad | (ysfB.n_fich_bad << 16),
                 ((ysfA.n_vframes + ysfB.n_vframes) & 0xFFFF) | ((ysfA.n_fly + ysfB.n_fly) << 16));
        {
            ysf_rx_t *yl = ysfB.have_src ? &ysfB : &ysfA;
            if (yl->have_src) {
                const uint8_t *c = (const uint8_t *)yl->src;
                enqueue3(1, ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | c[3],
                         ((uint32_t)c[4] << 24) | ((uint32_t)c[5] << 16) | ((uint32_t)c[6] << 8) | c[7],
                         ((uint32_t)c[8] << 24) | ((uint32_t)c[9] << 16) | ((uint32_t)(yl == &ysfB) << 8) | (uint32_t)yl->dgid,
                         (uint32_t)yl->fi | ((uint32_t)yl->dt << 8) | ((uint32_t)yl->fn << 16) | ((yl->n_csd_ok & 0xFF) << 24));
            }
        }
    }
    if (k % 4 == 3) {
        /* type 0 / 0xA5000004: DMR TX: transmissions seen | sweep setting << 16, blocks in the last TX,
           peak |stock FM modulator sample| in the last TX, DMR bursts sent in the last TX */
        enqueue3(0, 0xA5000004u, tx_n | ((uint32_t)(tx_setting & 0xFF) << 16) | ((uint32_t)tx_dv << 24) | ((uint32_t)(tx_pol < 0) << 25),
                 (tx_blocks & 0xFFFF) | ((tx_amp_used >> 2) << 16), (tx_peak & 0xFFFF) | (tx_bursts << 16));
        /* type 0 / 0xA5000005: modulator gain stage 0x11826870 (u16 shift | s16 gain << 16) seen in the last TX,
           DMR samples clamped (wrap-around guard), clamp limit | peak DMR sample << 16 */
        enqueue3(0, 0xA5000005u, tx_gs, tx_clamped, ((uint32_t)tx_dc & 0xFFFF) | (tx_dmr_peak << 16));
        /* type 0 / 0xA5000006: PTT release seen (stock DV flag) at block tx_rel of tx_blocks; 30 ms units and
           bursts started after the release (terminators need 2 units) */
        enqueue3(0, 0xA5000006u, tx_rel, tx_blocks, tx_after);
#ifdef DBG_TXCYC
        /* type 0 / 0xA500001A: last DMR call: TX hook calls after DMR start; their time in cycles >> 4; longest gap */
        enqueue3(0, 0xA500001Au, txs_blk, txs_cyc16, txs_gap16);
#endif
        /* type 0 / 0xA5000010: slot placement of the last key-up: mode (0 wake, 1 downlink) | calib index << 8 |
           pre symbols << 16; downlink age (TSC ticks); downlink TACTs ok | bad << 16 (the band it phased against) */
        enqueue3(0, 0xA5000010u, tx_al_mode | tx_al_pre << 16, tx_al_age,
                 (rxs[tx_al_b]->n_cach_ok & 0xFFFF) | rxs[tx_al_b]->n_cach_bad << 16);
        enqueue3(0, 0xA5000011u, tx_al_blk, 0, 0);   /* ms since boot at the last DMR start */
#ifdef DBG_CRASH
        cr_report();
#endif
#ifdef DBG_ANN
        enqueue3(0, 0xA5000061u, ann_held, ann_sent, (uint32_t)ann_shown | (uint32_t)ann_band << 8);
#endif
#ifdef TX_FINDUR
        enqueue3(0, 0xA500000Cu, ur_hit[0], ur_hit[1], ur_hit[2]);
        enqueue3(0, 0xA500000Du, ur_hit[3], ur_hit[4], ur_hit[5]);
        enqueue3(0, 0xA500000Eu, ur_hit[6], ur_hit[7], ur_hit[8] | (ur_n << 28));
#endif
#ifdef DMR_XCODE
        /* type 0 / 0xA5000007: P25 TX, worst IMBE stage cycles >> 4: 0, quantize, history update << 16
           type 0 / 0xA5000008: frames into the TX voice FIFO, FIFO underruns, oldest-frame drops */
        enqueue3(0, 0xA5000007u, 0, (ienc_cyc_max[0] >> 4) & 0xFFFF, (ienc_cyc_max[1] >> 4) << 16);
        enqueue3(0, 0xA5000008u, xq_frames, xq_under, xq_drop & 0xFFFF);
        {   /* type 0 / 0xA5000050..53: direct encoder worst cycles per stage 0..23 (>>4, 16 bits each, two per word);
               0xA5000058..5B the averages; 0xA5000056: frames, input frames dropped, most steps a frame */
            uint32_t a[24]; int k;
            for (k = 0; k < 24; k++) a[k] = k < XE_STEP_KINDS ? (xe_cyc_max[k] >> 4) & 0xFFFF : 0;
            for (k = 0; k < 4; k++)
                enqueue3(0, 0xA5000050u + (uint32_t)k, a[6 * k] << 16 | a[6 * k + 1], a[6 * k + 2] << 16 | a[6 * k + 3],
                         a[6 * k + 4] << 16 | a[6 * k + 5]);
            for (k = 0; k < 24; k++) a[k] = k < XE_STEP_KINDS && xe_cyc_n[k] ? ((xe_cyc_sum[k] / xe_cyc_n[k]) >> 4) & 0xFFFF : 0;
            for (k = 0; k < 4; k++)
                enqueue3(0, 0xA5000058u + (uint32_t)k, a[6 * k] << 16 | a[6 * k + 1], a[6 * k + 2] << 16 | a[6 * k + 3],
                         a[6 * k + 4] << 16 | a[6 * k + 5]);
            enqueue3(0, 0xA5000056u, xe_frames, xe_dropped(), xe_steps_max);
        }
#ifdef DBG_XEBENCH
        {   /* type 0 / 0xA5000070: L1DCFG, L1PCFG, DDR read cycles 4 KB cold; 0x71: 4 KB warm, 16 KB warm, 32 KB warm;
               0x72: L2 4 KB */
            enqueue3(0, 0xA5000070u, *(volatile uint32_t *)0x01840040u, *(volatile uint32_t *)0x01840020u, mp_res[0]);
            enqueue3(0, 0xA5000071u, mp_res[1], mp_res[2], mp_res[3]);
            enqueue3(0, 0xA5000072u, mp_res[4], 0, 0);
        }
#endif
#ifdef XOMBE_OD_PROF
        {   /* type 0 / 0xA5000060 + k (k 16..19: 0xA5000074 + k - 16): encoder kernel k's cycles (sum >> 4) and
               calls, cumulative; 4 kernels a report */
            static int k0;
            int k;
            for (k = k0; k < k0 + 4; k++)
                enqueue3(0, (k < 16 ? 0xA5000060u : 0xA5000074u - 16u) + (uint32_t)k, od_pf_sum[k] >> 4, od_pf_n[k], 0);
            k0 = k0 + 4 >= 20 ? 0 : k0 + 4;
        }
#endif
#endif
        enqueue3(13, voc_stats.stage_max[0], voc_stats.stage_max[1], voc_stats.stage_max[2], voc_stats.setup_cycles_max);
    }
    if (k % 4 == 3) tsc_mark = t0;
#ifdef DBG_PROF
    /* type 0 / 0xA5000040: mean cycles inj_update, ann_poll, tail; 0xA5000041: their max;
       0xA5000042: head mean, head max, whole d74_process max (this 0.5 s window) */
    enqueue3(0, 0xA5000040u, prof_sum[0] / STATUS_EVERY, prof_sum[1] / STATUS_EVERY, prof_sum[2] / STATUS_EVERY);
    enqueue3(0, 0xA5000041u, prof_max[0], prof_max[1], prof_max[2]);
    enqueue3(0, 0xA5000042u, prof_sum[3] / STATUS_EVERY, prof_max[3], prof_max[4]);
    { int j; for (j = 0; j < 5; j++) prof_sum[j] = prof_max[j] = 0; }
#endif
    cyc_max = 0; cyc_sum = 0;
    { int j; for (j = 0; j < 4; j++) { pr_sum[j] = 0; pr_max[j] = 0; } for (j = 0; j < NCP; j++) cp_sum[j] = cp_max[j] = 0; }
}

/* DMR timeslot lock: on a repeater's downlink the two slots' bursts lie 30 ms apart on a 60 ms grid. The vocoder
   follows one slot, the first heard, until it has been quiet for HOLD_BLOCKS; the other slot's voice and LCs are
   dropped meanwhile (both at once played as one stream, 30 ms of each in turn). Terminal-mode bursts carry no time:
   no lock there */
#define SLOT_GRID 2880             /* 60 ms in samples */
#define SLOT_TOL  400              /* timing spread of one slot's bursts, well inside the 1440 to the other */
static uint32_t vb_t[2], sl_t[2], sl_block[2];
static int vb_new[2], vb_drop[2], vb_tm[2], sl_on[2];

COLD static int same_slot(uint32_t a, uint32_t b)
{
    int32_t d = (int32_t)(a - b) % SLOT_GRID;
    if (d < 0) d += SLOT_GRID;
    return d <= SLOT_TOL || d >= SLOT_GRID - SLOT_TOL;
}

COLD static int slot_other(int band, uint32_t t)    /* 1: t lies on the other slot than the one locked */
{
    return sl_on[band] && blocks - sl_block[band] <= HOLD_BLOCKS && !same_slot(t, sl_t[band]);
}

/* DMR talkgroup filter (menu 651 "TG Filter", the band's UR call a group call "TGnnn"; 0 = monitor: all calls):
   each slot's last LC (header, embedded or terminator), kept while that slot is active; a voice burst plays only when
   its slot carries a group call to that TG (a late entry stays muted until the embedded LC, <= 720 ms) */
typedef struct { uint32_t t, blk, dst, src; int flco, so; } slot_lc_t;
static slot_lc_t slot_lc[2][2];

COLD static slot_lc_t *slot_lc_find(int band, uint32_t t)
{
    int i;
    for (i = 0; i < 2; i++) {
        slot_lc_t *r = &slot_lc[band][i];
        if (r->blk && blocks - r->blk <= HOLD_BLOCKS && same_slot(t, r->t)) return r;
    }
    return 0;
}

COLD static void slot_lc_put(int band, uint32_t t, int flco, uint32_t dst, uint32_t src, int so)
{
    slot_lc_t *r = slot_lc_find(band, t);
    if (!r) r = slot_lc[band][0].blk - slot_lc[band][1].blk > 0x7FFFFFFFu ? &slot_lc[band][0] : &slot_lc[band][1];
    r->t = t; r->blk = blocks ? blocks : 1; r->dst = dst; r->src = src; r->flco = flco; r->so = so;
}

/* timeslot filter: a burst's slot from the repeater's CACH (the last parity-checked TACT, tc 1 = TS2, on the same
   grid); without a recent one (simplex hotspot, no CACH) the slot is unknown and the filter passes */
/* timeslot (1 / 2) of the burst at sample time t from the CACH, 0 = not known */
COLD static int ts_of(int band, uint32_t t)
{
    const dmr_rx_t *r = rxs[band & 1];
    if (!r->n_cach_ok || t - r->cach_ts > 96000u) return 0;
    return same_slot(t, r->cach_ts) ? (r->cach_tc ? 2 : 1) : (r->cach_tc ? 1 : 2);
}
COLD static int ts_pass(int band, uint32_t t)
{
    const dmr_rx_t *r = rxs[band & 1];
    int ts;
    if (!rx_ts[band] || !r->n_cach_ok || t - r->cach_ts > 96000u) return 1;      /* 2 s */
    ts = same_slot(t, r->cach_ts) ? (r->cach_tc ? 2 : 1) : (r->cach_tc ? 1 : 2);
    return ts == rx_ts[band];
}

/* a call's LC passes the TG filter: the group call to that TG, or with a private-call filter a private call to or from
   that ID; with DMR OVCM on (menu 652) also any call that has OVCM (open voice channel mode, service options bit 2) */
COLD static int lc_wanted(int band, int flco, uint32_t dst, uint32_t src, int so)
{
    if (!rx_tg[band] || (rx_ovcm && (so & 0x04))) return 1;
    if (rx_pc[band]) return flco == 3 && (dst == rx_tg[band] || src == rx_tg[band] || (rx_own_id && dst == rx_own_id));
    return flco == 0 && dst == rx_tg[band];
}

COLD static int tg_pass(int band, uint32_t t)        /* 1: a burst at t may play */
{
    slot_lc_t *r;
    if (!ts_pass(band, t)) return 0;
    if (!rx_tg[band]) return 1;
    if (!(r = slot_lc_find(band, t))) return 0;
    r->t = t; r->blk = blocks ? blocks : 1;          /* the call goes on: keep its LC */
    return lc_wanted(band, r->flco, r->dst, r->src, r->so);
}

static uint32_t vc_blk[2][3] DDRBSS;            /* last voice burst per band and slot (0 = not known), filtered or not: ch_state */
COLD static void on_event(void *ctx, int kind, uint32_t t, float a, float g, float err)
{
    int band = (int)(intptr_t)ctx;
    (void)a; (void)g;
    if (kind == DMR_EV_VOICE_BURST) { burst_ok[band] = err < BURST_OK_ERR; vb_t[band] = t; vb_new[band] = 1; if (burst_ok[band]) vc_blk[band & 1][ts_of(band, t)] = blocks | 1u; }
}

COLD static void on_lc(void *ctx, int dt, int flco, int fid, uint32_t dst, uint32_t src)
{
    int band = (int)(intptr_t)ctx;
#ifdef HOST
    if (getenv("SIM_LC")) fprintf(stderr, "LC blk %u band %d dt %d flco %d src %u dst %u t %u%s\n", blocks, band, dt, flco,
                                  src, dst, rxs[band & 1]->lc_ts, slot_other(band, rxs[band & 1]->lc_ts) ? " (other slot)" : "");
#endif
    slot_lc_put(band, rxs[band & 1]->lc_ts, flco, dst, src, rxs[band & 1]->lc_so);
    if (slot_other(band, rxs[band & 1]->lc_ts)) return;
    if (!lc_wanted(band, flco, dst, src, rxs[band & 1]->lc_so)) return;  /* another TG: neither played nor shown */
    if (!ts_pass(band, rxs[band & 1]->lc_ts)) return;                  /* the other timeslot: the same */
    /* both slots busy (a repeater, a duplex hotspot): the call shown keeps the display while it lasts. Without the
       voice lock (none just after our own TX, or between overs) the two slots' LCs took turns: a new caller and a
       last-heard entry every 0.5 to 1.5 s (2026-12-21) */
    if (ann_shown && band == ann_band && (src != ann_src || dst != ann_dst)
        && (blocks - ann_last_block) <= ANN_END_GAP && !same_slot(rxs[band & 1]->lc_ts, ann_lc_t)) { ann_held++; return; }
    lc_src[band] = src; lc_dst[band] = dst;
    lc_info[band] = (uint32_t)(flco & 0x3F) | ((uint32_t)(fid & 0xFF) << 8) | ((uint32_t)dt << 16);
    lc_count[band]++;
    if (src != ann_src || dst != ann_dst || (blocks - ann_last_block) > ANN_NEW_CALL_GAP) {
        ann_payload[0] = (uint8_t)(src >> 16); ann_payload[1] = (uint8_t)(src >> 8); ann_payload[2] = (uint8_t)src;
        ann_payload[3] = (uint8_t)(dst >> 16); ann_payload[4] = (uint8_t)(dst >> 8); ann_payload[5] = (uint8_t)dst;
        ann_payload[6] = (uint8_t)(flco & 0x3F); ann_payload[7] = (uint8_t)band;
        ann_payload[8] = (uint8_t)fid; ann_payload[9] = (uint8_t)dt; ann_payload[10] = 0;
        ann_payload[11] = (uint8_t)ts_of(band, rxs[band & 1]->lc_ts);   /* timeslot, 0 = unknown */
        ann_src = src; ann_dst = dst;
        ann_cmd = 0x5A; ann_len = 12;              /* (a pending YSF / M17 announcement may have set 13 / 16) */
        ann_band = band; ann_phase = 0; ann_tick = blocks;
        ann_pending = 1;
    } else if (ann_cmd == 0x5A && band == ann_band) {   /* slot not known at the call's start, or the same caller goes on on the */
        int ts = ts_of(band, rxs[band & 1]->lc_ts);     /* other one (no voice on the shown one for 0.5 s; the same call can be on */
        uint32_t v = vc_blk[band & 1][ann_payload[11] < 3 ? ann_payload[11] : 0];      /* both): the 1.5 s repeat (ann_poll) then carries it */
        if (ts && (!ann_payload[11] || !v || blocks - v + 1u >= 1001u)) ann_payload[11] = (uint8_t)ts;
    }
    ann_last_block = blocks;
    ann_lc_t = rxs[band & 1]->lc_ts;
}

#ifndef HOST
/* Send one class-0 / cmd-0x5A message through the stock DSP->ARM mailbox
 * (0x80000080 header, 0x80000084 payload), reusing the stock L1D writeback
 * (0x1181fe00) and send routine (0x1181fde0: sequence byte, valid bit, CHIPSIG).
 * Our callers run in the 0.5 ms block Swi. The stock sender does not: it is a BIOS task (0x11806440), which writes
 * header and payload straight into the mailbox and sets the valid bit last, so the block Swi can interrupt it half way.
 * The stock's own gate (0x80003460, at the start of every block Swi) is the valid bit plus the flag below: set when it
 * starts the task on a queued message, cleared after the send. Both must be clear, else one message destroys the other. */
#define STOCK_MB_BUSY (*(volatile uint32_t *)0x11833870u)       /* DP 0x11833808 + 26 words */
typedef void (*vfn_t)(void);
/* DSP->ARM mailbox, class 0, private command (< 0x80: ignored by stock); payload <= 16 bytes (the ARM copies it
   into a 20-byte message incl. the 4-byte header). Returns 0 if the ARM has not consumed the previous message. */
COLD static int mb_send(uint8_t cmd, const uint8_t *payload, int len)
{
    volatile uint8_t *mb = (volatile uint8_t *)0x80000080u;
    volatile uint32_t *l1dwibar = (volatile uint32_t *)0x01844030u, *l1dwiwc = (volatile uint32_t *)0x01844034u;
    uint8_t b0;
    int i;
    if (STOCK_MB_BUSY) {                             /* the stock is about to write the mailbox, or doing it: next block */
#ifdef DBG_MBCOLL                                    /* count for the ARM: word 12 of the DSP's pager line (PS_ADDR + 0x40) */
        static uint32_t coll;
        *(volatile uint32_t *)0x800011B0u = 0x4D420000u | (++coll & 0xFFFFu);
        *(volatile uint32_t *)0x01844040u = 0x80001180u; *(volatile uint32_t *)0x01844044u = 16;
        for (i = 0; i < 10000 && *(volatile uint32_t *)0x01844044u; i++) ;
#endif
        return 0;
    }
    /* writeback-invalidate the mailbox's 64 bytes only, so mb[0] is read fresh. The global L1D writeback-invalidate
       used before cost ~28k cycles in the announcing block, every 1.5 s of a call (measured 2026-12-20) */
    *l1dwibar = 0x80000080u; *l1dwiwc = 16;
    for (i = 0; i < 10000 && *l1dwiwc; i++) ;
    b0 = mb[0];
    if (b0 & 0x80u) return 0;                        /* ARM has not consumed the last message */
    for (i = 0; i < len; i++) mb[4 + i] = payload[i];
    mb[0] = (uint8_t)(b0 & 0x70u);                   /* class 0, valid clear */
    mb[1] = cmd;
    mb[3] = (uint8_t)len;                            /* payload length */
    /* the mailbox's 64 bytes back to shared RAM (the stock's 0x1181fe00 writes back the whole L1D: ~25k cycles) */
    *(volatile uint32_t *)0x01844040u = 0x80000080u; *(volatile uint32_t *)0x01844044u = 16;   /* L1DWBAR / L1DWWC */
    for (i = 0; i < 10000 && *(volatile uint32_t *)0x01844044u; i++) ;
    ((vfn_t)0x1181fde0u)();                          /* stock: seq, valid bit, CHIPSIG -> ARM */
    return 1;
}

COLD static void ann_send(void)
{
    if (!mb_send(ann_cmd, ann_payload, ann_len)) { ann_busy++; return; }
    CR_EV(3, ann_cmd, (uint32_t)ann_payload[0] << 16 | (uint32_t)ann_payload[1] << 8 | ann_payload[2]);
#ifdef DBG_ANN   /* debug: every caller-ID message to the ARM (0xA5000060: cmd, band, ts, flco | src | dst) */
    enqueue3(0, 0xA5000060u, (uint32_t)ann_cmd << 24 | (uint32_t)ann_payload[7] << 16 | (uint32_t)ann_payload[11] << 8
             | ann_payload[6], (uint32_t)ann_payload[0] << 16 | (uint32_t)ann_payload[1] << 8 | ann_payload[2],
             (uint32_t)ann_payload[3] << 16 | (uint32_t)ann_payload[4] << 8 | ann_payload[5]);
#endif
    ann_len = 12;
    ann_pending = 0;
    ann_sent++;
    ann_shown = ann_cmd != 0x5C;
}

/* per block: wait until the stock IPC sender has been quiet for 1 ms, then
 * send a pending announcement; repeat it every 1.5 s while the call lasts */
/* next 16-byte chunk of the oldest queued page:
   [0] chunk index | 0x80 last; [1] band | rate << 1 | numeric << 3 | func << 4 | bad codewords << 6;
   chunk 0: [2..4] RIC (big-endian), [5] text length, [6..15] text 0..9; chunk k: [2..15] text 10 + 14 (k - 1).. */
static uint32_t pg_tick;
COLD static void pg_send(void)
{
    const pocsag_msg_t *m = &pgq[pgq_head].m;
    uint8_t c[16];
    int i, from, last, len = m->len;
    for (i = 0; i < 16; i++) c[i] = 0;
    c[1] = (uint8_t)((pgq[pgq_head].band & 1) | (m->rate & 3) << 1 | (m->numeric & 1) << 3 | (m->func & 3) << 4
                     | (m->bad ? 1 : 0) << 6);
    if (pg_chunk == 0) {
        c[2] = (uint8_t)(m->ric >> 16); c[3] = (uint8_t)(m->ric >> 8); c[4] = (uint8_t)m->ric; c[5] = (uint8_t)len;
        for (i = 0; i < 10 && i < len; i++) c[6 + i] = (uint8_t)m->text[i];
        last = len <= 10;
    } else {
        from = 10 + 14 * (pg_chunk - 1);
        for (i = 0; i < 14 && from + i < len; i++) c[2 + i] = (uint8_t)m->text[from + i];
        last = from + 14 >= len;
    }
    c[0] = (uint8_t)(pg_chunk | (last ? 0x80 : 0));
    pg_tick = blocks;
    if (!mb_send(0x5E, c, 16)) return;
    pg_chunks++;
    if (last) { pg_chunk = 0; pgq_head = (pgq_head + 1) % PGQ; } else pg_chunk++;
}

static int dr_pending(void);                   /* received DMR data for the ARM */
static void dr_send(void);
static void tick_send(void);
static int tick_due(void);                     /* the ARM asked to be called */
COLD static void ann_poll(int present)
{
    uint8_t sq = *(volatile uint8_t *)0x8000CA60u;
    if (sq != ipc_seq_seen) { ipc_seq_seen = sq; ipc_quiet = 0; ipc_changes++; } else if (ipc_quiet < 1000000) ipc_quiet++;
    if (!ann_pending) ann_free_block = blocks;
    if (!ann_pending && ann_cmd == 0x5A && ann_src && present && (blocks - ann_tick) >= ANN_REPEAT) {
        ann_payload[10] = ++ann_phase;
        ann_tick = blocks;
        ann_pending = 1;
    }
    if (!ann_pending && ann_shown && (blocks - ann_last_block) > ANN_END_GAP
        && (blocks - last_frame[ann_band]) > ANN_END_GAP) {
        int i;
        for (i = 0; i < 12; i++) ann_payload[i] = 0;
        for (i = 0; i < 10; i++) ann_call[i] = 0;
        ann_payload[0] = (uint8_t)ann_band;
        ann_cmd = 0x5C;                              /* call ended: ARM erases the pop-up */
        ann_src = 0; ann_dst = 0;                    /* the same caller re-announces */
        ann_pending = 1;
    }
    if (ann_pending && (ipc_quiet >= 2 || (blocks - ann_free_block) > ANN_FORCE)) ann_send();
    else if (!ann_pending && pgq_head != pgq_tail && (ipc_quiet >= 2 || (blocks - pg_tick) > ANN_FORCE)) pg_send();
    else if (dr_pending() && ipc_quiet >= 2) dr_send();
    else if (tick_due() && ipc_quiet >= 2) tick_send();
#ifdef DBG_CRASH
    else if (!ann_pending && ipc_quiet >= 2 && cr_sd_busy()) cr_sd_send();
#endif
}
#endif

#ifdef DBG_RXTAP
/* debug: every received DMR voice frame in the first 4 s after our own TX ended (0xAE: band, frame, pushed to the
   vocoder, ms since our TX ended, seq; the 96 fr bits) - what plays right after the PTT is released */
COLD static void rx_tap(int band, int frame, int pushed, char fr[4][24])
{
    static uint32_t seq;
    uint32_t w[3] = {0, 0, 0}, dt;
    int i;
    if (!own_ok) return;
    dt = clk_ms - own_end_ms;
    if (dt >= 4000) return;
    for (i = 0; i < 96; i++) if (((char *)fr)[i] & 1) w[i >> 5] |= 0x80000000u >> (i & 31);
    enqueue3(0, 0xAE000000u | (uint32_t)(band & 1) << 23 | (uint32_t)(frame & 3) << 21 | (uint32_t)(pushed & 1) << 20
             | (dt & 0xFFF) << 8 | (seq++ & 0xFF), w[0], w[1], w[2]);
}
#define RX_TAP(b, f, p, fr) rx_tap(b, f, p, fr)
#else
#define RX_TAP(b, f, p, fr) ((void)0)
#endif
COLD static void on_voice(void *ctx, char fr[4][24], int burst, int frame)
{
    int band = (int)(intptr_t)ctx;
    (void)burst;
    if (frame == 0) {                         /* the burst's slot and call, from its event (terminal mode: none) */
        vb_tm[band] = vb_new[band];
        vb_drop[band] = vb_new[band] && (slot_other(band, vb_t[band]) || !tg_pass(band, vb_t[band]));
        vb_new[band] = 0;
    }
    if (vb_drop[band]) { RX_TAP(band, frame, 0, fr); return; }
    if (owner < 0) {
        if (!burst_ok[band]) { RX_TAP(band, frame, 0, fr); return; }   /* noise-triggered decode: don't claim */
        owner = band;
    }
    if (band != owner) { RX_TAP(band, frame, 0, fr); return; }
    if (frame == 0 && vb_tm[band]) { sl_on[band] = 1; sl_t[band] = vb_t[band]; }
    sl_block[band] = blocks;
    last_frame[band] = blocks;
    RX_TAP(band, frame, 1, fr);
    voc_push_frame(fr);
}

/* YSF: 49-bit voice parameters; same vocoder ownership rule as DMR */
COLD static void on_ysf_voice(void *ctx, const char d[49], int errs)
{
    int band = (int)(intptr_t)ctx;
    if (owner < 0) {
        if (errs) return;
        owner = band;
    }
    if (band != owner) return;
    last_frame[band] = blocks;
    voc_push_params(d, errs);
}

/* YSF callsign -> ARM display (cmd 0x5B: 10-char callsign, band, DG-ID, FICH DT: 0/2 V/D (DN), 3 VW) */
COLD static void on_ysf_call(void *ctx, int kind, const char *src, const char *dst, int dgid)
{
    int band = (int)(intptr_t)ctx, i, same = 1;
    (void)dst;
    if (!src || kind == 2) { ann_last_block = blocks; return; }
    for (i = 0; i < 10; i++) if (ann_call[i] != src[i]) same = 0;
    if (!same || ann_cmd != 0x5B || (blocks - ann_last_block) > ANN_NEW_CALL_GAP) {
        for (i = 0; i < 10; i++) { ann_call[i] = src[i]; ann_payload[i] = (uint8_t)src[i]; }
        ann_payload[10] = (uint8_t)band; ann_payload[11] = (uint8_t)dgid;
        ann_payload[12] = (uint8_t)ysfs[band & 1]->dt;
        ann_cmd = 0x5B; ann_len = 13;
        ann_src = 0; ann_dst = 0;
        ann_band = band; ann_tick = blocks;
        ann_pending = 1;
    }
    ann_last_block = blocks;
}

/* M17 call: speaker from the staged Codec2 decoder (one stage per block when no other decode stage ran) */
COLD static int c2_speaker(int busy)
{
    int active;
    if (!c2d) { c2_mode = 0; return 0; }
    if (!busy) {
        int st = c2s_stage(c2d);
        uint32_t t = read_tsc();
        if (c2s_step(c2d)) {
            t = read_tsc() - t;
            int kd = c2s_stage_kind(st);
            if (kd >= 0 && kd < 10 && t > c2_cyc_max[kd]) c2_cyc_max[kd] = t;
            c2_cyc_sum += t; c2_cyc_n++;
        }
    }
    /* frames come in pairs every 40 ms (80 blocks): the pair is lost when none came for 100 blocks; one repeat per
       20 ms after that */
    if (c2_rep < C2_REPEAT && blocks - c2_last_block >= 100u + 40u * (uint32_t)c2_rep) { c2s_push(c2d, c2_prev); c2_rep++; }
    active = c2s_render48(c2d, vocbuf, 24);
    if (!c2s_busy(c2d) && blocks - c2_last_block > HOLD_BLOCKS) c2_mode = 0;
    return active;
}

/* P25: IMBE frames (88 data bits after FEC); same vocoder ownership rule as YSF */
COLD static void on_p25_voice(void *ctx, const char d[88], int errs)
{
    int band = (int)(intptr_t)ctx;
    if (owner < 0) {
        if (errs > 5) return;
        owner = band;
    }
    if (band != owner) return;
    last_frame[band] = blocks;
    voc_push_imbe(d, errs);
}

/* YSF VW: IMBE frames as P25's */
COLD static void on_ysf_imbe(void *ctx, const char d[88], int errs) { on_p25_voice(ctx, d, errs); }

/* P25 Link Control -> ARM display (cmd 0x59: src[3] dst[3] (big-endian), LCF, band, NAC[2]) */
COLD static void on_p25_call(void *ctx, int kind, int lcf, uint32_t src, uint32_t dst, int nac)
{
    int band = (int)(intptr_t)ctx, i;
    if (kind == 2) { ann_last_block = blocks; return; }
    if (ann_cmd != 0x59 || src != ann_src || dst != ann_dst || (blocks - ann_last_block) > ANN_NEW_CALL_GAP) {
        for (i = 0; i < 12; i++) ann_payload[i] = 0;
        ann_payload[0] = (uint8_t)(src >> 16); ann_payload[1] = (uint8_t)(src >> 8); ann_payload[2] = (uint8_t)src;
        ann_payload[3] = (uint8_t)(dst >> 16); ann_payload[4] = (uint8_t)(dst >> 8); ann_payload[5] = (uint8_t)dst;
        ann_payload[6] = (uint8_t)lcf; ann_payload[7] = (uint8_t)band;
        ann_payload[8] = (uint8_t)(nac >> 8); ann_payload[9] = (uint8_t)nac;
        ann_cmd = 0x59; ann_len = 12;
        ann_src = src; ann_dst = dst;
        ann_band = band; ann_tick = blocks;
        ann_pending = 1;
    }
    ann_last_block = blocks;
}

/* M17: Codec2 3200 frames to the staged decoder; the vocoder-ownership rule picks the band */
COLD static void on_m17_voice(void *ctx, const uint8_t c2[8])
{
    int band = (int)(intptr_t)ctx;
    if (owner < 0) owner = band;
    if (band != owner) return;
    last_frame[band] = blocks;
    if (!c2d) return;
    if (!c2_mode) { c2s_reset(c2d); c2_mode = 1; }
    c2_last_block = blocks;
    c2s_push(c2d, c2);
    { int i; for (i = 0; i < 8; i++) c2_prev[i] = c2[i]; }
    c2_rep = 0;
}

/* M17 call -> ARM display (cmd 0x5F, 16 bytes: src[6] dst[6] (base-40, big-endian), band, type hi, type lo, kind) */
COLD static void on_m17_call(void *ctx, int kind, const char *src, const char *dst, uint16_t type)
{
    m17_rx_t *m = m17s[(int)(intptr_t)ctx & 1];
    int band = (int)(intptr_t)ctx, i;
    (void)src; (void)dst;
    if (kind == 2) { ann_last_block = blocks; c2_rep = C2_REPEAT; return; }   /* stream end: nothing to conceal */
    { const uint8_t *c = m17_caller(&m->lsf); for (i = 0; i < 6; i++) { ann_payload[i] = c[i]; ann_payload[6 + i] = m->lsf.dst[i]; } }
    ann_payload[12] = (uint8_t)band; ann_payload[13] = (uint8_t)(type >> 8); ann_payload[14] = (uint8_t)type;
    ann_payload[15] = (uint8_t)kind;
    ann_cmd = 0x5F; ann_len = 16;
    ann_src = 0; ann_dst = 0;
    ann_band = band; ann_tick = blocks;
    ann_pending = 1;
    ann_last_block = blocks;
}

/* NXDN: 72-bit AMBE+2 frames (same as DMR), same vocoder ownership rule */
COLD static void on_nxdn_voice(void *ctx, char fr[4][24])
{
    int band = (int)(intptr_t)ctx;
    if (owner < 0) owner = band;                  /* only frames with a valid LICH + SACCH (or on the frame grid) */
    if (band != owner) return;
    last_frame[band] = blocks;
    voc_hold_start();
    voc_push_frame(fr);
}

/* NXDN call -> ARM display (cmd 0x5D: src[2] dst[2] (big-endian), group, band, RAN, kind) */
COLD static void on_nxdn_call(void *ctx, int kind, unsigned src, unsigned dst, int grp, int ran)
{
    int band = (int)(intptr_t)ctx, i;
    if (kind == 2) { ann_last_block = blocks; return; }
    if (ann_cmd != 0x5D || src != ann_src || dst != ann_dst || (blocks - ann_last_block) > ANN_NEW_CALL_GAP) {
        for (i = 0; i < 12; i++) ann_payload[i] = 0;
        ann_payload[0] = (uint8_t)(src >> 8); ann_payload[1] = (uint8_t)src;
        ann_payload[2] = (uint8_t)(dst >> 8); ann_payload[3] = (uint8_t)dst;
        ann_payload[4] = (uint8_t)grp; ann_payload[5] = (uint8_t)band; ann_payload[6] = (uint8_t)ran; ann_payload[7] = (uint8_t)kind;
        ann_cmd = 0x5D; ann_len = 12;
        ann_src = src; ann_dst = dst;
        ann_band = band; ann_tick = blocks;
        ann_pending = 1;
    }
    ann_last_block = blocks;
}

COLD static void on_page(void *ctx, const pocsag_msg_t *m)
{
    int nt = (pgq_tail + 1) % PGQ;
#ifdef HOST
    {   extern int printf(const char *, ...);
        printf("  [hook] page band %d rate %d RIC %u: \"%s\"\n", (int)(intptr_t)ctx, m->rate, m->ric, m->text);
        pgq_head = pgq_tail;                         /* no ARM in the simulation: drain */
    }
#endif
    if (nt == pgq_head) { pg_dropped++; return; }
    pgq[pgq_tail].m = *m; pgq[pgq_tail].band = (int)(intptr_t)ctx;
    pgq_tail = nt;
    pg_pages++;
}

static void beep_reset(void);
COLD static void init_all(void)
{
#ifdef DBG_CRASH
    cr_boot();
#endif
    int i;
    for (i = 0; i < STACK_WORDS - 256; i++) d74_stack[i] = STACK_FILL;
    start_tsc();
    dl_ok[0] = dl_ok[1] = 0; dl_heard_ms[0] = dl_heard_ms[1] = 0; clk_tsc = 0; clk_acc = 0; clk_ms = 0;
    beep_reset();
    own_ts2_tsc = 0; own_end_ms = 0; own_ok = 0; own_hz = 0; ch_hz[0] = ch_hz[1] = 0;
#ifdef TX_WAKE_SWEEP
    wk_cal_n = 0;
#endif
    tx_al_mode = tx_al_age = tx_al_n = tx_al_blk = tx_al_pre = 0;
#ifdef TX_B_SWEEP
    b_cal_n = 0;
#endif
#ifdef TX_DL_SWEEP
    dl_cal_n = 0;
#endif
    voc_tsc = read_tsc;
    voc_init();
    dmr_rx_init(&rxA, on_voice, on_event, (void *)(intptr_t)0);
    dmr_rx_init(&rxB, on_voice, on_event, (void *)(intptr_t)1);
    rxA.tsc = read_tsc; rxB.tsc = read_tsc;
    rxA.lc_cb = on_lc; rxB.lc_cb = on_lc;
    rxA.data_cb = on_data; rxB.data_cb = on_data;
    aux_ysf = ysf_rx_init(&ysfA, &rxA, on_ysf_voice, on_ysf_call, (void *)(intptr_t)0);
    ysf_rx_init(&ysfB, &rxB, on_ysf_voice, on_ysf_call, (void *)(intptr_t)1);
    ysfA.imbe_cb = ysfB.imbe_cb = on_ysf_imbe;
    aux_m17 = m17_rx_init(&m17A, &rxA, on_m17_voice, on_m17_call, (void *)(intptr_t)0);
    m17_rx_init(&m17B, &rxB, on_m17_voice, on_m17_call, (void *)(intptr_t)1);
    p25_rx_init(&p25A, &rxA, on_p25_voice, on_p25_call, (void *)(intptr_t)0);
    p25_rx_init(&p25B, &rxB, on_p25_voice, on_p25_call, (void *)(intptr_t)1);
    m17A.tsc = read_tsc; m17B.tsc = read_tsc;
    c2d = c2s_create();
    ysfA.tsc = read_tsc; ysfB.tsc = read_tsc;
    nxdn_rx_init(&nxA, on_nxdn_voice, on_nxdn_call, (void *)(intptr_t)0);
    nxdn_rx_init(&nxB, on_nxdn_voice, on_nxdn_call, (void *)(intptr_t)1);
    nxA.tsc = read_tsc; nxB.tsc = read_tsc;
    pocsag_rx_init(&pgA, on_page, (void *)(intptr_t)0);
    pocsag_rx_init(&pgB, on_page, (void *)(intptr_t)1);
    pgq_head = pgq_tail = 0; pg_chunk = 0;
    rxB.pol = -1.0f;                              /* measured: band B internal channel inverted (UHF) */
    inited = 1;
}

/* the stock mixer: volume byte (set by the ARM from the knob) and per-band AF open flags */
#ifdef HOST
static uint8_t host_mix[3] = { 127, 1, 1 };     /* hook_sim: volume byte, AF open A / B */
#define VOL_BYTE   (host_mix[0])
#define AF_OPEN(b) (host_mix[1 + (b)])
#else
#define VOL_BYTE   (*(volatile uint8_t *)0x1182088Cu)
#define AF_OPEN(b) (*(volatile uint8_t *)(0x1182088Du + (b)))   /* stock mixer: 0 = that band's AF is zeroed */
#endif

/* ---------------- stock beeps on digital channels ----------------
   The stock mixer plays its beeps (key beeps, TOT, APRS, the walk's talk-permit, voice guidance) in place of the AF:
   while its tone flag is set the speaker channel is the beep alone (STOCK_TONE_ON), and
   d74_txpack leaves it untouched. beep_quiet: blocks left in which the stock AF still carries a beep, so the voice
   level (e_af in spk_override) is not tracked from it; or every key beep made the voice louder for about a second */
static uint32_t beep_quiet DDRBSS, beep_frozen DDRBSS;
#define BEEP_QUIET 400                            /* 200 ms after the beep */
#define BEEP_FREEZE_MAX 2000                      /* never freeze longer than 1 s at a stretch */
/* from init_all: the DDR (b)ss is not zeroed at boot, and a stale beep_quiet froze the voice level at 0 */
COLD static void vol_reset(void);
COLD static void beep_reset(void) { beep_quiet = 0; beep_frozen = 0; vol_reset(); }

/* ---------------- hot path (L2) ---------------- */

#if !SPK_INJECT
COLD static void mute_update(void *frame_struct)
{
    int dig_on = 0, other_on = term_call != 0, m, b;
    for (b = 0; b < 2; b++) {
        if (idle_run[b] >= IDLE_BLOCKS) continue;                    /* squelched */
        if (RXM_DIGITAL(rxm[b])) dig_on = 1; else other_on = 1;   /* TODO: an FM band with its squelch closed still
                                                counts (noise at the input), so in dual band the digital band's signal
                                                plays until our decoder takes over; AF_OPEN(b) muted band A entirely */
    }
    m = dig_on && !other_on;
    if (m && !spk_mute) n_mute_on++;
    spk_mute = m;
    if (m) {
        int32_t *ch = *(int32_t **)((char *)frame_struct + 24);
        for (b = 0; b < 24; b++) ch[b] = 0;
    }
}
#endif

/* Replaces the Swi body's call to the stock TX pack (0x11815120).
 * Frame struct +24 = speaker AF (int32 x24). +28 (modulator DAC) never touched. */
typedef void (*txpack_t)(void *frame_struct, int pingpong);

/* Speaker hand-over to the McASP TX DMA. The stock pack 0x11815120 copies the frame struct's four channels into the
   DMA buffer, 16 B per sample (word 0 = speaker, *(frame struct + 24)): half 0 at 0x118286F0, half 1 at 0x11828870,
   24 samples each; EDMA3 CC0 PaRAM set 1 reads it into McASP0. It runs after d74_process, and under decode load it
   came up to ~470 us after the block start: then the DMA was already reading that half (0.2% of the blocks, ~4 per
   second during speech, up to 13 in 0.5 s), and the first 1-6 samples played were 1 ms old: clicks and click bursts
   (2026-12-19, dbg_dma3: measured; the DSP's own output was clean). Now the speaker samples go out one block late:
   pack_out swaps the block's final samples for the previous block's, and spk_prefill writes those into the next half
   at the start of the next block, before any heavy work. The stock pack then writes the same samples again, so a
   late pack no longer changes what plays. Costs 0.5 ms of latency. */
#ifdef DBG_DMA
static uint32_t dbg_pf_skip;
#endif
static int32_t spk_dly[24] DDRBSS;
static int spk_last_pp DDRBSS, spk_dly_ok DDRBSS;
#define SPK_HALF(h) ((volatile int32_t *)((h) ? 0x11828870u : 0x118286F0u))
COLD static void pack_out(void *frame_struct, int pingpong)
{
    int32_t *ch = *(int32_t **)((char *)frame_struct + 24);
    int i;
    for (i = 0; i < 24; i++) { int32_t t = ch[i]; ch[i] = spk_dly[i]; spk_dly[i] = t; }
    spk_last_pp = pingpong != 0;
    spk_dly_ok = 1;
#if defined(DBG_DMA) && !defined(HOST)
    /* debug: is the pack late? Stock pack 0x11815120 fills half 0 = 0x118286F0..0x11828870 or half 1 =
       0x11828870..0x118289F0 (24 samples x 16 B); the McASP TX DMA (EDMA3 PaRAM set 1 SRC) must not be inside the
       half being packed. Per status window (type 0 / 0xA50000D0): late packs, worst lateness (samples already read),
       packs; 0xA50000D1: TSC from d74_process start to this pack, min / max */
    {
        static uint32_t late DDRBSS, worst DDRBSS, n DDRBSS, dmin DDRBSS, dmax DDRBSS, bad DDRBSS;
        uint32_t src = ((volatile const uint32_t *)0x01C04000u)[9], lo = pingpong ? 0x11828870u : 0x118286F0u;
        uint32_t d = read_tsc() - dbg_blk_t0;
        if (src >= lo && src < lo + 384u) {
            late++; if ((src - lo) / 16u + 1u > worst) worst = (src - lo) / 16u + 1u;
            if (((volatile int32_t *)lo)[0] != ch[0]) bad++;   /* late and not prefilled: a click */
        }
        if (n == 0 || d < dmin) dmin = d;
        if (d > dmax) dmax = d;
        n++;
        if (blocks % STATUS_EVERY == 250) {
            enqueue3(0, 0xA50000D0u, late, worst, n);
            enqueue3(0, 0xA50000D1u, dmin, dmax, dbg_pf_skip);
            enqueue3(0, 0xA50000D2u, bad, 0, 0);
            late = worst = n = bad = 0; dmax = 0;
        }
    }
#endif
#ifndef HOST
    ((txpack_t)0x11815120)(frame_struct, pingpong);
#endif
}
COLD static void spk_prefill(void);
COLD static void spk_prefill_tick(void)
{
    static uint32_t last DDRBSS;
    if (blocks == last) return;          /* now_ms also runs from the TX hooks and mid-block */
    last = blocks;
    spk_prefill();
}
/* block start (from now_ms): the kept samples into the half this block will pack, unless the DMA is already in it */
COLD static void spk_prefill(void)
{
#ifndef HOST
    int h = !spk_last_pp, i;
    uint32_t base = h ? 0x11828870u : 0x118286F0u, src = ((volatile const uint32_t *)0x01C04000u)[9];
    volatile int32_t *d = SPK_HALF(h);
    if (!spk_dly_ok) return;
    if (src >= base && src < base + 384u) {
#ifdef DBG_DMA
        dbg_pf_skip++;
#endif
        return;
    }
    for (i = 0; i < 24; i++) d[i * 4] = spk_dly[i];
#endif
}
#ifdef DBG_USB_SPK
#ifndef SPK_CAP_SHIFT
#define SPK_CAP_SHIFT 12
#endif
/* debug build: USB audio carries the final speaker AF (frame +24, after override, mute and beeps) instead of the
   stock input, one block late; and the hand-over d74_process -> d74_txpack is counted (status 0 / 0xA50000F0) */
COLD static void spk_capture(void *frame_struct, int had_valid, int pingpong)
{
    const int32_t *ch = *(int32_t **)((char *)frame_struct + 24);
    int i;
    (void)pingpong;
    for (i = 0; i < 24; i++) {                        /* top 20 bits, +24 dB: quiet passages keep their detail */
        int32_t v = ch[i] >> SPK_CAP_SHIFT;
        spk_cap[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    spk_cap_n++; dbg_tp_calls++;
    if (!had_valid && dbg_was_active) dbg_valid_miss++;   /* voice playing, but no block from d74_process for this pack */
}
#endif
/* The voice level follows the radio's volume through the stock AF energy, which needs that band's stock AF open. In DR
   mode the stock firmware keeps it shut for signals it does not take as D-STAR or FM (YSF: silent). So the volume is also
   read directly: the stock mixer's volume byte (0x1182088C, 0..192, set by the ARM from the knob), and the gain
   measured while the AF is open is learned per volume value; with the AF shut that is used, or until learned a curve
   from measurements (2026-12-20: 6 -> 0.08, 7 -> 0.093, 73 -> 49, 127 -> 395, 192 -> 600, log-linear between). */
static float vol_learn[193] DDRBSS;
static uint32_t spk_run DDRBSS;
            /* blocks of this call with the AF open (e_af settles in ~1 s) */
float m_expf(float x);
COLD static void vol_reset(void) { int i; for (i = 0; i < 193; i++) vol_learn[i] = 0.0f; }
#if !SPK_INJECT
COLD static float vol_gain(int v)
{
    static const uint8_t pv[6] = { 0, 6, 7, 73, 127, 192 };
    static const float pl[6] = { -6.0f, -1.097f, -1.032f, 1.690f, 2.597f, 2.778f };   /* log10 gain */
    int k;
    if (v > 192) v = 192;
    if (vol_learn[v] > 0.0f) return vol_learn[v];
    if (v <= 0) return 0.0f;
    for (k = 1; k < 5 && v > pv[k]; k++) ;
    return m_expf(2.302585f * (pl[k - 1] + (pl[k] - pl[k - 1]) * (float)(v - pv[k - 1]) / (float)(pv[k] - pv[k - 1])));
}
#endif

/* Stock beeps: while its tone generator runs, and 20 ms after (counter 0x11826A56), the
   stock mixer sets this flag and the speaker channel is the beep alone, AF muted (D-STAR and FM alike), at the menu's beep
   volume. d74_txpack then leaves the channel as it is, so our modes beep exactly as D-STAR does. */
#ifdef HOST
#define STOCK_TONE_ON 0
#else
#define STOCK_TONE_ON (*(volatile uint8_t *)0x11826A55u)
#endif

#if !SPK_INJECT   /* the older speaker path (SPK_INJECT 0) */
/* decoded voice (or silence) in place of the stock AF, scaled to its level. Returns 1 if the stock channel was
   overwritten */
COLD static int spk_override(void *frame_struct)
{
    if (trm_on || (term_call && trm_kind)) return 0;   /* host call of our modes: its audio goes through term_dec */
    {
        int32_t *ch = *(int32_t **)((char *)frame_struct + 24);
        float ea = 0, g;
        int i;
        for (i = 0; i < 24; i++) { float v = (float)(ch[i] >> 8); ea += v * v; }
        int open = AF_OPEN(spk_band & 1) != 0, v = VOL_BYTE;
        if (e_af < 0) { e_af = open ? ea : 0.0f; e_det = e_det_blk; agc_reset(); spk_run = 0; }   /* new call */
        spk_run = open ? spk_run + 1 : 0;
        if (agc_on) {                        /* speech AGC (menu 650), before the volume / AF scaling */
            agc_offset(voc_lvl == SPK_AMBE ? 0.0f : C2_AGC_DB);
            agc_block(vocbuf);
        }
        if (open && (!beep_quiet || beep_frozen > BEEP_FREEZE_MAX || e_af <= 0.0f)) e_af += 0.005f * (ea - e_af);
        e_det += 0.005f * (e_det_blk - e_det);
        g = e_det > 1.0f ? fsqrt(e_af / e_det) : 0.0f;
        if (v > 192) v = 192;
        if (open && g > 0.0f && !beep_quiet && spk_run > 4000)          /* 2 s open, no beep: learn */
            vol_learn[v] = vol_learn[v] > 0.0f ? vol_learn[v] + 0.01f * (g - vol_learn[v]) : g;
        if (!open) g = vol_gain(v);
#ifdef DBG_CLICK
        if (dbg_lastopen >= 0 && open != dbg_lastopen) dbg_toggles++;
        dbg_lastopen = open;
        if (dbg_lastg > 0.0f && g > 0.0f) {
            float r = g > dbg_lastg ? g / dbg_lastg : dbg_lastg / g;
            if (r > dbg_maxratio) dbg_maxratio = r;
            if (r > 1.1f) dbg_jumps++;
        }
        dbg_lastg = g;
#endif
        spk_gain = g;
        g *= 256.0f * SPK_TRIM * voc_lvl;
        {
            for (i = 0; i < 24; i++) {
                float v = (float)vocbuf[i] * g;
                if (v > 2147483000.0f) v = 2147483000.0f;
                if (v < -2147483000.0f) v = -2147483000.0f;
                ch[i] = (int32_t)v;
            }
            spk_valid = 0;
            return 1;
        }
    }
}
#endif /* !SPK_INJECT */

void d74_txpack(void *frame_struct, int pingpong)
{
    uint32_t tp = read_tsc(), dtp;
#if SPK_INJECT
    int erased = 0;
    spk_valid = 0;                                      /* the voice went into the mixer's band input (inj_update) */
#else
    int erased = 0;
    if (STOCK_TONE_ON == 1) spk_valid = 0;              /* the stock speaker channel is its beep alone: keep it, the
                                                          voice decoded meanwhile is dropped, as the stock does */
    else if (spk_valid) erased = spk_override(frame_struct);
    else {
        e_af = e_det = -1.0f;
        mute_update(frame_struct);
        erased = spk_mute;
    }
#endif
    if (STOCK_TONE_ON == 1) beep_quiet = BEEP_QUIET;
    else if (beep_quiet) beep_quiet = beep_quiet > BEEP_QUIET ? 0 : beep_quiet - 1;
    beep_frozen = beep_quiet ? beep_frozen + 1 : 0;
#ifdef DBG_USB_SPK
    spk_capture(frame_struct, erased, pingpong);
#else
    (void)erased;
#endif
    dtp = read_tsc() - tp; pr_sum[3] += dtp; if (dtp > pr_max[3]) pr_max[3] = dtp;
    pack_out(frame_struct, pingpong);
}

/* Replaces the D-STAR frame decoder call inside the stock receiver 0x1180b9e0 (callp @ 0x1180bb34:
   0x118077e0(obj+4760, sp+104, obj+28, obj+32, sp+8), made only in DV mode; returns 1 when a voice frame is out).
   It runs per band: band A's object 0x11821170, band B's 0x11823C38 (state +4760). The stock DSP has a D-STAR
   receiver and an AMBE decoder context per band and mixes both bands' voice, so with the
   ARM letting both bands into DV the radio hears D-STAR on A and B at once. A band on one of
   our digital modes skips just the decoder, which keeps the demodulator and the AF path alive (our decoded voice is
   scaled to that AF). */
typedef int (*dstar_dec_t)(void *, void *, void *, void *, void *);
int dstar_dec_a(void *st, void *out, void *p28, void *p32, void *tmp)   /* CALLP target from stock code: must stay in L2 */
{
    int b = (uintptr_t)st == 0x11823C38u + 4760u;
    if (!b && (term_call | hot_tap)) return hot_dec(st, out, p28, p32, tmp);   /* MMDVM terminal / hotspot */
    if (dstar_ok[b]) {
        n_dstar_run++;
#ifndef HOST
        {
            uint32_t t = read_tsc();
            int r = ((dstar_dec_t)0x118077e0u)(st, out, p28, p32, tmp);
            t = read_tsc() - t;
            if (t > dstar_cyc_max[b]) dstar_cyc_max[b] = t;
            if (r == 1) dstar_frames[b]++;
            return r;
        }
#endif
    } else n_dstar_skip++;
    (void)out; (void)p28; (void)p32; (void)tmp;
    return 0;
}


/* MMDVM hotspot RX: the stock receiver's single call sites for the RF header (CRC OK, A4 kind 0), end pattern (A1)
   and signal loss (A2) come here; band 0 = A. The events join our ordered queue to the host. CALLP targets must be
   in L2 (+-4 MB): the L2 entries are 4-instruction jumps (B0 is a scratch register, B3 still holds the caller's
   return address) to the C code in DDR. */
#ifndef HOST
#define L2_JUMP(name, target) \
    __asm__("    .text\n    .global " #name "\n" #name ":\n" \
            "    mvkl .s2 " #target ", b0\n    mvkh .s2 " #target ", b0\n    b .s2 b0\n    nop 5\n")
L2_JUMP(hr_hdr_w, hr_hdr_c);
L2_JUMP(hr_end_w, hr_end_c);
L2_JUMP(hr_loss_w, hr_loss_c);
#endif
COLD void hr_hdr_c(int kind, const uint8_t *h, int len, int band)
{
    if (!band && hot_mode) hr_event(1, h);
    ((void (*)(int, const void *, int, int))0x11812A00u)(kind, h, len, band);
}
COLD void hr_end_c(int band)
{
    if (!band && hot_mode) hr_event(2, 0);
    ((void (*)(int))0x1181CBE0u)(band);
}
COLD void hr_loss_c(int band)
{
    if (!band && hot_mode) hr_event(4, 0);
    ((void (*)(int))0x1181CB80u)(band);
}
/* MMDVM hotspot RX tap, band A, every block: around the stock frame decoder, catch each
   new voice frame (frame-ready u32 D+3640, cleared here first: the bit SM does not run every block; soft bits at
   *(D+3608)) and each completed slow-data word (per-superframe store D+0x8BC, index D[1718], 0 = sync) */
COLD int hot_dec(void *st, void *out, void *p28, void *p32, void *tmp)
{
    uint8_t *D = (uint8_t *)st + 200;
    uint8_t on = D[1713], n = D[1715], fr = D[1718];
    volatile uint32_t *sw = (volatile uint32_t *)(D + 0x8BC + 84 * D[1729] + 4 * fr);
    int r;
    if (term_call) return term_dec(st, out);            /* terminal playback replaces band A's receiver */
    if (!dstar_ok[0]) { n_dstar_skip++; return 0; }
    *(volatile uint32_t *)(D + 3640) = 0;
    n_dstar_run++;
    r = ((dstar_dec_t)0x118077e0u)(st, out, p28, p32, tmp);
    if (r == 1) dstar_frames[0]++;
    if (*(volatile uint32_t *)(D + 3640) == 1) hr_voice(*(const int16_t **)(D + 3608));
    if (on && D[1715] < n) hr_sd(fr, *sw, D[3]);
    return r;
}

COLD static void dump_pump(void);
#ifdef TX_TAIL
COLD static void tail_pump(void);
#endif
#ifdef TX_WATCH
COLD static void watch_pump(void);
#endif

#ifdef DBG_PERIOD
/* per new block (blocks changed since the last call: now_ms also runs from the TX hooks) */
__attribute__((noinline)) COLD static void dbg_period(uint32_t t0)
{
    static uint32_t last_blk DDRBSS;
    if (blocks == last_blk) return;
    last_blk = blocks;
    if (dbg_last_t0) {
        uint32_t per = t0 - dbg_last_t0;
        if (per > dbg_per_max) dbg_per_max = per;
        if (per < dbg_per_min) dbg_per_min = per;
        if (per > 208800u) dbg_late++;
        if (per > 417600u) dbg_late3++;
    }
    dbg_last_t0 = t0;
    if (blocks % STATUS_EVERY == 0) {
        /* type 0 / 0xA50000F1: block interval max, min, late (>1.5x) | very late (>3x) << 16 */
        enqueue3(0, 0xA50000F1u, dbg_per_max, dbg_per_min, (dbg_late & 0xFFFF) | (dbg_late3 << 16));
        dbg_per_max = 0; dbg_per_min = 0xFFFFFFFFu; dbg_late = dbg_late3 = 0;
    }
}
#endif
#ifdef DBG_XEBENCH
COLD static void xe_bench_block(void);
#endif
/* the receivers took long in this block (a sync, a page's end: usual ~22k cycles of the block's 139k): the vocoder's step,
   up to 78k, waits for the next block. It needs up to 24 of a frame's 40 blocks, so at most 12 of 40 are taken from it (8 in the long run) */
#ifndef RX_HEAVY
#define RX_HEAVY 34000u
#endif
static int rx_heavy(uint32_t cyc)
{
    static int credit;                               /* in 1/5 blocks */
    if (credit < 20) credit++;
    if (cyc <= RX_HEAVY || credit < 5) return 0;
    credit -= 5;
    return 1;
}

/* Battery saver: the stock DSP's copy of the ARM's request (handler of message 00 10). The ARM divides the clock of
   both cores by 6 only after this is 1 and is back at full speed before it is 0 again: 25k cycles per block instead
   of 150k, less than our receivers take in some blocks (39k measured, 2026-12-25). The receiver is off then anyway. */
#ifdef HOST
int sim_asleep;
#define DSP_ASLEEP() sim_asleep
#else
#define DSP_ASLEEP() (*(volatile const uint8_t *)0x118207F4u == 1u)
#endif
/* The request alone is not enough: it can stay 1 with the clock at full speed and a signal on the band (2026-12-31: YSF
   silent for 5 min while the hotspot sent 2 min of calls; a power cycle cured it). So we pause at once when it comes, the
   clock drops a moment later, but go on once STUCK_BLKS blocks came with full cycles (139205; at 1/6 about 23200). From
   there only SLOW_BLKS short blocks in a row pause again: a single one just follows a late block */
#define SLOW_CYC 100000u
#define STUCK_BLKS 200                               /* 100 ms */
#define SLOW_BLKS 3
static uint32_t blk_tsc;
static int blk_full, blk_slow;
static int dsp_asleep(void)                          /* once per block */
{
    uint32_t t = read_tsc(), iv = t - blk_tsc;
    blk_tsc = t;
    if (!DSP_ASLEEP()) { blk_full = blk_slow = 0; return 0; }
    if (iv < SLOW_CYC) { if (++blk_slow >= SLOW_BLKS) blk_full = 0; }
    else { blk_slow = 0; if (blk_full < STUCK_BLKS) blk_full++; }
    return blk_full < STUCK_BLKS;
}

int16_t *d74_process(void *ring, int16_t *src)
{
    uint32_t t0, dt;
    int16_t *out = src;
    int i, b, first, busy = 0, pres[2], active, gband = -1;
    int m17b, hold;
    (void)ring;

#ifdef DBG_PROF
    prof_entry = read_tsc();
#endif
#ifdef DBG_TXCYC
    txc_proc_t0 = read_tsc();
#endif
    if (!inited) init_all();
    m17b = m17_call_update();                         /* (also runs the MMDVM terminal host-frame stage, trm_tick;
                                                         the bands do not yield to it yet, see cyc_max) */
    hold = dsp_asleep();                              /* band_restart when it ends */
    if (m17_tx_hold()) hold = 1;
    t0 = read_tsc();
#ifdef DBG_PROF
    PROF_ACC(3, t0 - prof_entry);
#endif
    blocks++;
    now_ms();

    /* band channels -> int16 + energy */
    for (b = 0; b < 2; b++) {
        const int32_t *p = CHAN(b);
        float e = 0;
        if (!p) {
            for (i = 0; i < 24; i++) s16[b][i] = 0;
#if !SPK_INJECT
            e_band[b] = 0;
#endif
            continue;
        }
        /* polarity differs per band / frequency range: dmr_rx detects it (rx->pol) */
        {
            float sm = 0, var;
            for (i = 0; i < 24; i++) { int16_t v = (int16_t)(p[i] >> 16); s16[b][i] = v; e += (float)v * (float)v; sm += (float)v; }
            var = (e - sm * sm * (1.0f / 24.0f)) * (1.0f / 24.0f);
            if (var < IDLE_VAR) { if (idle_run[b] < 1000000) idle_run[b]++; } else idle_run[b] = 0;
        }
#if !SPK_INJECT
        e_band[b] = e;
#endif
    }
    /* run both receivers; owner first; one burst decode per block in total */
    first = owner >= 0 ? owner : 1;
    for (i = 0; i < 2; i++) {
        dmr_rx_t *r;
        b = i == 0 ? first : 1 - first;
        r = rxs[b];
        r->busy = 0;
        if ((idle_run[b] >= IDLE_BLOCKS && owner != b) || hold                /* squelched / off, our M17 TX on air, asleep */
            || (!WANT_FE(b) && !WANT_NXDN(b) && !WANT_PG(b))) {                /* or nothing of ours on this channel */
            skipping[b] = 1; n_skipped[b]++;
            pres[b] = (blocks - last_sync[b]) < HOLD_BLOCKS && nsync_seen[b] != 0;
            continue;
        }
        if (skipping[b]) band_restart(b);
        r->allow_decode = !busy && m17b < 0;
        {
            uint32_t tp = read_tsc(), dtp, tc = tp, tn;
            if (WANT_FE(b)) dmr_rx_process(r, s16[b], 24);
            if (r->cach_new && !r->cach_sure) { r->cach_new = 0; dl_heard_ms[b] = now_ms(); }      /* maybe the other timeslot: nothing to time our TX by */
            if (r->cach_new) {
                uint32_t ts = t0 - (uint32_t)((float)(r->t - r->cach_ts) * TSC_PER_SAMPLE);
                r->cach_new = 0;
                dl_last_tsc[b] = ts; dl_last_ms[b] = now_ms(); dl_ts2_tsc[b] = r->cach_tc ? ts : ts + TSC_PER_60MS / 2u; dl_ok[b] = 1;
            }
            tn = read_tsc(); cp_blk[0] += tn - tc; tc = tn;
            if (WANT_YSF(b)) {
                ysf_rx_block(ysfs[b]);
                if (!busy && !r->busy && m17b < 0 && ysf_rx_service(ysfs[b])) r->busy = 1;
            }
            if (WANT_P25(b)) {
                p25_rx_block(p25s[b]);
                if (!busy && !r->busy && m17b < 0 && p25_rx_service(p25s[b])) r->busy = 1;
            }
            tn = read_tsc(); cp_blk[1] += tn - tc; tc = tn;
            if (m17_on && WANT_M17(b) && m17_band(b, !busy && !r->busy && (m17b < 0 || m17b == b))) r->busy = 1;
            tn = read_tsc(); cp_blk[2] += tn - tc; tc = tn;
            if (m17b < 0 && nxdn_on && WANT_NXDN(b) && nxdn_band(b, !busy && !r->busy)) r->busy = 1;
            tn = read_tsc(); cp_blk[3] += tn - tc; tc = tn;
            if (pocsag_on && WANT_PG(b)) pocsag_rx_process(pgs[b], s16[b], 24);     /* pages also during M17 calls */
            tn = read_tsc(); cp_blk[4] += tn - tc; tc = tn;
            dtp = read_tsc() - tp; pr_sum[b] += dtp; if (dtp > pr_max[b]) pr_max[b] = dtp;
        }
        busy |= r->busy;
        if (band_syncs(b) != nsync_seen[b]) {
            nsync_seen[b] = band_syncs(b);
            last_sync[b] = blocks;
        }
        pres[b] = (blocks - last_sync[b]) < HOLD_BLOCKS && nsync_seen[b] != 0;
    }
    if (owner >= 0 && (blocks - last_frame[owner]) > HOLD_BLOCKS) owner = -1;

    {
        uint32_t tp = read_tsc(), dtp;
        voc_lvl = c2_mode ? C2_LVL : SPK_AMBE;  /* IMBE (P25) plays through xombe at AMBE+2's level */
        if (c2_mode) active = c2_speaker(busy);
        else active = voc_block(vocbuf, busy || rx_heavy(tp - t0));
        dtp = read_tsc() - tp; pr_sum[2] += dtp; if (dtp > pr_max[2]) pr_max[2] = dtp;
    }
#ifdef DBG_XEBENCH
    xe_bench_block();
#endif
#ifdef DBG_FECBENCH
    fb_state(DSP_ASLEEP(), hold);
    if (!busy && !hold && read_tsc() - tx_last_tsc > 28000000u && !pres[0] && !pres[1] && owner < 0) fb_step();
#endif

    /* speaker: decoded voice (or silence) while DMR is present or playing */
#ifdef DBG_USB_SPK
    if (spk_valid && dbg_was_active) dbg_valid_lost++;   /* last block's voice was never packed */
    dbg_was_active = active;
#endif
    if (pres[0] || pres[1] || active) {
        if (!active) for (i = 0; i < 24; i++) vocbuf[i] = 0;
        gband = owner >= 0 ? owner : (pres[1] ? 1 : 0);
#if !SPK_INJECT
        e_det_blk = e_band[gband];
        spk_band = gband;
#endif
        spk_valid = 1;
    } else {
        spk_valid = 0;
    }
#ifdef DBG_PROF
    { uint32_t tq = read_tsc();
#endif
#if SPK_INJECT
    inj_update(gband);
#endif
#ifdef DBG_PROF
    PROF_ACC(0, read_tsc() - tq); tq = read_tsc();
#endif
#ifndef HOST
    ann_poll(pres[ann_band]);
#endif
#ifdef DBG_PROF
    PROF_ACC(1, read_tsc() - tq); }
#endif

    dt = read_tsc() - t0;
    if (dt > cyc_max) cyc_max = dt;
    cyc_sum += dt;
#ifdef DBG_LOAD
    load_meas(t0, dt, cp_blk[4]);
#endif
#ifdef DBG_CRASH
    cr_beat_rx(dt);
#endif
    cp_account();
    if (DMR_STATUS && blocks % STATUS_EVERY == 0) status_tick(t0, pres[0], pres[1]);
    if (blocks % STATUS_EVERY == 500) dbgctl_read();
    if ((blocks & 255) == 128) rxmode_read();      /* ~130 ms after a channel change */
    if (DMR_STATUS) dump_pump();
#ifdef TX_TAIL
    if (DMR_STATUS) tail_pump();
#endif
#ifdef TX_WATCH
    if (DMR_STATUS) watch_pump();
#endif

#ifdef DMR_TAP_BAND
    /* debug: USB carries the internal discriminator channel of band DMR_TAP_BAND */
    for (i = 0; i < 24; i++) outbuf[i] = s16[DMR_TAP_BAND][i];
    out = outbuf;
#endif
#ifdef DBG_USB_SPK
    for (i = 0; i < 24; i++) outbuf[i] = spk_cap[i];
    if (spk_cap_n == 0) dbg_tp_zero++; else if (spk_cap_n > 1) dbg_tp_multi++;
    spk_cap_n = 0;
    out = outbuf;
#endif
    /* status packet transmitter (USB only) */
    if (tx_pos >= 0 || q_head != q_tail) {
        if (out != outbuf) for (i = 0; i < 24; i++) outbuf[i] = src[i];
        for (i = 0; i < 24; i++) {
            if (tx_pos < 0) {
                if (q_head == q_tail) continue;
                tx_pos = 0;
            }
            if (tx_pos < PKT_BITS) {
                const uint8_t *p = q[q_head];
                outbuf[i] = (p[tx_pos >> 3] & (0x80 >> (tx_pos & 7))) ? AMP : -AMP;
            } else {
                outbuf[i] = 0;
            }
            if (++tx_pos >= PKT_BITS + PKT_GAP) { tx_pos = -1; q_head = (q_head + 1) % QLEN; }
        }
        out = outbuf;
    }
#ifdef DBG_PROF
    {   /* tail: after dt (cp_account, status, rxmode_read, dump_pump, packet bits); whole: entry to here */
        uint32_t te = read_tsc();
        PROF_ACC(2, te - t0 - dt);
        PROF_ACC(4, te - prof_entry);
    }
#endif
#ifdef DBG_TXCYC
    txc_proc_d = read_tsc() - txc_proc_t0;
#endif
    return out;
}

/* ---------------- DMR transmit (FM mode) ----------------
 * entry.asm d74_txmod replaces the TX dispatcher's call to the analog FM chain
 * 0x118067c0 (site 0x1180bd8c, runs only while transmitting in FM mode) and
 * calls d74_txmod_c on a private stack. The stock chain still runs (keeps its
 * state); then, for a DMR transmission, its 24 output samples are replaced by
 * the DMR baseband (the dispatcher negates them into the modulator buffer
 * 0x118273C0, gain/shift 0x11826870, no filtering after).
 *
 * Digital TX on DV key-ups whose UR field names a DMR/YSF/NXDN/M17/P25 target
 * (txcfg); TX_SWEEP limits how many key-ups since power-on may be digital.
 */
#ifndef TX_SRC
#define TX_SRC   0u                        /* no default: the radio's own DMR ID (menu 993), else no DMR */
#endif
#ifndef TX_DST
#define TX_DST   9990u
#endif
#ifndef TX_FLCO
#define TX_FLCO  0                        /* 0 = group call, 3 = unit-to-unit (private) call */
#endif
#ifndef TX_SWEEP
#define TX_SWEEP 8
#endif
#ifndef TX_MODES
#define TX_MODES 2                        /* bit 0 = FM, bit 1 = DV transmissions become DMR */
#endif
#ifndef TX_WAKE
#define TX_WAKE 40                        /* wake-up CSBKs (x dup 2 x 30 ms = 2.4 s): spans a full hotspot mode scan */
#endif
#ifndef TX_NHDR
#define TX_NHDR 10                        /* voice LC headers: a duplex hotspot hears us patchily while it transmits */
#endif
#ifndef TX_DUP
#define TX_DUP 1                          /* 1 = one slot (whichever the hotspot's phase gives), 2 = both slots */
#endif
#ifndef TX_SHIFT_SYMS
#define TX_SHIFT_SYMS (tx_slot == 1 ? 234 : 108)                 /* dup 1: symbols of carrier between the wake-up and the header (see dmr_tx.h).
                                             Calibrated 2026-12-13 (TX_SHIFT_SWEEP=36, MMDVM_HS Dual Hat v1.6.5, MMDVMHost 20240210, Pi Zero W):
                                             0 none, 36 TS2 marginal, 72 none, 108 TS2, 144/180 none, 216 TS1, 252 TS1.
                                             (Dec 2026 on v1.6.1: TS2 0-72, TS1 180-252.) Blind timing: depends on the hotspot's latency */
#endif
#ifdef TX_SHIFT_SWEEP                     /* calibration: key-up n uses (n-1) % 8 x TX_SHIFT_SWEEP symbols */
#define TX_SHIFT_OF(s) ((s) * TX_SHIFT_SWEEP)
#else
#define TX_SHIFT_OF(s) TX_SHIFT_SYMS
#endif
#ifndef TX_SLOT
#define TX_SLOT 2                         /* timeslot for the call (default; the UR field can choose, see txcfg) */
#endif
static int tx_slot = TX_SLOT;

/* DMR TX target chosen on the radio: the ARM (src/arm/ui.c) parses the PTT band's UR call ("TG91", "PC9990",
   "P1234567/1", ...) and publishes it in free shared RAM; read at each DV key-up. UR not a DMR target -> the
   key-up stays stock D-STAR. No block (older ARM firmware) -> the compile-time TX_DST / TX_FLCO / TX_SLOT. */
#define TXCFG_ADDR  0x80001F80u
#define TXCFG_MAGIC 0x54524D44u           /* "DMRT" */
typedef struct { uint32_t magic, mode, dst, src, seq; char call[12]; uint32_t hz[2]; } txcfg_t;   /* mode bits 29, 30 (DMR): the band is
                                             known, band B; bit 31: channel
                                             without a transmit shift = simplex (no walk) */
                                          /* mode: kind | flco << 8 | slot << 16 | cc << 24; kind 0 D-STAR, 1 DMR,
                                             2 YSF (dst = DG-ID); call = MY callsign (8, space padded); hz (words 12, 13 of
                                             the block): the bands' receive frequency */
static txcfg_t txcfg;
COLD static int txcfg_read(void)
{
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint32_t *m = (const volatile uint32_t *)TXCFG_ADDR;
    int w;
    *l1dibar = TXCFG_ADDR; *l1diwc = 16;          /* invalidate the 64 B in L1D */
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    txcfg.magic = m[0]; txcfg.mode = m[1]; txcfg.dst = m[2]; txcfg.src = m[3]; txcfg.seq = m[4];
    for (w = 0; w < 12; w++) txcfg.call[w] = ((const volatile char *)(m + 5))[w];
    txcfg.hz[0] = m[12]; txcfg.hz[1] = m[13];
#else
    {   /* host simulation: hook_sim fills sim_txcfg (SIM_TXCFG) */
        extern uint32_t sim_txcfg[16];
        int w;
        txcfg.magic = sim_txcfg[0]; txcfg.mode = sim_txcfg[1]; txcfg.dst = sim_txcfg[2]; txcfg.src = sim_txcfg[3]; txcfg.seq = sim_txcfg[4];
        for (w = 0; w < 12; w++) txcfg.call[w] = ((const char *)(sim_txcfg + 5))[w];
        txcfg.hz[0] = sim_txcfg[12]; txcfg.hz[1] = sim_txcfg[13];
    }
#endif
    return txcfg.magic == TXCFG_MAGIC;
}
/* own position (menu 654, src/arm/pos.c): cleared by the ARM at each key-up and published again within
   it, if the switch is on and there is a position (tx_pos_poll). pos_dat = YSF DT1 + DT2 (20 bytes), M17 META (14 bytes) */
#define POS_ADDR  0x80001E00u
#define POS_MAGIC 0x49534F50u             /* "POSI" */
static uint8_t pos_dat[36] DDRBSS;
#ifdef HOST
uint32_t sim_pos[11];
#endif
COLD static int pos_read(void)
{
    uint32_t w[11], sum = 0;
    int i;
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint32_t *m = (const volatile uint32_t *)POS_ADDR;
    *l1dibar = POS_ADDR; *l1diwc = 16;            /* invalidate the 64 B in L1D */
    for (i = 0; i < 10000 && *l1diwc; i++) ;
#else
    const uint32_t *m = sim_pos;
#endif
    for (i = 0; i < 11; i++) w[i] = m[i];
    if (w[0] != POS_MAGIC) return 0;
    for (i = 1; i < 10; i++) sum += w[i];
    if (sum != w[10]) return 0;                   /* caught while the ARM was writing it */
    for (i = 0; i < 36; i++) pos_dat[i] = (uint8_t)(w[1 + i / 4] >> (8 * (i & 3)));
    return 1;
}
/* own section, linked after all other code (link.cmd): adding this moved the vocoder's code and made two xombe
   functions that call each other in a loop share L1P lines (tools/l1p_check.py) */
#ifdef HOST
#define PGTEXT
#else
#define PGTEXT __attribute__((section(".pgtext"), noinline))
#endif
/* a data packet to send after the call (src/arm/pos.c: the own position for the DMR network's APRS gateway, menu 654): magic, seq |
   bursts << 8, destination, source, the bursts (12 bytes each), sum of the words before it. Published by the ARM during
   the key-up, gone at the next one. Our answer, in its own cache line: the seq once the packet has gone out */
#define DD_ADDR   0x80001E40u
#define DD_ST     0x80001EC0u
#define DD_MAGIC  0x54414444u             /* "DDAT" */
#define DD_BURSTS 8
#define DD_WORDS  (5 + 3 * DD_BURSTS)
#ifndef DD_NPRE
#define DD_NPRE   16                      /* preamble CSBKs: BrandMeister left packets with 1 or 2 unanswered and took those with 12 or
                                             more (RadioFoundry docs/spec/dmr-data.md 12.6.4); 16 as MOTOTRBO radios */
#endif
static uint32_t dd_w[DD_WORDS] DDRBSS;
static int dd_live DDRBSS;                /* this key-up ends with a packet: its seq + 1 */
#ifdef HOST
uint32_t sim_dd[DD_WORDS], sim_dd_st;
#endif
PGTEXT static int dd_read(void)
{
    uint32_t sum = 0;
    int i, n;
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint32_t *m = (const volatile uint32_t *)DD_ADDR;
    *l1dibar = DD_ADDR; *l1diwc = 32;             /* invalidate the 128 B in L1D */
    for (i = 0; i < 10000 && *l1diwc; i++) ;
#else
    const uint32_t *m = sim_dd;
#endif
    for (i = 0; i < DD_WORDS; i++) dd_w[i] = m[i];
    if (dd_w[0] != DD_MAGIC) return 0;
    for (i = 0; i < DD_WORDS - 1; i++) sum += dd_w[i];
    n = (int)(dd_w[1] >> 8);
    return sum == dd_w[DD_WORDS - 1] && n >= 2 && n <= DD_BURSTS;
}
PGTEXT static void dd_sent(void)
{
#ifndef HOST
    volatile uint32_t *l1dwbar = (volatile uint32_t *)0x01844040u, *l1dwwc = (volatile uint32_t *)0x01844044u;
    int w;
    *(volatile uint32_t *)DD_ST = DD_MAGIC ^ (uint32_t)(dd_live - 1);
    *l1dwbar = DD_ST; *l1dwwc = 1;
    for (w = 0; w < 10000 && *l1dwwc; w++) ;
#else
    sim_dd_st = DD_MAGIC ^ (uint32_t)(dd_live - 1);
#endif
    dd_live = 0;
}
#ifndef TX_DL_OFS
#define TX_DL_OFS 216                     /* symbols: our TS2 burst start after the downlink TS2 sync end (mod 288);
                                             calibrated (cal2): 180-252 -> TS2, 36-108 -> TS1, 0 / 144 slot edges */
#endif
#ifndef TX_B_MS
#define TX_B_MS 6000                      /* downlink heard within this: hotspot still in DMR mode, not scanning */
#endif
#ifndef TX_B_WAKE
#define TX_B_WAKE TX_WAKE                 /* wake-up CSBKs then. A short one fails: MMDVMHost's DMR ModeHang (10 s
                                             after the last call) is not restarted by the wake-up CSBK, so the hotspot
                                             can drop to idle just after activating; a full wake-up re-activates it */
#endif
#ifndef TX_B_SHIFT
#define TX_B_SHIFT 36                     /* cal3: 0 -> TS2, 216 -> TS1, same as from idle */
#endif
#ifndef TX_DL_LIVE_MS
#define TX_DL_LIVE_MS 300                 /* downlink heard this recently at DMR start = hotspot still transmitting
                                             (the key-up itself takes 140-290 ms from the last downlink burst heard,
                                             measured 12/2026) */
#endif
#ifndef TX_HOLD_MAX
#define TX_HOLD_MAX 600u                  /* blocks (300 ms): longest hold of the stock end flag */
#endif
/* a data packet after the call: 60 ms per burst on top */
#define TX_HOLD_DATA (dd_live ? 120u * (uint32_t)(dtx.n_dpre + dtx.n_data + 1) : 0u)
#define TX_GAP_CYC 2800000u               /* ~10 ms of the TSC (278.4 MHz) without a call = new transmission */
#ifdef TX_CAL
static const float tx_amp_tab[8] = { 7000, 7000, 7000, 7000, 7000, 7000, 7000, 7000 };
#else
static const float tx_amp_tab[8] = { 2000, 2000, 2900, 2900, 4000, 4000, 5500, 5500 };
#endif
static dmr_tx_t dtx DDRBSS;

/* YSF TX (UR "YSF"/"YSFnn"): V/D mode 2, the same AMBE+2 voice (direct encoder, xe.c) as DMR, no slot timing; with
   menu 653 on VW, voice FR mode: IMBE voice as P25's */
#ifndef TX_YSF_NHDR
#define TX_YSF_NHDR 4                     /* header frames (100 ms each). The mic audio spoken meanwhile is lost (the FIFO keeps
                                             80 ms): 10 swallowed almost the first second (user, 2026-12-24). A mode-
                                             scanning hotspot that misses them joins by late entry (FICH in each frame) */
#endif
#ifndef TX_YSF_NTERM
#define TX_YSF_NTERM 1                    /* terminator frames (the stock end flag is held at most TX_HOLD_MAX) */
#endif
#ifndef TX_YSF_DEV
#define TX_YSF_DEV (2700.0f / 1944.0f)    /* YSF outer symbol +-2700 Hz (inner +-900, MMDVM_HS ADF7021 "+1 symb
                                             900 Hz" with matching slicer thresholds) vs DMR +-1944 Hz */
#endif
#ifndef TX_YSF_GAIN_DB
#define TX_YSF_GAIN_DB (-4.0f)            /* below DMR: YSF radios play the same AMBE+2 frame louder. YSF radios' own DN is 4-5 dB
                                             below DMR speech (about 50 overs, median -34 dBFS; DMR -29). -12 dB was
                                             right for the D-STAR transcoder (2026-12-20); with the direct encoder a
                                             reflector measured -39.5 at -12 dB and -37.7 at -6 dB (2026-12-24) */
#endif
#ifndef TX_YSF_VW_GAIN_DB
#define TX_YSF_VW_GAIN_DB (-0.5f)         /* VW: a reflector measured -39.0 dBFS at -4 dB, -36.3 and -29.9 at -0.5 dB
                                             (2026-12-24); a Yaesu radio's own VW is about -28 to -34 */
#endif
static ysf_tx_t ytx DDRBSS;

/* NXDN TX (UR "NXnnn" / "NXPCnnn"): NXDN48 conventional, the same AMBE+2 voice (direct encoder, xe.c) as DMR */
#ifndef TX_NXDN_NPRE
#define TX_NXDN_NPRE 120                  /* preamble symbols (50 ms) */
#endif
#ifndef TX_NXDN_NHDR
#define TX_NXDN_NHDR 4                     /* header frames (80 ms each); 10 always swallowed the first 0.7 s. A mode-
                                             scanning hotspot that misses all 4 joins by late entry, after a whole
                                             SACCH superframe (4 frames): not tested on air */
#endif
#ifndef TX_NXDN_NTERM
#define TX_NXDN_NTERM 2
#endif
#ifndef TX_NXDN_DEV
#define TX_NXDN_DEV (1050.0f / 1944.0f * 1050.0f / 1150.0f)   /* NXDN48 outer +-1050 Hz (inner +-350) vs DMR +-1944 Hz;
                                          HackRF: the plain ratio gave 1150 Hz on air (2026-12-11) */
#endif
static nxdn_tx_t ntx DDRBSS;

/* M17 TX (UR "M17..."): Codec2 3200 from the 16 kHz mic stream, encoded during the key-up (c2s encoder) */
#ifndef TX_M17_NPRE
#define TX_M17_NPRE 5                     /* preamble frames (40 ms each): time for a mode-scanning hotspot */
#endif
#ifndef TX_M17_DEV
#define TX_M17_DEV (2400.0f / 1944.0f)    /* M17 outer symbol +-2400 Hz vs DMR +-1944 Hz */
#endif
#ifndef TX_M17_NLSF
#define TX_M17_NLSF 1                     /* LSF frames (repeats: see m17_tx.h n_lsf) */
#endif
#ifndef TX_M17_NLEAD
#define TX_M17_NLEAD 8                    /* silent stream frames before the voice (m17_tx.h n_lead): the hotspot
                                             (MMDVMHost) often loses the LSF and joins by late entry (2026-12-11) */
#endif
#define TX_HOLD_MAX_M17 2400u             /* blocks (1.2 s): after PTT release the queued speech drains first */
static int m17_drain;                     /* PTT released: no new mic audio; stop once the encoder queue is empty */
static m17_tx_t mtx DDRBSS;

/* P25 TX (UR "P25nnn"): preamble, HDU, LDU1/LDU2, TDUs; the voice is xombe's model (xe.c model mode)
   re-quantized as IMBE (vocoder/imbe_enc.c), group call from the DMR ID, NAC 0x293 (MMDVMHost default) */
#ifndef TX_P25_NPRE
#define TX_P25_NPRE 240                   /* preamble symbols (50 ms, as MMDVM's default TX delay) */
#endif
#ifndef TX_P25_NTERM
#define TX_P25_NTERM 2
#endif
#ifndef TX_P25_DEV
#define TX_P25_DEV (1800.0f / 1944.0f)    /* C4FM outer symbol +-1800 Hz vs DMR +-1944 Hz */
#endif
#ifndef TX_P25_GAIN
#define TX_P25_GAIN 1.0f                  /* D-STAR model -> IMBE magnitudes (host, mic captures: level -0.2 dB) */
#endif
static p25_tx_t ptx DDRBSS;
#define TX_IMBE (tx_kind == 5 || (tx_kind == 2 && ytx.vw))    /* this key-up's voice is IMBE (P25, YSF VW) */
static const float *tx_in;                /* d74_txmod_dv_c's 16 kHz input (candidate mic source) */
static uint32_t m17e_cyc_max[6];          /* encoder stage cost: dft, nlp, refine, voicing, lsps, pack */
static uint32_t mic_pk[3];                /* peak |x| x 32768 per candidate source: tx in, 0x11827370, 0x11827390 */

static int tx_kind = 1;                   /* this key-up: 1 DMR, 2 YSF, 3 NXDN, 4 M17, 5 P25 */
COLD static void tx_stop_cur(void)
{
    if (tx_kind == 2) ysf_tx_stop(&ytx); else if (tx_kind == 3) nxdn_tx_stop(&ntx);
    else if (tx_kind == 5) p25_tx_stop(&ptx);
    else if (tx_kind == 4) m17_drain = 1;     /* queued speech first (m17_tx_voice stops when it runs dry) */
    else {
        /* only after speech that went out: not after a wake-up the user cut short, nor for another ID's packet */
        if (dtx.phase == DMR_TX_VOICE && dtx.n_vframes >= 18u && dd_read() && dd_w[3] == dtx.src) {
            dtx.data = (const uint8_t *)(dd_w + 4); dtx.n_data = (int)(dd_w[1] >> 8); dtx.n_dpre = DD_NPRE; dtx.data_dst = dd_w[2];
            dd_live = (int)(dd_w[1] & 0xFFu) + 1;
        }
        dmr_tx_stop(&dtx);
    }
}
COLD static int tx_cur_idle(void)
{
    return tx_kind == 2 ? ytx.phase == YSF_TX_IDLE : tx_kind == 3 ? ntx.phase == NXDN_TX_IDLE
         : tx_kind == 4 ? mtx.phase == M17_TX_IDLE : tx_kind == 5 ? ptx.phase == P25_TX_IDLE : dtx.phase == DMR_TX_IDLE;
}
#ifndef HOST                                    /* (its only user, the PTT release hold, is DSP only) */
COLD static int tx_cur_done(void)
{
    return tx_kind == 2 ? ytx.phase == YSF_TX_DONE : tx_kind == 3 ? ntx.phase == NXDN_TX_DONE
         : tx_kind == 4 ? mtx.phase == M17_TX_DONE : tx_kind == 5 ? ptx.phase == P25_TX_DONE : dtx.phase == DMR_TX_DONE;
}
#endif
COLD static int tx_cur_finished(void)          /* last frame / burst fully sent */
{
    if (tx_kind == 2) return ytx.phase == YSF_TX_DONE && !ytx.live;
    if (tx_kind == 3) return ntx.phase == NXDN_TX_DONE && !ntx.live;
    if (tx_kind == 4) return mtx.phase == M17_TX_DONE && !mtx.live;
    if (tx_kind == 5) return ptx.phase == P25_TX_DONE && !ptx.live;
    return dtx.phase == DMR_TX_DONE && !dtx.unit_live;
}

/* Slot placement. A duplex hotspot defines its slots from its own transmit timing; the TH-D74 cannot hear it
   while transmitting, so (1) if the downlink was heard just before key-up (hotspot still transmitting), our
   bursts are phased against that downlink's TS2 bursts and the wake-up is skipped; (2) otherwise the wake-up
   CSBKs start the hotspot's slot clock a fixed delay after the one it decodes, and the bursts after the
   wake-up are shifted by shift_syms (calibrated against an MMDVM_HS Dual Hat on Pi-Star, see dmr_tx.h). */
#ifndef TX_OWN_MS
#define TX_OWN_MS 1000                    /* our own DMR TX ended this recently with no downlink heard since: the
                                             D74 had no time to re-sync, assume the hotspot is still transmitting */
#endif
#ifdef TX_WAKE_SWEEP                      /* calibration: wake-up key-up n uses wk_tab[n % 4] CSBKs */
static const int wk_tab[4] = { 40, 8, 40, 16 };
#endif
/* Walk the repeater (DMR, one PTT press), as commercial radios do: when no downlink was heard just before the
   key-up, send a short wake-up (BS_Dwn_Act CSBKs), have the ARM drop the transmitter back to receive while PTT is
   still held, listen for the hotspot's downlink, then have the ARM key again (talk-permit beep) and send the call
   phased against that downlink. No answer: wake again, up to WALK_TRIES times, then the ARM gives the deny beep
   and ends the transmission. ARM side: src/arm/walk.c (DSP->ARM cmd 0x60 {op}, ARM status at WALK_ADDR). */
#ifndef WALK
#ifdef HOST
#define WALK 0
#else
#define WALK 1
#endif
#endif
#ifndef WALK_WAKE
#define WALK_WAKE 6                       /* wake-up CSBKs (60 ms each) per attempt */
#endif
#ifndef WALK_HEARD_MS
#define WALK_HEARD_MS 2500                /* so long if a downlink is there whose polarity isn't proven yet: with voice on both
                                             slots that takes 720 to 1080 ms, more with a weak signal (dmr_rx.c POL_PROOF) */
#endif
#ifndef WALK_LISTEN_MS
#define WALK_LISTEN_MS 1000               /* listen for the downlink after the drop; the Dual Hat answered within 40 ms */
#endif
#ifndef WALK_TRIES
#define WALK_TRIES 6
#endif
#define WALK_REQ_MS  20                   /* requests to the ARM repeat at this interval until they take effect */
#define WALK_KEY_MS  1500                 /* re-key not seen by then: give up */
#define WALK_ADDR    0x80001FF0u          /* ARM status: magic, rel | dv_sub << 8 | ptt << 16 | sm1 << 24, ... */
#define WALK_MAGIC   0x4B4C4157u
enum { W_OFF, W_WAKE, W_DROP, W_LISTEN, W_PERMIT, W_KEY, W_REWAKE, W_FAIL, W_TALK };
#ifndef WALK_BEEP_MS
#define WALK_BEEP_MS 200                  /* talk-permit beep (request -> amp on ~30 ms -> 50 ms tone) before the
                                             re-key: TX on cancels it */
#endif
enum { WOP_POLL, WOP_DROP, WOP_KEY, WOP_PERMIT, WOP_FAIL, WOP_KICK, WOP_TALK };
static int walk_st DDRBSS, walk_try DDRBSS, walk_b DDRBSS;
static uint32_t walk_t0 DDRBSS, walk_req DDRBSS, walk_n[7] DDRBSS;

/* pre_syms that put our first burst on slot TX_SLOT, given a downlink TS2 reference */
COLD static void tx_phase(uint32_t ref, uint32_t now)
{
    int32_t ofs = TX_DL_OFS + (tx_slot == 1 ? 144 : 0), d;
#ifdef TX_DL_SWEEP
    ofs += (int32_t)(dl_cal_n % 8u) * TX_DL_SWEEP;
    tx_al_n = dl_cal_n++;
#endif
    d = (int32_t)(ref + (uint32_t)((float)ofs * TSC_PER_SYM) - now) % (int32_t)TSC_PER_60MS;
    if (d < 0) d += (int32_t)TSC_PER_60MS;
    dtx.pre_syms = (int)((float)d * (1.0f / TSC_PER_SYM)) % 288;
    dtx.n_wake = 0;
    tx_al_pre = (uint32_t)dtx.pre_syms;
}
/* only the band we transmit on counts: the other one may hear another repeater (TXCFG mode bit 29 = known, 30 = band B) */
COLD static int tx_band_ok(int b) { return !((txcfg.mode & 0xFFu) == 1u && (txcfg.mode >> 29 & 1u)) || (int)(txcfg.mode >> 30 & 1u) == b; }
/* the downlink heard on band b was this channel's (txcfg is the key-up's; ch_hz the receivers' view, up to 130 ms older) */
COLD static int tx_same_ch(int b) { return txcfg.hz[b] == ch_hz[b]; }
COLD static void tx_align(void)
{
    uint32_t now = read_tsc(), ms = now_ms();
    int ok0 = dl_ok[0] && tx_band_ok(0) && tx_same_ch(0), ok1 = dl_ok[1] && tx_band_ok(1) && tx_same_ch(1);
    uint32_t hz = txcfg.hz[txcfg.mode >> 30 & 1u];            /* the PTT band's channel */
    int b = (ok1 && (!ok0 || (int32_t)(dl_last_ms[1] - dl_last_ms[0]) > 0)) ? 1 : 0, ok = b ? ok1 : ok0;
    uint32_t age = ms - dl_last_ms[b];
    int own = own_ok && own_hz == hz, heard_since_own = own && ok && (int32_t)(dl_last_ms[b] - own_end_ms) > 0;
    tx_al_b = (uint8_t)b;
    tx_al_mode = 0; tx_al_pre = 0; tx_al_age = ok ? age : 0xFFFFFFFFu; dtx.pre_syms = 0; tx_al_blk = ms; tx_al_n = 0;
    if (ok && age < TX_DL_LIVE_MS) {
        /* (1) hotspot still transmitting: phase against its TS2 bursts, no wake-up */
        tx_phase(dl_ts2_tsc[b], now);
        tx_al_mode = 1;
    } else if (own && !heard_since_own && ms - own_end_ms < TX_OWN_MS) {
        /* (3) quick re-key after our own call: the hotspot we activated keeps our phase */
        tx_phase(own_ts2_tsc, now);
        tx_al_mode = 3; tx_al_age = ms - own_end_ms;
    } else if (ok && age < TX_B_MS) {
        /* (2) hotspot idle but still in DMR mode (TXHang < ModeHang): full wake-up, its own shift */
        int sh = tx_slot == 1 ? TX_B_SHIFT + 180 : TX_B_SHIFT;
#ifdef TX_B_SWEEP
        sh = (int)(b_cal_n % 8u) * TX_B_SWEEP;
        tx_al_n = b_cal_n++;
#endif
        dtx.n_wake = TX_B_WAKE; dtx.shift_syms = sh % 288;
        tx_al_pre = (uint32_t)dtx.shift_syms;
        tx_al_mode = 2;
    }
    /* (0) otherwise: full wake-up (outlasts a multi-mode scan), shift_syms from the key-up settings */
#if WALK
    if (walk_st == W_KEY) {
        /* our re-key after the downlink answered the walk: phase against it */
        tx_phase(dl_ts2_tsc[walk_b], now);
        tx_al_mode = 5; walk_st = W_TALK;                         /* the ARM watches the release (WOP_TALK) */
    } else if (dtx.n_wake && !(txcfg.mode >> 31)) {
        /* a wake-up is due: walk instead (short wake-up, then the ARM drops us to receive). A channel without
           a transmit shift: the blind wake-up below (a simplex hotspot or a radio never answers) */
        if (walk_st != W_REWAKE) walk_try = 0;
        walk_try++;
        dtx.n_wake = 1000; dtx.shift_syms = 0; walk_st = W_WAKE;
        tx_al_mode = 4;
    } else if (walk_st != W_OFF) walk_st = W_OFF;
#endif
#ifdef TX_WAKE_SWEEP
    if (dtx.n_wake) { dtx.n_wake = wk_tab[wk_cal_n % 4u]; tx_al_n = wk_cal_n++; }
#endif
    if (!tx_al_pre && dtx.n_wake) tx_al_pre = (uint32_t)dtx.shift_syms;
    tx_al_mode |= (tx_al_n & 0xF) << 4 | (uint32_t)(dtx.n_wake & 0xFF) << 8;   /* status word: mode | calib << 4 | wake << 8 | pre << 16 */
#if WALK
    if (walk_st == W_WAKE) { own_ok = 0; return; }   /* a wake-up only: no call phase to remember */
#endif
    /* the first header starts pre + n_wake x 288 + shift symbols from now; back out the downlink TS2 reference
       that this burst position corresponds to, for a quick re-key (3) */
    {
        uint32_t syms = (uint32_t)dtx.pre_syms + (uint32_t)dtx.n_wake * 288u + (dtx.n_wake && dtx.dup == 1 ? (uint32_t)dtx.shift_syms : 0u);
        int32_t ofs = TX_DL_OFS + (tx_slot == 1 ? 144 : 0);
        /* + 576: two 60 ms frames, the same phase; keeps the value >= 0 for TS1's ofs (360), whose float -> uint32
           conversion would be undefined below 0 */
        own_ts2_tsc = now + (uint32_t)((float)((int32_t)(syms % 288u) - ofs + 576) * TSC_PER_SYM);
        own_end_ms = ms; own_ok = 1; own_hz = hz;
    }
}
uint32_t d74_txstack[4096] HISTACK  /* 16 KB: the TX hook and xombe's encoder steps run here */
#ifndef HOST
    __attribute__((aligned(8)))
#endif
    ;
static uint32_t tx_last_tsc, tx_rel_units, tx_rel_bursts;
#ifdef HOST
static uint32_t tx_vf;                           /* test voice (no vocoder): frame count */
#endif
#ifdef HOST
int sim_release;
#endif
static int tx_on;
typedef void (*fm_chain_t)(void *obj, int16_t *out, void *in, int flag);

#if WALK
static uint32_t walk_arm[4] DDRBSS;
COLD static void walk_read(void)
{
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint32_t *m = (const volatile uint32_t *)WALK_ADDR;
    int w;
    *l1dibar = WALK_ADDR; *l1diwc = 4;
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    for (w = 0; w < 4; w++) walk_arm[w] = m[w];
}
COLD static int walk_send(int op)
{
    uint8_t p[4];
    p[0] = (uint8_t)op; p[1] = (uint8_t)walk_st; p[2] = (uint8_t)walk_try; p[3] = (uint8_t)walk_b;
    if (!mb_send(0x60, p, 4)) return 0;
    walk_n[op]++;
    return 1;
}
/* the user has let go of PTT: the ARM's flag */
COLD static int walk_released(void)
{
    return walk_arm[0] == WALK_MAGIC && (walk_arm[1] & 0xFFu);
}
/* a downlink on our band since t0, though its polarity is not proven yet: no new wake-up into it */
COLD static int walk_heard(uint32_t t0)
{
    int b;
    for (b = 0; b < 2; b++) if (tx_band_ok(b) && dl_heard_ms[b] && (int32_t)(dl_heard_ms[b] - t0) > 0) return 1;
    return 0;
}
/* every block (from cp_account) */
COLD static void walk_tick(void)
{
    uint32_t ms;
    if (walk_st == W_OFF || walk_st == W_WAKE) return;
    ms = now_ms();
    if (read_tsc() - tx_last_tsc < TX_GAP_CYC) {                 /* transmitting */
        /* wake-up sent (flagged by tx_common): ask the ARM to drop to receive. Sent from here, not from the TX
           callback (the mailbox is not used from there) */
        if (walk_st == W_DROP && !tx_rel && ms - walk_req >= WALK_REQ_MS) { walk_req = ms; walk_send(WOP_DROP); }
        if (walk_st == W_TALK && !tx_rel && ms - walk_req >= 50u) { walk_req = ms; walk_send(WOP_TALK); }
        return;
    }
    if (walk_st == W_TALK) { walk_st = W_OFF; return; }          /* our call has ended */
    if (ms - walk_req < WALK_REQ_MS) return;
    walk_req = ms;
    walk_read();
    if (walk_released()) { walk_st = W_OFF; return; }
    if (walk_st == W_DROP) {                                     /* transmitter is off: listen */
        walk_st = W_LISTEN; walk_t0 = ms;
    } else if (walk_st == W_LISTEN) {
        int b;
        for (b = 0; b < 2; b++)
            if (dl_ok[b] && tx_band_ok(b) && (int32_t)(dl_last_ms[b] - walk_t0) > 0) { walk_b = b; break; }
        if (b < 2) { walk_st = W_PERMIT; walk_t0 = ms; walk_send(WOP_PERMIT); }   /* ARM: talk-permit beep */
        else if (ms - walk_t0 > (walk_heard(walk_t0) ? WALK_HEARD_MS : WALK_LISTEN_MS)) {
            walk_t0 = ms;
            if (walk_try < WALK_TRIES) walk_st = W_REWAKE;
            else walk_st = W_FAIL;                               /* ARM: deny beep */
        }
    } else if (walk_st == W_PERMIT) {
        if (ms - walk_t0 >= WALK_BEEP_MS) { walk_st = W_KEY; walk_t0 = ms; }
    } else if (walk_st == W_KEY || walk_st == W_REWAKE) {        /* tx_align takes it from here */
        if (ms - walk_t0 > WALK_KEY_MS) walk_st = W_OFF;
        else walk_send(WOP_KEY);
    } else if (walk_st == W_FAIL) {
        if (walk_send(WOP_FAIL)) walk_st = W_OFF;
    }
}
#else
COLD static void walk_tick(void) {}
#endif

/* MMDVM terminal mode (src/arm/mmdvm.c): host D-STAR voice frames for band A. The ARM writes a ring at HS_ADDR
   {magic, seq, active, wr, eot, 6 x 9-byte AMBE in MMDVM byte order}; the DSP only reads it (cache invalidate) and
   reports its read count with class 0 cmd 0x61 {seq, rd}, which makes the ARM refill. Playback: one frame per
   20 ms after a 60 ms prebuffer. */
#ifndef HOST
#define HS_ADDR  0x80001F40u
#define HS_MAGIC 0x53484D4Du
static uint8_t hs_seq_seen DDRBSS, hs_rd DDRBSS, hs_active DDRBSS;
static uint32_t hs_req_ms DDRBSS, hs_play_ms DDRBSS, hs_poll DDRBSS;
uint32_t hs_stat[6] DDRBSS;            /* debug (peek): calls, frames, underruns, requests, ends, checksum */
static uint8_t hs_frame[9] DDRBSS;
static const uint8_t ambe_null[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };

/* Playback through band A's stock D-STAR receive path: the stock DVSI decoder gets our
   frames as 72 soft bits (10 = 1, 3 = 0, MSB first per MMDVM byte), one decode post per 20 ms through 0x1181FE80;
   the stock output tail and the receiver mix them into band A at the band's volume. Signalling as the stock
   receiver: stream reset, A0 (frame sync), A4 kind 0 (RF header -> caller pop-up, speaker on), A1 at the end. */
#define VOC_POST   ((int (*)(void *, int16_t *, int, int, int, int, int))0x1181FE80u)
#define S16TOF     ((void (*)(float *, const int16_t *, int))0x1181C8C0u)
#define UPS2       ((void (*)(float *, const float *, int, int))0x118193A0u)
#define IFILT      ((void (*)(void *, float *, const float *))0x1181A940u)
#define GAINF      ((void (*)(float *, const float *, float, int))0x1181AA40u)
#define DS_RESET   ((void (*)(void *))0x11812E00u)               /* stream reset (D = st + 200) */
#define EV_SYNC    ((void (*)(int, int))0x1181B000u)              /* A0 {v}, band */
#define EV_DATA    ((void (*)(int, const void *, int, int))0x11812A00u)   /* A4 kind, src, len, band */
#define EV_END     ((void (*)(int))0x1181CBE0u)                   /* A1, band */
volatile int term_call DDRBSS;                    /* 0 idle, 1 playing, 2 ending (A1 pending) */
static int16_t t_soft[9][72] DDRBSS;             /* the vocoder task reads these after the Swi: a ring */
static uint32_t t_tmpl[7] DDRBSS;
static uint16_t t_res DDRBSS;
static int t_w DDRBSS, t_pend DDRBSS, t_new DDRBSS, t_sig DDRBSS;
static uint8_t t_hdr[41] DDRBSS;
static uint32_t t_end_ms DDRBSS;
uint32_t term_stat[6] DDRBSS;                    /* debug: calls, posts, A0, A4, A1, underrun nulls */

COLD static void hs_deliver(const uint8_t f[9])
{
    int i;
    for (i = 0; i < 9; i++) hs_stat[5] = hs_stat[5] * 31u + f[i];
    for (i = 0; i < 72; i++) t_soft[t_w][i] = (int16_t)(((f[i >> 3] >> (7 - (i & 7))) & 1) ? 10 : 3);
    t_pend = 1;
}

COLD static void trm_pcm_get(int16_t pcm[4]);
/* our vocoder vs the stock D-STAR decoder on band A. Fed the same speech the two match at 1.0, but real DMR/YSF speech
   decodes 10..14 dB below real D-STAR speech (parrot key-ups 2026-12-16/17: about -33 vs -20 dBFS): make up 11 dB here,
   in float, after the int16 stage. trm_meter reads before this gain. */
#define TRM_LEVEL 3.5f
/* debug level meter, the 8 kHz PCM going into band A's output tail: [src][0] sum of squares over active 20 ms
   windows (window mean square > 100^2, about -50 dBFS), [1] samples in them, [2] peak |x|; src 0 = D-STAR (stock
   decoder), 1 = our modes. Zero it with a poke between tests; tools read it by symbol. */
float trm_meter[2][3] DDRBSS;
static float tm_e DDRBSS;
static int tm_n DDRBSS;
COLD static void trm_meter_add(const int16_t pcm[4], int src)
{
    int i;
    for (i = 0; i < 4; i++) {
        float v = (float)pcm[i], m = v < 0 ? -v : v;
        tm_e += v * v;
        if (m > trm_meter[src][2]) trm_meter[src][2] = m;
    }
    if ((tm_n += 4) >= 160) {
        if (tm_e > 160.0f * 10000.0f) { trm_meter[src][0] += tm_e; trm_meter[src][1] += 160.0f; }
        tm_e = 0; tm_n = 0;
    }
}
COLD int term_dec(void *st, void *out)
{
    int16_t pcm[4];
    float a[24], b[24];
    if (t_new) {                                  /* call start: decoder reset, then frame sync */
        DS_RESET((char *)st + 200);
        EV_SYNC(0, 0); term_stat[2]++;
        t_sig = trm_kind ? 2 : 1;                 /* our modes: no D-STAR header (our own caller pop-up) */
    } else if (t_sig == 1) {                      /* next block: the host header as the RF header */
        volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
        const volatile uint8_t *h = (const volatile uint8_t *)0x80000C10u;
        int i;
        *l1dibar = 0x80000C10u; *l1diwc = 11;
        for (i = 0; i < 10000 && *l1diwc; i++) ;
        for (i = 0; i < 41; i++) t_hdr[i] = h[i];
        EV_DATA(0, t_hdr, 41, 0); term_stat[3]++;
        t_sig = 2;
    } else if (term_call == 2 && (int32_t)(now_ms() - t_end_ms) >= 0) {   /* played out: end of call */
        EV_END(0); term_stat[4]++;
        term_call = 0;
    }
    if (trm_kind) trm_pcm_get(pcm);               /* our modes: our vocoder's 8 kHz output */
    else {
        t_tmpl[0] = (uint32_t)t_soft[t_w]; t_tmpl[4] = 0x80000000u; t_tmpl[5] = (uint32_t)&t_res;
        VOC_POST(t_tmpl, pcm, t_new, t_pend, 1, 0, 0);
        if (t_pend) { t_pend = 0; t_w = (t_w + 1) % 9; term_stat[1]++; }
    }
    t_new = 0;
    trm_meter_add(pcm, trm_kind != 0);
    S16TOF(a, pcm, 4);
    UPS2(b, a, 2, 4);
    IFILT((char *)st + 5648, a, b);
    GAINF((float *)out, a, trm_kind ? 0.70794f * TRM_LEVEL : 0.70794f, 8);
    return 1;
}
#if SPK_INJECT
/* the mixer's band AF input for the next block (entry.asm af_gate_a / af_gate_b): on a band set to one of our modes the
   stock AF (FM demodulator) never plays; our voice goes in the way term_dec feeds the stock D-STAR output (8 kHz ->
   16 kHz float, the stock interpolation filter, the stock D-STAR scale), with the band's idle D-STAR decoder filter
   state (st + 5648, st = receiver object + 4760; the stock decoder is not called on such a band, dstar_dec_a).
   TRM_LEVEL lifts AMBE+2 to D-STAR loudness; voc_lvl / SPK_AMBE keeps Codec2 (M17) at its level relative to it. */
typedef struct { volatile uint32_t state[2]; float buf[2][8]; uint32_t save[6]; } af_inj_t;
extern af_inj_t af_inj;
#ifndef INJ_TRIM
#define INJ_TRIM 1.0f
#endif
#ifndef INJ_FLOOR
#define INJ_FLOOR (3.0e-5f / 2147483648.0f)   /* noise floor: +-3e-5 of full scale (about -90 dBFS) */
#endif
static float inj_g = 1.0f;                     /* voice gain: fades to 0 at our key-up (see inj_update) */
COLD static void inj_update(int gband)
{
    static int was_valid = 1;                  /* initialized data: .bss is not cleared on the DSP */
    int b, i;
    /* our key-up cut the voice that was playing mid-word: the stock speaker path clicked ("Krachen" at PTT while the
       other slot talks, 2026-12-21). Fade it out over 4 ms (8 blocks) once the TX hook runs, back in over 4 ms after */
    float g0 = inj_g, g1, gs;
    g1 = read_tsc() - tx_last_tsc < TX_GAP_CYC ? g0 - 0.125f : g0 + 0.125f;
    if (g1 < 0.0f) g1 = 0.0f; else if (g1 > 1.0f) g1 = 1.0f;
    inj_g = g1;
    gs = (g1 - g0) * 0.125f;
    if (spk_valid && !was_valid) agc_reset();     /* new call: the AGC starts fresh (as spk_override did) */
    was_valid = spk_valid;
    static uint32_t dz = 0x2545F491u;
    for (b = 0; b < 2; b++) {
        uint32_t st = 0;
        if (RXM_DIGITAL(rxm[b]) && !(b == 0 && (trm_on || term_call || hot_tap))) {
            /* our mode: the band plays our voice, or silence (no 4FSK "pip"), never exact digital zero while the stock
               has the AF open: the speaker path crackled each time the output dropped to exact zero in quiet passages
               and at the start / end of overs (the stock D-STAR decoder never outputs exact zero). A noise floor at
               -90 dBFS (below the band FM idle noise) keeps it from dropping there. */
            for (i = 0; i < 8; i++) { dz = dz * 1664525u + 1013904223u; af_inj.buf[b][i] = (float)(int32_t)dz * INJ_FLOOR; }
            st = 2;
            if (spk_valid && gband == b) {
                int16_t pcm[4];
                float a[24], c[24], k = 0.70794f * TRM_LEVEL * INJ_TRIM * voc_lvl * (1.0f / SPK_AMBE);
                if (agc_on) {                     /* speech AGC (menu 650), its target at this codec's level */
                    agc_offset(voc_lvl == SPK_AMBE ? 0.0f : C2_AGC_DB);
                    agc_block(vocbuf);
                }
                pcm[0] = vocbuf[5]; pcm[1] = vocbuf[11]; pcm[2] = vocbuf[17]; pcm[3] = vocbuf[23];
                S16TOF(a, pcm, 4);
                UPS2(c, a, 2, 4);
                IFILT((void *)(b ? 0x118264E0u : 0x11823A18u), a, c);
                for (i = 0; i < 8; i++) af_inj.buf[b][i] += a[i] * k * (g0 + gs * (float)(i + 1));
            }
        }
        af_inj.state[b] = st;
    }
}
#endif
/* class 0 cmd 0x61 {seq, rd, end, underruns (sat.), checksum u32 LE}: refill request and status for the ARM */
COLD static int hs_req(uint32_t ms, int end)
{
    uint8_t p[8];
    uint32_t c = hs_stat[5], u = hs_stat[2];
    p[0] = hs_seq_seen; p[1] = hs_rd; p[2] = (uint8_t)end; p[3] = (uint8_t)(u > 255 ? 255 : u);
    p[4] = (uint8_t)c; p[5] = (uint8_t)(c >> 8); p[6] = (uint8_t)(c >> 16); p[7] = (uint8_t)(c >> 24);
    if (!mb_send(0x61, p, 8)) return 0;
    hs_req_ms = ms; hs_stat[3]++;
    return 1;
}
/* Terminal mode, mic -> host: each D-STAR frame the stock DV generator starts (ring read index change) is queued here
   from the TX callback; hs_tick sends it to the ARM (class 0 cmd 0x62 {flags: 1 first / 2 last, 9 AMBE bytes in MMDVM
   order, 3 slow-data bytes}), which forwards it to the host as DSTAR_HEADER / DATA / EOT. Only while the ARM has
   terminal mode on (HS byte 62). Slow data: sync on superframe frame 0, scrambled filler otherwise. */
static uint8_t t_mode DDRBSS, t_tx DDRBSS, t_txq[4][13] DDRBSS, t_txq_w DDRBSS, t_txq_r DDRBSS;
static int t_tx_last_r DDRBSS;
uint32_t term_tx_stat[3] DDRBSS;                 /* debug: frames tapped, sent, dropped */
COLD static uint8_t brev8(uint8_t b)
{
    b = (uint8_t)((b & 0xF0) >> 4 | (b & 0x0F) << 4);
    b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
    return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
}
COLD static void term_tx_tap(int dv)
{
    int r, i;
    uint8_t *q;
    if (t_mode != 1 || !dv || tx_on) { t_tx_last_r = -1; return; }   /* terminal mode only (2 = hotspot: mic goes on
                                                   air), D-STAR key-ups only (our modes: term_our_tap) */
    r = *(volatile uint8_t *)0x1182808C;
    if (t_tx_last_r >= 0 && r != t_tx_last_r && r < 6) {
        const volatile uint8_t *f = (const volatile uint8_t *)0x1182808E + 9 * r;
        int fn = *(volatile uint16_t *)0x11827792;      /* frame number in the superframe (obj+30) */
        term_tx_stat[0]++;
        if ((uint8_t)(t_txq_w - t_txq_r) >= 4) { term_tx_stat[2]++; t_tx_last_r = r; return; }
        q = t_txq[t_txq_w & 3];
        q[0] = t_tx ? 0 : 1;                          /* first frame of this transmission */
        for (i = 0; i < 9; i++) q[1 + i] = brev8(f[i]);
        if (fn == 0) { q[10] = 0x55; q[11] = 0x2D; q[12] = 0x16; }
        else { q[10] = 0x16; q[11] = 0x29; q[12] = 0xF5; }
        t_txq_w++;
        t_tx = 1;
    }
    t_tx_last_r = r;
}
/* Terminal mode, our modes: every frame our framer builds during an RF-off key-up goes to
   the host as the MMDVM frame an MMDVM_HS receiver would deliver (control byte + raw channel bytes), in chunks: class 0
   cmd 0x65 {cmd, len, 14 bytes}, cmd 0x66 {offset, 15 bytes}; len 0 = LOST marker (ARM: mmdvm.c mmdvm_frame_start /
   _more). P25 data units are queued without status symbols, which go in as the chunks are sent. */
#define TF_N 4
#define TX_TERM_NHDR 2
typedef struct { uint8_t cmd, ctl, len, p25; uint8_t d[216]; } tf_t;   /* len: payload incl. the control byte */
static tf_t tfq[TF_N] DDRBSS;
static uint8_t tfq_w DDRBSS, tfq_r DDRBSS, tf_off DDRBSS, tf_lost DDRBSS, term_our DDRBSS;
static uint32_t tf_seen DDRBSS;
uint32_t term_tf_stat[4] DDRBSS;                 /* debug: frames tapped, messages sent, queue drops, LOST sent */
COLD static void tf_push(uint8_t cmd, uint8_t ctl, const uint8_t *s, int n, int outlen, int p25)
{
    tf_t *e;
    if ((uint8_t)(tfq_w - tfq_r) >= TF_N) { term_tf_stat[2]++; return; }
    e = &tfq[tfq_w % TF_N];
    e->cmd = cmd; e->ctl = ctl; e->len = (uint8_t)(1 + outlen); e->p25 = (uint8_t)p25;
    memcpy(e->d, s, (unsigned)n);
    tfq_w++; term_tf_stat[0]++;
}
/* after the render, every DV block of a terminal key-up in our modes */
COLD static void term_our_tap(void)
{
    if (tx_kind == 1 && dtx.n_bursts != tf_seen) {
        tf_seen = dtx.n_bursts;
        tf_push(0x1A, dtx.ctl, dtx.burst, 33, 33, 0);   /* DMR_DATA2; no wake-up CSBKs here (n_wake 0), only a packet's preambles */
    } else if (tx_kind == 2 && ytx.slot >= 5 && ytx.n_frames != tf_seen) {   /* VW: once its last block is filled */
        tf_seen = ytx.n_frames; tf_push(0x20, 0x01, ytx.frame, 120, 120, 0);
    } else if (tx_kind == 3 && ntx.n_frames != tf_seen) {
        tf_seen = ntx.n_frames; tf_push(0x40, 0x01, ntx.frame, 48, 48, 0);   /* scrambled, FSW first */
    } else if (tx_kind == 5 && ptx.duid >= 0 && ptx.slot == 9 && ptx.n_frames != tf_seen) {
        tf_seen = ptx.n_frames;                                            /* DU complete (last IMBE slot filled) */
        tf_push(ptx.duid == 0 ? 0x30 : 0x31, 0x01, ptx.D, 210, ptx.nsym / 4, 1);
    }
    tf_lost = tx_kind == 1 ? 0x1B : tx_kind == 2 ? 0x21 : tx_kind == 3 ? 0x41 : 0x32;   /* after the last frame */
}
/* P25: on-air byte j of the DU (4 dibits; status symbol "10" after every 35 data dibits) */
COLD static uint8_t p25_air(const uint8_t *D, int j)
{
    int s, v = 0, k, d;
    for (s = 4 * j; s < 4 * j + 4; s++) {
        if (s % 36 == 35) d = 2;
        else {
            k = 2 * (s - s / 36);
            d = ((D[k >> 3] >> (7 - (k & 7))) & 1) << 1 | ((D[(k + 1) >> 3] >> (7 - ((k + 1) & 7))) & 1);
        }
        v = v << 2 | d;
    }
    return (uint8_t)v;
}
COLD static uint8_t tf_byte(const tf_t *e, int i)   /* MMDVM payload byte i (0 = control) */
{
    return i == 0 ? e->ctl : e->p25 ? p25_air(e->d, i - 1) : e->d[i - 1];
}
COLD static void tf_send(void)               /* from hs_tick: one mailbox message per call */
{
    uint8_t c[16];
    const tf_t *e;
    int i, n;
    if (tfq_r == tfq_w) {                          /* drained: LOST once the transmission is over (covers aborts) */
        if (tf_lost && read_tsc() - tx_last_tsc > TX_GAP_CYC) {
            c[0] = tf_lost; c[1] = 0;
            if (mb_send(0x65, c, 2)) { tf_lost = 0; term_tf_stat[3]++; }
        }
        return;
    }
    e = &tfq[tfq_r % TF_N];
    if (tf_off == 0) {
        n = e->len < 14 ? e->len : 14;
        c[0] = e->cmd; c[1] = e->len;
        for (i = 0; i < n; i++) c[2 + i] = tf_byte(e, i);
        if (!mb_send(0x65, c, 2 + n)) return;
    } else {
        n = e->len - tf_off; if (n > 15) n = 15;
        c[0] = tf_off;
        for (i = 0; i < n; i++) c[1 + i] = tf_byte(e, tf_off + i);
        if (!mb_send(0x66, c, 1 + n)) return;
    }
    term_tf_stat[1]++;
    tf_off = (uint8_t)(tf_off + n);
    if (tf_off >= e->len) { tfq_r++; tf_off = 0; }
}
COLD static void term_tx_send(void)
{
    if (t_txq_r != t_txq_w) {
        if (mb_send(0x62, t_txq[t_txq_r & 3], 13)) { t_txq_r++; term_tx_stat[1]++; }
        return;
    }
    if (t_tx && read_tsc() - tx_last_tsc > TX_GAP_CYC) {   /* transmission over: last marker */
        uint8_t e[13] = { 2 };
        if (mb_send(0x62, e, 13)) t_tx = 0;
    }
}

/* ---- MMDVM hotspot (HS[62] == 2): band A is the host's D-STAR RF side ----
 * TX: the ARM keys band A (simulated PTT) for a host call and sets HS[63]; the stock DV generator then runs as for a
 * user key-up (preamble, sync, the host's header), but its voice frames come from the host: the vocoder posts its
 * encoder output into a 10-entry FIFO (0x11828296, 5 u16 per entry, MMDVM byte order) and the generator copies
 * entry rk into the ring at each frame boundary, so we rewrite entry rk every block (stock encoder off). Slow data:
 * the generator reads its 60-byte buffer through obj+0x950, which we point at hs_sd (brev8 of the host's scrambled
 * bytes; the generator adds the sync itself). Host frames: 4 x 12-byte slots in the HS ring (hotspot layout).
 * RX: frames, slow data, header, end and loss from band A's stock receiver (dstar_dec_a, hr_*_w) -> class 0 cmd 0x63
 * {flags (2 end, 4 lost), 9 AMBE, 3 slow data} and cmd 0x64 {offset, 14 header bytes}, in order, when the mailbox
 * is quiet. */
#define G_STATE  (*(volatile uint8_t  *)0x1182777Cu)   /* obj+8: 1 pre, 2 sync, 3 hdr, 4 voice, 5 sync, 6 sd, 7 EOT */
#define G_SDIDX  (*(volatile uint16_t *)0x11827788u)   /* obj+20: slow-data byte index 0..59 */
#define G_FN     (*(volatile uint16_t *)0x11827792u)   /* obj+30: frame number of the frame in the ring */
#define G_SDPTR  (*(volatile uint32_t *)0x118280C4u)   /* obj+0x950: slow-data source */
#define G_CE     (*(volatile uint8_t  *)0x118280CEu)   /* end requested (ARM 2/0x22) */
#define G_CF     (*(volatile uint8_t  *)0x118280CFu)
#define G_D0     (*(volatile uint8_t  *)0x118280D0u)
#define G_RK     (*(volatile uint8_t  *)0x11828295u)   /* FIFO read index (generator) */
#define G_FIFO   ((volatile uint16_t *)0x11828296u)    /* 10 x 5 u16, MMDVM byte order, high byte first */
#define G_ENC_EN (*(volatile uint32_t *)0x11828324u)   /* stock encoder posts (1 = on) */
#define HQ_N 8
volatile int hot_mode DDRBSS, hot_tap DDRBSS;
static uint8_t hq[HQ_N][12] DDRBSS, hq_w DDRBSS, hq_r DDRBSS, hq_eot DDRBSS;
static uint8_t hs_sd[60] DDRBSS;
static uint8_t ht_cur[12] DDRBSS, ht_nxt[12] DDRBSS, ht_cur_fn DDRBSS, ht_nxt_fn DDRBSS, ht_nxt_null DDRBSS;
static uint8_t ht_on DDRBSS, ht_end DDRBSS, ht_done DDRBSS;
static int ht_rk DDRBSS;
static uint32_t ht_end_blk DDRBSS;
uint32_t hot_stat[8] DDRBSS;          /* debug: TX key-ups, host frames on air, nulls, ends, RX frames, RX headers,
                                         RX ends/losses, RX queue drops */
COLD static uint8_t brev8(uint8_t b);

/* tx_common key-up: is this a host key-up? (HS[63], set by the ARM before it keyed) */
COLD static int ht_keyup(void)
{
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint8_t *m = (const volatile uint8_t *)HS_ADDR;
    int i;
    *l1dibar = HS_ADDR; *l1diwc = 16;
    for (i = 0; i < 10000 && *l1diwc; i++) ;
    ht_on = *(const volatile uint32_t *)m == HS_MAGIC && m[62] == 2 && m[63] == 1;
    if (!ht_on) return 0;
    ht_rk = -1; ht_end = 0; ht_done = 0;
    for (i = 0; i < 60; i += 3) { hs_sd[i] = 0x68; hs_sd[i + 1] = 0x94; hs_sd[i + 2] = 0xAF; }   /* brev8(16 29 F5) */
    hot_stat[0]++;
    return 1;
}
COLD static void ht_take_next(void)
{
    static const uint8_t nul[12] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8, 0x16, 0x29, 0xF5 };
    const uint8_t *f = nul;
    int i;
    ht_nxt_null = hq_r == hq_w;
    if (!ht_nxt_null) f = hq[hq_r++ % HQ_N];
    for (i = 0; i < 12; i++) ht_nxt[i] = f[i];
    ht_nxt_fn = (!ht_nxt_null && f[9] == 0x55 && f[10] == 0x2D && f[11] == 0x16) ? 0 : (uint8_t)((ht_cur_fn + 1) % 21);
}
/* every DV TX block of a host key-up, after the stock generator ran */
COLD static void ht_block(void)
{
    int rk = G_RK, i;
    volatile uint16_t *w;
    G_ENC_EN = 0;                                       /* stock encoder off: we are the FIFO's only writer */
    G_SDPTR = (uint32_t)hs_sd;                          /* stock re-points it at 6-byte boundaries */
    if (ht_rk < 0) { ht_cur_fn = 20; ht_take_next(); ht_rk = rk; }   /* the first host frame becomes frame 0 */
    if (rk != ht_rk) {                                  /* the generator just copied FIFO[ht_rk] into the ring */
        for (i = 0; i < 12; i++) ht_cur[i] = ht_nxt[i];
        ht_cur_fn = ht_nxt_fn; G_FN = ht_cur_fn;        /* sync follows the host's frame 0 */
        if (ht_nxt_null) hot_stat[2]++; else hot_stat[1]++;
        if (!ht_end && hq_eot && hq_r == hq_w) { ht_end = 1; ht_done = 1; ht_end_blk = tx_blocks; hot_stat[3]++; }
        ht_take_next();
        ht_rk = rk;
    } else if (ht_nxt_null && hq_r != hq_w) ht_take_next();         /* a late frame still makes the next boundary */
    if (rk < 10) {                                      /* the entry the generator copies at the next boundary */
        w = G_FIFO + 5 * rk;
        for (i = 0; i < 4; i++) w[i] = (uint16_t)(ht_nxt[2 * i] << 8 | ht_nxt[2 * i + 1]);
        w[4] = (uint16_t)(ht_nxt[8] << 8);
    }
    if (G_STATE == 4 && ht_cur_fn != 0) {               /* this frame's slow data goes out after its voice */
        int j = G_SDIDX;
        if (j <= 57) for (i = 0; i < 3; i++) hs_sd[j + i] = brev8(ht_cur[9 + i]);
    }
    if (ht_end) {                                       /* EOT right after the current frame once the ARM's release
                                                           (CE) is in: no slow-data payload to wait for */
        uint8_t gs = G_STATE;
        if (gs >= 1 && gs <= 6) { G_CF = 0; G_D0 = 0; }
        if (tx_blocks - ht_end_blk > 400u) G_CE = 1;    /* the ARM did not release within 200 ms: end here */
    }
}

/* RX: ordered queue of messages to the ARM */
#define HRQ_N 8
static uint8_t hrq[HRQ_N][17] DDRBSS, hrq_w DDRBSS, hrq_r DDRBSS;   /* [0] cmd, [1] len, [2..] payload */
static uint8_t hr_amb[9] DDRBSS, hr_have DDRBSS;
COLD static void hr_push(uint8_t cmd, const uint8_t *p, int len)
{
    uint8_t *e;
    int i;
    if ((uint8_t)(hrq_w - hrq_r) >= HRQ_N) { hot_stat[7]++; return; }
    e = hrq[hrq_w % HRQ_N];
    e[0] = cmd; e[1] = (uint8_t)len;
    for (i = 0; i < len; i++) e[2 + i] = p[i];
    hrq_w++;
}
COLD void hr_voice(const int16_t *s)          /* 72 soft bits (>= 8 = 1), MSB first per MMDVM byte */
{
    int i;
    for (i = 0; i < 9; i++) hr_amb[i] = 0;
    for (i = 0; i < 72; i++) if (s[i] >= 8) hr_amb[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
    hr_have = 1;
}
COLD void hr_sd(int fr, uint32_t w, int d3)   /* the slow-data word after the voice frame: emit the frame */
{
    uint8_t f[13];
    uint32_t x;
    int i;
    if (!hr_have) return;                               /* late entry: no voice yet */
    if (fr == 0) { f[10] = 0x55; f[11] = 0x2D; f[12] = 0x16; }
    else {
        /* in a stream (D[3] 2/3) stock stored the word bit-reversed per byte and descrambled: undo the XOR */
        x = (d3 == 2 || d3 == 3) ? (w ^ 0x704F93u)
            : (uint32_t)brev8((uint8_t)(w >> 16)) << 16 | (uint32_t)brev8((uint8_t)(w >> 8)) << 8 | brev8((uint8_t)w);
        f[10] = (uint8_t)(x >> 16); f[11] = (uint8_t)(x >> 8); f[12] = (uint8_t)x;
    }
    f[0] = 0;
    for (i = 0; i < 9; i++) f[1 + i] = hr_amb[i];
    hr_push(0x63, f, 13);
    hr_have = 0; hot_stat[4]++;
}
COLD void hr_event(int ev, const uint8_t *h)    /* 1 header (41 B), 2 end, 4 lost */
{
    uint8_t c[15];
    int k, i;
    if (ev == 1) {
        for (k = 0; k < 3; k++) {
            c[0] = (uint8_t)(k * 14);
            for (i = 0; i < 14; i++) c[1 + i] = k * 14 + i < 41 ? h[k * 14 + i] : 0;
            hr_push(0x64, c, 15);
        }
        hr_have = 0; hot_stat[5]++;
        return;
    }
    c[0] = (uint8_t)ev;
    for (i = 1; i < 13; i++) c[i] = 0;
    hr_push(0x63, c, 13);
    hr_have = 0; hot_stat[6]++;
}
COLD static void hr_send(void)
{
    const uint8_t *e;
    if (hrq_r == hrq_w || ipc_quiet < 2) return;
    e = hrq[hrq_r % HRQ_N];
    if (mb_send(e[0], e + 2, e[1])) hrq_r++;
}
/* hotspot host call in progress (hs_tick, every 4 ms): pull the shared slots into hq, poll the ARM every 20 ms (its
   keying state machine and refills run on these requests), report the end once the last frame is on air */
COLD static void ht_pull(const volatile uint8_t *m, uint32_t ms)
{
    uint8_t wr = m[6];
    int i;
    if (!m[5]) { hs_active = 0; hq_r = hq_w; return; }      /* the ARM dropped the call (refused or aborted) */
    while (wr != hs_rd && (uint8_t)(hq_w - hq_r) < HQ_N) {
        const volatile uint8_t *sl = m + 8 + (hs_rd % 4u) * 12u;
        for (i = 0; i < 12; i++) hq[hq_w % HQ_N][i] = sl[i];
        hq_w++; hs_rd++; hs_stat[1]++;
    }
    if (wr == hs_rd && m[7]) hq_eot = 1;
    if (ht_done) {
        if (ipc_quiet >= 2 && hs_req(ms, 1)) { ht_done = 0; hs_active = 0; hs_stat[4]++; }
        return;
    }
    if (ms - hs_req_ms >= 20u && ipc_quiet >= 2) hs_req(ms, 0);
}

/* ---- terminal mode, our modes: host frames -> band A's receivers at bit level ----
 * The ARM writes a ring at TQ_ADDR {magic, seq, active, wr, eot; 8 x 224-byte slots [cmd, n, ctl, frame...]}; the DSP
 * reads it (cache invalidate) and asks for refills with class 0 cmd 0x67 {seq, rd, ended}. During a host call band
 * A's RF receivers are off (rxm D-STAR) and each frame goes into its receiver's decode stages once per air period;
 * our vocoder's 8 kHz output is played through band A's stock D-STAR output path (term_dec: A0 opens the speaker,
 * A1 closes it), at the band's volume. */
#define TQ_ADDR  0x80001400u
#define TQ_MAGIC 0x51544D4Du                       /* "MMTQ" */
#define TQ_SLOTS 8
#define TQ_SLOT  224
volatile int trm_busy DDRBSS;
uint8_t trm_on DDRBSS, trm_kind DDRBSS;
static uint8_t tq_seq DDRBSS, tq_rd DDRBSS, trm_save_rxm DDRBSS, trm_ended DDRBSS;
static uint32_t trm_due DDRBSS, trm_last DDRBSS, trm_req_ms DDRBSS;
static int16_t trm_pcm[8][4] DDRBSS;
static uint32_t trm_pw DDRBSS, trm_pr DDRBSS;
uint32_t trm_stat[6] DDRBSS;                       /* debug: calls, frames, DMR voice bursts, DMR LC bursts, stages, ends */
static inline __attribute__((always_inline)) int dib_at(const volatile uint8_t *f, int k)
{ return (f[k >> 2] >> (6 - 2 * (k & 3))) & 3; }
static inline __attribute__((always_inline)) float lvl4(int d) { return d == 1 ? 3.0f : d == 0 ? 1.0f : d == 2 ? -1.0f : -3.0f; }
COLD static const volatile uint8_t *tq_slot(int hdr_only)   /* next unread slot, 0 if none */
{
    volatile uint32_t *ibar = (volatile uint32_t *)0x01844048u, *iwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint8_t *h = (const volatile uint8_t *)TQ_ADDR;
    uint32_t a;
    int w;
    *ibar = TQ_ADDR; *iwc = 16; for (w = 0; w < 10000 && *iwc; w++) ;
    if (hdr_only || *(const volatile uint32_t *)h != TQ_MAGIC || h[4] != tq_seq || h[6] == tq_rd) return 0;
    a = TQ_ADDR + 64u + (uint32_t)(tq_rd % TQ_SLOTS) * TQ_SLOT;
    *ibar = a; *iwc = TQ_SLOT / 4; for (w = 0; w < 10000 && *iwc; w++) ;
    return (const volatile uint8_t *)a;
}
COLD static uint32_t trm_unpack(const volatile uint8_t *s)
{
    const volatile uint8_t *f = s + 3;              /* after cmd, n, ctl */
    float *sv;
    uint8_t *dp;
    int k, n = s[1] - 1;
    last_sync[0] = blocks; nsync_seen[0] |= 1;      /* band A "present": caller-ID repeats */
    trm_stat[1]++;
    switch (s[0]) {
    case 0x1A: {                                    /* DMR burst: data sync (MS or BS) -> LC, else voice */
        uint8_t b[33];
        uint64_t y = 0;
        int ctl = s[2];
        dp = b;
        for (k = 0; k < 33; k++) dp[k] = f[k];
        for (k = 0; k < 48; k++) y = y << 1 | ((b[(108 + k) >> 3] >> (7 - ((108 + k) & 7))) & 1);
        if (y == 0xD5D7F77FD757ull || y == 0xDFF57D75DF5Dull) { dmr_rx_bits(&rxA, b, 0, 0); trm_stat[3]++; }
        else {
            burst_ok[0] = 1;
            dmr_rx_bits(&rxA, b, 1, (ctl & 0x20) ? 0 : (ctl & 7) <= 5 ? (ctl & 7) : 0);
            trm_stat[2]++;
        }
        return 120;
    }
    case 0x20:                                      /* YSF: the FICH stage refits the levels on sv[] */
        sv = ysfA.sv;
        for (k = 0; k < YSF_SYMS - YSF_SYNC_SYMS; k++) sv[k] = lvl4(dib_at(f, k + YSF_SYNC_SYMS));
        ysfA.g = 1.0f; ysfA.c = 0.0f; ysfA.active = 0; ysfA.on_grid = 1; ysfA.ready_ts = rxA.t; ysfA.ready = 1;
        return 200;
    case 0x40:                                      /* NXDN: still scrambled, the frame stage descrambles */
        sv = nxA.sv;
        for (k = 0; k < NXDN_SYMS - NXDN_SYNC_SYMS; k++) sv[k] = lvl4(dib_at(f, k + NXDN_SYNC_SYMS));
        nxA.g = 1.0f; nxA.c = 0.0f; nxA.active = 0; nxA.on_grid = 1;
        nxA.t += NXDN_FRAME_SAMPLES; nxA.ready_ts = nxA.t; nxA.ready = 1;
        return 160;
    case 0x30: case 0x31:                           /* P25 HDU / LDU / TDU, status symbols included */
        while (p25A.active && p25_rx_service(&p25A)) ;
        n = n * 4 - P25_SYNC_SYMS;
        dp = p25A.dib;
        for (k = 0; k < n && k < P25_MAX_BODY; k++) dp[k] = (uint8_t)dib_at(f, k + P25_SYNC_SYMS);
        p25A.nsym = k; p25A.want = 0; p25A.nid_done = 0; p25A.duid = -1; p25A.fly = 0;
        p25A.next_imbe = 0; p25A.lc_done = 0; p25A.es_done = 0; p25A.active = 1;
        return n >= 800 ? 360 : n >= 300 ? 165 : 30;
    }
    return 1;
}
COLD static int trm_stage(void)              /* one decode stage, as the RF band loop does */
{
    int r = trm_kind == 0x20 ? ysf_rx_service(&ysfA) : trm_kind == 0x40 ? nxdn_rx_service(&nxA)
          : (trm_kind & 0xF0) == 0x30 ? p25_rx_service(&p25A) : 0;   /* DMR decodes inside dmr_rx_bits */
    if (r) trm_stat[4]++;
    return r;
}
COLD static void trm_req(int ended)
{
    uint8_t p[3];
    p[0] = tq_seq; p[1] = tq_rd; p[2] = (uint8_t)ended;
    if (ipc_quiet >= 2 && mb_send(0x67, p, 3)) { trm_req_ms = now_ms(); if (ended) trm_ended = 0; }
}
/* every block, first thing in d74_process (m17_call_update) */
COLD void trm_tick(void)
{
    const volatile uint8_t *s, *h = (const volatile uint8_t *)TQ_ADDR;
    trm_busy = 0;
    if (!trm_on) {
        if (trm_ended) { if (now_ms() - trm_req_ms >= 20u) trm_req(1); return; }
        if (blocks & 7u) return;                    /* every 4 ms: a new host call? */
        tq_slot(1);
        if (*(const volatile uint32_t *)h != TQ_MAGIC || !h[5] || h[4] == tq_seq) return;
        tq_seq = h[4]; tq_rd = 0;
        if (!(s = tq_slot(0))) return;              /* the first frame next time */
        trm_on = 1; trm_kind = s[0]; trm_due = blocks + 200u; trm_last = blocks;   /* 100 ms prebuffer */
        trm_save_rxm = rxm[0]; rxm[0] = RXM_DSTAR; band_restart(0);   /* band A's RF receivers off */
        trm_pw = trm_pr = 0;
        t_w = 0; t_pend = 0; t_sig = 2; t_new = 1; term_call = 1;      /* term_dec: A0, our PCM */
        trm_stat[0]++;
        trm_req(0);
        return;
    }
    if (trm_stage()) { trm_busy = 1; return; }
    if ((int32_t)(blocks - trm_due) >= 0 && (s = tq_slot(0)) != 0) {
        uint32_t d = trm_unpack(s);
        tq_rd++; trm_last = blocks; trm_due = blocks + d;
        trm_busy = 1;                               /* the unpack is this block's heavy step */
    }
    tq_slot(1);
    if (blocks - trm_last > 1000u || (h[7] && h[6] == tq_rd && blocks - trm_last > 200u)) {   /* end of call */
        term_call = 2; t_end_ms = now_ms() + 200u;  /* A1 once the vocoder has drained (term_dec) */
        trm_on = 0; rxm[0] = trm_save_rxm; band_restart(0);
        trm_ended = 1; trm_stat[5]++;
        return;
    }
    if (now_ms() - trm_req_ms >= 20u) trm_req(0);
}
/* our vocoder's output, 8 kHz: vocbuf (48 kHz, ramped x6) samples 5, 11, 17, 23 of each block */
COLD void trm_pcm_put(void)
{
    if (!trm_kind || !term_call) return;
    trm_pcm[trm_pw & 7][0] = vocbuf[5]; trm_pcm[trm_pw & 7][1] = vocbuf[11];
    trm_pcm[trm_pw & 7][2] = vocbuf[17]; trm_pcm[trm_pw & 7][3] = vocbuf[23];
    trm_pw++;
}
COLD static void trm_pcm_get(int16_t pcm[4])
{
    int i;
    if (trm_pr == trm_pw) { for (i = 0; i < 4; i++) pcm[i] = 0; return; }
    if (trm_pw - trm_pr > 6u) trm_pr = trm_pw - 2u;  /* fell behind: resync */
    for (i = 0; i < 4; i++) pcm[i] = trm_pcm[trm_pr & 7][i];
    trm_pr++;
}

COLD static void hs_tick(void)
{
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    const volatile uint8_t *m = (const volatile uint8_t *)HS_ADDR;
    uint32_t ms;
    uint8_t wr, avail;
    int w;
    if (++hs_poll & 7u) return;                   /* every 4 ms */
    *l1dibar = HS_ADDR; *l1diwc = 16;
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    if (*(const volatile uint32_t *)m != HS_MAGIC) return;
    t_mode = m[62];
    hot_mode = t_mode == 2;
    hot_tap = hot_mode && !(m[61] & 1u);          /* debug: HS[61] bit 0 = stock receiver only (no tap) */
    if (t_txq_r != t_txq_w || t_tx) term_tx_send();
    else if (tfq_r != tfq_w || tf_lost) tf_send();
    else if (hrq_r != hrq_w) hr_send();
    ms = now_ms();
    if (m[4] != hs_seq_seen) {                    /* new call */
        hs_seq_seen = m[4]; hs_rd = 0; hs_active = m[5];
        hs_play_ms = ms + 60u; hs_stat[0]++; hs_stat[2] = 0; hs_stat[5] = 0;
        if (hs_active && t_mode == 2) { hq_r = hq_w; hq_eot = 0; }
        else if (hs_active) { t_w = 0; t_pend = 0; t_sig = 0; t_new = 1; term_call = 1; trm_kind = 0; term_stat[0]++; }
        hs_req(ms, 0);
        return;
    }
    if (term_call == 2 && (int32_t)(ms - t_end_ms) > 2000) term_call = 0;   /* band A never ran term_dec */
    if (!hs_active) return;
    if (t_mode == 2) { ht_pull(m, ms); return; }
    wr = m[6];
    avail = (uint8_t)(wr - hs_rd);
    if ((int32_t)(ms - hs_play_ms) >= 0) {
        if (avail) {
            const volatile uint8_t *slot = m + 8 + (hs_rd % 6u) * 9u;
            for (w = 0; w < 9; w++) hs_frame[w] = slot[w];
            hs_rd++; avail--; hs_stat[1]++;
            hs_deliver(hs_frame);
        } else if (m[7]) {
            if (hs_req(ms, 1)) {                  /* call over: final status to the ARM; A1 after the audio */
                hs_active = 0; hs_stat[4]++;
                if (term_call == 1) { t_end_ms = ms + 200u; term_call = 2; }
            }
            return;
        } else { hs_stat[2]++; hs_deliver(ambe_null); term_stat[5]++; }
        hs_play_ms += 20u;
    }
    if (avail <= 3 && !m[7] && ms - hs_req_ms >= 20u && ipc_quiet >= 2) hs_req(ms, 0);
}
#else
COLD static void hs_tick(void) {}
COLD static void term_tx_tap(int dv) { (void)dv; }
volatile int term_call;
int term_dec(void *st, void *out) { (void)st; (void)out; return 0; }
volatile int hot_mode, hot_tap;
void hr_voice(const int16_t *s) { (void)s; }
void hr_sd(int fr, uint32_t w, int d3) { (void)fr; (void)w; (void)d3; }
void hr_event(int ev, const uint8_t *h) { (void)ev; (void)h; }
static int ht_keyup(void) { return 0; }
static void ht_block(void) {}
static uint8_t ht_on, t_mode, term_our;
static void term_our_tap(void) {}
volatile int trm_busy;
uint8_t trm_on, trm_kind;
void trm_tick(void) {}
void trm_pcm_put(void) {}
#define TX_TERM_NHDR 2
#endif

#ifdef HOST
static const char tx_buzz[49] = {0,1,1,1,0,0,0,0,1,1,0,1,0,0,0,0,0,0,1,1,0,1,1,1,1,0,1,1,1,0,1,0,0,1,0,0,1,1,1,1,1,1,0,0,0,1,1,0,1};
#endif
static const char tx_sil[49]  = {1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,1,1,0,1,0,1,0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,1,1,0,0,1,1,1,0,0,0,0,0,1};

#ifdef DMR_XCODE
/* Microphone audio -> this FIFO, which the DMR voice bursts drain 3 frames at a time (YSF / NXDN / P25 their own
   way): xombe's encoder takes the mic stream itself (vocoder/xe.c, steps per block, xe_tx_block / xe_tx_steps). */
#define XQ_N 8
#define XQ_BITS 88                                   /* AMBE+2: 49 bits; P25: IMBE 88 bits */
static char xq[XQ_N][XQ_BITS] DDRBSS;
static imbe_enc_t ienc DDRBSS;                       /* P25, YSF VW: IMBE quantizer state (prediction history) */
static int ienc_st;                                  /* P25: IMBE stage pending (1 quantize, 2 history), 0 = none */
static char ienc_d[88];
static int xq_head, xq_count, xq_cap = 4;
COLD static void xq_push(const char *d)
{
    int i, w;
    if (xq_count >= xq_cap) { xq_head = (xq_head + 1) % XQ_N; xq_count--; xq_drop++; }   /* drop the oldest */
    w = (xq_head + xq_count) % XQ_N;
    if (TX_IMBE) for (i = 0; i < 88; i++) xq[w][i] = d ? d[i] : imbe_null[i];
    else for (i = 0; i < 49; i++) xq[w][i] = d ? d[i] : tx_sil[i];
    xq_count++; xq_frames++;
}
COLD static void tx_voice(void *ctx, char d[49])
{
    int i;
    (void)ctx;
    xq_cap = XQ_N;                                   /* voice is flowing: let the FIFO absorb the 3-frame bursts */
    if (!xq_count) { xq_under++; for (i = 0; i < 49; i++) d[i] = tx_sil[i]; return; }
    for (i = 0; i < 49; i++) d[i] = xq[xq_head][i];
    xq_head = (xq_head + 1) % XQ_N; xq_count--;
}
COLD static void tx_imbe(void *ctx, char d[88])               /* P25, YSF VW */
{
    int i;
    (void)ctx;
    xq_cap = XQ_N;
    if (!xq_count) { xq_under++; for (i = 0; i < 88; i++) d[i] = imbe_null[i]; return; }
    for (i = 0; i < 88; i++) d[i] = xq[xq_head][i];
    xq_head = (xq_head + 1) % XQ_N; xq_count--;
}
/* the call's first voice slot is near (about 4 frames). IMBE frames predict from the one before, so every frame that goes
   through the quantizer must be sent: a frame made earlier would be dropped from the FIFO, and the receiver's history would
   not match ours (distorted for the first 0.1 s) */
COLD static int imbe_due(void)
{
    return tx_kind == 5 ? ptx.phase >= P25_TX_LDU                           /* the HDU is going out */
         : ytx.phase >= YSF_TX_VOICE && (ytx.fn > 0 || ytx.sym >= 384);     /* the end of the last header */
}
/* P25: one IMBE stage (stage 1 ran with the model); returns 1 if it ran */
COLD static int ienc_stage(void)
{
    uint32_t t0, dt;
    if (!ienc_st) return 0;
    t0 = read_tsc();
    if (ienc_st == 1) { imbe_enc_quant(&ienc, ienc_d); ienc_st = 2; }
    else { imbe_enc_update(&ienc, ienc_d); ienc_st = 0; xq_push(ienc_d); }
    dt = read_tsc() - t0;
    if (dt > ienc_cyc_max[ienc_st == 0]) ienc_cyc_max[ienc_st == 0] = dt;
    return 1;
}
#else
COLD static void tx_voice(void *ctx, char d[49])
{
    const char *s = ((tx_vf++ / 30) & 1) ? tx_sil : tx_buzz;
    int i;
    (void)ctx;
    for (i = 0; i < 49; i++) d[i] = s[i];
}
COLD static void tx_imbe(void *ctx, char d[88]) { int i; (void)ctx; for (i = 0; i < 88; i++) d[i] = imbe_null[i]; }
#endif

/* DV mode: amplitude = factor x measured peak of the stock D-STAR GMSK output (+-1200 Hz nominal;
   DMR outer symbol = +-1944 Hz = 1.62x). The stock generator keeps running underneath. */
#ifndef TX_DV_K
#define TX_DV_K 1.68f, 1.68f, 1.68f, 1.68f, 1.9f, 1.9f, 1.9f, 1.9f
#endif
/* DC added to the DMR baseband (x stock D-STAR peak): shifts the carrier to cancel the radio-to-hotspot
   frequency offset (hotspot debug fit 2026-11-25: about -550 Hz, ~0.47 x D-STAR peak) */
#ifndef TX_DV_DC
#define TX_DV_DC 0.40f, 0.48f, 0.56f, 0.64f, 0.40f, 0.48f, 0.56f, 0.64f
#endif
#ifndef TX_POL_ALT
#define TX_POL_ALT 0                      /* 1: odd settings use inverted polarity */
#endif
static const float tx_dv_k[8] = { TX_DV_K };
#ifdef M17_SWEEP
/* debug: M17 TX deviation (x TX_M17_DEV) and carrier offset (DC, x stock D-STAR peak ~ 1200 Hz) per key-up, by
   tx_setting (transmission count since boot mod 8), to find what an MMDVM hotspot decodes with the lowest BER */
#ifndef M17_SW_DEV
#define M17_SW_DEV 1.00f, 0.70f, 0.80f, 0.90f, 1.10f, 1.25f, 1.00f, 1.00f
#endif
#ifndef M17_SW_DC
#define M17_SW_DC 0, 0, 0, 0, 0, 0, 0.15f, -0.15f
#endif

static const float m17_sw_dev[8] = { M17_SW_DEV };
static const float m17_sw_dc[8]  = { M17_SW_DC };
#endif
static const float tx_dv_dc[8] = { TX_DV_DC };

#define TX_PRE_BLOCKS 200                 /* 100 ms of stock D-STAR first: measure its peak */
#ifdef TX_MEASURE
/* measurement: odd settings keep stock D-STAR on air for 2 s first (key-up transient vs DMR start);
   DC staircase in symbol units (1 = amp/3 = 648 Hz nominal), 4 wake bursts (240 ms) per step,
   step = (burst index / 4) % 6, burst index is in CSBK byte 3 */
#ifdef TX_MEAS_STAIR
#define TX_PRE(s) (((s) & 1) ? 4000u : (uint32_t)TX_PRE_BLOCKS)
static const float tx_meas_dc[6] = { 0.0f, 0.3f, 0.6f, 0.9f, 1.2f, -0.3f };
#else
#define TX_PRE(s) ((uint32_t)TX_PRE_BLOCKS)
#endif
#else
#define TX_PRE(s) ((uint32_t)TX_PRE_BLOCKS)
#endif

/* High-pass pre-compensation. The radio's modulation path is AC coupled (2026-11-25 meas2: added DC
   reaches the air only as a transient decaying within tens of ms), so the DMR baseband loses its
   low-frequency content (burst means). Pre-distort with the inverse of a first-order high-pass of
   time constant tau: y = x + s / (tau*fs), s = leaky integral of x (leak TX_HPC_LEAK s keeps it
   bounded: the cascade is then a high-pass with time constant ~TX_HPC_LEAK). 0 = off. */
#ifndef TX_HPC_MS
#define TX_HPC_MS 0, 10, 15, 22, 33, 50, 75, 110
#endif
#ifndef TX_HPC_LEAK
#define TX_HPC_LEAK 0.5f
#endif
static const float tx_hpc_ms[8] = { TX_HPC_MS };
static float tx_hpc_s;
#ifdef TX_MEASURE
static int tx_bal, tx_bal_sum;          /* measurement: zero-mean balance byte search during the pre-roll */
#endif

COLD static void dump_capture(const int16_t *out);

#ifdef TX_WATCH
/* debug: which DSP state words change around PTT release. Each block of a DV/FM TX, the W_N words at W_BASE are
   compared with their previous values. Words changing in blocks [W_N0, W_N1) (0.5-1.5 s after key-up) are "busy"
   and ignored; for every other word the first change after W_N1 is logged (block, index, old, new; first W_EV
   events), then the word is marked busy. Also the block of the last non-zero stock output sample. Streamed after
   the TX: 0xAA = event, 0xAB = summary (total blocks, last non-zero block, events). */
#define W_N 2048
#define W_N0 1000u
#define W_N1 3000u
#define W_EV 240
#ifndef HOST
#define W_BASE ((volatile uint32_t *)0x11827800)
#else
static uint32_t w_fake[W_N];
#define W_BASE w_fake
#endif
static uint32_t w_prev[W_N] DDRBSS, w_busy[W_N / 32] DDRBSS, w_ev[W_EV][3] DDRBSS;
static uint32_t w_blocks, w_lastnz, w_nev, w_rel;
static int w_pos = -1, w_tx, w_have;
COLD static void watch_start(int txn)
{
    int i;
    if (w_pos >= 0) return;
    for (i = 0; i < W_N; i++) w_prev[i] = W_BASE[i];
    for (i = 0; i < W_N / 32; i++) w_busy[i] = 0;
    w_blocks = 0; w_lastnz = 0; w_nev = 0; w_rel = 0; w_tx = txn; w_have = 1;
}
COLD static void watch_block(const int16_t *out)
{
    int i;
    if (w_pos >= 0 || !w_have) return;
    for (i = 0; i < 24; i++) if (out[i]) { w_lastnz = w_blocks; break; }
#ifndef HOST
    if (!w_rel && *(volatile uint8_t *)0x118280CE) w_rel = w_blocks + 1;   /* stock DV generator: PTT released */
#endif
    for (i = 0; i < W_N; i++) {
        uint32_t v = W_BASE[i], m = 1u << (i & 31);
        if (v == w_prev[i]) continue;
        if (!(w_busy[i >> 5] & m) && w_blocks >= W_N0) {
            if (w_blocks < W_N1) w_busy[i >> 5] |= m;
            else {
                if (w_nev < W_EV) { w_ev[w_nev][0] = w_blocks | ((uint32_t)i << 16); w_ev[w_nev][1] = w_prev[i]; w_ev[w_nev][2] = v; }
                w_nev++;
                w_busy[i >> 5] |= m;
            }
        }
        w_prev[i] = v;
    }
    w_blocks++;
}
COLD static void watch_pump(void)
{
    int free_slots = (q_head - q_tail - 1 + QLEN) % QLEN;
    uint32_t n = w_nev < W_EV ? w_nev : W_EV;
    if (w_pos < 0) {
        if (!w_have || read_tsc() - tx_last_tsc < 10u * TX_GAP_CYC) return;
        w_pos = 0;
    }
    if (free_slots < 8) return;
    if ((uint32_t)w_pos < n) {
        enqueue3(0, 0xAA000000u | ((uint32_t)(w_tx & 0xFF) << 16) | (uint32_t)w_pos, w_ev[w_pos][0], w_ev[w_pos][1], w_ev[w_pos][2]);
        w_pos++;
    } else {
        enqueue3(0, 0xAB000000u | ((uint32_t)(w_tx & 0xFF) << 16), w_blocks, w_lastnz, w_nev | (w_rel << 16));
        w_pos = -1; w_have = 0;
    }
}
#endif

#ifdef TX_TAIL
/* debug: ring of the last TAIL_N blocks of every DV/FM transmission, taken at tx_common entry (stock generator
   output before DMR overwrites it) + per-block state word (T+0 flags | byte 0x11826708 << 16 | T+24 << 24);
   streamed after the TX ends: 0xA7 = 6 samples/packet, 0xA8 = 3 state words/packet, 0xA9 = block count */
#define TAIL_N 800
static int16_t tail_buf[TAIL_N * 12] DDRBSS;     /* every 2nd sample: 24 kHz */
static uint32_t tail_inf[TAIL_N] DDRBSS;
static uint32_t tail_w, tail_tsc0;
static int tail_pos = -1, tail_tx, tail_have;
COLD static void tail_rec(const int16_t *out)
{
    uint32_t k = tail_w % TAIL_N;
    int i;
    if (tail_pos >= 0) return;                               /* still streaming the previous one */
    for (i = 0; i < 12; i++) tail_buf[k * 12 + i] = out[2 * i];
#ifndef HOST
    tail_inf[k] = (uint32_t)*(volatile uint16_t *)0x11827448 | ((uint32_t)*(volatile uint8_t *)0x11826708 << 16)
                | ((uint32_t)*(volatile uint8_t *)0x11827460 << 24);
#else
    tail_inf[k] = 0;
#endif
    tail_w++; tail_have = 1;
}
COLD static void tail_pump(void)
{
    int free_slots = (q_head - q_tail - 1 + QLEN) % QLEN, k;
    uint32_t nv = tail_w < TAIL_N ? tail_w : TAIL_N, first = tail_w - nv;
    if (tail_pos < 0) {
        if (!tail_have || read_tsc() - tx_last_tsc < 10u * TX_GAP_CYC) return;
        tail_pos = 0;
    }
    if (free_slots < 8) return;
    k = tail_pos;
    if (k < (int)(nv * 2)) {                                 /* samples: 2 packets per block */
        uint32_t b = (first + (uint32_t)k / 2) % TAIL_N;
        const int16_t *v = tail_buf + b * 12 + (k % 2) * 6;
        enqueue3(0, 0xA7000000u | ((uint32_t)(tail_tx & 0xFF) << 16) | (uint32_t)k,
                 ((uint32_t)(uint16_t)v[0] << 16) | (uint16_t)v[1], ((uint32_t)(uint16_t)v[2] << 16) | (uint16_t)v[3],
                 ((uint32_t)(uint16_t)v[4] << 16) | (uint16_t)v[5]);
    } else if (k < (int)(nv * 2 + (nv + 2) / 3)) {           /* state words: 3 per packet */
        int j = k - (int)nv * 2, m;
        uint32_t w[3];
        for (m = 0; m < 3; m++) w[m] = (uint32_t)(j * 3 + m) < nv ? tail_inf[(first + (uint32_t)(j * 3 + m)) % TAIL_N] : 0;
        enqueue3(0, 0xA8000000u | ((uint32_t)(tail_tx & 0xFF) << 16) | (uint32_t)j, w[0], w[1], w[2]);
    } else {
        enqueue3(0, 0xA9000000u | ((uint32_t)(tail_tx & 0xFF) << 16), tail_w, nv, tx_last_tsc - tail_tsc0);
        tail_pos = -1; tail_have = 0; return;
    }
    tail_pos++;
}
#endif

COLD static void m17_tx_voice(void *ctx, uint8_t c2[8])
{
    static const uint8_t sil[8] = { 0x01, 0x00, 0x09, 0x43, 0x9C, 0xE4, 0x21, 0x08 };   /* Codec2 3200 silence */
    int i;
    (void)ctx;
    if (c2d && c2s_enc_pop(c2d, c2)) return;
    if (m17_drain) m17_tx_stop(&mtx);         /* PTT released and the queue is empty: this frame is the last */
    for (i = 0; i < 8; i++) c2[i] = sil[i];
}
/* the destination from the UR field ("M17" + up to 5 chars, ARM txcfg.dst/src bytes): "dddM" (3 digits + module)
   -> "M17-ddd M", "ALL" -> @ALL (broadcast through the linked reflector: must be typed deliberately), else the text
   (ECHO = the gateway's echo, INFO, ...). A bare "M17" is no M17 target: the key-up stays D-STAR, so nothing reaches
   a live reflector by accident (user's rule, 2026-12-11). */
COLD static int m17_tx_setup(void)
{
    char d[12], c[12];
    int i, n = 0;
    for (i = 0; i < 8; i++) {
        uint32_t w = i < 4 ? txcfg.dst : txcfg.src;
        char ch = (char)((w >> (8 * (i & 3))) & 0xFF);
        if (ch <= ' ' || ch > '~' || n >= 5) break;
        d[n++] = ch;
    }
    d[n] = 0;
    if (n == 0) return 0;
    if (n == 3 && d[0] == 'A' && d[1] == 'L' && d[2] == 'L') { d[0] = '@'; d[1] = 'A'; d[2] = 'L'; d[3] = 'L'; d[4] = 0; }
    else if (n == 4 && d[0] >= '0' && d[0] <= '9' && d[1] >= '0' && d[1] <= '9' && d[2] >= '0' && d[2] <= '9'
             && d[3] >= 'A' && d[3] <= 'Z') {
        char m = d[3];
        c[0] = 'M'; c[1] = '1'; c[2] = '7'; c[3] = '-'; c[4] = d[0]; c[5] = d[1]; c[6] = d[2]; c[7] = ' '; c[8] = m; c[9] = 0;
        for (i = 0; i <= 9; i++) d[i] = c[i];
    }
    for (i = 0; i < (int)sizeof mtx; i++) ((char *)&mtx)[i] = 0;
    if (m17_call_encode(d, mtx.lsf.dst)) return 0;
    for (n = 0; n < 8 && txcfg.call[n] > ' '; n++) c[n] = txcfg.call[n];
    c[n] = 0;
    if (!n || m17_call_encode(c, mtx.lsf.src)) return 0;
    mtx.lsf.type[0] = (uint8_t)(M17_TYPE_VOICE_3200 >> 8); mtx.lsf.type[1] = (uint8_t)M17_TYPE_VOICE_3200;
    mtx.n_pre = m17_npre_ovr ? m17_npre_ovr : TX_M17_NPRE;
    mtx.n_lsf = m17_nlsf_ovr ? m17_nlsf_ovr : TX_M17_NLSF;
    mtx.n_lead = m17_nlead_ovr == 31 ? 0 : m17_nlead_ovr ? m17_nlead_ovr : TX_M17_NLEAD;
    m17_drain = 0;
    mtx.voice = m17_tx_voice;
    if (!c2d) return 0;
    c2s_enc_start(c2d);
    c2_mode = 0;
    return 1;
}
/* status records 0xA500002D..2F (M17 TX), called from status_tick */
#ifdef DBG_TXCYC
/* debug: the DV TX hook (stock generator + tx_common) per call: worst duration, calls over 100k cycles, worst
   interval between calls and intervals over 1.25 blocks (late: the output buffer was not refilled in time) */
static uint32_t txc_prev, txc_dmax, txc_gmax, txc_nlong, txc_nlate, txc_n, txc_wpre, txc_wxe;
/* the hook's part before the encoder steps per call, by 20k buckets (last: >= 100k); calls over 130k cycles whose
   encoder steps took over 20k (else the part before them made the call long) */
static uint32_t txc_preh[6], txc_long_xe, txc_long_pre, txc_wstock, txc_wblk;
/* the worst call's encoder steps: count | key-up number << 8 | how << 24 (xe_run_how), kinds, longest step */
static uint32_t txc_wsteps, txc_wkinds, txc_wlong;
/* late intervals by cause: the TX hook call before it > 100k, else d74_process (RX) before it > 60k, else neither
   (the stock firmware's own work); the RX part's worst duration at a late interval */
static uint32_t txc_late_tx, txc_late_rx, txc_late_other, txc_late_rxmax, txc_lastd;
#endif
COLD static void m17_tx_status(void)
{
#ifdef DBG_TXCYC
    /* type 0 / 0xA5000018: worst duration, calls > 100k | late intervals << 16, worst interval (cycles) */
    enqueue3(0, 0xA5000018u, txc_dmax, (txc_nlong & 0xFFFF) | txc_nlate << 16, txc_gmax);
    /* 0xA5000019: calls; the worst call's cycles before the encoder steps and in them */
    enqueue3(0, 0xA5000019u, txc_n, txc_wpre, txc_wxe);
    /* 0xA500001C: pre-step buckets 0-5 (16 bits each); 0xA500001D: long calls (> 130k) from the steps, from before */
    enqueue3(0, 0xA500001Cu, (txc_preh[0] & 0xFFFF) | txc_preh[1] << 16, (txc_preh[2] & 0xFFFF) | txc_preh[3] << 16,
             (txc_preh[4] & 0xFFFF) | txc_preh[5] << 16);
    /* c: the worst call's TX block number (16 bits) | its stock generator's cycles >> 4 << 16 */
    enqueue3(0, 0xA500001Du, txc_long_xe, txc_long_pre, (txc_wblk & 0xFFFF) | (txc_wstock >> 4) << 16);
    /* 0xA5000017: the worst call's encoder steps: count | key-up number << 8 | how << 24, kinds, longest step */
    enqueue3(0, 0xA5000017u, txc_wsteps, txc_wkinds, txc_wlong);
    /* 0xA5000016: late intervals after a long TX call | after a long RX block << 16, others, RX worst at a late one */
    enqueue3(0, 0xA5000016u, (txc_late_tx & 0xFFFF) | txc_late_rx << 16, txc_late_other, txc_late_rxmax);
#if WALK
    /* 0xA500001E: walk state | try << 8 | DROP requests sent << 16, the ARM's status word (released | DV sub << 8 |
       PTT state << 16 | DSP-control state << 24) and its counters (drops | keys << 8 | fails << 16 | releases << 24) */
    walk_read();
    enqueue3(0, 0xA500001Eu, (uint32_t)walk_st | (uint32_t)walk_try << 8 | walk_n[WOP_DROP] << 16,
             walk_arm[0] == WALK_MAGIC ? walk_arm[1] : 0xFFFFFFFFu, walk_arm[2]);
    /* 0xA500001F: the ARM's raw band states (PTT A | PTT B << 8 | DV sub A << 16 | DV sub B << 24) */
    enqueue3(0, 0xA500001Fu, walk_arm[3], 0, 0);
#endif
#endif
    /* type 0 / 0xA500002D: M17 TX encoder: frames | dropped << 16, pops while empty | M17 frames sent << 16,
         mic source | gain code << 4 | tx kind << 8
       type 0 / 0xA500002E: mic peak x32768 since the last report: TX input, 0x11827370, 0x11827390
       type 0 / 0xA500002F: encoder worst cycles >> 4: dft | nlp << 16, refine | voicing << 16, lsps | pack << 16 */
    if (c2d) {
        enqueue3(0, 0xA500002Du, (c2s_enc_stat(c2d, 0) & 0xFFFF) | c2s_enc_stat(c2d, 1) << 16,
                 (c2s_enc_stat(c2d, 2) & 0xFFFF) | mtx.n_frames << 16, (uint32_t)mic_src | (uint32_t)mic_gain_code << 4 | (uint32_t)tx_kind << 8);
        enqueue3(0, 0xA500002Eu, mic_pk[0], mic_pk[1], mic_pk[2]);
        mic_pk[0] = mic_pk[1] = mic_pk[2] = 0;
        enqueue3(0, 0xA500002Fu, (m17e_cyc_max[0] >> 4 & 0xFFFF) | (m17e_cyc_max[1] >> 4) << 16,
                 (m17e_cyc_max[2] >> 4 & 0xFFFF) | (m17e_cyc_max[3] >> 4) << 16, (m17e_cyc_max[4] >> 4 & 0xFFFF) | (m17e_cyc_max[5] >> 4) << 16);
    }
}

/* per RX block: 1 while our digital transmission is on air: the receivers pause. The radio hears nothing but its own
   carrier then, and the RX and TX hooks share each 0.5 ms block: a busy RX block (the DMR front end and decoder
   still on the other slot's call, up to 170k cycles) pushed the TX hook so late that the modulator lost blocks:
   up to 41 blocks (100 symbols) per call, and the hotspot heard a TS2 key-up on TS1 or not at all (12/2026, TX on
   TS2 while TS1 talks; 0 lost blocks = TS2 every time). M17 from the start (the Codec2 encoder needs the cycles),
   the others after 16 blocks (the received voice fades out over the first 8, inj_update). Afterwards the encoder
   lets go of the shared Codec2 work space (M17 RX decodes again) */
COLD static int m17_tx_hold(void)
{
    int on = tx_on && (tx_kind == 4 || tx_blocks > 16u) && tx_last_tsc && (read_tsc() - tx_last_tsc) < TX_GAP_CYC;
    if (!on && c2d && tx_kind == 4) c2s_enc_stop(c2d);
    return on;
}

/* this block's 8 samples of the 16 kHz mic stream (source mic_src; peaks of all candidates into mic_pk), and the
   gain to int16 full scale (mic_gain_code) */
COLD static const float *mic_block(float *gain)
{
    const float *srcs[3];
    float g = 32768.0f;
    int k, j;
    srcs[0] = tx_in; srcs[1] = (const float *)0x11827370u; srcs[2] = (const float *)0x11827390u;
#ifdef HOST
    srcs[1] = srcs[2] = tx_in;
#endif
    for (k = 0; k < 3; k++) if (srcs[k]) for (j = 0; j < 8; j++) {
        float a = srcs[k][j] < 0 ? -srcs[k][j] : srcs[k][j];
        uint32_t v = (uint32_t)(a > 65535.0f ? 65535.0f * 32768.0f : a * 32768.0f);
        if (v > mic_pk[k]) mic_pk[k] = v;
    }
    if (mic_gain_code) {
        float g2 = 1.0f; int e = mic_gain_code - 8;
        for (k = 0; k < (e < 0 ? -e : e); k++) g2 *= 1.41421356f;
        g = e < 0 ? g / g2 : g * g2;
    }
    *gain = g;
    return srcs[mic_src];
}

/* every DV TX block of an M17 key-up: mic -> encoder, one encoder stage */
COLD static void m17_tx_block(void)
{
    float gain;
    const float *mic = mic_block(&gain);
    if (mic && !m17_drain) c2s_enc_pcm16k(c2d, mic, 8, gain);   /* released: drain only */
    {
        int st = c2s_enc_stage(c2d);
        uint32_t t = read_tsc();
        if (c2s_enc_step(c2d)) {
            int kd = c2s_enc_stage_kind(st);
            t = read_tsc() - t;
            if (kd >= 0 && kd < 6 && t > m17e_cyc_max[kd]) m17e_cyc_max[kd] = t;
        }
    }
}

#ifdef DMR_XCODE
#define TX_DIRECT_KIND(k) (((k) >= 1 && (k) <= 3) || (k) == 5)    /* DMR, YSF, NXDN, P25 */
static int xe_need_init;
static float xe_gain_ysf;
float m_powf(float x, float y);                     /* vocoder/mini_libc.c */
/* every DV TX block of a DMR / YSF / NXDN / P25 key-up: mic -> direct encoder, one encoder step (step = 0: this
   block builds a YSF / NXDN frame, the encoder waits; P25: a pending IMBE stage takes the block instead) */
/* encoder steps from t_start's block while the next one is expected to end within limit cycles of t_start
   (expected: that stage's worst so far, at most 1.5 x its average; 88k before its first run; with first, the first step runs
   regardless), until the frame is done (its xe_step result returned) or no input waits (XE_IDLE); XE_BUSY: the frame
   goes on in a later block */
static int xe_run_n;                                  /* steps the last xe_run ran */
/* the worst cycles seen for each stage and part (xe_next_part) since boot: the estimate a step is scheduled by. Not
   per key-up and not an average: the stages' parts differ up to 4x (an2s: 18k average, 55k for its transform) and
   the tracker is nearly free for the first frames of a key-up, then 55k; an average-based estimate let five steps
   into one block (153k cycles, 12/2026) */
static uint32_t xe_est_max[XE_STEP_KINDS][4];
#ifdef DBG_TXCYC
/* debug: the last xe_run's first four step kinds (8 bits each), its longest step (cycles | kind << 24), and whether
   its first step was forced (1) or ran with no statistics for its kind yet (2) */
static uint32_t xe_run_kinds, xe_run_long, xe_run_how;
#endif
COLD static int xe_run(uint32_t t_start, uint32_t limit, int first, char d[49])
{
    int kind, part, r, n = 0;
    xe_run_n = 0;
#ifdef DBG_TXCYC
    xe_run_kinds = 0; xe_run_long = 0; xe_run_how = first ? 1u : 0u;
#endif
    for (;;) {
        uint32_t t0 = read_tsc(), dt;
        if (n || !first) {
            int k = xe_next_kind();
            uint32_t est;
            if (k < 0) return XE_IDLE;
            if (k >= XE_STEP_KINDS) k = 0;
            est = xe_est_max[k][xe_next_part() & 3];
            if (!est) {
                est = 88000u;
#ifdef DBG_TXCYC
                if (!n) xe_run_how |= 2u;
#endif
            }
            if (t0 - t_start + est > limit || n >= 64) return XE_BUSY;
        }
        part = xe_next_part() & 3;
        r = xe_step(d, &kind);
        dt = read_tsc() - t0;
        if (r == XE_IDLE) return r;
        if ((unsigned)kind >= XE_STEP_KINDS) kind = 0;
        if (dt > xe_cyc_max[kind]) xe_cyc_max[kind] = dt;
        xe_cyc_sum[kind] += dt; xe_cyc_n[kind]++;
        if (dt > xe_est_max[kind][part]) xe_est_max[kind][part] = dt;
#ifdef DBG_TXCYC
        if (n < 4) xe_run_kinds |= (uint32_t)kind << (8 * n);
        if (dt > (xe_run_long & 0xFFFFFFu)) xe_run_long = (dt > 0xFFFFFFu ? 0xFFFFFFu : dt) | (uint32_t)kind << 24;
#endif
        xe_steps++;
        n++; xe_run_n = n;
        if (r != XE_BUSY) {
            if (xe_steps > xe_steps_max) xe_steps_max = xe_steps;
            xe_steps = 0;
            return r;
        }
    }
}

/* the TX hook's encoder part, before the render: key-up init, the block's mic samples; xe_tx_steps (after the
   whole hook, d74_txmod_dv_c) then runs the steps that fit what the block has left */
static int xe_tx_go;
COLD static void xe_tx_block(int step)
{
    float gain;
    const float *mic;
    if (xe_need_init) {   /* the key-up block is busy enough (147k cycles with the encoder's init, 12/2026): the */
        if (xe_need_init == 2) {                      /* encoder's state in the next block, the rest in the one after */
            xe_set_model_only(TX_IMBE);
            xe_init_a();
        } else if (xe_need_init == 1) {
            xe_init_b();
            xe_gain_ysf = m_powf(10.0f, (ytx.vw ? TX_YSF_VW_GAIN_DB : TX_YSF_GAIN_DB) * 0.05f);
        }
        xe_need_init--;
        return;
    }
    mic = mic_block(&gain);
    if (mic) xe_pcm16k(mic, 8, tx_kind == 2 ? gain * xe_gain_ysf : gain);
    xe_tx_go = step;
}

COLD static void xe_tx_steps(void)
{
    char d[49];
    int r;
#ifdef DBG_TXCYC
    xe_run_n = 0; xe_run_kinds = 0; xe_run_long = 0; xe_run_how = 0;
#endif
    if (!xe_tx_go) return;
    xe_tx_go = 0;
    if (ienc_st) {                                    /* P25: an IMBE stage (up to ~50k) takes a block with room, */
        static int wait;                              /* or the next one after two blocks without */
        if (read_tsc() - tx_blk_t0 + 50000u <= XE_TX_BUDGET || ++wait > 2) { ienc_stage(); wait = 0; }
        return;
    }
    {
        /* a stage that never fits what the block has left (P25's model, ~46k, after a busy render) would stall the
           encoder: after two blocks without a step, the next block runs one regardless */
        static int starved;
        r = xe_run(tx_blk_t0, XE_TX_BUDGET, starved >= 2, d);
        starved = xe_run_n ? 0 : starved + 1;
    }
    if (r == XE_VOICE) {
        xq_push(d); xe_frames++;
#ifdef DMR_XCODE_TAP
        {   /* debug: the encoder's AMBE+2 frame (0xAD: 49 bits MSB first in 7 bytes; seq = frame number) */
            uint8_t b[7] = {0}; int i;
            for (i = 0; i < 49; i++) if (d[i]) b[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
            enqueue3(0, 0xAD000000u | ((uint32_t)(tx_n & 0xFF) << 16) | (xe_frames & 0xFFFF),
                     ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3],
                     ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) | ((uint32_t)b[6] << 8), 0);
        }
#endif
    }
    else if (TX_IMBE && (r == XE_SILENCE || r == XE_MODEL) && !imbe_due()) xe_frames++;     /* too early: not sent */
    else if (r == XE_SILENCE && TX_IMBE) {                            /* the null frame, into our history as well: the */
        int i;                                                        /* receiver decodes it and predicts from it */
        for (i = 0; i < 88; i++) ienc_d[i] = imbe_null[i];
        ienc_st = 2;
        xe_frames++;
    }
    else if (r == XE_SILENCE) { xq_push(0); xe_frames++; }
    else if (r == XE_MODEL) {                                         /* P25: IMBE stage 1, then 2 and 3 */
        const xe_model_t *m = xe_model();
        imbe_enc_begin(&ienc, m->w0, m->L, m->Vl, m->Ml, TX_P25_GAIN);
        ienc_st = 1;
        xe_frames++;
    }
}

#ifdef DBG_XEBENCH
/* memory probe: cycles to read n bytes of DDR (code area, read only) word by word, first and second pass, and of L2 */
COLD static uint32_t mp_read(const volatile uint32_t *p, unsigned n)
{
    uint32_t t0 = read_tsc(), s = 0;
    unsigned i;
    for (i = 0; i < n / 4; i += 4) s += p[i] + p[i + 1] + p[i + 2] + p[i + 3];
    mp_res[5] += s & 1;            /* keep the loads */
    return read_tsc() - t0;
}
COLD static void mp_probe(void)
{
    const volatile uint32_t *d = (const volatile uint32_t *)0xC2040000u, *l2 = (const volatile uint32_t *)0x11834000u;
    mp_res[0] = mp_read(d, 4096);
    mp_res[1] = mp_read(d, 4096);
    (void)mp_read(d + 2048, 16384);
    mp_res[2] = mp_read(d + 2048, 16384);
    (void)mp_read(d + 8192, 32768);
    mp_res[3] = mp_read(d + 8192, 32768);
    mp_res[4] = mp_read(l2, 4096);
}
#endif
#ifdef DBG_XEBENCH
/* debug: the direct encoder runs while the radio receives, on a synthetic signal (one step per block, as in TX), so
   its cycle statistics (0xA5000050..56) come without transmitting. 2.4 s cycle: 1.4 s voiced (pulse train, f0
   gliding 90..220 Hz, two resonators), 0.6 s noise, 0.4 s silence. */
COLD static void xe_bench_block(void)
{
    static int init, n;
    static float ph, y1, y2, z1, z2;
    static uint32_t lcg = 1;
    float x[8];
    int k;
    if (tx_on) return;
    if (!init) { xe_set_model_only(0); xe_init(); init = 1; return; }
    if ((n & 0x3FFF) == 0) { mp_probe(); n += 8; return; }
    for (k = 0; k < 8; k++, n++) {
        int t = n % 38400;                                       /* 2.4 s at 16 kHz */
        float v = 0.0f, f0, o;
        lcg = lcg * 1664525u + 1013904223u;
        if (t < 22400) {
            f0 = 90.0f + 130.0f * (float)t / 22400.0f;
            ph += f0 / 16000.0f;
            if (ph >= 1.0f) { ph -= 1.0f; v = 1.0f; }
            o = v + 1.80f * y1 - 0.90f * y2; y2 = y1; y1 = o;  /* ~700 Hz resonance */
            v = o + 0.9f * z1 - 0.81f * z2; z2 = z1; z1 = v;    /* ~2.3 kHz resonance */
            v *= 0.05f;
        } else if (t < 32000) {
            v = 0.05f * ((float)(int32_t)lcg * (1.0f / 2147483648.0f));
        }
        x[k] = v;
    }
    xe_pcm16k(x, 8, 32768.0f);
    {
        char d[49];
        int r = xe_run(read_tsc(), XE_BENCH_BUDGET, 1, d);
        if (r != XE_IDLE && r != XE_BUSY) xe_frames++;
    }
}
#endif
#endif

/* POCSAG page TX (src/arm/pager_tx.c). The ARM writes a page job into free shared RAM; this side runs it:
 *   job seen (px_tick, every 50 ms)  -> PG_REQ: cmd 0x69 {KEY} to the ARM every 50 ms, which presses PTT on the page
 *                                       band (task 0xF, as the MMDVM hotspot does); no key-up within PG_KEY_MS: fail
 *   FM key-up while PG_REQ (tx_common) -> PG_AIR: the whole transmission is the page (px_block): carrier lead-in,
 *                                       preamble and batches as 2-FSK +-4.5 kHz, then carrier
 *   page sent / failed               -> PG_END: cmd 0x69 {DONE, result} every 50 ms until the key-down (the ARM
 *                                       releases PTT on the first one), at most PG_END_MS
 * A DV key-up while PG_REQ fails the job (not an FM band). Status word for the ARM: seq << 8 | result. */
#define PG_ADDR    0x80001D00u
#define PG_MAGIC   0x50475458u            /* "PGTX" */
#define PG_TEXT    100
#define PG_ST_OFS  31                     /* status word 0x80001D7C */
#define PG_KEY_OFS 30                     /* the ARM's key-up mark 0x80001D78 */
#ifndef PG_AMP
#define PG_AMP     4000.0f                /* +-4.5 kHz in the FM path's output units: calibrate on the radio */
#endif
#ifndef PG_LEAD
#define PG_LEAD    200                    /* blocks (100 ms) of carrier before the preamble: PA and pager settle */
#endif
#define PG_KEY_MS  2500u
#define PG_END_MS  3000u
enum { PG_IDLE, PG_REQ, PG_AIR, PG_END };
enum { PGOP_KEY = 1, PGOP_DONE = 2 };
enum { PGR_SENT = 0, PGR_BAD = 1, PGR_NOKEY = 2, PGR_NOTFM = 3, PGR_ABORT = 4 };
typedef struct { uint32_t magic, seq, ric, rate, len; char text[PG_TEXT]; } px_job_t;   /* rate: 0..2 | amp << 16 */
#ifdef HOST
uint32_t sim_page[32];                     /* hook_sim SIM_PAGE ([30]: key mark, set by hook_sim) */
uint32_t sim_page_st, sim_page_ops;        /* status word; KEY requests | DONE << 16 */
#endif
static px_job_t px_job;
static uint32_t px_cw[64];
static pocsag_mod_t px_mod;
static volatile int px_state, px_on;
static int px_air;                         /* this key-up is a DMR data job */
static int px_dmr;                         /* the job is DMR data (rate bit 9): 1 waiting or on the air, 2 it was the last job */
static int px_lead, px_div, px_res, px_done_ok;
static uint32_t px_seq_done, px_seq, px_t, px_tsend;
static float px_amp;
PGTEXT static int px_read(void)
{
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    int w;
    *l1dibar = PG_ADDR; *l1diwc = 32;              /* invalidate the 128 B in L1D */
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    for (w = 0; w < (int)(sizeof px_job / 4); w++) ((uint32_t *)&px_job)[w] = ((const volatile uint32_t *)PG_ADDR)[w];
#else
    { int w; for (w = 0; w < (int)(sizeof px_job / 4); w++) ((uint32_t *)&px_job)[w] = sim_page[w]; }
#endif
    return px_job.magic == PG_MAGIC && px_job.seq != px_seq_done;
}
PGTEXT static void px_finish(int res)
{
    uint32_t v;
    px_seq_done = px_seq; px_res = res; px_state = PG_END; px_t = now_ms(); px_tsend = px_t - 1000u; px_done_ok = 0;
    v = px_seq << 8 | (uint32_t)res;
#ifndef HOST
    {
        volatile uint32_t *l1dwbar = (volatile uint32_t *)0x01844040u, *l1dwwc = (volatile uint32_t *)0x01844044u;
        int w;
        ((volatile uint32_t *)PG_ADDR)[PG_ST_OFS] = v;
        *l1dwbar = PG_ADDR + 4u * PG_ST_OFS; *l1dwwc = 1;
        for (w = 0; w < 10000 && *l1dwwc; w++) ;
    }
#else
    sim_page_st = v;
#endif
}
PGTEXT static int px_send(int op)                  /* 1 = the mailbox took it */
{
    uint8_t p[4];
    p[0] = (uint8_t)op; p[1] = (uint8_t)px_res; p[2] = (uint8_t)px_seq; p[3] = (uint8_t)px_state;
#ifdef HOST
    sim_page_ops += op == PGOP_KEY ? 1u : 1u << 16;
    return 1;
#else
    return mb_send(0x69, p, 4);
#endif
}
/* the ARM's mark of its own key-up (word 30 = the job's seq, written just before it presses PTT): only that key-up
   is the page; a beacon, a digipeat or the user's PTT meanwhile is an ordinary transmission */
PGTEXT static uint32_t px_keymark(void)
{
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    int w;
    *l1dibar = PG_ADDR + 4u * PG_KEY_OFS; *l1diwc = 1;
    for (w = 0; w < 10000 && *l1diwc; w++) ;
    return ((const volatile uint32_t *)PG_ADDR)[PG_KEY_OFS];
#else
    return sim_page[PG_KEY_OFS];
#endif
}
/* ---- stream jobs (job rate bit 8): POCSAG batches from UniPager over USB (src/arm/mmdvm.c 0x50).
 * Ring in shared RAM, little-endian words:
 *   0x80001140 ARM: magic "PGST", wr (batches written), end (wr at the host's SET_MODE 0, 0 none), flush (wr to skip to),
 *              gen (changes with each open of the ring: the DSP then starts at rd = wr)
 *   0x80001180 DSP: rd (batches taken), our ms clock (the ARM's timer), last flush applied, gen seen
 *   0x800011C0 8 slots of 68 bytes: 17 codewords MSB first, as the host sent them
 * The ring outlives a job: a job ends only with the ring empty (after 2 idle batches, 0.9 s; at once with the end
 * mark); batches written later start the next job (ARM). Flush only between batches. ---- */
#define PS_ADDR   0x80001140u
#define PS_MAGIC  0x50475354u              /* "PGST" */
#define PS_SLOTS  8u
#define PS_STREAM 0x100u
#define PX_DMR    0x200u                   /* DMR data (src/arm/dmr_sms.c): preambles << 16, len = bursts, ric = destination */
#define PS_IDLE_N 2                        /* idle batches after the host's data before the job ends (0.9 s) */
#ifdef HOST
uint32_t sim_pgst[32 + 8 * 17];            /* hook_sim SIM_PGST: header [0..15], DSP line [16..31], slots [32..] */
#define PS_BASE sim_pgst
#else
#define PS_BASE ((volatile uint32_t *)PS_ADDR)
#endif
static uint32_t ps_hdr[5], ps_rd, ps_flushed, ps_gen, ps_ms, ps_half;   /* ps_ms: our clock, + 1 every 2 blocks */
#define PS_MS() ps_ms
static int px_stream, ps_idle;             /* ps_idle: idle batches queued since the host's last one */
PGTEXT static void ps_inv(uint32_t a, int words)
{
#ifndef HOST
    volatile uint32_t *l1dibar = (volatile uint32_t *)0x01844048u, *l1diwc = (volatile uint32_t *)0x0184404Cu;
    int w;
    *l1dibar = a; *l1diwc = (uint32_t)words;
    for (w = 0; w < 10000 && *l1diwc; w++) ;
#else
    (void)a; (void)words;
#endif
}
PGTEXT static int ps_read_hdr(void)
{
    int i;
    ps_inv(PS_ADDR, 5);
    for (i = 0; i < 5; i++) ps_hdr[i] = PS_BASE[i];
    return ps_hdr[0] == PS_MAGIC;
}
PGTEXT static void ps_publish(uint32_t ms)
{
    PS_BASE[16] = ps_rd; PS_BASE[17] = ms; PS_BASE[18] = ps_flushed; PS_BASE[19] = ps_gen;
#ifndef HOST
    {
        volatile uint32_t *l1dwbar = (volatile uint32_t *)0x01844040u, *l1dwwc = (volatile uint32_t *)0x01844044u;
        int w;
        *l1dwbar = PS_ADDR + 64u; *l1dwwc = 4;
        for (w = 0; w < 10000 && *l1dwwc; w++) ;
    }
#endif
}
PGTEXT static void ps_flush_apply(void)
{
    if (ps_hdr[4] != ps_gen) { ps_gen = ps_hdr[4]; ps_rd = ps_hdr[1]; ps_flushed = ps_hdr[3]; }   /* a new open */
    if (ps_hdr[3] && ps_hdr[3] != ps_flushed) { ps_rd = ps_hdr[3]; ps_flushed = ps_hdr[3]; }
    if (ps_hdr[1] - ps_rd > PS_SLOTS) ps_rd = ps_hdr[1];   /* wr out of reach (a restart of one side): empty */
}
/* stream job on the air: batches from the ring into the modulator, idle batches in gaps */
PGTEXT static void ps_topup(uint32_t ms)
{
    int i, k;
    if (pocsag_mod_left(&px_mod) >= 34 || px_mod.done) return;
    if (px_mod.ncw && px_mod.bit >= px_mod.nbits) return;   /* the tail has begun: later data is the next job's */
    if (!ps_read_hdr()) return;                    /* the ARM took the ring away: the stream ends */
    ps_flush_apply();
    while (pocsag_mod_room(&px_mod) >= 17 && ps_rd != ps_hdr[1]) {
        uint32_t a = PS_ADDR + 128u + (ps_rd % PS_SLOTS) * 68u;
        const volatile uint8_t *b = (const volatile uint8_t *)PS_BASE + 128u + (ps_rd % PS_SLOTS) * 68u;
        ps_inv(a & ~63u, 32);
        for (k = 0; k < 17; k++)
            px_cw[(px_mod.ncw + k) & (POCSAG_TX_CWBUF - 1)] =
                (uint32_t)b[4 * k] << 24 | (uint32_t)b[4 * k + 1] << 16 | (uint32_t)b[4 * k + 2] << 8 | b[4 * k + 3];
        pocsag_mod_more(&px_mod, 17);
        ps_rd++; ps_idle = 0;
    }
    if (ps_rd == ps_hdr[1] && pocsag_mod_left(&px_mod) < 17 && !(ps_hdr[2] && ps_hdr[2] == ps_hdr[1])
        && ps_idle < PS_IDLE_N) {
        uint32_t ib[17];
        pocsag_idle_batch(ib);
        for (i = 0; i < 17; i++) px_cw[(px_mod.ncw + i) & (POCSAG_TX_CWBUF - 1)] = ib[i];
        pocsag_mod_more(&px_mod, 17);
        ps_idle++;
    }
    ps_publish(ms);
}

/* ---- DMR data as a job (texts, src/arm/pager_tx.c ds_air): the ready-coded bursts, 26 bytes each, from the MMDVM terminal's
 * queue area (not in use outside of that mode), checked by their sum in the job's first text word ---- */
#define SB_ADDR   0x80001400u
#define SB_BURSTS 24
static uint8_t sb_buf[26 * SB_BURSTS] DDRBSS;
#ifdef HOST
uint8_t sim_sb[26 * SB_BURSTS];
#endif
PGTEXT static int sb_read(void)
{
    uint32_t sum = 0, want = *(const uint32_t *)px_job.text;
    int i, n = 26 * (int)px_job.len;
#ifdef HOST
    const uint8_t *m = sim_sb;
#else
    const volatile uint8_t *m = (const volatile uint8_t *)SB_ADDR;
#endif
    if (px_job.len < 1 || px_job.len > SB_BURSTS) return 0;
    ps_inv(SB_ADDR, (n + 63) / 64 * 16);
    for (i = 0; i < n; i++) { sb_buf[i] = m[i]; sum = sum * 31u + sb_buf[i]; }
    return sum == want;
}
/* a walk (tx_align) drops the carrier between its wake-up and the call: the job goes on */
PGTEXT static int px_walking(void)
{
#if WALK
    return px_dmr == 1 && walk_st != W_OFF && walk_st != W_WAKE && walk_st != W_TALK;
#else
    return 0;
#endif
}
/* key-up of a data job, once the channel's settings are read: the call has no voice, only the packet */
PGTEXT static void px_dmr_setup(void)
{
    dtx.data_only = 1; dtx.n_hdr = 0; dtx.n_term = 0;
    if (px_state == PG_END) return;                /* late: nothing to send any more */
    dtx.data = sb_buf; dtx.n_data = (int)px_job.len; dtx.n_dpre = (int)(px_job.rate >> 16 & 63u);
    dtx.data_dst = px_job.ric; dtx.dst = px_job.ric; dtx.flco = 3;
}
/* received data bursts -> ARM, cmd 0x6A, two messages each: {part | band << 1 | slot << 2 | number << 4, data type, 13 bytes}, {.., 12 bytes} */
#define DR_N 4
static uint8_t dr_q[DR_N][28], dr_w, dr_r, dr_part;
#ifdef DBG_SMS
static uint16_t dr_lost;
#endif
PGTEXT static void on_data(void *ctx, int dt, const unsigned char *bits)
{
    uint8_t *q = dr_q[dr_w % DR_N];
    int i;
    if ((uint8_t)(dr_w - dr_r) >= DR_N) {
#ifdef DBG_SMS
        dr_lost++;
#endif
        return;
    }
    q[0] = (uint8_t)(((int)(intptr_t)ctx & 1) << 1 | ts_of((int)(intptr_t)ctx & 1, rxs[(int)(intptr_t)ctx & 1]->lc_ts) << 2 | (dr_w & 15) << 4); q[1] = (uint8_t)dt;
    for (i = 2; i < 28; i++) q[i] = 0;
    for (i = 0; i < 196; i++) if (bits[i < 98 ? i : i + 20]) q[2 + (i >> 3)] |= (uint8_t)(0x80 >> (i & 7));
    dr_w++;
#ifdef HOST
    { extern void sim_data(int, const uint8_t *); sim_data(dt, q + 2); dr_r = dr_w; }
#endif
}
#ifndef HOST
PGTEXT static int dr_pending(void) { return dr_r != dr_w; }
PGTEXT static void dr_send(void)
{
    uint8_t p[16], *q = dr_q[dr_r % DR_N];
    int i, n = dr_part ? 12 : 13;
    p[0] = (uint8_t)(q[0] | dr_part); p[1] = q[1];
    for (i = 0; i < n; i++) p[2 + i] = q[2 + (dr_part ? 13 : 0) + i];
    if (!mb_send(0x6A, p, 2 + n)) return;
    if (dr_part) dr_r++;
    dr_part ^= 1;
}
/* On a quiet channel the stock DSP sends the ARM nothing at all, so its waits and retries (dmr_sms.c, positions) would stand
   still: while the ARM asks for it (1 = every 50 ms, 2 = every second), an empty 0x6A message (data type 0) calls it */
#define TICK_ADDR 0x80001EBCu                  /* the last word of the position packet's two lines: the ARM's alone */
static uint8_t tick_n, tick_on;
PGTEXT static int tick_due(void) { return tick_on; }
PGTEXT static void tick_send(void)
{
    static const uint8_t p[2] = { 0, 0 };
    if (mb_send(0x6A, p, 2)) tick_on = 0;
}
PGTEXT static void tick_poll(void)              /* every 50 ms */
{
    uint32_t v;
    ps_inv(TICK_ADDR & ~63u, 16);
    v = *(const volatile uint32_t *)TICK_ADDR;
    if (tick_n < 255) tick_n++;
    if (v == 1u || (v == 2u && tick_n >= 20)) { tick_n = 0; tick_on = 1; }
}
#endif

#ifndef HOST
/* who is on the channels, for what the radio sends by itself (src/arm/pager_tx.c DSP_CH), 4 bits a band: voice within 2 s on
   an unknown slot, TS1, TS2 (a call that fades must not look like a free slot); bit 3 = a repeater's downlink (its CACH) within 1 s */
PGTEXT static uint32_t ch_state(void)
{
    static uint32_t n_cach[2], cach_blk[2];
    uint32_t m = 0;
    int b, s;
    for (b = 0; b < 2; b++) {
        if (rxs[b]->n_cach_ok != n_cach[b]) { n_cach[b] = rxs[b]->n_cach_ok; cach_blk[b] = blocks | 1u; }
        for (s = 0; s < 3; s++) if (vc_blk[b][s] && blocks - vc_blk[b][s] + 1u < 4001u) m |= 1u << (4 * b + s);
        if (cach_blk[b] && blocks - cach_blk[b] + 1u < 2001u) m |= 8u << (4 * b);
    }
    return m;
}
#endif

#if defined(DBG_SMS) && !defined(HOST)
/* SMSLOG=1: how far a received DMR answer got, for the ARM's log (src/arm/pager_tx.c ds_log), every 50 ms. Per band 8 x 16 bits: data
   syncs, voice syncs, CACH read, then dmr_rx dg[4], dropped for the colour code; then magic, per band {receiving, polarity
   proven, colour code heard + 1, wanted + 1} (4 bits each), bursts lost << 16 | waiting for the mailbox, blocks */
#define SLOG_ADDR  0x80001B80u
PGTEXT static void sms_log(void)
{
    volatile uint32_t *l1dwbar = (volatile uint32_t *)0x01844040u, *l1dwwc = (volatile uint32_t *)0x01844044u;
    volatile uint16_t *h = (volatile uint16_t *)SLOG_ADDR;
    volatile uint32_t *m = (volatile uint32_t *)SLOG_ADDR;
    uint32_t st = 0;
    int b, k, w;
    for (b = 0; b < 2; b++) {
        const dmr_rx_t *r = rxs[b];
        h[8 * b] = (uint16_t)r->n_sync_data; h[8 * b + 1] = (uint16_t)r->n_sync_voice; h[8 * b + 2] = (uint16_t)r->n_cach_ok;
        for (k = 0; k < 4; k++) h[8 * b + 3 + k] = r->dg[k];
        h[8 * b + 7] = (uint16_t)r->n_cc_drop;
        st |= ((uint32_t)!skipping[b] | (uint32_t)(r->pol_ok != 0) << 4 | ((uint32_t)(r->cc_rx + 1) & 15u) << 8 | ((uint32_t)(r->cc_want + 1) & 15u) << 12) << (16 * b);
    }
    m[9] = st; m[10] = (uint32_t)dr_lost << 16 | (uint8_t)(dr_w - dr_r); m[11] = blocks;
    m[8] = 0x474F4C53u;                            /* "SLOG" */
    *l1dwbar = SLOG_ADDR; *l1dwwc = 12;
    for (w = 0; w < 10000 && *l1dwwc; w++) ;
}
#endif

/* every block (cp_account) */
PGTEXT static void px_tick(void)
{
    uint32_t ms;
    int txing;
    if (++ps_half >= 2) { ps_half = 0; ps_ms++; }
    if (++px_div < 100) return;                    /* every 50 ms */
    px_div = 0;
    ms = now_ms();
#ifndef HOST
    {   /* our clock for the ARM (its waits for answers, src/arm/pager_tx.c DSP_MS), in the line that is ours alone */
        volatile uint32_t *l1dwbar = (volatile uint32_t *)0x01844040u, *l1dwwc = (volatile uint32_t *)0x01844044u;
        int w;
        ((volatile uint32_t *)DD_ST)[1] = ms; ((volatile uint32_t *)DD_ST)[2] = ch_state();
        *l1dwbar = DD_ST; *l1dwwc = 3;
        for (w = 0; w < 10000 && *l1dwwc; w++) ;
    }
    tick_poll();
#ifdef DBG_SMS
    sms_log();
#endif
#endif
    txing = read_tsc() - tx_last_tsc < TX_GAP_CYC;
    if (px_state != PG_AIR && ps_read_hdr()) { ps_flush_apply(); ps_publish(PS_MS()); }   /* the ARM's clock, flushes */
    switch (px_state) {
    case PG_IDLE:
        if (px_read()) { px_seq = px_job.seq; px_res = 0; px_state = PG_REQ; px_t = ms; px_tsend = ms - 1000u; px_dmr = (px_job.rate & PX_DMR) != 0; }
        break;
    case PG_REQ:
        if (ms - px_t > PG_KEY_MS) px_finish(PGR_NOKEY);
        else if (ms - px_tsend >= 50u) { px_tsend = ms; px_send(PGOP_KEY); }
        break;
    case PG_AIR:
        if (!txing && !px_walking()) { px_on = 0; px_finish(PGR_ABORT); }    /* TX ended under us: the user's PTT, TOT */
        break;
    default:                                       /* PG_END */
        if (ms - px_tsend >= 50u) { px_tsend = ms; if (px_send(PGOP_DONE)) px_done_ok = 1; }
        /* until the key-down, and at least one DONE through the mailbox (the ARM's result; else it stays armed) */
        if ((!txing && px_done_ok) || ms - px_t > PG_END_MS) { px_on = 0; px_state = PG_IDLE; }
        break;
    }
}
/* key-up (tx_common): is this transmission the page? */
PGTEXT static int px_keyup(int dv)
{
    char t[PG_TEXT];
    int n, len;
    uint32_t mark;
    if (px_state == PG_IDLE && !px_seq_done) return 0;
    mark = px_keymark();
    if (px_dmr) {                                  /* 2 = this key-up is the job, as DMR */
        if (!dv) {                                 /* FM: also when the band changed while the walk listened (the ARM lets go) */
            if (mark == px_seq && (px_state == PG_REQ || px_state == PG_AIR)) px_finish(PGR_NOTFM);
            return 0;
        }
        if (px_state == PG_END && mark == px_seq_done) return 2;
        if (px_state == PG_AIR && px_walking()) {
            if (mark == px_seq) return 2;
            px_finish(PGR_ABORT);                  /* the user pressed PTT while the walk listened: this is their call */
            return 0;
        }
        if (px_state != PG_REQ || mark != px_seq) return 0;
        if (!sb_read()) { px_finish(PGR_BAD); return 2; }
        px_state = PG_AIR;
        return 2;
    }
    if (px_state == PG_END && mark == px_seq_done && !dv) {   /* the ARM's key-up came after the job ended: carrier */
        px_on = 1; px_lead = 0; px_mod.done = 1; return 1;
    }
    if (px_state != PG_REQ || mark != px_seq) return 0;
    if (dv) { px_finish(PGR_NOTFM); return 0; }
    px_stream = (px_job.rate & PS_STREAM) != 0;
    if (px_stream) {                               /* UniPager: preamble, then the ring (ps_topup) */
        px_on = 1;
        if (!ps_read_hdr() || (ps_flush_apply(), ps_rd == ps_hdr[1])) {   /* no ring (664 Off), or nothing to send */
            px_lead = 0; px_mod.done = 1; px_finish(PGR_ABORT); return 1;
        }
        pocsag_mod_init(&px_mod, px_cw, 0, 1);
        ps_idle = 0;
        ps_topup(PS_MS());
        px_amp = (px_job.rate >> 16) ? (float)(px_job.rate >> 16) : PG_AMP;
        px_lead = PG_LEAD; px_state = PG_AIR;
        return 1;
    }
    len = px_job.len > PG_TEXT ? PG_TEXT : (int)px_job.len;
    len = pocsag_tx_text(px_job.text, len, t, PG_TEXT);
    {   /* ric: bits 0-20 the RIC, bits 24-25 sub-RIC ^ 3 (0 = D), bit 26 a numeric page (on A) */
        uint32_t ric = px_job.ric & ~(7u << 24);
        n = ric && ric < (1u << 21) ? pocsag_tx_codewords(ric, px_job.ric >> 26 & 1u ? POCSAG_TX_NUM : (int)(px_job.ric >> 24 & 3u) ^ 3, t, len, px_cw, 64) : -1;
    }
    px_on = 1;                                     /* the mic stays off the air either way */
    if (n <= 0) { px_lead = 0; px_mod.done = 1; px_finish(PGR_BAD); return 1; }
    pocsag_mod_init(&px_mod, px_cw, n, (int)(px_job.rate & 0xFFu));
    px_amp = (px_job.rate >> 16) ? (float)(px_job.rate >> 16) : PG_AMP;
    px_lead = PG_LEAD; px_state = PG_AIR;
    return 1;
}
/* every FM TX block while px_on: the page replaces the stock FM chain's output */
PGTEXT static void px_block(int16_t *out)
{
    float f[24];
    int i, k = 0;
    if (px_lead > 0) px_lead--;
    else if (px_state == PG_AIR && !px_mod.done) {
        if (px_stream) ps_topup(PS_MS());
        k = pocsag_mod_render(&px_mod, f, 24);
        if (px_mod.done) px_finish(PGR_SENT);
    }
    for (i = 0; i < 24; i++) {
        int v = i < k ? (int)(f[i] * px_amp) : 0, lim = (int)tx_lim - 1;   /* the DAC wraps above tx_lim */
        out[i] = (int16_t)(v > lim ? lim : v < -lim ? -lim : v);
    }
}

/* own position (menu 654): the ARM publishes it shortly after the key-up. Looked for every 4 ms until the first frame that
   would carry it: YSF DN until its headers are out, M17 until its LSF */
COLD static void tx_pos_poll(void)
{
    int i;
    if (tx_kind == 2) {
        if (ytx.vw || ytx.has_pos || ytx.phase > YSF_TX_HDR || !pos_read()) return;
        for (i = 0; i < 20; i++) ytx.pos[i] = pos_dat[i];
        ytx.has_pos = 1;
    } else if (tx_kind == 4) {
        if ((mtx.lsf.type[1] & M17_TYPE_GNSS) || mtx.phase > M17_TX_PRE || !pos_read()) return;
        mtx.lsf.type[1] |= M17_TYPE_GNSS;
        for (i = 0; i < 14; i++) mtx.lsf.meta[i] = pos_dat[20 + i];
        m17_lsf_set_crc(&mtx.lsf);
    }
}

#ifdef HOST
int sim_pos_state(void) { return ytx.has_pos | ytx.phase << 4 | (mtx.lsf.type[1] & M17_TYPE_GNSS ? 2 : 0) | mtx.phase << 8; }
#endif
COLD static void tx_common(int16_t *out, int dv)
{
    uint32_t now = read_tsc();
    int i;
    now_ms();
    if (now - tx_last_tsc > TX_GAP_CYC) {           /* key-up */
        tx_n++;
#ifdef TX_TAIL
        if (tail_pos < 0) { tail_w = 0; tail_tx = (int)tx_n; tail_tsc0 = now; }
#endif
#ifdef TX_WATCH
        watch_start((int)tx_n);
#endif
        CR_EV(1, (uint32_t)tx_kind, (uint32_t)walk_st);
#ifdef DBG_TXCYC
        txs_on = 0;
#endif
        tx_blocks = 0; tx_peak = 0; tx_bursts = 0; tx_amp_used = 0; tx_clamped = 0; tx_dmr_peak = 0; tx_dc = 0; tx_hpc_s = 0; tx_rel = 0; tx_after = 0; tx_rel_back = 0;
#ifdef TX_MEASURE
        tx_bal = 0; tx_bal_sum = 1 << 30;
#endif
        tx_dv = dv;
        tx_on = tx_n <= TX_SWEEP && ((TX_MODES >> dv) & 1);
        px_on = 0; dd_live = 0;
        i = px_keyup(dv);
        px_air = i == 2;                            /* a DMR data job */
        if (i == 1) tx_on = 0;                      /* a page job: this FM key-up is the page */
        if (!dv || !ht_keyup()) ht_on = 0;
        else tx_on = 0;                             /* MMDVM hotspot host key-up: stock D-STAR carries host frames */
        {
            uint32_t dst = TX_DST, src = TX_SRC, flco = TX_FLCO, cc = 1;
            tx_slot = TX_SLOT;
            tx_kind = 1;
            if (tx_on && dv && txcfg_read()) {
                if ((txcfg.mode & 0xFF) == 2) {                    /* UR "YSF"/"YSFnn": System Fusion */
                    int k;
                    tx_kind = 2;
                    for (k = 0; k < (int)sizeof ytx; k++) ((char *)&ytx)[k] = 0;
                    for (k = 0; k < 10; k++) {
                        char c = k < 8 ? txcfg.call[k] : ' ';
                        ytx.src[k] = (c >= '!' && c <= '~') ? c : ' ';
                        ytx.dst[k] = '*';
                    }
                    ytx.dgid = (int)(txcfg.dst & 0x7F);
                    {                                       /* radio ID: 5 characters from the callsign (FNV-1a) */
                        static const char rc[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
                        uint32_t h = 2166136261u;
                        for (k = 0; k < 10; k++) h = (h ^ (uint8_t)ytx.src[k]) * 16777619u;
                        for (k = 0; k < 5; k++) { ytx.rid[k] = rc[h % 62u]; h /= 62u; }
                    }
                    ytx.n_hdr = TX_YSF_NHDR; ytx.n_term = TX_YSF_NTERM;
                    ytx.vw = (txcfg.mode >> 29) & 1;               /* menu 653 (ARM) */
                    ytx.voice = tx_voice; ytx.imbe = tx_imbe;
                } else if ((txcfg.mode & 0xFF) == 3) {             /* UR "NXnnn": NXDN, src = NXDN ID, RAN in bits 24.. */
                    int k;
                    tx_kind = 3;
                    for (k = 0; k < (int)sizeof ntx; k++) ((char *)&ntx)[k] = 0;
                    ntx.src = txcfg.src & 0xFFFF; ntx.dst = txcfg.dst & 0xFFFF;
                    ntx.grp = ((txcfg.mode >> 8) & 0xFF) != 3;
                    ntx.ran = (int)((txcfg.mode >> 24) & 0x3F);
                    ntx.n_pre = TX_NXDN_NPRE; ntx.n_hdr = TX_NXDN_NHDR; ntx.n_term = TX_NXDN_NTERM;
                    ntx.voice = tx_voice;
                    if (!ntx.src) tx_on = 0;                       /* no NXDN ID set: stay D-STAR */
                } else if ((txcfg.mode & 0xFF) == 4) {             /* UR "M17...": M17, Codec2 from the mic */
                    tx_kind = 4;
                    if (!m17_tx_setup()) tx_on = 0;                /* no MY callsign / encoder: stay D-STAR */
#ifdef DMR_XCODE
                } else if ((txcfg.mode & 0xFF) == 5) {             /* UR "P25nnn" / "Unnn": P25 group / unit call, src = DMR ID */
                    int k;
                    tx_kind = 5;
                    for (k = 0; k < (int)sizeof ptx; k++) ((char *)&ptx)[k] = 0;
                    ptx.src = txcfg.src & 0xFFFFFF;
                    ptx.unit = (txcfg.mode >> 20) & 1;             /* UR "U<id>": unit-to-unit call */
                    ptx.dst = txcfg.dst & (ptx.unit ? 0xFFFFFF : 0xFFFF);
                    ptx.nac = (txcfg.mode & (1u << 21)) ? (txcfg.mode >> 8) & 0xFFF   /* menu 998 (ARM) */
                                                        : P25_TX_NAC_DEFAULT;
                    ptx.n_pre = TX_P25_NPRE; ptx.n_term = TX_P25_NTERM;
                    ptx.voice = tx_imbe;
                    if (!ptx.src) tx_on = 0;                       /* no DMR ID set: stay D-STAR */
#endif
                } else if ((txcfg.mode & 0xFF) != 1) tx_on = 0;    /* UR is not a DMR/YSF/NXDN/M17/P25 target: stock D-STAR */
                else {
                    dst = txcfg.dst; flco = (txcfg.mode >> 8) & 0xFF;
                    tx_slot = ((txcfg.mode >> 16) & 0xFF) == 1 ? 1 : 2;
                    if (((txcfg.mode >> 28) & 1u) || ((txcfg.mode >> 24) & 0xF)) cc = (txcfg.mode >> 24) & 0xF;
                    if (txcfg.src) src = txcfg.src;
                }
            }
            if (tx_kind == 1 && !src) tx_on = 0;                   /* no DMR ID set (menu 993): stay D-STAR */
            tx_setting = tx_on ? (int)((tx_n - 1) % 8) : 0xFF;
            if (tx_on) {
                for (i = 0; i < (int)sizeof dtx; i++) ((char *)&dtx)[i] = 0;
                dtx.src = src; dtx.dst = dst; dtx.flco = (int)flco; dtx.cc = (int)cc;
            }
        }
        if (px_air && (!tx_on || tx_kind != 1)) { px_air = 0; tx_on = 0; if (px_state == PG_AIR) px_finish(PGR_NOTFM); }   /* not a DMR channel */
        if (tx_on) {
            dtx.dup = TX_DUP; dtx.shift_syms = TX_SHIFT_OF(tx_setting);
            dtx.n_wake = TX_WAKE; dtx.n_hdr = TX_NHDR; dtx.n_term = 2;
            if (px_air) px_dmr_setup();
#ifdef TX_MEASURE
            dtx.csbko = 0x3D;                 /* preamble CSBK for the whole key-up: hotspot stays idle, logs every burst */
            dtx.n_wake = 1000000;
            dtx.tag = 0xA0 | tx_setting;
#endif
            dtx.amp = tx_amp_tab[tx_setting];
            dtx.voice = tx_voice;
            tx_pol = (TX_POL_ALT && (tx_setting & 1)) ? -1 : 1;
#ifdef HOST
            tx_vf = 0;
#endif
#ifdef DMR_XCODE
            xq_head = 0; xq_count = 0; xq_cap = TX_IMBE ? XQ_N : 4; imbe_enc_init(&ienc); ienc_st = 0;
            xq_under = 0; xq_drop = 0; xq_frames = 0;
            ienc_cyc_max[0] = ienc_cyc_max[1] = 0;
            xe_need_init = TX_DIRECT_KIND(tx_kind) ? 3 : 0;   /* 3: nothing in the key-up block, see xe_tx_block */
            { int k; for (k = 0; k < XE_STEP_KINDS; k++) xe_cyc_max[k] = xe_cyc_sum[k] = xe_cyc_n[k] = 0; }
            xe_steps = 0; xe_steps_max = 0; xe_frames = 0;
#endif
            if (!dv) dmr_tx_start(&dtx);
        }
#ifndef TX_MEASURE
        term_our = dv && tx_on && t_mode == 1 && tx_kind != 4;     /* M17 has no MMDVM terminal framing (yet) */
        if (term_our) {                            /* MMDVM terminal: frames go to the host, the transmitter is off */
            dtx.n_wake = 0; dtx.pre_syms = 0; dtx.shift_syms = 0; dtx.n_hdr = TX_TERM_NHDR;
            ytx.n_hdr = TX_TERM_NHDR; ntx.n_pre = 0; ntx.n_hdr = TX_TERM_NHDR; ptx.n_pre = 0;
            own_ok = 0;
#if WALK
            walk_st = W_OFF;                       /* no walk: the host is the hotspot */
#endif
#ifndef HOST
            tf_seen = 0; tf_lost = 0;
#endif
        }
#endif
    }
#ifdef DBG_TXCYC
    if (txs_on && tx_last_tsc) {        /* on air: TX hook calls vs time (a lost call = the output slipped) */
        uint32_t d16 = (now - tx_last_tsc) >> 4;
        txs_blk++; txs_cyc16 += d16;
        if (d16 > txs_gap16) txs_gap16 = d16;
    }
#endif
    tx_last_tsc = now;
    tx_blocks++;
    if (tx_on && dv && !(tx_blocks & 7u)) tx_pos_poll();
    term_tx_tap(dv);
    if (ht_on && dv) ht_block();
#ifdef TX_TAIL
    tail_rec(out);
#endif
#ifdef TX_WATCH
    watch_block(out);
#endif
    {
        /* 0x1181aa00: DAC = (s16 gain @+2 * x) >> (u16 shift @+0), stored as int16 without
           saturation -> anything above lim wraps around to the opposite sign */
#ifndef HOST
        uint32_t sh = *(volatile uint16_t *)0x11826870;
        int32_t  g  = *(volatile int16_t *)0x11826872;
#else
        uint32_t sh = 0; int32_t g = 1;
#endif
        float l;
        tx_gs = sh | ((uint32_t)(uint16_t)g << 16);
        if (g < 0) g = -g;
        l = g ? 32767.0f * (float)(1u << (sh & 31)) / (float)g : 32767.0f;
        tx_lim = l > 32767.0f ? 32767u : (uint32_t)l;
    }
    for (i = 0; i < 24; i++) {
        int v = out[i] < 0 ? -out[i] : out[i];
        if ((uint32_t)v > tx_peak) tx_peak = (uint32_t)v;
    }
    if (px_on && !dv) { px_block(out); dump_capture(out); return; }
    if (!tx_on) { dump_capture(out); return; }
    if (dv && tx_kind == 4) m17_tx_block();
#ifdef DMR_XCODE
    /* YSF and NXDN build their next frame inside the render (up to ~60k cycles): in that block the encoder waits */
    else if (dv && TX_DIRECT_KIND(tx_kind))
        xe_tx_block(!(tx_kind == 2 && ytx.live && ytx.sym >= YSF_TX_FRAME_SYMS - 2)
                    && !(tx_kind == 3 && ntx.live && ntx.sym >= NXDN_TX_FRAME_SYMS - 2));
#endif
    if (dv) {
        if (tx_cur_idle()) {
#ifdef TX_MEASURE
            if (tx_blocks <= 128) {               /* one candidate per block (one BPTC encode each) */
                int sm = dmr_tx_wake_sum(&dtx, (int)tx_blocks - 1);
                if (sm < tx_bal_sum) { tx_bal_sum = sm; tx_bal = (int)tx_blocks - 1; }
            }
#endif
            if (tx_blocks < TX_PRE(tx_setting) || (tx_peak < 200 && tx_blocks < 2000)) { dump_capture(out); return; }   /* stock D-STAR on air */
#ifdef TX_MEASURE
            dtx.bal = tx_bal;
#endif
            if (tx_kind == 2) ysf_tx_start(&ytx);
            else if (tx_kind == 3) nxdn_tx_start(&ntx);
            else if (tx_kind == 4) m17_tx_start(&mtx);
            else if (tx_kind == 5) p25_tx_start(&ptx);
            else {
                if (!term_our) tx_align();
                dmr_tx_start(&dtx);
            }
#ifdef DBG_TXCYC
            txs_on = 1; txs_blk = 0; txs_cyc16 = 0; txs_gap16 = 0;
#endif
        }
#if WALK
        if (tx_kind == 1 && walk_st == W_WAKE && dtx.phase == DMR_TX_WAKE && dtx.count > WALK_WAKE) { walk_st = W_DROP; walk_req = 0; }
#endif
        if (tx_kind == 1 && own_ok) {                         /* keep the reference within reach of TSCL wraps; mark our TX end */
            while ((int32_t)(now - own_ts2_tsc) > (int32_t)(TSC_PER_60MS * 16u)) own_ts2_tsc += TSC_PER_60MS * 16u;
            own_end_ms = clk_ms;
        }
        dtx.amp = tx_dv_k[tx_setting] * (float)tx_peak;
        ytx.amp = dtx.amp * TX_YSF_DEV;
        ntx.amp = dtx.amp * TX_NXDN_DEV;
        mtx.amp = dtx.amp * TX_M17_DEV;
#ifdef M17_SWEEP
        mtx.amp *= m17_sw_dev[tx_setting & 7];
#endif
        ptx.amp = dtx.amp * TX_P25_DEV;
#if defined(TX_FINDUR) && !defined(HOST)
        {
            /* debug: find the D-STAR header's UR field ("CQCQCQ") in DSP-visible memory: L2, shared RAM, DDR image
               window; 4 KB per block from 0.5 s into the TX; first 9 hits reported in 0xA500000C/D/E */
            static const uint32_t rg[3][2] = { {0x11800000u, 0x11840000u}, {0x80000000u, 0x80020000u}, {0xC2000000u, 0xC2026000u} };
            if (tx_blocks == 1000) { ur_r = 0; ur_a = rg[0][0]; ur_n = 0; }
            if (tx_blocks > 1000 && ur_r < 3) {
                uint32_t end = ur_a + 4096u, a;
                if (end > rg[ur_r][1]) end = rg[ur_r][1];
                for (a = ur_a; a < end; a++) {
                    const volatile uint8_t *m = (const volatile uint8_t *)a;
                    if (m[0] == 'C' && m[1] == 'Q' && m[2] == 'C' && m[3] == 'Q' && m[4] == 'C' && m[5] == 'Q' && ur_n < 9) ur_hit[ur_n++] = a;
                }
                ur_a = end;
                if (ur_a >= rg[ur_r][1] && ++ur_r < 3) ur_a = rg[ur_r][0];
            }
        }
#endif
#if defined(TX_VTAP) && !defined(HOST)
        {
            /* debug: stream each D-STAR voice frame (9 bytes, on-air order, LSB first) the stock generator has
               just finished: ring obj+0x91A (6 x 9 bytes), read index obj+0x918, obj = 0x11827774 */
            static int vt_last = -1;
            static uint32_t vt_seq;
            int r = *(volatile uint8_t *)0x1182808C;
            if (tx_blocks <= 1) vt_last = -1;
            if (vt_last >= 0 && r != vt_last && r < 6) {             /* the frame the generator starts now */
                const volatile uint8_t *f = (const volatile uint8_t *)0x1182808E + 9 * r;
                enqueue3(0, 0xAC000000u | ((uint32_t)(tx_n & 0xFF) << 16) | (vt_seq++ & 0xFFFF),
                         ((uint32_t)f[0] << 24) | ((uint32_t)f[1] << 16) | ((uint32_t)f[2] << 8) | f[3],
                         ((uint32_t)f[4] << 24) | ((uint32_t)f[5] << 16) | ((uint32_t)f[6] << 8) | f[7],
                         ((uint32_t)f[8] << 24) | ((uint32_t)r << 8) | (uint32_t)vt_last);
            }
            vt_last = r;
        }
#endif
#ifndef HOST
        {
            /* PTT release: the ARM's command makes the stock DV generator set its end flag; at its next frame
               boundary it sends the D-STAR EOT, and the ARM keeps the transmitter on until that is out. Hold the
               flag clear (stock keeps sending frames, radio stays keyed) until our terminators are on air, then
               hand it back. Safety: never hold longer than TX_HOLD_MAX blocks. */
            volatile uint8_t *rel = (volatile uint8_t *)0x118280CE;
            if (!tx_rel && *rel) {
                tx_rel = tx_blocks; tx_rel_units = dtx.n_units; tx_rel_bursts = dtx.n_bursts;
                tx_stop_cur();
#if WALK
                if (walk_st == W_WAKE) walk_st = W_OFF;                        /* the user let go during the wake-up */
                else if (walk_st == W_DROP) tx_rel_back = tx_blocks;           /* our drop: no terminators, end now */
#endif
            }
            if (tx_rel && !tx_rel_back) {
                uint32_t hmax = tx_kind == 4 ? TX_HOLD_MAX_M17 : TX_HOLD_MAX + TX_HOLD_DATA;
                if (tx_kind == 4 && tx_blocks - tx_rel >= hmax - 200u) m17_tx_stop(&mtx);   /* end before the cap */
                if (!tx_cur_done() && tx_blocks - tx_rel < hmax) *rel = 0;
                else if (tx_cur_finished() || tx_blocks - tx_rel >= hmax) {   /* last terminator fully sent */
                    *rel = 1; tx_rel_back = tx_blocks;
                }
            }
            /* Flag handed back: the stock generator sends its EOT at the end of a voice frame only once its slow
               data is through too (CF 0x118280CF = payload, e.g. GPS, still going; D0 0x118280D0 = first TX-message
               superframe), which held a walk drop 0.44 s after key-up until ~1.7 s. Our renderer is on air, not
               its slow data: clear both every block (each superframe wrap sets CF again) while the generator
               (state byte 0x1182777C) is still in 1..6, so EOT follows the next voice frame. */
            if (tx_rel_back && *rel == 1) {
                uint8_t gs = *(volatile uint8_t *)0x1182777C;
                if (gs >= 1 && gs <= 6) { rel[1] = 0; rel[2] = 0; }
            }
        }
#else
        if (!tx_rel && sim_release) { tx_rel = tx_blocks; tx_rel_units = dtx.n_units; tx_rel_bursts = dtx.n_bursts; tx_stop_cur(); }
        if (tx_rel && tx_kind == 4 && tx_blocks - tx_rel >= TX_HOLD_MAX_M17 - 200u) m17_tx_stop(&mtx);
        if (tx_rel && !tx_rel_back && (tx_cur_finished() || tx_blocks - tx_rel >= (tx_kind == 4 ? TX_HOLD_MAX_M17 : TX_HOLD_MAX + TX_HOLD_DATA)))
            tx_rel_back = tx_blocks;
#endif
    }
    if (dv && tx_kind == 2) ysf_tx_render(&ytx, out, 24);
    else if (dv && tx_kind == 3) nxdn_tx_render(&ntx, out, 24);
    else if (dv && tx_kind == 4) m17_tx_render(&mtx, out, 24);
    else if (dv && tx_kind == 5) p25_tx_render(&ptx, out, 24);
    else dmr_tx_render(&dtx, out, 24);
    if (dv && term_our) term_our_tap();
    if (dd_live && dtx.phase == DMR_TX_DONE && !dtx.unit_live) dd_sent();
    if (px_air && px_state == PG_AIR && dtx.phase == DMR_TX_DONE && !dtx.unit_live && dtx.ctl >= 0x46) px_finish(PGR_SENT);
    if (tx_rel) tx_after = ((dtx.n_units - tx_rel_units) & 0xFF) | (((dtx.n_bursts - tx_rel_bursts) & 0xFF) << 8)
                         | ((tx_rel_back ? tx_rel_back - tx_rel : 0xFFFFu) << 16);
    if (tx_pol < 0) for (i = 0; i < 24; i++) out[i] = (int16_t)(out[i] == -32768 ? 32767 : -out[i]);
    if (dv) {
#ifdef TX_MEAS_STAIR
        tx_dc = (int)(tx_meas_dc[((dtx.count > 0 ? dtx.count - 1 : 0) / 4) % 6] * dtx.amp * (1.0f / 3.0f));
#else
        tx_dc = (int)(tx_dv_dc[tx_setting] * (float)tx_peak);
#endif
#ifdef M17_SWEEP
        if (tx_kind == 4) tx_dc = (int)(m17_sw_dc[tx_setting & 7] * (float)tx_peak);
#endif
        if (tx_hpc_ms[tx_setting] > 0.0f) {
            float kc = 1.0f / (tx_hpc_ms[tx_setting] * 48.0f), kl = 1.0f / (TX_HPC_LEAK * 48000.0f), c = 0;
            for (i = 0; i < 24; i++) {
                float x = (float)(out[i] + tx_dc), y;
                tx_hpc_s += x - tx_hpc_s * kl;
                c = tx_hpc_s * kc;
                y = x + c;
                out[i] = (int16_t)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
            }
            tx_dc = (int)c;                   /* reported: current compensation level */
        } else
        for (i = 0; i < 24; i++) {
            int v = out[i] + tx_dc;
            out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
    for (i = 0; i < 24; i++) {
        int v = out[i], lim = (int)tx_lim - 1;
        if (v > lim) { out[i] = (int16_t)lim; tx_clamped++; v = lim; }
        else if (v < -lim) { out[i] = (int16_t)-lim; tx_clamped++; v = -lim; }
        if (v < 0) v = -v;
        if ((uint32_t)v > tx_dmr_peak) tx_dmr_peak = (uint32_t)v;
    }
    tx_bursts = tx_kind == 2 ? ytx.n_frames : tx_kind == 3 ? ntx.n_frames : tx_kind == 4 ? mtx.n_frames
              : tx_kind == 5 ? ptx.n_frames : dtx.n_bursts;
    tx_amp_used = (uint32_t)(tx_kind == 2 ? ytx.amp : tx_kind == 3 ? ntx.amp : tx_kind == 4 ? mtx.amp
                           : tx_kind == 5 ? ptx.amp : dtx.amp);
    dump_capture(out);
}

/* TX waveform dump: what tx_common hands the modulator (stock or DMR) for
   TX blocks [DUMP_A, DUMP_A+DUMP_N) and [DUMP_B, DUMP_B+DUMP_N), streamed
   over USB after the transmission (type 0 / 0xA6: tx number, packet index,
   6 int16 samples). Opt-in (-DTX_DUMP): the 7.7 KB buffer is needed for Codec2 (M17). */
#ifdef TX_DUMP
#define DUMP_N 80
#define DUMP_A (TX_PRE_BLOCKS - 30)
#define DUMP_B 1000
static int16_t dump_buf[2 * DUMP_N * 24] DDRBSS;
static int dump_fill, dump_pos = -1, dump_tx;

COLD static void dump_capture(const int16_t *out)
{
    int w = -1, i;
#if defined(TX_TAIL) || defined(TX_WATCH)
    (void)out; (void)w; (void)i; return;                     /* the tail recorder uses the USB bandwidth */
#endif
    if (dump_pos >= 0) return;                               /* streaming the previous one */
    if (tx_blocks == 1) dump_fill = 0, dump_tx = (int)tx_n;
    if (tx_blocks > DUMP_A && tx_blocks <= DUMP_A + DUMP_N) w = (int)(tx_blocks - 1 - DUMP_A);
    else if (tx_blocks > DUMP_B && tx_blocks <= DUMP_B + DUMP_N) w = DUMP_N + (int)(tx_blocks - 1 - DUMP_B);
    if (w < 0) return;
    for (i = 0; i < 24; i++) dump_buf[w * 24 + i] = out[i];
    if (w + 1 > dump_fill) dump_fill = w + 1;
}

/* called once per block from d74_process: start/continue streaming after the TX ended */
COLD static void dump_pump(void)
{
    int k, free_slots = (q_head - q_tail - 1 + QLEN) % QLEN;
    if (dump_pos < 0) {
        if (dump_fill == 0 || read_tsc() - tx_last_tsc < 10u * TX_GAP_CYC) return;
        dump_pos = 0;
    }
    if (free_slots < 8) return;                              /* leave room for status packets */
    k = dump_pos;
    enqueue3(0, 0xA6000000u | ((uint32_t)(dump_tx & 0xFF) << 16) | (uint32_t)k,
             ((uint32_t)(uint16_t)dump_buf[6 * k] << 16) | (uint16_t)dump_buf[6 * k + 1],
             ((uint32_t)(uint16_t)dump_buf[6 * k + 2] << 16) | (uint16_t)dump_buf[6 * k + 3],
             ((uint32_t)(uint16_t)dump_buf[6 * k + 4] << 16) | (uint16_t)dump_buf[6 * k + 5]);
    if (++dump_pos >= (2 * DUMP_N * 24) / 6) { dump_pos = -1; dump_fill = 0; }
}
#else
COLD static void dump_capture(const int16_t *out) { (void)out; }
COLD static void dump_pump(void) { }
#endif

typedef void (*dv_gen_t)(void *obj, int16_t *out, void *in);

/* FM: replaces CALLP 0x118067c0 at 0x1180bd8c */
COLD void d74_txmod_c(void *obj, int16_t *out, void *in, int flag)
{
#ifndef HOST
    ((fm_chain_t)0x118067c0)(obj, out, in, flag);
#endif
    tx_common(out, 0);
}

/* DV: replaces CALLP 0x1180d620 at 0x1180bd78 */
COLD void d74_txmod_dv_c(void *obj, int16_t *out, void *in)
{
#ifdef DBG_CRASH
    uint32_t cr_t0 = read_tsc();
#endif
#ifdef DMR_XCODE
    tx_blk_t0 = read_tsc();
#endif
#ifdef DBG_TXCYC
    uint32_t t0 = read_tsc(), d;
    if (txc_prev) { d = t0 - txc_prev; if (d < 10u * 139205u) { if (d > txc_gmax) txc_gmax = d; if (d > 174000u) {
        txc_nlate++;
        if (txc_lastd > 100000u) txc_late_tx++; else if (txc_proc_d > 60000u) txc_late_rx++; else txc_late_other++;
        if (txc_proc_d > txc_late_rxmax) txc_late_rxmax = txc_proc_d;
    } } }
    txc_prev = t0;
#endif
    tx_in = (const float *)in;
#ifndef HOST
    ((dv_gen_t)0x1180d620)(obj, out, in);
#endif
#ifdef DBG_TXCYC
    uint32_t tg = read_tsc();
#endif
    tx_common(out, 1);
#ifdef DBG_TXCYC
    {
    uint32_t tx = read_tsc();
#endif
#ifdef DMR_XCODE
    xe_tx_steps();
#endif
#ifdef DBG_TXCYC
    d = read_tsc() - t0; txc_n++;
    if (d > txc_dmax) { txc_dmax = d; txc_wpre = tx - t0; txc_wxe = d - (tx - t0); txc_wstock = tg - t0; txc_wblk = tx_blocks;
#ifdef DMR_XCODE
        txc_wsteps = ((uint32_t)xe_run_n & 0xFF) | (tx_n & 0xFFFF) << 8 | xe_run_how << 24;
        txc_wkinds = xe_run_kinds; txc_wlong = xe_run_long;
#endif
    }
    { uint32_t pre = tx - t0, b = pre / 20000u; txc_preh[b > 5 ? 5 : b]++;
      if (d > 130000u) { if (d - pre > 20000u) txc_long_xe++; else txc_long_pre++; } }
    }
    if (d > 100000u) txc_nlong++;
    txc_lastd = d;
#endif
#ifdef DBG_CRASH
    cr_beat_tx(read_tsc() - cr_t0);
#endif
}
