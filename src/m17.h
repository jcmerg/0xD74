/*
 * M17 (https://spec.m17project.org) frame-layer coding shared by m17_rx.c / m17_tx.c:
 * CRC-16 (poly 0x5935), Golay(24,12) for the LICH, base-40 callsigns, the type-3 -> type-4
 * interleaver (45x + 92x^2 mod 368), randomizer and puncture patterns P1 (LSF) / P2 (stream).
 * Constants and coding as M17 spec / libm17 (GPL-2.0-or-later); independent implementation.
 *
 * Bit conventions here: arrays of bits one per byte, frames MSB first.
 * Freestanding C99 (host + C674x).
 */
#ifndef M17_H
#define M17_H
#include <stdint.h>

#define M17_SYMS       192        /* symbols per 40 ms frame */
#define M17_SYNC_SYMS  8
#define M17_PLD_SYMS   184
#define M17_PLD_BITS   368

#define M17_SYNC_LSF   0x55F7u
#define M17_SYNC_STR   0xFF5Du    /* = LSF with every symbol negated */
#define M17_SYNC_EOT   0x555Du

#define M17_TYPE_VOICE_3200 0x0005u   /* stream, voice (Codec2 3200), no encryption, CAN 0 */
#define M17_TYPE_GNSS       0x0020u   /* META holds a GNSS record (bits 5-6 = 1) */
#define M17_TYPE_ECD        0x0040u   /* META holds extended callsign data (bits 5-6 = 2) */
#define M17_TYPE_META_MASK  0x0078u   /* META type and encryption (bits 3-4; with one, bits 5-6 mean its key length) */

typedef struct {                  /* link setup data, as on air (big-endian fields) */
    uint8_t dst[6], src[6], type[2], meta[14], crc[2];
} m17_lsf_t;

uint16_t m17_crc(const uint8_t *p, int n);
void     m17_lsf_set_crc(m17_lsf_t *l);
int      m17_lsf_crc_ok(const m17_lsf_t *l);

uint32_t m17_golay24_encode(uint16_t data12);                    /* data << 12 | check */
int      m17_golay24_decode(uint32_t cw, uint16_t *data12);      /* corrected errors, -1 if > 3 */

/* LICH: 5 bytes of LSF (chunk cnt 0..5) + counter -> 96 bits; decode returns cnt or -1 */
void     m17_lich_chunk(const m17_lsf_t *l, int cnt, uint8_t out6[6]);
void     m17_lich_encode(const uint8_t in6[6], uint8_t bits96[96]);
int      m17_lich_decode(const uint8_t bits96[96], uint8_t out6[6], int *errs);

/* callsigns: base-40, 6 bytes big-endian; out >= 10 chars ("@ALL" for broadcast, "" if reserved) */
void     m17_call_decode(const uint8_t in6[6], char *out);
int      m17_call_encode(const char *in, uint8_t out6[6]);       /* 0 ok, -1 invalid */
/* who talks (6 bytes, base-40): a hotspot or repeater puts its own callsign into src and the caller's into META */
int      m17_has_ecd(const m17_lsf_t *l);
const uint8_t *m17_caller(const m17_lsf_t *l);

static inline int m17_intrl(int i) { return (int)((45u * (unsigned)i + 92u * (unsigned)i * (unsigned)i) % 368u); }
int      m17_rand_bit(int i);                                     /* randomizer bit for type-4 bit i */
int      m17_p1(int i);                                           /* 1 = keep coded bit i (LSF) */
static inline int m17_p2(int i) { return i % 12 != 11; }

/* 4FSK: dibit (b1 b0) -> symbol: 00 +1, 01 +3, 10 -1, 11 -3 */
static inline int m17_sym(int dibit) { return dibit == 1 ? 3 : dibit == 0 ? 1 : dibit == 2 ? -1 : -3; }

#endif
