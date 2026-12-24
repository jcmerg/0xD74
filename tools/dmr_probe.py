#!/usr/bin/env python3
"""DMR signal probe for TH-D74 'Detect' (discriminator) USB audio.

  dmr_probe.py record SECONDS [out.wav] [--dev N]   # capture from radio, then analyse
  dmr_probe.py analyze file.wav

Analysis: DC removal, RRC matched filter (4800 sym/s, a=0.2), normalized
correlation against all DMR 48-bit sync patterns in both polarities, then for
each detected burst samples the symbols on the recovered timing and reports
the 4-level cluster centres/spread (an 'eye' quality figure).
"""
import subprocess
import sys

import numpy as np
from scipy.io import wavfile
from scipy.signal import fftconvolve

SYM = 4800
THRESH = 0.90
COMPLEMENT = {}
SYNCS = {
    'BS voice': 0x755FD7DF75F7, 'BS data': 0xDFF57D75DF5D,
    'MS voice': 0x7F7D5DD57DFD, 'MS data': 0xD5D7F77FD757,
    'MS RC': 0x77D55F7DFD77,
    'TDMA direct TS1 voice': 0x5D577F7757FF, 'TDMA direct TS1 data': 0xF7FDD5DDFD55,
    'TDMA direct TS2 voice': 0x7DFFD5F55D5F, 'TDMA direct TS2 data': 0xD7557F5FF7F5,
}
DIBIT_TO_SYM = {0b01: 3, 0b00: 1, 0b10: -1, 0b11: -3}


def sync_symbols(v):
    return np.array([DIBIT_TO_SYM[(v >> (46 - 2 * i)) & 3] for i in range(24)], float)


def rrc(sps, alpha=0.2, span=8):
    t = np.arange(-span * sps, span * sps + 1) / sps
    h = np.zeros_like(t)
    for i, x in enumerate(t):
        if x == 0:
            h[i] = 1 - alpha + 4 * alpha / np.pi
        elif abs(abs(4 * alpha * x) - 1) < 1e-9:
            h[i] = alpha / np.sqrt(2) * ((1 + 2 / np.pi) * np.sin(np.pi / (4 * alpha)) +
                                         (1 - 2 / np.pi) * np.cos(np.pi / (4 * alpha)))
        else:
            h[i] = (np.sin(np.pi * x * (1 - alpha)) + 4 * alpha * x * np.cos(np.pi * x * (1 + alpha))) / \
                   (np.pi * x * (1 - (4 * alpha * x) ** 2))
    return h / np.sqrt(np.sum(h ** 2))


def analyze(path):
    fs, x = wavfile.read(path)
    x = x.astype(float)
    if x.ndim > 1:
        x = x[:, 0]
    x /= (np.max(np.abs(x)) or 1)
    sps = fs / SYM
    print(f'{path}: fs={fs} Hz, {len(x)/fs:.1f} s, {sps:.2f} samples/symbol, '
          f'RMS {20*np.log10(np.sqrt(np.mean(x**2))+1e-12):.1f} dBFS')
    if abs(sps - round(sps)) > 1e-6:
        sys.exit('expected integer samples/symbol (record at 48 kHz)')
    sps = int(round(sps))
    # remove slow DC wander (AC-coupled codec + carrier offset): 50 ms moving mean
    k = int(0.05 * fs)
    x = x - np.convolve(x, np.ones(k) / k, mode='same')
    y = fftconvolve(x, rrc(sps), mode='same')
    hits = []
    for name, v in SYNCS.items():
        s = sync_symbols(v)
        ref = np.zeros(24 * sps)
        ref[::sps] = s
        ref = fftconvolve(ref, rrc(sps), mode='same')     # sync as it appears after RX RRC (raised cosine)
        ref -= ref.mean()
        ref /= np.linalg.norm(ref)
        num = fftconvolve(y, ref[::-1], mode='valid')
        energy = np.sqrt(np.maximum(fftconvolve(y ** 2, np.ones(len(ref)), mode='valid'), 0))
        energy = np.maximum(energy, 0.05 * np.median(energy[energy > 0]) if np.any(energy > 0) else 1e-12)
        c = num / energy
        for pol in (1,):      # complement patterns cover the inverted case
            cc = pol * c
            idx = np.where(cc > THRESH)[0]
            # keep local maxima separated by >= 1 burst (30 ms)
            last = -10 ** 9
            for i in idx:
                if i - last < int(0.02 * fs):
                    if cc[i] > cc[last]:
                        hits[-1] = (i, name, pol, cc[i])
                        last = i
                    continue
                hits.append((i, name, pol, cc[i]))
                last = i
    hits.sort()
    merged = []
    for h in hits:
        if merged and h[0] - merged[-1][0] < int(0.02 * fs):
            if h[3] > merged[-1][3]:
                merged[-1] = h
        else:
            merged.append(h)
    hits = merged
    t_all = np.array([h[0] for h in hits]) / fs
    on_grid = 0
    if len(hits) > 1:
        dd = np.diff(t_all) * 1000
        on_grid = int(np.sum(np.abs(dd / 30 - np.round(dd / 30)) < 0.02))
    if len(hits) < 3 or on_grid < 2:
        hits = []
    if not hits:
        print('NO DMR sync found (no DMR on channel, wrong freq, or signal too weak/distorted).')
        return
    from collections import Counter
    print(f'{len(hits)} sync hits (if discriminator polarity is normal): ' +
          ', '.join(f'{n} x{c}' for n, c in Counter(h[1] for h in hits).items()))
    inv = {'BS voice': 'BS data', 'BS data': 'BS voice', 'MS voice': 'MS data', 'MS data': 'MS voice'}
    print('   (if polarity is inverted: ' + ', '.join(f'{inv.get(n, "~" + n)} x{c}'
                                                    for n, c in Counter(h[1] for h in hits).items()) + ')')
    t = np.array([h[0] for h in hits]) / fs
    if len(t) > 1:
        d = np.diff(t) * 1000
        print(f'sync spacing ms: median {np.median(d):.2f}, '
              f'fraction on 30 ms grid {np.mean(np.abs(d/30 - np.round(d/30)) < 0.01):.0%}')
    print(f'correlation: mean {np.mean([h[3] for h in hits]):.3f}, min {min(h[3] for h in hits):.3f}')
    # eye: sample symbols inside each sync (known values) at the correlation peak timing
    vals = {3: [], 1: [], -1: [], -3: []}
    for i, name, p, c in hits:
        s = sync_symbols(SYNCS[name])
        smp = p * y[i + np.arange(24) * sps]
        for sv, yv in zip(s, smp):
            vals[int(sv)].append(yv)
    # per-burst least-squares fit y = g*s + b  ->  residual scatter in symbol units
    res = []
    for i, name, p, c in hits:
        sv = sync_symbols(SYNCS[name])
        yv = p * y[i + np.arange(24) * sps]
        A = np.vstack([sv, np.ones(24)]).T
        (g, b), *_ = np.linalg.lstsq(A, yv, rcond=None)
        if g > 0:
            res.append((yv - b) / g - sv)
    if res:
        r = np.concatenate(res)
        print(f'per-burst fitted eye: residual sigma {np.std(r):.3f} symbol units '
              f'(decision half-distance 1.0) -> {"GOOD" if np.std(r) < 0.2 else "OK" if np.std(r) < 0.35 else "POOR"}; '
              f'est. symbol SNR {20*np.log10(1/np.std(r)):.1f} dB')
    cent = {k: np.mean(v) for k, v in vals.items() if v}
    spread = {k: np.std(v) for k, v in vals.items() if v}
    if 3 in cent and -3 in cent:
        scale = (cent[3] - cent[-3]) / 6
        print('symbol levels (normalised to +/-3): ' +
              '  '.join(f'{k:+d}: {cent[k]/scale:+.2f} ±{spread[k]/scale:.2f}' for k in sorted(cent, reverse=True)))
        worst = max(spread.values()) / scale
        print(f'eye quality: worst cluster sigma {worst:.2f} (decision distance 1.0) -> '
              f'{"GOOD" if worst < 0.25 else "MARGINAL" if worst < 0.45 else "POOR"}')
        if 1 in cent and -1 in cent:
            r = (cent[1] - cent[-1]) / (cent[3] - cent[-3])
            print(f'inner/outer ratio {r:.3f} (ideal 0.333; deviation linearity check)')


def record(seconds, out, dev):
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'avfoundation',
                    '-i', f':{dev}', '-t', str(seconds), '-ar', '48000', '-ac', '1', out], check=True)
    print('recorded', out)


def radio_dev():
    # the TH-D74 enumerates as "ADC stream IN"; avfoundation indices change when other devices come and go
    r = subprocess.run(['ffmpeg', '-hide_banner', '-f', 'avfoundation', '-list_devices', 'true', '-i', ''],
                       capture_output=True, text=True)
    aud = False
    for line in r.stderr.splitlines():
        if 'audio devices' in line:
            aud = True
        elif aud and 'ADC stream IN' in line:
            return int(line.split('[')[2].split(']')[0])
    sys.exit('TH-D74 USB audio ("ADC stream IN") not found')


def main():
    a = sys.argv[1:]
    dev = None
    if '--dev' in a:
        i = a.index('--dev')
        dev = int(a[i + 1])
        del a[i:i + 2]
    if a[0] == 'record':
        out = a[2] if len(a) > 2 else 'captures/dmr.wav'
        if dev is None:
            dev = radio_dev()
        record(float(a[1]), out, dev)
        analyze(out)
    else:
        analyze(a[1])


if __name__ == '__main__':
    main()
