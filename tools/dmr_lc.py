#!/usr/bin/env python3
"""DMR full Link Control (caller ID / talkgroup) decoder prototype.

  dmr_lc.py capture.wav [--invert]

Finds BS data-sync bursts in a 48 kHz discriminator recording, slices the
burst, decodes the slot type (CC / data type), and for Voice LC Header (1) and
Terminator with LC (2) runs BPTC(196,96) de-interleave + data extraction,
removes the CRC mask and verifies the Reed-Solomon (12,9) check bytes
(GF(256), poly 0x11D, roots alpha^1..alpha^3). Prints FLCO, destination and
source IDs. Reference for porting to dmr_rx.c.
"""
import sys

import numpy as np
from scipy.io import wavfile
from scipy.signal import fftconvolve

sys.path.insert(0, __file__.rsplit('/', 1)[0])
import dmr_probe as P  # noqa: E402

DT_NAMES = {0: 'PI header', 1: 'Voice LC header', 2: 'Terminator with LC', 3: 'CSBK', 4: 'MBC header',
            5: 'MBC cont', 6: 'Data header', 7: 'Rate 1/2 data', 8: 'Rate 3/4 data', 9: 'Idle', 10: 'Rate 1 data'}
MASK = {1: (0x96, 0x96, 0x96), 2: (0x99, 0x99, 0x99)}

# GF(256), primitive polynomial x^8+x^4+x^3+x^2+1
EXP = [0] * 512
LOG = [0] * 256
x = 1
for i in range(255):
    EXP[i] = x
    LOG[x] = i
    x <<= 1
    if x & 0x100:
        x ^= 0x11D
for i in range(255, 512):
    EXP[i] = EXP[i - 255]


def gmul(a, b):
    return 0 if a == 0 or b == 0 else EXP[LOG[a] + LOG[b]]


def rs_syndromes(cw):
    """cw[0] = highest-degree coefficient. Returns S1..S3 (all 0 = valid)."""
    out = []
    for j in (1, 2, 3):
        s = 0
        for c in cw:
            s = gmul(s, EXP[j]) ^ c
        out.append(s)
    return out


def bits_from_dibits(dib):
    b = []
    for d in dib:
        b += [(d >> 1) & 1, d & 1]
    return b


def bptc196_extract(raw196):
    de = [raw196[(a * 181) % 196] for a in range(196)]
    out = []
    for lo, hi in ((4, 11), (16, 26), (31, 41), (46, 56), (61, 71), (76, 86), (91, 101), (106, 116), (121, 131)):
        out += de[lo:hi + 1]
    return out  # 96 bits


def golay2087_data(bits20):
    """slot type: first 8 bits are data (CC 4 + DT 4); parity not checked here."""
    v = 0
    for b in bits20[:8]:
        v = (v << 1) | b
    return v >> 4, v & 15


def main():
    fs, x = wavfile.read(sys.argv[1])
    x = x.astype(float)
    if x.ndim > 1:
        x = x[:, 0]
    if '--invert' in sys.argv:
        x = -x
    sps = 10
    k = int(0.05 * fs)
    x = x - np.convolve(x, np.ones(k) / k, mode='same')
    y = fftconvolve(x, P.rrc(sps), mode='same')
    s_voice = P.sync_symbols(P.SYNCS['BS voice'])
    ref = np.zeros(24 * sps)
    ref[::sps] = s_voice
    ref = fftconvolve(ref, P.rrc(sps), mode='same')
    ref -= ref.mean()
    ref /= np.linalg.norm(ref)
    num = fftconvolve(y, ref[::-1], mode='valid')
    en = np.sqrt(np.maximum(fftconvolve(y ** 2, np.ones(len(ref)), mode='valid'), 0)) + 1e-9
    c = num / en
    data_sync = -s_voice
    found = 0
    last = -10 ** 9
    for i in np.flatnonzero(-c > 0.9):
        if i - last < 200:
            continue
        seg = -c[i:i + 12]
        i = i + int(np.argmax(seg))
        last = i
        s0 = i                                   # first sync symbol sample
        sync_t = s0 + np.arange(24) * sps
        if sync_t[-1] + 55 * sps >= len(y) or s0 - 55 * sps < 0:
            continue
        A = np.vstack([data_sync, np.ones(24)]).T
        (g, b), *_ = np.linalg.lstsq(A, y[sync_t], rcond=None)
        if g <= 0:
            continue
        t_p1 = s0 - (54 - np.arange(54)) * sps
        t_p2 = sync_t[-1] + (1 + np.arange(54)) * sps
        v = (y[np.concatenate([t_p1, t_p2])] - b) / g
        sym = np.where(v >= 2, 3, np.where(v >= 0, 1, np.where(v >= -2, -1, -3)))
        dib = [{3: 1, 1: 0, -1: 2, -3: 3}[int(s)] for s in sym]
        bits = bits_from_dibits(dib)            # 216 bits: info98 + slot10 | slot10 + info98
        slot = bits[98:108] + bits[108:118]
        cc, dt = golay2087_data(slot)
        if dt not in (1, 2):
            continue
        raw = bits[0:98] + bits[118:216]
        d96 = bptc196_extract(raw)
        by = [int(''.join(map(str, d96[k * 8:k * 8 + 8])), 2) for k in range(12)]
        m = MASK[dt]
        cw = by[:9] + [by[9] ^ m[0], by[10] ^ m[1], by[11] ^ m[2]]
        syn = rs_syndromes(cw)
        flco = by[0] & 0x3F
        dst = (by[3] << 16) | (by[4] << 8) | by[5]
        src = (by[6] << 16) | (by[7] << 8) | by[8]
        ok = syn == [0, 0, 0]
        found += 1
        print(f'{i / fs:8.3f}s CC {cc:2d} {DT_NAMES.get(dt, dt):20s} RS {"OK " if ok else "bad"} '
              f'FLCO {flco} ({"group" if flco == 0 else "private" if flco == 3 else "?"}) '
              f'FID {by[1]} SO {by[2]:#04x}  dst {dst}  src {src}')
    print(f'{found} LC bursts')


if __name__ == '__main__':
    main()
