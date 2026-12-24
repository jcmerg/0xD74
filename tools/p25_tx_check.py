#!/usr/bin/env python3
"""Check src/p25_tx.c's dibit stream against tools/p25_gen.py's independent encoders.

  p25_tx_check.py dibits.bin truth.bin [--src ID] [--tg TG] [--nac NAC] [--pre N] [--term N] [--unit]

dibits.bin / truth.bin from src/test/p25_tx_test (one dibit per byte; the IMBE frames, 88 bytes each).
Expected: preamble (+3 -3), HDU, LDU1/LDU2 alternating, TDUs; status symbols 10 (subscriber, inbound).
Exit 0 = identical.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import p25_gen as g                                       # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument('dibits')
ap.add_argument('truth')
ap.add_argument('--src', type=int, default=1234567)
ap.add_argument('--tg', type=int, default=10)
ap.add_argument('--nac', type=lambda x: int(x, 0), default=0x293)
ap.add_argument('--pre', type=int, default=240)
ap.add_argument('--term', type=int, default=2)
ap.add_argument('--unit', action='store_true', help='unit-to-unit call (LCF 0x03)')
a = ap.parse_args()
got = list(open(a.dibits, 'rb').read())
t = open(a.truth, 'rb').read()
vecs = [list(t[i:i + 88]) for i in range(0, len(t), 88)]
assert len(vecs) % 9 == 0, 'truth is not a whole number of LDUs'
ST = 2
exp = [1, 3] * (a.pre // 2)
units = [('preamble', len(exp))]
hdu = g.du_symbols(a.nac, 0x0, g.hdu_body(a.tg & 0xFFFF), ST)
exp += hdu; units.append(('HDU', len(hdu)))
for n in range(len(vecs) // 9):
    duid = 0x5 if n % 2 == 0 else 0xA
    w = g.lc_words(a.src, a.tg, a.unit) if duid == 0x5 else g.es_words()
    d = g.ldu(a.nac, duid, vecs[9 * n: 9 * n + 9], w, ST)
    exp += d; units.append(('LDU1' if duid == 0x5 else 'LDU2', len(d)))
for _ in range(a.term):
    d = g.du_symbols(a.nac, 0x3, [0] * 100, ST)
    exp += d; units.append(('TDU', len(d)))
bad = 0
pos = 0
for name, n in units:
    diff = sum(1 for i in range(pos, pos + n) if i >= len(got) or got[i] != exp[i])
    if diff:
        first = next(i for i in range(pos, pos + n) if i >= len(got) or got[i] != exp[i])
        print(f'{name} @ {pos}: {diff} of {n} dibits differ (first at symbol {first - pos})')
        bad += 1
    pos += n
if len(got) != len(exp):
    print(f'length: got {len(got)}, expected {len(exp)}')
    bad += 1
print(f'{len(units)} units, {len(exp)} dibits: ' + ('identical' if not bad else f'{bad} units differ'))
sys.exit(1 if bad else 0)
