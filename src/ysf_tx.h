/*
 * Yaesu System Fusion (YSF / C4FM) transmitter for the TH-D74 DSP project:
 * V/D mode 2 ("DN") calls: header frames (CSD1 = dest + source callsign),
 * communication frames (FICH + 5 x (DCH 40 bits + VCH 104 bits) carrying five
 * 20 ms AMBE+2 frames each), terminator frames -> 4FSK -> RRC-shaped 48 kHz
 * baseband for the FM modulator. With vw set, voice FR mode ("VW"): frames of five IMBE frames with P25's FEC
 * (imbe_enc.c), the first one after the header carrying the radio ID and only two; laid out as a Yaesu radio's
 * (recorded 2026-10-28). Each IMBE block is taken from the callback just before it goes out.
 *
 * Encoding is the inverse of ysf_rx.c and follows G4KLX MMDVMHost (YSFFICH,
 * YSFPayload, YSFConvolution, Golay24128, CRC; GPL-2.0-or-later); independent
 * C rewrite. Freestanding C99 (host + C674x).
 */
#ifndef YSF_TX_H
#define YSF_TX_H
#include <stdint.h>

#define YSF_TX_FRAME_SYMS 480          /* 100 ms */

enum { YSF_TX_IDLE = 0, YSF_TX_HDR, YSF_TX_VOICE, YSF_TX_TERM, YSF_TX_DONE };

/* fills d[49] (ambe_d bit order as DSD/mbelib, one bit per char) with the next 20 ms frame */
typedef void (*ysf_tx_voice_cb)(void *ctx, char d[49]);
/* VW: fills d[88] (imbe_d order, one bit per char) with the next 20 ms IMBE frame */
typedef void (*ysf_tx_imbe_cb)(void *ctx, char d[88]);

typedef struct {
    /* configuration (set before ysf_tx_start) */
    char     src[10];        /* source callsign, space padded */
    char     dst[10];        /* destination, "**********" = all */
    char     rid[5];         /* Yaesu radio ID (5 characters; 0 = none). Yaesu radios show the caller's callsign only
                                when the radio ID (dest "*****" + ID, DCH Rem3+4) and a data record (DCH DT1) come too */
    int      dgid;           /* 0..127 */
    int      has_pos;        /* V/D mode 2: pos goes out as DT1 + DT2 (FN 6, 7; FT 7) */
    uint8_t  pos[20];        /* a Yaesu position record (src/arm/pos.c) */
    int      n_hdr, n_term;  /* header / terminator frames */
    int      vw;             /* 1 = voice FR mode (IMBE from imbe), 0 = V/D mode 2 (AMBE+2 from voice) */
    float    amp;            /* output units for symbol +3 */
    ysf_tx_voice_cb voice;
    ysf_tx_imbe_cb  imbe;
    void    *ctx;
    /* state */
    int      phase, count, fn, stop_req;     /* fn: V/D mode 2's; VW: voice frames built, up to 2 */
    int      slot;           /* VW: next voice block (0..4) of frame to fill, 5 = frame complete */
    uint8_t  frame[120];     /* current frame: sync(5) FICH(25) payload(90) */
    int      sym;            /* next symbol of frame to send, YSF_TX_FRAME_SYMS = need a new frame */
    int      live;           /* a frame is being sent */
    /* modulator */
    float    hist[9];
    int      sub;
    /* stats */
    uint32_t n_frames, n_vframes;
} ysf_tx_t;

void ysf_tx_start(ysf_tx_t *t);
void ysf_tx_stop(ysf_tx_t *t);       /* finish the current frame, then terminators, then DONE */
/* build the next frame (advances the call state); returns its kind (YSF_TX_HDR/VOICE/TERM) or YSF_TX_DONE */
int  ysf_tx_next_frame(ysf_tx_t *t, uint8_t out[120]);
void ysf_tx_render(ysf_tx_t *t, int16_t *out, int n);

#endif
