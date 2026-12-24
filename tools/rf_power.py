#!/usr/bin/env python3
"""Channel power over time from a HackRF capture (hackrf_transfer -r, int8 IQ): proves when a TX was on the air.

  rf_power.py capture.iq --fs 8000000 --fc 436000000 [--ch 433725000 438725000] [--bw 25000] [--bin 0.1]

Prints, per channel, the noise floor and every interval whose power is > --thresh dB above it, plus the wideband
(whole-capture) power, which also catches a carrier off the expected channel.
"""
import argparse, numpy as np


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('iq'); ap.add_argument('--fs', type=float, default=8e6); ap.add_argument('--fc', type=float, default=436e6)
    ap.add_argument('--ch', type=float, nargs='*', default=[433.725e6, 438.725e6])
    ap.add_argument('--bw', type=float, default=25e3); ap.add_argument('--bin', type=float, default=0.1)
    ap.add_argument('--thresh', type=float, default=10.0)
    a = ap.parse_args()
    raw = np.memmap(a.iq, np.int8, 'r')
    n = int(a.fs * a.bin)              # samples per bin
    nb = len(raw) // 2 // n
    nfft = 1 << int(np.log2(n // 8))
    f = np.fft.fftshift(np.fft.fftfreq(nfft, 1 / a.fs)) + a.fc
    sel = [np.abs(f - c) <= a.bw / 2 for c in a.ch]
    P = np.zeros((nb, len(a.ch) + 1))
    for b in range(nb):
        x = raw[2 * b * n:2 * (b + 1) * n].astype(np.float32)
        z = (x[0::2] + 1j * x[1::2])[:(n // nfft) * nfft].reshape(-1, nfft)
        S = (np.abs(np.fft.fftshift(np.fft.fft(z * np.hanning(nfft), axis=1), axes=1)) ** 2).mean(0)
        for i, m in enumerate(sel):
            P[b, i] = 10 * np.log10(S[m].sum() + 1e-12)
        P[b, -1] = 10 * np.log10(S.sum() + 1e-12)
    peak = np.abs(raw[:min(len(raw), 80000000)]).max()
    print(f'{nb * a.bin:.1f} s, int8 peak {peak} (127 = clipping)')
    names = [f'{c / 1e6:.3f} MHz' for c in a.ch] + ['wideband']
    for i, nm in enumerate(names):
        floor = np.median(P[:, i])
        on = P[:, i] > floor + a.thresh
        print(f'\n{nm}: floor {floor:.1f} dB, max {P[:, i].max() - floor:+.1f} dB')
        b = 0
        while b < nb:
            if on[b]:
                e = b
                while e < nb and on[e]:
                    e += 1
                print(f'  {b * a.bin:7.1f} - {e * a.bin:7.1f} s  {P[b:e, i].max() - floor:+6.1f} dB')
                b = e
            else:
                b += 1


if __name__ == '__main__':
    main()
