#!/usr/bin/env python3
"""APRS / AX.25 UI test-packet generator: AFSK 1200 (Bell 202, mark 1200 Hz / space 2200 Hz), NRZI, bit stuffing,
HDLC flags and FCS, FM +-3 kHz.

  aprs_gen.py --iq out.iq "SRC-9>APRS,WIDE1-1,WIDE2-1:>test"    HackRF int8 IQ at 2 Msps, 200 kHz above the tuning
  aprs_gen.py --wav out.wav "SRC-9>APRS,WIDE1-1:>test"           48 kHz audio (the AFSK tones)

Several packets may be given; each is sent as its own key-up, --gap seconds apart. --preemph adds 6 dB/octave
pre-emphasis (as when AFSK goes through a radio's mic input); --both sends each packet twice, flat and
pre-emphasised (the second copy's text is tagged, so it is not a duplicate). A path entry ending in '*' is sent as already used (H bit set).
For the HackRF tune 200 kHz below the channel: hackrf_transfer -t out.iq -f <channel_hz - 200000> -s 2000000 -x 0
"""
import argparse
import sys
import numpy as np

FS_IQ, FS_AUD, BAUD, MARK, SPACE = 2_000_000, 48_000, 1200, 1200.0, 2200.0


def addr(s, last):
    used = s.endswith('*')
    s = s.rstrip('*')
    call, _, ssid = s.partition('-')
    if not call or len(call) > 6 or not call.isalnum():
        raise SystemExit(f'bad address {s!r}')
    b = bytes(ord(c.upper()) << 1 for c in call.ljust(6))
    return b + bytes([0x60 | (0x80 if used else 0) | (int(ssid or 0) & 15) << 1 | (1 if last else 0)])


def frame(tnc2):
    head, _, info = tnc2.partition(':')
    src, _, rest = head.partition('>')
    parts = rest.split(',')
    dst, path = parts[0], [p for p in parts[1:] if p]
    out = addr(dst, False) + addr(src, not path)
    for i, p in enumerate(path):
        out += addr(p, i == len(path) - 1)
    return out + b'\x03\xf0' + info.encode('latin-1')


def fcs(data):
    c = 0xFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    c ^= 0xFFFF
    return bytes([c & 0xFF, c >> 8])


def hdlc_bits(data, flags_before, flags_after):
    bits = []
    flag = [0, 1, 1, 1, 1, 1, 1, 0]
    bits += flag * flags_before
    ones = 0
    for b in data + fcs(data):
        for k in range(8):
            bit = (b >> k) & 1
            bits.append(bit)
            ones = ones + 1 if bit else 0
            if ones == 5:
                bits.append(0)
                ones = 0
    bits += flag * flags_after
    # NRZI: 0 = change tone, 1 = keep
    out, level = [], 1
    for bit in bits:
        if bit == 0:
            level ^= 1
        out.append(level)
    return out


def afsk(bits, fs, preemph):
    spb = fs / BAUD
    n = int(len(bits) * spb)
    idx = np.minimum((np.arange(n) / spb).astype(int), len(bits) - 1)
    f = np.where(np.array(bits)[idx] == 1, MARK, SPACE)
    phase = 2 * np.pi * np.cumsum(f) / fs
    a = np.sin(phase)
    if preemph:                                    # amplitude ~ f: 2200 Hz 5.3 dB above 1200 Hz
        a = a * f / MARK / (SPACE / MARK)
    return a


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('packets', nargs='+', help='TNC2 text: SRC>DST,PATH:info')
    ap.add_argument('--iq')
    ap.add_argument('--wav')
    ap.add_argument('--offset', type=float, default=200_000)
    ap.add_argument('--dev', type=float, default=3000, help='peak FM deviation, Hz')
    ap.add_argument('--txdelay', type=float, default=0.3, help='flags before the frame, seconds')
    ap.add_argument('--gap', type=float, default=3.0, help='silence between packets (carrier off), seconds')
    ap.add_argument('--preemph', action='store_true')
    ap.add_argument('--both', action='store_true', help='each packet flat, then pre-emphasised')
    a = ap.parse_args()
    if not (a.iq or a.wav):
        raise SystemExit('give --iq and/or --wav')
    jobs = []
    for p in a.packets:
        jobs.append((p, a.preemph))
        if a.both:                                  # tagged, so a decoder shows which one got through
            jobs.append((p + (' (flat)' if a.preemph else ' (pre-emph)'), not a.preemph))
    fs = FS_IQ if a.iq else FS_AUD
    for out, fs in ((a.iq, FS_IQ), (a.wav, FS_AUD)):
        if not out:
            continue
        chunks = []
        for p, pre in jobs:
            bits = hdlc_bits(frame(p), int(a.txdelay * BAUD / 8), 3)
            aud = afsk(bits, fs, pre)
            chunks.append((aud, True))
            chunks.append((np.zeros(int(a.gap * fs)), False))
        if out == a.wav:
            import wave
            x = np.concatenate([c for c, _ in chunks])
            with wave.open(out, 'wb') as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(fs)
                w.writeframes((x * 0.5 * 32767).astype('<i2').tobytes())
        else:
            parts = []
            t0 = 0
            for c, on in chunks:
                n = len(c)
                if on:
                    ph = 2 * np.pi * (a.offset * (np.arange(n) + t0) / fs + a.dev * np.cumsum(c / np.max(np.abs(c))) / fs)
                    z = np.exp(1j * ph) * 100
                else:
                    z = np.zeros(n, complex)            # carrier off between key-ups
                t0 += n
                iq = np.empty(2 * n, np.int8)
                iq[0::2] = np.round(z.real).astype(np.int8)
                iq[1::2] = np.round(z.imag).astype(np.int8)
                parts.append(iq)
            np.concatenate(parts).tofile(out)
        print(f'{out}: {len(jobs)} packet(s), {sum(len(c) for c, _ in chunks) / fs:.1f} s', file=sys.stderr)
    for p, pre in jobs:
        print(f'  {"pre-emph" if pre else "flat    "}  {p}', file=sys.stderr)


if __name__ == '__main__':
    main()
