#!/usr/bin/env python3
"""Synthetic YSF (System Fusion V/D mode 2) discriminator signal for host tests.

  ysf_gen.py params.bin out.wav [--src N0CALL] [--dst ALL] [--dgid 0] [--snr DB]
             [--frames N] [--invert] [--ppm P] [--lead S] [--calls K]

params.bin: 49-byte records of AMBE+2 parameter bits (src/test/ambe_params).
Each call = header frame + N communication frames (5 voice frames each,
FN 0..6 cycling, FT 6) + terminator. Encoding follows G4KLX MMDVMHost
(YSFFICH.cpp / YSFPayload.cpp / YSFConvolution.cpp / Golay24128.cpp):
written from those references, independently of src/ysf_rx.c.
Output: 48 kHz int16 FM-discriminator-like signal (4FSK, RRC alpha 0.2 shaped).
"""
import argparse

import numpy as np
from scipy.io import wavfile

SYNC = bytes([0xD4, 0x71, 0xC9, 0x63, 0x4D])
WHITE = bytes([0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
               0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8])


def rd(b, i):
    return (b[i >> 3] >> (7 - (i & 7))) & 1


def wr(b, i, v):
    if v:
        b[i >> 3] |= 0x80 >> (i & 7)
    else:
        b[i >> 3] &= ~(0x80 >> (i & 7)) & 0xFF


def golay24(d):
    r = d << 11
    for i in range(22, 10, -1):
        if r >> i & 1:
            r ^= 0xC75 << (i - 11)
    c23 = (d << 11) | r
    return (c23 << 1) | (bin(c23).count('1') & 1)


def crc_add(b, n):
    """MMDVM addCCITT162 over b[0:n-2] -> b[n-2], b[n-1]"""
    c = 0
    for x in b[:n - 2]:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    c = ~c & 0xFFFF
    b[n - 2] = c >> 8
    b[n - 1] = c & 0xFF


def conv(inb, nbits):
    out = bytearray((2 * nbits + 7) // 8)
    d1 = d2 = d3 = d4 = 0
    k = 0
    for i in range(nbits):
        d = rd(inb, i)
        g1 = (d + d3 + d4) & 1
        g2 = (d + d1 + d2 + d4) & 1
        d4, d3, d2, d1 = d3, d2, d1, d
        wr(out, k, g1); k += 1
        wr(out, k, g2); k += 1
    return out


def interleave_pairs(convolved, cols, pairs, dst, base_bit):
    """inverse of the de-interleave: pair i -> bits 2*(i//cols) + 40*(i%cols)"""
    j = 0
    for i in range(pairs):
        n = 2 * (i // cols) + 40 * (i % cols)
        wr(dst, base_bit + n, rd(convolved, j)); j += 1
        wr(dst, base_bit + n + 1, rd(convolved, j)); j += 1


def fich_bytes(fi, cm, bn, bt, fn, ft, dt, mr, dgid):
    f = bytearray(6)
    f[0] = (fi << 6) | (cm << 2) | bn
    f[1] = (bt << 6) | (fn << 3) | ft
    f[2] = (mr << 3) | dt
    f[3] = dgid & 0x7F
    crc_add(f, 6)
    b = [((f[0] << 4) & 0xFF0) | (f[1] >> 4), ((f[1] << 8) & 0xF00) | f[2],
         ((f[3] << 4) & 0xFF0) | (f[4] >> 4), ((f[4] << 8) & 0xF00) | f[5]]
    c = bytearray(13)
    for i, v in enumerate(b):
        cw = golay24(v)
        c[3 * i:3 * i + 3] = bytes([cw >> 16, (cw >> 8) & 0xFF, cw & 0xFF])
    return conv(c, 100)


def put_fich(frame, **kw):
    interleave_pairs(fich_bytes(**kw), 5, 100, frame, 5 * 8)


def put_dch_header(frame, dst, src):
    out = bytearray(23)
    out[0:20] = bytes(a ^ w for a, w in zip((dst + src).encode('latin1'), WHITE))
    crc_add(out, 22)
    cv = conv(out, 180)
    dch = bytearray(45)
    interleave_pairs(cv, 9, 180, dch, 0)
    for i in range(5):
        frame[30 + 18 * i:30 + 18 * i + 9] = dch[9 * i:9 * i + 9]
        frame[30 + 18 * i + 9:30 + 18 * i + 18] = dch[9 * i:9 * i + 9]   # CSD2 slot: reuse (not decoded)


def put_dch_vd2(frame, text10):
    out = bytearray(13)
    out[0:10] = bytes(a ^ w for a, w in zip(text10.encode('latin1'), WHITE))
    crc_add(out, 12)
    cv = conv(out, 100)
    dch = bytearray(25)
    interleave_pairs(cv, 5, 100, dch, 0)
    for i in range(5):
        frame[30 + 18 * i:30 + 18 * i + 5] = dch[5 * i:5 * i + 5]


def put_vch(frame, j, d49):
    vch = bytearray(13)
    for i in range(27):
        for k in range(3):
            wr(vch, 3 * i + k, d49[i])
    for i in range(22):
        wr(vch, 81 + i, d49[27 + i])
    for i in range(13):
        vch[i] ^= WHITE[i]
    off = 30 * 8 + j * 144 + 40
    for i in range(104):
        n = 4 * (i % 26) + i // 26
        wr(frame, off + n, rd(vch, i))


def new_frame():
    f = bytearray(120)
    f[0:5] = SYNC
    return f


def pad10(s):
    return (s + ' ' * 10)[:10]


def build_call(params, pi, nframes, src, dst, dgid):
    frames = []
    h = new_frame()
    put_fich(h, fi=0, cm=0, bn=0, bt=0, fn=0, ft=6, dt=2, mr=1, dgid=dgid)
    put_dch_header(h, pad10(dst), pad10(src))
    frames.append(h)
    for n in range(nframes):
        f = new_frame()
        fn = n % 7
        put_fich(f, fi=1, cm=0, bn=0, bt=0, fn=fn, ft=6, dt=2, mr=1, dgid=dgid)
        txt = {0: pad10(dst), 1: pad10(src)}.get(fn, ' ' * 10)
        put_dch_vd2(f, txt)
        for j in range(5):
            put_vch(f, j, params[pi % len(params)])
            pi += 1
        frames.append(f)
    t = new_frame()
    put_fich(t, fi=2, cm=0, bn=0, bt=0, fn=0, ft=6, dt=2, mr=1, dgid=dgid)
    put_dch_header(t, pad10(dst), pad10(src))
    frames.append(t)
    return frames, pi


def rrc(alpha, sps, span):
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
    ap.add_argument('params')
    ap.add_argument('out')
    ap.add_argument('--src', default='N0CALL')
    ap.add_argument('--dst', default='ALL')
    ap.add_argument('--dgid', type=int, default=0)
    ap.add_argument('--frames', type=int, default=40)
    ap.add_argument('--calls', type=int, default=2)
    ap.add_argument('--snr', type=float, default=30.0, help='symbol SNR in dB (outer level vs noise rms)')
    ap.add_argument('--invert', action='store_true')
    ap.add_argument('--ppm', type=float, default=0.0)
    ap.add_argument('--lead', type=float, default=0.5)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    raw = open(a.params, 'rb').read()
    params = [raw[i:i + 49] for i in range(0, len(raw) - 48, 49)]
    rng = np.random.default_rng(a.seed)
    sps = 10
    lv = {1: 3, 0: 1, 2: -1, 3: -3}
    syms = []
    pi = 0
    for c in range(a.calls):
        syms += [0] * int(a.lead * 4800)
        frames, pi = build_call(params, pi, a.frames, a.src if c % 2 == 0 else a.src + '/P', a.dst, a.dgid)
        for f in frames:
            for i in range(480):
                syms.append(lv[(f[i >> 2] >> (6 - 2 * (i & 3))) & 3])
    syms += [0] * int(a.lead * 4800)
    x = np.zeros(len(syms) * sps)
    x[::sps] = syms
    y = np.convolve(x, rrc(0.2, sps, 8), mode='same')
    # outer symbol level ~ +-1200 counts (4-level rms = sqrt(5)/3 of that), as on the radio
    act = np.abs(y) > 1e-6
    y *= (1200.0 * np.sqrt(5) / 3) / np.std(y[act])
    if a.ppm:
        n = len(y)
        t = np.arange(int(n / (1 + a.ppm * 1e-6))) * (1 + a.ppm * 1e-6)
        y = np.interp(t, np.arange(n), y)
    sig_rms = 1200.0
    y += rng.normal(0, sig_rms / (10 ** (a.snr / 20)), len(y))
    y += -2800.0
    if a.invert:
        y = -y
    wavfile.write(a.out, 48000, np.clip(y, -32768, 32767).astype(np.int16))
    print(f'{a.out}: {a.calls} calls x ({a.frames} voice frames + header + terminator), '
          f'{len(y) / 48000:.1f} s, {pi} AMBE frames used')


if __name__ == '__main__':
    main()
