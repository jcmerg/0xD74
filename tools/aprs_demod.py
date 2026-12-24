#!/usr/bin/env python3
"""Decode AFSK 1200 APRS / AX.25 frames from a HackRF capture (int8 IQ) or a 48 kHz wav, and print them as TNC2
text with the time each one ended. Used to check what the TH-D74 digipeater transmits.

  aprs_demod.py cap.iq [--offset 200000] [--fs 2000000]       channel 200 kHz above the HackRF tuning
  aprs_demod.py audio.wav
"""
import argparse
import numpy as np

BAUD, MARK, SPACE, FA = 1200, 1200.0, 2200.0, 48_000


def fm_audio(path, fs, offset):
    raw = np.fromfile(path, np.int8).astype(np.float32)
    z = raw[0::2] + 1j * raw[1::2]
    n = np.arange(len(z))
    z = z * np.exp(-2j * np.pi * offset * n / fs)
    dec = int(round(fs / 50_000))
    k = np.ones(dec) / dec                           # crude channel filter + decimate to ~50 kHz
    z = np.convolve(z, k, 'same')[::dec]
    d = np.angle(z[1:] * np.conj(z[:-1]))
    return d, fs / dec


def wav_audio(path):
    import wave
    with wave.open(path) as w:
        x = np.frombuffer(w.readframes(w.getnframes()), '<i2').astype(np.float32)
        if w.getframerate() != FA:
            raise SystemExit('wav must be 48 kHz')
    return x, FA


def bits_from_audio(a, fa):
    t = np.arange(int(fa / BAUD)) / fa
    out = []
    for f in (MARK, SPACE):
        c = np.convolve(a, np.cos(2 * np.pi * f * t)[::-1], 'same')
        s = np.convolve(a, np.sin(2 * np.pi * f * t)[::-1], 'same')
        out.append(c * c + s * s)
    return out[0] - out[1]                          # > 0 mark


def crc_ok(fr):
    c = 0xFFFF
    for b in fr:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return c == 0xF0B8


def tnc2(fr):
    def a(o, star):
        call = ''.join(chr(b >> 1) for b in fr[o:o + 6]).strip()
        ssid = (fr[o + 6] >> 1) & 15
        return call + (f'-{ssid}' if ssid else '') + ('*' if star and fr[o + 6] & 0x80 else '')
    s = a(7, False) + '>' + a(0, False)
    p = 14
    if not fr[13] & 1:
        while p + 7 <= len(fr):
            s += ',' + a(p, True)
            p += 7
            if fr[p - 1] & 1:
                break
    info = fr[p + 2:]
    return s + ':' + ''.join(chr(b) if 32 <= b < 127 else f'<{b:02x}>' for b in info)


def decode(disc, fa):
    spb = fa / BAUD
    found = []
    for phase in np.arange(0, spb, spb / 8):          # several sampling phases; keep unique good frames
        idx = (np.arange(phase, len(disc), spb)).astype(int)
        lv = (disc[idx] > 0).astype(np.uint8)
        nrzi = 1 - (lv[1:] ^ lv[:-1])                  # same tone = 1
        buf, ones, inframe, byte = [], 0, False, []
        for i, b in enumerate(nrzi):
            if b:
                ones += 1
                if ones > 6:
                    inframe, buf = False, []
                    continue
                buf.append(1)
                continue
            if ones == 6:                              # flag
                bits = buf[:-7]
                if inframe and len(bits) >= 8 * 18 and len(bits) % 8 == 0:
                    fr = bytes(sum(bits[j + k] << k for k in range(8)) for j in range(0, len(bits), 8))
                    t = idx[i] / fa
                    if crc_ok(fr) and not any(f == fr and abs(t0 - t) < 0.5 for t0, f in found):
                        found.append((t, fr))
                inframe, buf, ones = True, [], 0
                continue
            if ones == 5:                              # stuffed zero
                ones = 0
                continue
            ones = 0
            buf.append(0)
    return sorted(found)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('file')
    ap.add_argument('--offset', type=float, default=200_000)
    ap.add_argument('--fs', type=float, default=2_000_000)
    a = ap.parse_args()
    if a.file.endswith('.wav'):
        aud, fa = wav_audio(a.file)
    else:
        aud, fa = fm_audio(a.file, a.fs, a.offset)
    frames = decode(bits_from_audio(aud, fa), fa)
    for t, fr in frames:
        print(f'{t:7.2f} s  {tnc2(fr[:-2])}')
    if not frames:
        print('no frames decoded')


if __name__ == '__main__':
    main()
