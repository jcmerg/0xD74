/*
 * TH-D74 ARM DSP-message handler (Thumb, ARM926EJ-S), placed in the unused 0xFF padding of the FIRMWARE image
 * (copied to RAM at boot); calls go to ui.c's call line.
 *
 * Installed by replacing state-machine handler-table entry 92 (0xc011a058), the DSP-message handler 0xc00c2cc9,
 * with dmr_dsp_handler(). Stock code only acts on DSP message commands >= 0x80; the DSP patch sends class 0
 * messages with its own commands, which are dispatched here (caller IDs to ui.c, MMDVM and walk messages to
 * mmdvm.c / walk.c). Every call then continues into the original handler, so stock behaviour is unchanged.
 *
 * cmd 0x5A (DMR) payload: src[3] dst[3] (big-endian), flco, band, fid, dt, phase, timeslot (1/2, 0 unknown)
 * cmd 0x5B (YSF) payload: source callsign[10] (space padded), band, DG-ID, FICH DT
 * cmd 0x5D (NXDN) payload: src[2] dst[2] (big-endian), group, band, RAN, kind
 * cmd 0x59 (P25) payload: src[3] dst[3] (big-endian), LCF, band, NAC[2]
 * cmd 0x5F (M17) payload: src[6] dst[6] (base-40 callsigns, big-endian), band, type[2], kind
 * cmd 0x5E (POCSAG page chunk, 16 B) see src/dsp/hook.c pg_send
 * cmd 0x5C (call ended) payload: band
 */
#include <stdint.h>

#define DSP_MSG_HDR   (*(volatile uint32_t *)0xC235CB34u)   /* 0xc235cb10 + 0x24 */
#define DSP_MSG_DATA  ((volatile uint8_t *)0xC235CB38u)

typedef uint64_t (*handler_t)(uint32_t, uint32_t, uint32_t, uint32_t);
#define ORIG_HANDLER ((handler_t)0xc00c2cc9u)

/* debug record in free shared RAM (uncached on ARM), reported by the DSP over USB
 * (DSP debug build, status type 0). Build with CALLERID_DEBUG=1 to enable. */
#ifndef CALLERID_DEBUG
#define CALLERID_DEBUG 0
#endif
#define DBG ((volatile uint32_t *)0x80001F00u)
#define DBG_MAGIC 0xC1D0DB60u

void ui_dmr(const volatile uint8_t *d);
void ui_ysf(const volatile uint8_t *d);
void ui_end(void);
void ui_nxdn(const volatile uint8_t *d);
void ui_page(const volatile uint8_t *d);
void ui_m17(const volatile uint8_t *d);
void ui_p25(const volatile uint8_t *d);

void walk_msg(const volatile uint8_t *d);       /* walk.c */
void pager_dsp(const volatile uint8_t *d);      /* pager_tx.c: page TX key / done */
void pager_poll(void);
void walk_publish(void);

void mmdvm_dsp_req(const volatile uint8_t *d);
void mmdvm_tx_frame(const volatile uint8_t *d);
void mmdvm_rx_frame(const volatile uint8_t *d);
void mmdvm_rx_hdr(const volatile uint8_t *d);
void mmdvm_rx_event(uint32_t h, const volatile uint8_t *d);
void mmdvm_frame_start(const volatile uint8_t *d);
void mmdvm_frame_more(const volatile uint8_t *d);
void mmdvm_tq_req(const volatile uint8_t *d);

void arm_trail(uint32_t code, uint32_t a, uint32_t b);   /* walk.c: crash trail (debug) */
void arm_trail_beat(void);
void crash_msg(const volatile uint8_t *d);              /* walk.c: crash record -> CRASH.LOG (CRASHLOG builds) */
/* r0-r3 are passed through untouched and the 64-bit result (r0:r1) returned,
 * since the stock handler consumes an incoming r3 and returns r0:r1. */
uint64_t dmr_dsp_handler(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint32_t h = DSP_MSG_HDR;
    arm_trail_beat();
    if ((h & 0xFu) == 0 && (((h >> 8) & 0xFFu) == 0x5Au || ((h >> 8) & 0xFFu) == 0x5Cu))
        arm_trail(5, (h >> 8) & 0xFFu, (uint32_t)DSP_MSG_DATA[0] << 16 | (uint32_t)DSP_MSG_DATA[1] << 8 | DSP_MSG_DATA[2]);
    if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x61u) mmdvm_dsp_req(DSP_MSG_DATA);   /* MMDVM terminal: refill */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x62u) mmdvm_tx_frame(DSP_MSG_DATA);   /* MMDVM terminal: mic */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x60u) walk_msg(DSP_MSG_DATA);   /* walk the repeater */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x63u) mmdvm_rx_frame(DSP_MSG_DATA);   /* MMDVM hotspot: RF */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x64u) mmdvm_rx_hdr(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x65u) mmdvm_frame_start(DSP_MSG_DATA);   /* terminal: our modes */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x66u) mmdvm_frame_more(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x67u) mmdvm_tq_req(DSP_MSG_DATA);   /* terminal: host frames */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x68u) crash_msg(DSP_MSG_DATA);      /* crash record -> SD */
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x69u) pager_dsp(DSP_MSG_DATA);      /* POCSAG page TX */
    else {
        pager_poll();
        if ((h & 0xFu) == 4u) mmdvm_rx_event(h, DSP_MSG_DATA);   /* MMDVM hotspot: band A stock RX events */
        walk_publish();
    }
#if CALLERID_DEBUG
    if (DBG[0] != DBG_MAGIC) { DBG[0] = DBG_MAGIC; DBG[1] = 0; DBG[2] = 0; DBG[3] = 0; DBG[4] = 0; DBG[12] = 0; }
    DBG[1] = (DBG[1] & 0xFFFF0000u) | ((DBG[1] + 1u) & 0xFFFFu);
    {   /* hardware snapshot for locating the backlight control (GPIO OUT_DATA, Timer2/3) */
        int k;
        for (k = 0; k < 5; k++) DBG[5 + k] = *(volatile uint32_t *)(0x01E26014u + 0x28u * (uint32_t)k);
        DBG[10] = *(volatile uint32_t *)0x01F0C020u;   /* Timer2 TCR */
    }
#ifdef AF_DEBUG
    {   /* speaker-path changes between status reads (rattle hunt): GPIO OUT_DATA bit flips, audio-source mask changes,
           our AF open / close messages (ui.c). DBG[13] GPIO change events | mask changes << 16, DBG[14] OR of the
           flipped bits of bank 0-1, DBG[15] current mask | our AF messages << 16 | OR of flipped bank 2-4 bits != 0 << 31 */
        extern uint32_t af_msgs;
        static uint32_t last[5], lmask, init;
        uint32_t m = *(volatile const uint32_t *)0xC235DE7Cu, v;
        int k, ch = 0;
        if (!init) { DBG[13] = 0; DBG[14] = 0; DBG[15] = 0; }
        for (k = 0; k < 5; k++) {
            v = *(volatile uint32_t *)(0x01E26014u + 0x28u * (uint32_t)k);
            if (init && v != last[k]) { ch = 1; if (k == 0) DBG[14] |= v ^ last[k]; else DBG[15] |= 1u << 31; }
            last[k] = v;
        }
        if (ch) DBG[13] = (DBG[13] & 0xFFFF0000u) | ((DBG[13] + 1u) & 0xFFFFu);
        if (init && m != lmask) DBG[13] += 0x10000u;
        lmask = m; init = 1;
        DBG[15] = (DBG[15] & 0x80000000u) | (m & 0xFFFFu) | (af_msgs & 0x7FFFu) << 16;
    }
#endif
#endif
    /* ui.c: call line on the main screen */
    if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x5Au)
        ui_dmr(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x5Bu)
        ui_ysf(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x5Cu)
        ui_end();
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x5Du)
        ui_nxdn(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x5Eu)
        ui_page(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x5Fu)
        ui_m17(DSP_MSG_DATA);
    else if ((h & 0xFu) == 0 && ((h >> 8) & 0xFFu) == 0x59u)
        ui_p25(DSP_MSG_DATA);
    return ORIG_HANDLER(a0, a1, a2, a3);
}
