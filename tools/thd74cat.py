#!/usr/bin/env python3
"""Minimal TH-D74 CAT (PC control) client over the USB CDC port.

  thd74cat.py [--port /dev/cu.usbmodemXXXX] CMD [CMD ...]

Each CMD is sent as-is with a CR terminator (e.g. "ID", "FO 1", "IO 2");
the reply line is printed. Command reference: ref/LA3QMA_TH-D74/.
"""
import glob
import sys
import time

import serial


def open_port(port=None):
    if port is None:
        ports = sorted(glob.glob('/dev/cu.usbmodem*'))
        if not ports:
            sys.exit('no /dev/cu.usbmodem* port found (radio on? USB connected?)')
        port = ports[0]
    s = serial.Serial(port, 9600, timeout=0.2)
    s.reset_input_buffer()
    return s


def cmd(s, c, wait=1.5):
    s.write(c.encode() + b'\r')
    buf = b''
    t0 = time.time()
    while time.time() - t0 < wait:
        buf += s.read(256)
        if buf.endswith(b'\r'):
            break
    return buf.decode(errors='replace').strip()


def main():
    args = sys.argv[1:]
    port = None
    if args[:1] == ['--port']:
        port, args = args[1], args[2:]
    s = open_port(port)
    for c in args:
        print(f'> {c}\n< {cmd(s, c)}')


if __name__ == '__main__':
    main()
