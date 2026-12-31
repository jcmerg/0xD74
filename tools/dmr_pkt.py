#!/usr/bin/env python3
"""Extract DMR-hook packets from a TH-D74 USB audio capture (or hook_sim output).

  dmr_pkt.py capture.wav [frames.bin]

Prints status packets and voice-frame counts; writes voice frames as records
<burst:u8><frame:u8><fr:96 bytes of 0/1> for src/test/ambe_file (xombe decoder).
"""
import struct
import sys

import numpy as np
from scipy.io import wavfile

AMP = 12000
PRE = 0x5DA17E36
NB = 208


def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def main():
    fs, x = wavfile.read(sys.argv[1])
    x = x.astype(np.int32)
    is_bit = (np.abs(x) == AMP)
    bits = (x > 0).astype(np.uint8)
    pre = np.array([(PRE >> (31 - i)) & 1 for i in range(32)], np.uint8)
    # candidate starts: 32 consecutive exact-amplitude samples matching the preamble
    n = len(x) - NB
    ok = 0
    bad = 0
    frames = []
    txtail = {}
    txwatch = {}
    vtap = []
    rxtap = []
    xtap = []
    status = []
    clocks = []
    voc4 = []
    voc5 = []
    diag = []
    spkg = []
    probe = []
    prof = []
    lcs = []
    armdbg = []
    hwsnap = []
    ysf = []
    ysfcall = []
    ysfstage = []
    ysfvoice = []
    txdump = {}
    i = 0
    while i < n:
        if is_bit[i] and bits[i] == pre[0] and is_bit[i:i + 32].all() and (bits[i:i + 32] == pre).all():
            seg = bits[i:i + NB]
            if not is_bit[i:i + NB].all():
                bad += 1; i += 1; continue
            by = np.packbits(seg).tobytes()
            if crc16(by[4:24]) != struct.unpack('>H', by[24:26])[0]:
                bad += 1; i += 1; continue
            ok += 1
            typ, burst = by[4] >> 4, by[4] & 15
            frame = by[5] >> 4
            seqn = struct.unpack('>H', by[6:8])[0]
            payload, extra = by[8:20], struct.unpack('>I', by[20:24])[0]
            if typ == 1:
                ysfcall.append((i / fs, payload, extra))
            elif typ == 2:
                sv, vb, avg = struct.unpack('>III', payload)
                status.append((i / fs, seqn, sv, vb, avg, extra))
            elif typ == 4:
                voc4.append((i / fs,) + struct.unpack('>III', payload) + (extra,))
            elif typ == 5:
                voc5.append((i / fs,) + struct.unpack('>III', payload) + (extra,))
            elif typ in (8, 9, 10):
                probe.append((i / fs, typ) + struct.unpack('>III', payload) + (extra,))
            elif typ == 0:
                w4 = struct.unpack('>III', payload) + (extra,)
                if (w4[0] >> 24) == 0xAD:
                    xtap.append(((w4[0] >> 16) & 0xFF, w4[0] & 0xFFFF, struct.pack('>II', *w4[1:3])[:7]))
                elif (w4[0] >> 24) == 0xAE:
                    rxtap.append((i / fs, w4[0], w4[1:]))
                elif (w4[0] >> 24) == 0xAC:
                    vtap.append((i / fs, (w4[0] >> 16) & 0xFF, w4[0] & 0xFFFF, struct.pack('>III', *w4[1:])[:9]))
                elif (w4[0] >> 24) in (0xAA, 0xAB):
                    txwatch.setdefault(((w4[0] >> 16) & 0xFF), {}).setdefault(w4[0] >> 24, {})[w4[0] & 0xFFFF] = w4[1:]
                elif (w4[0] >> 24) in (0xA7, 0xA8, 0xA9):
                    txtail.setdefault(((w4[0] >> 16) & 0xFF), {}).setdefault(w4[0] >> 24, {})[w4[0] & 0xFFFF] = w4[1:]
                elif (w4[0] >> 24) == 0xA6:
                    txdump.setdefault((w4[0] >> 16) & 0xFF, {})[w4[0] & 0xFFFF] = w4[1:]
                elif (w4[0] >> 24) == 0xA5:
                    hwsnap.append((i / fs, w4[0] & 0xFF) + w4[1:])
                else:
                    armdbg.append((i / fs,) + w4)
            elif typ in (14, 15):
                lcs.append((i / fs, typ) + struct.unpack('>III', payload) + (extra,))
            elif typ in (10, 11, 12, 13):
                prof.append((i / fs, typ) + struct.unpack('>III', payload) + (extra,))
            elif typ == 7:
                spkg.append((i / fs,) + struct.unpack('>III', payload))
                ysfvoice.append((i / fs, (extra & 0xFFFF) * 16, extra >> 16))
            elif typ == 6:
                ysf.append((i / fs,) + struct.unpack('>III', payload) + (extra,))
            elif typ == 3:
                ticks, sd, nf = struct.unpack('>III', payload)
                clocks.append((i / fs, ticks, sd, nf))
                ysfstage.append((i / fs, 'fich', (extra & 0xFFFF) * 16, 'dch', (extra >> 16) * 16))
            i += NB
            continue
        i += 1
    print(f'{sys.argv[1]}: packets ok {ok}, crc/partial fail {bad}; voice frames {len(frames)}, status {len(status)}')
    # D-STAR voice-frame tap (0xAC): 9 bytes per 20 ms frame -> <capture>_dstar<N>.bin (missing frames = zeros)
    for txn in sorted(set(v[1] for v in vtap)):
        fr = {sq: b for t, n, sq, b in vtap if n == txn}
        lo, hi = min(fr), max(fr)
        fn = sys.argv[1].rsplit('.', 1)[0] + f'_dstar{txn}.bin'
        open(fn, 'wb').write(b''.join(fr.get(k, bytes(9)) for k in range(lo, hi + 1)))
        print(f'  D-STAR voice tap: transmission {txn}: frames {len(fr)} of {hi - lo + 1} -> {fn}')
    # received DMR voice frames in the first 4 s after our TX (0xAE) -> <capture>_rxtap.bin: records of
    # <band:u8><frame:u8><pushed:u8><dt_ms:u16 BE><fr: 96 bytes 0/1>
    if rxtap:
        out = bytearray()
        for t, h, w in rxtap:
            band, frame, pushed, dt = (h >> 23) & 1, (h >> 21) & 3, (h >> 20) & 1, (h >> 8) & 0xFFF
            out += bytes([band, frame, pushed]) + struct.pack('>H', dt)
            out += bytes((w[k >> 5] >> (31 - (k & 31))) & 1 for k in range(96))
        fn = sys.argv[1].rsplit('.', 1)[0] + '_rxtap.bin'
        open(fn, 'wb').write(bytes(out))
        print(f'  RX tap: {len(rxtap)} frames after own TX -> {fn}')
    # transmitted AMBE+2 frames (0xAD, 49 bits in 7 bytes) -> <capture>_ambe49_<N>.bin (one char per bit; missing = zeros)
    for txn in sorted(set(v[0] for v in xtap)):
        fr = {sq: b for n, sq, b in xtap if n == txn}
        lo, hi = min(fr), max(fr)
        out = bytearray()
        for k in range(lo, hi + 1):
            b = fr.get(k)
            out += bytes(((b[i >> 3] >> (7 - (i & 7))) & 1) for i in range(49)) if b else bytes(49)
        fn = sys.argv[1].rsplit('.', 1)[0] + f'_ambe49_{txn}.bin'
        open(fn, 'wb').write(bytes(out))
        print(f'  AMBE+2 tap: transmission {txn}: frames {len(fr)} of {hi - lo + 1} -> {fn}')
    # TX watch (0xAA events: block|index<<16, old, new; 0xAB summary): DSP words at 0x11826000 changing late in a TX
    for txn, d in sorted(txwatch.items()):
        sm = d.get(0xAB, {}).get(0)
        tot, lnz, nev = sm if sm else (-1, -1, -1)
        rel = (nev >> 16) - 1 if sm and (nev >> 16) else None; nev &= 0xFFFF
        print(f'  TX watch: transmission {txn}: total blocks {tot}, last non-zero stock block {lnz} ({(lnz - tot) * 0.5:+.1f} ms), '
              f'release flag 0x118280CE at {"never" if rel is None else f"{(rel - tot) * 0.5:+.1f} ms"}, events {nev} (got {len(d.get(0xAA, {}))})')
        for k in sorted(d.get(0xAA, {})):
            bi, old, new = d[0xAA][k]
            blk, idx = bi & 0xFFFF, bi >> 16
            print(f'      {(blk - tot) * 0.5:+8.1f} ms  0x{0x11827800 + 4 * idx:08x}: {old:#010x} -> {new:#010x}')
    # TX tail rings (0xA7 samples @24 kHz, 2 packets/block; 0xA8 state words; 0xA9 block count) -> _txtail<N>.npz
    for txn, d in sorted(txtail.items()):
        s7 = d.get(0xA7, {}); s8 = d.get(0xA8, {}); s9 = d.get(0xA9, {})
        nv = s9[0][1] if s9 else (max(s7) // 2 + 1 if s7 else 0)
        y = np.zeros(nv * 12, np.int16); have = np.zeros(nv, bool)
        for k, w in s7.items():
            for j, v in enumerate(w):
                if 6 * k + 2 * j + 1 < len(y):
                    y[6 * k + 2 * j] = np.array(v >> 16, np.uint16).astype(np.int16)
                    y[6 * k + 2 * j + 1] = np.array(v & 0xFFFF, np.uint16).astype(np.int16)
            if k // 2 < nv: have[k // 2] = True
        st = np.zeros(nv, np.uint32)
        for j, w in s8.items():
            for m, v in enumerate(w):
                if 3 * j + m < nv: st[3 * j + m] = v
        fn = sys.argv[1].rsplit('.', 1)[0] + f'_txtail{txn}.npz'
        np.savez(fn, y=y, st=st, have=have, total=(s9[0][0] if s9 else -1), cyc=(s9[0][2] if s9 else -1))
        print(f'  TX tail: transmission {txn}, sample pkts {len(s7)}, state pkts {len(s8)}, total blocks {s9[0][0] if s9 else "?"}, ring {nv} -> {fn}')
    # TX waveform dumps (type 0 / 0xA6): 6 int16 per packet -> <capture>_txdump<N>.npy (missing packets = 0)
    for txn, pk in sorted(txdump.items()):
        npk = max(pk) + 1
        y = np.zeros(npk * 6, np.int16)
        for k, w in pk.items():
            for j, v in enumerate(w):
                y[6 * k + 2 * j] = np.array(v >> 16, np.uint16).astype(np.int16)
                y[6 * k + 2 * j + 1] = np.array(v & 0xFFFF, np.uint16).astype(np.int16)
        fn = sys.argv[1].rsplit('.', 1)[0] + f'_txdump{txn}.npy'
        np.save(fn, y)
        print(f'  TX dump: transmission {txn}, {len(pk)}/{npk} packets, {len(y)} samples -> {fn}')
    for t, s, sv, vb, avg, mx in status[:4] + (status[-3:] if len(status) > 4 else []):
        print(f'  status @{t:7.2f}s seq {s}: voice syncs {sv}, voice bursts {vb}, cycles/block avg {avg} max {mx}')
    for t, ticks, sd, nf in clocks[:3]:
        print(f'  clock  @{t:7.2f}s: TSC ticks per 1000 blocks (0.5 s) = {ticks} -> {ticks*2/1e6:.2f} MHz; data syncs {sd}, frames {nf}')
    for t, fi, fp, ur, pc in voc4[-2:]:
        print(f'  vocoder @{t:7.2f}s: frames in {fi}, prepared {fp}, underruns {ur}, max decode-stage cycles {pc}')
    for t, e2, fs_, st, sc in voc5[-2:]:
        print(f'  vocoder @{t:7.2f}s: errs2 sum {e2}, silent frames {fs_}, private stack used {st} bytes, max setup-stage cycles {sc}')
    for m194, m195, l2, l1 in diag[:1]:
        print(f'  cache: MAR194(0xC2xxxxxx)={m194:#x} MAR195(0xC3xxxxxx)={m195:#x} L2CFG={l2:#x} L1DCFG={l1 >> 16:#x} L1PCFG={l1 & 0xffff:#x}')
    for t, g, ea, ed in spkg:
        if g or ea or ed: print(f'  speaker @{t:7.2f}s: volume gain {g/65536:.4f} (AF rms {ea/4.9:.0f}, detect rms {ed/4.9:.0f})')
    for t, typ, a, b, c, ex in probe[-4:]:
        if typ == 8:
            print(f'  band A @{t:7.2f}s: syncs voice {a} data {b}, voice bursts {c} | owner {"-AB"[ex & 15]} presentA {(ex >> 4) & 1} presentB {(ex >> 5) & 1}')
        elif typ == 9:
            print(f'  band B @{t:7.2f}s: syncs voice {a} data {b}, voice bursts {c} | polarity A {"-" if (ex >> 16) & 1 else "+"} B {"-" if (ex >> 17) & 1 else "+"}, flips A {ex & 255} B {(ex >> 8) & 255}')
    for t, typ, a, b, c, ex in prof[-8:]:
        name = {10: 'avg cycles/block', 11: 'max cycles     ', 12: 'worst burst decode', 13: 'vocoder stages'}[typ]
        if typ == 12:
            print(f'  profile @{t:7.2f}s {name}: band A {a}, band B {b} | blocks skipped (idle) A {c} B {ex}')
        elif typ == 13:
            print(f'  profile @{t:7.2f}s {name}: dec1(ECC) {a}, dec2(params) {b}, dec3(enhance) {c}, setup {ex}')
        else:
            print(f'  profile @{t:7.2f}s {name}: rx A {a}, rx B {b}, vocoder {c}, txpack {ex}')
    for t, typ, src, dst, info, cnt in lcs[-4:]:
        if typ == 14 and (cnt >> 16):
            print(f'  caller-ID announcements sent to ARM: {(cnt >> 16) & 0xFF}, deferred (mailbox busy): {cnt >> 24}')
        cnt &= 0xFFFF
        if cnt:
            fl = info & 0x3F
            print(f'  LC band {"AB"[typ - 14]} @{t:7.2f}s: {"group TG" if fl == 0 else "private to" if fl == 3 else f"FLCO {fl}"} {dst} from {src} '
                  f'({"header" if info >> 16 == 1 else "terminator"}), {cnt} LCs')
    for t, calls, posts, b3, scr in armdbg[-2:]:
        if calls == 0xFFFFFFFF:
            print(f'  ARM debug @{t:7.2f}s: no record (word0 {posts:#x}) - ARM handler not run yet')
        else:
            print(f'  ARM debug @{t:7.2f}s: handler calls {calls & 0xFFFF}, pop-ups {posts}, post ret {b3 & 255}, '
                  f'gate {(b3 >> 8) & 255}, popup flag {(b3 >> 16) & 255}, task state {b3 >> 24} | widget type {scr & 255} '
                  f'cols {(scr >> 8) & 255}, layout A {(scr >> 16) & 255} B {scr >> 24}, disp mode {(calls >> 16) & 255} sel {calls >> 24}')
    for t, sy, ok, bad, ex in ysf[-2:]:
        print(f'  YSF @{t:7.2f}s: syncs A {sy & 0xFFFF} B {sy >> 16}, FICH ok A {ok & 0xFFFF} B {ok >> 16}, '
              f'FICH bad A {bad & 0xFFFF} B {bad >> 16}, voice frames {ex & 0xFFFF}, flywheel frames {ex >> 16}')
    if ysfstage and ysfvoice:
        t, _, f, _, d = ysfstage[-1]
        print(f'  YSF decode stages @{t:7.2f}s: worst cycles FICH {f}, DCH {d}, voice {ysfvoice[-1][1]}; '
              f'caller-ID messages sent {ysfvoice[-1][2]}')
    seen_calls = []
    for t, pl, ex in ysfcall:
        k = (pl[:10], pl[11])
        if k not in seen_calls:
            seen_calls.append(k)
            print(f'  YSF call @{t:7.2f}s: source "{pl[:10].decode("latin1").rstrip()}" band {"AB"[pl[10] & 1]} DG-ID {pl[11]} '
                  f'(FI {ex & 0xFF} DT {(ex >> 8) & 0xFF} FN {(ex >> 16) & 0xFF}, callsign blocks ok {ex >> 24})')
    # caller-ID state (type 15 extra) and ARM end-message diag (type 0 / 0xA5000003, 2nd word)
    prev = None
    for t, typ, src, dst, info, cnt in lcs:
        if typ != 15: continue
        st = (f'pending {(cnt >> 8) & 1} shown {(cnt >> 9) & 1} cmd 0x{0x5A + ((cnt >> 10) & 3):02X} '
              f'ipc_quiet {(cnt >> 16) & 255} stock msgs/2s ~{(cnt >> 24) * 16}')
        if st != prev:
            print(f'  caller-ID state @{t:7.2f}s: {st}')
            prev = st
    prev = None
    al_last = {}
    for t, k, a, b, c in hwsnap:
        if k == 0xF0:   # debug build -DDBG_USB_SPK: speaker hand-over d74_process -> d74_txpack
            print(f'  spk hand-over @{t:7.2f}s: txpack calls {a}, blocks with 0 packs {b & 0xFFFF} / >1 packs {b >> 16}, '
                  f'voice blocks lost {c & 0xFFFF}, packs without voice {c >> 16}')
        if k == 0xD0:   # debug build -DDBG_DMA: packs that came after the DMA had started reading their half
            print(f'  dma @{t:7.2f}s: late packs {a} of {c}, worst {b} samples already played')
        if k == 0xE0 and a & 0xFFFF:   # speech AGC (menu 650): open frames' gain in this status window
            s16 = lambda v: v - 65536 if v >= 32768 else v
            print(f'  AGC @{t:7.2f}s: frames open {a & 0xFFFF} shut {a >> 16}, gain mean {s16(b & 0xFFFF) / 10:+.1f} dB '
                  f'min {s16(c & 0xFFFF) / 10:+.1f} max {s16(b >> 16) / 10:+.1f}, level mean {s16(c >> 16) / 10:.1f} dB')
        if k == 0xE1 and (a or b or c):
            h = [(w >> s) & 0x3FF for w in (a, b, c) for s in (0, 10, 20)]
            print(f'  AGC hist @{t:7.2f}s: ' + ' '.join(f'{lo:+d}..{lo + 6:+d}:{n}' for lo, n in zip(range(-12, 42, 6), h)))
        if k == 0xD2:
            print(f'  dma @{t:7.2f}s: late packs whose half did not hold their samples yet (clicks): {a}')
        if k == 0xD1:
            print(f'  dma @{t:7.2f}s: d74_process start -> pack {a / 278.4092:.0f}..{b / 278.4092:.0f} us, '
                  f'prefills skipped (DMA already in the half) {c} since boot')
        if k == 0xF1:   # debug build -DDBG_USB_SPK: interval between d74_process calls (nominal 139205 TSC = 0.5 ms)
            print(f'  block interval @{t:7.2f}s: max {a / 278409.2:.3f} ms, min {b / 278409.2:.3f} ms, '
                  f'late >0.75 ms {c & 0xFFFF}, >1.5 ms {c >> 16}')
        if k in (12, 13, 14) and (a or b or c):
            print(f'  UR scan @{t:7.2f}s ({k - 11}): ' + ' '.join(f'{v & 0x0FFFFFFF if k == 14 and v == c else v:#010x}' for v in (a, b, c) if v))
        if k == 7 and (b or c):   # P25 TX: worst IMBE stage cycles
            print(f'  P25 IMBE @{t:7.2f}s: worst cycles, quantize {(b & 0xFFFF) * 16}, history update {(c >> 16) * 16}')
        if k == 8 and a:
            print(f'  TX voice FIFO @{t:7.2f}s: frames {a}, underruns {b}, oldest-frame drops {c & 0xFFFF}')
        if (0x50 <= k <= 0x53 or 0x58 <= k <= 0x5B) and (a or b or c):   # direct TX encoder: cycles per step by stage
            names = ['idle', 'acf_u', 'acf_lags', 'perr', 'push_end', 'an1s', 'an1v', 'an2s', 'an2v', 'voice', 'wtab',
                     'spec1', 'spec2', 'refine', 'vm1', 'vm2', 'vend', 'bg', 'target', 'quant', 'emit', 'model', '-', '-']
            i0 = (k & 7) * 6
            vals = [(a >> 16) * 16, (a & 0xFFFF) * 16, (b >> 16) * 16, (b & 0xFFFF) * 16, (c >> 16) * 16, (c & 0xFFFF) * 16]
            print(f'  xe @{t:7.2f}s: {"worst" if k < 0x58 else "average"} cycles: '
                  + ', '.join(f'{names[i0 + j]} {v}' for j, v in enumerate(vals) if names[i0 + j] != '-'))
        if 0x60 <= k <= 0x6F and b:   # debug build -DXOMBE_OD_PROF: encoder kernel cycles (cumulative)
            kn = ['acf_u', 'perr_part', 'push_end', 'spectrum(base)', 'bin_power', 'vad_half', 'a2_emit_bits',
                  'voice_spectrum', 'refine_part', 'a2_emit_quant', 'vmetric_part', 'a2_voicing_end',
                  'background', 'a2_emit_targets', 'push_input', 'wtab_part'][k - 0x60]
            print(f'  xe kernel @{t:7.2f}s: {kn:24s} avg {a * 16 / b:9.0f} cycles, calls {b}')
        if 0x74 <= k <= 0x77 and b:   # -DXOMBE_OD_PROF: pitch_track's parts (enc/pitch.c)
            kn = ['track: argmin E2', 'track: argmin E1 + cost', 'track: backward', 'track: halving check'][k - 0x74]
            print(f'  xe kernel @{t:7.2f}s: {kn:24s} avg {a * 16 / b:9.0f} cycles, calls {b}')
        if k == 0x70:   # debug build -DDBG_XEBENCH: cache config and DDR read timing
            print(f'  mem @{t:7.2f}s: L1DCFG {a:#x} L1PCFG {b:#x}, DDR 4 KB cold {c} cycles')
        if k == 0x71:
            print(f'  mem @{t:7.2f}s: DDR warm 4 KB {a}, 16 KB {b}, 32 KB {c} cycles')
        if k == 0x72:
            print(f'  mem @{t:7.2f}s: L2 4 KB {a} cycles')
        if k == 0x56 and a:
            print(f'  xe @{t:7.2f}s: frames {a}, input frames dropped {b}, most steps a frame {c}')
        if k == 0x8F:   # measurement build: why a receiver stands still
            print(f'  state @{t:7.2f}s: DSP up {a / 2000:.0f} s, asleep {(b & 0xFFFF) / 40:.0f} % of the last 2 s (now {b >> 16 & 1}, receivers held {b >> 17 & 1}), '
                  f'squelched A {(c & 0xFFFF) / 40:.0f} % B {(c >> 16) / 40:.0f} %')
        if 0x80 <= k <= 0x8A and c and t == max(h[0] for h in hwsnap if h[1] == k):   # measurement build (make dsp FECBENCH=1)
            kn = ['YSF soft FICH', 'YSF soft header', 'YSF hard FICH (old)', 'YSF hard header (old)', 'YSF frame: slice + soft bits',
                  'P25 RS, 6 wrong', 'P25 RS, 4 erased + 4 wrong', 'P25 RS, clean', 'DMR BPTC, clean', 'DMR BPTC, errors',
                  'DMR embedded LC'][k - 0x80]
            print(f'  fec @{t:7.2f}s: {kn:28s} last {a:6d} worst {b:6d} cycles of 139205, runs {c >> 8}')
        if k == 0x40:   # debug build -DDBG_PROF
            print(f'  prof @{t:7.2f}s mean cycles: inj_update {a}, ann_poll {b}, tail {c}')
        if k == 0x41:
            print(f'  prof @{t:7.2f}s max cycles : inj_update {a}, ann_poll {b}, tail {c}')
        if k == 0x42:
            print(f'  prof @{t:7.2f}s head mean {a} max {b}; whole d74_process max {c}')
        if k == 0x1C:
            h = [v >> sh & 0xFFFF for v in (a, b, c) for sh in (0, 16)]
            print(f'  TX hook @{t:7.2f}s: before the encoder steps, calls by 20k buckets: {h}')
        if k == 0x1D:
            print(f'  TX hook @{t:7.2f}s: calls over 130k: {a} from the encoder steps, {b} from before them; '
                  f'worst call at TX block {c & 0xFFFF}, stock generator {(c >> 16) * 16} cycles of it')
        if k == 0x1A:   # debug build -DDBG_TXCYC: TX hook calls vs time in the last digital call
            el = b * 16 / 139205.0 if b else 0
            print(f'  TX slip @{t:7.2f}s: last call {a} TX hook calls in {el:.1f} blocks of time '
                  f'(slip {el - a:+.1f}); longest gap {c * 16} cycles')
        if k == 0x16:   # debug build -DDBG_TXCYC: late intervals by cause
            print(f'  TX hook @{t:7.2f}s: late intervals after a long TX call {a & 0xFFFF}, after a long RX block {a >> 16}, '
                  f'other {b}; RX block worst at a late interval {c} cycles')
        if k == 0x17:   # debug build -DDBG_TXCYC: the worst call's encoder steps
            xn = ['idle', 'acf_u', 'acf_lags', 'perr', 'push_end', 'an1s', 'an1v', 'an2s', 'an2v', 'voice', 'wtab',
                  'spec1', 'spec2', 'refine', 'vm1', 'vm2', 'vend', 'bg', 'target', 'quant', 'emit', 'model', '-', '-']
            n = a & 0xFF
            ks = [xn[(b >> (8 * i)) & 0xFF] if ((b >> (8 * i)) & 0xFF) < 24 else '?' for i in range(min(n, 4))]
            how = ', '.join(w for bit, w in ((1, 'first step forced'), (2, 'first step of its kind this key-up'))
                            if (a >> 24) & bit) or 'scheduled'
            print(f'  TX hook @{t:7.2f}s: worst call: {n} encoder steps {ks}, key-up {(a >> 8) & 0xFFFF}, {how}; '
                  f'longest step {xn[c >> 24] if (c >> 24) < 24 else "?"} {c & 0xFFFFFF} cycles')
        if k == 0x1E:
            st = ['off', 'wake', 'drop', 'listen', 'permit', 'key', 'rewake', 'fail', 'talk']
            arm = 'no ARM status' if b == 0xFFFFFFFF else (f'ARM: PTT released {b & 0xFF}, DV sub {(b >> 8) & 0xFF}, '
                                                            f'PTT state {(b >> 16) & 0xFF}, DSP-control state {b >> 24}')
            print(f'  walk @{t:7.2f}s: state {st[a & 0xFF] if (a & 0xFF) < 9 else a & 0xFF}, try {(a >> 8) & 0xFF}, '
                  f'DROP requests {a >> 16}; {arm}; ARM drops {c & 0xFF} keys {(c >> 8) & 0xFF} fails {(c >> 16) & 0xFF} '
                  f'releases {c >> 24}')
        if k == 0x60:   # debug build -DDBG_ANN
            print(f'  ann @{t:7.2f}s: cmd {a >> 24:#04x} band {(a >> 16) & 0xFF} ts {(a >> 8) & 0xFF} flco {a & 0xFF} '
                  f'src {b} dst {c}')
        if k == 0x62:   # debug build -DDBG_CRASH: the record the last run left
            print(f'  crash rec @{t:7.2f}s: boot #{a}, RX hook last alive at {b & 0xFFFFFF} ms (key-ups {b >> 24}), '
                  f'TX hook last alive at {c} ms')
        if k == 0x63:
            names = {1: 'key-up (kind, walk)', 3: 'caller-ID msg (cmd, src)', 4: 'RX block over budget (cyc, blk)',
                     5: 'TX call over budget (cyc, TX blk)'}
            print(f'  crash rec @{t:7.2f}s: #{a >> 24:2d} {a & 0xFFFFFF:8d} ms  {names.get(b >> 24, b >> 24)}: '
                  f'{b & 0xFFFFFF:#x} / {c}')
        if k == 0x64:   # DBG_CRASH: the ARM's trail (src/arm/walk.c arm_trail), oldest first
            an = {1: 'TX on (band | dig<<8, trim Hz)', 2: 'TX off', 3: 'trim stored (-, Hz)', 4: 'PTT injected (state, walk_cnt)',
                  5: 'caller-ID msg (cmd, src)', 7: 'beep (id, -)', 8: 'walk req (op|held<<8|tx<<9|idle<<10, SM1)'}
            if b:
                print(f'  arm trail @{t:7.2f}s: #{a & 0xFF:2d} of {a >> 8}: {an.get(b >> 24, b >> 24)}: {b & 0xFFFFFF:#x} / {c:#x}')
        if k == 0x65:
            print(f'  arm trail @{t:7.2f}s: magic {a:#x}, ARM DSP-message handler calls {b}, copied at {c} ms')
        if k == 0x61:   # debug build -DDBG_ANN
            print(f'  ann @{t:7.2f}s: other-slot LCs held back {a}, messages sent {b}, shown {c & 0xFF} band {c >> 8}')
        if k == 0x1F:
            print(f'  walk @{t:7.2f}s: ARM bands: PTT state A {a & 0xFF} B {(a >> 8) & 0xFF}, '
                  f'DV sub A {(a >> 16) & 0xFF} B {a >> 24}')
        if k == 0x20:
            print(f'  NXDN @{t:7.2f}s: syncs A {a & 0xFFFF} B {a >> 16}, LICH ok A {b & 0xFFFF} B {b >> 16}, '
                  f'SACCH ok {c & 0xFFFF}, voice frames {c >> 16}')
        if k == 0x21:
            print(f'  NXDN @{t:7.2f}s: last call {a & 0xFFFF} -> {a >> 16}, FACCH ok {b & 0xFFFF} bad {b >> 16}, '
                  f'worst decode stage {c * 16} cycles')
        if k == 0x23:
            print(f'  POCSAG @{t:7.2f}s: syncs A {a & 0xFFFF} B {a >> 16}, codewords {b & 0xFFFF} '
                  f'(uncorrectable {b >> 16}), pages {c & 0xFFFF}, dropped {(c >> 16) & 0xFF}, chunks sent {c >> 24}')
        if k == 0x24:
            print(f'  M17 @{t:7.2f}s: syncs A {a & 0xFFFF} B {a >> 16}, LSF ok {b & 0xFFFF}, LICH ok {b >> 16}, '
                  + (f'Codec2 frames in {c & 0xFFFF} decoded {c >> 16}' if c != 0xFFFFFFFF else 'no Codec2'))
        if k == 0x25:
            print(f'  M17 @{t:7.2f}s: Codec2 underruns {a & 0xFFFF} drops {a >> 16}, worst M17 decode stage {b * 16} cycles, '
                  f'speaker {"Codec2" if c else "AMBE"}')
        if k == 0x26:
            c2w = [a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16, c & 0xFFFF, c >> 16]
        if k == 0x27:
            c2w = (c2w if 'c2w' in dir() else [0] * 6) + [a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16]
            names = ['unpack', 'lsp2lpc', 'amp-a', 'amp-b', 'amp-c', 'amp-d', 'phase', 'postf', 'bins/ola', 'idft']
            print(f'  M17 @{t:7.2f}s: Codec2 worst cycles ' + ', '.join(f'{n} {v * 16}' for n, v in zip(names, c2w))
                  + f'; mean {(c & 0xFFFF) * 16}, stages run {c >> 16}')
        if k == 0x28:
            cpm = [a, b, c]
        if k == 0x29:
            cpm = (cpm if 'cpm' in dir() else [0, 0, 0]) + [a, b]
            voc = c - sum(cpm)
            print(f'  profile @{t:7.2f}s mean cycles/block: front end {cpm[0]}, YSF {cpm[1]}, M17 {cpm[2]}, NXDN {cpm[3]}, '
                  f'POCSAG {cpm[4]}, voice + rest {voc}, total {c}')
        if k == 0x2A:
            print(f'  profile @{t:7.2f}s worst block: front end {(a & 0xFFFF) * 16}, YSF {(a >> 16) * 16}, M17 {(b & 0xFFFF) * 16}, '
                  f'NXDN {(b >> 16) * 16}, POCSAG {(c & 0xFFFF) * 16}, total {(c >> 16) * 16}')
        if k in (0x2B, 0x2C):
            print(f'  M17 {"AB"[k - 0x2B]} @{t:7.2f}s: str {a & 0xFFFF} drop {a >> 16}, LICH bad {b & 0xFFFF}, end {b >> 16}, '
                  f'fly {c & 0xFFF} late {(c >> 12) & 0xFF}, stage {(c >> 20) & 7} ready {(c >> 23) & 1} active {(c >> 24) & 1} '
                  f'in_call {(c >> 25) & 1} fly_ok {(c >> 26) & 1}, call band {((c >> 27) & 3) - 1}, call changes {c >> 29}')
        if k == 0x2D:
            print(f'  M17 TX @{t:7.2f}s: encoded {a & 0xFFFF} dropped {a >> 16}, queue empty {b & 0xFFFF}, M17 frames sent {b >> 16}, '
                  f'mic source {["tx in", "0x11827370", "0x11827390"][c & 15] if (c & 15) < 3 else c & 15} gain code {(c >> 4) & 15}, tx kind {(c >> 8) & 15}')
        if k == 0x18:
            print(f'  TX hook @{t:7.2f}s: worst call {a} cycles, calls >100k {b & 0xFFFF}, late intervals {b >> 16}, worst interval {c} cycles')
        if k == 0x1A:
            w = [(v >> s & 0xFFFF) * 16 for v in (a, b, c) for s in (0, 16)]
            print(f'  xc parts @{t:7.2f}s: phase 0 parts 0-2 {w[0]} {w[1]} {w[2]}, phase 1 parts 0-2 {w[3]} {w[4]} {w[5]}')
        if k == 0x1B:
            w = [(v >> s & 0xFFFF) * 16 for v in (a, b, c) for s in (0, 16)]
            print(f'  xc parts @{t:7.2f}s: phase 1 parts 3-7 {w[0]} {w[1]} {w[2]} {w[3]} {w[4]}')
        if k == 0x19:
            print(f'  TX hook @{t:7.2f}s: calls {a}; worst call: {b} cycles before the encoder steps, {c} in them')
        if k == 0x2E:
            print(f'  M17 TX @{t:7.2f}s: mic peak (x32768) tx in {a}, 0x11827370 {b}, 0x11827390 {c}')
        if k == 0x30:
            names = ['auto', 'DMR', 'YSF', 'NXDN', 'M17', 'D-STAR', 'FM']
            ma, mb = a & 0xFF, (a >> 8) & 0xFF
            print(f'  RX modes @{t:7.2f}s: A {names[ma] if ma < 7 else ma}, B {names[mb] if mb < 7 else mb}, '
                  f'stock D-STAR {"on" if (a >> 16) & 1 else "off"}, stock audio {"MUTED" if (a >> 17) & 1 else "open"} '
                  f'(mutes {(a >> 18) & 0x3F}), changes {a >> 24}; D-STAR decoder calls run {b}, skipped {c}')
        if k == 0x2F:
            print(f'  M17 TX @{t:7.2f}s: encoder worst cycles fft {(a & 0xFFFF) * 16}, pitch {(a >> 16) * 16}, refine {(b & 0xFFFF) * 16}, '
                  f'amps+voicing {(b >> 16) * 16}, lsp {(c & 0xFFFF) * 16}, pack {(c >> 16) * 16}')
        if k == 0x22:
            print(f'  RX switches @{t:7.2f}s: NXDN {"on" if a & 1 else "OFF"}, POCSAG {"on" if a & 2 else "OFF"}, M17 {"on" if a & 4 else "OFF"}')
        if k == 17:
            if a != al_last.get(17):
                print(f'  slot align @{t:7.2f}s: key-up DMR start at {a / 1000:.3f} s since DSP boot')
            al_last[17] = a
        if k == 16:
            if (a, b) != al_last.get(16):
                mode = a & 0xF; age = 'none' if b == 0xFFFFFFFF else f'{b} ms ago'
                names = ["wake-up (idle)", "downlink-phased", "full wake (DMR mode)", "own-phased (quick re-key)"]
                print(f'  slot align @{t:7.2f}s: {names[mode & 3]} (calib #{(a >> 4) & 0xF}), wake {(a >> 8) & 0xFF} CSBKs, pre/shift {a >> 16} syms; '
                      f'{"own TX ended" if mode == 3 else "downlink last heard"} {age}; TACT ok {c & 0xFFFF} bad {c >> 16}')
            al_last[16] = (a, b)
        if k == 6 and a:
            hb = c >> 16
            print(f'  TX end @{t:7.2f}s: PTT release seen at block {a} of {b} -> {(b - a) * 0.5:.1f} ms before TX end; after it: {c & 0xFF} units (30 ms), '
                  f'{(c >> 8) & 0xFF} bursts; end flag handed back {"never" if hb == 0xFFFF else f"after {hb * 0.5:.1f} ms"}')
    for t, k, a, b, c in hwsnap:
        if k != 3: continue
        st = (f'end msgs {b & 255}, popup flag {(b >> 8) & 255}, screen A 0x{(b >> 16) & 255:02x}, '
              f'popup_len {b >> 24}' + (f', erase posts ret {(a >> 8) & 255}/{a & 255}' if (a >> 24) == 0xE5 else ''))
        if st != prev:
            print(f'  ARM clear_call @{t:7.2f}s: {st}')
            prev = st
    prev = None
    amps = [2000, 2000, 2900, 2900, 4000, 4000, 5500, 5500]
    kdv = [1.3, 1.3, 1.62, 1.62, 2.0, 2.0, 2.6, 2.6]
    for t, k, a, b, c in hwsnap:
        if k != 4: continue
        sett, dv = (a >> 16) & 0xFF, (a >> 24) & 1
        if sett >= 8: what = 'FM' if not dv else 'DV (stock)'
        elif dv: what = (f'DMR via DV, setting {sett} (k {(b >> 16) * 4 / max(c & 0xFFFF, 1):.2f} x D-STAR peak, '
                         f'pol {"+-"[(a >> 25) & 1]}, amp used {(b >> 16) * 4})')
        else: what = f'DMR via FM, setting {sett} (amp {amps[sett]} pol {"+-"[sett & 1]})'
        st = (f'transmissions {a & 0xFFFF}, last: {what}, {b & 0xFFFF} blocks ({(b & 0xFFFF) / 2000:.1f} s), '
              f'stock peak {c & 0xFFFF}, DMR bursts {c >> 16}')
        if st != prev:
            print(f'  TX @{t:7.2f}s: {st}')
            prev = st
    prev = None
    for t, k, a, b, c in hwsnap:
        if k != 5: continue
        sh, g = a & 0xFFFF, (a >> 16) - 65536 * ((a >> 31) & 1)
        dc = (c & 0xFFFF) - 65536 * ((c >> 15) & 1)
        st = (f'modulator gain {g} >> {sh} (x{g / 2 ** sh:.3f}), DC offset {dc}, '
              f'DMR peak {c >> 16}, clamped samples {b}')
        if st != prev:
            print(f'  TX gain @{t:7.2f}s: {st}')
            prev = st
    lsf = {}
    for t, k, a, b, c in hwsnap:                       # DSP DBG_M17_LSF: band B's last M17 LSF
        if k in (0x16, 0x17): lsf.setdefault(round(t, 1), {})[k] = (a, b, c)
    prev = None
    for t in sorted(lsf):
        r = lsf[t]
        if len(r) < 2: continue
        raw = b''.join(x.to_bytes(4, 'big') for x in r[0x16] + r[0x17])   # type[2] meta[14] crc[2] src[6]
        def b40(v):
            n = int.from_bytes(v, 'big'); o = ''
            while n: o += ' ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.'[n % 40]; n //= 40
            return o
        typ, meta, src = raw[0:2], raw[2:16], raw[18:24]
        st = f'src {b40(src)} type {typ.hex()} meta {meta.hex()} (as callsigns: {b40(meta[0:6])!r} {b40(meta[6:12])!r})'
        if st != prev:
            print(f'  M17 LSF @{t:7.1f}s: {st}')
            prev = st
    prev = None
    for t, k, a, b, c in hwsnap:                       # ARM AF_DEBUG (rattle hunt): speaker-path changes
        if k != 15: continue
        cur = (a & 0xFFFF, a >> 16, b, (c >> 16) & 0x7FFF, c >> 31)
        if prev is None or cur != prev:
            d = (lambda i: cur[i] - prev[i]) if prev else (lambda i: 0)
            print(f'  AF @{t:7.2f}s: GPIO change events {cur[0]} (+{d(0)}), src-mask changes {cur[1]} (+{d(1)}), '
                  f'mask {c & 0xFFFF:04x}, our AF msgs {cur[3]} (+{d(3)}), bank0 flipped bits {b:08x}, bank1-4 flipped {cur[4]}')
        prev = cur
    if '--hw' in sys.argv:
        last = None
        rows = {}
        for t, k, a, b, c in hwsnap:
            rows.setdefault(round(t, 1), {})[k] = (a, b, c)
        for t in sorted(rows):
            r = rows[t]
            if len(r) < 3: continue
            v = r[1] + r[2] + r[3][:2]
            names = ['GPIO01', 'GPIO23', 'GPIO45', 'GPIO67', 'GPIO8', 'T2TCR', 'T3TCR', 'T2CMP0']
            if last is None:
                print(f'  HW @{t:7.1f}s: ' + ' '.join(f'{n}={x:08x}' for n, x in zip(names, v)))
            else:
                ch = [f'{n}: {o:08x}->{x:08x} (xor {o ^ x:08x})' for n, o, x in zip(names, last, v) if o != x]
                if ch: print(f'  HW @{t:7.1f}s: ' + '; '.join(ch))
            last = v
    if status:
        import statistics
        print(f'  avg cycles/block over capture: mean {statistics.mean(s[4] for s in status):.0f}, max-of-max {max(s[5] for s in status)}')
    outs = [a for a in sys.argv[2:] if not a.startswith('--')]
    if outs:
        with open(outs[0], 'wb') as f:
            seen = set()
            for seqn, burst, frame, fr, extra in frames:
                if seqn in seen:
                    continue
                seen.add(seqn)
                f.write(bytes([burst, frame]) + fr.astype(np.uint8).tobytes())
        print(f'wrote {len(seen)} unique frames to {outs[0]}')


if __name__ == '__main__':
    main()
