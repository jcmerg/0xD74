#!/usr/bin/env python3
"""Tests for editor/codeplug.py, the reference for the browser editor's codeplug.js (editor/web). No radio and no
personal data: codeplugs are made here.
The mode rules are compared with the firmware's own C code (src/arm/ui.c), compiled for this computer."""
import os
import random
import struct
import subprocess
import tempfile

import codeplug as cp

HERE = os.path.dirname(os.path.abspath(__file__))


def blank():
    return bytearray(b'\xff' * cp.IMAGE_SIZE)


def put(img, n, name, freq, b9=0, b10=0, ur='CQCQCQ', offs=0, b11=8, b12=8, b13=0, b14=0, group=0, skip=0):
    img[cp.FLAGS + 4 * n:cp.FLAGS + 4 * n + 4] = bytes([2, skip, group, 0xFF])
    o = cp.RECORDS + n // 6 * 256 + n % 6 * 40
    img[o:o + 40] = struct.pack('<II', freq, offs) + bytes([0x50, b9, b10, b11, b12, b13, b14]) + \
        ur.encode().ljust(8, b'\0') + b'DIRECT\0\0' * 2 + b'\0'
    img[cp.NAMES + 16 * n:cp.NAMES + 16 * n + 16] = name.encode().ljust(16, b'\0')


def test_channels():
    img = blank()
    put(img, 0, 'CITY RPT CC7', 438725000, 0x10, 2, 'TG91', 5000000, group=3)
    put(img, 7, 'DMR CC16', 433000000, 0, 0)
    put(img, 999, 'TONES', 146520000, 0x68, 0x80, b11=0x14)
    put(img, 13, 'DCS', 146520000, 0, 0x20, b13=103)
    put(img, 14, 'ODD', 146520000, 0, 4, offs=147000000, skip=1)
    d = cp.decode(bytes(img)); c = {x['n']: x for x in d['channels']}
    assert sorted(c) == [0, 7, 13, 14, 999]
    assert (c[0]['mode'], c[0]['target'], c[0]['slot'], c[0]['cc'], c[0]['tx'], c[0]['group']) == ('DMR', '91', 2, 7, 433725000, 3)
    assert c[7]['mode'] == 'DMR' and c[7]['rxonly'] and c[7]['cc'] == 1 and len(c[7]['warn']) == 2
    assert c[999]['stock'] == 'NFM' and c[999]['tone'] == 'Tone 131.8'
    assert c[13]['tone'] == 'DCS 754' and c[14]['tx'] == 147000000 and c[14]['shift'] == 'split' and c[14]['skip']
    assert len(cp.TONES) == 42 and len(cp.DCS) == 104


def test_settings():
    img = blank(); s = cp.settings(img)
    assert (s['dmr_id'], s['dmr_cc'], s['nxdn_id'], s['p25_nac'], s['pager_ric'], s['mmdvm']) == (0, 1, 0, 'Auto', 0, 'Off')
    def w(a, v): img[a:a + 8] = struct.pack('<II', v, v ^ 0xFFFFFFFF)
    w(0x10E4, (7 ^ 1) << 24 | 1234); w(0x10F0, 1234567); w(0x10F8, 0x8293 << 16 | 4242)
    img[0x10EC:0x10F0] = struct.pack('<BBh', 0x80 | 25, 0xFF ^ (0x80 | 25), 327)
    s = cp.settings(img)
    assert (s['dmr_cc'], s['pager_ric'], s['dmr_id'], s['nxdn_id'], s['p25_nac']) == (7, 1234, 1234567, 4242, '293')
    assert (s['tx_trim'], s['mmdvm']) == ('+200 Hz', 'Off')


def test_bad_files():
    for b in (b'', b'\xff' * 100, bytes([1]) * cp.IMAGE_SIZE, os.urandom(cp.IMAGE_SIZE)):
        try:
            cp.decode(b)
        except ValueError:
            continue
        raise AssertionError('accepted a bad file')


def test_rules_match_firmware():
    src = open(os.path.join(HERE, '../src/arm/ui.c')).read()
    def cut(a, b): i = src.index(a); return src[i:src.index(b, i)]
    c = '''#include <stdio.h>
#include <string.h>
#include <stdint.h>
static char nm[17], urc[9];
#define UR_CALL(b) ((const volatile uint8_t *)urc)
static const volatile uint8_t *band_name(uint32_t b) { (void)b; return (const volatile uint8_t *)nm; }
''' + cut('static int name_has(', 'static const volatile uint8_t *band_name') + cut('static int name_word(', 'uint32_t cc_get(void);') + \
        'typedef struct { int kind, flco, slot; uint32_t dst, dst2; } urmode_t;\n' + cut('static void parse_ur(', 'static char *put_dec(') + '''
int main(void) { char l[64]; urmode_t m;
  while (fgets(l, sizeof l, stdin)) { l[strcspn(l, "\\n")] = 0; char *t = strchr(l, '|'); *t++ = 0;
    memset(urc, 0, 9); memset(nm, 0, 17); strncpy(urc, l, 8); strncpy(nm, t, 16); parse_ur(0, &m);
    printf("%d %d %d %u %d\\n", m.kind, m.flco, m.slot, m.dst, name_word(0, "CC", 15)); } return 0; }'''
    rnd = random.Random(74)
    cases = [(u, n) for u in ('CQCQCQ', '', 'T', 'P', 'U', 'TG', 'TG0', 'TG91', 'T91/1', 'TG91/3', 'PC9990', 'P2510', 'P2570000',
                              'PC2510', 'P25', 'U123', 'UA1', 'YSF', 'YSF99', 'YSF100', 'YSFX', 'NX', 'NX202', 'NX202/5', 'NX202/64',
                              'NXPC412', 'NX70000', 'NX5/', 'M17', 'M17ECHO', 'M17672E', '/91', 'TG91/', 'T9999999', 'PC', 'NX1/007', 'NX26363', 'NX26363/', 'NXP41280', 'NXP412/3', 'NXPX1', 'N26363/6', 'N202', 'N0', 'N0CALL', 'N26363/', 'N1/64', 'NP412', 'N')
             for n in ('', 'CC7', 'RPT CC12 TS1', 'ts1 cc0', 'CC16 CC3', 'CC7B', 'XCC7', 'A-CC03-TS01', 'CC1234', 'ABCDEFGHIJKLCC99',
                       'TS1', 'TS2', 'CC', 'CC CC5', 'ABCDEFGHIJKL CC9', 'ABCDEFGHIJKLM CC'[:16], 'TS001', 'CC015', 'RAN26', 'ECHO RAN26', 'ran06 X', 'RAN64', 'RAN64 RAN5', 'XRAN5', 'RAN', 'ABCDEFGHIJK RAN9', 'ABCDEFGHIJKL RAN9'[:16], 'RAN1234', 'CC7 RAN12')]
    al = 'TGPCUNXYSFM17 290/5A'
    for _ in range(60000):
        cases.append((''.join(rnd.choice(al) for _ in range(rnd.randint(0, 8))).rstrip(),
                      ''.join(rnd.choice(('C', 'T', 'S', 'c', 't', ' ', '0', '1', '2', '3', '-', 'A', 'RAN', 'ran')) for _ in range(rnd.randint(0, 16)))[:16].rstrip()))
    with tempfile.TemporaryDirectory() as t:
        open(t + '/r.c', 'w').write(c)
        subprocess.run(['cc', '-w', '-o', t + '/r', t + '/r.c'], check=True)
        out = subprocess.run([t + '/r'], input=''.join(f'{u}|{n}\n' for u, n in cases), capture_output=True, text=True, check=True).stdout
    kinds = ['D-STAR', 'DMR', 'YSF', 'NXDN', 'M17', 'P25']
    for (u, n), line in zip(cases, out.splitlines(), strict=True):
        kind, flco, slot, dst, cc = map(int, line.split()); p = cp.parse_ur(u, n); ctx = (u, n, line, p)
        assert p['mode'] == kinds[kind], ctx
        assert (cp.name_word(n, 'CC', 15) if cp.name_word(n, 'CC', 15) is not None else -1) == cc, ctx
        if kind in (1, 3, 5): assert int(p['target']) == dst and p['private'] == bool(flco), ctx
        if kind == 1: assert p['slot'] == slot and p['cc'] == (None if cc < 0 else cc), ctx
        if kind == 2: assert p['dgid'] == dst, ctx
        if kind == 3: assert p['ran'] == slot, ctx
    print(f'  {len(cases)} UR call / name pairs agree with the firmware')


def test_edit():
    img = bytes(blank()); F = dict(freq='438.725', shift='-', offset='5', group=3)
    def one(n=5, base=img, **k): d = cp.edit(base, n, {**F, **k}); return d, cp.channel(d, n)
    d, c = one(mode='DMR', name='PARROT', target='9990', private=True, slot=2, cc=1)
    assert (c['name'], c['ur'], c['slot'], c['cc'], c['tx'], c['group'], c['stock']) == ('PARROT CC1', 'PC9990', 2, 1, 433725000, 3, 'DV')
    assert cp.changed(img, d) == [5] and cp.blocks(img, d) == [0x10000, 0x4000, 0x2000]
    assert one(mode='DMR', name='A', target=91, slot=1)[1]['ur'] == 'TG91/1'
    c = one(mode='DMR', name='A', target=3100123, slot=1, cc=12)[1]; assert (c['name'], c['ur'], c['slot'], c['cc']) == ('A CC12 TS1', 'T3100123', 1, 12)
    c = one(mode='DMR', name='TS1 CC3 RPT', target=91, slot=2, cc=7)[1]; assert (c['name'], c['slot'], c['cc']) == ('CC7 RPT', 2, 7)
    assert one(mode='DMR', name='RPT CC3', target=91, cc='')[1]['name'] == 'RPT'
    assert one(mode='NXDN', name='N', target=202, ran=5)[1]['ur'] == 'NX202/5' and one(mode='P25', name='P', target=10)[1]['ur'] == 'P2510'
    c = one(mode='NXDN', name='A', target=26363, ran=6)[1]; assert (c['name'], c['ur'], c['ran']) == ('A', 'N26363/6', 6)
    c = one(mode='NXDN', name='ECHO', target=26363, ran=26)[1]; assert (c['name'], c['ur'], c['ran']) == ('ECHO RAN26', 'NX26363', 26)
    c = one(mode='NXDN', name='ECHO RAN26', target=26363, ran=1)[1]; assert (c['name'], c['ur'], c['ran']) == ('ECHO', 'NX26363', 1)
    c = one(mode='NXDN', name='A', target=65535, private=True, ran=63)[1]; assert (c['name'], c['ur'], c['ran'], c['private']) == ('A RAN63', 'NXP65535', 63, True)
    assert one(mode='YSF', name='Y', dgid=12)[1]['dgid'] == 12 and one(mode='M17', name='M', target='echo')[1]['target'] == 'ECHO'
    for u in ('       U', 'REF001CL', '/N0CALL', 'CQCQCQ'): assert one(mode='D-STAR', name='D', ur=u)[1]['ur'] == u
    d, c = one(mode='D-STAR', name='D', ur='CQCQCQ', path='repeater', rpt1='n0call b', rpt2='N0CALL G')
    assert (c['stock'], c['rpt1'], c['rpt2'], c['warn']) == ('DR', 'N0CALL B', 'N0CALL G', []) and d[cp.RECORDS + 5 * 40 + 23:][:16] == b'N0CALL BN0CALL G'
    c = cp.channel(cp.edit(d, 5, {**F, 'mode': 'D-STAR', 'name': 'D', 'path': 'direct'}), 5); assert c['stock'] == 'DV' and 'hotspots ignore' in c['warn'][0]
    assert one(mode='D-STAR', name='D', path='repeater', rpt1='W1AW B', rpt2='W1AW G')[1]['rpt1'] == 'W1AW   B'
    for rpt in ('', 'DIRECT', 'N0CALL', 'B'):
        try: one(mode='D-STAR', name='D', path='repeater', rpt1=rpt, rpt2='N0CALL G'); raise AssertionError(rpt)
        except ValueError: pass
    d, c = one(mode='NFM', name='F', freq='146.52', shift='', tone='CTCSS 100.0'); assert c['tone'] == 'CTCSS 100.0' and c['stock'] == 'NFM' and c['tx'] == c['freq']
    c = one(mode='FM', name='DMR CC4 X', shift='')[1]; assert c['rxonly'] and c['mode'] == 'DMR' and c['cc'] == 4
    # an edit changes only what it says; saving a channel unchanged changes nothing
    e = cp.edit(d, 5, dict(name='F', mode='NFM', freq='146.520', shift='', tone='CTCSS 100.0', group=3)); assert e == d
    e = cp.edit(d, 5, None); assert cp.channel(e, 5) is None and cp.changed(d, e) == [5]
    for bad in (dict(mode='DMR', name='A', target=91, cc=16), dict(mode='DMR', name='A', target=0), dict(mode='DMR', name='A', target='x'),
                dict(mode='DMR', name='A', target=2512345, private=True), dict(mode='DMR', name='ABCDEFGHIJKLMNOP', target=91, cc=7),
                dict(mode='D-STAR', name='A', ur='TG91'), dict(mode='FM', name=''), dict(mode='FM', name='A', freq='999'),
                dict(mode='FM', name='A', freq='146.5203'), dict(mode='FM', name='\u00e9'), dict(mode='NXDN', name='ABCDEFGHIJKLM', target=26363, ran=26),
                dict(mode='FM', name='A', tone='Tone 1.0'), dict(mode='M17', name='A', target='TOOLONG'), dict(mode='X', name='A'), dict(mode='FM', name='A', offset='0')):
        try: one(**bad)
        except ValueError: continue
        raise AssertionError(bad)
    other = bytearray(img); other[0x4E010] = 0                                  # calibration: never written
    try: cp.blocks(img, bytes(other)); raise AssertionError('settings change accepted')
    except ValueError: pass


def test_edit_random():
    """what goes in comes out, for thousands of random channels"""
    rnd = random.Random(9); img = bytes(blank()); n_ok = 0
    for _ in range(4000):
        mode = rnd.choice(('DMR', 'DMR', 'P25', 'NXDN', 'YSF', 'M17')); pr = rnd.random() < .4
        s = dict(mode=mode, name=rnd.choice(('RPT', 'CITY CC3', 'A TS1', 'HILL CC5 TS2', 'LONGER NAME', 'R RAN7')), freq='438.725', private=pr,
                 target=rnd.choice('AB12') if mode == 'M17' else rnd.randint(1, 10 ** rnd.randint(1, 4 if mode in ('P25', 'NXDN') else 7)) if mode != 'NXDN' or rnd.random() < .5 else rnd.randint(10000, 65535),
                 slot=rnd.randint(1, 2), cc=rnd.choice((None, 0, 1, 9, 15)), ran=rnd.randint(0, 63), dgid=rnd.randint(0, 99), n=0)
        n = rnd.randrange(1000)
        try: c = cp.channel(cp.edit(img, n, s), n)
        except ValueError: continue
        n_ok += 1
        assert c['mode'] == mode and len(c['name']) <= 16
        if mode == 'DMR': assert (c['target'], c['private'], c['slot'], c['cc']) == (str(s['target']), pr, s['slot'], s['cc']), (s, c)
        if mode in ('P25', 'NXDN'): assert (c['target'], c['private']) == (str(s['target']), pr)
        if mode == 'NXDN': assert c['ran'] == s['ran']
        if mode == 'YSF': assert c['dgid'] == s['dgid']
    assert n_ok > 3000, n_ok


def test_groups():
    base = bytearray(blank()); put(base, 0, 'A', 146520000, group=4)
    base[cp.GROUP_NAMES + 16 * 4:cp.GROUP_NAMES + 16 * 5] = b'GRP-4'.ljust(16, b'\0'); base = bytes(base)
    new = cp.set_group(base, 4, 'Repeaters North')
    assert cp.decode(new)['groups'][4] == 'Repeaters North' and cp.blocks(base, new) == [cp.GROUP_NAMES]
    assert cp.group_name(cp.set_group(new, 4, ''), 4) == 'GRP-4' and cp.group_name(cp.set_group(new, 29, 'X' * 16), 29) == 'X' * 16
    for bad in ('X' * 17, 'caf\u00e9'):
        try: cp.set_group(base, 4, bad); raise AssertionError(bad)
        except ValueError: pass
    try: cp.set_group(base, 30, 'x'); raise AssertionError('group 30')
    except ValueError: pass
    # a group name shares its block with data the radio may change: only the edited bytes are written
    cur = bytearray(base); cur[cp.GROUP_NAMES + 16 * 10] = 0x41                  # group 10 renamed on the radio
    a = cp.GROUP_NAMES
    m = cp.merge(a, base[a:a + 256], new[a:a + 256], bytes(cur[a:a + 256]))
    assert m[16 * 4:16 * 5] == new[a + 64:a + 80] and m[16 * 10] == 0x41 and m[:64] == base[a:a + 64]
    cur[a + 64] = 0x5A                                                         # renamed on the radio meanwhile: conflict
    assert cp.merge(a, base[a:a + 256], new[a:a + 256], bytes(cur[a:a + 256])) is None
    # the channel blocks stay strict
    ch = cp.edit(base, 0, dict(mode='FM', name='B', freq='146.52'))
    c2 = bytearray(base); c2[cp.NAMES + 16 * 1] = 0x41
    assert cp.strict(cp.NAMES) and not cp.strict(cp.GROUP_NAMES)
    assert cp.merge(cp.NAMES, base[cp.NAMES:cp.NAMES + 256], ch[cp.NAMES:cp.NAMES + 256], bytes(c2[cp.NAMES:cp.NAMES + 256])) is None


def test_settings_menu():
    img = bytes(blank())
    by = cp.MENU_BY_ID
    # every setting decodes an erased image and takes its own value back (erased VFO limits, 0xFF selectors and an
    # empty APRS callsign are refused: a radio never holds them, the full reset writes them)
    for m, x in zip(cp.MENU, cp.menu(img)):
        if m['type'] != 'vfo' and x['value'] not in (255, ''):
            cp.set_menu(img, m['id'], x['value'])
    # choice with a stored order that is not the list order (900 Backlight Control: 2 Auto, 3 Auto(DC-IN), 0 Manual, 1 On)
    e = cp.set_menu(img, '900', 0); assert e[0x1060] == 0 and cp.menu_text(e, by['900']) == 'Manual'
    try: cp.set_menu(img, '900', 7); raise AssertionError('900 = 7')
    except ValueError: pass
    # bits: 997 keeps 996 in the same byte, and the check byte follows
    e = cp.set_menu(cp.set_menu(img, '996', 21), '997', 2)
    assert e[0x10EC] == 0xC0 | 22 and e[0x10ED] == e[0x10EC] ^ 0xFF and cp.menu_text(e, by['996']) == '+50 Hz', e[0x10EC:0x10F0]
    assert cp.menu_text(e, by['997']) == 'Hotspot'
    e = bytearray(img); e[0x10EC:0x10F0] = struct.pack('<BBh', 0x80, 0x7F, -179)          # Auto of V2.07 and before
    assert cp.menu_text(bytes(e), by['996']) == cp.menu_text(img, by['996']) == cp.settings(bytes(e))['tx_trim'] == '0 Hz'
    # flags
    e = cp.set_menu(img, '406', [0, 4]); assert e[0x1105] & 0x3F == 0b10001 and cp.menu_text(e, by['406']) == '$GPGGA, $GPRMC'
    # numbers: stored offset (170 Pitch Frequency = value - 4) and a u16
    e = cp.set_menu(img, '170', 7); assert e[0x1024] == 3 and cp.menu_text(e, by['170']) == '700 Hz'
    e = cp.set_menu(img, '413', 1800); assert e[0x1110:0x1112] == (1800).to_bytes(2, 'little')
    for sid, v in (('170', 11), ('413', 1), ('901', 61)):
        try: cp.set_menu(img, sid, v); raise AssertionError((sid, v))
        except ValueError: pass
    # erased bytes read as the radio shows them
    assert cp.menu_text(img, by['590']) == 'Off' and cp.menu_value(img, by['591']) == 28 and cp.menu_text(img, by['596']) == 'First'
    # texts: character set, length, the APRS callsign split as the radio's setter does it
    e = cp.set_menu(img, '500', 'n0call-7'); assert e[0x1200:0x1209] == b'N0CALL-7\0' and cp.menu_value(e, by['500']) == 'N0CALL-7'
    e = cp.set_menu(e, '500', 'N0CALL'); assert e[0x1206:0x1209] == bytes(3)
    for v in ('N0CALL-16', 'TOOLONG1', 'N0 CALL'):
        try: cp.set_menu(img, '500', v); raise AssertionError(v)
        except ValueError: pass
    e = cp.set_menu(img, '598', ''); assert cp.menu_value(e, by['598']) == 'TEMP'
    e = cp.set_menu(img, '593', 'wide1-1,wide2-1'); assert cp.menu_value(e, by['593']) == 'WIDE1-1,WIDE2-1'
    try: cp.set_menu(img, '595', 'CA-1'); raise AssertionError('595 with -')
    except ValueError: pass
    e = cp.set_menu(img, '903', 'Hello, world!'); assert cp.menu_value(e, by['903']) == 'Hello, world!'
    # programmable VFO: whole MHz, the upper limit stored exclusive
    e = cp.set_menu(img, '100a', ['144', '148']); assert e[0x750:0x758] == struct.pack('<II', 144_000_000, 149_000_000)
    try: cp.set_menu(img, '100a', [130, 148]); raise AssertionError('vfo')
    except ValueError: pass
    # 0xD74 words as src/arm/menu.c packs them
    e = cp.set_menu(cp.set_menu(img, '995', '1234567'), '992', 7)
    assert cp.pair(e, 0x10E4) == 1234567 | (7 ^ 1) << 24 and cp.menu_value(e, by['995']) == '1234567' and cp.menu_value(e, by['992']) == 7
    assert cp.menu_value(cp.set_menu(e, '995', ''), by['992']) == 7
    # 650 Voice AGC: bit 28 = off, bits 29-30 level 0 Normal / 1 Low / 2 High (an erased / older word reads Normal);
    # 992 / 995 keep them
    assert cp.menu_value(e, by['650']) == 2 and cp.menu_text(e, by['650']) == 'Normal'
    f = cp.set_menu(e, '650', 0)
    assert cp.pair(f, 0x10E4) == 1234567 | (7 ^ 1) << 24 | 1 << 28 and cp.menu_text(f, by['650']) == 'Off'
    f = cp.set_menu(cp.set_menu(f, '992', 3), '995', '42')
    assert cp.menu_value(f, by['650']) == 0 and cp.menu_value(f, by['992']) == 3 and cp.menu_value(f, by['995']) == '42'
    for v, bits, txt in ((1, 1 << 29, 'Low'), (2, 0, 'Normal'), (3, 2 << 29, 'High')):
        g = cp.set_menu(f, '650', v)
        assert cp.pair(g, 0x10E4) & 0x70000000 == bits and cp.menu_text(g, by['650']) == txt
        g = cp.set_menu(cp.set_menu(g, '992', 5), '995', '7')
        assert cp.menu_value(g, by['650']) == v and cp.menu_value(g, by['992']) == 5
    # 651 DMR RX: bit 31 = TG filter, bit 23 = TS filter (an erased / older word reads Monitor); 650 / 992 / 995
    # keep them
    assert cp.menu_value(f, by['651']) == 3 and cp.menu_text(f, by['651']) == 'Monitor'
    for v, bits, txt in ((0, 0x80000000, 'TG Filter'), (1, 0x00800000, 'TS Filter'), (2, 0x80800000, 'TG+TS Filter')):
        g = cp.set_menu(f, '651', v)
        assert cp.pair(g, 0x10E4) == cp.pair(f, 0x10E4) | bits and cp.menu_text(g, by['651']) == txt
        g = cp.set_menu(cp.set_menu(cp.set_menu(g, '992', 9), '995', '99'), '650', 3)
        assert cp.menu_value(g, by['651']) == v and cp.menu_value(g, by['992']) == 9 and cp.menu_value(g, by['995']) == '99'
        assert cp.menu_value(g, by['650']) == 3 and cp.menu_value(cp.set_menu(g, '651', 3), by['651']) == 3
    # 652 DMR OVCM: bit 22 (an erased / older word reads Off); 651 / 992 / 995 keep it
    assert cp.menu_value(f, by['652']) == 0 and cp.menu_text(f, by['652']) == 'Off'
    g = cp.set_menu(f, '652', 1)
    assert cp.pair(g, 0x10E4) == cp.pair(f, 0x10E4) | 0x00400000 and cp.menu_text(g, by['652']) == 'On'
    g = cp.set_menu(cp.set_menu(cp.set_menu(g, '651', 2), '992', 9), '995', '99')
    assert cp.menu_value(g, by['652']) == 1 and cp.menu_value(g, by['651']) == 2
    assert cp.menu_value(cp.set_menu(g, '652', 0), by['652']) == 0 and cp.menu_value(cp.set_menu(g, '652', 0), by['651']) == 2
    # 653 YSF TX: bit 21 (an erased / older word reads DN); 652 / 992 / 995 keep it, and the RIC below it stays
    assert cp.menu_value(f, by['653']) == 0 and cp.menu_text(f, by['653']) == 'DN'
    h = cp.set_menu(g, '653', 1)
    assert cp.pair(h, 0x10E4) == cp.pair(g, 0x10E4) | 0x00200000 and cp.menu_text(h, by['653']) == 'VW'
    assert cp.menu_value(h, by['995']) == '99'
    h = cp.set_menu(cp.set_menu(cp.set_menu(h, '652', 0), '992', 3), '995', '2097151')
    assert cp.menu_value(h, by['653']) == 1 and cp.menu_value(h, by['995']) == '2097151'
    assert cp.menu_value(cp.set_menu(h, '653', 0), by['653']) == 0
    # 654 YSF/M17 Position: 0x1780 bit 5 (an erased word reads Off); 662 / 663 keep it
    assert cp.menu_value(f, by['654']) == 0 and cp.menu_text(f, by['654']) == 'Off'
    h = cp.set_menu(f, '654', 1)
    assert cp.pair(h, 0x1780) == (cp.pair(f, 0x1780) or 0) | 0x20 and cp.menu_text(h, by['654']) == 'On'
    for v in range(4):
        h = cp.set_menu(cp.set_menu(h, '662', v), '663', v & 1)
        assert cp.menu_value(h, by['654']) == 1 and cp.menu_value(h, by['662']) == v
    assert cp.menu_value(cp.set_menu(h, '654', 0), by['654']) == 0 and cp.menu_value(cp.set_menu(h, '654', 0), by['662']) == 3
    # 660 / 661 Pager TX: 0x10F8 bits 28-30 (an erased / older word reads 1200 / On); 994 / 998 keep them
    assert cp.menu_text(f, by['660']) == '1200' and cp.menu_text(f, by['661']) == 'On'
    g = cp.set_menu(cp.set_menu(cp.set_menu(img, '994', '4321'), '660', 2), '661', 0)
    assert cp.pair(g, 0x10F8) == 4321 | 0x60000000 and cp.menu_text(g, by['660']) == '2400' and cp.menu_text(g, by['661']) == 'Off'
    g = cp.set_menu(cp.set_menu(g, '998', '2a5'), '994', '77')
    assert cp.menu_value(g, by['660']) == 2 and cp.menu_value(g, by['661']) == 0 and cp.menu_value(g, by['998']) == '2A5'
    g = cp.set_menu(cp.set_menu(g, '998', 'Auto'), '660', 0)
    assert cp.menu_text(g, by['660']) == '512' and cp.menu_value(g, by['661']) == 0 and cp.menu_value(g, by['994']) == '77'
    # 662-663 Pager RX / Clock: 0x1780 pair; 670-679 Rubric 1-10: 0x1788 r[10], 0xD7, XOR ^ 0x5A
    ids = ('662', '663', '670', '671', '679')
    assert [cp.menu_text(img, by[i]) for i in ids] == ['On', 'Off', 'Off', 'Off', 'Off']
    g = img
    for sid, v in (('662', 3), ('663', 1), ('670', 41), ('671', 0), ('679', 95)):
        g = cp.set_menu(g, sid, v)
    assert cp.pair(g, 0x1780) == 16 | 4
    r = [41] + [0] * 8 + [95]
    x = 0x5A
    for v in r:
        x ^= v
    assert g[0x1788:0x1794] == bytes(r + [0xD7, x])
    assert [cp.menu_text(g, by[i]) for i in ids] == ['Monitor', 'On', '41', 'Off', '95']
    g = cp.set_menu(cp.set_menu(cp.set_menu(g, '662', 0), '670', 0), '663', 0)
    assert cp.pair(g, 0x1780) == 1 and cp.menu_text(g, by['662']) == 'Off' and cp.menu_value(g, by['679']) == 95
    assert cp.menu_text(cp.set_menu(g, '662', 2), by['662']) == 'Named'
    m = cp.set_menu(cp.set_menu(g, '663', 1), '662', 3)          # Monitor: bit 4, bits 0-1 On (an older firmware reads On)
    assert cp.pair(m, 0x1780) == 0x14 and cp.menu_text(m, by['662']) == 'Monitor' and cp.menu_value(m, by['663']) == 1
    assert cp.pair(cp.set_menu(m, '662', 1), 0x1780) == 4
    old = bytearray(m); old[0x1780:0x1788] = (3 | 4).to_bytes(4, 'little') + (~7 & 0xFFFFFFFF).to_bytes(4, 'little')
    assert cp.menu_text(bytes(old), by['662']) == 'On'           # Skyper of V2.04-V2.07
    bad = bytearray(g); bad[0x1793] ^= 1
    assert cp.menu_value(bytes(bad), by['679']) == 0
    for sid, v in (('670', 96), ('662', 4), ('663', 2)):
        try:
            cp.set_menu(g, sid, v); assert False, sid
        except ValueError:
            pass
    e = cp.set_menu(cp.set_menu(img, '994', '4321'), '998', '2a5')
    assert cp.pair(e, 0x10F8) == 4321 | (0x8000 | 0x2A5) << 16 and cp.menu_value(e, by['998']) == '2A5'
    e = cp.set_menu(e, '998', 'Auto'); assert cp.pair(e, 0x10F8) == 4321 and cp.menu_value(e, by['994']) == '4321'
    e = cp.set_menu(img, '993', '3100000'); assert cp.pair(e, 0x10F0) == 3100000
    assert cp.set_menu(e, '993', '')[0x10F0:0x10F8] == b'\xff' * 8
    for sid, v in (('993', '16777216'), ('994', '65536'), ('995', '2097152'), ('998', '1000'), ('998', 'G')):
        try: cp.set_menu(img, sid, v); raise AssertionError((sid, v))
        except ValueError: pass
    # the agreed settings decode as the firmware's own settings() view
    s = cp.settings(cp.set_menu(cp.set_menu(img, '993', '3100000'), '992', 3))
    assert s['dmr_id'] == 3100000 and s['dmr_cc'] == 3


def test_lists():
    img = bytearray(blank()); img[0x40:0x50] = bytes([1, 1, 3, 1, 0, 1]) + bytes(10); img = bytes(img)
    L = cp.lists(img)
    assert L['dtmf']['rows'][0]['locked'] == ['code'] and L['dtmf']['rows'][0]['code'] == ''
    try: cp.set_list(img, 'dtmf', 0, 'code', '123'); raise AssertionError('locked slot written')
    except ValueError: pass
    e = cp.set_list(cp.set_list(img, 'dtmf', 1, 'code', '12a*# 4'), 'dtmf', 1, 'name', 'Autopatch')
    assert e[0x50:0x60] == b'12A*# 4'.ljust(16, b'\0') and e[0x110:0x120] == b'Autopatch'.ljust(16, b'\0')
    assert e[0x40:0x50] == img[0x40:0x50]
    for sec, i, key, v in (('dtmf', 1, 'code', '12E'), ('echolink', 0, 'code', '1 2'), ('echolink', 0, 'name', 'TOOLONG12'),
                           ('mycall', 0, 'call', 'N0CALL-1'), ('phrases', 0, 'text', 'curly {'), ('status', 0, 'text', 'x' * 43)):
        try: cp.set_list(img, sec, i, key, v); raise AssertionError((sec, key, v))
        except ValueError: pass
    e = cp.set_list(img, 'mycall', 2, 'call', 'n0call b'); assert e[0x2B1 + 24:0x2B1 + 32] == b'N0CALL B'
    e = cp.set_list(e, 'mycall', None, 'pick', 2); assert e[0x2B0] == 2 and cp.lists(e)['mycall']['pick'] == 2
    e = cp.set_list(img, 'txmsg', None, 'pick', None); assert e[0x1A60] == 0 and cp.lists(e)['txmsg']['pick'] is None
    e = cp.set_list(e, 'txmsg', None, 'pick', 4); assert e[0x1A60] == 5
    # FM radio memories: stored and cleared as the radio does (0xC001E818 / 0xC001E890)
    e = cp.set_list(cp.set_list(img, 'fm', 3, 'freq', '101.1'), 'fm', 3, 'name', 'Music')
    assert e[0x4CD00 + 72:0x4CD05 + 72] == struct.pack('<I', 101_100_000) + b'\0' and cp.lists(e)['fm']['rows'][3]['freq'] == '101.1'
    c = cp.set_list(e, 'fm', 3, 'freq', ''); assert c[0x4CD48:0x4CD4D] == b'\xff' * 4 + b'\0' and c[0x4CD4D:0x4CD5D] == bytes(16)
    for v in ('75.9', '108.05', '101.12'):
        try: cp.set_list(img, 'fm', 0, 'freq', v); raise AssertionError(v)
        except ValueError: pass
    try: cp.set_list(img, 'fm', 0, 'name', 'x'); raise AssertionError('name without frequency')
    except ValueError: pass
    # an edit in block 0 keeps the radio's own bytes there (0x0000 must stay the model code)
    cur = bytearray(img); cur[0] = 0x02
    m = cp.merge(0, img[:256], e[:256] if False else cp.set_list(img, 'dtmf', 1, 'code', '1')[:256], bytes(cur[:256]))
    assert m[0] == 0x02 and m[0x50] == ord('1')


def test_special_channels():
    img = bytearray(blank())
    put(img, 1131, '', 144090000); img[cp.FLAGS + 4 * 1131:cp.FLAGS + 4 * 1132] = bytes([0, 0xFF, 0x22, 0xFF])
    img[cp.CALL_NAMES:cp.CALL_NAMES + 16] = b'Call VHF (FM)'.ljust(16, b'\0')
    put(img, 1101, 'WX  1', 162550000); img[cp.FLAGS + 4 * 1101 + 2] = 0x20
    img = bytes(img)
    d = cp.decode(img)
    assert [c['label'] for c in d['special']][:3] == ['L0', 'U0', 'L1'] and len(d['channels']) == 0
    call = next(c for c in d['special'] if c['n'] == 1131); assert call['name'] == 'Call VHF (FM)' and call['label'] == 'Call 144 FM'
    assert any(c['n'] == 1101 and not c.get('empty') for c in d['special'])
    # a scan limit: new record with the scan group byte, no name needed
    e = cp.edit(img, 1000, dict(mode='FM', name='', freq='144.000'))
    assert e[cp.FLAGS + 4000:cp.FLAGS + 4004] == bytes([0, 0, 0x1E, 0xFF]) and cp.channel(e, 1000)['freq'] == 144_000_000
    assert cp.changed(img, e) == [1000] and cp.channel(cp.edit(e, 1000, None), 1000) is None
    # a call channel: its name goes to 0x14700, its flag bytes stay, it cannot be deleted
    e = cp.edit(img, 1131, dict(mode='FM', name='Simplex Call', freq='146.52'))
    assert e[cp.CALL_NAMES:cp.CALL_NAMES + 16] == b'Simplex Call'.ljust(16, b'\0') and e[cp.NAMES + 16 * 1131:][:16] == img[cp.NAMES + 16 * 1131:][:16]
    assert e[cp.FLAGS + 4 * 1131:cp.FLAGS + 4 * 1132] == bytes([0, 0xFF, 0x22, 0xFF]) and cp.changed(img, e) == [1131]
    for n, s in ((1131, None), (1101, dict(mode='FM', name='X', freq='162.4')), (1137, dict(mode='FM', name='X', freq='146.52'))):
        try: cp.edit(img, n, s); raise AssertionError(n)
        except ValueError: pass
    # an ordinary channel can't be put into the scan group
    e = cp.edit(img, 5, dict(mode='FM', name='A', freq='146.52', group=29)); assert e[cp.FLAGS + 22] == 29


def dstar_blank():
    img = bytearray(blank())
    for i in range(cp.RPT_N):
        img[cp.rpt_addr(i):cp.rpt_addr(i) + 0x50] = cp.RPT_FREE
    for i in range(cp.CSL_N):
        img[cp.csl_addr(i):cp.csl_addr(i) + 0x40] = cp.CSL_FREE
    img[cp.RPT_HT:cp.RPT_HT + 8] = b'\xff' * 8
    img[0x4A000:0x4A010] = b'Europe'.ljust(16, b'\0'); img[0x4A100 + 16 * 3:0x4A100 + 16 * 4] = b'Deutschland'.ljust(16, b'\0')
    img[0x4AB00 + 16 * 7:0x4AB00 + 16 * 8] = b'Bayern'.ljust(16, b'\0')
    return bytes(img)


def test_dstar_lists():
    img = dstar_blank()
    assert cp.dstar_lists(img)['repeaters'] == [] and cp.dstar_lists(img)['callsigns'] == []
    rp = dict(name='M\u00fcnchen', sub='Olympiaturm', call='db0abc b', gw='DB0ABC G', freq='439.4125', duplex=1, offset='9.4',
              acc=2, lat='48 10.4630 N', lon='11 33.2950 E', utc=4, continent=0, country=3, area=7)
    e = cp.set_repeater(img, None, rp)
    e = cp.set_repeater(e, None, dict(rp, call='DB0XYZ C', freq='1298.150', lat='-33.8688', lon='151.2093'))
    L = cp.dstar_lists(e)['repeaters']
    assert [r['call'] for r in L] == ['DB0ABC B', 'DB0XYZ C'] and L[0]['name'] == 'M\u00fcnchen' and L[1]['freq'] == 1_298_150_000
    assert L[0]['lat'] == '48 10.4630 N' and L[1]['lat'].endswith('S') and L[1]['lon'].endswith('E') and L[0]['utc'] == 4
    a = cp.rpt_addr(0); assert e[a:a + 16] == 'M\u00fcnchen'.encode('latin1').ljust(16, b'\0') and e[a + 0x4B] == 0xEE
    assert e[cp.RPT_HT:cp.RPT_HT + 4] == bytes([0, 0, 1, 0])
    for bad in (dict(rp, call=''), dict(rp, country=4), dict(rp, lat='91 00.0000 N'), dict(rp, freq='1300.1')):
        try: cp.set_repeater(img, None, bad); raise AssertionError(bad)
        except ValueError: pass
    m = cp.list_move(e, 'rpt', 1, -1); assert [r['call'] for r in cp.dstar_lists(m)['repeaters']] == ['DB0XYZ C', 'DB0ABC B']
    d = cp.list_delete(m, 'rpt', 1); assert [r['i'] for r in cp.dstar_lists(d)['repeaters']] == [0]
    assert d[cp.rpt_addr(1):cp.rpt_addr(1) + 0x50] == cp.RPT_FREE
    d2 = cp.set_repeater(d, None, dict(rp, call='DB0NEW A')); assert [r['i'] for r in cp.dstar_lists(d2)['repeaters']] == [0, 1]
    # callsign list: unique, non-blank calls; order is link order
    c = cp.set_callsign(img, None, dict(name='Echo', call='ref001el', comment='Echo test'))
    c = cp.set_callsign(c, None, dict(name='Unlink', call='       U', comment=''))
    assert [x['call'] for x in cp.dstar_lists(c)['callsigns']] == ['REF001EL', 'U'.rjust(8)]
    for bad in (dict(name='x', call='REF001EL'), dict(name='x', call='  ')):
        try: cp.set_callsign(c, None, bad); raise AssertionError(bad)
        except ValueError: pass
    cp.check(c)
    # a broken chain is never written, and the head/tail block goes last
    broken = bytearray(c); broken[cp.csl_addr(0) + 0x3E:cp.csl_addr(0) + 0x40] = b'\x00\x00'      # loops to itself
    try: cp.blocks(img, bytes(broken)); raise AssertionError('loop written')
    except ValueError: pass
    loose = bytearray(c); loose[cp.csl_addr(5) + 0x3B] = 0                                    # in use but not linked
    try: cp.blocks(img, bytes(loose)); raise AssertionError('unlinked entry written')
    except ValueError: pass
    both = cp.set_callsign(cp.set_group(d2, 1, 'Test'), None, dict(name='E', call='REF001EL'))
    w = cp.blocks(img, both); assert w[-1] == cp.RPT_HT & ~255 and cp.GROUP_NAMES in w, [hex(x) for x in w]
    # the factory data round-trips: every entry saved unchanged keeps its bytes
    for r in cp.dstar_lists(d2)['repeaters']:
        f = dict(r, freq=f'{r["freq"] / 1e6:.6f}', offset=f'{r["offset"] / 1e6:.6f}')
        assert cp.set_repeater(d2, r['i'], f) == d2


def test_areas_safe():
    """the editor never writes the parts that make the radio reset, the calibration, Bluetooth secrets or the linked
    lists (write hazards)"""
    never = [(0x0000, 0x0040), (0x0300, 0x0400), (0x15000, 0x15100), (0x1C000, 0x25000), (0x493F8, 0x4A000),
             (0x4D000, 0x4E000), (0x4E000, 0x4E400), (0x4FF00, 0x50000)]
    for a, b, _ in cp.AREAS:
        for x, y in never:
            assert b <= x or a >= y, (hex(a), hex(b), hex(x))


if __name__ == '__main__':
    for k, f in list(globals().items()):
        if k.startswith('test_'):
            f(); print('ok', k)
