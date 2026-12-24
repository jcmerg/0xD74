#!/usr/bin/env python3
"""Analyse a DSP TX waveform dump (dmr_pkt.py *_txdump<N>.npy).

Dump layout (hook.c dump_capture): 80 blocks x 24 samples starting at TX block
TX_PRE_BLOCKS-30 (stock D-STAR -> DMR switch 30 blocks in), then 80 blocks from
TX block 1000 (DMR steady state).  48 kHz assumed: D-STAR GMSK 4800 bit/s and
DMR 4800 sym/s are both 10 samples per symbol.

  txdump_analyze.py dump.npy [more.npy ...]
"""
import sys
import numpy as np

N = 80 * 24
SWITCH = 30 * 24


def period(x):
    """symbol period (samples) from the symbol-rate spectral line of |x|^2 after a
    differentiator (3..7 kHz search, i.e. 6.9..16 samples)"""
    z = np.abs(np.diff(x)) ** 2
    z = z - z.mean()
    nf = 1 << 18
    Z = np.abs(np.fft.rfft(z * np.hanning(len(z)), nf))
    f = np.fft.rfftfreq(nf, 1 / 48000)
    m = (f > 3000) & (f < 7000)
    k = np.argmax(Z * m)
    return 48000 / f[k], Z[k] / (np.median(Z[m]) + 1e-9)


def main():
    for fn in sys.argv[1:]:
        y = np.load(fn).astype(float)
        a, b = y[:N], y[N:2 * N]
        st, dm = a[:SWITCH], a[SWITCH + 24:]
        print(f'{fn}:')
        for name, seg in (('stock D-STAR', st), ('DMR at switch', dm), ('DMR steady', b)):
            if not len(seg) or not np.any(seg):
                print(f'  {name:14s}: empty')
                continue
            p = period(seg) if name.startswith('stock') else None
            q = np.percentile(np.abs(seg), [50, 90, 99, 100])
            print(f'  {name:14s}: mean {seg.mean():8.1f}  |x| p50/p90/p99/max {q[0]:6.0f} {q[1]:6.0f} {q[2]:6.0f} {q[3]:6.0f}'
                  + (f'  symbol period ~{p[0]:.2f} samples (line {p[1]:.0f}x median)' if p else ''))
        # DMR symbol levels: sample at the symbol centre (best phase of 10)
        if np.any(b):
            best = max(range(10), key=lambda ph: np.mean(np.abs(b[ph::10])))
            c = b[best::10]
            h, e = np.histogram(c, bins=24)
            print(f'  DMR symbol-centre samples (phase {best}): ' +
                  ' '.join(f'{int((e[i] + e[i + 1]) / 2)}:{h[i]}' for i in range(len(h)) if h[i]))


if __name__ == '__main__':
    main()
