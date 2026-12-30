#!/usr/bin/env python3
"""A received DMR text's way to its pop-up, with times. ARM image with the development CAT commands
(make arm ARM_CAT=1) over USB. THE RADIO TRANSMITS with --execute: a licensed operator has to be there.

  smspopup.py --elf build/X/callerid.elf --hz 433450000 [--to 262993] [--text echo] [--text help] [--time 60] [--execute]

Sends each text to a service that answers and notes for --time seconds (DSP clock, s) what changes: our key-ups, packets and texts received,
acknowledgements, the hold, the pop-up. Without --execute it only notes (for texts sent by hand)."""
import argparse
import struct
import sys
import time

import smslog
import smstest

ST = {0: '-', 1: 'due', 2: 'on the air', 3: 'waits for its ack'}


def watch(r, sec, t0=None):
    s = {k: smslog.symbol(r.elf, k) for k in ('tx', 'rsp', 'last_txt', 'last_pkt', 'sms_hold', 'held_kind', 'uq_wr')}
    old, seen, end = {}, [], time.time() + sec
    while time.time() < end:
        ms = struct.unpack('<I', r.rd(0x80001EC4, 4))[0]
        tx = r.rd(s['tx'], 2)
        tx1 = r.rd(s['tx'] + 168, 2)
        now = {'radio': 'TX' if 2 in (r.rd(0xC235D6C0, 1)[0], r.rd(0xC235D6C8, 1)[0]) else 'RX',
               'our text': f'{ST.get(tx1[0])}, {tx1[1]} tries', 'TMS ack': f'{ST.get(tx[0])}, {tx[1]} tries',
               'link ack': 'due' if r.rd(s['rsp'], 1)[0] else '-',
               'last packet': struct.unpack('<I', r.rd(s['last_pkt'] + 8, 4))[0] / 1000,
               'last text (new or repeat)': struct.unpack('<I', r.rd(s['last_txt'] + 8, 4))[0] / 1000,
               'texts shown': r.rd(s['uq_wr'], 1)[0], 'hold': r.rd(s['sms_hold'], 1)[0], 'held': r.rd(s['held_kind'], 1)[0],
               'pop-up': r.rd(0xC235DE55, 3).hex(' ')}
        t0 = ms if t0 is None else t0
        for k, v in now.items():
            if old.get(k) != v:
                if old:
                    print(f'{(ms - t0) / 1000:7.2f}  {k}: {old[k]} -> {v}', flush=True)
                seen.append((ms, k, v))
        old = now
    return seen


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--elf', required=True)
    ap.add_argument('--port')
    ap.add_argument('--hz', type=int, required=True)
    ap.add_argument('--to', type=int, default=262993)
    ap.add_argument('--text', action='append')
    ap.add_argument('--time', type=float, default=60)
    ap.add_argument('--execute', action='store_true')
    a = ap.parse_args()
    r = smstest.Radio.__new__(smstest.Radio)
    r.s, r.elf = smstest.thd74dbg.open_port(a.port or smstest.radio_port() or sys.exit('no TH-D74')), a.elf
    r.a = {k: smslog.symbol(a.elf, k) for k in ('sms_req', 'sms_new', 'sms_busy', 'mmdvm_term', 'mmdvm_hot')}
    hz, slot, bad = r.state()
    print(f'{hz} Hz, TS{slot}, {bad or "ok"}')
    if not a.execute:
        watch(r, a.time)
        return
    for t in a.text or ['echo']:
        hz, _, bad = r.state()
        if bad or hz != a.hz or r.busy():
            sys.exit(f'Stopped: {bad or ("another frequency" if hz != a.hz else "another text is on its way")}')
        print(f'--- "{t}" to {a.to}')
        t0 = struct.unpack('<I', r.rd(0x80001EC4, 4))[0]
        r.send(a.to, t)
        watch(r, a.time, t0)


if __name__ == '__main__':
    main()
