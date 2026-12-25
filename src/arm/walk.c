/*
 * Walk the repeater (DMR, one PTT press): ARM side. The DSP (src/dsp/hook.c, "Walk the repeater") owns the timing;
 * this file carries out its requests, in the DSP-control task where every DSP message is handled (dmr_dsp_handler,
 * callerid.c, cmd 0x60 {op, state, try, band}). Both actions go through the stock PTT key path, exactly as if the
 * button were released and pressed again, so the UI, radio and DSP-control tasks all run their normal code:
 *
 *   DROP  wake-up sent: inject a PTT *release* key event (as the GPIO task posts when the button goes up). The radio
 *         returns to receive, and band A hears the hotspot's downlink.
 *   KEY   the downlink answered (or another wake-up is due) and PTT is still held: inject a PTT *press*. The button's
 *         own release later passes the key flow's de-duplication, since its last state is our injected press.
 *   FAIL  no answer after the tries: release, if still transmitting.
 *   TALK  our re-keyed call is on air (polled): after our drop the UI counts PTT as released, so it may not send the
 *         release when the user lets go; if the button is up for 200 ms and the radio still transmits, release.
 *
 *   PERMIT the downlink answered: talk-permit beep; FAIL also beeps (deny). Stock beep requests (0xd10001 to the audio
 *         task 0xd) from the UI's message pool with src = UI, so the "beep done" reply lands in the UI (a reply to this
 *         task is a fatal unknown event: froze the radio). The beep request also powers the speaker amplifier.
 *
 * Stock beeps on digital channels: while the stock DSP plays a beep, its speaker channel is the beep alone and the
 * DSP hook leaves it as it is (hook.c STOCK_TONE_ON).
 *
 * Learned on the way: ending TX at DSP-control-task level keeps band A's receive audio off
 * (the radio task still thinks it transmits), and its "key-down done" reply in that state rebooted the radio; going
 * around the UI to the radio task hung the UI.
 *
 * On a channel without a transmit shift there is no walk (TXCFG mode bit 31, trim.c tx_freq): a simplex hotspot or another
 * radio never answers one.
 */
#include <stdint.h>

#define SM1          (*(volatile uint16_t *)0xC235CB12u)        /* DSP-control state, slot 1 (10 = TX live) */
#define PTT_STATE(b) (*(volatile uint8_t  *)(0xC235D6B4u + (b) * 8u + 4u))   /* radio: 2 = TX on */
#define DV_SUB(b)    (*(volatile uint16_t *)(0xC235D714u + (b) * 8u))        /* radio DV: 3 = TX, 4 = ending */
#define PTT_BAND     ((uint32_t (*)(void))0xC00AAA7Fu)
/* the PTT button: GP0[7], 0 = pressed (GPIO banks 0/1 IN_DATA; measured 12/2026). Not GP0[15] (follows the TX
   state), not the key flow's record (it also holds our injected states) */
#define GPIO01_IN    (*(volatile uint32_t *)0x01E26020u)
#define KEY_FLOW     ((int (*)(void *))0xC0098587u)              /* stock key flow control: dedupe, ack, -> UI */

#define WALK_ST    ((volatile uint32_t *)0x80001FF0u)            /* status for the DSP (hook.c WALK_ADDR) */
#define WALK_MAGIC 0x4B4C4157u

#define POOL_GET_NW  ((int (*)(uint32_t, uint32_t, void **))0xc001c649u)   /* pool, size, &msg; no wait */
#define MBX_SEND_NW  ((int (*)(uint32_t, void *))0xc001c4f3u)              /* 0 = sent */
#define POOL_REL     ((void (*)(void *))0xc001c67du)

/* stock beep ids (table 0xC0147E78): 0x2b = 50 ms 1397 Hz, 0x21 = 880 Hz short-long-short; neither is tied to a
   beep setting */
uint8_t walk_beep_permit = 0x2b;
uint8_t walk_beep_deny = 0x21;

static uint8_t our_drop, rekey_pending, rel_wait, rel_posted, sm_idle;
uint32_t walk_cnt;                  /* debug (ZR): drops | keys << 8 | fails << 16 | watchdog releases << 24 */

static int phys_held(void) { return !((GPIO01_IN >> 7) & 1u); }

/* crash trail (debug, 12/2026): the ARM's last steps around key-up in free shared RAM (0x80001C00, uncached here;
   0x80001B40..0x80001EFF has no stock reference). The DSP copies it into its crash record
   (hook.c DBG_CRASH), which survives a reset. [0] magic, [1] entries written, [2] ARM handler calls (heartbeat),
   [4 + 2k], [5 + 2k]: 24 entries {code << 24 | a (24 bits), b} */
#ifndef CRASH_TRAIL
#define CRASH_TRAIL 0                   /* make CRASHLOG=1 */
#endif
#ifndef HANG_LOG
#define HANG_LOG 0                      /* make DEBUG=1 */
#endif
#if HANG_LOG
static void hang_step(uint32_t code, uint32_t a, uint32_t b);
uint32_t msg_room(uint32_t pool);
static void hang_beat(void);
#else
#define hang_step(c, a, b) ((void)0)
#define hang_beat() ((void)0)
#endif
#if CRASH_TRAIL
#define TRAIL       ((volatile uint32_t *)0x80001C00u)
#define TRAIL_MAGIC 0x4C415254u
#define TRAIL_N     24u
void arm_trail(uint32_t code, uint32_t a, uint32_t b)
{
    uint32_t n;
    if (TRAIL[0] != TRAIL_MAGIC) { TRAIL[1] = 0; TRAIL[2] = 0; TRAIL[0] = TRAIL_MAGIC; }
    n = TRAIL[1];
    TRAIL[4 + 2u * (n % TRAIL_N)] = code << 24 | (a & 0xFFFFFFu);
    TRAIL[5 + 2u * (n % TRAIL_N)] = b;
    TRAIL[1] = n + 1u;
    hang_step(code, a, b);
}
void arm_trail_beat(void) { if (TRAIL[0] == TRAIL_MAGIC) TRAIL[2]++; hang_beat(); }

/* the DSP's crash record of the previous run (class 0 cmd 0x68, hook.c cr_sd_send) -> lines of CRASH.LOG (SD) */
void sd_crash_line(const char *s, unsigned n);   /* sdlook.c */
#define TIME_GET ((void (*)(uint8_t *, int))0xc001a89fu)   /* 6 bytes YY MM DD hh mm ss (binary); 1 = read the RTC */
static char cr_buf[200];
static unsigned cr_len;
static char *cr_dec(char *p, uint32_t v)
{
    char t[10]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = t[--n];
    return p;
}
static char *cr_hex(char *p, uint32_t v)
{
    int i;
    *p++ = '0'; *p++ = 'x';
    for (i = 28; i >= 0; i -= 4) { uint32_t d = v >> i & 15u; *p++ = (char)(d < 10 ? '0' + d : 'a' + d - 10); }
    return p;
}
static char *cr_s(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *cr_2(char *p, unsigned v) { *p++ = (char)('0' + v / 10 % 10); *p++ = (char)('0' + v % 10); return p; }
static void cr_flush(void) { if (cr_len) sd_crash_line(cr_buf, cr_len); cr_len = 0; }
static void cr_put(const char *s, unsigned n)
{
    unsigned i;
    if (cr_len + n > sizeof cr_buf) cr_flush();
    for (i = 0; i < n; i++) cr_buf[cr_len++] = s[i];
}
void crash_msg(const volatile uint8_t *d)
{
    static const char *const ev[6] = { "?", "key-up (kind, walk)", "?", "caller-ID msg (cmd, src)",
                                       "RX block over budget (cycles, block)", "TX call over budget (cycles, TX block)" };
    static const char *const ar[9] = { "?", "TX on (band | digital << 8, trim Hz)", "TX off", "trim stored (-, Hz)",
                                       "PTT injected (state, walk_cnt)", "caller-ID msg (cmd, src)", "?",
                                       "beep (id, -)", "walk request (op | held << 8 | tx << 9 | idle << 10, SM1)" };
    char l[120], *p = l;
    uint32_t w[3];
    int i;
    for (i = 0; i < 3; i++)
        w[i] = (uint32_t)d[4 + 4 * i] | (uint32_t)d[5 + 4 * i] << 8 | (uint32_t)d[6 + 4 * i] << 16 | (uint32_t)d[7 + 4 * i] << 24;
    switch (d[0]) {
    case 0: {
        uint8_t t[6];
        TIME_GET(t, 1);
        p = cr_s(p, "\r\n== written 20"); p = cr_2(p, t[0]); *p++ = '-'; p = cr_2(p, t[1]); *p++ = '-'; p = cr_2(p, t[2]);
        *p++ = ' '; p = cr_2(p, t[3]); *p++ = ':'; p = cr_2(p, t[4]); *p++ = ':'; p = cr_2(p, t[5]);
        p = cr_s(p, ", record of boot #"); p = cr_dec(p, w[0]);
        p = cr_s(p, ": RX hook last alive "); p = cr_dec(p, w[1]); p = cr_s(p, " ms, TX hook "); p = cr_dec(p, w[2]);
        p = cr_s(p, " ms\r\n");
        break;
    }
    case 4:
        p = cr_s(p, "key-ups "); p = cr_dec(p, w[0] & 0xFFu); p = cr_s(p, ", ARM DSP-message calls "); p = cr_dec(p, w[1]);
        p = cr_s(p, ", ARM trail copied at "); p = cr_dec(p, w[2]); p = cr_s(p, " ms\r\n");
        break;
    case 1:
        p = cr_s(p, "dsp "); p = cr_dec(p, w[0]); p = cr_s(p, " ms  ");
        p = cr_s(p, (w[1] >> 24) < 6 ? ev[w[1] >> 24] : "?"); *p++ = ' '; p = cr_hex(p, w[1] & 0xFFFFFFu);
        *p++ = ' '; p = cr_dec(p, w[2]); p = cr_s(p, "\r\n");
        break;
    case 2:
        p = cr_s(p, "arm #"); p = cr_dec(p, w[0]); p = cr_s(p, "  ");
        p = cr_s(p, (w[1] >> 24) < 9 ? ar[w[1] >> 24] : "?"); *p++ = ' '; p = cr_hex(p, w[1] & 0xFFFFFFu);
        *p++ = ' '; p = cr_hex(p, w[2]); p = cr_s(p, "\r\n");
        break;
    default:
        p = cr_s(p, "== end\r\n");
        break;
    }
    cr_put(l, (unsigned)(p - l));
    if (d[0] == 3) cr_flush();
}
#elif HANG_LOG
void arm_trail(uint32_t code, uint32_t a, uint32_t b) { hang_step(code, a, b); }
void arm_trail_beat(void) { hang_beat(); }
void crash_msg(const volatile uint8_t *d) { (void)d; }
#else
void arm_trail(uint32_t code, uint32_t a, uint32_t b) { (void)code; (void)a; (void)b; }
void arm_trail_beat(void) {}
void crash_msg(const volatile uint8_t *d) { (void)d; }
#endif
#if HANG_LOG
/* make DEBUG=1: the last 256 steps in RAM, for a radio that hangs (no reset): tools/hangdump.py reads them, the kernel's
   tables and the task stacks over USB through the Com task (mmdvm.c CMD_MEMR), which runs on while the UI task is stuck.
   Entry: a kernel counter (it only orders the entries, no clock), code << 24 | a, b, free bytes of the UI pool (0x10) << 16 | of the DSP-control pool (0x0F) */
#define KCB        ((const volatile uint32_t *)0xC235A23Cu)     /* the kernel's control block: [9] a counter, [29] pool table */
#define POOL_FREE(i) (((const volatile uint32_t *)((const volatile uint32_t *)KCB[29])[i])[5])
#define KERNEL_CNT  (KCB[9])
#define HL_N       256u
uint32_t hang_log[HL_N][4], hang_n, hang_beats, hang_err[6];
static void hang_step(uint32_t code, uint32_t a, uint32_t b)
{
    uint32_t *e = hang_log[hang_n++ % HL_N];         /* several tasks write: an entry may get lost, never more */
    e[0] = KERNEL_CNT; e[1] = code << 24 | (a & 0xFFFFFFu); e[2] = b;
    e[3] = POOL_FREE(0x10) << 16 | (POOL_FREE(0x0F) & 0xFFFFu);
}
/* Without USB: a task that is with one and the same message, or a pool that somebody waits for, at every look during
   30 s is a hang (DSP clock; while the battery saver lets the DSP sleep it runs slower). Then the pools, the waiting tasks with the return addresses on their stacks and the last 64 steps go to CRASH.LOG,
   a line at a time as the Fs task takes them (about a minute; at most twice per boot). The DSP-control task and the UI
   task both look, so either may be the one that hangs (not both, and the DSP has to run: tools/hangdump.py sees those over
   USB). All in hex; addresses: arm-none-eabi-addr2line / the .elf's nm */
void sd_crash_line(const char *s, unsigned n);       /* sdlook.c */
#define HC_OK(a) ((a) >= 0xC0000000u && (a) < 0xC2500000u && !((a) & 3u))
static char hc_buf[192];
static char *hc_x(char *p, uint32_t v)
{
    int i = 28;
    *p++ = ' ';
    while (i && !(v >> i)) i -= 4;
    for (; i >= 0; i -= 4) *p++ = "0123456789abcdef"[v >> i & 15u];
    return p;
}
#define HC_CLOCK (((const volatile uint32_t *)0x80001180u)[1])   /* the DSP's ms clock (hook.c ps_publish) */
#define HC_MS    30000u
void hang_check(void)
{
    static const uint8_t box[5] = { 0xD, 0xE, 0xF, 0x10, 0x12 }, pool[7] = { 0xB, 0xD, 0xF, 0x10, 0x12, 0x1A, 0xE };
    static uint32_t idx[5], since[12], last, line, top;   /* since: the first look that found it so, 0 = it is fine */
    static uint8_t busy, runs;
    const volatile uint32_t *w, *mb = (const volatile uint32_t *)KCB[23], *mp = (const volatile uint32_t *)KCB[29];
    uint32_t i, k, n, now = HC_CLOCK;
    char *p = hc_buf;
    if (busy) return;
    busy = 1;
    if (now < last) for (i = 0; i < 12; i++) since[i] = 0;   /* the DSP started again */
    last = now;
    if (!line) {
        for (i = k = 0; i < 12; i++) {
            if (i < 5) {
                w = (const volatile uint32_t *)mb[box[i]];
                if (w[2] != (uint32_t)w + 8u || w[7] != idx[i]) { idx[i] = w[7]; since[i] = 0; continue; }
            } else {
                w = (const volatile uint32_t *)mp[pool[i - 5]];
                if (w[0] == (uint32_t)w) { since[i] = 0; continue; }
            }
            if (!since[i]) since[i] = now ? now : 1u;
            else if (now - since[i] >= HC_MS) k |= 1u << i;
        }
        if (!k || runs >= 2) { busy = 0; return; }
        runs++; line = 1; top = hang_n;
        *p++ = '\r'; *p++ = '\n'; *p++ = 'H'; *p++ = 'A'; *p++ = 'N'; *p++ = 'G';
        p = hc_x(p, k); p = hc_x(p, now); p = hc_x(p, top); p = hc_x(p, KERNEL_CNT);
    } else if (msg_room(0x12) < 400u) { busy = 0; return; }
    else if (line == 1) {                              /* pools: number, free */
        *p++ = 'P';
        for (i = 0; i < 7; i++) { p = hc_x(p, pool[i]); p = hc_x(p, ((const volatile uint32_t *)mp[pool[i]])[5]); }
        line = 2;
    } else if (line < 2 + 0x1B) {                      /* a task: state, waits for, called from, stack */
        uint32_t t = ((const volatile uint32_t *)KCB[20])[line - 1];
        *p++ = 'T'; p = hc_x(p, line - 1);
        line++;
        if (HC_OK(t)) {
            w = (const volatile uint32_t *)t;
            p = hc_x(p, w[4]); p = hc_x(p, w[22]); p = hc_x(p, w[21]); *p++ = ' '; *p++ = ':';
            n = w[13];
            if (HC_OK(n) && n >= w[15] && n < w[15] + w[16])
                for (; n < w[15] + w[16] && p < hc_buf + 170; n += 4) {
                    k = *(const volatile uint32_t *)n;
                    if ((k & 1u) && k >= 0xC0000100u && k < 0xC01A2000u) p = hc_x(p, k);
                }
        }
    } else {                                           /* steps: counter, code and a, b, pools; four a line */
        *p++ = 'S';
        for (i = 0; i < 4; i++) {
            n = 64u - (line - (2u + 0x1Bu)) * 4u - i;
            if (n > top) continue;
            for (k = 0; k < 4; k++) p = hc_x(p, hang_log[(top - n) % HL_N][k]);
            *p++ = ' '; *p++ = ';';
        }
        if (++line == 2 + 0x1B + 16) { line = 0; for (i = 0; i < 12; i++) since[i] = 0; }
    }
    *p++ = '\r'; *p++ = '\n';
    sd_crash_line(hc_buf, (unsigned)(p - hc_buf));
    busy = 0;
}
static void hang_beat(void)                          /* every DSP message: the UI pool's level when it changes by 1/8 */
{
    static uint32_t last = 8;
    uint32_t v = POOL_FREE(0x10) * 8u / 0x1400u;
    if (!hang_beats) {                               /* the stock's error record (c0049904): caller, code, line */
        int k;
        for (k = 0; k < 4; k++) hang_err[k] = ((const volatile uint32_t *)0xFFFF1EE4u)[k];
        hang_err[4] = *(const volatile uint32_t *)0xFFFF1FF8u; hang_err[5] = *(const volatile uint32_t *)0xFFFF1FFCu;
    }
    hang_beats++;
    if (v != last && v < 7) arm_trail(0x40, v, *(const volatile uint32_t *)0xC235DE7Cu);
    last = v;
    hang_check();
}
#else
void hang_check(void) {}
#endif

/* a PTT key event as the GPIO task posts it (c0161250): {src 0x0c, dst 0x210, ev 0xc01202, len 4, key 0x19, state} */
void inject_ptt(int state)                      /* also pager_tx.c */
{
    struct { uint16_t src, dst; uint32_t ev; uint16_t rsv, len; uint8_t key, st, pad[2]; } m;
    m.src = 0x0C; m.dst = 0x210; m.ev = 0x00C01202u; m.rsv = 0; m.len = 4;
    m.key = 0x19; m.st = (uint8_t)state; m.pad[0] = m.pad[1] = 0;
    arm_trail(4, (uint32_t)state, walk_cnt);
    KEY_FLOW(&m);
}

/* stock beep request as the UI makes it, from the UI's pool (works from any task: ui.c page_to_aprs does the same) */
/* Messages to the stock's tasks. Never wait: a task that waits for the UI's pool while the UI waits for that task stops
   the radio. And never the stock's check (c001ada0) after a failed call: it restarts the radio.
   spare: only while a quarter of the pool stays free, for the stock's own messages, which do wait */
#define MSG_KCB      ((const volatile uint32_t *)0xC235A23Cu)              /* kernel control block, [29] pool table */
uint32_t msg_drops;                                                        /* messages that found no room */
static const volatile uint32_t *pool_cb(uint32_t pool) { return ((const volatile uint32_t *const volatile *)MSG_KCB[29])[pool]; }
uint32_t msg_room(uint32_t pool) { return pool_cb(pool)[5]; }              /* [4] size, [5] free bytes */
void *msg_get(uint32_t pool, uint32_t size, int spare)
{
    const volatile uint32_t *p = pool_cb(pool);
    void *b = 0;
    if ((!spare || p[5] >= size + 12u + p[4] / 4u) && !POOL_GET_NW(pool, size, &b) && b && b != (void *)-1) return b;
    msg_drops++;
    arm_trail(0x45, pool, size);
    return 0;
}
int msg_put(uint32_t dest, void *b)                                        /* 1 = sent */
{
    if (!MBX_SEND_NW(dest, b)) return 1;
    POOL_REL(b);
    msg_drops++;
    arm_trail(0x46, dest, 0);
    return 0;
}

void stock_beep(uint8_t id)                     /* also pager_tx.c */
{
    uint8_t *b;
    arm_trail(7, id, 0);
    if (!(b = msg_get(0x10, 16, 1))) return;
    *(uint16_t *)b = 0x10; *(uint16_t *)(b + 2) = 0xD; *(uint32_t *)(b + 4) = 0x00D10001u;
    *(uint16_t *)(b + 8) = 0; *(uint16_t *)(b + 10) = 4;
    b[12] = id; b[13] = b[14] = b[15] = 0;
    msg_put(0xD, b);
}

/* The radio task's per-band arrays (PTT_STATE, DV_SUB) are indexed by its unit number: 1 = A, 2 = B (3 = the
   broadcast receiver, never transmits; 0 unused). PTT_BAND() only returns the unit the radio task handled last, and
   here (DSP-control task) it may be either band, so the bands are scanned. (0xD74, 12/2026: PTT_BAND() & 1 gave 0
   for band B, a slot never written: the DROP never fired.) The transmitting band, or 0 */
static uint32_t tx_band(void)
{
    uint32_t b;
    for (b = 1; b <= 2; b++)
        if (PTT_STATE(b) == 2 && DV_SUB(b) == 3)
            return b;
    return 0;
}

static uint32_t last_band = 2;

static void publish(void)
{
    uint32_t b = tx_band();
    if (b) last_band = b;
    b = last_band;
    WALK_ST[1] = (uint32_t)!phys_held() | (uint32_t)(DV_SUB(b) & 0xFFu) << 8 | (uint32_t)PTT_STATE(b) << 16
               | (uint32_t)(SM1 & 0xFFu) << 24;
    WALK_ST[2] = walk_cnt;
    /* both bands' raw states (debug: PTT A | PTT B << 8 | DV sub A << 16 | DV sub B << 24) */
    WALK_ST[3] = (uint32_t)PTT_STATE(1) | (uint32_t)PTT_STATE(2) << 8 | (uint32_t)(DV_SUB(1) & 0xFFu) << 16
               | (uint32_t)(DV_SUB(2) & 0xFFu) << 24;
    WALK_ST[0] = WALK_MAGIC;
}

/* DSP request (cmd 0x60), DSP-control task */
void walk_msg(const volatile uint8_t *d)
{
    int held = phys_held();
    int tx = tx_band() != 0;                                      /* the radio is transmitting (band A or B) */
    int idle = PTT_STATE(1) == 0 && PTT_STATE(2) == 0 && DV_SUB(1) < 3 && DV_SUB(2) < 3;   /* back in receive */
    uint16_t sm = SM1;
    /* slot 1 back in receive: 5 / 6 in dual band; in single band the other receiver is off and it rests in 2 (stock
       takes a key-up there too). 2 is also passed through on the way to 4..6, so it must last a few requests (20 ms) */
    sm_idle = sm == 2 ? (uint8_t)(sm_idle < 4 ? sm_idle + 1 : 4) : 0;
    if (d[0]) arm_trail(8, d[0] | (uint32_t)held << 8 | (uint32_t)tx << 9 | (uint32_t)idle << 10, sm);
    if (tx) rekey_pending = 0;
    if (idle) our_drop = 0;
    switch (d[0]) {
    case 1:                                                      /* DROP */
        if (held && tx && sm == 10 && !our_drop) { our_drop = 1; inject_ptt(0); walk_cnt += 1u; }
        break;
    case 2:                                                      /* KEY */
        if (held && idle && (sm == 5 || sm == 6 || sm_idle >= 3) && !rekey_pending) { rekey_pending = 1; inject_ptt(1); walk_cnt += 1u << 8; }
        break;
    case 3:                                                      /* PERMIT */
        if (held) stock_beep(walk_beep_permit);
        break;
    case 4:                                                      /* FAIL */
        if (held && tx) inject_ptt(0);
        if (held) stock_beep(walk_beep_deny);
        walk_cnt += 1u << 16;
        break;
    case 6:                                                      /* TALK */
        if (!held && tx) {
            if (++rel_wait >= 4 && !rel_posted) { rel_posted = 1; inject_ptt(0); walk_cnt += 1u << 24; }
        } else { rel_wait = 0; if (held) rel_posted = 0; }
        break;
    default:                                                     /* POLL */
        break;
    }
    publish();
}

/* every other DSP message (callerid.c dmr_dsp_handler): keep the status fresh for the DSP */
void walk_publish(void) { publish(); }
