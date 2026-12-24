#!/usr/bin/env python3
"""Host side of the debug CAT commands (src/arm/catext.c; needs a DEBUG=1 or CRASHLOG=1 build) on a patched TH-D74.

  thd74dbg.py [--port P] version
  thd74dbg.py shot [out.png] [--hex] [--scale N]  screenshot of the LCD (240x180) -> PNG
  thd74dbg.py peek ADDR [N]                       hex dump N bytes (default 64)
  thd74dbg.py poke ADDR HEXBYTES                  write bytes (e.g. poke c235e32e 5f)
  thd74dbg.py key NAME [NAME ...]                 tap keys in order (press, release)
  thd74dbg.py hold NAME [SECONDS]                 long press (default 1.2 s)
  thd74dbg.py dial STEPS                          encoder: +n clockwise, -n counter-clockwise
  thd74dbg.py raw CMD                             send any CAT command, print the reply
  SD card (radio's microSD, FAT32; paths like /KENWOOD/TH-D74):
  thd74dbg.py ls PATH | stat PATH | mkdir PATH | rm FILE
  thd74dbg.py get FILE [local]                    download (200 B per command)
  thd74dbg.py put local FILE [--resume]           upload by appending, 64 B per command (~4 KB/s);
                                                  --resume continues after the bytes already on the card
  thd74dbg.py put local FILE --fast                fast upload (ZO/ZB/ZC: 116 B per command, buffered on the radio)

Key names: mode menu ab f moni up down left right ent 0-9 star hash pf1 pf2 pf3 (mic),
or a hex code like 0x0a. A key followed by a shot: thd74dbg.py key menu --shot menu.png
"""
import argparse
import glob
import struct
import sys
import time
import zlib

import serial

KEYS = {'mode': 0x00, 'menu': 0x01, 'ab': 0x02, 'a/b': 0x02, 'f': 0x03, 'moni': 0x04, 'up': 0x05,
        'down': 0x06, 'left': 0x07, 'right': 0x08, 'ent': 0x09, 'enter': 0x09, 'star': 0x14, '*': 0x14,
        'hash': 0x15, '#': 0x15, 'pf1': 0x16, 'pf2': 0x17, 'pf3': 0x18}
KEYS.update({str(d): 0x0A + d for d in range(10)})
W, H = 240, 180


def open_port(port=None):
    if port is None:
        ports = sorted(glob.glob('/dev/cu.usbmodem*'))
        if not ports:
            sys.exit('no /dev/cu.usbmodem* port (radio on, USB connected?)')
        port = ports[0]
    s = serial.Serial(port, 115200, timeout=0.5, write_timeout=5)
    s.reset_input_buffer()
    return s


def readline(s, timeout=2.0):
    buf = b''
    t0 = time.time()
    while time.time() - t0 < timeout:
        c = s.read(1)
        if not c:
            continue
        if c == b'\r':
            return buf.decode(errors='replace')
        buf += c
    raise TimeoutError(f'no reply (got {buf!r})')


def cmd(s, c, timeout=2.0):
    s.reset_input_buffer()
    s.write(c.encode() + b'\r')
    r = readline(s, timeout)
    if r in ('?', 'N'):
        raise RuntimeError(f'{c!r} -> {r}')
    return r


def png(path, rgb, w, h):
    raw = b''.join(b'\0' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def rgb565_to_rgb(fb, scale=1):
    px = struct.unpack(f'<{W * H}H', fb)
    out = bytearray()
    for y in range(H):
        row = bytearray()
        for x in range(W):
            p = px[y * W + x]
            r, g, b = (p >> 8) & 0xF8, (p >> 3) & 0xFC, (p << 3) & 0xF8
            row += bytes((r | r >> 5, g | g >> 6, b | b >> 5)) * scale
        out += bytes(row) * scale
    return bytes(out)


def shot(s, path, use_hex=False, scale=2):
    if use_hex:
        fb = b''.join(bytes.fromhex(cmd(s, f'ZT {n}')[3:]) for n in range(W * H * 2 // 240))
    else:
        s.reset_input_buffer()
        s.write(b'ZS\r')
        hdr = readline(s, 3.0)
        if not hdr.startswith('ZS '):
            raise RuntimeError(f'ZS -> {hdr!r}')
        n, ck = (int(v, 16) for v in hdr[3:].split(','))
        fb = b''
        t0 = time.time()
        while len(fb) < n and time.time() - t0 < 10:
            fb += s.read(n - len(fb))
        if len(fb) != n or sum(fb) & 0xFFFFFFFF != ck:
            raise RuntimeError(f'ZS: got {len(fb)}/{n} bytes, checksum {"ok" if sum(fb) & 0xFFFFFFFF == ck else "BAD"}'
                               ' (try --hex)')
    png(path, rgb565_to_rgb(fb, scale), W * scale, H * scale)
    print(f'{path}: {W}x{H} (x{scale})')


def keycode(name):
    n = name.lower()
    if n in KEYS:
        return KEYS[n]
    if n.startswith('0x'):
        return int(n, 16)
    sys.exit(f'unknown key {name!r}; names: {" ".join(sorted(KEYS))}')


def press(s, k, down):
    cmd(s, f'ZK {k:02X},{1 if down else 0}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port')
    ap.add_argument('--shot', help='after the action, save a screenshot here')
    ap.add_argument('--delay', type=float, default=0.25, help='seconds between key taps / before --shot')
    ap.add_argument('op')
    ap.add_argument('args', nargs='*')
    a, extra = ap.parse_known_args()
    s = open_port(a.port)
    op, args = a.op, a.args + extra
    if op == 'version':
        print(cmd(s, 'ZV'))
    elif op == 'shot':
        use_hex = '--hex' in args
        scale = 2
        rest = [x for x in args if x != '--hex']
        if '--scale' in rest:
            i = rest.index('--scale'); scale = int(rest[i + 1]); del rest[i:i + 2]
        shot(s, rest[0] if rest else 'captures/screen.png', use_hex, scale)
    elif op == 'peek':
        addr = int(args[0], 16); n = int(args[1], 0) if len(args) > 1 else 64
        for o in range(0, n, 16):
            m = min(16, n - o)
            d = bytes.fromhex(cmd(s, f'ZR {addr + o:08X},{m:X}')[3:])
            print(f'{addr + o:08x}: {d.hex(" ")}  {"".join(chr(c) if 32 <= c < 127 else "." for c in d)}')
    elif op == 'poke':
        print(cmd(s, f'ZW {int(args[0], 16):08X},{args[1]}'))
    elif op == 'key':
        for name in args:
            k = keycode(name)
            press(s, k, True); time.sleep(0.08); press(s, k, False); time.sleep(a.delay)
    elif op == 'hold':
        k = keycode(args[0]); t = float(args[1]) if len(args) > 1 else 1.2
        press(s, k, True)
        try:
            time.sleep(t)
        finally:
            press(s, k, False)
    elif op == 'dial':
        n = int(args[0])
        if n:
            print(cmd(s, f'ZE {1 if n > 0 else 0},{abs(n)}'))
    elif op == 'ls':
        s.reset_input_buffer()
        s.write(f'ZL {args[0] if args else "/"}'.encode() + b'\r')
        while True:
            r = readline(s, 10.0)
            if r in ('?', 'N') or r.startswith('ZL E') or r == 'ZL .':
                if r != 'ZL .': print(r)
                break
            kind, rest = r[3], r[5:]
            if kind == 'D': print(f'{"<dir>":>12}  {rest}/')
            else:
                size, _, name = rest.partition(' ')
                print(f'{int(size):12d}  {name}')
    elif op == 'stat':
        print(cmd(s, f'ZI {args[0]}', 10.0))
    elif op in ('mkdir', 'rm'):
        print(cmd(s, f'{"ZM" if op == "mkdir" else "ZX"} {args[0]}', 10.0))
    elif op == 'get':
        r = cmd(s, f'ZI {args[0]}', 10.0)
        if not r.startswith('ZI F,'): sys.exit(r)
        size = int(r[5:]); data = b''
        while len(data) < size:
            n = min(200, size - len(data))
            data += bytes.fromhex(cmd(s, f'ZG {args[0]},{len(data)},{n}', 10.0)[3:])
        out = args[1] if len(args) > 1 else args[0].rsplit('/', 1)[-1]
        open(out, 'wb').write(data)
        print(f'{out}: {len(data)} bytes')
    elif op == 'put' and '--fast' in args:
        args = [x for x in args if x != '--fast']
        data = open(args[0], 'rb').read()
        print(cmd(s, f'ZO {args[1]}', 10.0))
        o, t0, last = 0, time.time(), 0
        while o < len(data):
            chunk = data[o:o + 116]   # line "ZB <off>,<hex>\r" must stay <= 256 chars (radio USB CAT line buffer; longer wedges CAT)
            r = cmd(s, f'ZB {o},{chunk.hex().upper()}', 10.0)
            if r.startswith('ZB E,'):
                v = int(r[5:])
                if v < 0 or v > len(data): sys.exit(r)
                o = v                                   # radio's position: resend from there
                continue
            o = int(r[3:])
            if o - last >= 512 * 1024 or o == len(data):
                last = o; rate = o / (time.time() - t0)
                print(f'{o}/{len(data)} bytes, {rate / 1024:.0f} KB/s', flush=True)
        r = cmd(s, 'ZC', 30.0)
        print(r)
        if r != f'ZC {len(data)}': sys.exit('size mismatch')
    elif op == 'put':
        resume = '--resume' in args
        args = [x for x in args if x != '--resume']
        data = open(args[0], 'rb').read()
        start = 0
        if resume:
            r = cmd(s, f'ZI {args[1]}', 10.0)
            if r.startswith('ZI F,'):
                start = int(r[5:])
                if start > len(data) or data[:0] != b'': sys.exit(f'remote is {start} bytes, local {len(data)}')
        t0 = time.time()
        for o in range(start, len(data), 64):
            r = cmd(s, f'ZA {args[1]},{data[o:o + 64].hex().upper()}', 10.0)
            if not r.startswith('ZA ') or r.startswith('ZA E'): sys.exit(f'at {o}: {r}')
            if (o - start) % (64 * 1600) == 0 and o > start:
                rate = (o - start) / (time.time() - t0)
                print(f'{o}/{len(data)} bytes, {rate / 1024:.1f} KB/s, ~{(len(data) - o) / rate / 60:.0f} min left', flush=True)
        print(f'{args[1]}: appended {len(data) - start} bytes (now {len(data)})')
    elif op == 'raw':
        print(cmd(s, ' '.join(args)))
    else:
        sys.exit(f'unknown op {op}')
    if a.shot:
        time.sleep(a.delay)
        shot(s, a.shot)


if __name__ == '__main__':
    main()
