#!/usr/bin/env python3
"""Build a patched TH-D74 DSP image (DATA_00E0) from a linked tic6x ELF.

  dsp_patch.py <stock_dsp.bin> <patch.elf> <out.bin> [--callp SITE=TARGET ...] [--entry SYMBOL]

- Every allocatable ELF section is copied into the image at the file offset
  corresponding to its run address (L2 0x118xxxxx -> file 0x0xxxxx,
  shared RAM 0x8000xxxx -> file 0x40000+, DDR 0xC20xxxxx -> file 0x60000+).
  Refuses to overwrite non-zero stock bytes (patches must go into free space).
- --callp SITE=TARGET re-encodes an existing CALLP at SITE (must decode as
  CALLP) so it calls TARGET (symbol name from the ELF, or hex address).
- --entry SYMBOL (diagnostic build, src/dsp/snap.asm) replaces the first two instructions of the DSP's start-up
  code (0x11800000: MVK 0,B0 / MVC B0,IER) by B SYMBOL / NOP 5; the target executes them.
- Checks each re-encoded CALLP by decoding it again and prints site -> target.
Reads the ELF itself (32-bit little-endian, as TI's lnk6x writes it): no binutils needed.
"""
import struct
import sys

REGIONS = [(0x11800000, 0x11840000, 0x00000), (0x80000000, 0x80020000, 0x40000),
           (0xC2000000, 0xC20A0000, 0x60000)]
SHT_PROGBITS, SHT_SYMTAB, SHF_ALLOC = 1, 2, 2


def file_off(addr):
    for lo, hi, off in REGIONS:
        if lo <= addr < hi:
            return addr - lo + off
    raise ValueError(f'{addr:#x} is not in a loaded DSP region')


def elf_read(elf):
    """(sections, symbols) of an ELF32 LE file: sections = [(name, addr, offset, size)] of the allocated PROGBITS
    ones with data, symbols = {name: value}"""
    raw = open(elf, 'rb').read()
    if raw[:4] != b'\x7fELF' or raw[4] != 1 or raw[5] != 1:
        raise SystemExit(f'{elf}: not a 32-bit little-endian ELF')
    shoff, = struct.unpack_from('<I', raw, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', raw, 0x2E)
    sh = [struct.unpack_from('<IIIIIIIIII', raw, shoff + i * shentsize) for i in range(shnum)]
    def cstr(off):
        return raw[off:raw.index(b'\0', off)].decode()
    names = sh[shstrndx][4]
    secs, syms = [], {}
    for name, typ, flags, addr, off, size, link, info, align, entsize in sh:
        if typ == SHT_PROGBITS and flags & SHF_ALLOC and size:
            secs.append((cstr(names + name), addr, off, size))
        elif typ == SHT_SYMTAB:
            strtab = sh[link][4]
            for k in range(size // 16):
                st_name, value, st_size, st_info, st_other, shndx = struct.unpack_from('<IIIBBH', raw, off + 16 * k)
                if st_name and shndx:                              # named and defined
                    syms[cstr(strtab + st_name)] = value
    return secs, syms


def decode_callp(word, site):
    disp = (word >> 7) & 0x1FFFFF
    if disp & 0x100000:
        disp -= 1 << 21
    return (site & ~0x1F) + (disp << 2)


def encode_callp(word, site, target):
    if (word >> 28) & 0xF != 0x1 or (word >> 2) & 0x1F != 0b00100:
        raise ValueError(f'instruction at {site:#x} ({word:#010x}) is not a CALLP')
    disp = (target - (site & ~0x1F)) >> 2
    if not -(1 << 20) <= disp < (1 << 20):
        raise ValueError(f'CALLP target {target:#x} out of range from {site:#x}')
    return (word & ~(0x1FFFFF << 7)) | ((disp & 0x1FFFFF) << 7)


def main():
    stock, elf, outp = sys.argv[1:4]
    img = bytearray(open(stock, 'rb').read())
    raw = open(elf, 'rb').read()
    secs, syms = elf_read(elf)
    for name, addr, off, size in secs:
        fo = file_off(addr)
        data = raw[off:off + size]
        if any(img[fo:fo + size]):
            raise SystemExit(f'section {name} @ {addr:#x} would overwrite non-zero stock bytes')
        img[fo:fo + size] = data
        print(f'placed {name:8} {size:5} bytes @ {addr:#010x} (file {fo:#07x})')
    args = sys.argv[4:]
    sites = []
    for i, a in enumerate(args):
        if a == '--callp':
            site_s, tgt_s = args[i + 1].split('=')
            site = int(site_s, 16)
            tgt = syms[tgt_s] if tgt_s in syms else int(tgt_s, 16)
            fo = file_off(site)
            w = struct.unpack_from('<I', img, fo)[0]
            nw = encode_callp(w, site, tgt)
            struct.pack_into('<I', img, fo, nw)
            sites.append(site)
            print(f'callp @ {site:#010x}: {w:#010x} -> {nw:#010x} (-> {tgt:#x})')
        elif a == '--entry':
            site, tgt = 0x11800000, syms[args[i + 1]]
            if struct.unpack_from('<II', img, file_off(site)) != (0x0000A35A, 0x020003A2):
                raise SystemExit('the start-up code is not the stock one')
            struct.pack_into('<II', img, file_off(site), ((tgt - site) >> 2 & 0x1FFFFF) << 7 | 0x12, 0x00008000)
            print(f'entry @ {site:#010x} -> {tgt:#x}')
    open(outp, 'wb').write(img)
    # check: each patched word decodes as a CALLP to its target again
    for site in sites:
        w = struct.unpack_from('<I', img, file_off(site))[0]
        print(f'  verify: {site:08x}: {w:08x} callp -> {decode_callp(w, site):#010x}')


if __name__ == '__main__':
    main()
