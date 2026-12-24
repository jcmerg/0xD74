#!/usr/bin/env python3
"""Install an ARM (Thumb) patch ELF into the TH-D74 FIRMWARE image.

  arm_patch.py <base_fw.bin> <patch.elf> <out_fw.bin> [--ptr ADDR=SYMBOL[:EXPECT]]...

- Allocatable sections (PROGBITS and NOBITS) are written at addr - 0xC0000000;
  NOBITS (.bss) is written as zeros (the padding is 0xFF in flash and is
  copied to RAM verbatim at boot, so .bss must be zeroed in the image).
  Refuses to overwrite anything that is not 0xFF padding.
- --ptr ADDR=SYMBOL[:EXPECT] replaces the 32-bit word at ADDR (e.g. a handler
  table entry) with SYMBOL|1 (Thumb), checking the old value equals EXPECT.
- --word ADDR=SYMBOL[:EXPECT] same without the Thumb bit (data address).
- --half ADDR=VAL:EXPECT replaces the 16-bit halfword at ADDR (hex values).
- --bytes ADDR=HEX:EXPECTHEX replaces len(HEX) bytes at ADDR, checking the old bytes equal EXPECTHEX
  (same length; e.g. a string in a header).
- --bl ADDR=SYMBOL:OLDTARGET retargets the Thumb BL pair at ADDR to SYMBOL, checking
  that it currently calls OLDTARGET (hex, without the Thumb bit).
"""
import struct
import subprocess
import sys

BASE = 0xC0000000
TOOL = 'arm-none-eabi-'


def sections(elf):
    out = subprocess.run([TOOL + 'readelf', '-S', '-W', elf], capture_output=True, text=True, check=True).stdout
    secs = []
    for line in out.splitlines():
        p = line.replace('[ ', '[').split()
        if len(p) > 7 and p[0].startswith('[') and p[2] in ('PROGBITS', 'NOBITS') and 'A' in p[7]:
            secs.append((p[1], p[2], int(p[3], 16), int(p[4], 16), int(p[5], 16)))
    return secs


def symbols(elf):
    out = subprocess.run([TOOL + 'nm', elf], capture_output=True, text=True, check=True).stdout
    return {p[2]: int(p[0], 16) for p in (l.split() for l in out.splitlines()) if len(p) == 3}


def bl_target(img, addr):
    h1, h2 = struct.unpack_from('<HH', img, addr - BASE)
    if (h1 & 0xF800) != 0xF000 or (h2 & 0xF800) != 0xF800:
        return None
    off = ((h1 & 0x7FF) << 12) | ((h2 & 0x7FF) << 1)
    if off & 0x400000:
        off -= 0x800000
    return addr + 4 + off


def main():
    base_fw, elf, outp = sys.argv[1:4]
    img = bytearray(open(base_fw, 'rb').read())
    raw = open(elf, 'rb').read()
    syms = symbols(elf)
    for name, typ, addr, off, size in sections(elf):
        o = addr - BASE
        if any(b != 0xFF for b in img[o:o + size]):
            raise SystemExit(f'{name} @ {addr:#x} would overwrite non-padding bytes')
        img[o:o + size] = raw[off:off + size] if typ == 'PROGBITS' else bytes(size)
        print(f'placed {name:6} {typ:8} {size:5} bytes @ {addr:#x}')
    args = sys.argv[4:]
    for i, a in enumerate(args):
        if a not in ('--ptr', '--word', '--half', '--bl', '--bytes'):
            continue
        addr_s, rest = args[i + 1].split('=')
        val_s, _, expect = rest.partition(':')
        addr = int(addr_s, 16)
        o = addr - BASE
        if a == '--bl':
            old = bl_target(img, addr)
            if old is None or old != int(expect, 16):
                raise SystemExit(f'bl @ {addr:#x} calls {old if old is None else hex(old)}, expected {expect}')
            tgt = syms[val_s] & ~1
            off = tgt - (addr + 4)
            if not -0x400000 <= off < 0x400000:
                raise SystemExit(f'bl @ {addr:#x}: {val_s} out of range')
            struct.pack_into('<HH', img, o, 0xF000 | ((off >> 12) & 0x7FF), 0xF800 | ((off >> 1) & 0x7FF))
            assert bl_target(img, addr) == tgt
            print(f'bl      @ {addr:#x}: {old:#x} -> {tgt:#x} ({val_s})')
            continue
        if a == '--bytes':
            new, old_exp = bytes.fromhex(val_s), bytes.fromhex(expect)
            if len(new) != len(old_exp):
                raise SystemExit(f'bytes @ {addr:#x}: new and expected lengths differ')
            if bytes(img[o:o + len(new)]) != old_exp:
                raise SystemExit(f'bytes @ {addr:#x} are {bytes(img[o:o + len(new)]).hex()}, expected {expect}')
            img[o:o + len(new)] = new
            print(f'bytes   @ {addr:#x}: {old_exp!r} -> {new!r}')
            continue
        if a == '--half':
            val = int(val_s, 16)
            old = struct.unpack_from('<H', img, o)[0]
            if old != int(expect, 16):
                raise SystemExit(f'half @ {addr:#x} is {old:#06x}, expected {expect}')
            struct.pack_into('<H', img, o, val)
            print(f'half    @ {addr:#x}: {old:#06x} -> {val:#06x}')
            continue
        val = syms[val_s] | (1 if a == '--ptr' else 0)
        old = struct.unpack_from('<I', img, o)[0]
        if expect and old != int(expect, 16):
            raise SystemExit(f'word @ {addr:#x} is {old:#x}, expected {expect}')
        struct.pack_into('<I', img, o, val)
        print(f'{a[2:]:7} @ {addr:#x}: {old:#010x} -> {val:#010x} ({val_s})')
    open(outp, 'wb').write(img)


if __name__ == '__main__':
    main()
