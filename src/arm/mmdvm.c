/*
 * MMDVM modem emulation, phase 0: the protocol core on the CAT ports.
 *
 * The D74 answers the MMDVM serial protocol on its USB / Bluetooth port, without giving the port up: the Com task (0x0B) hands each received
 * chunk of a CAT-owned port to c00c25e2 (CAT line buffer) as {u16 len, u8 port, pad, data[]}; that call goes
 * through mmdvm_com(). An MMDVM frame is "E0 len cmd payload" (len counts the whole frame); 0xE0 never occurs in
 * CAT's ASCII, so a 0xE0 at a frame boundary starts a frame and every other byte stays CAT (compacted in place
 * and passed on). CAT and MMDVM therefore share the port.
 *
 * Phase 0 = a D-STAR-only v1 modem (version, status, config, mode, freq; ACK/NAK) plus a loopback
 * self-test: the D-STAR header and voice frames a host sends come back as received frames after its EOT, so the
 * serial path can be checked end to end before any radio audio is involved.
 * Replies: c006351a(src, data, len, port) -> USB (port 0) or Bluetooth (port 1); the message is allocated from the
 * calling task's pool and the data copied (c009413e / c0036b74).
 */
#include <stdint.h>

#define CAT_LINEBUF ((void (*)(uint8_t *))0xc00c25e3u)          /* stock: owner-1 consumer, {len,port,data} */
#define PORT_OUT    ((void (*)(unsigned, const void *, unsigned, unsigned))0xc006351bu)  /* src, data, len, port */
#define SRC_COM     0x0Bu
/* Sends to the host never block (radio froze mid key-up with TX lit, 2026-12-15, three times, all over BT).
 * PORT_OUT (c006351a -> c00449b6 -> BT c0036b74 / USB c009413e) takes a message from the COM pool (id 0x0B = SRC_COM,
 * 6 KB, table 0xC0142630) with get_mpl TMO_FEVR (c001c612) and posts it to the port task's data queue with TMO_FEVR
 * (c001c4e4 -> c004b298), halting on an error (c001ada0). If the BT task falls behind, the Com task (our replies;
 * also the debug CAT) and the DSP-control task (our frames, and the TX state machine) block on its full queue,
 * while the BT task blocks posting host bytes to the Com task (c00701c4 -> c0044a16, also TMO_FEVR): a deadlock.
 * port_out() builds the same message itself with the polling variants (c001c648 get, c004b298 with tmo 0) and drops
 * it on a short pool or a full queue. Message: u16 src, u16 dest task, u32 event, u16 len+4, u16 len, u8 0x5F, data. */
#define MPL_GET_POL ((int (*)(unsigned, unsigned, void **, unsigned))0xc001c649u)   /* pool, size, &blk, 0 */
#define MPL_REL     ((void (*)(void *))0xc001c67du)                                  /* blk from MPL_GET_POL */
#define DTQ_SND     ((int (*)(unsigned, void *, int))0xc004b298u)   /* task, blk - 8, tmo; ARM code (even address) */
#define COM_STATE   ((int (*)(void))0xc00279f1u)                                     /* as PORT_OUT: 1 -> */
#define COM_WAKE    ((void (*)(void))0xc0023853u)
#define TASK_ID     ((uint32_t (*)(void))0xc001d6a3u)
#define PORT_MODE   ((const volatile uint8_t *)0xC235E2C6u)                          /* 1: port owned by CAT */
#define COM_ROOM    1024u                       /* left in the COM pool for the stock users */
uint32_t port_drop[3];                          /* debug: messages to the host dropped: COM pool short, port queue
                                                   full, port not in CAT mode */
static void port_send(const void *d, unsigned n, unsigned port);
static void port_out(const void *d, unsigned n, unsigned port)
{
    if (TASK_ID() == SRC_COM && COM_STATE() == 1) COM_WAKE();     /* the Com task only: it uses the stock's one message buffer */
    port_send(d, n, port);
}
static void port_send(const void *d, unsigned n, unsigned port)
{
    uint8_t *m = (uint8_t *)-1;
    void *b = (void *)-1;
    const uint8_t *s = (const uint8_t *)d;
    unsigned i, task = port == 1u ? 0x13u : 9u;
    if (PORT_MODE[port] != 1u) { port_drop[2]++; return; }
    if (MPL_GET_POL(SRC_COM, COM_ROOM, &b, 0) != 0 || b == (void *)-1 || !b) { port_drop[0]++; return; }
    MPL_REL(b);
    if (MPL_GET_POL(SRC_COM, n + 16u, (void **)&m, 0) != 0 || m == (uint8_t *)-1 || !m) { port_drop[0]++; return; }
    *(uint16_t *)(m + 0) = SRC_COM;
    *(uint16_t *)(m + 2) = (uint16_t)task;
    *(uint32_t *)(m + 4) = port == 1u ? 0x01304801u : 0x00900401u;
    *(uint16_t *)(m + 10) = (uint16_t)(n + 4u);
    *(uint16_t *)(m + 12) = (uint16_t)n;
    m[14] = 0x5F;
    for (i = 0; i < n; i++) m[16 + i] = s[i];
    if (DTQ_SND(task, m - 8, 0) != 0) { MPL_REL(m); port_drop[1]++; }
}

#define CMD_GET_VERSION 0x00
#define CMD_GET_STATUS  0x01
#define CMD_SET_CONFIG  0x02
#define CMD_SET_MODE    0x03
#define CMD_SET_FREQ    0x04
#define CMD_DSTAR_HDR   0x10
#define CMD_DSTAR_DATA  0x11
#define CMD_DSTAR_LOST  0x12
#define CMD_DSTAR_EOT   0x13
#define CMD_DMR_DATA2   0x1A
#define CMD_DMR_LOST2   0x1B
#define CMD_YSF_DATA    0x20
#define CMD_YSF_LOST    0x21
#define CMD_P25_HDR     0x30
#define CMD_P25_LDU     0x31
#define CMD_P25_LOST    0x32
#define CMD_NXDN_DATA   0x40
#define CMD_NXDN_LOST   0x41
#define CMD_POCSAG_DATA 0x50                    /* POCSAG in the MMDVM hotspot mode (pghot.c) */
int pghot_data(const uint8_t *p, unsigned n);
void pghot_freq(const uint8_t *p, unsigned n);
void pghot_mode0(void);
int pghot_busy(void);
uint8_t pghot_space(void);
int pghot_mode_ok(uint8_t mode);
#ifndef HANG_LOG
#define HANG_LOG 0                              /* make DEBUG=1 */
#endif
#define CMD_MEMR        0x7C                    /* debug build: {u32 address, u8 n <= 240} -> {u32 address, n bytes} */
#define CMD_ACK         0x70
#define CMD_NAK         0x7F
#define MODE_DSTAR_BIT  0x01

/* v1 reports no capabilities: hosts infer them from the text (ReflectorLink treats "... D-Star terminal" as D-STAR
   only), and the status's mode byte says what is enabled */
static const char version_desc[] = "0xD74 TH-D74 MMDVM terminal";
#define MODES_TERM      0x1Fu                   /* D-Star, DMR, YSF, P25, NXDN */

/* per-port frame assembler */
static struct { uint8_t buf[256]; uint16_t n, want; } asm_[2];

/* modem state */
static uint8_t st_mode;                         /* SET_MODE: 0 idle, 1 D-Star */
static uint8_t st_tx;                           /* loopback replay in progress */

/* loopback store: header + up to LB_MAX 12-byte frames */
#define LB_MAX 512                              /* 10.24 s */
static uint8_t lb_hdr[41], lb_have_hdr;
static uint8_t lb_fr[LB_MAX][12];
static uint16_t lb_n;

uint32_t mmdvm_cnt[12];                         /* debug: frames, cmds, acks, naks, bad, cat bytes, lb frames, replays,
                                                   term frames in, fifo drops, pumped to DSP, DSP requests */

/* ---- terminal mode: host D-STAR voice -> DSP (phase 1) ----
 * mmdvm_term = 1 (set by debug poke for now; menu later): host frames are played on band A instead of looped back.
 * ARM FIFO (Com task writes, DSP-control task reads) -> shared ring at 0x80001F40 (ARM writes only):
 *   +0 u32 magic, +4 u8 call seq, +5 u8 active, +6 u8 wr (frames written this call), +7 u8 eot,
 *   +8 6 x 9-byte AMBE slots (slot = wr % 6), MMDVM byte order.
 * The DSP keeps its read count to itself and asks for more with class 0 cmd 0x61 {seq, rd} (hook.c). */
uint8_t mmdvm_term;                             /* terminal mode in effect (menu 997 or mmdvm_term_force) */
uint8_t mmdvm_hot;                              /* hotspot mode in effect (menu 997 or mmdvm_term_force) */
uint8_t mmdvm_term_force;                       /* debug/tests: poke 1 (terminal) or 2 (hotspot) to force a mode */
#define HS ((volatile uint8_t *)0x80001F40u)
#define HS_MAGIC 0x53484D4Du                   /* "MMHS" */
#define FIFO_N 256u
static uint8_t fifo[FIFO_N][12];                 /* MMDVM DSTAR_DATA: 9 AMBE + 3 slow data */
static volatile uint16_t fifo_wr, fifo_rd;     /* wr: Com task, rd: DSP-control task */
static volatile uint8_t term_eot_pending;
static uint8_t hs_seq, hs_wr;

#define RX_HDR_A ((volatile uint8_t *)0x80000C10u)   /* band A RX header slot (stock DSP RF header, A4 kind 0) */
static void term_header(const uint8_t *h)
{
    unsigned i;
    for (i = 0; i < 41; i++) RX_HDR_A[i] = h[i];   /* the DSP announces it as the received RF header */
    fifo_rd = fifo_wr;                         /* drop leftovers of an earlier call */
    term_eot_pending = 0;
    hs_wr = 0;
    HS[6] = 0; HS[7] = 0;
    *(volatile uint32_t *)HS = HS_MAGIC;
    HS[4] = ++hs_seq;
    HS[5] = 1;
}
static uint8_t hs_quiet;                        /* hotspot: DSP polls since the last host frame */
static void term_frame(const uint8_t *p)
{
    unsigned i;
    if ((uint16_t)(fifo_wr - fifo_rd) >= FIFO_N) { mmdvm_cnt[9]++; return; }
    for (i = 0; i < 12; i++) fifo[fifo_wr % FIFO_N][i] = p[i];
    fifo_wr++;
    hs_quiet = 0;
    mmdvm_cnt[8]++;
}
/* DSP-control task: class 0 cmd 0x61 {seq, rd} */
/* mic -> host: class 0 cmd 0x62 {flags (1 first, 2 last), 9 AMBE (MMDVM order), 3 slow data} from the DSP
   (hook.c term_tx_tap) while terminal mode is on; the TX header is the one the radio wrote for its DSP */
#define TX_HDR ((const volatile uint8_t *)0x80000644u)
static uint8_t mm_port;                         /* port the host last used */
static void mlog(unsigned dir, unsigned port, uint8_t cmd, unsigned len, const volatile uint8_t *p);
static void tx_out(uint8_t cmd, const volatile uint8_t *p, unsigned n)   /* own buffer: DSP-control task */
{
    static uint8_t f[256];
    if (n > 252u) n = 252u;
    unsigned i;
    f[0] = 0xE0; f[1] = (uint8_t)(n + 3); f[2] = cmd;
    for (i = 0; i < n; i++) f[3 + i] = p[i];
    mlog(1, mm_port, cmd, n, p);
    port_out(f, n + 3, mm_port);
}
/* D-STAR header CRC (CCITT, reflected 0x8408, init 0xFFFF, inverted; little-endian at bytes 39..40) */
static void hdr_crc(uint8_t *h)
{
    uint16_t crc = 0xFFFFu;
    unsigned i, k;
    for (i = 0; i < 39; i++) {
        crc ^= h[i];
        for (k = 0; k < 8; k++) crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
    }
    crc ^= 0xFFFFu;
    h[39] = (uint8_t)crc; h[40] = (uint8_t)(crc >> 8);
}
/* The header for the host: the radio's TX header (MY, suffix, UR as set on the radio), sent as a DV-mode header:
   flags 0 (no repeater bit), RPT1 = RPT2 = "DIRECT" (the host addresses it to its reflector; a DR route to a hotspot
   must not leak into it), with a valid CRC (the CRC bytes in the TX header buffer are stale: the DSP computes the
   on-air CRC itself; BlueDV drops headers with a bad CRC). */
static void host_header(uint8_t *h)
{
    static const char direct[8] = { 'D', 'I', 'R', 'E', 'C', 'T', ' ', ' ' };
    unsigned i;
    for (i = 0; i < 41; i++) h[i] = TX_HDR[i];
    h[0] = 0; h[1] = 0; h[2] = 0;
    for (i = 0; i < 8; i++) { h[3 + i] = (uint8_t)direct[i]; h[11 + i] = (uint8_t)direct[i]; }
    hdr_crc(h);
}
void mmdvm_tx_frame(const volatile uint8_t *d)
{
    if (!mmdvm_term) return;
    if (d[0] & 2u) { tx_out(CMD_DSTAR_EOT, d, 0); return; }
    if (d[0] & 1u) {
        uint8_t h[41];
        host_header(h);
        tx_out(CMD_DSTAR_HDR, h, 41);
    }
    tx_out(CMD_DSTAR_DATA, d + 1, 12);
}

static void hs_service(const volatile uint8_t *d);
uint8_t mmdvm_dsp_stat[8];                     /* last 0x61 payload: seq, rd, end, underruns, checksum */
void mmdvm_dsp_req(const volatile uint8_t *d)
{
    uint8_t seq = d[0], rd = d[1];
    unsigned i;
    mmdvm_cnt[11]++;
    for (i = 0; i < 8; i++) mmdvm_dsp_stat[i] = d[i];
    if (mmdvm_hot) hs_service(d);               /* hotspot: keying state machine (task 0xF) */
    if (d[2]) { if (seq == hs_seq) HS[5] = 0; return; }       /* DSP finished the call */
    if (seq != hs_seq || !HS[5]) return;
    {
        unsigned nslot = mmdvm_hot ? 4u : 6u, size = mmdvm_hot ? 12u : 9u;   /* hotspot slots carry slow data */
        while ((uint8_t)(hs_wr - rd) < nslot && fifo_rd != fifo_wr) {
            volatile uint8_t *slot = HS + 8 + (hs_wr % nslot) * size;
            for (i = 0; i < size; i++) slot[i] = fifo[fifo_rd % FIFO_N][i];
            fifo_rd++;
            HS[6] = ++hs_wr;
            mmdvm_cnt[10]++;
        }
    }
    if (term_eot_pending && fifo_rd == fifo_wr) HS[7] = 1;
}                          /* debug: frames, cmds, acks, naks, bad, cat bytes, lb frames, replays */

static uint8_t out[260];
uint8_t mmdvm_host_cc = 0xFF;                   /* SET_CONFIG colour code (0xFF = none yet) */
static void hs_header(const uint8_t *h);

/* ---- terminal mode, our modes (DMR, YSF, P25, NXDN) ----
 * Host -> radio: frames (control byte + raw channel bits, as MMDVMHost sends them) queue here for the DSP, which plays
 * them on band A through our receivers. Radio -> host: the DSP sends each frame our framers make during an RF-off
 * key-up in chunks (class 0 cmd 0x65 start {mmdvm cmd, length, up to 14 bytes}, cmd 0x66 continuation {offset, up to
 * 15 bytes}); complete frames go to the host as the MMDVM command. */
#define MQ_N 24u
static struct { uint8_t cmd, len; uint8_t d[218]; } mq[MQ_N];
static volatile uint8_t mq_wr, mq_rd;
uint32_t mq_cnt[6];                             /* debug: frames in, dropped (full), to DSP, frames out, chunk errors,
                                                   lost markers out */
static uint8_t mq_space(void)
{
    uint8_t used = (uint8_t)(mq_wr - mq_rd);
    return used >= MQ_N ? 0u : (uint8_t)(MQ_N - used);
}
/* shared ring for the DSP (shram, ARM writes only): +0 magic, +4 seq, +5 active, +6 wr, +7 eot; +64: 8 slots of 224
   bytes {mmdvm cmd, n, ctl + frame (n bytes)}. The DSP asks for refills with class 0 cmd 0x67 {seq, rd, ended}. */
#define TQ       ((volatile uint8_t *)0x80001400u)
#define TQ_MAGIC 0x51544D4Du                   /* "MMTQ" */
#define TQ_SLOTS 8u
#define TQ_SLOT  224u
static uint8_t tq_seq, tq_wr, tq_call, tq_eot;
static void tq_fill(uint8_t rd)
{
    unsigned i;
    while ((uint8_t)(tq_wr - rd) < TQ_SLOTS && mq_rd != mq_wr) {
        volatile uint8_t *sl = TQ + 64u + (tq_wr % TQ_SLOTS) * TQ_SLOT;
        const uint8_t *e = &mq[mq_rd % MQ_N].cmd;
        unsigned n = mq[mq_rd % MQ_N].len;
        sl[0] = e[0]; sl[1] = (uint8_t)n;
        for (i = 0; i < n; i++) sl[2 + i] = mq[mq_rd % MQ_N].d[i];
        mq_rd++;
        TQ[6] = ++tq_wr;
        mq_cnt[2]++;
    }
    if (tq_eot && mq_rd == mq_wr) TQ[7] = 1;
}
static void mq_put(uint8_t cmd, const uint8_t *p, unsigned n)
{
    unsigned i;
    if (cmd == CMD_DMR_LOST2 || cmd == CMD_YSF_LOST || cmd == CMD_P25_LOST || cmd == CMD_NXDN_LOST) {
        if (tq_call) { tq_eot = 1; if (mq_rd == mq_wr) TQ[7] = 1; }   /* the DSP ends after the last frame */
        return;
    }
    if (n < 2u || n > sizeof mq[0].d) return;
    if ((uint8_t)(mq_wr - mq_rd) >= MQ_N) { mq_cnt[1]++; return; }
    mq[mq_wr % MQ_N].cmd = cmd;
    mq[mq_wr % MQ_N].len = (uint8_t)n;
    for (i = 0; i < n; i++) mq[mq_wr % MQ_N].d[i] = p[i];
    mq_wr++;
    mq_cnt[0]++;
    if (!tq_call) {                             /* a new host call: new ring sequence, first slots now */
        tq_call = 1; tq_eot = 0; tq_wr = 0;
        *(volatile uint32_t *)TQ = TQ_MAGIC;
        TQ[5] = 0; TQ[6] = 0; TQ[7] = 0;
        TQ[4] = ++tq_seq;
        tq_fill(0);
        TQ[5] = 1;
    }
}
void mmdvm_tq_req(const volatile uint8_t *d)   /* task 0xF: class 0 cmd 0x67 {seq, rd, ended} */
{
    if (d[0] != tq_seq || !tq_call) return;
    if (d[2]) { tq_call = 0; TQ[5] = 0; return; }   /* the DSP ended the call: the next frame starts a new one */
    tq_fill(d[1]);
}
static uint8_t fo_buf[220], fo_cmd, fo_len, fo_have;
void mmdvm_frame_start(const volatile uint8_t *d)   /* cmd 0x65 {mmdvm cmd, length, data[0..13]} */
{
    unsigned i, k;
    if (!mmdvm_term) return;
    fo_cmd = d[0]; fo_len = d[1]; fo_have = 0;
    if (fo_len > sizeof fo_buf) { mq_cnt[4]++; fo_len = 0; return; }
    if (fo_len == 0u) { tx_out(fo_cmd, d, 0); mq_cnt[5]++; return; }   /* a LOST marker */
    k = fo_len < 14u ? fo_len : 14u;
    for (i = 0; i < k; i++) fo_buf[i] = d[2 + i];
    fo_have = (uint8_t)k;
    if (fo_have >= fo_len) { tx_out(fo_cmd, fo_buf, fo_len); mq_cnt[3]++; fo_len = 0; }
}
void mmdvm_frame_more(const volatile uint8_t *d)    /* cmd 0x66 {offset, data[0..14]} */
{
    unsigned i, off = d[0];
    if (!mmdvm_term || !fo_len) return;
    if (off != fo_have) { mq_cnt[4]++; fo_len = 0; return; }    /* a chunk went missing: drop the frame */
    for (i = 0; i < 15u && fo_have < fo_len; i++) fo_buf[fo_have++] = d[1 + i];
    if (fo_have >= fo_len) { tx_out(fo_cmd, fo_buf, fo_len); mq_cnt[3]++; fo_len = 0; }
}
static int hs_busy(void);

/* debug traffic log (read with thd74dbg peek): 8-byte entries {dir (0 host->radio, 1 radio->host), port, cmd, len,
   RX/TX flag 0xC235D580 (2 = transmitting), b0, b1, run count}; runs of the same dir+cmd (voice data) are collapsed
   into one entry; status polls/replies are not logged. catlog: CAT bytes from the host, in order. */
uint8_t mmlog[256][8];
uint32_t mmlog_n;
uint8_t catlog[512];
uint32_t catlog_n;
static void mlog(unsigned dir, unsigned port, uint8_t cmd, unsigned len, const volatile uint8_t *p)
{
    uint8_t *e;
    if (cmd == 0x01) return;                                       /* GET_STATUS and its reply */
    if (mmlog_n) {
        e = mmlog[(mmlog_n - 1u) & 255u];
        if (e[0] == dir && e[2] == cmd && (cmd == 0x11 || cmd == 0x70)) { if (e[7] < 255) e[7]++; return; }
    }
    e = mmlog[mmlog_n++ & 255u];
    e[0] = (uint8_t)dir; e[1] = (uint8_t)port; e[2] = cmd; e[3] = (uint8_t)len;
    e[4] = *(volatile uint8_t *)0xC235D580u;
    e[5] = len > 0 ? p[0] : 0; e[6] = len > 1 ? p[1] : 0; e[7] = 1;
}

static void send(unsigned port, uint8_t cmd, const uint8_t *p, unsigned n)
{
    unsigned i;
    if (n > 252) n = 252;
    out[0] = 0xE0; out[1] = (uint8_t)(n + 3); out[2] = cmd;
    for (i = 0; i < n; i++) out[3 + i] = p[i];
    mlog(1, port, cmd, n, p);
    port_out(out, n + 3, port);
}
static void ack(unsigned port, uint8_t cmd) { send(port, CMD_ACK, &cmd, 1); mmdvm_cnt[2]++; }
static void nak(unsigned port, uint8_t cmd, uint8_t err)
{
    uint8_t p[2] = { cmd, err };
    send(port, CMD_NAK, p, 2); mmdvm_cnt[3]++;
}

/* replay in batches of whole frames (one port message per ~512 bytes: the Com task's message pool stays small) */
static uint8_t rb[512];
static unsigned rb_n;
static void rb_flush(unsigned port) { if (rb_n) port_out(rb, rb_n, port); rb_n = 0; }
static void rb_put(unsigned port, uint8_t cmd, const uint8_t *p, unsigned n)
{
    unsigned i;
    if (rb_n + n + 3 > sizeof rb) rb_flush(port);
    rb[rb_n++] = 0xE0; rb[rb_n++] = (uint8_t)(n + 3); rb[rb_n++] = cmd;
    for (i = 0; i < n; i++) rb[rb_n++] = p[i];
}
static void loopback_replay(unsigned port)
{
    unsigned i;
    st_tx = 1;
    if (lb_have_hdr) rb_put(port, CMD_DSTAR_HDR, lb_hdr, 41);
    for (i = 0; i < lb_n; i++) rb_put(port, CMD_DSTAR_DATA, lb_fr[i], 12);
    rb_put(port, CMD_DSTAR_EOT, 0, 0);
    rb_flush(port);
    st_tx = 0;
    mmdvm_cnt[7]++;
    lb_have_hdr = 0; lb_n = 0;
}

static void frame(unsigned port, const uint8_t *f, unsigned len)
{
    const uint8_t *p = f + 3;
    unsigned n = len - 3, i;
    uint8_t cmd = f[2];
    mmdvm_cnt[1]++;
    mlog(0, port, cmd, n, p);
    switch (cmd) {
    case CMD_GET_VERSION: {
        uint8_t v[1 + sizeof version_desc];
        v[0] = 1;                                                  /* protocol version 1 */
        for (i = 0; i < sizeof version_desc - 1; i++) v[1 + i] = (uint8_t)version_desc[i];
        send(port, CMD_GET_VERSION, v, sizeof version_desc);
        break;
    }
    case CMD_GET_STATUS: {
        /* in terminal mode the state is always
           D-Star (BlueDV Connect never sends SET_MODE and holds its network audio while the modem reads idle) and the
           space at most 127 (a host may read the byte as signed) */
        /* v1: modes, state, flags, space D-Star, DMR slot 1, DMR slot 2, YSF, P25, NXDN, POCSAG. Our modes: terminal
           mode only, space in frames of the host -> radio queue */
        uint8_t on = mmdvm_term || mmdvm_hot;
        uint16_t space = on ? (uint16_t)(FIFO_N - (uint16_t)(fifo_wr - fifo_rd)) : (uint16_t)(LB_MAX - lb_n);
        uint8_t ms = mmdvm_term ? mq_space() : 0u;
        uint8_t s[10] = { mmdvm_term ? MODES_TERM : MODE_DSTAR_BIT,
                          ((mmdvm_term && st_mode >= 2u && st_mode <= 5u) || (mmdvm_hot && st_mode == 6u)) ? st_mode : on ? 1u : st_mode,
                          (uint8_t)((st_tx || hs_busy()) ? 0x01 : 0x00),
                          (uint8_t)(space > 127 ? 127 : space), 0, ms, ms, ms, ms, pghot_space() };
        send(port, CMD_GET_STATUS, s, sizeof s);
        break;
    }
    case CMD_SET_CONFIG:
        if (n >= 7u) mmdvm_host_cc = p[6] & 0x0Fu;   /* v1: DMR colour code (our DMR key-ups in terminal mode) */
        ack(port, cmd);                         /* hosts (BlueDV, MMDVMHost) may enable more modes: only D-Star works,
                                                   SET_MODE refuses the others */
        break;
    case CMD_SET_MODE:                          /* 0 idle, 1 D-Star; 2 DMR, 3 YSF, 4 P25, 5 NXDN in terminal mode */
        if (n >= 1 && p[0] != 6u) pghot_mode0();   /* the end of the host's POCSAG burst (idle, or D-STAR at once) */
        if (n >= 1 && (p[0] <= 1u || (mmdvm_term && p[0] <= 5u) || pghot_mode_ok(p[0]))) { st_mode = p[0]; ack(port, cmd); }
        else nak(port, cmd, 4);
        break;
    case CMD_DMR_DATA2: case CMD_DMR_LOST2: case CMD_YSF_DATA: case CMD_YSF_LOST:
    case CMD_P25_HDR: case CMD_P25_LDU: case CMD_P25_LOST: case CMD_NXDN_DATA: case CMD_NXDN_LOST:
        if (mmdvm_term) mq_put(cmd, p, n);     /* our modes, terminal mode: to band A's receivers */
        break;
    case CMD_SET_FREQ:
        pghot_freq(p, n);
        ack(port, cmd);
        break;
    case CMD_POCSAG_DATA: {
        int r = pghot_data(p, n);
        if (r) nak(port, cmd, (uint8_t)r); else ack(port, cmd);
        break;
    }
    case CMD_DSTAR_HDR:
        if (n != 41) break;
        if (mmdvm_term) { term_header(p); break; }
        if (mmdvm_hot) { hs_header(p); break; }
        for (i = 0; i < 41; i++) lb_hdr[i] = p[i];
        lb_have_hdr = 1; lb_n = 0;
        break;
    case CMD_DSTAR_DATA:
        if (n < 12) break;
        if (mmdvm_term || mmdvm_hot) { term_frame(p); break; }
        if (lb_n < LB_MAX) { for (i = 0; i < 12; i++) lb_fr[lb_n][i] = p[i]; lb_n++; mmdvm_cnt[6]++; }
        break;
    case CMD_DSTAR_LOST:
    case CMD_DSTAR_EOT:
        if (mmdvm_term || mmdvm_hot) { term_eot_pending = 1; break; }
        if (lb_have_hdr || lb_n) loopback_replay(port);
        break;
#if HANG_LOG
    case CMD_MEMR: {                            /* works while the UI task (CAT) hangs; main RAM and our shared RAM only */
        uint32_t a;
        if (n != 5 || p[4] > 240) { nak(port, cmd, 4); break; }
        a = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        n = p[4];
        if (!((a >= 0xC0000000u && a + n <= 0xC2500000u) || (a >= 0x80000000u && a + n <= 0x80002000u))) { nak(port, cmd, 4); break; }
        out[0] = 0xE0; out[1] = (uint8_t)(n + 7); out[2] = cmd;
        for (i = 0; i < 4; i++) out[3 + i] = p[i];
        for (i = 0; i < n; i++) out[7 + i] = ((const volatile uint8_t *)a)[i];
        port_send(out, n + 7, port);
        break;
    }
#endif
    default:
        nak(port, cmd, 1);
        break;
    }
}

/* Stack of the Com task (id 11), which runs everything below plus all CAT commands. Stock gives it 512 bytes at
   0xC235573C; with mmdvm_com's frame under every CAT command the measured high-water mark was 396, including the 72
   bytes the kernel pushes on the task's own stack when an interrupt preempts it. An overflow runs into the timer
   task's live stack just below. Makefile STACK_PATCHES points the stock task table here. The kernel fills it with the
   task id (0x0B) at creation, so the unused part can be read back. */
uint8_t com_stack[2048] __attribute__((aligned(8)));

/* replaces the Com router's call to the CAT line buffer (c008f3be): split MMDVM frames out of the chunk */
void mmdvm_com(uint8_t *m)
{
    uint16_t len = *(uint16_t *)m;
    unsigned port = m[2] & 1u, i, k = 0;
    uint8_t *d = m + 4;
    for (i = 0; i < len; i++) {
        uint8_t c = d[i];
        if (asm_[port].want == 0) {
            if (asm_[port].n == 0) {
                if (c == 0xE0) { asm_[port].buf[0] = c; asm_[port].n = 1; continue; }
                d[k++] = c;                                        /* CAT byte */
                catlog[catlog_n++ & 511u] = c;
                continue;
            }
            /* length byte */
            if (c < 3) { asm_[port].n = 0; mmdvm_cnt[4]++; continue; }   /* 0 = long frame: not supported */
            asm_[port].buf[1] = c; asm_[port].want = c; asm_[port].n = 2;
            continue;
        }
        asm_[port].buf[asm_[port].n++] = c;
        if (asm_[port].n >= asm_[port].want) {
            mmdvm_cnt[0]++;
            mm_port = (uint8_t)port;
            frame(port, asm_[port].buf, asm_[port].want);
            asm_[port].n = 0; asm_[port].want = 0;
        }
    }
    mmdvm_cnt[5] += k;
    *(volatile uint32_t *)HS = HS_MAGIC;            /* mode flag for the DSP (refreshed on host traffic) */
    HS[62] = mmdvm_term ? 1u : mmdvm_hot ? 2u : 0u;
    if (k) { *(uint16_t *)m = (uint16_t)k; CAT_LINEBUF(m); }
}

/* ---- terminal mode TX with the transmitter OFF:
 * while mmdvm_term is on, a key-up runs the DSP's DV transmit chain (DSP 0/0x12 = 1: the stock D-STAR encoder fills
 * the DV generator ring, which hook.c forwards to the host) and reports "TX live" (DSP 2/4 = 1, 0xf20623), but never
 * sets the TX frequency/PLL, never turns the PA on ('D' TX bits) and never starts APC. Key-down stays stock.
 * Decided once per key-up (rf_inhibit, cleared by trim.c tx_off). rf_blocked counts suppressed RF actions on
 * paths that should be unreachable while inhibited: it must stay 0. ---- */
#define TXP        ((volatile uint8_t *)0xC235D940u)   /* TX params: +8 tone type, +0x15 TX sub-state */
#define RXTX       (*(volatile uint8_t *)0xC235D580u)  /* 1 RX, 2 TX */
#define PENDING    (*(volatile uint16_t *)0xC235E2C4u) /* bit 1 = TX reply owed (handler 17 sets it) */
#define TX_PREP    ((void (*)(void))0xC00C55DFu)
#define TX_STEP    ((uint32_t (*)(void))0xC00C56C9u)
#define PA_ON      ((void (*)(void))0xC00632CDu)
#define SUBMPU_REQ ((void (*)(uint32_t, uint32_t))0xC0063399u)
#define DSP_TXON   ((void (*)(volatile uint8_t *, uint32_t, uint32_t))0xC0060C7Bu)
#define DSP_TXLIVE ((void (*)(uint32_t))0xC0060F17u)
#define STEP       ((void (*)(uint32_t, uint32_t))0xC00C58BFu)
#define REPLY      ((void (*)(uint32_t, uint32_t))0xC00C47DDu)
#define SET_NEXT   ((void (*)(uint32_t, uint32_t))0xC00C2A1Bu)
#define TERM_SUB   20u

uint8_t rf_inhibit, rf_blocked, term_txups;
uint8_t hs_tx;                                  /* hotspot: the current TX is a host call (term_tx_prep .. tx_off) */
static volatile uint8_t hs_this_tx;             /* set by hs_txcfg (radio task) for a key-up we injected */
uint32_t term_setting(void);                    /* trim.c: menu 997 = MMDVM Terminal */
void mmdvm_term_update(uint32_t set);           /* below */
static uint8_t term_live;
void pos_keyup(void);                           /* pos.c */

void term_tx_prep(void)                         /* replaces bl c00c55de in handler 17 (every slot-1 TX request) */
{
    uint8_t t;
    pos_keyup();                                /* before the DSP starts: no old position in this call */
    mmdvm_term_update(term_setting());          /* the menu setting itself decides, not a cached copy (trim.c tx_freq
                                                   reads settings in this task the same way) */
    rf_inhibit = (mmdvm_term && TXP[5] == 2u) ? 1u : 0u;   /* DV/DR key-ups only (FM transmits) */
    hs_tx = (mmdvm_hot && hs_this_tx && TXP[5] == 2u) ? 1u : 0u;   /* hotspot: this key-up carries a host call */
    HS[63] = hs_tx;                             /* the DSP feeds the host frames to the DV generator (hook.c) */
    if (!rf_inhibit) { TX_PREP(); return; }
    term_live = 0; term_txups++;
    SUBMPU_REQ(1, 1);
    t = TXP[8];                                 /* tone fix-ups as c00c5610 */
    if ((uint8_t)(t - 1u) < 2u) TXP[8] = 1; else if (t == 3u) TXP[8] = 2;
    if (RXTX != 2u) { RXTX = 2u; DSP_TXON(TXP, 1, 0x5F); }   /* DSP 0/0x12 = 1: DV generator + encoder */
    TXP[0x15] = TERM_SUB;
    STEP(1, 20);
}
uint32_t term_tx_step(void)                     /* replaces bl c00c56c8 at the state-8 and state-9 step handlers */
{
    if (!rf_inhibit) return TX_STEP();
    if (TXP[0x15] != TERM_SUB) rf_blocked++;    /* a stray sub-MPU reply moved the sub-state: still no RF */
    if (!term_live && (PENDING & 2u)) { term_live = 1; DSP_TXLIVE(1); REPLY(1, 0); SET_NEXT(1, 10); }
    else if (term_live) SET_NEXT(1, 10);
    return 0x7F;
}
void term_pa_on(void)                           /* replaces bl c00632cc in c00c5700 (PA on): interlock */
{
    if (rf_inhibit) { rf_blocked++; return; }
    PA_ON();
}

/* UI task (menu 997 commit, term_poll after each redraw pass): menu setting (0 off, 1 terminal, 2 hotspot) ->
   mmdvm_term / mmdvm_hot and the DSP's copy HS[62] (same values; the DSP forwards mic frames only in terminal mode) */
void mmdvm_term_update(uint32_t set)
{
    uint8_t v = (uint8_t)(mmdvm_term_force ? mmdvm_term_force : set);
    if (v > 2u) v = 0;
    if (v == HS[62] && *(volatile uint32_t *)HS == HS_MAGIC && mmdvm_term == (v == 1u) && mmdvm_hot == (v == 2u)) return;
    if (v != 1u) HS[5] = 0;                     /* stop a playback in progress */
    if (v != 2u && st_mode == 6u) st_mode = 0;  /* POCSAG is the hotspot mode's: BlueDV must read D-Star */
    mmdvm_term = v == 1u;
    mmdvm_hot = v == 2u;
    *(volatile uint32_t *)HS = HS_MAGIC;
    HS[62] = v;
}

/* ---- MMDVM hotspot (menu 997 = MMDVM Hotspot): band A is the host's
 * D-STAR RF side, transmitter ON.
 * Host -> RF: DSTAR_HEADER starts a ring call (as terminal mode, 4 x 12-byte slots) and arms a key-up; the DSP's
 * first poll (class 0 cmd 0x61, task 0xF) presses PTT through the stock key flow (as walk.c), so every stock check
 * (band edge, TX inhibit, lock, TOT) applies. The key-up's header build (radio task) takes the host header and drops
 * the TX message / GPS / DSQ code; the DSP replaces the encoder's frames and slow data with the host's. The DSP
 * reports the last frame on air (0x61 end) and we release PTT; host silence (1 s) or a TX that ends under us (TOT,
 * the user's PTT release) ends or aborts the call.
 * RF -> host: the DSP sends band A's received header (cmd 0x64, 3 chunks), frames, end and loss (cmd 0x63). ---- */
#define PTT_BAND      ((uint32_t (*)(void))0xC00AAA7Fu)   /* radio band index: 1 = A, 2 = B (& 1 as walk.c) */
#define HB_A          1u                                    /* band A in the radio task's per-band arrays */
#define DISP_SEL      (*(volatile uint8_t *)0xC235E2F8u)    /* the active (PTT) band: 0 = A */
#define BAND_CLASS(b) (*(volatile uint8_t *)(0xC235D3C8u + (b) * 0x14u + 2u))   /* by display band 0 = A: 0 FM, 3 DV, 2 DR */
#define SM1           (*(volatile uint16_t *)0xC235CB12u)
#define PTT_STATE(b)  (*(volatile uint8_t *)(0xC235D6B4u + (b) * 8u + 4u))
#define DV_SUB(b)     (*(volatile uint16_t *)(0xC235D714u + (b) * 8u))
#define KEYREC_PTT    (*(volatile uint8_t *)0xC235A221u)     /* key flow: last state of key 0x19 */
#define GPIO01_IN     (*(volatile uint32_t *)0x01E26020u)    /* GP0[7] = PTT button, 0 = pressed */
#define DSTAR_ST(b)   ((volatile uint8_t *)(0xC2358220u + (b) * 0x44u))
#define TX_HDR_W      ((volatile uint8_t *)0x80000644u)
#define CFG_BUILD     ((void (*)(void))0xC00ECD31u)
#define HDR_BUILD     ((void (*)(void))0xC00ECFE9u)
#define KEY_FLOW      ((int (*)(void *))0xC0098587u)
enum { HSS_IDLE, HSS_REQ, HSS_KEYING, HSS_ON_AIR, HSS_ABORT };
static uint8_t hs_hdr[41], hs_state, hs_wait, hs_eotwait;
static volatile uint8_t hs_keying;
uint32_t hs_cnt[8];                             /* debug: headers, key-ups, on air, released, refused, key-up timeouts,
                                                   aborts, silence ends */
static void inject_ptt(int state)               /* as walk.c */
{
    struct { uint16_t src, dst; uint32_t ev; uint16_t rsv, len; uint8_t key, st, pad[2]; } m;
    m.src = 0x0C; m.dst = 0x210; m.ev = 0x00C01202u; m.rsv = 0; m.len = 4;
    m.key = 0x19; m.st = (uint8_t)state; m.pad[0] = m.pad[1] = 0;
    KEY_FLOW(&m);
}
static uint8_t hs_pgwait;                       /* polls left for band A to settle after a pager burst */
#define HS_PG_POLLS  250u                       /* a call waits at most 5 s for a pager burst (8 batches: 3.6 s) */
#define HS_PG_SETTLE 25u                        /* and 0.5 s for DV after it */
#define HS_PG_REST   10u                        /* at least 0.2 s: a PTT while the radio task still switches is lost */
static int hs_busy(void) { return hs_state == HSS_KEYING || hs_state == HSS_ON_AIR; }
int mmdvm_hs_keyed(void) { return hs_busy(); }   /* pghot.c: no retune of band A under a host call */
static void hs_abort(void)
{
    if (hs_state == HSS_ON_AIR || hs_state == HSS_KEYING) { hs_keying = 0; inject_ptt(0); }   /* never leave it keyed
                                                   (an idle radio ignores the release) */
    hs_state = HSS_ABORT; HS[5] = 0; hs_cnt[6]++;
}

/* Com task: DSTAR_HEADER in hotspot mode */
static void hs_header(const uint8_t *h)
{
    unsigned i;
    hs_cnt[0]++;
    if (hs_state != HSS_IDLE && hs_state != HSS_ABORT) return;   /* a call is still on air: ignore */
    for (i = 0; i < 41; i++) hs_hdr[i] = h[i];
    hdr_crc(hs_hdr);
    fifo_rd = fifo_wr;
    term_eot_pending = 0;
    hs_quiet = 0; hs_wait = 0; hs_eotwait = 0; hs_pgwait = 0;
    hs_wr = 0;
    pghot_mode0();                              /* a host that changes over without SET_MODE */
    HS[6] = 0; HS[7] = 0;
    *(volatile uint32_t *)HS = HS_MAGIC;
    hs_state = HSS_REQ;
    HS[4] = ++hs_seq;                           /* the DSP polls (0x61) at once: hs_service keys up */
    HS[5] = 1;
}

/* task 0xF, every DSP poll of a hotspot call (~20 ms) */
static void hs_service(const volatile uint8_t *d)
{
    int idle = PTT_STATE(HB_A) == 0 && DV_SUB(HB_A) < 3;
    int tx = PTT_STATE(HB_A) == 2 && DV_SUB(HB_A) == 3;
    if (d[0] != hs_seq) return;
    switch (hs_state) {
    case HSS_REQ:
        /* band A still sends the pager burst or is not back in DV: the call waits (its frames queue in the FIFO) */
        if (pghot_busy()) hs_pgwait = HS_PG_SETTLE;
        if (hs_pgwait && (DISP_SEL & 1u) == 0u && hs_wait < HS_PG_POLLS
            && (BAND_CLASS(0) != 3u || !idle || hs_pgwait > HS_PG_SETTLE - HS_PG_REST)) {
            hs_wait++; hs_pgwait--;
            break;
        }
        /* band A must be the PTT band: DISP_SEL, not PTT_BAND(), which here (task 0xF) is only the unit the radio
           task handled last and may be B in dual band (the same mistake walk.c had, 12/2026) */
        if ((DISP_SEL & 1u) != 0u || BAND_CLASS(0) != 3u || !idle || !(SM1 == 5 || SM1 == 6)
            || !((GPIO01_IN >> 7) & 1u)) { hs_cnt[4]++; hs_abort(); break; }
        if (KEYREC_PTT) inject_ptt(0);          /* key record still "pressed" after a TOT: resync */
        hs_keying = 1; hs_wait = 0;
        inject_ptt(1);
        hs_state = HSS_KEYING; hs_cnt[1]++;
        break;
    case HSS_KEYING:
        if (tx) { hs_state = HSS_ON_AIR; hs_quiet = 0; hs_eotwait = 0; hs_cnt[2]++; break; }
        if (++hs_wait > 10) { hs_cnt[5]++; hs_abort(); }   /* the UI refused */
        break;
    case HSS_ON_AIR:
        if (!tx) { hs_abort(); break; }                          /* TOT, the user's PTT, a TX error */
        if (d[2]) { inject_ptt(0); hs_state = HSS_IDLE; hs_cnt[3]++; break; }   /* last frame on air */
        if (!term_eot_pending) {
            if (++hs_quiet >= 50) { term_eot_pending = 1; hs_cnt[7]++; }       /* host silent for 1 s */
        } else if (++hs_eotwait > 100) hs_abort();                             /* no end from the DSP in 2 s */
        break;
    default:
        break;
    }
}

/* radio task 0xE, key-up header build (replaces bl c00ecd30 @ c00f0aa6): for our key-up, no TX message, GPS or
   DSQ code (the struct is rebuilt on every key-up) */
void hs_txcfg(void)
{
    volatile uint8_t *st = DSTAR_ST(PTT_BAND() & 1u);
    hs_this_tx = 0;
    if (hs_keying && (PTT_BAND() & 1u) == HB_A && st[0x22] != 0) {
        hs_keying = 0; hs_this_tx = 1;
        st[0x23] = 0x5F; st[0x21] = 0x5F; st[0x1C] = 0;
    }
    CFG_BUILD();
}
/* (replaces bl c00ecfe8 @ c00f0aaa): the host's header for our key-up (sent as the host made it, CRC recomputed) */
void hs_txhdr(void)
{
    unsigned i;
    HDR_BUILD();
    if (hs_this_tx) for (i = 0; i < 41; i++) TX_HDR_W[i] = hs_hdr[i];
}
/* trim.c tx_off (back to RX) */
void mmdvm_tx_off(void) { hs_tx = 0; HS[63] = 0; }

/* task 0xF: band A RF -> host. The header normally comes from the DSP (cmd 0x64, the RF header that passed its CRC);
   if the stock receiver only gets it later (late entry: header rebuilt from slow data, A4 kind 4), the ARM sends the
   one in band A's header slot once per call. */
static uint8_t rx_hdr[41], rx_hdr_sent;
uint32_t hs_rxev[10];                           /* debug: A0 v0, A0 v1 (late entry), A4 kind 0, A4 kind 4, A1, A2,
                                                   DSP headers sent, slot headers sent, AF (header CRC status) != 0,
                                                   AC (sync failed) */
void mmdvm_rx_hdr(const volatile uint8_t *d)    /* cmd 0x64 {offset, 14 bytes} */
{
    unsigned off = d[0], i;
    if (!mmdvm_hot || off > 28u) return;
    for (i = 0; i < 14 && off + i < 41; i++) rx_hdr[off + i] = d[1 + i];
    if (off == 28u && !rx_hdr_sent) { tx_out(CMD_DSTAR_HDR, rx_hdr, 41); rx_hdr_sent = 1; hs_rxev[6]++; }
}
void mmdvm_rx_frame(const volatile uint8_t *d)  /* cmd 0x63 {flags: 2 end, 4 lost; 9 AMBE, 3 slow data} */
{
    if (!mmdvm_hot) return;
    if (d[0] & 6u) rx_hdr_sent = 0;
    if (d[0] & 2u) tx_out(CMD_DSTAR_EOT, d, 0);
    else if (d[0] & 4u) tx_out(CMD_DSTAR_LOST, d, 0);
    else tx_out(CMD_DSTAR_DATA, d + 1, 12);
}
void mmdvm_rx_event(uint32_t h, const volatile uint8_t *d)   /* class 4 (band A) DSP events */
{
    uint8_t cmd = (uint8_t)(h >> 8), len = (uint8_t)(h >> 24);
    unsigned i;
    if (!mmdvm_hot || hs_tx || RXTX == 2u) return;
    if (cmd == 0xA0 && len == 1) { hs_rxev[d[0] ? 1 : 0]++; rx_hdr_sent = 0; }   /* frame sync: a new call */
    else if (cmd == 0xA4 && len == 1 && (d[0] == 0 || d[0] == 4)) {
        hs_rxev[d[0] ? 3 : 2]++;
        if (!rx_hdr_sent) {
            uint8_t hd[41];
            for (i = 0; i < 41; i++) hd[i] = ((const volatile uint8_t *)0x80000C10u)[i];
            tx_out(CMD_DSTAR_HDR, hd, 41);
            rx_hdr_sent = 1; hs_rxev[7]++;
        }
    } else if (cmd == 0xA1 && len == 0) hs_rxev[4]++;
    else if (cmd == 0xA2 && len == 0) hs_rxev[5]++;
    else if (cmd == 0xAF && len >= 1 && d[0]) hs_rxev[8]++;
    else if (cmd == 0xAC) hs_rxev[9]++;
}
