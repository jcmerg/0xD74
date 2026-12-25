#!/usr/bin/env python3
"""State of a hanging TH-D74 (or a running one) over USB: tasks and what they wait for, message pools, queues, stacks,
and the last steps of our code (walk.c hang_log). Read-only.

  hangdump.py [--port P] [--elf callerid.elf] [--zr] [-o out.txt]

Needs the DEBUG=1 build: its memory read (mmdvm.c CMD_MEMR) is answered by the Com task, also while the UI task hangs.
--zr reads with the CAT command ZR instead: any build, but only while the UI runs. --elf: the callerid.elf of the
build on the radio, for the log and the names of our functions.
"""
import argparse
import bisect
import struct
import subprocess
import sys
import time

import thd74dbg

KCB = 0xC235A23C
TASKS = {1: 'Sys', 5: 'Timer', 6: 'Display', 9: 'USB out', 0xA: 'USB in', 0xB: 'Com', 0xD: 'Audio', 0xE: 'Radio',
         0xF: 'DSP control', 0x10: 'UI', 0x12: 'Fs (SD)', 0x13: 'Bluetooth', 0x16: 'Keys'}
EV = {1: 'TX on', 2: 'TX off', 4: 'PTT injected', 5: 'caller-ID msg', 7: 'beep request', 8: 'walk', 0x2F: 'UI woken',
      0x40: 'UI pool level /8, audio mask', 0x41: 'page (RIC, flags << 8 | len)', 0x42: 'message to the list (len, other)',
      0x44: 'message to a task (event)',
      0x45: 'no room in a pool (pool, size)', 0x46: 'mailbox full (task)'}


def ok_range(a, n):
    return 0 < n and (0xC0000000 <= a and a + n <= 0xC2500000 or 0x80000000 <= a and a + n <= 0x80002000
                      or 0x11800000 <= a and a + n <= 0x11840000)      # DSP L2 (mapped; read with --zr only)


class Radio:
    def __init__(self, port, zr):
        self.s, self.zr = thd74dbg.open_port(port), zr

    def chunk(self, a, n):
        if self.zr:
            return bytes.fromhex(thd74dbg.cmd(self.s, f'ZR {a:08X},{n:X}')[3:])
        want = b'\xe0' + bytes([n + 7, 0x7C]) + struct.pack('<I', a)
        for _ in range(4):
            self.s.reset_input_buffer()
            self.s.write(b'\xe0\x08\x7c' + struct.pack('<IB', a, n))
            buf, t0 = b'', time.time()
            while time.time() - t0 < 1.0:
                buf += self.s.read(max(1, self.s.in_waiting))
                k = buf.find(want)
                if k >= 0 and len(buf) >= k + 7 + n:
                    return buf[k + 7:k + 7 + n]
        raise TimeoutError(f'no answer for {a:08x} (DEBUG=1 build? else --zr)')

    def read(self, a, n):
        if not ok_range(a, n):                 # anything else can reset the radio
            raise ValueError(f'address refused: {a:08x} + {n:x}')
        out = b''
        while len(out) < n:
            out += self.chunk(a + len(out), min(n - len(out), 128 if self.zr else 240))
        return out

    def words(self, a, n):
        return struct.unpack(f'<{n}I', self.read(a, 4 * n))


def symbols(elf):
    if not elf:
        return [], {}
    t = subprocess.run(['arm-none-eabi-nm', '-n', elf], capture_output=True, text=True, check=True).stdout
    v = [(int(x[0], 16), x[2]) for x in (ln.split() for ln in t.splitlines()) if len(x) == 3]
    return v, {n: a for a, n in v}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port'); ap.add_argument('--elf'); ap.add_argument('--zr', action='store_true'); ap.add_argument('-o')
    o = ap.parse_args()
    f = open(o.o, 'w') if o.o else None

    def p(*a):
        print(*a)
        if f:
            print(*a, file=f, flush=True)
    syms, by_name = symbols(o.elf)
    addrs = [a for a, _ in syms]

    def name(a):
        a &= ~1
        k = bisect.bisect_right(addrs, a) - 1
        return f'{a:08x}' + (f'({syms[k][1]}+{a - addrs[k]:x})' if 0xC0170000 <= a < 0xC01A0000 and k >= 0 else '')
    r = Radio(o.port, o.zr)
    k = r.words(KCB, 48)
    p(time.strftime('%Y-%m-%d %H:%M:%S'), 'current task', [f'{x:08x}' for x in k[12:14]])
    lv = []
    for _ in range(6):
        lv.append(r.words(0x80000D2C, 2))
        time.sleep(0.1)
    p('kernel counter', k[9], ' DSP', 'runs' if len(set(lv)) > 1 else 'levels stand still (battery saver asleep or no receiver on)',
      '(receive levels', ' '.join(f'{x:x}' for x, _ in lv) + ')')
    p('DSP mailbox', r.read(0x80000080, 24).hex(), 'DSP-control states', r.read(0xC235CB10, 12).hex(),
      'audio', r.read(0xC235DE78, 8).hex(), r.read(0xC235DB80, 16).hex())
    # ARM -> DSP: messages waiting with the mailbox free = the DSP crashed and started over (V2.11 and older, src/dsp/entry.asm)
    qn = r.words(0xC23573E8, 1)[0] & 0xFFFF
    p('ARM mailbox', r.read(0x80000000, 4).hex(), 'waiting', qn, 'battery saver', r.read(0xC235E1B8, 4).hex(),
      'request', r.read(0x8000012C, 4).hex(), "DSP's copy", r.read(0x118207F4, 4).hex() if o.zr else '-')
    hi = r.words(0xC23413C8, 1)[0] & 0xFFFF
    p('last messages to the DSP:', ' '.join(r.read(0xC23413C8 + 8 + 24 * ((hi - 8 + i) % 128), 4).hex() for i in range(8)))

    def table(off, n):
        return dict(enumerate(r.words(k[off // 4], n + 1)[1:], 1))
    pools, boxes, tasks = table(0x74, 0x1D), table(0x5C, 0x1A), table(0x50, 0x1B)
    objs = {a: f'pool {i:x}' for i, a in pools.items()}
    objs.update({a: f'mailbox {i:x}' for i, a in boxes.items()})

    def obj(a):
        for b, n in objs.items():
            if b and b <= a < b + 40:
                return n
        return f'{a:08x}'
    p('\npools (free / size), only those in use:')
    for i, a in pools.items():
        if a:
            w = r.words(a, 6)
            if w[4] != w[5] or w[0] != a:
                p(f'  {i:2x} {w[5]:6d} / {w[4]:6d}', '' if w[0] == a else 'TASKS WAIT FOR IT')
    p('\nqueues: a task waits to send = full; no receiver = its task is busy')
    for i, a in boxes.items():
        if a:
            w = r.words(a, 8)
            if w[0] != a or w[2] == a + 8:
                p(f'  {i:2x} {TASKS.get(i, "")}: {"SENDER WAITS " if w[0] != a else ""}{"no receiver" if w[2] == a + 8 else ""} size {w[6]:x} index {w[7]:x}')
    p('\ntasks:')
    for i, a in tasks.items():
        if not a or not ok_range(a, 128):
            continue
        w = r.words(a, 32)
        sp, base, size = w[13], w[15], w[16]
        p(f'  {i:2x} {TASKS.get(i, "?"):12s} state {w[4]:08x} waits for {obj(w[22])} called from {name(w[21])} priority {w[11] & 0xff:x}')
        if base <= sp < base + size and ok_range(sp, base + size - sp):
            n = min(base + size - sp, 0x400) & ~3
            st = r.words(sp, n // 4)
            ret = [name(x) for x in st if x & 1 and 0xC0000100 <= x < 0xC01A2000]
            p(f'     stack {sp:08x} ({base + size - sp:x} used of {size:x}):', ' '.join(ret))
    if 'hang_log' in by_name:
        n, beats = r.words(by_name['hang_n'], 1)[0], r.words(by_name['hang_beats'], 1)[0]
        p(f'\nlast steps ({n} in all, {beats} DSP messages): kernel counter (no clock), step, a, b, free in the UI pool / DSP-control pool')
        w = r.words(by_name['hang_log'], 1024)
        for j in range(max(0, n - 256), n):
            e = w[4 * (j % 256):4 * (j % 256) + 4]
            p(f'  {e[0]:10d} {EV.get(e[1] >> 24, hex(e[1] >> 24)):32s} {e[1] & 0xffffff:7d}=0x{e[1] & 0xffffff:06x} {e[2]:08x} {e[3] >> 16:5d} {e[3] & 0xffff:5d}')


if __name__ == '__main__':
    sys.exit(main())
