#!/usr/bin/env python3
"""FM-modulate a 48 kHz discriminator-baseband WAV (e.g. src/test/m17_tx_test output) into HackRF int8 IQ at 2 Msps.
  bb2iq.py in48k.wav out.iq --full 8000 --dev 2400 [--offset 200000] [--lead 0.5]
--full: sample value that means --dev Hz (M17 test files: 8000 = symbol +3 = 2400 Hz).
The carrier is keyed only while the input has signal (plus --lead seconds of silence, unkeyed, before it)."""
import argparse
import numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly

ap = argparse.ArgumentParser()
ap.add_argument('wav'); ap.add_argument('iq')
ap.add_argument('--full', type=float, default=8000.0)
ap.add_argument('--dev', type=float, default=2400.0)
ap.add_argument('--offset', type=float, default=200000.0)
ap.add_argument('--lead', type=float, default=0.5)
a = ap.parse_args()
fs_in, x = wavfile.read(a.wav)
assert fs_in == 48000, fs_in
x = x.astype(np.float64) / a.full * a.dev                     # instantaneous frequency, Hz
nz = np.nonzero(np.abs(x) > 1.0)[0]
x = x[nz[0]:nz[-1] + 1]                                        # trim unkeyed silence
f = resample_poly(x, 125, 3)                                   # 48 kHz -> 2 MHz
fs = 2e6
lead = int(fs * a.lead)
f = np.concatenate([np.zeros(lead), f, np.zeros(int(fs * 0.05))])
on = np.ones(len(f), bool); on[:lead] = False
ph = np.cumsum(2 * np.pi * (f + a.offset) / fs)
z = np.exp(1j * ph) * on * 100.0
iq = np.empty(2 * len(z), np.int8)
iq[0::2] = np.round(z.real).astype(np.int8); iq[1::2] = np.round(z.imag).astype(np.int8)
iq.tofile(a.iq)
print(f'wrote {a.iq}: {len(z) / fs:.1f} s, peak deviation {np.abs(x).max():.0f} Hz, offset {a.offset:.0f} Hz')
