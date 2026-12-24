#!/usr/bin/env python3
"""FM-demodulate a HackRF capture (hackrf_transfer -r, int8 IQ) around one channel and analyse the
TH-D74 TX: carrier frequency over time, D-STAR vs DMR segments, 4FSK symbol levels and baseline.

  sdr_fm.py capture.iq --fs 2000000 --fc 433700000 --f 433725000 [--plot out.png]

The HackRF reference is only good to ~10-20 ppm, so absolute frequencies carry an unknown common
offset; differences (between segments, levels, over time) are what matter. Writes <capture>_fm.npy
(instantaneous frequency in Hz at 48 kHz).
"""
import sys, argparse, numpy as np
from scipy.signal import firwin, lfilter, resample_poly


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('iq'); ap.add_argument('--fs', type=float, default=2e6)
    ap.add_argument('--fc', type=float, required=True); ap.add_argument('--f', type=float, required=True)
    ap.add_argument('--bw', type=float, default=12500); ap.add_argument('--plot')
    a = ap.parse_args()
    raw = np.memmap(a.iq, np.int8, 'r')
    ns = len(raw) // 2
    print(f'{ns / a.fs:.1f} s, int8 peak {np.abs(raw[:min(len(raw), 40000000)]).max():.0f} (127 = clipping)')
    from fractions import Fraction
    fr = Fraction(48000, int(a.fs)).limit_denominator(10000)
    up, down = fr.numerator, fr.denominator
    # chunked: mix to baseband, polyphase resample to 48 kHz (1 s chunks; tiny edge glitches)
    ch = int(a.fs)
    outs = []
    for c0 in range(0, ns, ch):
        seg = raw[2 * c0:2 * min(ns, c0 + ch)].astype(np.float32)
        x = (seg[0::2] + 1j * seg[1::2]) / 128.0
        n = np.arange(c0, c0 + len(x))
        x = x * np.exp(-2j * np.pi * ((a.f - a.fc) / a.fs * n % 1.0))
        outs.append(resample_poly(x, up, down, window=('kaiser', 8.0)).astype(np.complex64))
    y = np.concatenate(outs)
    fs = 48000.0
    h = firwin(129, a.bw / 2 + 2000, fs=fs)
    y = lfilter(h, 1, y)[64:]
    p = np.abs(y) ** 2
    fm = np.angle(y[1:] * np.conj(y[:-1])) * fs / (2 * np.pi)
    np.save(a.iq.rsplit('.', 1)[0] + '_fm.npy', fm.astype(np.float32))
    # carrier present: power vs noise floor (20 ms blocks)
    B = 960
    nb = len(fm) // B
    pb = p[:nb * B].reshape(nb, B).mean(1)
    floor = np.percentile(pb, 10)
    on = pb > floor * 30
    print(f'noise floor {10 * np.log10(floor + 1e-12):.1f} dBFS, peak {10 * np.log10(pb.max() + 1e-12):.1f} dBFS')
    segs, i = [], 0
    while i < nb:
        if on[i]:
            j = i
            while j < nb and on[j]: j += 1
            if j - i >= 5: segs.append((i * B, j * B))
            i = j
        else:
            i += 1
    for s0, s1 in segs:
        f = fm[s0:s1]
        print(f'TX {s0 / fs:7.2f}-{s1 / fs:7.2f} s ({(s1 - s0) / fs:5.2f} s): mean freq {f.mean():+8.0f} Hz, '
              f'p1/p99 {np.percentile(f, 1):+7.0f}/{np.percentile(f, 99):+7.0f}')
        # mean frequency in 100 ms windows (carrier/baseline over time)
        w = 4800
        mm = [f[k:k + w].mean() for k in range(0, len(f) - w + 1, w)]
        print('   100 ms means:', ' '.join(f'{v:+.0f}' for v in mm[:40]))
        # 4FSK symbol levels in the last part of the key-up (10 samples/symbol; best phase by spread)
        g = f[len(f) // 3:]
        g = lfilter(firwin(31, 2800, fs=fs), 1, g)[15:]
        best = max(range(10), key=lambda ph: np.var(g[ph::10]))
        c = g[best::10]
        hist, edges = np.histogram(c, bins=60)
        pk = [(edges[k] + edges[k + 1]) / 2 for k in range(1, 59) if hist[k] >= hist[k - 1] and hist[k] >= hist[k + 1] and hist[k] > 0.02 * hist.max()]
        print(f'   symbol-centre samples: mean {c.mean():+.0f} Hz, histogram peaks (Hz): ' + ' '.join(f'{v:+.0f}' for v in pk))
    if a.plot:
        import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
        fig, ax = plt.subplots(2, 1, figsize=(14, 7))
        t = np.arange(len(fm)) / fs
        ax[0].plot(t[::10], fm[::10], lw=0.2); ax[0].set_ylabel('Hz'); ax[0].set_ylim(-4000, 4000)
        ax[1].plot(np.arange(nb) * B / fs, 10 * np.log10(pb + 1e-12)); ax[1].set_ylabel('dBFS')
        fig.savefig(a.plot, dpi=110)


if __name__ == '__main__':
    main()
