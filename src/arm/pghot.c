/*
 * Pager hotspot (on unless menu 997 is Terminal / Hotspot): UniPager, transmitter type
 * MMDVM, or MMDVMHost with DAPNETGateway, sends POCSAG batches over USB (mmdvm.c: 0x50, SET_FREQ, SET_MODE 0 / 6,
 * GET_STATUS); they go into the ring in shared
 * RAM (pgst.c, src/dsp/hook.c ps_*), and a stream page job (pager_tx.c) keys the PTT band.
 * SET_FREQ's POCSAG frequency goes to a VFO band the way the stock FO applies a record (UI task: FM, simplex, no tone).
 * Data waits (NAK 5) until
 * the band reads back right, and is refused (NAK 2) if it does not within 1 s.
 * Tasks: pghot_data / _freq / _mode0 / _space run in the Com task, pghot_poll / pghot_job_end in the DSP-control task.
 */
#include <stdint.h>
#include "pgst.h"

#define HDR        ((volatile uint32_t *)0x80001140u)
#define DSPL       ((const volatile uint32_t *)0x80001180u)
#define SLOTS      ((volatile uint8_t *)0x800011C0u)
#define OP_BAND    (*(volatile uint8_t *)0xC235ABB5u)                    /* operation (PTT) band: 0 = A, 1 = B */
#define BAND_CLASS(b) (*(volatile uint8_t *)(0xC235D3C8u + (b) * 0x14u + 2u))   /* 0 FM, 1 NFM, 2 DR, 3 DV, ... */
#define PTT_STATE(u)  (*(volatile uint8_t *)(0xC235D6B4u + (u) * 8u + 4u))     /* unit 1 = A, 2 = B; 2 = TX */
#define TXING()    (PTT_STATE(1) == 2 || PTT_STATE(2) == 2)
#define BAND_REC(b)   ((const volatile uint8_t *)(0xC235C1A0u + (b) * 0x28u))  /* working record; +0 = Hz */
#define BAND_FREQ(b)  (*(const volatile uint32_t *)(0xC235C1A0u + (b) * 0x28u))
#define BAND_MODE(b)  (*(const volatile uint8_t *)(0xC235AB73u + (b) * 0x10u))  /* 0 VFO, 1 MR, 2 DR */
#define BAND_CALL(b)  (*(const volatile uint8_t *)(0xC235AB72u + (b) * 0x10u))  /* 1 = CALL */
/* the body of the stock FO apply (UI handler c008d684 for event 0x21024602), called in the App/UI task: the record into
   the band (c0011bac), the range setters for the frequency's range, then c00215d8(band, 1) sends the band to the radio
   (event 0x00E00201). The posted event itself was not applied on the radio (the handler runs only in a CAT set state). */
#define REC_SET    ((void (*)(const uint8_t *, uint32_t))0xc0011badu)
#define RANGE_OF   ((uint32_t (*)(uint32_t, uint32_t))0xc0027c3fu)      /* (band, Hz) -> frequency range */
#define RANGE_S1   ((void (*)(uint32_t, uint32_t))0xc001139fu)
#define RANGE_S2   ((void (*)(uint32_t, uint32_t))0xc0012135u)
#define RANGE_S3   ((void (*)(uint32_t, uint32_t))0xc0012115u)
#define BAND_APPLY ((void (*)(uint32_t, uint32_t))0xc00215d9u)
/* the UI task applies our record in its message loop (ui_loop_tick: after every message);
   a private message wakes it. Posting CAT FQ's UI event instead reset the radio in hotspot mode. */
#define POOL_GET_NW ((int (*)(uint32_t, uint32_t, void **))0xc001c649u)  /* pool, size, &blk; no wait */
#define MBX_SEND    ((void (*)(uint32_t, void *))0xc001c4e5u)
#define MSG_DONE    ((void (*)(void))0xc001ada1u)
#define UI_IDLE_PASS ((void (*)(void))0xc006464bu)               /* stock: the loop's pass when mailbox 0x1a is empty */
#define APP_DISPATCH ((void (*)(uint8_t *))0xc0023a61u)           /* stock: dispatch of a dst-0x10 message */
#define EV_PG_WAKE  0x00B0FE02u                                    /* private event (not in the image) */

extern uint8_t mmdvm_term, mmdvm_hot;           /* mmdvm.c */
int pager_hot_start(void);                      /* pager_tx.c: 0 started, 2 refused, 5 busy */
void pager_hot_abort(void);
void arm_trail(uint32_t code, uint32_t a, uint32_t b);

static volatile uint8_t ph_on, ph_close;       /* ring open; close asked (the DSP-control task closes) */
static uint8_t ph_band, ph_chan;                /* the band retuned (or checked); memory / CALL: the channel as it is */
static uint32_t ph_set_hz;                      /* the frequency band A was last retuned to */
static uint32_t ph_hz;                          /* the host's POCSAG frequency (last SET_FREQ) */
static uint32_t ph_waits;                       /* NAK 5 replies in a row while waiting (fallback timeout) */
static pgt_t ph_t;                              /* PGT_NONE: retune at the next batch */
uint32_t pghot_cnt[7];                          /* debug: batches in, NAK 5 full, NAK 5 waiting, NAK 2, jobs, retunes, applied */
#define PH_WAITS_MAX 3000u                      /* NAK 5 replies before giving up (UniPager resends at once) */
int pager_hot_idle(void);                       /* pager_tx.c: no page job */

static volatile uint8_t ap_req;                 /* Com task -> UI task: apply ap_rec to band ap_band */
/* records handed to the stock copy (c0011bac -> an ARM word memcpy): word aligned, or it copies shifted bytes (seen on
   the radio: band A's record moved by 3 bytes) */
#define ALIGNED __attribute__((aligned(4)))
static uint8_t ap_band;
static uint8_t ap_rec[0x28] ALIGNED;

/* UI task only: a changed record of a VFO band, applied the stock way. 0 = the frequency is in another range (refused:
   the stock FO goes another way then) */
static int ph_apply(int band, const uint8_t rec[0x28])
{
    uint32_t hz = (uint32_t)rec[0] | (uint32_t)rec[1] << 8 | (uint32_t)rec[2] << 16 | (uint32_t)rec[3] << 24;
    uint32_t r = RANGE_OF((uint32_t)band, hz);
    if (r != RANGE_OF((uint32_t)band, BAND_FREQ(band))) return 0;
    REC_SET(rec, (uint32_t)band);
    RANGE_S1((uint32_t)band, r); RANGE_S2((uint32_t)band, r); RANGE_S3((uint32_t)band, r);
    BAND_APPLY((uint32_t)band, 1);
    pghot_cnt[6]++;
    return 1;
}

/* band A as it was before the first POCSAG burst (the D-STAR hotspot's DV channel): back after the burst */
static volatile uint8_t sv_ok, ph_end;          /* saved; the host ended POCSAG (SET_MODE other than 6), or it cannot send */
static volatile uint8_t sv_busy;                /* the UI task is putting band A back: no retune now */
static uint8_t sv_rec[0x28] ALIGNED;
static volatile uint32_t ph_last;               /* DSP ms clock at the last batch */
#define PH_BACK_MS 10000u                       /* no end from the host: band A back after 10 s without batches */
#define PTT_DOWN() (!((*(volatile uint32_t *)0x01E26020u >> 7) & 1u))   /* GP0[7], the PTT button (as mmdvm.c) */
int mmdvm_hs_keyed(void);                       /* mmdvm.c: a host D-STAR call keys band A */

/* band A must not be retuned now: on air, or a key-up has begun */
static int ph_block(void) { return TXING() || PTT_DOWN() || !pager_hot_idle() || mmdvm_hs_keyed(); }

/* band A's VFO is still as our retune left it (the user did not move it) */
static int ph_ours(void) { return BAND_FREQ(0) == ph_set_hz && (BAND_REC(0)[9] >> 4) == PGT_MODE_FM; }

/* the burst is over: band A may go back. In memory / CALL mode it waits: the VFO is still ours */
static int ph_due(void)
{
    return sv_ok && !ap_req && (ph_end || DSPL[1] - ph_last >= PH_BACK_MS) && BAND_MODE(0) == 0 && BAND_CALL(0) != 1
        && (!ph_on || !pgst_pending(HDR, DSPL)) && !ph_block();
}

/* UI task, after every message: a retune asked by the Com task, or band A back after the burst. The UI task decides
   on the way back, so it needs no host (USB cable pulled, MMDVMHost ended) */
static void pghot_ui_tick(void)
{
    if (ap_req) {
        if (ph_block()) return;                 /* PTT since the request: after it (or cancelled, ph_fail) */
        arm_trail(0x2C, ap_band, ap_rec[9]);
        if (BAND_MODE(ap_band) == 0 && BAND_CALL(ap_band) != 1) ph_apply(ap_band, ap_rec);
        arm_trail(0x2D, ap_band, BAND_CLASS(ap_band));
        ap_req = 0;
        return;
    }
    if (!ph_due()) return;
    sv_busy = 1;
    arm_trail(0x2B, ph_ours(), DSPL[1]);
    if (ph_ours()) ph_apply(0, sv_rec);         /* else the user has tuned band A since: it stays */
    sv_ok = 0; ph_end = 0;
    ph_t.st = PGT_NONE;
    sv_busy = 0;
}

/* mmdvm.c (DSP-control task): band A is not back from a pager burst yet */
int pghot_busy(void) { return sv_ok || ap_req || !pager_hot_idle(); }

/* the retune failed: a request not applied yet is void, band A goes back */
static void ph_fail(void) { ap_req = 0; ph_end = 1; }

/* wake the UI task (mailbox 16, dst 0x10: other dst values are a fatal error); pool: the Com task's is 11, the
   DSP-control task takes the UI's (0x10), as its other messages do (ui.c task_msg). One wake-up at a time. */
static volatile uint8_t ui_waking;
static void ui_wake(uint32_t pool)
{
    uint8_t *q = 0;
    if (ui_waking) return;
    POOL_GET_NW(pool, 4 + 0xc, (void **)&q); MSG_DONE();
    if (!q || q == (uint8_t *)-1) return;       /* the next message to the UI task runs the hook anyway */
    ui_waking = 1;
    *(uint16_t *)q = (uint16_t)pool; *(uint16_t *)(q + 2) = 0x10;
    *(uint32_t *)(q + 4) = EV_PG_WAKE; *(uint16_t *)(q + 8) = 0; *(uint16_t *)(q + 10) = 4;
    q[12] = q[13] = q[14] = q[15] = 0;
    MBX_SEND(16, q); MSG_DONE();
}

/* stock UI task loop, bl @ 0xC00A043C (only call of c006464a): our apply first, then the stock pass redraws it */
static volatile uint32_t ui_beat;               /* debug: UI loop passes */
static uint32_t ap_t0, ap_tl;                   /* debug: when ap_req was set, last stall trail */
void ui_class_watch(void);
void ui_queue_run(void);                        /* ui.c: received pages, rubric news, the clock */
void ui_wake_dsp(void) { ui_wake(0x10); }       /* DSP-control task */
void pos_tick(void);
void ui_loop_tick(void)
{
    ui_beat++;
    ui_waking = 0;                              /* before the work: what comes later wakes us again */
    pos_tick();                                 /* pos.c: first, a call is waiting for it */
    pghot_ui_tick();
    ui_queue_run();
    UI_IDLE_PASS();
    ui_class_watch();                           /* ui.c: the UR line after band A's FM <-> DV */
}

/* stock UI task loop, bl @ 0xC00A04B0: the dst-0x10 dispatch; our wake-up event is not passed on */
void ui_app_msg(uint8_t *m)
{
    if (*(const uint32_t *)(m + 4) == EV_PG_WAKE) { arm_trail(0x2F, ap_req, ui_beat); return; }
    APP_DISPATCH(m);
}

/* Com task: the band to the host's frequency, FM (from DV / NFM), simplex, no tone / CTCSS / DCS / cross / reverse,
   the rest as it is */
static void ph_retune(int band, uint32_t hz)
{
    int i;
    for (i = 0; i < 0x28; i++) ap_rec[i] = BAND_REC(band)[i];
    ap_rec[0] = (uint8_t)hz; ap_rec[1] = (uint8_t)(hz >> 8); ap_rec[2] = (uint8_t)(hz >> 16); ap_rec[3] = (uint8_t)(hz >> 24);
    ap_rec[10] &= 0x04u;
    ap_rec[9] = (uint8_t)((ap_rec[9] & 0x0Fu) | PGT_MODE_FM << 4);
    ap_band = (uint8_t)band;
    ph_set_hz = hz;
    ap_t0 = DSPL[1]; ap_req = 1;
    ui_wake(11);
}

/* POCSAG is part of the MMDVM hotspot mode (menu 997 = MMDVM Hotspot): band A, the hotspot's RF side, sends it.
   MMDVMHost sends it only with POCSAG enabled in its configuration */
static int ph_want(void) { return mmdvm_hot; }

/* Com task: the MMDVM hotspot mode opens the ring; turning off is the DSP-control task's
   (pghot_poll: it aborts the job in the task that keys it) */
static int ph_active(void)
{
    int want = ph_want();
    if (want && !ph_on) { pgst_open(HDR, DSPL); ph_t.st = PGT_NONE; ph_waits = 0; ph_on = 1; }
    else if (!want && ph_on) ph_close = 1;
    return want && ph_on && !ph_close;
}

static void ph_rec(uint8_t rec[0x28]) { int i; for (i = 0; i < 0x28; i++) rec[i] = BAND_REC(ph_band)[i]; }

/* the band is still the one retuned, on the host's frequency, simplex, no tone (or a memory / CALL channel) */
static int ph_ok(void)
{
    uint8_t rec[0x28];
    if ((OP_BAND & 1) != ph_band || BAND_CLASS(ph_band) > 1) return 0;
    if (ph_chan) return BAND_MODE(ph_band) != 0 || BAND_CALL(ph_band) == 1;
    ph_rec(rec);
    return BAND_MODE(ph_band) == 0 && BAND_CALL(ph_band) != 1 && BAND_FREQ(ph_band) == ph_t.hz && pgt_clean(rec);
}

/* pager_tx.c, before a stream job starts and before its PTT press: may the hotspot key now? */
int pghot_key_ok(void)
{
    return ph_on && !ph_close && ph_want() && HDR[0] == PGST_MAGIC && ph_t.st == PGT_READY && ph_ok();
}

static void ph_tune(void)
{
    uint8_t rec[0x28], out[0x28];
    ph_rec(rec);
    (void)pgt_step(&ph_t, BAND_FREQ(ph_band), rec, DSPL[1], out);   /* the FO state: READY once it reads back, or FAIL */
    if (ph_t.st == PGT_FAIL) { arm_trail(0x2A, BAND_FREQ(ph_band), ph_t.hz); ph_fail(); }
}

static int ph_wait(void)                        /* NAK 5, until it took too long: NAK 2 */
{
    if (++ph_waits > PH_WAITS_MAX) { ph_t.st = PGT_FAIL; ph_fail(); pghot_cnt[3]++; return 2; }
    pghot_cnt[2]++;
    return 5;
}

/* the retune of band A for the host's frequency, at a batch: 0 ready, 1 tuning (the batch waits in the ring), 2 refused */
static int ph_tuned(void)
{
    /* band A changed since (back to D-STAR, the dial, A/B): tune it again between pages */
    if (ph_t.st == PGT_READY && !ph_ok() && pager_hot_idle() && !TXING()) ph_t.st = PGT_NONE;
    if (ph_t.st == PGT_FAIL) { ph_t.st = PGT_NONE; return 2; }      /* refused once, the next batch tries again */
    if (ph_t.st == PGT_NONE) {
        uint8_t rec[0x28];
        ph_band = 0;
        ph_chan = BAND_MODE(0) != 0 || BAND_CALL(0) == 1;
        if (ph_chan) {                          /* memory / CALL: the channel as it is, if it is FM / NFM */
            if (BAND_CLASS(0) > 1) return 2;
            ph_t.st = PGT_READY; ph_t.hz = 0; return 0;
        }
        if (ph_block() || ap_req || sv_busy) return 1;              /* not while transmitting / a job runs */
        ph_rec(rec);
        if (ph_hz == BAND_FREQ(0) && pgt_clean(rec) && BAND_CLASS(0) == 0) { ph_t.st = PGT_READY; ph_t.hz = ph_hz; return 0; }
        if (!sv_ok || !ph_ours()) { int i; for (i = 0; i < 0x28; i++) sv_rec[i] = rec[i]; sv_ok = 1; }
        ph_retune(0, ph_hz);                    /* frequency, FM, simplex, no tone: applied in the UI task */
        pghot_cnt[5]++;
        pgt_start(&ph_t, ph_hz, DSPL[1]);
        ph_t.st = PGT_FO;
    }
    if (ph_t.st == PGT_FQ || ph_t.st == PGT_FO) ph_tune();
    if (ph_t.st == PGT_FAIL) { ph_t.st = PGT_NONE; return 2; }
    return ph_t.st == PGT_READY ? 0 : 1;
}

static int ph_kick(void)                        /* 0 a job runs or started, 2 the band cannot send */
{
    int r;
    if (!pgst_pending(HDR, DSPL)) return 0;
    r = pager_hot_start();
    if (r == 0) pghot_cnt[4]++;
    return r == 2 ? 2 : 0;
}

/* 0x50: 0 = ACK, else the NAK reason. A batch is taken while band A is being retuned: the job keys once it is ready
   (MMDVMHost asks for space before it sends and loses a NAKed frame) */
int pghot_data(const uint8_t *p, unsigned n)
{
    int r;
    if (!ph_active()) return 2;
    if (n != PGST_BATCH) return 4;
    if (!pgst_synced(HDR, DSPL)) return ph_wait();                  /* the DSP has not seen the open yet */
    if (!ph_hz) { pghot_cnt[3]++; return 2; }                       /* no SET_FREQ from the host */
    if ((OP_BAND & 1) != 0 && pager_hot_idle()) { pgst_flush(HDR); ph_end = 1; pghot_cnt[3]++; return 2; }   /* PTT band B */
    ph_end = 0; ph_last = DSPL[1];                                  /* before the retune: the UI task leaves band A now */
    if ((r = ph_tuned()) == 2) { pgst_flush(HDR); ph_end = 1; pghot_cnt[3]++; return 2; }
    if (pgst_put(HDR, DSPL, SLOTS, p)) { pghot_cnt[1]++; if (r == 0) ph_kick(); return ph_wait(); }
    ph_waits = 0;
    pghot_cnt[0]++;
    if (r == 0 && ph_ok() && ph_kick() == 2) { pgst_flush(HDR); ph_end = 1; return 2; }
    return 0;
}

/* SET_FREQ {0, rx Hz, tx Hz, level, POCSAG Hz} (LE): kept, applied at the next batch (UniPager sends it once, at its
   start; other hosts send no POCSAG frequency and are ignored) */
void pghot_freq(const uint8_t *p, unsigned n)
{
    uint32_t hz;
    if (n < 14) return;
    hz = (uint32_t)p[10] | (uint32_t)p[11] << 8 | (uint32_t)p[12] << 16 | (uint32_t)p[13] << 24;
    if (!hz) return;
    ph_hz = hz;
    ph_t.st = PGT_NONE; ph_waits = 0;
}

/* the host left POCSAG: SET_MODE other than 6, or a D-STAR header */
void pghot_mode0(void) { if (ph_active()) { pgst_end(HDR); ph_end = 1; } }

/* Com task, at each GET_STATUS (MMDVMHost asks several times a second): batches waiting untuned get band A tuned; after
   the burst band A goes back (pghot_ui_tick) */
static void ph_house(void)
{
    /* debug: a UI request that waits > 1 s: is the UI loop running? (trail 0x2E once a second: UI passes, band A class) */
    if (ap_req && DSPL[1] - ap_t0 > 1000u && DSPL[1] - ap_tl > 1000u) { ap_tl = DSPL[1]; arm_trail(0x2E, ui_beat, BAND_CLASS(0)); }
    if (ph_on && (ph_t.st == PGT_NONE || (ph_t.st == PGT_READY && !ph_ok())) && (OP_BAND & 1) == 0 && ph_hz
        && pgst_pending(HDR, DSPL) && ph_tuned() == 2) { pgst_flush(HDR); ph_end = 1; }
    if ((ap_req && !ph_block()) || ph_due()) ui_wake(11);
}

/* GET_STATUS POCSAG space: the ring's room (MMDVMHost sends 0x50 only while this is > 1); 0 while the hotspot cannot
   take batches */
uint8_t pghot_space(void)
{
    ph_house();
    if (!ph_active() || !pgst_synced(HDR, DSPL) || !ph_hz) return 0;
    if ((OP_BAND & 1) != 0) return 0;                               /* PTT band B: band A cannot be keyed */
    if ((BAND_MODE(0) != 0 || BAND_CALL(0) == 1) && BAND_CLASS(0) > 1) return 0;   /* a DV memory channel: cannot */
    return pgst_space(HDR, DSPL);
}

/* SET_MODE 6 (POCSAG, MMDVMHost): accepted while the hotspot is on */
int pghot_mode_ok(uint8_t mode) { return mode == 6 && ph_active(); }

/* DSP-control task, every other DSP message: closing (a D-STAR MMDVM mode, menu 997); the next job for batches left */
void pghot_poll(void)
{
    if (ph_on && (ph_close || !ph_want())) {
        pager_hot_abort(); pgst_flush(HDR); pgst_close(HDR);
        ph_close = 0; ph_on = 0; ph_end = 1;
    }
    /* the retune finishes here too: batches already in the ring must not wait for the host's next one (seen on the
       radio: 3 batches stuck, band A left in FM) */
    if (ph_on && (ph_t.st == PGT_FQ || ph_t.st == PGT_FO)) {
        ph_tune();
        if (ph_t.st == PGT_FAIL) { pgst_flush(HDR); ph_t.st = PGT_NONE; }
    }
    if (ph_on && ph_t.st == PGT_READY && ph_ok() && ph_kick() == 2) { pgst_flush(HDR); ph_end = 1; }
    /* batches that cannot go out (PTT band B; band A moved and the host is gone): dropped, else band A never goes back */
    if (ph_on && pgst_pending(HDR, DSPL) && pager_hot_idle() && !TXING()
        && ((OP_BAND & 1) != 0 || DSPL[1] - ph_last >= PH_BACK_MS)) { pgst_flush(HDR); ph_end = 1; }
    if ((ap_req && !ph_block()) || ph_due()) ui_wake_dsp();
}

/* pager_tx.c (UI task), a page from the list: the page band's mode NFM -> FM for the page and back after it (VFO only:
   in memory / CALL mode the band stays NFM). 1 = applied */
int pghot_set_mode(int band, uint8_t mode)
{
    uint8_t r[0x28] ALIGNED;
    int i;
    band &= 1;
    if (BAND_MODE(band) != 0 || BAND_CALL(band) == 1 || (BAND_REC(band)[9] >> 4) == mode) return 0;
    for (i = 0; i < 0x28; i++) r[i] = BAND_REC(band)[i];
    r[9] = (uint8_t)((r[9] & 0x0Fu) | mode << 4);
    return ph_apply(band, r);
}

/* pager_tx.c, a stream job ended: a failure (bad job, no key-up, not FM) drops the ring; SENT / ABORT keep it */
void pghot_job_end(uint8_t res)
{
    if (res >= 1 && res <= 3) pgst_flush(HDR);
}
