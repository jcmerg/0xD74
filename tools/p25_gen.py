#!/usr/bin/env python3
"""Synthetic P25 Phase 1 (C4FM) discriminator signal for host tests.

  p25_gen.py out.wav truth.bin [--ldus N] [--calls K] [--src ID] [--tg TG] [--nac NAC] [--snr DB]
             [--invert] [--ppm P] [--lead S] [--seed N] [--algid A] [--drop-sync K]

Each call = preamble (+3/-3, 50 ms) + HDU + N LDUs (LDU1/LDU2 alternating, 9 IMBE frames each) + TDU.
IMBE frames carry random 88-bit data vectors (mbelib imbe_d order): FEC-encoded (Golay(23,12) c0..c3,
Hamming(15,11) c4..c6), PN-whitened, interleaved with MMDVMHost's IMBE_INTERLEAVE table. LDU1 Link Control:
group call LCF 0x00 (TG, source), RS(24,12,13) + Hamming(10,6) hex words. LDU2: ES (ALGID, 0x80 clear),
RS(24,16,9). HDU: TG + ALGID, RS(36,20,17) + Golay(18,6,8). RS over GF(64) (x^6+x+1), generator roots a^1..a^n:
checked against MMDVMHost's RS634717 encode matrices (all three identical).
NID: BCH(63,16) by polynomial division (generator 0xCD930BDD3B2B). Status symbols every 36th symbol.
Written independently of src/p25_rx.c (which uses DSD's form of the interleave and
generator rows for the NID).
truth.bin: the 88-byte data vectors (one byte per bit) in transmit order, one per IMBE frame.
Output: 48 kHz int16 FM-discriminator-like signal (4FSK, RRC alpha 0.2 shaped), as ysf_gen.py.
"""
import argparse

import numpy as np
from scipy.io import wavfile

SYNC = 0x5575F5FF77FF
BCH_G = 0xCD930BDD3B2B                                   # degree 47
GOLAY_G = [0x63a, 0x31d, 0x7b4, 0x3da, 0x1ed, 0x6cc, 0x366, 0x1b3, 0x6e3, 0x54b, 0x49f, 0x475]   # mbelib
HAMMING_G = [0x7f08, 0x78e4, 0x66d2, 0x55b1]                                                   # mbelib (15,11)
IMBE_INTERLEAVE = [
    0, 7, 12, 19, 24, 31, 36, 43, 48, 55, 60, 67, 72, 79, 84, 91, 96, 103, 108, 115, 120, 127, 132, 139,
    1, 6, 13, 18, 25, 30, 37, 42, 49, 54, 61, 66, 73, 78, 85, 90, 97, 102, 109, 114, 121, 126, 133, 138,
    2, 9, 14, 21, 26, 33, 38, 45, 50, 57, 62, 69, 74, 81, 86, 93, 98, 105, 110, 117, 122, 129, 134, 141,
    3, 8, 15, 20, 27, 32, 39, 44, 51, 56, 63, 68, 75, 80, 87, 92, 99, 104, 111, 116, 123, 128, 135, 140,
    4, 11, 16, 23, 28, 35, 40, 47, 52, 59, 64, 71, 76, 83, 88, 95, 100, 107, 112, 119, 124, 131, 136, 143,
    5, 10, 17, 22, 29, 34, 41, 46, 53, 58, 65, 70, 77, 82, 89, 94, 101, 106, 113, 118, 125, 130, 137, 142]
IMBE_BASE = [112, 256, 440, 624, 808, 992, 1176, 1360, 1536]
LC_BASE = [400, 584, 768, 952, 1136, 1320]
LEN = {0x0: 396, 0x3: 72, 0x5: 864, 0xA: 864}           # symbols incl. sync, NID, status


def bits_of(v, n):
    return [(v >> (n - 1 - i)) & 1 for i in range(n)]


def nid_bits(nac, duid):
    info = (nac << 4) | duid
    r = info << 47
    for i in range(62, 46, -1):                          # remainder mod g (degree 47)
        if r >> i & 1:
            r ^= BCH_G << (i - 47)
    cw = (info << 47) | r
    return bits_of(cw, 63) + [1 if duid in (0x5, 0xA) else 0]


def parity(x):
    return bin(x).count('1') & 1


def imbe_frame(d):
    """88 data bits -> 144 transmitted bits"""
    fr = [[0] * 23 for _ in range(8)]
    k = 0
    for r in range(4):                                   # Golay(23,12): data cols 22..11
        u = 0
        for _ in range(12):
            u = u << 1 | d[k]; k += 1
        p = 0
        for i in range(12):
            if u >> (11 - i) & 1:
                p ^= GOLAY_G[i]
        blk = u << 11 | p
        for j in range(23):
            fr[r][j] = blk >> j & 1
    for r in range(4, 7):                                # Hamming(15,11): data cols 14..4
        u = 0
        for _ in range(11):
            u = u << 1 | d[k]; k += 1
        blk = u << 4
        for i, row in enumerate(HAMMING_G):
            blk |= parity(blk & row & 0x7ff0) << (3 - i)
        for j in range(15):
            fr[r][j] = blk >> j & 1
    for j in range(6, -1, -1):
        fr[7][j] = d[k]; k += 1
    u0 = 0
    for j in range(22, 10, -1):
        u0 = u0 << 1 | fr[0][j]
    pr = 16 * u0
    for r in range(1, 7):                                # PN whitening of c1..c6
        for j in range(22 if r < 4 else 14, -1, -1):
            pr = (173 * pr + 13849) % 65536
            fr[r][j] ^= pr >> 15
    logical = []
    for r, n in enumerate([23, 23, 23, 23, 15, 15, 15, 7]):
        logical += [fr[r][j] for j in range(n - 1, -1, -1)]
    sent = [0] * 144
    for i in range(144):
        sent[IMBE_INTERLEAVE[i]] = logical[i]
    return sent


GF_EXP = [0] * 63
_x = 1
for _i in range(63):
    GF_EXP[_i] = _x
    _x <<= 1
    if _x & 64:
        _x ^= 0x43
GF_LOG = {GF_EXP[i]: i for i in range(63)}


def gf_mul(a, b):
    return 0 if a == 0 or b == 0 else GF_EXP[(GF_LOG[a] + GF_LOG[b]) % 63]


def rs_encode(data, nroots):
    """systematic RS over GF(64), roots a^1..a^nroots; data[0] = highest degree"""
    g = [1]
    for i in range(1, nroots + 1):
        r = g + [0]
        for j in range(len(g)):
            r[j + 1] ^= gf_mul(g[j], GF_EXP[i])
        g = r
    rem = [0] * nroots
    for d in data:
        f = d ^ rem[0]
        rem = rem[1:] + [0]
        if f:
            for j in range(nroots):
                rem[j] ^= gf_mul(f, g[j + 1])
    return list(data) + rem


def golay24(data):                                       # Golay(23,12) 0xC75 + even parity, data in bits 23..12
    c = data << 11
    r = c
    for i in range(22, 10, -1):
        if r >> i & 1:
            r ^= 0xC75 << (i - 11)
    c |= r & 0x7FF
    return c << 1 | parity(c)


def hdu_body(tg, algid=0x80):
    """HDU after the NID: 36 x Golay(18,6) of RS(36,20,17) over MI(9) MFID ALGID KID(2) TG(2), + null bits"""
    b = [0] * 9 + [0, algid, 0, 0, tg >> 8, tg & 255]
    w = rs_encode(bytes_to_hex(b, 20), 16)
    out = []
    for x in w:
        out += bits_of(golay24(x) & 0x3FFFF, 18)
    return out + [0] * 20


def hex10(w):
    d = [(w >> (5 - i)) & 1 for i in range(6)]
    return d + [d[0] ^ d[1] ^ d[2] ^ d[5], d[0] ^ d[1] ^ d[3] ^ d[5], d[0] ^ d[2] ^ d[3] ^ d[4], d[1] ^ d[2] ^ d[3] ^ d[4]]


def put_hexwords(D, words):                              # 24 hex words -> the 6 LC/ES regions
    for h, w in enumerate(words):
        D[LC_BASE[h // 4] + 10 * (h % 4): LC_BASE[h // 4] + 10 * (h % 4) + 10] = hex10(w)


def bytes_to_hex(bs, nwords):
    v = int.from_bytes(bytes(bs), 'big')
    n = len(bs) * 8
    return [(v >> (n - 6 * (i + 1))) & 63 for i in range(nwords)]


def du_symbols(nac, duid, body, status=3):
    """D bits (data incl. sync/NID, no status) -> dibit list with status symbols (duplex hotspot: 11)"""
    D = bits_of(SYNC, 48) + nid_bits(nac, duid) + body
    nsym = LEN[duid]
    out, k = [], 0
    for s in range(nsym):
        if s % 36 == 35:
            out.append(status)
        else:
            b0 = D[k] if k < len(D) else 0
            b1 = D[k + 1] if k + 1 < len(D) else 0
            out.append(b0 << 1 | b1); k += 2
    return out


def ldu(nac, duid, vecs, lc_words, status=3):
    D = [0] * 1680                                       # D index 48.. -> body starts at D[112]
    for k, v in enumerate(vecs):
        D[IMBE_BASE[k]: IMBE_BASE[k] + 144] = imbe_frame(v)
    put_hexwords(D, lc_words)
    return du_symbols(nac, duid, D[112:], status)


def lc_words(src, tg, unit=False):
    """LDU1 LC: group voice channel user (LCF 0x00, 16-bit TG) or unit-to-unit (LCF 0x03, 24-bit target)"""
    lc = [0x03 if unit else 0x00, 0x00, 0x00, (tg >> 16) & 255 if unit else 0x00, (tg >> 8) & 255, tg & 255,
          src >> 16, (src >> 8) & 255, src & 255]
    return rs_encode(bytes_to_hex(lc, 12), 12)


def es_words(algid=0x80):
    return rs_encode(bytes_to_hex([0] * 9 + [algid, 0, 0], 16), 8)


def rrc(alpha, sps, span):                               # as ysf_gen.py
    t = np.arange(-span * sps, span * sps + 1) / sps
    h = np.zeros_like(t)
    for i, x in enumerate(t):
        if abs(x) < 1e-9:
            h[i] = 1 - alpha + 4 * alpha / np.pi
        elif abs(abs(x) - 1 / (4 * alpha)) < 1e-9:
            h[i] = alpha / np.sqrt(2) * ((1 + 2 / np.pi) * np.sin(np.pi / (4 * alpha)) + (1 - 2 / np.pi) * np.cos(np.pi / (4 * alpha)))
        else:
            h[i] = (np.sin(np.pi * x * (1 - alpha)) + 4 * alpha * x * np.cos(np.pi * x * (1 + alpha))) / (np.pi * x * (1 - (4 * alpha * x) ** 2))
    return h / np.sqrt(np.sum(h * h))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('truth')
    ap.add_argument('--ldus', type=int, default=20)
    ap.add_argument('--calls', type=int, default=2)
    ap.add_argument('--src', type=int, default=1234567)
    ap.add_argument('--tg', type=int, default=10)
    ap.add_argument('--nac', type=lambda x: int(x, 0), default=0x293)
    ap.add_argument('--algid', type=lambda x: int(x, 0), default=0x80)
    ap.add_argument('--snr', type=float, default=30.0, help='symbol SNR in dB (outer level vs noise rms)')
    ap.add_argument('--invert', action='store_true')
    ap.add_argument('--ppm', type=float, default=0.0)
    ap.add_argument('--lead', type=float, default=0.5)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--drop-sync', type=int, default=0, help='corrupt the sync of every K-th LDU (flywheel test)')
    a = ap.parse_args()
    rng = np.random.default_rng(a.seed)
    lv = {1: 3, 0: 1, 2: -1, 3: -3}
    syms, truth, nldu = [], bytearray(), 0
    for c in range(a.calls):
        syms += [0] * int(a.lead * 4800)
        syms += [lv[1], lv[3]] * 120                     # preamble +3 -3 (50 ms)
        du = du_symbols(a.nac, 0x0, hdu_body(a.tg, a.algid))
        dus = [du]
        for n in range(a.ldus):
            vecs = [list(rng.integers(0, 2, 88)) for _ in range(9)]
            for v in vecs:
                truth += bytes(v)
            duid = 0x5 if n % 2 == 0 else 0xA
            words = lc_words(a.src, a.tg) if duid == 0x5 else es_words(a.algid)
            d = ldu(a.nac, duid, vecs, words)
            nldu += 1
            if a.drop_sync and nldu % a.drop_sync == 0:
                d = list(rng.integers(0, 4, 24)) + d[24:]   # replace the sync with random symbols (NID intact)
            dus.append(d)
        dus.append(du_symbols(a.nac, 0x3, [0] * 100))    # TDU
        for d in dus:
            syms += [lv[x] for x in d]
    syms += [0] * int(a.lead * 4800)
    sps = 10
    x = np.zeros(len(syms) * sps)
    x[::sps] = syms
    y = np.convolve(x, rrc(0.2, sps, 8), mode='same')
    act = np.abs(y) > 1e-6
    y *= (1200.0 * np.sqrt(5) / 3) / np.std(y[act])
    if a.ppm:
        n = len(y)
        t = np.arange(int(n / (1 + a.ppm * 1e-6))) * (1 + a.ppm * 1e-6)
        y = np.interp(t, np.arange(n), y)
    y += rng.normal(0, 1200.0 / (10 ** (a.snr / 20)), len(y))
    y += -2800.0
    if a.invert:
        y = -y
    wavfile.write(a.out, 48000, np.clip(y, -32768, 32767).astype(np.int16))
    open(a.truth, 'wb').write(truth)
    print(f'{a.out}: {a.calls} calls x {a.ldus} LDUs, {len(truth) // 88} IMBE frames, {len(y) / 48000:.1f} s')


if __name__ == '__main__':
    main()
