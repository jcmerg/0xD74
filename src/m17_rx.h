/*
 * M17 voice receiver for the TH-D74 DSP project.
 *
 * Runs on the DMR receiver's 4800 sym/s front end (dmr_rx.h; its RRC is alpha 0.2, M17 uses 0.5 -> a
 * little ISI, fine for strong signals). The LSF sync word is registered as an extra correlator pattern;
 * the stream sync is its exact negative, so the correlator (sign-blind) finds both and the frame type is
 * resolved from the band's polarity once known, else from the 40 ms +3/-3 preamble that precedes an LSF
 * (stream frames are then validated by their Golay-coded LICH). Each 40 ms frame is collected as it
 * arrives and decoded in two stages: soft bits / derandomize / deinterleave (+ LICH), then Viterbi.
 * Output: Codec2 3200 frames (8 bytes / 20 ms) and caller information (base-40 callsigns).
 * Freestanding C99 (host + C674x).
 */
#ifndef M17_RX_H
#define M17_RX_H
#include <stdint.h>
#include "dmr_rx.h"
#include "k5.h"
#include "m17.h"

typedef void (*m17_voice_cb)(void *ctx, const uint8_t c2[8]);
/* kind 0 = LSF (start), 1 = LSF rebuilt from the LICH (late entry), 2 = end of stream; src/dst NUL-terminated */
typedef void (*m17_call_cb)(void *ctx, int kind, const char *src, const char *dst, uint16_t type);

typedef struct {
    dmr_rx_t *fe;
    /* frame being collected */
    int      active;
    uint32_t ts;                 /* sample time of the last sync symbol */
    float    g, c, start_c2;
    int      nsym;
    float    sv[M17_PLD_SYMS];
    int      ready, on_grid;
    uint32_t ready_ts;
    float    pre;                /* preamble match of the 8 symbols before the sync (1 = perfect) */
    /* decode */
    int      stage, kind;        /* kind: 0 LSF, 1 stream */
    float    fg, fc, fpre;       /* the decoded frame's gain / offset / preamble score and grid flag, snapshotted at */
    int      fgrid;              /* completion: decode spans several blocks and the next sync overwrites g/c/pre */
    uint8_t  t3[M17_PLD_BITS];   /* deinterleaved soft bits 0..K5_Q */
    uint8_t  cs[2 * 244];        /* depunctured code bits for the Viterbi */
    k5_dec_t vit;                /* Viterbi run in pieces (stage 2), M17_VIT_CHUNK steps per DSP block */
    int      lich_cnt;
    /* state */
    int      pol;                /* band polarity: +1 / -1, 0 unknown */
    uint32_t expect;
    int      fly_ok, fly_run, in_call;
    m17_lsf_t lsf;
    uint8_t  lich_buf[30];
    int      lich_mask;
    char     src[12], dst[12];
    uint16_t fn;
    uint32_t last_ok_t;
    /* stats */
    uint32_t n_sync, n_fly, n_lsf_ok, n_lsf_bad, n_str, n_lich_ok, n_lich_bad, n_vframes, n_late, n_end, n_drop;
    uint32_t dec_cyc_max, stage_cyc_max[4];
    uint32_t (*tsc)(void);
    m17_voice_cb voice_cb;
    m17_call_cb  call_cb;
    void    *ctx;
} m17_rx_t;

int  m17_rx_init(m17_rx_t *m, dmr_rx_t *fe, m17_voice_cb vcb, m17_call_cb ccb, void *ctx);
void m17_rx_block(m17_rx_t *m);          /* after each dmr_rx_process(fe, ...) */
int  m17_rx_service(m17_rx_t *m);        /* one decode stage; 1 if it did work */
void m17_rx_restart(m17_rx_t *m);

#endif
