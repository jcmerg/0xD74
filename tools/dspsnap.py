#!/usr/bin/env python3
"""Read what the diagnostic DSP image (make dsp DSPSNAP=1, src/dsp/snap.asm) kept when the DSP started over by itself.

  dspsnap.py [--port /dev/cu.usbmodemXXXX] [--out DIR]    read only (CAT ZR); saves the raw parts in DIR

Do it before the radio is switched off or restarts: the copies of the memory are gone then, the registers and the
stack around SP stay.
"""
import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import thd74cat as cat  # noqa: E402

SNAP = 0xC20C6800
CTL = 'CSR IER IFR ISTP IRP NRP AMR TSR ITSR NTSR EFR IERR SSR ILC'.split()
PARTS = [('l2_data.bin', 0xC208B000, 0x14000, 0x11820000), ('d74_stack.bin', 0xC209F000, 0x800, 0xC20BB800),
         ('l2bss.bin', 0xC209F800, 0x100, 0x1183EF80)]


def is_code(v):
    return 0x11800000 <= v < 0x11820000 or 0x11834000 <= v < 0x1183F000 or 0x80002000 <= v < 0x80010000 \
        or 0xC2020000 <= v < 0xC2072000


def show(rec):
    w = struct.unpack_from('<128I', rec)
    magic, count, blocks = w[96:99]
    if magic != 0x50414E53:
        print('no record: the DSP has not started over by itself since this image runs')
        return False
    print(f'the DSP started over by itself {count} time(s); last time after {blocks} blocks = {blocks / 2000:.1f} s')
    for i, n in enumerate(CTL):
        print(f'  {n:5}{w[64 + i]:08x}', end='\n' if i % 5 == 4 else '')
    print()
    for r, o in (('A', 0), ('B', 32)):
        for i in range(0, 32, 8):
            print(f'  {r}{i:<3}', ' '.join(f'{x:08x}' for x in w[o + i:o + i + 8]))
    sp = w[32 + 15] & ~3
    print(f'stack around SP {sp:08x}; * = may be a return address')
    for i in range(0, 0x1000, 16):
        v = struct.unpack_from('<4I', rec, 0x200 + i)
        a = sp - 0x800 + i
        if any(is_code(x) for x in v) or a <= sp < a + 16:
            print(f'  {a:08x}{">" if a <= sp < a + 16 else " "}', ' '.join(f'{x:08x}{"*" if is_code(x) else " "}' for x in v))
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port')
    ap.add_argument('--out', default=time.strftime('build/dspsnap_%m%d_%H%M%S'))
    a = ap.parse_args()
    s = cat.open_port(a.port) if a.port else cat.open_port()

    def rd(addr, n):
        out = bytearray()
        while len(out) < n:
            k = min(128, n - len(out))
            out += bytes.fromhex(cat.cmd(s, f'ZR {addr + len(out):X},{k:X}').split()[1])
        return bytes(out)
    now, = struct.unpack('<I', rd(0x11820810, 4))
    print(f'block counter now {now} = {now / 2000:.0f} s since the last DSP start')
    rec = rd(SNAP, 0x200)
    if struct.unpack_from('<I', rec, 0x180)[0] == 0x50414E53:
        rec += rd(SNAP + 0x200, 0x1000)
    if not show(rec):
        return
    os.makedirs(a.out, exist_ok=True)
    open(os.path.join(a.out, 'record.bin'), 'wb').write(rec)
    for name, addr, n, src in PARTS:
        open(os.path.join(a.out, name), 'wb').write(rd(addr, n))
        print(f'saved {name} (was at {src:08x})', flush=True)
    print('saved in', a.out)


if __name__ == '__main__':
    main()
