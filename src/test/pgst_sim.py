"""Pager hotspot stream cases through hook_sim (SIM_PGST) and pocsag_file. Run from src/test after
make hook_sim pgst_gen pocsag_file."""
import os, struct, subprocess, sys, tempfile

D = tempfile.mkdtemp()
BIN, SIL = os.path.join(D, 'b.bin'), os.path.join(D, 'sil.wav')


def wav(path, data):
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
                struct.pack('<IHHIIHH', 16, 1, 1, 48000, 96000, 2, 16) + b'data' + struct.pack('<I', len(data)) + data)


wav(SIL, b'\0' * (2 * 48000 * 8))                     # 8 s of input
subprocess.run(['./pgst_gen', BIN, '8:ALPHA', '995:BRAVO'], check=True, capture_output=True)
BIN5 = os.path.join(D, 'b5.bin')
subprocess.run(['./pgst_gen', BIN5, '8:ALPHA', '995:BRAVO', '16:CHARLIE', '24:DELTA', '32:ECHO'], check=True,
               capture_output=True)


def run(pgst, name, **extra):
    raw = os.path.join(D, name + '.raw')
    env = dict(os.environ, SIM_PAGE='0,257,', SIM_PGST=pgst, SIM_FMTX='1000,15000,' + raw, **extra)
    out = subprocess.run(['./hook_sim', SIL, os.path.join(D, 'u.wav'), os.path.join(D, 's.wav'), 'A'], env=env,
                         capture_output=True, text=True).stdout
    data = open(raw, 'rb').read()
    w = os.path.join(D, name + '.wav'); wav(w, data)
    dec = subprocess.run(['./pocsag_file', w], capture_output=True, text=True).stdout
    s = struct.unpack('<%dh' % (len(data) // 2), data)
    last = max((i for i, v in enumerate(s) if v), default=0) / 48.0
    st = [l for l in out.splitlines() if l.startswith(('page status', 'pgst'))]
    return dec, st, last


fails = 0
def check(c, what):
    global fails
    print(('ok   ' if c else 'FAIL ') + what)
    fails += not c


dec, st, last_a = run(BIN, 'a')
check('ALPHA' in dec and 'BRAVO' in dec and 'page status 00000100' in st[0], 'no gap: 2 pages, sent %s %s' % (st, dec.strip()))
dec, st, _ = run(BIN + ',3400', 'b')
check('ALPHA' in dec and 'BRAVO' in dec and 'done messages' in st[0], 'gap 0.2 s inside the idle fill (2 idle batches): 2 pages %s' % st)
dec, st, _ = run(BIN + ',8000', 'c')
w, r = [int(x) for x in st[1].split()[2:5:2]]
check('ALPHA' in dec and 'BRAVO' not in dec and w > r, 'gap 2.4 s: 1 page, the rest stays in the ring %s' % st)
dec, st, last_d = run(BIN + ',0,1', 'd')
check('BRAVO' in dec and last_d < last_a - 800, 'end mark: ends at once (%.0f ms vs %.0f ms)' % (last_d, last_a))
dec, st, _ = run(BIN5 + ',0,0,1500', 'e')
w, r = [int(x) for x in st[1].split()[2:5:2]]
check('CHARLIE' in dec and 'DELTA' not in dec and 'ECHO' not in dec and w == r,
      'flush: the loaded batches go out, the rest is skipped, rd = wr %s %s' % (st, dec.strip()))
dec, st, last_f = run(BIN, 'f', SIM_PGNOMAGIC='1')
check('page status 00000104' in st[0] and last_f < 100, 'no ring (664 Off): no preamble, aborted %s %.0f ms' % (st, last_f))
print('FAILED (%d)' % fails if fails else 'PASS')
sys.exit(fails != 0)
