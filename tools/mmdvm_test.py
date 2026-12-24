#!/usr/bin/env python3
"""Host-side test of 0xD74's MMDVM modem (src/arm/mmdvm.c) over the radio's USB serial port.

  mmdvm_test.py [--port P]

Plays the host: the handshake MMDVMHost / BlueDV use (GET_VERSION, SET_MODE, SET_FREQ, SET_CONFIG, GET_STATUS),
a CAT command interleaved with MMDVM frames (CAT and MMDVM share the port), the NAK paths, and the phase-0
D-STAR loopback (header + voice frames + EOT come back as received frames).
"""
import argparse, glob, sys, time
import serial

def sym(name, elf=None):
    """address (hex string) of a symbol in the ARM patch build"""
    import subprocess, os
    elf = elf or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'arm', 'callerid.elf')
    for line in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout.splitlines():
        f = line.split()
        if len(f) == 3 and f[2] == name:
            return f[0]
    raise SystemExit(f'symbol {name} not found in {elf}')

def frame(cmd, payload=b''):
    return bytes([0xE0, len(payload) + 3, cmd]) + payload

class Reader:
    """splits the input stream into MMDVM frames and CAT lines"""
    def __init__(self, s):
        self.s, self.buf = s, b''
    def poll(self, t):
        end = time.time() + t
        out = []
        while time.time() < end:
            self.buf += self.s.read(4096)
            while self.buf:
                if self.buf[0] == 0xE0:
                    if len(self.buf) < 2 or len(self.buf) < self.buf[1]:
                        break
                    n = self.buf[1]
                    out.append(('mmdvm', self.buf[2], self.buf[3:n])); self.buf = self.buf[n:]
                else:
                    i = self.buf.find(b'\r')
                    j = self.buf.find(b'\xe0')
                    if j >= 0 and (i < 0 or j < i):
                        out.append(('junk', self.buf[:j])); self.buf = self.buf[j:]; continue
                    if i < 0:
                        break
                    out.append(('cat', self.buf[:i].decode(errors='replace'))); self.buf = self.buf[i + 1:]
        return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port')
    ap.add_argument('--term', action='store_true', help='terminal-mode transport test (DSP ring), needs --term-addr')
    ap.add_argument('--term-addr', help='ARM address of mmdvm_term (default: from src/arm/callerid.elf)')
    ap.add_argument('--dsp-stat', help='ARM address of mmdvm_dsp_stat (default: from src/arm/callerid.elf)')
    ap.add_argument('--play', help='terminal mode: play a file of 9-byte D-STAR AMBE frames (stock TX-ring byte '
                    'order, as captured from the DV generator; bit-reversed to MMDVM order) on band A')
    ap.add_argument('--mmdvm-order', action='store_true', help='--play file is already in MMDVM byte order')
    ap.add_argument('--my', default='OPEND74', help='MY callsign in the played header')
    ap.add_argument('--listen', type=float, help='terminal mode: for N seconds, act as a host polling status and '
                    'record the D-STAR frames the radio sends (your PTT), to --save')
    ap.add_argument('--save', default='mic_frames.bin', help='--listen output: 9-byte AMBE frames, MMDVM order')
    ap.add_argument('--hot', action='store_true', help='hotspot mode (menu 997 = MMDVM Hotspot, band A in DV): '
                    '--play transmits the file on band A as a host call, --listen records what band A receives')
    ap.add_argument('--notap', action='store_true', help='--hot debug: band A stock receiver only (HS[61] bit 0)')
    ap.add_argument('--msg', help='--hot --play: 20-character TX message in the slow data')
    ap.add_argument('--ur', default='CQCQCQ')
    ap.add_argument('--rpt1', default='DIRECT')
    ap.add_argument('--rpt2', default='DIRECT')
    ap.add_argument('--pistar', help='user@host of a Pi-Star hotspot: MY = its callsign, RPT1/RPT2 = callsign + '
                    'module / G (read over ssh, not printed)')
    a = ap.parse_args()
    a.term_addr = a.term_addr or sym('mmdvm_term')
    a.force_addr = sym('mmdvm_term_force')      # menu 997 drives mmdvm_term; the force flag keeps it on for tests
    a.dsp_stat = a.dsp_stat or sym('mmdvm_dsp_stat')
    port = a.port or sorted(glob.glob('/dev/cu.usbmodem*'))[0]
    s = serial.Serial(port, 115200, timeout=0.05)
    s.reset_input_buffer()
    r = Reader(s)
    ok = True

    def xfer(data, t=0.4):
        s.write(data)
        return r.poll(t)

    def mm(g):
        return [(e[1], e[2]) for e in g if e[0] == 'mmdvm']

    def expect(name, got, pred):
        nonlocal ok
        good = pred(got)
        ok &= good
        print(f'{"OK " if good else "BAD"} {name}: {got}')

    if a.hot:
        sys.exit(hot(s, r, a))
    if a.listen:
        sys.exit(listen(s, r, a))
    if a.play:
        sys.exit(play(s, r, a))
    if a.term:
        sys.exit(term_test(s, r, a))
    v = xfer(frame(0x00))
    expect('GET_VERSION', v, lambda g: any(c == 0x00 and p[:1] == b'\x01' for c, p in mm(g)))
    expect('SET_MODE 0', xfer(frame(0x03, b'\x00')), lambda g: ('mmdvm', 0x70, b'\x03') in g)
    expect('SET_FREQ', xfer(frame(0x04, bytes(9))), lambda g: ('mmdvm', 0x70, b'\x04') in g)
    cfg = bytes.fromhex('8201 0a00 8080 0100 807e 7e7e 7e80 8080 0480'.replace(' ', ''))   # BlueDV's 18 bytes
    expect('SET_CONFIG (BlueDV, D-Star)', xfer(frame(0x02, cfg)), lambda g: ('mmdvm', 0x70, b'\x02') in g)
    expect('SET_CONFIG with DMR enabled -> ACK (only SET_MODE refuses)', xfer(frame(0x02, b'\x80\x03' + bytes(16))),
           lambda g: ('mmdvm', 0x70, b'\x02') in g)
    expect('SET_MODE 1', xfer(frame(0x03, b'\x01')), lambda g: ('mmdvm', 0x70, b'\x03') in g)
    expect('SET_MODE 2 -> NAK', xfer(frame(0x03, b'\x02')), lambda g: ('mmdvm', 0x7F, b'\x03\x04') in g)
    st = xfer(frame(0x01))
    expect('GET_STATUS', st, lambda g: any(c == 0x01 and len(p) >= 4 and p[0] == 1 and p[1] == 1 for c, p in mm(g)))
    expect('unknown cmd 0x18 -> NAK', xfer(frame(0x18, bytes(34))), lambda g: ('mmdvm', 0x7F, b'\x18\x01') in g)
    # CAT and MMDVM interleaved in one write
    g = xfer(b'FV 0\r' + frame(0x01) + b'ID\r')
    expect('CAT + MMDVM interleaved', g, lambda g: any(e[0] == 'cat' for e in g) and len(mm(g)) > 0)

    # loopback: header + 50 frames + EOT (only with terminal mode off: menu 997 Terminal plays host frames instead)
    tv = [e for e in xfer(f'ZR {a.term_addr.upper()},1\r'.encode()) if e[0] == 'cat']
    if tv and tv[0][1].startswith('ZR ') and tv[0][1][3:5] == '01':
        print('SKIP loopback: terminal mode is on (menu 997 = MMDVM Terminal)')
        print('PASS' if ok else 'FAIL')
        sys.exit(0 if ok else 1)
    hdr = bytes([0, 0, 0]) + b'DIRECT  DIRECT  CQCQCQ  N0CALL  TEST' + b'\x00\x00'
    frames = [bytes([(i * 7 + j) & 0xFF for j in range(12)]) for i in range(50)]
    s.write(frame(0x10, hdr))
    for f in frames:
        s.write(frame(0x11, f)); time.sleep(0.002)
    g = xfer(frame(0x13), 1.5)
    got = [p for c, p in mm(g) if c == 0x11]
    hdr_back = [p for c, p in mm(g) if c == 0x10]
    eot = any(c == 0x13 for c, p in mm(g))
    good = hdr_back == [hdr] and got == frames and eot
    ok &= good
    print(f'{"OK " if good else "BAD"} loopback: header {len(hdr_back)}, frames {len(got)}/50 identical={got == frames}, EOT {eot}')
    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)

def dstar_header(my, sfx='TEST', ur='CQCQCQ', rpt1='DIRECT', rpt2='DIRECT'):
    """41-byte D-STAR header (flags, RPT2, RPT1, UR, MY, suffix, CRC-CCITT reflected, little-endian)"""
    f = lambda x, n: x.ljust(n)[:n].encode()
    flag = 0x40 if rpt1.strip() not in ('DIRECT', '') else 0     # via a repeater/hotspot (as the radio sets it)
    h = bytes([flag, 0, 0]) + f(rpt2, 8) + f(rpt1, 8) + f(ur, 8) + f(my, 8) + f(sfx, 4)
    crc = 0xFFFF
    for b in h:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    crc ^= 0xFFFF
    return h + bytes([crc & 0xFF, crc >> 8])

def listen(s, r, a):
    """terminal mode, mic -> host: poll status like MMDVMHost and record what the radio sends"""
    def cat(c):
        s.write((c + '\r').encode())
        for e in r.poll(0.5):
            if e[0] == 'cat':
                return e[1]
    print('term on:', (cat(f'ZW {a.force_addr.upper()},01'), cat(f'ZW {a.term_addr.upper()},01'))[1])
    t0 = time.time(); calls = []; cur = None
    while time.time() - t0 < a.listen:
        s.write(frame(0x01))
        for e in r.poll(0.25):
            if e[0] != 'mmdvm':
                continue
            c, p = e[1], e[2]
            if c == 0x10:
                cur = {'hdr': p, 'frames': [], 't': time.time()}
                f = lambda x: x.decode(errors='replace')
                print(f'{time.time() - t0:6.2f} HEADER flags {p[:3].hex()} RPT2 {f(p[3:11])!r} RPT1 {f(p[11:19])!r} '
                      f'UR {f(p[19:27])!r} MY {f(p[27:35])!r}/{f(p[35:39])!r}')
            elif c == 0x11 and cur is not None:
                cur['frames'].append(p)
            elif c == 0x13 and cur is not None:
                n = len(cur['frames']); syncs = sum(1 for fr in cur['frames'] if fr[9:12] == b'\x55\x2d\x16')
                print(f'{time.time() - t0:6.2f} EOT: {n} frames ({n * 0.02:.2f} s in {time.time() - cur["t"]:.2f} s), '
                      f'{syncs} sync frames')
                calls.append(cur); cur = None
    print('term off:', (cat(f'ZW {a.force_addr.upper()},00'), cat(f'ZW {a.term_addr.upper()},00'))[1])
    if calls:
        open(a.save, 'wb').write(b''.join(fr[:9] for fr in calls[-1]['frames']))
        print(f'saved {len(calls[-1]["frames"])} frames of the last call to {a.save}')
    return 0 if calls else 1

def hot(s, r, a):
    """hotspot mode: play a call to band A's transmitter as the host would, then record what band A receives
    (header, frames, EOT/LOST), polling status every 250 ms like MMDVMHost"""
    import subprocess
    def cat(c):
        s.write((c + '\r').encode())
        for e in r.poll(0.5):
            if e[0] == 'cat':
                return e[1]
    my, rpt1, rpt2, shown = a.my, a.rpt1, a.rpt2, a.my
    if a.pistar:
        out = subprocess.run(['ssh', '-o', 'BatchMode=yes', a.pistar,
                              'grep -m1 "^Callsign=" /etc/mmdvmhost; sed -n "/^\\[D-Star\\]/,/^\\[/p" /etc/mmdvmhost '
                              '| grep -m1 "^Module="'], capture_output=True, text=True).stdout.split()
        kv = dict(x.split('=', 1) for x in out if '=' in x)
        call, mod = kv['Callsign'].upper(), kv.get('Module', 'B')
        my, rpt1, rpt2, shown = call, call.ljust(7)[:7] + mod, call.ljust(7)[:7] + 'G', '<pi-star callsign>'
    hs_cnt = sym('hs_cnt')
    rxev = sym('hs_rxev')
    def counters():
        v = cat(f'ZR {hs_cnt.upper()},20')
        if not v or not v.startswith('ZR '):
            return v
        import struct
        d = dict(zip(['hdr', 'keyups', 'on_air', 'released', 'refused', 'key_timeout', 'aborts', 'silence'],
                     struct.unpack('<8I', bytes.fromhex(v[3:]))))
        v = cat(f'ZR {rxev.upper()},28')
        if v and v.startswith('ZR '):
            d.update(zip(['A0', 'A0_late', 'A4_hdr', 'A4_sdhdr', 'A1_end', 'A2_lost', 'hdr_dsp', 'hdr_slot', 'AF_crc',
                          'AC_nosync'], struct.unpack('<10I', bytes.fromhex(v[3:]))))
        return d
    print('RX tap:', 'off' if a.notap else 'on', cat(f'ZW 80001F7D,{"01" if a.notap else "00"}'))
    print('counters before:', counters())
    s.timeout = 0                               # non-blocking reads: poll() must not stall the 20 ms frame pacing
    t0 = time.time()
    events, mon = [], []
    def poll(t):
        for e in r.poll(t):
            if e[0] == 'mmdvm':
                events.append((time.time() - t0, e[1], e[2]))
            elif e[0] == 'cat' and e[1].startswith('ZR ') and pend:
                mon.append((time.time() - t0, pend.pop(0), e[1][3:]))
    # RF side of a key-up: 'D' = PA/TX shadow (0x63 = PA on), RXTX 1 RX / 2 TX, TX sub-state, band A PTT state
    MON = [('D', 0xC235D36C), ('RXTX', 0xC235D580), ('TXSUB', 0xC235D955), ('PTT_A', 0xC235D6C0)]
    pend = []
    def monitor():
        for name, ad in MON:
            s.write(f'ZR {ad:08X},1\r'.encode()); pend.append(name)
    if a.play:
        raw = open(a.play, 'rb').read()
        n = len(raw) // 9
        rev = lambda b: int(f'{b:08b}'[::-1], 2)
        frames = [raw[i * 9:i * 9 + 9] if a.mmdvm_order else bytes(rev(b) for b in raw[i * 9:i * 9 + 9])
                  for i in range(n)]
        print(f'TX: {n} frames ({n * 0.02:.1f} s), MY {shown} UR {a.ur} RPT1/RPT2 '
              f'{"from pi-star" if a.pistar else (rpt1, rpt2)}')
        s.write(frame(0x10, dstar_header(my, ur=a.ur, rpt1=rpt1, rpt2=rpt2)))
        # slow data per superframe (frames 1..20, 3 bytes each = ten 6-byte blocks): the message as blocks 0x40..0x43
        # of 5 characters, then 0x66 filler; scrambled with 70 4F 93 per frame (MMDVM bytes are on-air, scrambled)
        sf = bytearray(b'\x66' * 60)
        if a.msg:
            t = a.msg.ljust(20)[:20].encode()
            for k in range(4):
                sf[6 * k:6 * k + 6] = bytes([0x40 | k]) + t[5 * k:5 * k + 5]
        sd = [bytes(x ^ y for x, y in zip(sf[3 * j:3 * j + 3], (0x70, 0x4F, 0x93))) for j in range(20)]
        tp = time.time()
        for i, f in enumerate(frames):
            while time.time() < tp + i * 0.02:
                time.sleep(0.002)
            sync = b'\x55\x2d\x16' if i % 21 == 0 else sd[i % 21 - 1]
            s.write(frame(0x11, f + sync))
            if i % 12 == 0:
                s.write(frame(0x01))
            if i % 5 == 0:
                monitor()
            poll(0.001)
        s.write(frame(0x13))
        print(f'TX: sent in {time.time() - tp:.2f} s')
    end = time.time() + (a.listen or 3.0)
    k = 0
    while time.time() < end:
        s.write(frame(0x01))
        if k < 12:
            monitor()
        k += 1
        poll(0.25)
    calls, cur, txs = [], None, []
    for t, c, p in events:
        if c == 0x01 and len(p) >= 3:
            txs.append((t, p[2] & 1))
        elif c == 0x10:
            f = lambda x: x.decode(errors='replace')
            cur = {'hdr': p, 'frames': [], 't': t}
            m = lambda x: x if x.strip() in ('DIRECT', 'CQCQCQ', '') else '<call>' + x[7:]   # no callsigns printed
            print(f'{t:6.2f} RX HEADER flags {p[:3].hex()} RPT2 {m(f(p[3:11]))!r} RPT1 {m(f(p[11:19]))!r} '
                  f'UR {m(f(p[19:27]))!r} MY <{len(f(p[27:35]).strip())} chars>/{f(p[35:39])!r}')
        elif c == 0x11:
            if cur is None:
                cur = {'hdr': None, 'frames': [], 't': t}
                print(f'{t:6.2f} RX frames without a header (late entry)')
            cur['frames'].append(p)
        elif c in (0x12, 0x13) and cur is not None:
            nf = len(cur['frames']); syncs = sum(1 for fr in cur['frames'] if fr[9:12] == b'\x55\x2d\x16')
            print(f'{t:6.2f} RX {"LOST" if c == 0x12 else "EOT"}: {nf} frames ({nf * 0.02:.2f} s), {syncs} sync frames')
            calls.append(cur); cur = None
    last = {}
    for t, name, v in mon:
        if last.get(name) != v:
            print(f'{t:6.2f} {name} = {v}'); last[name] = v
    prev = None
    for t, v in txs:
        if v != prev:
            print(f'{t:6.2f} status: {"TX" if v else "idle"}'); prev = v
    print('counters after:', counters())
    if calls:
        sdf = [x[9:12] for x in calls[-1]['frames']]
        sy = [i for i, x in enumerate(sdf) if x == b'\x55\x2d\x16']
        if sy:
            data = bytearray()
            for x in sdf[sy[0] + 1:]:
                if x != b'\x55\x2d\x16':
                    data += bytes(v ^ k for v, k in zip(x, (0x70, 0x4F, 0x93)))
            msg, types = {}, {}
            for j in range(0, len(data) - 5, 6):
                b = data[j:j + 6]; types[b[0] >> 4] = types.get(b[0] >> 4, 0) + 1
                if b[0] >> 4 == 4: msg[b[0] & 3] = bytes(b[1:6])
            print('RX slow data: block types', types,
                  '; message', repr(b''.join(msg.get(k, b'?????') for k in range(4)).decode(errors='replace')) if msg else '')
        open(a.save, 'wb').write(b''.join(fr[:9] for fr in calls[-1]['frames']))
        open(a.save + '.sd', 'wb').write(b''.join(fr[9:12] for fr in calls[-1]['frames']))
        print(f'saved {len(calls[-1]["frames"])} frames of the last RX call: AMBE (MMDVM order) to {a.save}, '
              f'slow data to {a.save}.sd')
    return 0

def play(s, r, a):
    """terminal mode: play recorded D-STAR voice on band A through the radio's own D-STAR receive path"""
    import struct
    def cat(c):
        s.write((c + '\r').encode())
        for e in r.poll(0.5):
            if e[0] == 'cat':
                return e[1]
    raw = open(a.play, 'rb').read()
    n = len(raw) // 9
    rev = lambda b: int(f'{b:08b}'[::-1], 2)
    frames = [raw[i * 9:i * 9 + 9] if a.mmdvm_order else bytes(rev(b) for b in raw[i * 9:i * 9 + 9]) for i in range(n)]
    print(f'{n} frames ({n * 0.02:.1f} s), MY {a.my}')
    print('term on:', (cat(f'ZW {a.force_addr.upper()},01'), cat(f'ZW {a.term_addr.upper()},01'))[1])
    s.write(frame(0x10, dstar_header(a.my)))
    t0 = time.time()
    for i, f in enumerate(frames):
        while time.time() < t0 + i * 0.02:
            time.sleep(0.002)
        sync = b'\x55\x2d\x16' if i % 21 == 0 else b'\x16\x29\xf5'
        s.write(frame(0x11, f + sync))
        r.poll(0)
    s.write(frame(0x13))
    time.sleep(1.5)
    r.poll(0.2)
    v = cat(f'ZR {a.dsp_stat.upper()},8')
    print('term off:', (cat(f'ZW {a.force_addr.upper()},00'), cat(f'ZW {a.term_addr.upper()},00'))[1])
    seq, rd, end, und, ck = struct.unpack('<BBBBI', bytes.fromhex(v[3:]))
    print(f'call seq {seq}: frames read {rd} (mod 256, sent {n % 256}), end {end}, underruns {und}')
    return 0

def term_test(s, r, a):
    """host D-STAR call paced at 20 ms -> DSP ring; the DSP's final 0x61 report (kept by the ARM in
    mmdvm_dsp_stat: seq, rd, end, underruns, checksum) must show every frame, in order"""
    import struct
    def cat(c):
        s.write((c + '\r').encode())
        for e in r.poll(0.5):
            if e[0] == 'cat':
                return e[1]
    print('term on:', (cat(f'ZW {a.force_addr.upper()},01'), cat(f'ZW {a.term_addr.upper()},01'))[1])
    n = 100
    frames = [bytes([(i * 13 + j * 7 + 1) & 0xFF for j in range(9)]) + b'\x55\x2d\x16' for i in range(n)]
    hdr = bytes(3) + b'DIRECT  DIRECT  CQCQCQ  N0CALL  TEST' + bytes(2)
    s.write(frame(0x10, hdr))
    t0 = time.time()
    for i, f in enumerate(frames):
        while time.time() < t0 + i * 0.02:
            time.sleep(0.002)
        s.write(frame(0x11, f))
        r.poll(0)
    s.write(frame(0x13))
    time.sleep(1.0)
    r.poll(0.2)
    v = cat(f'ZR {a.dsp_stat.upper()},8')
    print('term off:', (cat(f'ZW {a.force_addr.upper()},00'), cat(f'ZW {a.term_addr.upper()},00'))[1])
    seq, rd, end, und, ck_dsp = struct.unpack('<BBBBI', bytes.fromhex(v[3:]))
    ck = 0
    for f in frames:
        for b in f[:9]:
            ck = (ck * 31 + b) & 0xFFFFFFFF
    print(f'call seq {seq}: frames read {rd}/{n % 256}, end {end}, underruns {und}, '
          f'checksum {"match" if ck_dsp == ck else "MISMATCH"}')
    good = rd == n % 256 and end == 1 and ck_dsp == ck
    print('PASS' if good else 'FAIL')
    return 0 if good else 1

if __name__ == '__main__':
    main()
