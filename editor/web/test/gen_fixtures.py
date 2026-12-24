#!/usr/bin/env python3
"""Records what editor/codeplug.py does, for editor/web/test/test_fixtures.mjs to replay through the
JavaScript port. Codeplugs are made here (as in editor/test_codeplug.py), plus random ones; no personal data.

  .venv/bin/python editor/web/test/gen_fixtures.py [OUT.json]

Codeplugs in backups/editor/*.od74 are used too if there are any: they hold the owner's callsign and IDs, so OUT must
be outside the repository (the default is a temporary folder), and nothing from them may be copied into it.
"""
import base64
import glob
import hashlib
import inspect
import json
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
EDITOR = os.path.normpath(os.path.join(HERE, '..', '..'))
REPO = os.path.dirname(EDITOR)
sys.path.insert(0, EDITOR)
import codeplug as cp          # noqa: E402
import test_codeplug as T      # noqa: E402

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.environ.get('TMPDIR', '/tmp'), 'editorjs', 'fixtures.json')
if os.path.abspath(OUT).startswith(REPO + os.sep):
    sys.exit('Write the fixtures outside the repository: they may hold data from local backups.')

SIZE = cp.IMAGE_SIZE
images = {}                    # name -> bytes; stored in the fixture only if made here (not results of ops)
stored = []                    # names of images stored in the fixture
ops = []
used = set()


# ---------------------------------------------------------------- encoding

def enc(v):
    if isinstance(v, (bytes, bytearray)):
        b = bytes(v)
        return {'$b': base64.b64encode(b).decode()} if len(b) <= 1024 else {'$sha': hashlib.sha256(b).hexdigest()}
    if isinstance(v, (list, tuple)):
        return [enc(x) for x in v]
    if isinstance(v, dict):
        return {str(k): enc(x) for k, x in v.items()}
    if isinstance(v, range):
        return [v.start, v.stop]
    if callable(v):
        return '<function>'
    return v


def canon(v):
    return json.dumps(enc(v), sort_keys=True, separators=(',', ':'), ensure_ascii=True)


def sha(s):
    return hashlib.sha256(s.encode() if isinstance(s, str) else s).hexdigest()


def result(v):
    c = canon(v)
    return {'v': json.loads(c)} if len(c) <= 3000 else {'sha': sha(c)}


def check_args(a):
    """what JavaScript gets is JSON: no float that JSON would turn into an int"""
    if isinstance(a, float):
        assert a != int(a) or a != a, a
    elif isinstance(a, (list, tuple)):
        for x in a:
            check_args(x)
    elif isinstance(a, dict):
        for x in a.values():
            check_args(x)


def resolve(a):
    if isinstance(a, dict) and len(a) == 1:
        (k, v), = a.items()
        if k == '$img':
            return images[v]
        if k == '$b':
            return base64.b64decode(v)
        if k == '$field':
            return cp.LISTS[v[0]]['fields'][v[1]]
        if k == '$menu':
            return cp.MENU_BY_ID[v]
    if isinstance(a, list):
        return [resolve(x) for x in a]
    if isinstance(a, dict):
        return {k: resolve(x) for k, x in a.items()}
    return a


def img(name):
    return {'$img': name}


def b(x):
    return {'$b': base64.b64encode(bytes(x)).decode()}


def mutating(f):
    def g(im, *a):
        out = bytearray(im)
        f(out, *a)
        return bytes(out)
    return g


PSEUDO = {
    '_relink': mutating(cp._relink),
    '_put_pair': mutating(cp._put_pair),
    'const': lambda name: getattr(cp, name),
    'area_scan': lambda addrs: [cp.area(a) for a in addrs],
    'strict_all': lambda: [cp.strict(x) for x in range(0, SIZE, 256)],
    'lists_meta': lambda: {sec: {'title': d['title'], 'tab': d['tab'], 'count': d['count'], 'pick': d.get('pick'),
                                 'rows': [d['row'](i) for i in range(d['count'])],
                                 'fields': [dict({k: v for k, v in f.items() if k != 'addr'},
                                                 addrs=[f['addr'](i) for i in range(d['count'])]) for f in d['fields']]}
                           for sec, d in cp.LISTS.items()},
    'kinds_meta': lambda: {k: [v[1], v[2], v[3], v[5], [v[0](i) for i in range(v[1])]] for k, v in cp.KINDS.items()},
    'special_group': lambda: [[r.start, r.stop, g] for r, g in cp.SPECIAL_GROUP.items()],
}


def op(fn, *args, save=None):
    check_args(args)
    args = json.loads(json.dumps(args))
    f = PSEUDO.get(fn) or getattr(cp, fn)
    used.add(fn)
    rec = {'fn': fn, 'args': args}
    try:
        r = f(*resolve(args))
        rec.update(result(r))
        if save and isinstance(r, (bytes, bytearray)):
            images[save] = bytes(r)
            rec['save'] = save
    except ValueError as e:
        rec['err'] = str(e)
        r = None
    except Exception as e:                         # KeyError, TypeError ...: 'The request was not understood.'
        rec['exc'] = type(e).__name__
        r = None
    ops.append(rec)
    return r


def alias(dst, src):
    """images[dst] = images[src], in the order of the calls"""
    images[dst] = images[src]
    ops.append({'fn': '$alias', 'args': [dst, src]})


def store(name, data):
    images[name] = bytes(data)
    stored.append(name)


# ---------------------------------------------------------------- codeplugs

def ref_image():
    im = T.blank()
    T.put(im, 0, 'CITY RPT CC7', 438725000, 0x10, 2, 'TG91', 5000000, group=3)
    T.put(im, 7, 'DMR CC16', 433000000, 0, 0)
    T.put(im, 999, 'TONES', 146520000, 0x68, 0x80, b11=0x14)
    T.put(im, 13, 'DCS', 146520000, 0, 0x20, b13=103)
    T.put(im, 14, 'ODD', 146520000, 0, 4, offs=147000000, skip=1)
    T.put(im, 3, 'OLD', 146520000)
    T.put(im, 20, 'D-STAR', 439000000, 0x70, 1, 'CQCQCQ', 9400000)
    T.put(im, 21, 'YSF NAME', 439000000, 0x10, 0, 'CQCQCQ')
    T.put(im, 22, 'P25 X', 439000000, 0x10, 0, 'P2510')
    T.put(im, 1131, '', 144090000)
    im[cp.FLAGS + 4 * 1131:cp.FLAGS + 4 * 1132] = bytes([0, 0xFF, 0x22, 0xFF])
    im[cp.CALL_NAMES:cp.CALL_NAMES + 16] = b'Call VHF (FM)'.ljust(16, b'\0')
    T.put(im, 1101, 'WX  1', 162550000)
    im[cp.FLAGS + 4 * 1101 + 2] = 0x20
    im[0x40:0x50] = bytes([1, 1, 3, 1, 0, 1]) + bytes(10)
    return im


LAT1 = bytes(range(0x20, 0x7F)) + bytes(range(0xA0, 0x100)) + b'\x85\x1c\x1f\xa0 ,"\t'
URS = ['CQCQCQ', 'TG91', 'T91/1', 'TG91/3', 'PC9990', 'P2510', 'P2570000', 'U123', 'U0', 'UA1', 'U16777215', 'YSF', 'YSF99',
       'YSF100', 'YSFX', 'NX202', 'NX202/5', 'NX202/64', 'NXPC412', 'NX0', 'M17ECHO', 'M17ab', 'M17', '/91', 'TG0',
       '       U', 'REF001CL', 'T9999999', 'PC', 'NX1/007', 'P25', 'TG16777216'[:8], 'TG91/2', 'P1', 'T1']
NAMES = ['CITY RPT CC7', 'DMR CC16', 'A TS1', 'HILL CC5 TS2', 'ts1 cc0', 'CC16 CC3', 'CC7B', 'XCC7', 'A-CC03-TS01',
         'CC1234', 'ABCDEFGHIJKLCC99', 'YSF test', 'NXDN 1', 'P25 x', 'M17 x', 'dmr low', '', 'ODD', 'CC015', 'TS001']


def rnd_text(rnd, n, pool=LAT1):
    return bytes(rnd.choice(pool) for _ in range(rnd.randint(0, n)))


def fuzz_image(seed, chain_ok=True):
    rnd = random.Random(seed)
    im = bytearray(b'\xff' * SIZE)
    for a in range(0, 0x2000):                                     # menu, lists, settings
        im[a] = rnd.choice((rnd.randrange(256), 0, 0xFF, rnd.randrange(16)))
    for a in (0x10E4, 0x10F0, 0x10F8):
        if rnd.random() < .7:
            v = rnd.choice((rnd.getrandbits(32), rnd.randrange(1 << 24), 0, 0xFFFFFFFF, 0x8293 << 16 | 4242))
            im[a:a + 8] = struct.pack('<II', v, v ^ 0xFFFFFFFF)
    if rnd.random() < .7:
        sel = rnd.randrange(256)
        im[0x10EC:0x10F0] = struct.pack('<BBh', sel, sel ^ 0xFF, rnd.choice((327, -2000, 2001, -32768, 0)))
    for i in range(10):                                            # FM radio memories
        v = rnd.choice((0xFFFFFFFF, 101_100_000, 62500, 76_000_000, rnd.getrandbits(32), 87_550_000, 125500, 108_000_000))
        im[0x4CD00 + 24 * i:0x4CD04 + 24 * i] = struct.pack('<I', v)
        im[0x4CD05 + 24 * i:0x4CD15 + 24 * i] = rnd_text(rnd, 16).ljust(16, b'\0')[:16]
    for g in range(cp.GROUPS):
        if rnd.random() < .6:
            im[cp.GROUP_NAMES + 16 * g:cp.GROUP_NAMES + 16 * g + 16] = rnd_text(rnd, 16).ljust(16, b'\0')[:16]
    for n in rnd.sample(range(cp.ALL), 420):
        freq = rnd.choice((rnd.randrange(20_000, 104_800) * 5000, rnd.randrange(16_000, 83_000) * 6250, 146_520_000,
                           438_725_000)) if rnd.random() < .985 else rnd.getrandbits(32)
        im[cp.FLAGS + 4 * n:cp.FLAGS + 4 * n + 4] = bytes([rnd.choice((0, 1, 2, 12, 0xFE)), rnd.randrange(256),
                                                          rnd.choice((0, 5, 29, 30, 0x1E, 0x22, rnd.randrange(256))), 0xFF])
        o = cp.RECORDS + n // 6 * 256 + n % 6 * 40
        ur = rnd.choice(URS).encode() if rnd.random() < .8 else rnd_text(rnd, 8)
        r = struct.pack('<II', freq, rnd.choice((0, 600000, 5000000, rnd.getrandbits(32))))
        r += bytes([rnd.randrange(256), rnd.choice((0x10, 0x70, 0x00, 0x68, rnd.randrange(256))), rnd.randrange(256),
                    rnd.randrange(50), rnd.randrange(50), rnd.randrange(110), rnd.randrange(256)])
        r += ur.ljust(8, b'\0')[:8] + rnd.choice((b'N0CALL B', b'DIRECT\0\0', rnd_text(rnd, 8).ljust(8, b'\0')[:8])) + \
            rnd.choice((b'N0CALL G', b'DIRECT\0\0', rnd_text(rnd, 8).ljust(8, b'\0')[:8])) + b'\0'
        im[o:o + 40] = r
        nm = rnd.choice(NAMES).encode() if rnd.random() < .7 else rnd_text(rnd, 16)
        im[cp.name_addr(n):cp.name_addr(n) + 16] = nm.ljust(16, b'\0')[:16]
    dstar(im, rnd, chain_ok)
    return bytes(im)


def dstar(im, rnd, chain_ok=True, nr=None, nc=None):
    for i in range(cp.RPT_N):
        im[cp.rpt_addr(i):cp.rpt_addr(i) + 0x50] = cp.RPT_FREE
    for i in range(cp.CSL_N):
        im[cp.csl_addr(i):cp.csl_addr(i) + 0x40] = cp.CSL_FREE
    for kind, (a, n) in cp.RPT_NAMES.items():
        for j in range(n):
            im[a + 16 * j:a + 16 * j + 16] = (rnd_text(rnd, 16) if rnd.random() < .5 else b'').ljust(16, b'\0')[:16]
        im[a:a + 16] = b'Europe'.ljust(16, b'\0')
    nr = rnd.randrange(0, 60) if nr is None else nr
    order = rnd.sample(range(cp.RPT_N), nr)
    for i in order:
        a = cp.rpt_addr(i)
        r = bytearray(rnd_text(rnd, 16).ljust(16, b'\0')[:16] + rnd_text(rnd, 16).ljust(16, b'\0')[:16] +
                      rnd.choice((b'DB0ABC B', b'W1AW   C', rnd_text(rnd, 8, b'ABC0123 /').ljust(8)[:8])) +
                      rnd.choice((b'DB0ABC G', b'        ', b'\0' * 8)) + bytes(rnd.randrange(256) for _ in range(32)))
        r[0x30:0x34] = struct.pack('<I', rnd.choice((439_412_500, 1_298_150_000, 145_600_000, rnd.getrandbits(32))))
        r[0x4B] = rnd.choice((0xEE, 0xEF, 0xE0, 0x00, 0x01))
        r[0x46], r[0x47] = rnd.choice((0, 7)), rnd.choice((0, 3, 200))
        r[0x48:0x4A] = struct.pack('<H', rnd.choice((0, 7, 299, 400)))
        im[a:a + 0x50] = r
    cs = rnd.sample(range(cp.CSL_N), rnd.randrange(0, 40) if nc is None else nc)
    calls = set()
    for i in cs:
        a = cp.csl_addr(i)
        while True:
            c = rnd.choice((rnd_text(rnd, 8, b'ABCDEFGHIJ0123456789 /').ljust(8)[:8], b'       U', b'REF001EL'))
            if c.rstrip() not in calls:
                break
        calls.add(c.rstrip())
        im[a:a + 0x40] = rnd_text(rnd, 16).ljust(16, b'\0')[:16] + c + rnd_text(rnd, 32).ljust(32, b'\0')[:32] + \
            bytes(rnd.randrange(256) for _ in range(3)) + b'\0' + b'\xff' * 4
    cp._relink(im, 'rpt', order)
    cp._relink(im, 'csl', cs)
    if not chain_ok:
        if order:
            a = cp.rpt_addr(order[-1]) + 0x4E
            im[a:a + 2] = struct.pack('<H', order[0])          # loops
        if cs:
            im[cp.csl_addr(cs[0]) + 0x3B] = 0 if len(cs) > 1 else im[cp.csl_addr(cs[0]) + 0x3B]
            free = next(j for j in range(cp.CSL_N) if j not in cs)
            im[cp.csl_addr(free) + 0x3B] = 0                    # in use but not linked


def full_lists():
    im = bytearray(T.dstar_blank())
    rnd = random.Random(5)
    dstar(im, rnd, True, nr=cp.RPT_N, nc=cp.CSL_N)
    return bytes(im)


store('blank', T.blank())
store('ref', ref_image())
store('dstar', T.dstar_blank())
for k in range(1, 5):
    store(f'fuzz{k}', fuzz_image(k))
store('broken', fuzz_image(9, chain_ok=False))
store('full', full_lists())
store('short', b'\xff' * 100)
store('junk', bytes(random.Random(3).getrandbits(8) for _ in range(SIZE)))
store('ones', bytes([1]) * SIZE)
s = bytearray(T.blank())
for a, v in ((0x10E4, (7 ^ 1) << 24 | 1234), (0x10F0, 1234567), (0x10F8, 0x8293 << 16 | 4242)):
    s[a:a + 8] = struct.pack('<II', v, v ^ 0xFFFFFFFF)
s[0x10EC:0x10F0] = struct.pack('<BBh', 0x80 | 25, 0xFF ^ (0x80 | 25), 327)
store('set', s)
backups = sorted(glob.glob(os.path.join(REPO, 'backups', 'editor', '*.od74')))
for k, p in enumerate(backups):
    with open(p, 'rb') as f:
        store(f'backup{k}', f.read())
IMGS = [n for n in stored if n not in ('short', 'junk', 'ones')]


# ---------------------------------------------------------------- constants and small functions

for name in ('IMAGE_SIZE', 'CHANNELS', 'ALL', 'CALL_NAMES', 'CALL_LABELS', 'FLAGS', 'RECORDS', 'NAMES', 'GROUP_NAMES',
             'GROUPS', 'STEPS', 'MODES', 'DIGITAL', 'TONES', 'DCS', 'CROSS', 'UPPER', 'CS', 'CS_TEXT',
             'CALL_CHANNELS', 'STATUS', 'MENU', 'VFO_BANDS', 'TRIM', 'AGC', 'DMRRX', 'DMRRX_BITS', 'OVCM', 'YSFTX', 'YSFPOS', 'PGRATE', 'PGRATE_F', 'PGCALL', 'HOTSPOT', 'HS_BITS',
             'RPT', 'RPT_N', 'RPT_HT', 'CSL', 'CSL_N', 'CSL_HT', 'RPT_NAMES', 'RPT_FREE', 'CSL_FREE', 'CHANNEL_AREAS',
             'FLAG_AREA', 'AREAS'):
    op('const', name)
for p in ('lists_meta', 'kinds_meta', 'special_group', 'strict_all'):
    op(p)
bounds = sorted({x + d for a, e, _ in cp.AREAS for x in (a, e) for d in (-1, 0, 1)} | set(range(0, SIZE, 97)))
for k in range(0, len(bounds), 2000):
    op('area_scan', bounds[k:k + 2000])

for n in list(range(-2, cp.ALL + 2)):
    op('label', n) if 0 <= n < cp.ALL else None
    op('editable', n)
for n in range(cp.ALL):
    op('name_addr', n)
    op('parts', n)
for i in (0, 1, 2, 3, 1499, 299):
    op('rpt_addr', i)
    op('csl_addr', i)
for f in (0, 99_999, 100_000, 1_709_999, 1_710_000, 29_700_000, 75_999_999, 76_000_000, 107_999_999, 108_000_000,
          135_999_999, 136_000_000, 173_999_999, 174_000_000, 215_999_999, 216_000_000, 409_999_999, 410_000_000,
          469_999_999, 470_000_000, 523_999_999, 4294967295):
    op('band_flag', f)
rnd = random.Random(11)
for _ in range(300):
    op('text', b(rnd_text(rnd, 20, bytes(range(256)))))
for x in (b'', b'\x00ABC', b'AB\xffC', b'  A \x85\xa0\x1c', b'\xe9t\xe9 ', b'A\tB\t'):
    op('text', b(x))
for v in ('5', ' 5 ', '+5', '-1', '1_000', '1__0', '_1', '\u0661\u0662', '\uff15', '\U0001D7D9', '1.0', 5, 5.5, True, False,
          None, [], {}, '', '0x10', '1e3', '99999999999999999999', '\u00a05\u2003', '\x1c5\x1f', '\ufeff5', '007', '- 5',
          '9' * 5000, [1], 16, 15, 0, -0.5, 1.5e-7, 'None'):
    op('number', v, 'X', 0, 15)
    op('number', v, 'Y', -56, 56)
for v in ('438.725', ' 438.725 ', '438', '438.7250001', '0', '0.1', '12345.1', '1234.123456', '1234.1234567', 438.725,
          146, '438,725', '\u00a0145.6\u3000', '145.6\x1c', '145.6\ufeff', '\u0661\u0664\u0665.6', None, '', '.5', '5.',
          '-1', 1e-07, 0.1, 1234.5e-3, [], 'nan'):
    op('mhz', v, 'The frequency')
for v in ('N0CALL B', 'n0call b', 'W1AW B', 'W1AW   B', 'W1AW    B', 'DIRECT', '', 'N0CALL', 'B', 'DB0ABC G', None, 7,
          'ABCDEFGH', 'ABC1DEFG', 'AB1 C', ' N0CALL  B ', 'N0/CALLB', 'N\u00dfCALL B', 'n0call\tb', '0000000A'):
    op('rpt_call', v, 'RPT1')
for v in ('40 26.7670 N', '48 10.4630 N', '11 33.2950 e', '-33.8688', '151.2093', '90', '90.0001', '91 00.0000 N',
          '180 00.0000 W', '180 00.0001 W', '0.99999999', '59.999999999', '12.5', '12 5 S', '12 5.1 S', '1 60.0000 N',
          '\u0664\u0660 \u0662\u0666.\u0667\u0666\u0667\u0660 N', '-0.0000001', '', None, 'x', '1234', '12.', '.5',
          '40  26.7670N', '40\u00a026.7670 N', '-180', '179.99999999', 7, 0.5, '0.1964175', '0.0361375', '-12.1964175', '12.0361375'):
    op('_pos', v, 'Latitude', 90)
    op('_pos', v, 'Longitude', 180)
rnd = random.Random(12)
for _ in range(3000):
    x = rnd.uniform(0, 181)
    v = ('-' if rnd.random() < .5 else '') + f'{x:.{rnd.randint(0, 9)}f}'.rstrip('.')
    op('_pos', v, 'Longitude', 180)
for v in ('', 'abc', 'M\u00fcnchen', 'x' * 16, 'x' * 17, 'caf\u00e9\u20ac', None, 5, ' a ', 'a\x85', 'ref001el', '       U',
          '\u00ff\u00df', 'a\u0300'):
    for cs_ in ('latin', 'dstar', 'text'):
        op('_str', v, 'Name', 16, cs_)
        op('_str', v, 'Callsign', 8, cs_, True, True)
for a in (0, 0x10E4, 0x10F0, 0x10F8):
    for name in IMGS[:6]:
        op('pair', img(name), a)
        op('_pair', img(name), a)
for name in IMGS:
    op('_trim', img(name))
    op('_rubrics', img(name))
    op('settings', img(name))
for v in (0, 1, 1234567, 0xFFFFFFFF, -1, 0x80000000, 0x7FFFFFFF):
    op('_put_pair', img('blank'), 0x10E4, v)
for args in ((48, 10, 4630, 0, 'N', 'S'), (11, 5, 7, 8, 'E', 'W'), (0, 0, 0, True, 'N', 'S'), (255, 255, 65535, 4, 'E', 'W')):
    op('_latlon', *args)
op('F', 'name', 'Name', 256, 16)
op('F', 'code', 'Code', 64, 16, 'dtmf', 8, 'fm')
op('F', 'x', 'X', 1, 4, 'text', 0)
op('list_areas')
op('menu_areas')

# UR calls and names, as test_rules_match_firmware makes them
cases = [(u, n) for u in ('CQCQCQ', '', 'T', 'P', 'U', 'TG', 'TG0', 'TG91', 'T91/1', 'TG91/3', 'PC9990', 'P2510', 'P2570000',
                          'PC2510', 'P25', 'U123', 'UA1', 'YSF', 'YSF99', 'YSF100', 'YSFX', 'NX', 'NX202', 'NX202/5', 'NX202/64',
                          'NXPC412', 'NX70000', 'NX5/', 'M17', 'M17ECHO', 'M17672E', '/91', 'TG91/', 'T9999999', 'PC', 'NX1/007')
         for n in ('', 'CC7', 'RPT CC12 TS1', 'ts1 cc0', 'CC16 CC3', 'CC7B', 'XCC7', 'A-CC03-TS01', 'CC1234', 'ABCDEFGHIJKLCC99',
                   'TS1', 'TS2', 'CC', 'CC CC5', 'ABCDEFGHIJKL CC9', 'ABCDEFGHIJKLM CC'[:16], 'TS001', 'CC015')]
rnd = random.Random(74)
al = 'TGPCUNXYSFM17 290/5A'
for _ in range(15000):
    cases.append((''.join(rnd.choice(al) for _ in range(rnd.randint(0, 8))).rstrip(),
                  ''.join(rnd.choice('CTSct 0123-A\u00e9') for _ in range(rnd.randint(0, 16))).rstrip()))
for u, n in cases:
    op('parse_ur', u, n)
for _, n in cases[::7]:
    op('name_word', n, 'CC', 15)
    op('name_word', n, 'TS', 2)
    for key, v in (('CC', None), ('CC', 7), ('TS', 1), ('TS', None), ('CC', 12)):
        op('set_word', n, key, v)


# ---------------------------------------------------------------- channels

for name in IMGS + ['short', 'junk', 'ones']:
    op('decode', img(name))
for name in IMGS:
    for n in range(cp.ALL):
        op('channel', img(name), n)
    op('lists', img(name))
    op('menu', img(name))
    op('dstar_lists', img(name))
    op('rpt_names', img(name))
    op('check', img(name))
    for k in ('rpt', 'csl'):
        op('chain', img(name), k)
    for g in range(cp.GROUPS):
        op('group_name', img(name), g)
    for sec, d in cp.LISTS.items():
        for i in range(d['count']):
            for k, f in enumerate(d['fields']):
                op('list_value', img(name), sec, i, {'$field': [sec, k]})
                op('list_locked', img(name), sec, i, f['key'])
    for m in cp.MENU:
        op('menu_value', img(name), {'$menu': m['id']})
        op('menu_text', img(name), {'$menu': m['id']})
for m in cp.MENU:
    op('menu_ranges', {'$menu': m['id']})
op('chain', img('blank'), 'nope')
for name in ('fuzz1', 'fuzz2', 'broken', 'full', 'blank'):
    for i in (0, 1, 2, 3, 299, 1499):
        op('repeater', img(name), i)
        if i < cp.CSL_N:
            op('callsign', img(name), i)
for c in [x for x in cp.decode(images['fuzz1'])['channels'][:60]]:
    op('warnings', c)

POOL = {
    'mode': ['FM', 'NFM', 'AM', 'LSB', 'USB', 'CW', 'D-STAR', 'DMR', 'YSF', 'NXDN', 'M17', 'P25', 'DV', 'DR', 'X', None, '', 5],
    'name': ['', 'A', 'CITY RPT', 'RPT CC7', 'TS1 CC3 RPT', 'HILL CC5 TS2', 'ABCDEFGHIJKLMNOP', 'ABCDEFGHIJKLMNOPQ', 'caf\u00e9',
             'DMR CC4 X', 'YSF test', ' padded ', 'CC16', 'P25 x', 'NXDN', 'M17', None, 7, 'cc12 ts1', 'ABCDEFGHIJKLMN', 'A\x7f'],
    'freq': ['438.725', '146.52', '146.520', '999', '146.5203', '0.1', '0.09', '523.995', '524', '144.00625', ' 145.6 ',
             '438,725', 438.725, 146, '1.71', '29.7', '\u00a0145.6', '145.6\x1c', '145.6\ufeff', '\u0661\u0664\u0665.6', None,
             '', '438.7125', '50.0125'],
    'shift': ['', '+', '-', 'split', 'x', None, 1],
    'offset': ['5', '0', '0.6', '29.999999', '30', '', None, '1.5', 7],
    'tone': ['', 'Tone 100.0', 'Tone 100', 'CTCSS 131.8', 'DCS 023', 'DCS 23', 'DCS 754', 'Tone 1.0', 'Cross DCS/Off',
             'Tone  100.0', ' Tone', 'Tone 1e2', 'DCS 0023', 'CTCSS 67', 'Tone inf', 'Tone nan', 5, None, 'Tone 1_00',
             'DCS +23', 'CTCSS \u0661\u0660\u0660'],
    'target': [91, '91', 0, 1, 9990, 16777215, 16777216, 3100123, 2512345, 65535, 65536, 'x', '', None, 'echo', 'ALL', '672e',
               'TOOLONG', ' 202 ', '1_000', True, 99999999],
    'private': [True, False, '', '1', None, 0, 1],
    'slot': [1, 2, '1', '2', 3, 0, None, 'x'],
    'cc': [None, '', 0, 1, 7, 9, 12, 15, 16, '7', ' 3 ', -1],
    'ran': [0, 1, 5, 63, 64, '5', None],
    'dgid': [0, '0', '', None, 12, 99, 100, False, 'x'],
    'ur': ['CQCQCQ', '       U', 'REF001CL', '/N0CALL', 'TG91', 'cqcqcq', '', None, 'ABCDEFGHI', '   ', 'YSF', 'M17ECHO', 'N0CALL',
           'P25X', 'NX1'],
    'path': ['repeater', 'direct', '', None, 'x'],
    'rpt1': ['N0CALL B', 'n0call b', 'W1AW B', 'DIRECT', '', 'N0CALL', 'B', None],
    'rpt2': ['N0CALL G', 'DB0ABC G', 'W1AW   G', '', None],
    'group': [0, 3, 29, 30, '5', '', None, -1, False],
    'skip': [True, False, 'yes', '', 0, 1, None],
}


def rnd_form(rnd):
    s = {k: rnd.choice(v) for k, v in POOL.items() if rnd.random() < .7}
    if rnd.random() < .8:
        s['mode'] = rnd.choice(POOL['mode'][:12])
    if rnd.random() < .8:
        s['freq'] = rnd.choice(POOL['freq'][:6])
    if rnd.random() < .5:
        s['name'] = rnd.choice(POOL['name'][:7])
    return s


rnd = random.Random(21)
NS = list(range(0, 30)) + [999, 1000, 1001, 1099, 1100, 1101, 1110, 1130, 1131, 1136] + [-1, 1137, '5', 'x', None, ' 7 ']
k = 0
for base in ('blank', 'ref', 'fuzz1', 'fuzz2'):
    for _ in range(1500):
        n = rnd.choice(NS) if rnd.random() < .5 else rnd.randrange(cp.ALL)
        s = rnd_form(rnd) if rnd.random() < .95 else rnd.choice((None, 5, [], 'x'))
        r = op('edit', img(base), n, s, save='e')
        k += 1
        if r is not None and k % 15 == 0:
            op('decode', img('e'))
            op('changed', img(base), img('e'))
            op('blocks', img(base), img('e'))
        if k % 5 == 0 and isinstance(s, dict) and isinstance(n, int) and 0 <= n < cp.ALL:
            op('channel_bytes', img(base), n, s)
        if isinstance(s, dict) and s.get('mode') in cp.DIGITAL and rnd.random() < .3:
            op('make_ur', s, rnd.choice(POOL['name'][:10]))

# the random channels of test_edit_random
rnd = random.Random(9)
for _ in range(1500):
    mode = rnd.choice(('DMR', 'DMR', 'P25', 'NXDN', 'YSF', 'M17')); pr = rnd.random() < .4
    s = dict(mode=mode, name=rnd.choice(('RPT', 'CITY CC3', 'A TS1', 'HILL CC5 TS2', 'LONGER NAME')), freq='438.725', private=pr,
             target=rnd.choice('AB12') if mode == 'M17' else rnd.randint(1, 10 ** rnd.randint(1, 4 if mode in ('P25', 'NXDN') else 7)),
             slot=rnd.randint(1, 2), cc=rnd.choice((None, 0, 1, 9, 15)), ran=rnd.randint(0, 63), dgid=rnd.randint(0, 99), n=0)
    if op('edit', img('blank'), rnd.randrange(1000), s, save='e') is not None and rnd.random() < .05:
        op('decode', img('e'))

# a chain of edits on one codeplug; then what is written and how
alias('w', 'fuzz1')
rnd = random.Random(22)
for k in range(400):
    n = rnd.randrange(cp.ALL)
    if rnd.random() < .1:
        op('edit', img('w'), n, None, save='w')
    else:
        op('edit', img('w'), n, rnd_form(rnd), save='w')
    if k % 40 == 0:
        op('decode', img('w'))
op('decode', img('w'))
op('changed', img('fuzz1'), img('w'))
op('blocks', img('fuzz1'), img('w'))
op('copy_channels', img('w'), img('fuzz2'), cp.changed(images['fuzz1'], images['w']))
op('copy_channels', img('fuzz1'), img('w'), [0, 5, 1000, 1131])

# ---------------------------------------------------------------- groups, lists, settings

for base in ('blank', 'fuzz1'):
    for g in (0, 4, 29, 30, -1, '5', 'x', None, True, ' 3 '):
        for nm in ('', None, 'Repeaters North', 'X' * 16, 'X' * 17, 'caf\u00e9', '  pad  ', 5, 'a\tb', 'GRP-1', '~'):
            op('set_group', img(base), g, nm)

LVALS = ['', None, 'abc', 'ABC', 'n0call b', '12a*# 4', '12E', '1 2', 'TOOLONG12', 'x' * 42, 'x' * 43, 'curly {', 'Hello, world!',
         '101.1', '75.9', '108.05', '101.12', '76', '108', 'caf\u00e9', 0, 5, 2, 4, 'É', 'ß', 'a\x85', '\u00a0x', 'Music',
         '  ', 'abc   ', 101.1, '12345678', '123456789', 'n0call', 'ECHO-1/@', '*#', 'A\'"', 'ab\\']
for base in ('blank', 'ref', 'fuzz1'):
    for sec in list(cp.LISTS) + ['nope', 5]:
        d = cp.LISTS.get(sec, {'count': 3, 'fields': [{'key': 'name'}]})
        for i in (0, 1, d['count'] - 1, d['count'], -1, None, '2'):
            for key in [f['key'] for f in d['fields']] + ['pick', 'nope']:
                for v in (LVALS if key != 'pick' else [None, 0, 1, 2, 5, 6, '1', 'x', -1]):
                    if key != 'pick' and i not in (0, 1, d['count'] - 1) and v not in ('abc', None, '101.1'):
                        continue
                    op('set_list', img(base), sec, i, key, v)
alias('L', 'blank')
op('set_list', img('L'), 'fm', 3, 'freq', '101.1', save='L')
op('set_list', img('L'), 'fm', 3, 'name', 'Music', save='L')
op('set_list', img('L'), 'fm', 3, 'freq', '', save='L')
op('lists', img('L'))


def menu_values(m):
    t = m['type']
    if t == 'choice':
        vs = [k for k, _ in m['options']] + [255, 256, -1, '1', ' 2 ', None, 'x', [0], 1.5]
        return vs + ([m['fallback']] if 'fallback' in m else [])
    if t == 'flags':
        bits = [b for b, _ in m['options']]
        return [[], [bits[0]], bits, [7], [8], '01', None, 0, 5, [bits[0], bits[0]], [str(bits[0])], {'0': 1}, [-1]]
    if t == 'number':
        return [m['min'], m['max'], m['min'] - 1, m['max'] + 1, m['min'] + m['step'], m['min'] + 1, str(m['min']), None, 'x',
                f' {m["max"]} '] + [int(x) for x in list(m.get('display') or {})[:3]]
    if t in ('text', 'aprscall'):
        return ['', 'abc', 'ABC', 'x' * m['max'], 'x' * (m['max'] + 1), 'wide1-1,wide2-1', 'CA-1', 'Hello, world!', 'caf\u00e9',
                None, 5, 'a b', 'TEMP*', 'n0call-7', 'N0CALL', 'N0CALL-0', 'N0CALL-15', 'N0CALL-16', 'N0CALL-', 'TOOLONG1',
                'N0 CALL', 'N0CALL-07', 'A-1-2', 'ab  ', 'Ab\x85', '\u00df']
    if t == 'vfo':
        return [['144', '148'], [130, 148], [136, 173], [136, 174], [174, 136], [144], [144, 145, 146], [144, 145, 'x'], '14',
                None, 5, {'a': 1}, ['x', '1'], [0, 0], [216, 259], [410, 469], '', []]
    return [0, 1, 2, 3, 4, 41, 42, '', None, 'Auto', 'auto', '2a5', 'FFF', '1000', 'G', '1234567', '16777216', '16777215',
            '65536', '65535', '2097152', '2097151', ' ', 'x', 15, 16, -1, ' 42 ', 'None']


for base in ('blank', 'fuzz1', 'fuzz2', 'set'):
    for m in cp.MENU:
        for v in menu_values(m):
            r = op('set_menu', img(base), m['id'], v, save='m')
            if r is not None and base == 'fuzz2':
                op('menu_value', img('m'), {'$menu': m['id']})
                op('menu_text', img('m'), {'$menu': m['id']})
for sid in ('nope', 900, 9000, None, '100d'):
    op('set_menu', img('blank'), sid, 1)
alias('M', 'blank')
for sid, v in (('995', '1234567'), ('992', 7), ('650', 0), ('992', 3), ('995', '42'), ('651', 1), ('652', 1), ('653', 1), ('654', 1), ('662', 2), ('650', 3), ('996', 22),
               ('997', 3), ('994', '4321'), ('660', 2), ('661', 0), ('998', '2a5'), ('660', 0), ('998', 'Auto'), ('993', '3100000'), ('993', ''), ('996', 0),
               ('662', 3), ('670', 41), ('679', 95), ('663', 1), ('662', 2), ('662', 4), ('671', 0)):
    op('set_menu', img('M'), sid, v, save='M')
    op('menu', img('M'))
    op('settings', img('M'))

# ---------------------------------------------------------------- D-STAR lists

rp = dict(name='M\u00fcnchen', sub='Olympiaturm', call='db0abc b', gw='DB0ABC G', freq='439.4125', duplex=1, offset='9.4',
          acc=2, lat='48 10.4630 N', lon='11 33.2950 E', utc=4, continent=0, country=3, area=7)
alias('D', 'dstar')
op('set_repeater', img('D'), None, rp, save='D')
op('set_repeater', img('D'), None, dict(rp, call='DB0XYZ C', freq='1298.150', lat='-33.8688', lon='151.2093'), save='D')
for bad in (dict(rp, call=''), dict(rp, country=4), dict(rp, lat='91 00.0000 N'), dict(rp, freq='1300.1'), dict(rp, duplex=3),
            dict(rp, duplex=1, offset=''), dict(rp, utc=57), dict(rp, utc='-56'), dict(rp, acc=0), dict(rp, acc=1, lat=''),
            dict(rp, name='x' * 17), dict(rp, name='\u20ac'), dict(rp, gw='TOOLONG12'), dict(rp, skip=True), {}, None, 5,
            dict(rp, area=299), dict(rp, continent='0'), dict(rp, freq=439.4125)):
    for i in (None, 0, 1, 2, 'x', 1500, '1'):
        op('set_repeater', img('D'), i, bad)
op('list_move', img('D'), 'rpt', 1, -1, save='D')
op('list_move', img('D'), 'rpt', 0, -1)
op('list_move', img('D'), 'rpt', 1, 1)
op('list_delete', img('D'), 'rpt', 1, save='D')
op('set_repeater', img('D'), None, dict(rp, call='DB0NEW A'), save='D')
op('dstar_lists', img('D'))
for r in cp.dstar_lists(images['D'])['repeaters']:
    op('set_repeater', img('D'), r['i'], dict(r, freq=f'{r["freq"] / 1e6:.6f}', offset=f'{r["offset"] / 1e6:.6f}'))
alias('C', 'dstar')
op('set_callsign', img('C'), None, dict(name='Echo', call='ref001el', comment='Echo test'), save='C')
op('set_callsign', img('C'), None, dict(name='Unlink', call='       U', comment=''), save='C')
for bad in (dict(name='x', call='REF001EL'), dict(name='x', call='  '), dict(name='x' * 17, call='A1'), dict(call='a\u00e9'),
            dict(call='ABCDEFGHI'), dict(name='M\u00fcnchen', call='DL1ABC', comment='\u00e9' * 33), {}, None,
            dict(name='Echo', call='REF001EL', comment='Echo test')):
    for i in (None, 0, 1, 2, 300, 'x'):
        op('set_callsign', img('C'), i, bad)
for kind, j, nm in (('continent', 0, ''), ('continent', 1, 'Asia'), ('country', 3, ''), ('country', 149, 'x' * 16),
                    ('country', 150, 'x'), ('area', 7, 'M\u00fcnchen'), ('nope', 0, 'x'), ('area', 'x', 'y'), ('area', 0, 'x' * 17),
                    ('area', 1, '\u20ac')):
    for base in ('D', 'dstar', 'fuzz1'):
        op('set_rpt_name', img(base), kind, j, nm)
op('set_repeater', img('full'), None, rp)
op('set_callsign', img('full'), None, dict(call='NEW1'))
for base in ('broken', 'fuzz3'):
    for kind in ('rpt', 'csl', 'nope'):
        for i in (0, 1, 5, 'x', None):
            op('list_delete', img(base), kind, i)
            op('list_move', img(base), kind, i, 1)
            op('list_move', img(base), kind, i, -1)

# random sequences on the lists of a random codeplug
rnd = random.Random(31)
alias('R', 'fuzz2')
for k in range(600):
    order_r = cp.chain(images['R'], 'rpt')
    order_c = cp.chain(images['R'], 'csl')
    c = rnd.random()
    if c < .2:
        op('set_repeater', img('R'), None, dict(rp, call=f'DB{k % 10}ABC {"ABC"[k % 3]}', name=rnd_text(rnd, 16).decode('latin1'),
                                                lat=rnd.choice((rp['lat'], f'{rnd.uniform(-90, 90):.5f}')),
                                                lon=f'{rnd.uniform(-180, 180):.4f}', acc=rnd.randrange(3),
                                                skip=rnd.random() < .5, utc=rnd.randrange(-56, 57)), save='R')
    elif c < .35 and order_r:
        i = rnd.choice(order_r)
        r = cp.repeater(images['R'], i)
        r = dict(r, freq=f'{r["freq"] / 1e6:.6f}', offset=f'{r["offset"] / 1e6:.6f}')
        r[rnd.choice(('name', 'sub', 'utc', 'acc', 'skip', 'duplex'))] = rnd.choice(('Neu', '', 3, 0, True, 1, '2'))
        op('set_repeater', img('R'), i, r, save='R')
    elif c < .5:
        op('set_callsign', img('R'), None, dict(name=rnd_text(rnd, 16).decode('latin1'), call=f'X{k}Y',
                                                comment=rnd_text(rnd, 32).decode('latin1')), save='R')
    elif c < .6 and order_c:
        i = rnd.choice(order_c)
        op('set_callsign', img('R'), i, dict(cp.callsign(images['R'], i), name=rnd.choice(('a', 'b ', ''))), save='R')
    elif c < .75 and (order_r or order_c):
        kind = 'rpt' if order_r and (not order_c or rnd.random() < .5) else 'csl'
        op('list_delete', img('R'), kind, rnd.choice(order_r if kind == 'rpt' else order_c), save='R')
    elif order_r or order_c:
        kind = 'rpt' if order_r and (not order_c or rnd.random() < .5) else 'csl'
        op('list_move', img('R'), kind, rnd.choice(order_r if kind == 'rpt' else order_c), rnd.choice((-1, 1)), save='R')
    if k % 50 == 0:
        op('dstar_lists', img('R'))
        op('blocks', img('fuzz2'), img('R'))
op('dstar_lists', img('R'))
op('blocks', img('fuzz2'), img('R'))
op('check', img('R'))
for kind, order in (('rpt', [5, 1, 1499]), ('csl', [0]), ('csl', []), ('rpt', [])):
    op('_relink', img('dstar'), kind, order)

# ---------------------------------------------------------------- what may be written

other = bytearray(images['blank']); other[0x4E010] = 0
store('other', other)
op('blocks', img('blank'), img('other'))
op('blocks', img('blank'), img('broken'))
op('blocks', img('ref'), img('ref'))
op('blocks', img('fuzz1'), img('fuzz2'))
op('blocks', img('dstar'), img('D'))
op('blocks', img('dstar'), img('C'))
op('blocks', img('blank'), img('M'))
op('blocks', img('blank'), img('L'))
rnd = random.Random(41)
for _ in range(400):
    a = rnd.choice((rnd.randrange(0, SIZE, 256), cp.NAMES, cp.GROUP_NAMES, 0, 0x1000, 0x2000, 0x4000, 0x14700, 0x25000,
                    0x49300, 0x4A000, 0x4CD00, 0x4E000, cp.RPT_HT & ~255))
    base = bytes(rnd.getrandbits(8) for _ in range(256))
    new, cur = bytearray(base), bytearray(base)
    for _ in range(rnd.randrange(4)):
        new[rnd.randrange(256)] = rnd.randrange(256)
    for _ in range(rnd.randrange(3)):
        j = rnd.randrange(256)
        cur[j] = rnd.choice((rnd.randrange(256), new[j]))
    op('strict', a)
    op('area', a + rnd.randrange(256))
    op('merge', a, b(base), b(new), b(cur))


# ---------------------------------------------------------------- coverage and output

fns = {n for n, f in inspect.getmembers(cp, inspect.isfunction) if f.__module__ == 'codeplug'}
missing = sorted(fns - used)
if missing:
    sys.exit(f'not covered: {missing}')

os.makedirs(os.path.dirname(os.path.abspath(OUT)), exist_ok=True)
data = {'images': {n: base64.b64encode(images[n]).decode() for n in dict.fromkeys(stored)}, 'ops': ops,
        'functions': sorted(fns), 'private': bool(backups)}
with open(OUT, 'w') as f:
    json.dump(data, f)
print(f'{OUT}: {len(ops)} calls of {len(fns)} functions, {len(stored)} codeplugs'
      + (f', {len(backups)} from backups/editor' if backups else ''))
