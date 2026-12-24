#!/usr/bin/env python3
"""POCSAG test-signal generator (ITU-R M.584): preamble, batches of sync + 16 codewords, BCH(31,21)+parity,
numeric / alphanumeric messages, 2FSK +-4.5 kHz NRZ (bit 1 = lower frequency).

  pocsag_gen.py --wav out.wav [--rates 512,1200,2400] [--noise 0.3] [--invert]   48 kHz FM-discriminator baseband
  pocsag_gen.py --iq out.iq --offset 200000 [--rates 1200]                       HackRF int8 IQ at 2 Msps

Messages: --msg RIC:FUNC:TEXT (repeatable; FUNC 0 = numeric, 3 = alphanumeric). Default: a few test pages that
carry the station callsign (--call). For the HackRF tune the TX to (carrier - offset), e.g. carrier 439.9875 MHz,
offset 200 kHz -> hackrf_transfer -t out.iq -f 439787500 -s 2000000 -x 0 (amp off): the signal is 200 kHz above the
HackRF's DC spike. Keep the TX gain at 0 (a few metres of range is plenty for a receiver on the desk).
"""
import sys, argparse, numpy as np

SYNC, IDLE, G = 0x7CD215D8, 0x7A89C197, 0x769


def bch(cw):
    w = (cw >> 1) & 0x7FFFFC00
    r = w
    for i in range(30, 9, -1):
        if r & (1 << i):
            r ^= G << (i - 10)
    w |= r & 0x3FF
    return (w << 1) | (bin(w).count('1') & 1)


def msg_codewords(ric, func, text):
    cws = [bch(((ric >> 3) & 0x3FFFF) << 13 | (func & 3) << 11)]
    bits = []
    if func == 0:                                   # numeric: 4-bit BCD, LSB first
        tab = {c: i for i, c in enumerate('0123456789*U -)(')}
        for ch in text:
            d = tab.get(ch, 12)
            bits += [(d >> k) & 1 for k in range(4)]
        while len(bits) % 20:
            bits += [0, 0, 1, 1]                    # pad with spaces (0xC)
    else:                                           # alphanumeric: 7-bit ASCII, LSB first, EOT terminated
        for ch in text + '\x04':
            c = ord(ch) & 0x7F
            bits += [(c >> k) & 1 for k in range(7)]
        while len(bits) % 20:
            bits.append(0)
    for i in range(0, len(bits), 20):
        v = 0
        for b in bits[i:i + 20]:
            v = (v << 1) | b
        cws.append(bch(0x80000000 | v << 11))
    return cws


def transmission(msgs):
    """bits of one transmission: 576-bit preamble, then batches; each message starts in frame ric & 7"""
    out = [1, 0] * 288
    slots = []                                      # flat codeword stream (without syncs)
    for ric, func, text in msgs:
        frame = ric & 7
        while len(slots) % 16 != 2 * frame:
            slots.append(IDLE)
        slots += msg_codewords(ric, func, text)
    slots.append(IDLE)
    while len(slots) % 16:
        slots.append(IDLE)
    for i, cw in enumerate(slots):
        if i % 16 == 0:
            out += [(SYNC >> (31 - k)) & 1 for k in range(32)]
        out += [(cw >> (31 - k)) & 1 for k in range(32)]
    return out


def freq_wave(bits, rate, fs, dev=4500.0):
    """NRZ frequency waveform (Hz), lightly low-passed like a pager transmitter"""
    spb = fs / rate
    n = int(len(bits) * spb)
    idx = np.minimum((np.arange(n) / spb).astype(int), len(bits) - 1)
    f = np.where(np.array(bits)[idx] == 1, -dev, dev).astype(np.float64)
    k = max(3, int(spb * 0.3)) | 1                  # short moving-average shaping (~0.3 bit)
    return np.convolve(f, np.ones(k) / k, mode='same')


def default_msgs(call, rate):
    return [(1234567, 3, f'{call} POCSAG TEST {rate} BAUD: hello from the HackRF'),
            (2504, 0, '123 456-7890'),
            (16, 3, f'{call} long page: The quick brown fox jumps over the lazy dog 0123456789 end')]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--wav'); ap.add_argument('--iq')
    ap.add_argument('--rates', default='512,1200,2400')
    ap.add_argument('--msg', action='append', default=[])
    ap.add_argument('--call', default='N0CALL')
    ap.add_argument('--noise', type=float, default=0.0, help='WAV: noise rms relative to the deviation')
    ap.add_argument('--invert', action='store_true')
    ap.add_argument('--offset', type=float, default=200000.0, help='IQ: signal offset from the HackRF centre (Hz)')
    ap.add_argument('--gap', type=float, default=1.0, help='seconds of silence between transmissions')
    a = ap.parse_args()
    rates = [int(r) for r in a.rates.split(',')]
    fs = 48000.0 if a.wav else 2e6
    parts = [np.zeros(int(fs * 0.5))]
    keyed = [np.zeros(int(fs * 0.5), bool)]
    for r in rates:
        msgs = [(int(m.split(':', 2)[0]), int(m.split(':', 2)[1]), m.split(':', 2)[2]) for m in a.msg] or default_msgs(a.call, r)
        f = freq_wave(transmission(msgs), r, fs)
        parts += [f, np.zeros(int(fs * a.gap))]
        keyed += [np.ones(len(f), bool), np.zeros(int(fs * a.gap), bool)]
        print(f'{r} bit/s: {len(f) / fs:.2f} s, pages: ' + '; '.join(f'RIC {m[0]} f{m[1]} "{m[2]}"' for m in msgs))
    f = np.concatenate(parts)
    on = np.concatenate(keyed)
    if a.wav:
        from scipy.io import wavfile
        x = f * (-1 if a.invert else 1) * (6000 / 4500.0)
        if a.noise:
            x = x + np.random.default_rng(1).normal(0, a.noise * 6000, len(x))
        wavfile.write(a.wav, 48000, np.clip(x, -32767, 32767).astype(np.int16))
        print('wrote', a.wav, f'{len(x) / fs:.1f} s')
    if a.iq:
        ph = np.cumsum(2 * np.pi * (f + a.offset) / fs)
        z = np.exp(1j * ph) * on * 100.0           # carrier only while keyed
        iq = np.empty(2 * len(z), np.int8)
        iq[0::2] = np.round(z.real).astype(np.int8); iq[1::2] = np.round(z.imag).astype(np.int8)
        iq.tofile(a.iq)
        print('wrote', a.iq, f'{len(z) / fs:.1f} s ({len(iq) / 1e6:.0f} MB)')


if __name__ == '__main__':
    main()
