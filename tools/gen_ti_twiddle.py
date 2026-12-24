#!/usr/bin/env python3
"""Write src/vocoder/ti/fft512_tw.c: the twiddle factors TI DSPLIB's DSPF_sp_fftSPxSP needs for N = 512 complex
points, in the layout of DSPLIB's tw_gen (DSPF_sp_fftSPxSP_d.c), computed in double and rounded to float.

  gen_ti_twiddle.py [OUT.c]
"""
import math
import os
import struct
import sys

N = 512


def f32(x):
    return struct.unpack('f', struct.pack('f', x))[0]


def twiddles(n):
    w = []
    j = 1
    while j <= n >> 2:
        for i in range(0, n >> 2, j):
            for m in (1, 2, 3):
                th = 2 * math.pi * m * i / n
                w += [math.cos(th), math.sin(th)]
        j <<= 2
    return w


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, '..', 'src', 'vocoder', 'ti', 'fft512_tw.c')
    w = twiddles(N)
    rows = ['    ' + ', '.join('%.9ef' % f32(x) for x in w[k:k + 6]) + ',' for k in range(0, len(w), 6)]
    src = ('/* Twiddle factors for TI DSPLIB DSPF_sp_fftSPxSP at N = 512 complex points (the 1024-point real FFT\'s complex\n'
           '   half), laid out as DSPLIB\'s tw_gen (DSPF_sp_fftSPxSP_d.c) builds them, computed in double and rounded to float.\n'
           '   Made by tools/gen_ti_twiddle.py. */\n'
           '#include "fft_ti.h"\n\n'
           'const float xombe__ti_tw512[XOMBE_TI_TW512_LEN] XOMBE_TI_ALIGN8 = {\n' + '\n'.join(rows) + '\n};\n')
    with open(out, 'w') as fh:
        fh.write(src)
    print(f'{out}: {len(w)} floats')


if __name__ == '__main__':
    main()
