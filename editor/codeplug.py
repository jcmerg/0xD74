"""TH-D74 settings memory (320 KB, RAM mirror 0xC0C00000 on the radio) -> memory channels and 0xD74 settings.

Format checked against the radio's own ME command on 473 channels, and the tone fields with FO on a VFO (2026-12-17).
The mode rules are the firmware's (src/arm/ui.c parse_ur, name_word, rx_mode); editor/test_codeplug.py compares the two.
"""
import re
import struct

IMAGE_SIZE = 0x50000
CHANNELS = 1000                 # ordinary memories; above them: scan limits, priority, WX, call channels
ALL = 1137                      # 1000..1099 program scan L0/U0..L49/U49, 1100 priority, 1101..1110 weather (K),
                                # 1131..1136 call channels
CALL_NAMES = 0x14700            # call channel k's name: 0x14700 + 16k, not in the name array
SPECIAL_GROUP = {range(1000, 1100): 0x1E, range(1100, 1101): 0x1F, range(1131, 1137): 0x22}
CALL_LABELS = ['Call 144 FM', 'Call 144 DV', 'Call 220 FM', 'Call 220 DV', 'Call 430 FM', 'Call 430 DV']


def label(n):
    if n < CHANNELS:
        return f'{n:03d}'
    if n < 1100:
        return f'{"LU"[n % 2]}{(n - 1000) // 2}'
    if n == 1100:
        return 'Priority'
    if n < 1131:
        return f'WX {n - 1100}'
    return CALL_LABELS[n - 1131]


def editable(n):
    # memories, scan limits, priority and call channels; not the weather channels (factory data)
    return 0 <= n < 1101 or 1131 <= n < ALL


def name_addr(n):
    return CALL_NAMES + 16 * (n - 1131) if n >= 1131 else NAMES + 16 * n
FLAGS, RECORDS, NAMES, GROUP_NAMES = 0x2000, 0x4000, 0x10000, 0x10000 + 1152 * 16
GROUPS = 30

STEPS = ['5', '6.25', '8.33', '9', '10', '12.5', '15', '20', '25', '30', '50', '100']
MODES = ['FM', 'DV', 'AM', 'LSB', 'USB', 'CW', 'NFM', 'DR']
DIGITAL = ('DMR', 'YSF', 'NXDN', 'M17', 'P25')
TONES = [67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5, 94.8, 97.4, 100.0, 103.5, 107.2, 110.9, 114.8,
         118.8, 123.0, 127.3, 131.8, 136.5, 141.3, 146.2, 151.4, 156.7, 162.2, 167.9, 173.8, 179.9, 186.2, 192.8,
         203.5, 206.5, 210.7, 218.1, 225.7, 229.1, 233.6, 241.8, 250.3, 254.1]
DCS = [int(c) for c in '''023 025 026 031 032 036 043 047 051 053 054 065 071 072 073 074 114 115 116 122 125 131 132
    134 143 145 152 155 156 162 165 172 174 205 212 223 225 226 243 244 245 246 251 252 255 261 263 265 266 271 274 306
    311 315 325 331 332 343 346 351 356 364 365 371 411 412 413 423 431 432 445 446 452 454 455 462 464 465 466 503 506
    516 523 526 532 546 565 606 612 624 627 631 632 654 662 664 703 712 723 731 732 734 743 754'''.split()]
CROSS = ['DCS/Off', 'Tone/DCS', 'DCS/CTCSS', 'Tone/CTCSS']


def text(b):
    """a fixed-length radio string: up to NUL or erased flash"""
    return re.split(rb'[\x00\xff]', b, maxsplit=1)[0].decode('latin1').rstrip()


def name_word(name, key, top):
    """the number of a word like CC7 / TS1 in a memory name; None = none (firmware: name_word)"""
    m = re.search(rf'(?<![0-9A-Za-z])(?i:{key})([0-9]{{1,3}})(?![0-9A-Za-z])', name)
    while m:
        if int(m[1]) <= top:
            return int(m[1])
        m = re.compile(rf'(?<![0-9A-Za-z])(?i:{key})([0-9]{{1,3}})(?![0-9A-Za-z])').search(name, m.end())
    return None


def parse_ur(ur, name=''):
    """what a DV / DR channel with this UR call is (firmware: parse_ur). mode 'D-STAR' = no target of ours"""
    dstar = {'mode': 'D-STAR'}
    if len(ur) > 3 and ur.startswith('M17'):
        return {'mode': 'M17', 'target': ur[3:8]}
    if len(ur) >= 2 and ur[0] == 'U':
        if re.fullmatch('[0-9]+', ur[1:]) and 1 <= int(ur[1:]) <= 16777215:
            return {'mode': 'P25', 'private': True, 'target': str(int(ur[1:]))}
        return dstar
    if len(ur) > 3 and ur.startswith('P25'):
        if re.fullmatch('[0-9]+', ur[3:]) and int(ur[3:]) <= 65535:
            return {'mode': 'P25', 'private': False, 'target': str(int(ur[3:]))}
        return dstar
    if ur.startswith('YSF'):
        if re.fullmatch('[0-9]*', ur[3:]) and int(ur[3:] or 0) < 100:
            return {'mode': 'YSF', 'dgid': int(ur[3:] or 0)}
        return dstar
    if re.match('N[X0-9]', ur):
        m = re.fullmatch('N(?:X(PC?)?)?([0-9]+)(?:/([0-9]+))?', ur)
        ran = name_word(name, 'RAN', 63)
        ran = int(m[3]) if m and m[3] else 1 if ran is None else ran
        if m and 1 <= int(m[2]) <= 65535 and ran <= 63:
            return {'mode': 'NXDN', 'private': bool(m[1]), 'target': str(int(m[2])), 'ran': ran}
        return dstar
    m = re.fullmatch('(TG?|PC?)([0-9]+)(?:/([12]))?', ur)
    if m and 1 <= int(m[2]) <= 16777215:
        slot = int(m[3]) if m[3] else 1 if name_word(name, 'TS', 2) == 1 else 2
        return {'mode': 'DMR', 'private': ur[0] == 'P', 'target': str(int(m[2])), 'slot': slot,
                'cc': name_word(name, 'CC', 15)}
    return dstar


def channel(img, n):
    f = img[FLAGS + 4 * n:FLAGS + 4 * n + 4]
    if f[0] == 0xFF:
        return None
    o = RECORDS + n // 6 * 256 + n % 6 * 40
    r = img[o:o + 40]
    freq, offs = struct.unpack('<II', r[:8])
    name, ur = text(img[name_addr(n):name_addr(n) + 16]), text(r[15:23])
    stock = MODES[r[9] >> 4 & 7]
    t, shift = r[10], r[10] & 3
    split = bool(t & 4)
    c = {'n': n, 'name': name, 'freq': freq, 'stock': stock, 'step': STEPS[r[8] >> 4] if r[8] >> 4 < 12 else '?',
         'shift': 'split' if split else ('', '+', '-', '?')[shift], 'offset': offs if split or shift else 0,
         'tx': offs if split else freq + offs if shift == 1 else freq - offs if shift == 2 else freq,
         'ur': '', 'group': f[2] if f[2] < GROUPS and n < CHANNELS else None, 'skip': bool(f[1] & 1) and n < CHANNELS,
         'tone': '', 'warn': [], 'label': label(n)}
    if t & 0x80 and r[11] < len(TONES):
        c['tone'] = f'Tone {TONES[r[11]]}'
    elif t & 0x40 and r[12] < len(TONES):
        c['tone'] = f'CTCSS {TONES[r[12]]}'
    elif t & 0x20 and r[13] < len(DCS):
        c['tone'] = f'DCS {DCS[r[13]]:03d}'
    elif t & 0x10:
        c['tone'] = f'Cross {CROSS[r[14] >> 4 & 3]}'
    if stock in ('DV', 'DR'):
        c.update(parse_ur(ur, name), ur=ur, rpt1=text(r[23:31]), rpt2=text(r[31:39]), rxonly=False)
    else:
        own = next((d for d in DIGITAL if name.upper().startswith(d)), None)    # receive only, by the memory's name
        c.update(mode=own or stock, rxonly=bool(own))
        if own == 'DMR':
            c['cc'] = name_word(name, 'CC', 15)
    c['warn'] = warnings(c)
    return c


def warnings(c):
    w = []
    if c['mode'] == 'DMR':
        bad = re.search(r'(?<![0-9A-Za-z])CC([0-9]+)(?![0-9A-Za-z])', c['name'], re.I)
        if bad and c.get('cc') is None:
            w.append(f'Color code {bad[1]} in the name is not 0 to 15, so the radio ignores it.')
    if c['stock'] in ('DV', 'DR') and c['mode'] == 'D-STAR':
        own = next((d for d in DIGITAL if c['name'].upper().startswith(d)), None)
        if own:
            w.append(f'Named {own}, but its UR call is not a {own} target: this channel is D-STAR.')
        elif re.match(r'(TG?[0-9]|PC?[0-9]|P25[0-9]|NX(PC)?[0-9]|YSF[0-9])', c['ur']):
            w.append(f'UR call {c["ur"]} looks like one of our modes but is not valid: this channel is D-STAR.')
    if c['mode'] == 'D-STAR' and c['stock'] == 'DV' and c['shift']:
        w.append('Direct call with a transmit shift: repeaters and duplex hotspots ignore it. '
                 'Set it to go through a repeater or hotspot.')
    if c['rxonly']:
        w.append(f'Receive only: to transmit {c["mode"]}, set the channel to DV with a {c["mode"]} UR call.')
    return w


def pair(img, addr):
    """a setting stored as {value, ~value}; None = never set"""
    v, n = struct.unpack('<II', img[addr:addr + 8])
    return v if v == n ^ 0xFFFFFFFF else None


def settings(img):
    ric, ids, nx = pair(img, 0x10E4) or 0, pair(img, 0x10F0) or 0, pair(img, 0x10F8) or 0
    sel, nsel, learned = struct.unpack('<BBh', img[0x10EC:0x10F0])
    if sel ^ nsel != 0xFF or sel & 63 >= 42:
        sel, learned = 0, 0x7FFF
    trim = sel & 63
    nac = nx >> 16
    my = img[0x2B0] if img[0x2B0] < 6 else 0
    return {
        'my_call': text(img[0x2B1 + 12 * my:0x2B9 + 12 * my]),
        'dmr_id': ids if 1 <= ids <= 16777215 else 0,
        'dmr_cc': (ric >> 24 & 15) ^ 1,
        'nxdn_id': nx & 0xFFFF,
        'p25_nac': f'{nac & 0xFFF:03X}' if nac & 0x8000 else 'Auto' + (f' (heard {nac & 0xFFF:03X})' if nac & 0xFFF else ''),
        'pager_ric': ric & 0x1FFFFF,
        'tx_trim': TRIM[trim - 1 if trim else 20],
        'mmdvm': ['Off', 'Terminal', 'Off', 'Hotspot'][sel >> 6],
    }


def decode(img):
    if len(img) != IMAGE_SIZE:
        raise ValueError(f'This file is {len(img):,} bytes. An 0xD74 codeplug is {IMAGE_SIZE:,} bytes.')
    ch = [c for c in (channel(img, n) for n in range(CHANNELS)) if c]
    if sum(not 100_000 <= c['freq'] <= 524_000_000 or c['freq'] % 10 > 0 for c in ch) > len(ch) / 20:
        raise ValueError('This file does not look like a TH-D74 codeplug.')
    s = settings(img)
    for c in ch:
        if c['mode'] == 'DMR':
            c['cc_from'] = 'menu 992' if c['cc'] is None else 'name'
            c['cc'] = s['dmr_cc'] if c['cc'] is None else c['cc']
    special = [channel(img, n) or {'n': n, 'label': label(n), 'empty': True}
               for n in list(range(1000, 1111)) + list(range(1131, ALL))]
    special = [c for c in special if c['n'] < 1101 or c['n'] >= 1131 or not c.get('empty')]
    return {'channels': ch, 'settings': s, 'lists': lists(img), 'menu': menu(img), 'special': special, **dstar_lists(img),
            'groups': [group_name(img, g) or f'GRP-{g}' for g in range(GROUPS)]}


# ---------------------------------------------------------------- editing

WORD = r'(?<![0-9A-Za-z])(?i:%s)[0-9]{1,3}(?![0-9A-Za-z])'


def set_word(name, key, value):
    """the memory name with its CC / TS / RAN word set to value (None: removed); keeps its place in the name"""
    new = '' if value is None else f'{key}{value}'
    if new and re.search(WORD % key, name):
        first = re.sub(WORD % key, '\0', name, count=1)
        out = re.sub(WORD % key, '', first).replace('\0', new)
    else:
        out = re.sub(WORD % key, '', name) + (' ' + new if new else '')
    return re.sub(' {2,}', ' ', out).strip()


def number(v, what, low, high):
    try:
        n = int(str(v).strip())
    except ValueError:
        raise ValueError(f'{what} must be a number from {low} to {high}.') from None
    if not low <= n <= high:
        raise ValueError(f'{what} must be from {low} to {high}.')
    return n


def make_ur(s, name):
    """(UR call, memory name) for one of our modes"""
    mode, private = s['mode'], bool(s.get('private'))
    if mode == 'DMR':
        dst = number(s.get('target'), 'DMR ID' if private else 'Talkgroup', 1, 16777215)
        slot = number(s.get('slot', 2), 'Timeslot', 1, 2)
        cc = s.get('cc')
        name = set_word(name, 'CC', None if cc in (None, '') else number(cc, 'Color code', 0, 15))
        tail = '/1' if slot == 1 else ''
        forms = [p + str(dst) for p in (('PC', 'P') if private else ('TG', 'T'))]
        want = {'mode': 'DMR', 'private': private, 'target': str(dst), 'slot': slot}
        tries = [(f + tail, set_word(name, 'TS', None)) for f in forms]
        if slot == 1:                             # no room in the UR call: the timeslot goes into the name
            tries += [(f, set_word(name, 'TS', 1)) for f in forms]
        for ur, nm in tries:
            if len(ur) <= 8 and all(parse_ur(ur, nm).get(k) == v for k, v in want.items()):
                return ur, nm
        raise ValueError(f'{"Private call to" if private else "Talkgroup"} {dst} does not fit in the radio\'s 8-character UR call.')
    if mode == 'P25':
        dst = number(s.get('target'), 'Unit ID' if private else 'Talkgroup', 1 if private else 0, 16777215 if private else 65535)
        return ('U' if private else 'P25') + str(dst), name
    if mode == 'NXDN':
        dst = number(s.get('target'), 'Unit ID' if private else 'Talkgroup', 1, 65535)
        ran = number(s.get('ran', 1), 'RAN', 0, 63)
        bare, forms = set_word(name, 'RAN', None), [p + str(dst) for p in (('NXPC', 'NXP') if private else ('NX', 'N'))]
        tries = [(f + (f'/{ran}' if ran != 1 else ''), bare) for f in forms]
        if ran != 1:                              # no room in the UR call: the RAN goes into the name
            tries += [(f, set_word(name, 'RAN', ran)) for f in forms]
        return next(t for t in tries if len(t[0]) <= 8)
    if mode == 'YSF':
        return 'YSF' + (str(number(s['dgid'], 'DG-ID', 0, 99)) if s.get('dgid') not in (None, '', 0, '0') else ''), name
    if mode == 'M17':
        t = str(s.get('target') or '').strip().upper()
        if not re.fullmatch('[A-Z0-9]{1,5}', t):
            raise ValueError('An M17 destination is 1 to 5 letters and digits, such as ECHO, ALL or 672E.')
        return 'M17' + t, name
    raise ValueError(f'Unknown mode {mode}.')


def rpt_call(v, what):
    """a repeater callsign with its module letter as the 8th character"""
    m = re.fullmatch(r'([A-Z0-9/]{3,6}) +([A-Z])|([A-Z0-9/]{7})([A-Z])', str(v).upper().strip())
    call, module = (m[1] or m[3], m[2] or m[4]) if m else ('', '')
    if not re.search('[0-9]', call):
        raise ValueError(f'{what} must be a callsign and a module letter, such as N0CALL B.')
    return call.ljust(7) + module


def band_flag(freq):
    """'in use' byte of the channel flags: the radio's band number (firmware table 0xC0027E54)"""
    for top, v in ((1_710_000, 3), (29_700_000, 4), (76_000_000, 5), (108_000_000, 6), (136_000_000, 7), (174_000_000, 0),
                   (216_000_000, 9), (410_000_000, 1), (470_000_000, 2)):
        if freq < top:
            return v
    return 12


def mhz(v, what):
    m = re.fullmatch(r'\s*([0-9]{1,4})(?:\.([0-9]{1,6}))?\s*', str(v))
    if not m:
        raise ValueError(f'{what} must be in MHz, such as 438.725.')
    return int(m[1]) * 1_000_000 + int((m[2] or '').ljust(6, '0'))


def channel_bytes(img, n, s):
    """(flags, record, name) for channel n from the form s. Fields the form does not change keep their bytes."""
    old = channel(img, n)
    o = RECORDS + n // 6 * 256 + n % 6 * 40
    mode = s.get('mode')
    stock = 'DV' if mode in DIGITAL or mode == 'D-STAR' else mode
    if stock not in MODES:
        raise ValueError('Choose a mode.')
    name = str(s.get('name') or '').strip()
    if not re.fullmatch('[ -~]*', name):
        raise ValueError('The name can use only plain letters, digits and punctuation.')
    if not name and not (old and not old['name']) and n < CHANNELS:
        raise ValueError('Give the channel a name.')
    special = next((g for rg, g in SPECIAL_GROUP.items() if n in rg), None)
    if old:
        f, r = bytearray(img[FLAGS + 4 * n:FLAGS + 4 * n + 4]), bytearray(img[o:o + 40])
    else:
        f, r = bytearray([0, 0, special or 0, 0xFF]), bytearray(struct.pack('<II', 0, 0) + bytes([0, 0x01, 0, 8, 8, 0, 0x0C]) +
                                                     b'CQCQCQ\0\0DIRECT\0\0DIRECT\0\0\0')
    rpts = None
    # mode, UR call
    if mode in DIGITAL:
        ur, name = make_ur(s, name)
    elif mode == 'D-STAR':
        ur = str(s.get('ur') or 'CQCQCQ').upper().rstrip()   # leading spaces count: '       U' = unlink
        if not re.fullmatch('[A-Z0-9/ ]{1,8}', ur) or not ur.strip():
            raise ValueError('A UR call is 1 to 8 letters, digits, spaces or /.')
        if parse_ur(ur, name)['mode'] != 'D-STAR':
            raise ValueError(f'UR call {ur} would make this a {parse_ur(ur, name)["mode"]} channel. Choose that mode instead.')
        # through a repeater or (duplex) hotspot the channel must be DR with RPT1 / RPT2: only then does the radio set the
        # header's repeater flag, and they ignore a call without it. DV is direct, radio to radio.
        path = s.get('path') or ('repeater' if old and old['stock'] == 'DR' else 'direct')
        if path == 'repeater':
            stock = 'DR'
            rpts = [rpt_call(s.get(k) or (old or {}).get(k) or '', w) for k, w in (('rpt1', 'RPT1'), ('rpt2', 'RPT2'))]
        elif path != 'direct':
            raise ValueError('Choose how the call goes out.')
    else:
        ur = None
    if ur is not None and len(ur) > 8:
        raise ValueError(f'This call needs the UR call {ur}, which is longer than the radio\'s 8 characters.')
    if len(name) > 16:
        raise ValueError(f'The name becomes "{name}", which is {len(name)} characters. Shorten it to fit 16.')
    if ur is not None and (not old or ur != old['ur']):
        r[15:23] = ur.encode().ljust(8, b'\0')
    for k, a in (('rpt1', 23), ('rpt2', 31)) if rpts else ():
        v = rpts[k == 'rpt2']
        if not old or v != old.get(k):
            r[a:a + 8] = v.encode()
    if not old or stock != old['stock']:
        digital = stock in ('DV', 'DR')
        r[9] = r[9] & 0x07 | MODES.index(stock) << 4 | (0x08 if stock == 'NFM' else 0)
        if not old or digital != (old['stock'] in ('DV', 'DR')):
            r[14] = r[14] & 0xF0 | (0x08 if digital else 0x0C)
            if digital:
                r[10] &= 0x0F                     # no tones on a digital channel
    # frequency, step, shift
    freq = mhz(s.get('freq'), 'The receive frequency')
    if not 100_000 <= freq < 524_000_000:
        raise ValueError('The receive frequency must be from 0.1 to 524 MHz.')
    if not old or freq != old['freq']:
        if freq % 5000 and freq % 6250:
            raise ValueError('The receive frequency must be on a 5 or 6.25 kHz step.')
        step = STEPS[r[8] >> 4] if r[8] >> 4 < 12 else '?'
        if not old or step in ('?', '8.33', '9') or freq % int(float(step) * 1000):
            r[8] = r[8] & 0x0F | (0x00 if freq % 5000 == 0 else 0x10)
        r[0:4] = struct.pack('<I', freq)
        f[0] = band_flag(freq)
    shift = s.get('shift') or ''
    if shift not in ('', '+', '-', 'split') or shift == 'split' and not (old and old['shift'] == 'split'):
        raise ValueError('Choose a shift.')
    if shift != 'split':
        offs = mhz(s.get('offset') or 0, 'The offset') if shift else 0
        if shift and not 0 < offs < 30_000_000:
            raise ValueError('The offset must be above 0 and below 30 MHz.')
        if not old or (shift, offs) != (old['shift'], old['offset']):
            r[10] = r[10] & 0xF8 | ('', '+', '-').index(shift)
            r[4:8] = struct.pack('<I', offs)
    # tone
    tone = s.get('tone') or ''
    if stock in ('DV', 'DR'):
        tone = ''
    if tone != (old['tone'] if old else ''):
        kind, _, val = tone.partition(' ')
        r[10] &= 0x0F
        try:
            if kind == 'Tone':
                r[10] |= 0x80; r[11] = TONES.index(float(val))
            elif kind == 'CTCSS':
                r[10] |= 0x40; r[12] = TONES.index(float(val))
            elif kind == 'DCS':
                r[10] |= 0x20; r[13] = DCS.index(int(val))
            elif kind:
                raise ValueError
        except ValueError:
            raise ValueError(f'{tone} is not a tone this radio has.') from None
    # group, scan skip
    if special is None:                           # scan limits, priority and call channels keep their own group byte
        g = s.get('group')
        if g not in (None, ''):
            f[2] = number(g, 'Group', 0, GROUPS - 1)
        f[1] = f[1] & 0xFE | bool(s.get('skip'))
    else:
        f[2] = special
    return bytes(f), bytes(r), name.encode().ljust(16, b'\0')


def edit(img, n, s):
    """a copy of the codeplug with channel n set from the form s, or deleted (s None)"""
    n = number(n, 'Channel', 0, ALL - 1)
    if not editable(n):
        raise ValueError('The weather channels are set at the factory; the editor leaves them alone.')
    out, o, na = bytearray(img), RECORDS + n // 6 * 256 + n % 6 * 40, name_addr(n)
    if s is None:
        if n >= 1131:
            raise ValueError('A call channel can be changed but not deleted.')
        out[FLAGS + 4 * n:FLAGS + 4 * n + 2] = b'\xff\0'
        out[o:o + 40] = b'\xff' * 40
        out[na:na + 16] = bytes(16)
        return bytes(out)
    f, r, name = channel_bytes(img, n, s)
    out[FLAGS + 4 * n:FLAGS + 4 * n + 4], out[o:o + 40], out[na:na + 16] = f, r, name
    c = channel(out, n)                           # what the radio will make of it
    # (an FM channel named DMR..., YSF... receives that mode: c['mode'] is then that one)
    if (c['stock'] if c['rxonly'] else c['mode']) != s['mode'] or c['freq'] != mhz(s['freq'], 'The receive frequency'):
        raise ValueError(f'The radio would treat this as {c["mode"]}, not {s["mode"]}.')
    if s['mode'] == 'DMR' and c['cc'] != (None if s.get('cc') in (None, '') else int(s['cc'])):
        raise ValueError('The name has another word that looks like a color code. Remove it from the name.')
    return bytes(out)


def parts(n):
    """(address, length) of channel n's flags, record and name"""
    return (FLAGS + 4 * n, 4), (RECORDS + n // 6 * 256 + n % 6 * 40, 40), (name_addr(n), 16)


def changed(a, b):
    """channels that differ between two codeplugs"""
    return [n for n in range(ALL) if editable(n) and any(a[p:p + k] != b[p:p + k] for p, k in parts(n))]


def copy_channels(src, dst, numbers):
    """dst with those channels taken from src"""
    out = bytearray(dst)
    for n in numbers:
        for p, k in parts(n):
            out[p:p + k] = src[p:p + k]
    return bytes(out)


# ---------------------------------------------------------------- group names

def group_name(img, g):
    return text(img[GROUP_NAMES + 16 * g:GROUP_NAMES + 16 * g + 16])


def set_group(img, g, name):
    """a copy with group g renamed. Empty = the radio's default name, GRP-n (firmware setter 0xC006076C)"""
    g = number(g, 'Group', 0, GROUPS - 1)
    name = str(name or '').strip() or f'GRP-{g}'
    if not re.fullmatch('[ -~]{1,16}', name):
        raise ValueError('A group name is up to 16 plain letters, digits and punctuation.')
    out = bytearray(img)
    out[GROUP_NAMES + 16 * g:GROUP_NAMES + 16 * g + 16] = name.encode().ljust(16, b'\0')
    return bytes(out)


# ---------------------------------------------------------------- lists: DTMF, EchoLink, D-STAR texts, APRS phrases ...
# Lengths and characters are the firmware's own text editor's (descriptor table 0xC0060240, DTMF digit sets
# 0xC0148F90).

UPPER = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ'
CS = {
    'text': ''.join(map(chr, range(0x20, 0x7F))),
    'latin': ''.join(map(chr, list(range(0x20, 0x7F)) + list(range(0xA0, 0x100)))),   # the radio's font has Latin-1
    'msg': UPPER + 'abcdefghijklmnopqrstuvwxyz !"#$%&\'()*+,-./:;<=>?@[\\]^_`}',
    'dstar': UPPER + '/ ',
    'echo': UPPER + '-/@ ',
    'dtmf': '0123456789ABCD*# ',
    'node': '0123456789ABCD*#',
}
CS_TEXT = {'text': 'letters, digits, spaces and punctuation', 'latin': 'letters (also accented), digits, spaces and punctuation', 'msg': 'letters, digits, spaces and most punctuation',
           'dstar': 'capital letters, digits, / and spaces', 'echo': 'capital letters, digits, -, /, @ and spaces',
           'dtmf': '0-9, A-D, * and #, and spaces for pauses', 'node': '0-9, A-D, * and #'}
CALL_CHANNELS = ['144 MHz FM', '144 MHz DV', '220 MHz FM', '220 MHz DV', '430 MHz FM', '430 MHz DV']
STATUS = [0x1230, 0x1260, 0x1290, 0x12C0, 0x1300]


def F(key, label, addr, size, cs='text', maxlen=None, kind='text'):
    return {'key': key, 'label': label, 'addr': addr, 'size': size, 'cs': cs, 'max': maxlen or size, 'kind': kind}


LISTS = {
    'dtmf': {'title': 'DTMF memories', 'tab': 'DTMF', 'count': 10, 'row': lambda i: str(i),
             'fields': [F('name', 'Name', lambda i: 0x100 + 16 * i, 16), F('code', 'Code', lambda i: 0x40 + 16 * i, 16, 'dtmf')]},
    'echolink': {'title': 'EchoLink memories', 'tab': 'DTMF', 'count': 10, 'row': lambda i: f'EL{i}',
                 'fields': [F('name', 'Name', lambda i: 0x250 + 8 * i, 8, 'echo'), F('code', 'Node', lambda i: 0x200 + 8 * i, 8, 'node')]},
    'mycall': {'title': 'MY callsign: your own callsign', 'tab': 'D-STAR', 'count': 6, 'row': lambda i: str(i + 1), 'pick': (0x2B0, 0),
               'fields': [F('call', 'Callsign', lambda i: 0x2B1 + 12 * i, 8, 'dstar'), F('ext', 'Extension', lambda i: 0x2B9 + 12 * i, 4)]},
    'txmsg': {'title': 'TX message', 'tab': 'D-STAR', 'count': 5, 'row': lambda i: str(i + 1), 'pick': (0x1A60, 1),
              'fields': [F('text', 'Message', lambda i: 0x1A61 + 20 * i, 20)]},
    'phrases': {'title': 'APRS user phrases', 'tab': 'APRS', 'count': 20, 'row': lambda i: str(i + 1),
                'fields': [F('text', 'Phrase', lambda i: 0x1500 + 32 * i, 32, 'msg')]},
    'status': {'title': 'APRS status texts', 'tab': 'APRS', 'count': 5, 'row': lambda i: str(i + 1),
               'fields': [F('text', 'Status text', lambda i: STATUS[i], 42)]},
    'fm': {'title': 'FM radio memories', 'tab': 'FM radio', 'count': 10, 'row': lambda i: str(i),
           'fields': [F('freq', 'MHz', lambda i: 0x4CD00 + 24 * i, 4, kind='fm'), F('name', 'Name', lambda i: 0x4CD05 + 24 * i, 16)]},
}


def list_locked(img, sec, i, key):
    """bytes the radio keeps for something else: DTMF memory 0's code (0x40) holds stray system bytes on some radios,
    which the radio itself shows as symbols. Codes and names are stored as plain characters (table 0xC0052B94:
    {code, name}; the name setter 0xC0052B60 writes the second address)."""
    if sec == 'dtmf' and key == 'code' and i == 0:
        raw = re.split(rb'\x00', img[0x40:0x50], maxsplit=1)[0]
        return any(not 0x20 <= c < 0x7F for c in raw)
    return False


def list_value(img, sec, i, f):
    a = f['addr'](i)
    if f['kind'] == 'fm':
        v = struct.unpack('<I', img[a:a + 4])[0]
        return '' if v == 0xFFFFFFFF else f'{v / 1e6:.2f}'.rstrip('0').rstrip('.') if v % 10000 == 0 else f'{v / 1e6:.3f}'
    if list_locked(img, sec, i, f['key']):
        return ''
    return text(img[a:a + f['size']])


def lists(img):
    out = {}
    for sec, d in LISTS.items():
        rows = [{'i': i, 'row': d['row'](i), **{f['key']: list_value(img, sec, i, f) for f in d['fields']},
                 'locked': [f['key'] for f in d['fields'] if list_locked(img, sec, i, f['key'])]} for i in range(d['count'])]
        out[sec] = {'title': d['title'], 'tab': d['tab'], 'rows': rows,
                    'fields': [{'key': f['key'], 'label': f['label'], 'max': f['max'], 'kind': f['kind'],
                                'chars': CS_TEXT.get(f['cs'], '')} for f in d['fields']]}
        if 'pick' in d:
            a, first = d['pick']
            out[sec]['pick'] = img[a] - first if first <= img[a] < first + d['count'] else None
            out[sec]['off'] = first == 1                    # selector 0 = none
    return out


def set_list(img, sec, i, key, value):
    """a copy with one field of one list entry set; key 'pick' chooses the entry in use (value None = none)"""
    if sec not in LISTS:
        raise ValueError('Unknown list.')
    d = LISTS[sec]
    out = bytearray(img)
    if key == 'pick':
        a, first = d['pick']
        if value is None and first == 1:
            out[a] = 0
        else:
            out[a] = first + number(value, 'Entry', 0, d['count'] - 1)
        return bytes(out)
    i = number(i, 'Entry', 0, d['count'] - 1)
    f = next((f for f in d['fields'] if f['key'] == key), None)
    if not f:
        raise ValueError('Unknown field.')
    a = f['addr'](i)
    v = str(value or '')
    if f['kind'] == 'fm':
        if not v.strip():                                 # cleared as the radio does (0xC001E890)
            fn = next(x for x in d['fields'] if x['key'] == 'name')['addr'](i)
            out[a:a + 5] = b'\xff\xff\xff\xff\x00'
            out[fn:fn + 16] = bytes(16)
            return bytes(out)
        hz = mhz(v, 'The frequency')
        if not 76_000_000 <= hz <= 108_000_000 or hz % 50_000:
            raise ValueError('An FM radio frequency is from 76 to 108 MHz, on a 50 kHz step, such as 101.1.')
        out[a:a + 5] = struct.pack('<I', hz) + b'\0'
        return bytes(out)
    if list_locked(img, sec, i, key):
        raise ValueError('The radio keeps other data in this slot, so the editor leaves it alone.')
    if f['cs'] in ('dstar', 'node', 'dtmf', 'echo'):
        v = v.upper()
    v = v.rstrip()
    if len(v) > f['max']:
        raise ValueError(f'{f["label"]} is up to {f["max"]} characters.')
    bad = sorted(set(c for c in v if c not in CS[f['cs']]))
    if bad:
        raise ValueError(f'{f["label"]} can use {CS_TEXT[f["cs"]]}, not {"".join(bad)!r}.')
    out[a:a + f['size']] = v.encode().ljust(f['size'], b'\0')
    if sec == 'fm' and key == 'name' and struct.unpack('<I', img[d['fields'][0]['addr'](i):][:4])[0] == 0xFFFFFFFF and v:
        raise ValueError('Give the memory a frequency first.')
    return bytes(out)


def list_areas():
    out = []
    for sec, d in LISTS.items():
        for i in range(d['count']):
            for f in d['fields']:
                a = f['addr'](i)
                out.append((a, a + (5 if f['kind'] == 'fm' else f['size']), False))
        if 'pick' in d:
            out.append((d['pick'][0], d['pick'][0] + 1, False))
    return out


# ---------------------------------------------------------------- menu settings (editor/menu.json)

import json as _json
import os as _os

MENU = _json.load(open(_os.path.join(_os.path.dirname(_os.path.abspath(__file__)), 'menu.json')))
MENU_BY_ID = {m['id']: m for m in MENU}
CS.update({'call': UPPER + '-', 'callstar': UPPER + '-*', 'calls': UPPER + '-,', 'callsstar': UPPER + '-,*',
           'upper': UPPER, 'digits': '0123456789'})
CS_TEXT.update({'call': 'capital letters, digits and -', 'callstar': 'capital letters, digits, - and *',
                'calls': 'capital letters, digits, - and commas', 'callsstar': 'capital letters, digits, -, * and commas',
                'upper': 'capital letters and digits', 'digits': 'digits'})
VFO_BANDS = [(136, 174), (216, 260), (410, 470)]          # the K model's factory limits, whole MHz
TRIM = [f'{-1000 + 50 * n:+d} Hz'.replace('+0 Hz', '0 Hz') for n in range(41)]   # 996: stored n + 1; 0 (Auto up to V2.07) = 0 Hz
AGC = ['Off', 'Low', 'Normal', 'High']               # 650 Voice AGC (src/arm/menu.c agc_get)
DMRRX = ['TG Filter', 'TS Filter', 'TG+TS Filter', 'Monitor']   # 651 DMR RX (src/arm/menu.c dmrmon_get)
DMRRX_BITS = [0x80000000, 0x00800000, 0x80800000, 0]           # bit 31 TG filter, bit 23 TS filter (0: Monitor)
OVCM = ['Off', 'On']                                             # 652 DMR OVCM (src/arm/menu.c ovcm_get): bit 22
PGRATE = ['512', '1200', '2400']                                 # 660 Pager TX Rate (src/arm/menu.c pgrate_get)
YSFTX = ['DN', 'VW']                                             # 653 YSF TX (src/arm/menu.c ysftx_get): bit 21
YSFPOS = ['Off', 'On']                                           # 654 YSF/M17 Position (src/arm/menu.c pos_get): 0x1780 bit 5
PGRATE_F = [1, 0, 2]                                             # 0x10F8 bits 28-29 per option (0: an erased word, 1200)
PGCALL = ['Off', 'On']                                           # 661 Pager TX Call: 0x10F8 bit 30 = Off
PGRX = ['Off', 'On', 'Named', 'Monitor']                         # 662 Pager RX: 0x1780 bits 0-1 stored 1, 0, 2; Monitor bit 4
PGRX_F = [1, 0, 2, 16]                                           # stored 3 was Skyper (up to V2.07): On
PGCLOCK = ['Off', 'On']                                          # 663 Pager Clock: 0x1780 bit 2
RUBRIC = ['Off'] + [str(i) for i in range(1, 96)]                # 670-679 Rubric 1-10: 0x1788 r[10], 0xD7, XOR ^ 0x5A
RUBRIC_IDS = tuple(str(i) for i in range(670, 680))
PGRX_IDS = ('662', '663') + RUBRIC_IDS


def _rubrics(img):
    r = list(img[0x1788:0x1792])
    x = 0x5A
    for v in r:
        x ^= v
    if img[0x1792] != 0xD7 or img[0x1793] != x:
        return [0] * 10
    return [v if v <= 95 else 0 for v in r]
HOTSPOT = ['Off', 'Terminal', 'Hotspot']
HS_BITS = [0x00, 0x40, 0xC0]                                     # 0x80 (DMR Simplex up to V2.10) reads as Off


def _pair(img, a):
    return pair(img, a)


def _put_pair(out, a, v):
    out[a:a + 8] = struct.pack('<II', v & 0xFFFFFFFF, ~v & 0xFFFFFFFF)


def _trim(img):
    sel, nsel, learned = struct.unpack('<BBh', img[0x10EC:0x10F0])
    if sel ^ nsel != 0xFF or sel & 63 >= 42:
        return 0, 0x7FFF
    return sel, learned


def menu_value(img, m):
    """the value the form shows: int, list of ints (flags), str or [lo, hi]"""
    t, a = m['type'], m.get('addr')
    if t == 'choice':
        v = img[a] & m['mask']
        return v if v in dict(m['options']) or 'fallback' not in m else m['fallback']
    if t == 'flags':
        return [b for b, _ in m['options'] if img[a] >> b & 1]
    if t == 'number':
        v = (img[a] if m['size'] == 1 else struct.unpack('<H', img[a:a + 2])[0]) + m['off']
        return m['fallback'] if v > m['max'] and 'fallback' in m else v
    if t == 'text':
        return text(img[a:a + m['size']])
    if t == 'aprscall':
        return text(img[0x1200:0x1206]) + text(img[0x1206:0x1209])
    if t == 'vfo':
        lo, hi = struct.unpack('<II', img[a:a + 8])
        return [lo // 1_000_000, hi // 1_000_000 - 1]
    ric, ids, nx = pair(img, 0x10E4) or 0, pair(img, 0x10F0), pair(img, 0x10F8) or 0
    sel, learned = _trim(img)
    if m['id'] in PGRX_IDS:
        w = pair(img, 0x1780) or 0
        if m['id'] in RUBRIC_IDS:
            return _rubrics(img)[int(m['id']) - 670]
        return {'662': 3 if w & 16 else (1, 0, 2, 1)[w & 3], '663': w >> 2 & 1}[m['id']]
    return {'650': 0 if ric >> 28 & 1 else {1: 1, 2: 3}.get(ric >> 29 & 3, 2), '651': DMRRX_BITS.index(ric & 0x80800000), '652': ric >> 22 & 1, '653': ric >> 21 & 1, '654': (pair(img, 0x1780) or 0) >> 5 & 1, '660': {1: 0, 2: 2}.get(nx >> 28 & 3, 1), '661': 0 if nx >> 30 & 1 else 1, '992': (ric >> 24 & 15) ^ 1, '993': str(ids) if ids and 1 <= ids <= 16777215 else '',
            '994': str(nx & 0xFFFF) if nx & 0xFFFF else '', '995': str(ric & 0x1FFFFF) if ric & 0x1FFFFF else '',
            '996': (sel & 63 or 21) - 1, '997': HS_BITS.index(sel & 0xC0 if sel & 0x40 else 0),
            '998': f'{nx >> 16 & 0xFFF:03X}' if nx >> 16 & 0x8000 else 'Auto'}[m['id']]


def menu_text(img, m):
    """what the radio shows for it"""
    v, t = menu_value(img, m), m['type']
    if t == 'choice' or m['id'] in ('650', '651', '652', '653', '654', '660', '661', '992', '996', '997') + PGRX_IDS:
        opts = dict(m['options']) if t == 'choice' else \
            {'650': dict(enumerate(AGC)), '651': dict(enumerate(DMRRX)), '652': dict(enumerate(OVCM)), '653': dict(enumerate(YSFTX)), '654': dict(enumerate(YSFPOS)), '660': dict(enumerate(PGRATE)), '661': dict(enumerate(PGCALL)),
             '662': dict(enumerate(PGRX)), '663': dict(enumerate(PGCLOCK)),
             **{i: dict(enumerate(RUBRIC)) for i in RUBRIC_IDS}, '992': {i: str(i) for i in range(16)}, '996': dict(enumerate(TRIM)), '997': dict(enumerate(HOTSPOT))}[m['id']]
        return opts.get(v, f'stored {v}')
    if t == 'flags':
        return ', '.join(x for b, x in m['options'] if b in v) or 'None'
    if t == 'number':
        return m.get('display', {}).get(str(v), str(v))
    if t == 'vfo':
        return f'{v[0]} - {v[1]} MHz'
    return v or ('Not set' if t == 'od74' else '')


def menu_ranges(m):
    t, a = m['type'], m.get('addr')
    if t == 'aprscall':
        return [(0x1200, 0x1209)]
    if t == 'od74':
        return [(0x10EC, 0x10EE)] if m['id'] in ('996', '997') else [(a, a + 8)]
    return [(a, a + m['size'])]


def set_menu(img, sid, value):
    """a copy with the menu setting sid set from the form's value"""
    m = MENU_BY_ID.get(str(sid))
    if not m:
        raise ValueError('Unknown setting.')
    out, t, a, what = bytearray(img), m['type'], m.get('addr'), f'{m["menu"]} {m["label"]}'
    if t == 'choice':
        v = number(value, what, 0, 255)
        if v not in dict(m['options']):
            raise ValueError(f'{what}: not one of its choices.')
        out[a] = out[a] & ~m['mask'] & 0xFF | v
    elif t == 'flags':
        bits = {number(b, what, 0, 7) for b in (value or [])}
        if not bits <= {b for b, _ in m['options']}:
            raise ValueError(f'{what}: not one of its choices.')
        mask = sum(1 << b for b, _ in m['options'])
        out[a] = out[a] & ~mask & 0xFF | sum(1 << b for b in bits)
    elif t == 'number':
        v = number(value, what, m['min'], m['max'])
        if (v - m['min']) % m['step']:
            raise ValueError(f'{what} goes in steps of {m["step"]}.')
        raw = v - m['off']
        out[a:a + m['size']] = raw.to_bytes(m['size'], 'little')
    elif t in ('text', 'aprscall'):
        v = str(value or '').rstrip()
        if t == 'aprscall' or CS.get(m['cs'], '').upper() == CS.get(m['cs'], ''):
            v = v.upper()
        if len(v) > m['max']:
            raise ValueError(f'{what} is up to {m["max"]} characters.')
        bad = sorted(set(c for c in v if c not in CS[m['cs']]))
        if bad:
            raise ValueError(f'{what} can use {CS_TEXT[m["cs"]]}, not {"".join(bad)!r}.')
        if t == 'aprscall':                             # as the radio's setter: callsign + "-SSID" text
            call, dash, ssid = v.partition('-')
            if not re.fullmatch('[A-Z0-9]{1,6}', call) or dash and not re.fullmatch('[0-9]{1,2}', ssid) or \
                    dash and int(ssid) > 15:
                raise ValueError('APRS My Callsign is a callsign of up to 6 characters, with -1 to -15 if you use an SSID.')
            out[0x1200:0x1206] = call.encode().ljust(6, b'\0')
            out[0x1206:0x1209] = (dash + ssid).encode().ljust(3, b'\0') if ssid and int(ssid) else bytes(3)
        else:
            if m['id'] == '598' and not v:
                v = 'TEMP'                              # as on the radio (digi.c dgtalias_set)
            out[a:a + m['size']] = v.encode().ljust(m['size'], b'\0')
    elif t == 'vfo':
        lo, hi = (number(x, what, 1, 999) for x in value)
        band = VFO_BANDS[int(m['id'][-1], 36) - 10]
        if not band[0] <= lo <= hi < band[1]:
            raise ValueError(f'{m["label"]}: from {band[0]} to {band[1] - 1} MHz, lower first.')
        out[a:a + 8] = struct.pack('<II', lo * 1_000_000, (hi + 1) * 1_000_000)
    else:                                               # 0xD74, as src/arm/menu.c and trim.c do it
        sid = m['id']
        ric, nx = pair(img, 0x10E4) or 0, pair(img, 0x10F8) or 0
        if sid == '992':
            _put_pair(out, 0x10E4, ric & 0xF0FFFFFF | (number(value, what, 0, 15) ^ 1) << 24)
        elif sid == '650':
            v = number(value, what, 0, 3)                # Off, Low, Normal, High: bit 28 off, bits 29-30 level
            _put_pair(out, 0x10E4, ric & ~0x70000000 | (1 << 28 if v == 0 else {1: 1, 2: 0, 3: 2}[v] << 29))
        elif sid == '651':
            v = number(value, what, 0, 3)                # TG / TS / TG+TS Filter, Monitor: bits 31, 23
            _put_pair(out, 0x10E4, ric & ~0x80800000 | DMRRX_BITS[v])
        elif sid == '652':
            v = number(value, what, 0, 1)                # Off, On: bit 22
            _put_pair(out, 0x10E4, ric & ~0x00400000 | v << 22)
        elif sid == '653':
            v = number(value, what, 0, 1)                # DN, VW: bit 21
            _put_pair(out, 0x10E4, ric & ~0x00200000 | v << 21)
        elif sid == '654':
            v = number(value, what, 0, 1)                # Off, On: 0x1780 bit 5
            _put_pair(out, 0x1780, (pair(img, 0x1780) or 0) & ~0x20 | v << 5)
        elif sid in RUBRIC_IDS:
            r = _rubrics(img)
            r[int(sid) - 670] = number(value, what, 0, 95)
            x = 0x5A
            for v in r:
                x ^= v
            out[0x1788:0x1794] = bytes(r + [0xD7, x])
        elif sid in PGRX_IDS:
            w = pair(img, 0x1780) or 0
            if sid == '662':
                w = w & ~19 | PGRX_F[number(value, what, 0, 3)]
            else:
                w = w & ~4 | number(value, what, 0, 1) << 2
            _put_pair(out, 0x1780, w)
        elif sid == '660':
            v = number(value, what, 0, 2)                # 512, 1200, 2400: 0x10F8 bits 28-29
            _put_pair(out, 0x10F8, nx & ~0x30000000 | PGRATE_F[v] << 28)
        elif sid == '661':
            v = number(value, what, 0, 1)                # Off, On: 0x10F8 bit 30 = Off
            _put_pair(out, 0x10F8, nx & ~0x40000000 | (1 - v) << 30)
        elif sid == '995':
            v = number(value, what, 1, 2097151) if str(value).strip() else 0
            _put_pair(out, 0x10E4, ric & 0xFFE00000 | v)
        elif sid == '993':
            if str(value).strip():
                _put_pair(out, 0x10F0, number(value, what, 1, 16777215))
            else:
                out[0x10F0:0x10F8] = b'\xff' * 8
        elif sid == '994':
            v = number(value, what, 1, 65535) if str(value).strip() else 0
            _put_pair(out, 0x10F8, nx & 0xFFFF0000 | v)
        elif sid == '998':
            v = str(value or '').strip().upper()
            if v in ('', 'AUTO'):
                w = (nx >> 16) & 0xFFF if not nx >> 16 & 0x8000 else 0
            elif re.fullmatch('[0-9A-F]{1,3}', v):
                w = 0x8000 | int(v, 16)
            else:
                raise ValueError('P25 NAC is Auto or 1 to 3 hex digits, 000 to FFF.')
            _put_pair(out, 0x10F8, nx & 0x7000FFFF | w << 16)      # bits 28-30: 660 / 661
        else:
            sel, learned = _trim(img)
            if sid == '996':
                sel = sel & 0xC0 | number(value, what, 0, 40) + 1
            else:
                sel = sel & 0x3F | HS_BITS[number(value, what, 0, 2)]
            out[0x10EC:0x10F0] = struct.pack('<BBh', sel, sel ^ 0xFF, learned)
    return bytes(out)


def menu(img):
    return [{'id': m['id'], 'value': menu_value(img, m), 'text': menu_text(img, m)} for m in MENU]


def menu_areas():
    return [(a, b, False) for m in MENU for a, b in menu_ranges(m)] + [(0x10EE, 0x10F0, False)]


# ---------------------------------------------------------------- D-STAR repeater list and callsign list
# Both are doubly linked lists in display order. The radio rebuilds them at power-on and
# shows an empty repeater list, or ERASES the whole callsign list, if a link is out of range or the chain loops; check()
# runs before every write. Edits keep entries in their slots, as the radio's own add / delete / move do.

RPT, RPT_N, RPT_HT = 0x2A000, 1500, 0x493F0
CSL, CSL_N, CSL_HT = 0x25000, 300, 0x493F4
RPT_NAMES = {'continent': (0x4A000, 6), 'country': (0x4A100, 150), 'area': (0x4AB00, 300)}
RPT_FREE = bytes(0x30) + b'\xff' * 8 + bytes(8) + b'\xfb' + b'\xff' * 9 + b'\x00\xf0' + b'\xff' * 4
CSL_FREE = bytes(0x3B) + b'\xff' * 5


def rpt_addr(i):
    return RPT + i // 3 * 0x100 + i % 3 * 0x50


def csl_addr(i):
    return CSL + 0x40 * i


KINDS = {'rpt': (rpt_addr, RPT_N, 0x50, RPT_HT, lambda r: not r[0x4B] & 0x10, RPT_FREE),
         'csl': (csl_addr, CSL_N, 0x40, CSL_HT, lambda r: r[0x3B] == 0, CSL_FREE)}


def chain(img, kind):
    """the entries in display order; raises ValueError if the radio would reject the list"""
    addr, n, size, ht, used, _ = KINDS[kind]
    head, tail = struct.unpack('<HH', img[ht:ht + 4])
    want = {i for i in range(n) if used(img[addr(i):addr(i) + size])}
    order, i, prev = [], head, 0xFFFF
    what = 'repeater list' if kind == 'rpt' else 'callsign list'
    while i != 0xFFFF:
        if i >= n or len(order) >= n or i in order:
            raise ValueError(f'The {what} links are broken at entry {i}.')
        r = img[addr(i):addr(i) + size]
        p, nx = struct.unpack('<HH', r[size - 4:size])
        if p != prev or i not in want:
            raise ValueError(f'The {what} links are broken at entry {i}.')
        order.append(i)
        prev, i = i, nx
    if set(order) != want or (order and tail != order[-1]) or (not order and tail != 0xFFFF):
        raise ValueError(f'The {what} has entries that are not linked in.')
    return order


def check(img):
    for k in KINDS:
        chain(img, k)
    calls = [text(img[csl_addr(i) + 0x10:csl_addr(i) + 0x18]) for i in chain(img, 'csl')]
    if len(set(calls)) != len(calls):
        raise ValueError('Two callsign list entries have the same callsign; the radio does not allow that.')


def _relink(out, kind, order):
    addr, n, size, ht, _, _ = KINDS[kind]
    for k, i in enumerate(order):
        a = addr(i) + size - 4
        out[a:a + 4] = struct.pack('<HH', order[k - 1] if k else 0xFFFF, order[k + 1] if k + 1 < len(order) else 0xFFFF)
    out[ht:ht + 4] = struct.pack('<HH', order[0], order[-1]) if order else b'\xff' * 4


def _latlon(deg, mins, frac, neg, pos_c, neg_c):
    return f'{deg} {mins:02d}.{frac:04d} {neg_c if neg else pos_c}'


def repeater(img, i):
    a = rpt_addr(i)
    r = img[a:a + 0x50]
    freq, offs = struct.unpack('<II', r[0x30:0x38])
    acc = r[0x41]
    return {'i': i, 'name': text(r[0:16]), 'sub': text(r[16:32]), 'call': text(r[32:40]), 'gw': text(r[40:48]),
            'freq': freq, 'offset': offs, 'duplex': r[0x43] if r[0x43] < 3 else 0,
            'acc': acc if acc < 3 else 0,
            'lat': _latlon(r[0x38], r[0x39], struct.unpack('<H', r[0x3A:0x3C])[0], r[0x40] & 4, 'N', 'S') if acc in (1, 2) else '',
            'lon': _latlon(r[0x3C], r[0x3D], struct.unpack('<H', r[0x3E:0x40])[0], r[0x40] & 8, 'E', 'W') if acc in (1, 2) else '',
            'utc': r[0x42] - 0x38 if r[0x42] <= 0x70 else 0, 'continent': r[0x46], 'country': r[0x47],
            'area': struct.unpack('<H', r[0x48:0x4A])[0], 'skip': bool(r[0x4B] & 1)}


def callsign(img, i):
    a = csl_addr(i)
    return {'i': i, 'name': text(img[a:a + 16]), 'call': text(img[a + 16:a + 24]), 'comment': text(img[a + 24:a + 56])}


def rpt_names(img):
    return {k: [text(img[a + 16 * j:a + 16 * j + 16]) for j in range(n)] for k, (a, n) in RPT_NAMES.items()}


def dstar_lists(img):
    try:
        r = [repeater(img, i) for i in chain(img, 'rpt')]
        rerr = ''
    except ValueError as e:
        r, rerr = [], str(e)
    try:
        c = [callsign(img, i) for i in chain(img, 'csl')]
        cerr = ''
    except ValueError as e:
        c, cerr = [], str(e)
    return {'repeaters': r, 'rpt_error': rerr, 'rpt_names': rpt_names(img), 'callsigns': c, 'csl_error': cerr}


def _str(v, what, n, cs, upper=False, need=False):
    v = str(v or '').rstrip()
    if upper:
        v = v.upper()
    if len(v) > n:
        raise ValueError(f'{what} is up to {n} characters.')
    bad = sorted(set(c for c in v if c not in CS[cs]))
    if bad:
        raise ValueError(f'{what} can use {CS_TEXT[cs]}, not {"".join(bad)!r}.')
    if need and not v.strip():
        raise ValueError(f'Give the {what.lower()}.')
    return v


def _pos(v, what, top):
    """'40 26.7670 N' (degrees, minutes with 4 decimals, hemisphere) or decimal degrees '-40.4461'"""
    v = str(v or '').strip().upper()
    m = re.fullmatch(r'(\d{1,3})\s+(\d{1,2})(?:\.(\d{1,4}))?\s*([NSEW])', v)
    if m:
        deg, mins, frac, h = int(m[1]), int(m[2]), int((m[3] or '').ljust(4, '0')), m[4]
        neg = h in 'SW'
    else:
        m = re.fullmatch(r'(-?)(\d{1,3}(?:\.\d+)?)', v)
        if not m:
            raise ValueError(f'{what}: write it as degrees and minutes with N/S/E/W, such as 40 26.7670 N, or as decimal degrees.')
        x, neg = float(m[2]), bool(m[1])
        deg, mins = int(x), int((x - int(x)) * 60)
        frac = round(((x - int(x)) * 60 - mins) * 10000)
        if frac == 10000:
            mins, frac = mins + 1, 0
        if mins == 60:
            deg, mins = deg + 1, 0
    if deg > top or mins > 59 or deg == top and (mins or frac):
        raise ValueError(f'{what} is out of range.')
    return deg, mins, frac, neg


def set_repeater(img, i, s):
    """a copy with repeater entry i set from the form s (i None: a new entry at the end of the list)"""
    out = bytearray(img)
    order = chain(img, 'rpt')
    if i is None:
        free = [j for j in range(RPT_N) if j not in set(order)]
        if not free:
            raise ValueError('The repeater list is full (1500).')
        i, new = free[0], True
    else:
        i = number(i, 'Entry', 0, RPT_N - 1)
        if i not in order:
            raise ValueError('That repeater is not in the list.')
        new = False
    a = rpt_addr(i)
    r = bytearray(img[a:a + 0x50]) if not new else bytearray(RPT_FREE)
    old = repeater(img, i) if not new else {}
    names = rpt_names(img)
    same = lambda k: not new and str(s.get(k, '')).strip() == str(old.get(k, '')).strip()     # keep its bytes
    if not same('name'):
        r[0:16] = _str(s.get('name'), 'Name', 16, 'latin').encode('latin1').ljust(16, b'\0')
    if not same('sub'):
        r[16:32] = _str(s.get('sub'), 'Sub name', 16, 'latin').encode('latin1').ljust(16, b'\0')
    if not same('call'):
        r[32:40] = _str(s.get('call'), 'Repeater callsign', 8, 'dstar', True, True).ljust(8).encode()
    if not same('gw'):
        r[40:48] = _str(s.get('gw'), 'Gateway', 8, 'dstar', True).ljust(8).encode()
    freq = mhz(s.get('freq'), 'The frequency')
    duplex = number(s.get('duplex', 0), 'Duplex', 0, 2)
    offs = mhz(s.get('offset') or 0, 'The offset') if duplex else 0
    if new or (freq, duplex, offs) != (old['freq'], old['duplex'], old['offset'] if old['duplex'] else 0):
        if not 100_000 <= freq < 1_300_000_000:
            raise ValueError('The frequency must be from 0.1 to 1300 MHz.')
        if duplex and not 0 < offs < 1_000_000_000:
            raise ValueError('Give the offset in MHz.')
        r[0x30:0x38] = struct.pack('<II', freq, offs)
        r[0x43] = duplex
    acc = number(s.get('acc', 0), 'Position accuracy', 0, 2)
    if same('acc') and same('lat') and same('lon'):
        pass
    elif acc:
        r[0x41] = acc
        la, lo = _pos(s.get('lat'), 'Latitude', 90), _pos(s.get('lon'), 'Longitude', 180)
        r[0x38:0x40] = bytes([la[0], la[1]]) + struct.pack('<H', la[2]) + bytes([lo[0], lo[1]]) + struct.pack('<H', lo[2])
        r[0x40] = 0xF3 | (4 if la[3] else 0) | (8 if lo[3] else 0)
    else:
        r[0x41] = 0
        r[0x38:0x40] = b'\xff' + bytes(7)
        r[0x40] &= 0xF3
    if not same('utc'):
        r[0x42] = 0x38 + number(s.get('utc', 0), 'UTC offset', -56, 56)
    for k, top in (('continent', 6), ('country', 150), ('area', 300)):
        if same(k):
            continue
        v = number(s.get(k), k.capitalize(), 0, top - 1)
        if not names[k][v]:
            raise ValueError(f'{k.capitalize()} {v} has no name in the repeater groups. Choose a named one.')
        if k == 'area':
            r[0x48:0x4A] = struct.pack('<H', v)
        else:
            r[0x46 if k == 'continent' else 0x47] = v
    if new:
        r[0x4B] = 0xEE
    r[0x4B] = r[0x4B] & ~0x11 & 0xFF | bool(s.get('skip'))
    if new:
        r[0x44:0x46], r[0x4A] = b'\xff\xff', 0
    out[a:a + 0x50] = r
    if new:
        order = order + [i]
        _relink(out, 'rpt', order)
    return bytes(out)


def set_callsign(img, i, s):
    out = bytearray(img)
    order = chain(img, 'csl')
    if i is None:
        free = [j for j in range(CSL_N) if j not in set(order)]
        if not free:
            raise ValueError('The callsign list is full (300).')
        i, new = free[0], True
    else:
        i = number(i, 'Entry', 0, CSL_N - 1)
        if i not in order:
            raise ValueError('That callsign is not in the list.')
        new = False
    a = csl_addr(i)
    r = bytearray(img[a:a + 0x40]) if not new else bytearray(CSL_FREE)
    call = _str(s.get('call'), 'Callsign', 8, 'dstar', True, True)
    if any(callsign(img, j)['call'] == call.rstrip() for j in order if j != i):
        raise ValueError(f'{call} is already in the callsign list.')
    old = callsign(img, i) if not new else {}
    for k, o, n, what in (('name', 0, 16, 'Name'), ('comment', 24, 32, 'Comment')):
        if new or str(s.get(k, '')).rstrip() != old[k]:
            r[o:o + n] = _str(s.get(k), what, n, 'latin').encode('latin1').ljust(n, b'\0')
    if new or call.rstrip() != old['call']:
        r[16:24] = call.ljust(8).encode()
    if new:
        r[0x38:0x3B], r[0x3B] = b'\xff' * 3, 0
    out[a:a + 0x40] = r
    if new:
        _relink(out, 'csl', order + [i])
    return bytes(out)


def list_delete(img, kind, i):
    addr, n, size, _, _, free = KINDS[kind]
    order = chain(img, kind)
    i = number(i, 'Entry', 0, n - 1)
    if i not in order:
        raise ValueError('That entry is not in the list.')
    out = bytearray(img)
    out[addr(i):addr(i) + size] = free
    _relink(out, kind, [j for j in order if j != i])
    return bytes(out)


def list_move(img, kind, i, step):
    """move entry i up (-1) or down (+1) in the display order"""
    order, i = chain(img, kind), number(i, 'Entry', 0, KINDS[kind][1] - 1)
    if i not in order:
        raise ValueError('That entry is not in the list.')
    k = order.index(i)
    j = k + (1 if step > 0 else -1)
    if not 0 <= j < len(order):
        return img
    order[k], order[j] = order[j], order[k]
    out = bytearray(img)
    _relink(out, kind, order)
    return bytes(out)


def set_rpt_name(img, kind, j, name):
    a, n = RPT_NAMES[kind]
    j = number(j, 'Entry', 0, n - 1)
    v = _str(name, 'Name', 16, 'latin')
    if not v and any(r[kind] == j for r in dstar_lists(img)['repeaters']):
        raise ValueError('Repeaters use this name, so it cannot be empty.')
    out = bytearray(img)
    out[a + 16 * j:a + 16 * j + 16] = v.encode('latin1').ljust(16, b'\0')
    return bytes(out)


# ---------------------------------------------------------------- what may be written

# (start, end, strict). Strict blocks hold only codeplug data: the radio must still hold exactly what was read.
# Other blocks also hold values the radio changes by itself (current frequency, menu position ...): only the bytes
# that were edited are written, and only if the radio still holds their old value.
CHANNEL_AREAS = [(NAMES, NAMES + 16 * 1101, True), (RECORDS, RECORDS + (ALL + 5) // 6 * 256, True),
                 (CALL_NAMES, CALL_NAMES + 16 * 6, False)]
FLAG_AREA = (FLAGS, FLAGS + 4 * ALL, True)
AREAS = CHANNEL_AREAS + [(GROUP_NAMES, GROUP_NAMES + 16 * GROUPS, False)] + list_areas() + menu_areas() + \
    [(CSL, CSL + 0x40 * CSL_N, True), (RPT, RPT_HT, True), (0x4A000, 0x4A060, False), (0x4A100, 0x4AA60, False),
     (0x4AB00, 0x4BDC0, False), FLAG_AREA, (RPT_HT, RPT_HT + 8, True)]      # flags, then the list heads, last


def area(addr):
    return next((x for x in AREAS if x[0] <= addr < x[1]), None)


def strict(block):
    """the 256-byte block holds only data the editor owns"""
    return all(a and a[2] for a in (area(block), area(block + 255)))


def blocks(a, b):
    """256-byte blocks to write, in a safe order: names, records and settings first, the in-use flags last"""
    diff = [i for i in range(0, IMAGE_SIZE, 256) if a[i:i + 256] != b[i:i + 256]]
    outside = [i for i in diff for j in range(256) if a[i + j] != b[i + j] and not area(i + j)]
    if outside:
        raise ValueError(f'This codeplug has changes at 0x{outside[0]:05X}, which the editor does not write.')
    if any(a[x:x + n] != b[x:x + n] for x, n in ((CSL, 0x40 * CSL_N), (RPT, RPT_HT - RPT + 8))):
        check(b)                                  # never write lists the radio would empty or erase
    first = {i: next(i + j for j in range(256) if a[i + j] != b[i + j]) for i in diff}
    last = {i: any(a[x] != b[x] for x in range(RPT_HT, RPT_HT + 8) if i <= x < i + 256) for i in diff}
    return sorted(diff, key=lambda i: (last[i], AREAS.index(area(first[i])), i))


def merge(block, base, new, cur):
    """what to write into one block: new, if the radio (cur) still holds base where it matters; None = conflict"""
    if strict(block):
        return new if cur == base else None
    out = bytearray(cur)
    for j in range(256):
        if base[j] != new[j]:
            if cur[j] != base[j]:
                return None
            out[j] = new[j]
    return bytes(out)
