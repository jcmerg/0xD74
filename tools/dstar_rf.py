#!/usr/bin/env python3
"""D-STAR key-up analysis of a HackRF capture (int8 IQ): for each transmission, when the carrier came up, how long
the preamble ran, where the header's frame sync is, whether the RF header passes its CRC (what a hotspot needs to
start a call without "late entry"), and when the first voice data sync arrives.

  dstar_rf.py capture.iq [--offset 200000] [--fs 2000000] [--show-calls]
  dstar_rf.py --selftest

The header chain (scrambler x^7+x^4+1, 24-column interleaver, K=3 rate 1/2 convolutional code, CRC-CCITT) is
generated here from the D-STAR specification; it matches the tables of MMDVM_HS DStarRX.cpp. Callsigns are
masked unless --show-calls is given.
"""
import argparse
import re
import numpy as np

BIT_RATE, FA = 4800, 48000
SPB = FA // BIT_RATE                      # 10 samples per bit
FRAME_SYNC = [int(c) for c in '111011001010000']       # header frame sync, on-air order
DATA_SYNC = [int(c) for c in '101010101011010001101000']  # voice data sync (0x55 0x2D 0x16, on-air order)


def scramble_bits(n):
    st, out = [1] * 7, []
    for _ in range(n):
        b = st[3] ^ st[6]
        out.append(b)
        st = [b] + st[:6]
    return np.array(out, np.uint8)


def interleave_pos(i):                    # received bit i -> position in the coded stream
    if i < 336:
        return (i % 28) * 24 + i // 28
    j = i - 336
    return (j % 27) * 24 + 12 + j // 27


def crc_ccitt(data):
    c = 0xFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return c ^ 0xFFFF


def conv_encode(bits):
    s1 = s2 = 0
    out = []
    for b in bits:
        out += [b ^ s1 ^ s2, b ^ s2]      # G1 = 1+D+D^2, G2 = 1+D^2
        s2, s1 = s1, b
    return out


def viterbi(coded):
    """Hard-decision Viterbi for conv_encode; returns the input bits."""
    n = len(coded) // 2
    INF = 1 << 30
    metric = [0, INF, INF, INF]           # state = (s1, s2) as s1*2 + s2
    hist = []
    for t in range(n):
        a, b = coded[2 * t], coded[2 * t + 1]
        new = [INF] * 4
        prev = [0] * 4
        for st in range(4):
            if metric[st] >= INF:
                continue
            s1, s2 = st >> 1, st & 1
            for u in (0, 1):
                o1, o2 = u ^ s1 ^ s2, u ^ s2
                m = metric[st] + (o1 != a) + (o2 != b)
                ns = u * 2 + s1
                if m < new[ns]:
                    new[ns], prev[ns] = m, st
        hist.append(prev)
        metric = new
    st = min(range(4), key=lambda s: metric[s])
    out = []
    for t in range(n - 1, -1, -1):
        out.append(st >> 1)
        st = hist[t][st]
    return out[::-1], min(metric)


def header_encode(hdr41):
    bits = [(hdr41[i // 8] >> (i % 8)) & 1 for i in range(328)] + [0, 0]
    coded = conv_encode(bits)                          # 660 bits
    tx = [0] * 660
    for i in range(660):
        tx[i] = coded[interleave_pos(i)]
    return list(np.array(tx, np.uint8) ^ scramble_bits(660))


def header_decode(rx660):
    d = np.array(rx660, np.uint8) ^ scramble_bits(660)
    coded = [0] * 660
    for i in range(660):
        coded[interleave_pos(i)] = int(d[i])
    bits, errs = viterbi(coded)
    hdr = bytes(sum(bits[i * 8 + k] << k for k in range(8)) for i in range(41))
    ok = crc_ccitt(hdr[:39]) == hdr[39] | hdr[40] << 8
    return hdr, ok, errs


def make_header(my='N0CALL', ur='CQCQCQ', r1='DIRECT', r2='DIRECT', sfx='D74A', flags=(0, 0, 0)):
    h = bytes(flags) + r2.ljust(8).encode() + r1.ljust(8).encode() + ur.ljust(8).encode() + my.ljust(8).encode() \
        + sfx.ljust(4).encode()
    c = crc_ccitt(h)
    return h + bytes([c & 0xFF, c >> 8])


def fm_48k(path, fs, offset):
    from scipy.signal import resample_poly
    raw = np.memmap(path, np.int8, 'r')
    ns = len(raw) // 2
    out, pw = [], []
    ch = int(fs)
    for c0 in range(0, ns, ch):
        seg = raw[2 * c0:2 * min(ns, c0 + ch)].astype(np.float32)
        z = seg[0::2] + 1j * seg[1::2]
        n = np.arange(c0, c0 + len(z))
        z = z * np.exp(-2j * np.pi * offset * n / fs)
        z = resample_poly(z, 3, 125)                   # 2 Msps -> 48 kHz (anti-alias filter ~19 kHz)
        out.append(z)
    z = np.concatenate(out)
    f = np.angle(z[1:] * np.conj(z[:-1])) * FA / (2 * np.pi)   # Hz
    p = np.abs(z[1:]) ** 2
    return f, p


def segments(p, min_len=0.2):
    k = int(0.01 * FA)
    e = np.convolve(p, np.ones(k) / k, 'same')
    floor = np.percentile(e, 20)
    on = e > max(floor * 30, np.percentile(e, 99) / 30)
    segs, i, n = [], 0, len(on)
    while i < n:
        if on[i]:
            j = i
            while j < n and on[j]:
                j += 1
            if (j - i) / FA >= min_len:
                segs.append((i, j))
            i = j
        else:
            i += 1
    return segs


def find(bits, pat, start=0, maxerr=0):
    pat = np.array(pat, np.uint8)
    L = len(pat)
    for i in range(start, len(bits) - L):
        if np.count_nonzero(bits[i:i + L] ^ pat) <= maxerr:
            return i
    return -1


def mask(s):
    return re.sub(r'\b[A-Z]{1,2}[0-9][A-Z]{1,4}\b', '<CALL>', s)


def analyse(f, seg, show):
    a, b = seg
    x = f[a:b] - np.median(f[a:b])                     # remove the carrier offset
    best = None
    for ph in range(SPB):
        for inv in (0, 1):
            bits = ((x[ph::SPB] > 0).astype(np.uint8)) ^ inv
            fs_i = find(bits, FRAME_SYNC, 0, 1)
            if fs_i < 0:
                continue
            if fs_i + 15 + 660 > len(bits):
                continue
            hdr, ok, errs = header_decode(bits[fs_i + 15:fs_i + 15 + 660])
            ds = find(bits, DATA_SYNC, fs_i + 15 + 660, 2)
            cand = (ok, -errs, ph, inv, fs_i, hdr, ds)
            if best is None or cand[:2] > best[:2]:
                best = cand
    t0 = a / FA
    if best is None:
        # no header at all: where is the first voice sync?
        ds_t = None
        for ph in range(SPB):
            for inv in (0, 1):
                bits = ((x[ph::SPB] > 0).astype(np.uint8)) ^ inv
                ds = find(bits, DATA_SYNC, 0, 1)
                if ds >= 0 and (ds_t is None or ds < ds_t):
                    ds_t = ds
        print(f'{t0:7.2f} s  {(b - a) / FA:5.2f} s on air: NO header frame sync found'
              + (f'; first voice sync {ds_t / BIT_RATE:.3f} s after carrier' if ds_t is not None else ''))
        return
    ok, nerr, ph, inv, fs_i, hdr, ds = best
    pre = fs_i / BIT_RATE
    txt = hdr[3:39].decode('latin-1')
    fields = f'flags {hdr[0]:02x} {hdr[1]:02x} {hdr[2]:02x}  RPT2 "{txt[0:8]}" RPT1 "{txt[8:16]}" UR "{txt[16:24]}" ' \
             f'MY "{txt[24:32]}/{txt[32:36]}"'
    print(f'{t0:7.2f} s  {(b - a) / FA:5.2f} s on air: frame sync {pre * 1000:5.0f} ms after carrier, header '
          f'{"CRC OK " if ok else "CRC BAD"} ({-nerr} bit errors corrected)'
          + (f', first voice sync +{(ds - fs_i) / BIT_RATE * 1000:.0f} ms' if ds >= 0 else ''))
    print('           ' + (fields if show else mask(fields)))


def selftest():
    rng = np.random.default_rng(1)
    h = make_header()
    tx = header_encode(h)
    hdr, ok, errs = header_decode(tx)
    assert ok and hdr == h, 'clean decode'
    bad = list(tx)
    for i in rng.choice(660, 12, replace=False):
        bad[i] ^= 1
    hdr, ok, errs = header_decode(bad)
    print(f'selftest: clean OK; 12 random bit errors -> CRC {"OK" if ok else "BAD"}, {errs} corrected')
    assert ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('iq', nargs='?')
    ap.add_argument('--offset', type=float, default=200_000)
    ap.add_argument('--fs', type=float, default=2_000_000)
    ap.add_argument('--show-calls', action='store_true')
    ap.add_argument('--selftest', action='store_true')
    a = ap.parse_args()
    if a.selftest or not a.iq:
        return selftest()
    f, p = fm_48k(a.iq, a.fs, a.offset)
    segs = segments(p)
    print(f'{len(f) / FA:.1f} s captured, {len(segs)} transmission(s)')
    for s in segs:
        analyse(f, s, a.show_calls)


if __name__ == '__main__':
    main()
