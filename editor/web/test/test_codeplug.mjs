// The checks of editor/test_codeplug.py, for the JavaScript port. No radio and no personal data: codeplugs are made
// here. The mode rules are compared with the firmware's own C code (src/arm/ui.c), compiled for this computer.
//
//   node --test editor/web/test/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import * as cp from '../codeplug.js';
import { State, write_channels } from '../editor.js';
import { Programming, Radio } from '../radio.js';
import { FakeSerial } from './fakeserial.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const WEB = join(HERE, '..');
const ascii = s => Uint8Array.from(s, c => c.charCodeAt(0));
const ljust = (b, n) => { const o = new Uint8Array(Math.max(n, b.length)); o.set(b); return o; };
const blank = () => new Uint8Array(cp.IMAGE_SIZE).fill(0xFF);
const u32 = (b, a) => (b[a] | b[a + 1] << 8 | b[a + 2] << 16 | b[a + 3] << 24) >>> 0;
const le32 = (...v) => { const o = new Uint8Array(4 * v.length); v.forEach((x, i) => { for (let k = 0; k < 4; k++) o[4 * i + k] = x >>> 8 * k & 255; }); return o; };
const eq = (a, b) => cp.sameBytes(a, b);
const raises = (f, what) => assert.throws(f, e => e instanceof cp.CodeplugError, what);

function put(img, n, name, freq, { b9 = 0, b10 = 0, ur = 'CQCQCQ', offs = 0, b11 = 8, b12 = 8, b13 = 0, b14 = 0, group = 0, skip = 0 } = {}) {
  img.set([2, skip, group, 0xFF], cp.FLAGS + 4 * n);
  const o = cp.RECORDS + Math.floor(n / 6) * 256 + n % 6 * 40;
  img.set(le32(freq, offs), o);
  img.set([0x50, b9, b10, b11, b12, b13, b14], o + 8);
  img.set(ljust(ascii(ur), 8), o + 15);
  img.set(ascii('DIRECT\0\0DIRECT\0\0\0'), o + 23);
  img.set(ljust(ascii(name), 16), cp.NAMES + 16 * n);
}

function rng(seed) {                         // a small deterministic PRNG (mulberry32)
  let a = seed >>> 0;
  const next = () => { a = a + 0x6D2B79F5 >>> 0; let t = a; t = Math.imul(t ^ t >>> 15, t | 1); t ^= t + Math.imul(t ^ t >>> 7, t | 61); return ((t ^ t >>> 14) >>> 0) / 4294967296; };
  return { random: next, int: (lo, hi) => lo + Math.floor(next() * (hi - lo + 1)), choice: a2 => a2[Math.floor(next() * a2.length)] };
}

test('channels', () => {
  const img = blank();
  put(img, 0, 'CITY RPT CC7', 438725000, { b9: 0x10, b10: 2, ur: 'TG91', offs: 5000000, group: 3 });
  put(img, 7, 'DMR CC16', 433000000);
  put(img, 999, 'TONES', 146520000, { b9: 0x68, b10: 0x80, b11: 0x14 });
  put(img, 13, 'DCS', 146520000, { b10: 0x20, b13: 103 });
  put(img, 14, 'ODD', 146520000, { b10: 4, offs: 147000000, skip: 1 });
  const d = cp.decode(img), c = Object.fromEntries(d.channels.map(x => [x.n, x]));
  assert.deepEqual(Object.keys(c).map(Number), [0, 7, 13, 14, 999]);
  assert.deepEqual([c[0].mode, c[0].target, c[0].slot, c[0].cc, c[0].tx, c[0].group], ['DMR', '91', 2, 7, 433725000, 3]);
  assert.ok(c[7].mode === 'DMR' && c[7].rxonly && c[7].cc === 1 && c[7].warn.length === 2);
  assert.ok(c[999].stock === 'NFM' && c[999].tone === 'Tone 131.8');
  assert.ok(c[13].tone === 'DCS 754' && c[14].tx === 147000000 && c[14].shift === 'split' && c[14].skip);
  assert.ok(cp.TONES.length === 42 && cp.DCS.length === 104);
});

test('settings', () => {
  const img = blank();
  let s = cp.settings(img);
  assert.deepEqual([s.dmr_id, s.dmr_cc, s.nxdn_id, s.p25_nac, s.pager_ric, s.mmdvm], [0, 1, 0, 'Auto', 0, 'Off']);
  const w = (a, v) => img.set(le32(v, ~v >>> 0), a);
  w(0x10E4, (7 ^ 1) << 24 | 1234); w(0x10F0, 1234567); w(0x10F8, (0x8293 << 16 | 4242) >>> 0);
  img.set([0x80 | 25, 0xFF ^ (0x80 | 25), 327 & 255, 327 >> 8], 0x10EC);
  s = cp.settings(img);
  assert.deepEqual([s.dmr_cc, s.pager_ric, s.dmr_id, s.nxdn_id, s.p25_nac], [7, 1234, 1234567, 4242, '293']);
  assert.deepEqual([s.tx_trim, s.mmdvm], ['+200 Hz', 'Off']);
});

test('bad files', () => {
  const rnd = new Uint8Array(cp.IMAGE_SIZE).map(() => Math.random() * 256);
  for (const b of [new Uint8Array(0), new Uint8Array(100).fill(0xFF), new Uint8Array(cp.IMAGE_SIZE).fill(1), rnd]) raises(() => cp.decode(b));
});

test('rules match the firmware', { skip: (() => { try { execFileSync('cc', ['--version'], { stdio: 'ignore' }); return false; } catch { return 'no C compiler'; } })() }, () => {
  const src = readFileSync(join(WEB, '..', '..', 'src', 'arm', 'ui.c'), 'utf8');
  const cut = (a, b) => { const i = src.indexOf(a); assert.ok(i >= 0, a); return src.slice(i, src.indexOf(b, i)); };
  const c = `#include <stdio.h>
#include <string.h>
#include <stdint.h>
static char nm[17], urc[9];
#define UR_CALL(b) ((const volatile uint8_t *)urc)
static const volatile uint8_t *band_name(uint32_t b) { (void)b; return (const volatile uint8_t *)nm; }
` + cut('static int name_has(', 'static const volatile uint8_t *band_name') + cut('static int name_word(', 'uint32_t cc_get(void);') +
    'typedef struct { int kind, flco, slot; uint32_t dst, dst2; } urmode_t;\n' + cut('static void parse_ur(', 'static char *put_dec(') + `
int main(void) { char l[64]; urmode_t m;
  while (fgets(l, sizeof l, stdin)) { l[strcspn(l, "\\n")] = 0; char *t = strchr(l, '|'); *t++ = 0;
    memset(urc, 0, 9); memset(nm, 0, 17); strncpy(urc, l, 8); strncpy(nm, t, 16); parse_ur(0, &m);
    printf("%d %d %d %u %d\\n", m.kind, m.flco, m.slot, m.dst, name_word(0, "CC", 15)); } return 0; }`;
  const cases = [];
  for (const u of ['CQCQCQ', '', 'T', 'P', 'U', 'TG', 'TG0', 'TG91', 'T91/1', 'TG91/3', 'PC9990', 'P2510', 'P2570000',
    'PC2510', 'P25', 'U123', 'UA1', 'YSF', 'YSF99', 'YSF100', 'YSFX', 'NX', 'NX202', 'NX202/5', 'NX202/64',
    'NXPC412', 'NX70000', 'NX5/', 'M17', 'M17ECHO', 'M17672E', '/91', 'TG91/', 'T9999999', 'PC', 'NX1/007', 'NX26363', 'NX26363/', 'NXP41280', 'NXP412/3', 'NXPX1', 'N26363/6', 'N202', 'N0', 'N0CALL', 'N26363/', 'N1/64', 'NP412', 'N']) {
    for (const n of ['', 'CC7', 'RPT CC12 TS1', 'ts1 cc0', 'CC16 CC3', 'CC7B', 'XCC7', 'A-CC03-TS01', 'CC1234', 'ABCDEFGHIJKLCC99',
      'TS1', 'TS2', 'CC', 'CC CC5', 'ABCDEFGHIJKL CC9', 'ABCDEFGHIJKLM CC'.slice(0, 16), 'TS001', 'CC015', 'RAN26', 'ECHO RAN26', 'ran06 X', 'RAN64', 'RAN64 RAN5', 'XRAN5', 'RAN', 'ABCDEFGHIJK RAN9', 'ABCDEFGHIJKL RAN', 'RAN1234', 'CC7 RAN12']) cases.push([u, n]);
  }
  const r = rng(74), al = 'TGPCUNXYSFM17 290/5A';
  for (let k = 0; k < 60000; k++) {
    const u = Array.from({ length: r.int(0, 8) }, () => r.choice(al)).join('').trimEnd();
    const n = Array.from({ length: r.int(0, 16) }, () => r.choice([...'CTSct 0123-A', 'RAN', 'ran'])).join('').slice(0, 16).trimEnd();
    cases.push([u, n]);
  }
  const t = mkdtempSync(join(tmpdir(), 'od74-'));
  let out;
  try {
    writeFileSync(join(t, 'r.c'), c);
    execFileSync('cc', ['-w', '-o', join(t, 'r'), join(t, 'r.c')]);
    out = execFileSync(join(t, 'r'), { input: cases.map(([u, n]) => `${u}|${n}\n`).join(''), maxBuffer: 1 << 26 }).toString().trim().split('\n');
  } finally { rmSync(t, { recursive: true, force: true }); }
  assert.equal(out.length, cases.length);
  const kinds = ['D-STAR', 'DMR', 'YSF', 'NXDN', 'M17', 'P25'];
  cases.forEach(([u, n], k) => {
    const [kind, flco, slot, dst, cc] = out[k].split(' ').map(Number), p = cp.parse_ur(u, n), ctx = JSON.stringify([u, n, out[k], p]);
    assert.equal(p.mode, kinds[kind], ctx);
    assert.equal(cp.name_word(n, 'CC', 15) ?? -1, cc, ctx);
    if ([1, 3, 5].includes(kind)) assert.ok(Number(p.target) === dst && p.private === !!flco, ctx);
    if (kind === 1) assert.ok(p.slot === slot && p.cc === (cc < 0 ? null : cc), ctx);
    if (kind === 2) assert.equal(p.dgid, dst, ctx);
    if (kind === 3) assert.equal(p.ran, slot, ctx);
  });
  console.log(`  ${cases.length} UR call / name pairs agree with the firmware`);
});

test('edit', () => {
  const img = blank(), F = { freq: '438.725', shift: '-', offset: '5', group: 3 };
  const one = (k, n = 5, base = img) => { const d = cp.edit(base, n, { ...F, ...k }); return [d, cp.channel(d, n)]; };
  let [d, c] = one({ mode: 'DMR', name: 'PARROT', target: '9990', private: true, slot: 2, cc: 1 });
  assert.deepEqual([c.name, c.ur, c.slot, c.cc, c.tx, c.group, c.stock], ['PARROT CC1', 'PC9990', 2, 1, 433725000, 3, 'DV']);
  assert.deepEqual(cp.changed(img, d), [5]); assert.deepEqual(cp.blocks(img, d), [0x10000, 0x4000, 0x2000]);
  assert.equal(one({ mode: 'DMR', name: 'A', target: 91, slot: 1 })[1].ur, 'TG91/1');
  c = one({ mode: 'DMR', name: 'A', target: 3100123, slot: 1, cc: 12 })[1]; assert.deepEqual([c.name, c.ur, c.slot, c.cc], ['A CC12 TS1', 'T3100123', 1, 12]);
  c = one({ mode: 'DMR', name: 'TS1 CC3 RPT', target: 91, slot: 2, cc: 7 })[1]; assert.deepEqual([c.name, c.slot, c.cc], ['CC7 RPT', 2, 7]);
  assert.equal(one({ mode: 'DMR', name: 'RPT CC3', target: 91, cc: '' })[1].name, 'RPT');
  assert.ok(one({ mode: 'NXDN', name: 'N', target: 202, ran: 5 })[1].ur === 'NX202/5' && one({ mode: 'P25', name: 'P', target: 10 })[1].ur === 'P2510');
  c = one({ mode: 'NXDN', name: 'A', target: 26363, ran: 6 })[1]; assert.deepEqual([c.name, c.ur, c.ran], ['A', 'N26363/6', 6]);
  c = one({ mode: 'NXDN', name: 'ECHO', target: 26363, ran: 26 })[1]; assert.deepEqual([c.name, c.ur, c.ran], ['ECHO RAN26', 'NX26363', 26]);
  c = one({ mode: 'NXDN', name: 'ECHO RAN26', target: 26363, ran: 1 })[1]; assert.deepEqual([c.name, c.ur, c.ran], ['ECHO', 'NX26363', 1]);
  c = one({ mode: 'NXDN', name: 'A', target: 65535, private: true, ran: 63 })[1]; assert.deepEqual([c.name, c.ur, c.ran, c.private], ['A RAN63', 'NXP65535', 63, true]);
  assert.ok(one({ mode: 'YSF', name: 'Y', dgid: 12 })[1].dgid === 12 && one({ mode: 'M17', name: 'M', target: 'echo' })[1].target === 'ECHO');
  for (const u of ['       U', 'REF001CL', '/N0CALL', 'CQCQCQ']) assert.equal(one({ mode: 'D-STAR', name: 'D', ur: u })[1].ur, u);
  [d, c] = one({ mode: 'D-STAR', name: 'D', ur: 'CQCQCQ', path: 'repeater', rpt1: 'n0call b', rpt2: 'N0CALL G' });
  assert.deepEqual([c.stock, c.rpt1, c.rpt2, c.warn], ['DR', 'N0CALL B', 'N0CALL G', []]);
  assert.ok(eq(d.slice(cp.RECORDS + 5 * 40 + 23, cp.RECORDS + 5 * 40 + 39), ascii('N0CALL BN0CALL G')));
  c = cp.channel(cp.edit(d, 5, { ...F, mode: 'D-STAR', name: 'D', path: 'direct' }), 5); assert.ok(c.stock === 'DV' && c.warn[0].includes('hotspots ignore'));
  assert.equal(one({ mode: 'D-STAR', name: 'D', path: 'repeater', rpt1: 'W1AW B', rpt2: 'W1AW G' })[1].rpt1, 'W1AW   B');
  for (const rpt of ['', 'DIRECT', 'N0CALL', 'B']) raises(() => one({ mode: 'D-STAR', name: 'D', path: 'repeater', rpt1: rpt, rpt2: 'N0CALL G' }), rpt);
  [d, c] = one({ mode: 'NFM', name: 'F', freq: '146.52', shift: '', tone: 'CTCSS 100.0' });
  assert.ok(c.tone === 'CTCSS 100.0' && c.stock === 'NFM' && c.tx === c.freq);
  c = one({ mode: 'FM', name: 'DMR CC4 X', shift: '' })[1]; assert.ok(c.rxonly && c.mode === 'DMR' && c.cc === 4);
  // an edit changes only what it says; saving a channel unchanged changes nothing
  let e = cp.edit(d, 5, { name: 'F', mode: 'NFM', freq: '146.520', shift: '', tone: 'CTCSS 100.0', group: 3 }); assert.ok(eq(e, d));
  e = cp.edit(d, 5, null); assert.ok(cp.channel(e, 5) === null); assert.deepEqual(cp.changed(d, e), [5]);
  for (const bad of [{ mode: 'DMR', name: 'A', target: 91, cc: 16 }, { mode: 'DMR', name: 'A', target: 0 }, { mode: 'DMR', name: 'A', target: 'x' },
    { mode: 'DMR', name: 'A', target: 2512345, private: true }, { mode: 'DMR', name: 'ABCDEFGHIJKLMNOP', target: 91, cc: 7 },
    { mode: 'D-STAR', name: 'A', ur: 'TG91' }, { mode: 'FM', name: '' }, { mode: 'FM', name: 'A', freq: '999' },
    { mode: 'FM', name: 'A', freq: '146.5203' }, { mode: 'FM', name: '\u00e9' }, { mode: 'NXDN', name: 'ABCDEFGHIJKLM', target: 26363, ran: 26 },
    { mode: 'FM', name: 'A', tone: 'Tone 1.0' }, { mode: 'M17', name: 'A', target: 'TOOLONG' }, { mode: 'X', name: 'A' }, { mode: 'FM', name: 'A', offset: '0' }]) {
    raises(() => one(bad), JSON.stringify(bad));
  }
  const other = Uint8Array.from(img); other[0x4E010] = 0;                       // calibration: never written
  raises(() => cp.blocks(img, other));
});

test('edit random', () => {
  // what goes in comes out, for thousands of random channels
  const r = rng(9), img = blank();
  let ok = 0;
  for (let k = 0; k < 4000; k++) {
    const mode = r.choice(['DMR', 'DMR', 'P25', 'NXDN', 'YSF', 'M17']), pr = r.random() < .4;
    const s = { mode, name: r.choice(['RPT', 'CITY CC3', 'A TS1', 'HILL CC5 TS2', 'LONGER NAME', 'R RAN7']), freq: '438.725', private: pr,
      target: mode === 'M17' ? r.choice('AB12') : mode === 'NXDN' && r.random() < .5 ? r.int(10000, 65535) : r.int(1, 10 ** r.int(1, ['P25', 'NXDN'].includes(mode) ? 4 : 7)),
      slot: r.int(1, 2), cc: r.choice([null, 0, 1, 9, 15]), ran: r.int(0, 63), dgid: r.int(0, 99), n: 0 };
    const n = r.int(0, 999);
    let c;
    try { c = cp.channel(cp.edit(img, n, s), n); } catch (e) { if (e instanceof cp.CodeplugError) continue; throw e; }
    ok++;
    assert.ok(c.mode === mode && c.name.length <= 16);
    if (mode === 'DMR') assert.deepEqual([c.target, c.private, c.slot, c.cc], [String(s.target), pr, s.slot, s.cc], JSON.stringify([s, c]));
    if (mode === 'P25' || mode === 'NXDN') assert.deepEqual([c.target, c.private], [String(s.target), pr]);
    if (mode === 'NXDN') assert.equal(c.ran, s.ran);
    if (mode === 'YSF') assert.equal(c.dgid, s.dgid);
  }
  assert.ok(ok > 3000, String(ok));
});

test('the page API (was the HTTP server)', () => {
  const st = new State(), img = blank();
  put(img, 0, 'CITY RPT CC7', 438725000, { b9: 0x10, b10: 2, ur: 'TG91', offs: 5000000 });
  assert.throws(() => st.get('/api/file'), /No codeplug is open/);
  assert.throws(() => st.get('/../codeplug.py'), /Not found/);
  assert.throws(() => st.post('/api/open', new Uint8Array([97, 98, 99]).buffer), /This file is 3 bytes/);
  assert.throws(() => st.post('/api/read', '{x'));
  assert.equal(st.img, null);
  assert.throws(() => st.post('/api/open', new Uint8Array(4 * cp.IMAGE_SIZE + 1).buffer), /too large/);
  assert.deepEqual(st.post('/api/open', img.slice().buffer), { ok: true });
  assert.ok(eq(st.get('/api/file').data, img));
  assert.equal(st.get('/api/state').channels[0].cc, 7);
  assert.ok(st.get('/api/csv').data.includes('CITY RPT CC7,438.725000,433.725000'));
  assert.throws(() => st.post('/api/channel', '{"n": 1}'), /not understood/);
  assert.throws(() => st.post('/api/write', '{}'), /Read the radio first/);
});

async function write(base, nw, mem, opt) {
  const r = new Radio(new FakeSerial(mem, opt));
  let err = '';
  try { await write_channels(r, base, nw); } catch (e) { err = e.message; }
  return [r.s, err];
}

test('write', async () => {
  const base = blank(); put(base, 3, 'OLD', 146520000);
  const nw = cp.edit(cp.edit(base, 3, null), 500, { mode: 'DMR', name: 'PARROT', target: 9990, private: true, cc: 1, freq: '438.725', shift: '-', offset: '5' });
  let [f, err] = await write(base, nw, base);
  const w = f.log.filter(x => x[0] === 'W').map(x => x[1]);
  assert.ok(!err && eq(f.mem, nw)); assert.deepEqual(w, cp.blocks(base, nw));
  assert.ok(Math.max(...w.slice(0, -2)) >= 0x4000 && w.at(-1) < 0x3000 && f.log.at(-1) === 'E', JSON.stringify(f.log));
  const other = Uint8Array.from(base); other[cp.NAMES + 16 * 500] = 65;              // someone edited the radio meanwhile
  [f, err] = await write(base, nw, other);
  assert.ok(err.includes('Nothing was written') && eq(f.mem, other) && !f.log.some(x => x[0] === 'W') && f.log.at(-1) === 'E');
  // ... and the edit can be put on top of what the radio holds now
  const merged = cp.copy_channels(nw, other, cp.changed(base, nw)); assert.deepEqual(cp.changed(other, merged), [3, 500]);
  [f, err] = await write(other, merged, other); assert.ok(!err && eq(f.mem, merged));
  [f, err] = await write(base, nw, base, { fail: 1 }); assert.ok(err.includes('Some changes may be on the radio') && f.log.at(-1) === 'E');
  const s = new FakeSerial(base), p = await Programming.enter(new Radio(s));
  for (const a of [0x4E000, 0x4E200, 0x1F00, 0x3200, 0xFE00, 0x14600, 0x4FF00, 0x200000, 0x4001]) {
    await assert.rejects(p.write(a, new Uint8Array(256)), e => e instanceof cp.CodeplugError, a.toString(16));
  }
  assert.equal(s.log.length, 0);
});

test('groups', async () => {
  let base = blank(); put(base, 0, 'A', 146520000, { group: 4 });
  base.set(ljust(ascii('GRP-4'), 16), cp.GROUP_NAMES + 16 * 4);
  const nw = cp.set_group(base, 4, 'Repeaters North');
  assert.equal(cp.decode(nw).groups[4], 'Repeaters North'); assert.deepEqual(cp.blocks(base, nw), [cp.GROUP_NAMES]);
  assert.ok(cp.group_name(cp.set_group(nw, 4, ''), 4) === 'GRP-4' && cp.group_name(cp.set_group(nw, 29, 'X'.repeat(16)), 29) === 'X'.repeat(16));
  for (const bad of ['X'.repeat(17), 'caf\u00e9']) raises(() => cp.set_group(base, 4, bad), bad);
  raises(() => cp.set_group(base, 30, 'x'));
  // a group name shares its block with data the radio may change: only the edited bytes are written
  const cur = Uint8Array.from(base); cur[cp.GROUP_NAMES + 16 * 10] = 0x41;           // group 10 renamed on the radio
  const a = cp.GROUP_NAMES;
  let m = cp.merge(a, base.slice(a, a + 256), nw.slice(a, a + 256), cur.slice(a, a + 256));
  assert.ok(eq(m.slice(64, 80), nw.slice(a + 64, a + 80)) && m[160] === 0x41 && eq(m.slice(0, 64), base.slice(a, a + 64)));
  cur[a + 64] = 0x5A;                                                                 // renamed on the radio meanwhile: conflict
  assert.equal(cp.merge(a, base.slice(a, a + 256), nw.slice(a, a + 256), cur.slice(a, a + 256)), null);
  // the channel blocks stay strict
  const ch = cp.edit(base, 0, { mode: 'FM', name: 'B', freq: '146.52' });
  const c2 = Uint8Array.from(base); c2[cp.NAMES + 16] = 0x41;
  assert.ok(cp.strict(cp.NAMES) && !cp.strict(cp.GROUP_NAMES));
  assert.equal(cp.merge(cp.NAMES, base.slice(cp.NAMES, cp.NAMES + 256), ch.slice(cp.NAMES, cp.NAMES + 256), c2.slice(cp.NAMES, cp.NAMES + 256)), null);
  // written through programming mode, together with a channel; the radio keeps its own byte
  const both = cp.set_group(ch, 4, 'Repeaters North');
  const mem = Uint8Array.from(cur); mem.set(base.slice(a + 64, a + 80), a + 64);
  const r = new Radio(new FakeSerial(mem));
  const held = await write_channels(r, base, both);
  assert.ok(r.s.mem[a + 160] === 0x41 && cp.group_name(r.s.mem, 4) === 'Repeaters North');
  assert.deepEqual([...held.keys()].sort(), cp.blocks(base, both).sort());
  const w = r.s.log.filter(x => x[0] === 'W').map(x => x[1]);
  assert.deepEqual(w, cp.blocks(base, both)); assert.ok(w.indexOf(cp.GROUP_NAMES) > w.indexOf(cp.NAMES));
  base = null;
});

test('settings menu', () => {
  const img = blank(), by = id => cp.MENU_BY_ID.get(id);
  const pairOf = (e, a) => cp.pair(e, a);
  cp.MENU.forEach((m, k) => { const x = cp.menu(img)[k]; if (m.type !== 'vfo' && x.value !== 255 && x.value !== '') cp.set_menu(img, m.id, x.value); });
  let e = cp.set_menu(img, '900', 0); assert.ok(e[0x1060] === 0 && cp.menu_text(e, by('900')) === 'Manual');
  raises(() => cp.set_menu(img, '900', 7));
  e = cp.set_menu(cp.set_menu(img, '996', 21), '997', 2);
  assert.ok(e[0x10EC] === (0xC0 | 22) && e[0x10ED] === (e[0x10EC] ^ 0xFF) && cp.menu_text(e, by('996')) === '+50 Hz');
  { const o = Uint8Array.from(img); o.set([0x80, 0x7F, 0x4D, 0xFF], 0x10EC); assert.equal(cp.menu_text(o, by('996')), '0 Hz'); }   // Auto of V2.07 and before
  assert.equal(cp.menu_text(e, by('997')), 'Hotspot');
  e = cp.set_menu(img, '406', [0, 4]); assert.ok((e[0x1105] & 0x3F) === 0b10001 && cp.menu_text(e, by('406')) === '$GPGGA, $GPRMC');
  e = cp.set_menu(img, '170', 7); assert.ok(e[0x1024] === 3 && cp.menu_text(e, by('170')) === '700 Hz');
  e = cp.set_menu(img, '413', 1800); assert.ok(e[0x1110] === (1800 & 255) && e[0x1111] === 1800 >> 8);
  for (const [sid, v] of [['170', 11], ['413', 1], ['901', 61]]) raises(() => cp.set_menu(img, sid, v), sid);
  assert.ok(cp.menu_text(img, by('590')) === 'Off' && cp.menu_value(img, by('591')) === 28 && cp.menu_text(img, by('596')) === 'First');
  e = cp.set_menu(img, '500', 'n0call-7'); assert.ok(eq(e.slice(0x1200, 0x1209), ascii('N0CALL-7\0')) && cp.menu_value(e, by('500')) === 'N0CALL-7');
  e = cp.set_menu(e, '500', 'N0CALL'); assert.ok(eq(e.slice(0x1206, 0x1209), new Uint8Array(3)));
  for (const v of ['N0CALL-16', 'TOOLONG1', 'N0 CALL']) raises(() => cp.set_menu(img, '500', v), v);
  e = cp.set_menu(img, '598', ''); assert.equal(cp.menu_value(e, by('598')), 'TEMP');
  e = cp.set_menu(img, '593', 'wide1-1,wide2-1'); assert.equal(cp.menu_value(e, by('593')), 'WIDE1-1,WIDE2-1');
  raises(() => cp.set_menu(img, '595', 'CA-1'));
  e = cp.set_menu(img, '903', 'Hello, world!'); assert.equal(cp.menu_value(e, by('903')), 'Hello, world!');
  e = cp.set_menu(img, '100a', ['144', '148']); assert.ok(eq(e.slice(0x750, 0x758), le32(144_000_000, 149_000_000)));
  raises(() => cp.set_menu(img, '100a', [130, 148]));
  e = cp.set_menu(cp.set_menu(img, '995', '1234567'), '992', 7);
  assert.ok(pairOf(e, 0x10E4) === (1234567 | (7 ^ 1) << 24) && cp.menu_value(e, by('995')) === '1234567' && cp.menu_value(e, by('992')) === 7);
  assert.equal(cp.menu_value(cp.set_menu(e, '995', ''), by('992')), 7);
  assert.ok(cp.menu_value(e, by('650')) === 2 && cp.menu_text(e, by('650')) === 'Normal');
  let f = cp.set_menu(e, '650', 0);
  assert.ok(pairOf(f, 0x10E4) === (1234567 | (7 ^ 1) << 24 | 1 << 28) && cp.menu_text(f, by('650')) === 'Off');
  f = cp.set_menu(cp.set_menu(f, '992', 3), '995', '42');
  assert.ok(cp.menu_value(f, by('650')) === 0 && cp.menu_value(f, by('992')) === 3 && cp.menu_value(f, by('995')) === '42');
  for (const [v, bits, txt] of [[1, 1 << 29, 'Low'], [2, 0, 'Normal'], [3, 2 << 29, 'High']]) {
    let g = cp.set_menu(f, '650', v);
    assert.ok((pairOf(g, 0x10E4) & 0x70000000) === bits && cp.menu_text(g, by('650')) === txt);
    g = cp.set_menu(cp.set_menu(g, '992', 5), '995', '7');
    assert.ok(cp.menu_value(g, by('650')) === v && cp.menu_value(g, by('992')) === 5);
  }
  assert.ok(cp.menu_value(f, by('651')) === 3 && cp.menu_text(f, by('651')) === 'Monitor');
  for (const [v, bits, txt] of [[0, 0x80000000, 'TG Filter'], [1, 0x00800000, 'TS Filter'], [2, 0x80800000, 'TG+TS Filter']]) {
    let g = cp.set_menu(f, '651', v);
    assert.ok(pairOf(g, 0x10E4) === (pairOf(f, 0x10E4) | bits) >>> 0 && cp.menu_text(g, by('651')) === txt);
    g = cp.set_menu(cp.set_menu(cp.set_menu(g, '992', 9), '995', '99'), '650', 3);
    assert.ok(cp.menu_value(g, by('651')) === v && cp.menu_value(g, by('992')) === 9 && cp.menu_value(g, by('995')) === '99');
    assert.ok(cp.menu_value(g, by('650')) === 3 && cp.menu_value(cp.set_menu(g, '651', 3), by('651')) === 3);
  }
  assert.ok(cp.menu_value(f, by('652')) === 0 && cp.menu_text(f, by('652')) === 'Off');
  {
    let g = cp.set_menu(f, '652', 1);
    assert.ok(pairOf(g, 0x10E4) === (pairOf(f, 0x10E4) | 0x00400000) >>> 0 && cp.menu_text(g, by('652')) === 'On');
    g = cp.set_menu(cp.set_menu(cp.set_menu(g, '651', 2), '992', 9), '995', '99');
    assert.ok(cp.menu_value(g, by('652')) === 1 && cp.menu_value(g, by('651')) === 2);
    assert.ok(cp.menu_value(cp.set_menu(g, '652', 0), by('652')) === 0 && cp.menu_value(cp.set_menu(g, '652', 0), by('651')) === 2);
    let h = cp.set_menu(g, '653', 1);               // 653 YSF TX: bit 21, kept by the others
    assert.ok(cp.menu_value(g, by('653')) === 0 && cp.menu_text(h, by('653')) === 'VW');
    h = cp.set_menu(cp.set_menu(h, '652', 0), '995', '2097151');
    assert.ok(cp.menu_value(h, by('653')) === 1 && cp.menu_value(h, by('995')) === '2097151');
  }
  assert.ok(cp.menu_text(f, by('660')) === '1200' && cp.menu_text(f, by('661')) === 'On');
  {
    let g = cp.set_menu(cp.set_menu(cp.set_menu(img, '994', '4321'), '660', 2), '661', 0);
    assert.ok(pairOf(g, 0x10F8) === (4321 | 0x60000000) >>> 0 && cp.menu_text(g, by('660')) === '2400' && cp.menu_text(g, by('661')) === 'Off');
    g = cp.set_menu(cp.set_menu(g, '998', '2a5'), '994', '77');
    assert.ok(cp.menu_value(g, by('660')) === 2 && cp.menu_value(g, by('661')) === 0 && cp.menu_value(g, by('998')) === '2A5');
    g = cp.set_menu(cp.set_menu(g, '998', 'Auto'), '660', 0);
    assert.ok(cp.menu_text(g, by('660')) === '512' && cp.menu_value(g, by('661')) === 0 && cp.menu_value(g, by('994')) === '77');
  }
  {   // 662-663 Pager RX / Clock: 0x1780 pair; 670-679 Rubric 1-10: 0x1788 r[10], 0xD7, XOR ^ 0x5A
    const ids = ['662', '663', '670', '671', '679'];
    assert.deepEqual(ids.map(i => cp.menu_text(img, by(i))), ['On', 'Off', 'Off', 'Off', 'Off']);
    let g = img;
    for (const [sid, v] of [['662', 3], ['663', 1], ['670', 41], ['671', 0], ['679', 95]]) g = cp.set_menu(g, sid, v);
    assert.equal(pairOf(g, 0x1780), 16 | 4);
    const r = [41, 0, 0, 0, 0, 0, 0, 0, 0, 95];
    assert.deepEqual(Array.from(g.subarray(0x1788, 0x1794)), [...r, 0xD7, r.reduce((a, v) => a ^ v, 0x5A)]);
    assert.deepEqual(ids.map(i => cp.menu_text(g, by(i))), ['Monitor', 'On', '41', 'Off', '95']);
    g = cp.set_menu(cp.set_menu(cp.set_menu(g, '662', 0), '670', 0), '663', 0);
    assert.ok(pairOf(g, 0x1780) === 1 && cp.menu_text(g, by('662')) === 'Off' && cp.menu_value(g, by('679')) === 95);
    assert.equal(cp.menu_text(cp.set_menu(g, '662', 2), by('662')), 'Named');
    const m = cp.set_menu(cp.set_menu(g, '663', 1), '662', 3);     // Monitor: bit 4, bits 0-1 On
    assert.ok(pairOf(m, 0x1780) === 0x14 && cp.menu_text(m, by('662')) === 'Monitor' && cp.menu_value(m, by('663')) === 1);
    assert.equal(pairOf(cp.set_menu(m, '662', 1), 0x1780), 4);
    const old = Uint8Array.from(m); old.set([7, 0, 0, 0, 0xF8, 0xFF, 0xFF, 0xFF], 0x1780);
    assert.equal(cp.menu_text(old, by('662')), 'On');             // Skyper of V2.04-V2.07
    const bad = Uint8Array.from(g); bad[0x1793] ^= 1;
    assert.equal(cp.menu_value(bad, by('679')), 0);
    for (const [sid, v] of [['670', 96], ['662', 4], ['663', 2]]) assert.throws(() => cp.set_menu(g, sid, v));
  }
  e = cp.set_menu(cp.set_menu(img, '994', '4321'), '998', '2a5');
  assert.ok(pairOf(e, 0x10F8) === (4321 | (0x8000 | 0x2A5) << 16) >>> 0 && cp.menu_value(e, by('998')) === '2A5');
  e = cp.set_menu(e, '998', 'Auto'); assert.ok(pairOf(e, 0x10F8) === 4321 && cp.menu_value(e, by('994')) === '4321');
  e = cp.set_menu(img, '993', '3100000'); assert.equal(pairOf(e, 0x10F0), 3100000);
  assert.ok(eq(cp.set_menu(e, '993', '').slice(0x10F0, 0x10F8), new Uint8Array(8).fill(0xFF)));
  for (const [sid, v] of [['993', '16777216'], ['994', '65536'], ['995', '2097152'], ['998', '1000'], ['998', 'G']]) raises(() => cp.set_menu(img, sid, v), sid);
  const s = cp.settings(cp.set_menu(cp.set_menu(img, '993', '3100000'), '992', 3));
  assert.ok(s.dmr_id === 3100000 && s.dmr_cc === 3);
});

test('lists', () => {
  const img = blank(); img.set([1, 1, 3, 1, 0, 1, ...new Array(10).fill(0)], 0x40);
  const L = cp.lists(img);
  assert.deepEqual(L.dtmf.rows[0].locked, ['code']); assert.equal(L.dtmf.rows[0].code, '');
  raises(() => cp.set_list(img, 'dtmf', 0, 'code', '123'));
  let e = cp.set_list(cp.set_list(img, 'dtmf', 1, 'code', '12a*# 4'), 'dtmf', 1, 'name', 'Autopatch');
  assert.ok(eq(e.slice(0x50, 0x60), ljust(ascii('12A*# 4'), 16)) && eq(e.slice(0x110, 0x120), ljust(ascii('Autopatch'), 16)));
  assert.ok(eq(e.slice(0x40, 0x50), img.slice(0x40, 0x50)));
  for (const [sec, i, key, v] of [['dtmf', 1, 'code', '12E'], ['echolink', 0, 'code', '1 2'], ['echolink', 0, 'name', 'TOOLONG12'],
    ['mycall', 0, 'call', 'N0CALL-1'], ['phrases', 0, 'text', 'curly {'], ['status', 0, 'text', 'x'.repeat(43)]]) raises(() => cp.set_list(img, sec, i, key, v), v);
  e = cp.set_list(img, 'mycall', 2, 'call', 'n0call b'); assert.ok(eq(e.slice(0x2B1 + 24, 0x2B1 + 32), ascii('N0CALL B')));
  e = cp.set_list(e, 'mycall', null, 'pick', 2); assert.ok(e[0x2B0] === 2 && cp.lists(e).mycall.pick === 2);
  e = cp.set_list(img, 'txmsg', null, 'pick', null); assert.ok(e[0x1A60] === 0 && cp.lists(e).txmsg.pick === null);
  e = cp.set_list(e, 'txmsg', null, 'pick', 4); assert.equal(e[0x1A60], 5);
  e = cp.set_list(cp.set_list(img, 'fm', 3, 'freq', '101.1'), 'fm', 3, 'name', 'Music');
  assert.ok(eq(e.slice(0x4CD00 + 72, 0x4CD05 + 72), new Uint8Array([...le32(101_100_000), 0])) && cp.lists(e).fm.rows[3].freq === '101.1');
  const c = cp.set_list(e, 'fm', 3, 'freq', ''); assert.ok(eq(c.slice(0x4CD48, 0x4CD4D), new Uint8Array([255, 255, 255, 255, 0])) && eq(c.slice(0x4CD4D, 0x4CD5D), new Uint8Array(16)));
  for (const v of ['75.9', '108.05', '101.12']) raises(() => cp.set_list(img, 'fm', 0, 'freq', v), v);
  raises(() => cp.set_list(img, 'fm', 0, 'name', 'x'));
  const cur = Uint8Array.from(img); cur[0] = 0x02;
  const m = cp.merge(0, img.slice(0, 256), cp.set_list(img, 'dtmf', 1, 'code', '1').slice(0, 256), cur.slice(0, 256));
  assert.ok(m[0] === 0x02 && m[0x50] === '1'.charCodeAt(0));
});

test('special channels', () => {
  const img = blank();
  put(img, 1131, '', 144090000); img.set([0, 0xFF, 0x22, 0xFF], cp.FLAGS + 4 * 1131);
  img.set(ljust(ascii('Call VHF (FM)'), 16), cp.CALL_NAMES);
  put(img, 1101, 'WX  1', 162550000); img[cp.FLAGS + 4 * 1101 + 2] = 0x20;
  const d = cp.decode(img);
  assert.deepEqual(d.special.slice(0, 3).map(c => c.label), ['L0', 'U0', 'L1']); assert.equal(d.channels.length, 0);
  const call = d.special.find(c => c.n === 1131); assert.ok(call.name === 'Call VHF (FM)' && call.label === 'Call 144 FM');
  assert.ok(d.special.some(c => c.n === 1101 && !c.empty));
  let e = cp.edit(img, 1000, { mode: 'FM', name: '', freq: '144.000' });
  assert.ok(eq(e.slice(cp.FLAGS + 4000, cp.FLAGS + 4004), new Uint8Array([0, 0, 0x1E, 0xFF])) && cp.channel(e, 1000).freq === 144_000_000);
  assert.deepEqual(cp.changed(img, e), [1000]); assert.equal(cp.channel(cp.edit(e, 1000, null), 1000), null);
  e = cp.edit(img, 1131, { mode: 'FM', name: 'Simplex Call', freq: '146.52' });
  assert.ok(eq(e.slice(cp.CALL_NAMES, cp.CALL_NAMES + 16), ljust(ascii('Simplex Call'), 16)) && eq(e.slice(cp.NAMES + 16 * 1131, cp.NAMES + 16 * 1132), img.slice(cp.NAMES + 16 * 1131, cp.NAMES + 16 * 1132)));
  assert.ok(eq(e.slice(cp.FLAGS + 4 * 1131, cp.FLAGS + 4 * 1132), new Uint8Array([0, 0xFF, 0x22, 0xFF]))); assert.deepEqual(cp.changed(img, e), [1131]);
  for (const [n, s] of [[1131, null], [1101, { mode: 'FM', name: 'X', freq: '162.4' }], [1137, { mode: 'FM', name: 'X', freq: '146.52' }]]) raises(() => cp.edit(img, n, s), String(n));
  e = cp.edit(img, 5, { mode: 'FM', name: 'A', freq: '146.52', group: 29 }); assert.equal(e[cp.FLAGS + 22], 29);
});

function dstarBlank() {
  const img = blank();
  for (let i = 0; i < cp.RPT_N; i++) img.set(cp.RPT_FREE, cp.rpt_addr(i));
  for (let i = 0; i < cp.CSL_N; i++) img.set(cp.CSL_FREE, cp.csl_addr(i));
  img.fill(0xFF, cp.RPT_HT, cp.RPT_HT + 8);
  img.set(ljust(ascii('Europe'), 16), 0x4A000); img.set(ljust(ascii('Deutschland'), 16), 0x4A100 + 16 * 3);
  img.set(ljust(ascii('Bayern'), 16), 0x4AB00 + 16 * 7);
  return img;
}

test('D-STAR lists', () => {
  const img = dstarBlank();
  assert.deepEqual(cp.dstar_lists(img).repeaters, []); assert.deepEqual(cp.dstar_lists(img).callsigns, []);
  const rp = { name: 'M\u00fcnchen', sub: 'Olympiaturm', call: 'db0abc b', gw: 'DB0ABC G', freq: '439.4125', duplex: 1, offset: '9.4',
    acc: 2, lat: '48 10.4630 N', lon: '11 33.2950 E', utc: 4, continent: 0, country: 3, area: 7 };
  let e = cp.set_repeater(img, null, rp);
  e = cp.set_repeater(e, null, { ...rp, call: 'DB0XYZ C', freq: '1298.150', lat: '-33.8688', lon: '151.2093' });
  const L = cp.dstar_lists(e).repeaters;
  assert.deepEqual(L.map(r => r.call), ['DB0ABC B', 'DB0XYZ C']); assert.ok(L[0].name === 'M\u00fcnchen' && L[1].freq === 1_298_150_000);
  assert.ok(L[0].lat === '48 10.4630 N' && L[1].lat.endsWith('S') && L[1].lon.endsWith('E') && L[0].utc === 4);
  const a = cp.rpt_addr(0); assert.ok(eq(e.slice(a, a + 16), ljust(Uint8Array.from('M\u00fcnchen', c => c.charCodeAt(0)), 16)) && e[a + 0x4B] === 0xEE);
  assert.ok(eq(e.slice(cp.RPT_HT, cp.RPT_HT + 4), new Uint8Array([0, 0, 1, 0])));
  for (const bad of [{ ...rp, call: '' }, { ...rp, country: 4 }, { ...rp, lat: '91 00.0000 N' }, { ...rp, freq: '1300.1' }]) raises(() => cp.set_repeater(img, null, bad), JSON.stringify(bad));
  const m = cp.list_move(e, 'rpt', 1, -1); assert.deepEqual(cp.dstar_lists(m).repeaters.map(r => r.call), ['DB0XYZ C', 'DB0ABC B']);
  const d = cp.list_delete(m, 'rpt', 1); assert.deepEqual(cp.dstar_lists(d).repeaters.map(r => r.i), [0]);
  assert.ok(eq(d.slice(cp.rpt_addr(1), cp.rpt_addr(1) + 0x50), cp.RPT_FREE));
  const d2 = cp.set_repeater(d, null, { ...rp, call: 'DB0NEW A' }); assert.deepEqual(cp.dstar_lists(d2).repeaters.map(r => r.i), [0, 1]);
  let c = cp.set_callsign(img, null, { name: 'Echo', call: 'ref001el', comment: 'Echo test' });
  c = cp.set_callsign(c, null, { name: 'Unlink', call: '       U', comment: '' });
  assert.deepEqual(cp.dstar_lists(c).callsigns.map(x => x.call), ['REF001EL', '       U']);
  for (const bad of [{ name: 'x', call: 'REF001EL' }, { name: 'x', call: '  ' }]) raises(() => cp.set_callsign(c, null, bad), JSON.stringify(bad));
  cp.check(c);
  const broken = Uint8Array.from(c); broken.set([0, 0], cp.csl_addr(0) + 0x3E);                     // loops to itself
  raises(() => cp.blocks(img, broken));
  const loose = Uint8Array.from(c); loose[cp.csl_addr(5) + 0x3B] = 0;                                // in use but not linked
  raises(() => cp.blocks(img, loose));
  const both = cp.set_callsign(cp.set_group(d2, 1, 'Test'), null, { name: 'E', call: 'REF001EL' });
  const w = cp.blocks(img, both); assert.ok(w.at(-1) === (cp.RPT_HT & ~255) && w.includes(cp.GROUP_NAMES));
  for (const r of cp.dstar_lists(d2).repeaters) {
    const f = { ...r, freq: cp.pyFixed(r.freq / 1e6, 6), offset: cp.pyFixed(r.offset / 1e6, 6) };
    assert.ok(eq(cp.set_repeater(d2, r.i, f), d2));
  }
});

test('areas safe', () => {
  // never the parts that make the radio reset, the calibration, Bluetooth secrets or the linked lists' internals
  const never = [[0x0000, 0x0040], [0x0300, 0x0400], [0x15000, 0x15100], [0x1C000, 0x25000], [0x493F8, 0x4A000],
    [0x4D000, 0x4E000], [0x4E000, 0x4E400], [0x4FF00, 0x50000]];
  for (const [a, b] of cp.AREAS) for (const [x, y] of never) assert.ok(b <= x || a >= y, [a, b, x].map(v => v.toString(16)).join(' '));
});

test('commands', () => {
  // the editor sends the radio only ID, ZR (read) and 0M PROGRAM, and in programming mode only R, W, E and ACK
  const ed = readFileSync(join(WEB, 'editor.js'), 'utf8'), ra = readFileSync(join(WEB, 'radio.js'), 'utf8');
  assert.deepEqual([...new Set([...(ed + ra).matchAll(/\.cmd\([`'"]([0-9A-Z]{2})/g)].map(m => m[1]))].sort(), ['0M', 'ID', 'ZR']);
  const writes = [...ra.matchAll(/this\.s\.write\(([^;]+)\);/g)].map(m => m[1].trim()).sort();
  assert.deepEqual(writes, ["Uint8Array.from([0x52, ...h])", 'Uint8Array.from([Programming.ACK])', 'b', "enc('E')", "enc(c + '\\r')"].sort());
  assert.ok(ra.includes("b.set([0x57, addr"));
  assert.ok(!/\bfetch\(|XMLHttpRequest|WebSocket|import\(/.test(ed + ra + readFileSync(join(WEB, 'codeplug.js'), 'utf8') + readFileSync(join(WEB, 'app.js'), 'utf8')));
});

test('menu.js is made from menu.json', () => {
  const json = JSON.parse(readFileSync(join(WEB, '..', 'menu.json'), 'utf8'));
  assert.deepEqual(cp.MENU, json);
});

// ---------------------------------------------------------------- reading and writing through the page's State

function radioFor(mem, { id = 'ID TH-D74', zr = true } = {}) {
  const hex = b => Array.from(b, x => x.toString(16).toUpperCase().padStart(2, '0')).join('');
  return new FakeSerial(mem, { answers: c => {
    if (c === 'ID') return id;
    const m = /^ZR ([0-9A-F]{8}),([0-9A-F]+)$/.exec(c);
    if (m && zr) { const a = parseInt(m[1], 16) - 0xC0C00000, n = parseInt(m[2], 16); return 'ZR ' + hex(mem.slice(a, a + n)); }
    return m ? '?' : null;
  } });
}

function fakeSerialApi(links, { granted = true } = {}) {
  const port = { getInfo: () => ({ usbVendorId: 0x2166, usbProductId: 0x600B }) };
  return { port, serial: { getPorts: async () => granted ? [port] : [], requestPort: async () => { if (!granted) throw Object.assign(new Error('No port selected by the user.'), { name: 'NotFoundError' }); return port; } },
    openLink: async () => links.shift() };
}

test('read and write through the page', async () => {
  const mem = blank(); put(mem, 3, 'OLD', 146520000);
  const downloads = [];
  let f = fakeSerialApi([radioFor(mem)]);
  const st = new State({ serial: f.serial, openLink: f.openLink, download: (name, data) => downloads.push([name, Uint8Array.from(data)]) });
  st.post('/api/read', '{}');
  assert.equal(st.get('/api/job').state, 'reading');
  assert.throws(() => st.post('/api/channel', JSON.stringify({ n: 3, form: null })), /Wait until the radio is finished/);
  await st.running;
  assert.deepEqual(st.job, { state: 'idle', done: 1, error: '', note: '' });
  assert.ok(st.from_radio && eq(st.img, mem) && st.source.startsWith('Radio, read '));
  st.post('/api/channel', JSON.stringify({ n: 500, form: { mode: 'FM', name: 'NEW', freq: '145.5' } }));
  st.post('/api/group', JSON.stringify({ g: 2, name: 'Mine' }));
  const want = st.img;
  // the radio was changed meanwhile: nothing is written, read again and keep the channel edits
  const other = Uint8Array.from(mem); other[cp.NAMES + 16 * 500] = 65;
  const link = radioFor(other);
  f.serial.getPorts = async () => [f.port]; st.openLink = async () => link;
  st.post('/api/write', '{}');
  await st.running;
  assert.equal(downloads.length, 1); assert.ok(/^before-write-\d{4}-\d\d-\d\d-\d{6}\.od74$/.test(downloads[0][0]) && eq(downloads[0][1], mem));
  assert.ok(st.job.stale && st.job.error.includes('Nothing was written') && !link.log.some(x => x[0] === 'W') && link.log.at(-1) === 'E');
  st.openLink = async () => radioFor(other);
  st.post('/api/read', JSON.stringify({ keep: true }));
  await st.running;
  assert.equal(st.job.note, 'Radio read again. Your changes are kept: check them, then write.');
  assert.deepEqual(cp.changed(st.base, st.img), [500]);
  const w = radioFor(other);
  st.openLink = async () => w;
  st.post('/api/write', '{}');
  await st.running;
  assert.ok(st.job.note === 'Written and checked. The radio is restarting.');
  assert.ok(eq(w.mem.slice(cp.NAMES + 16 * 500, cp.NAMES + 16 * 501), want.slice(cp.NAMES + 16 * 500, cp.NAMES + 16 * 501)) && eq(st.img, st.base));
  assert.equal(downloads.length, 2);
  // the backup is stored before the radio is touched; a try that finds no TH-D74 makes none
  st.post('/api/group', JSON.stringify({ g: 3, name: 'More' }));
  let kept = 0; const w2 = radioFor(st.base);
  st.keep = async () => { await new Promise(r => setTimeout(r, 20)); assert.ok(!w2.log.some(x => x[0] === 'W')); kept++; };
  st.openLink = async () => radioFor(mem, { id: 'ID TH-D72' });
  st.post('/api/write', '{}'); await st.running;
  assert.ok(kept === 0 && st.job.error.includes('Nothing was written'));
  st.openLink = async () => w2;
  st.post('/api/write', '{}'); await st.running;
  assert.ok(kept === 1 && st.job.note === 'Written and checked. The radio is restarting.' && downloads.length === 2);
  // the browser cannot store it: nothing is written until the user saves it as a file
  st.post('/api/group', JSON.stringify({ g: 4, name: 'Last' }));
  const held = st.base, w3 = radioFor(held);
  st.keep = async () => { throw new Error('quota'); }; st.openLink = async () => w3;
  st.post('/api/write', '{}'); await st.running;
  assert.ok(st.job.nobackup && st.job.error.includes('Nothing was written') && !w3.log.some(x => x[0] === 'W') && downloads.length === 2);
  const w4 = radioFor(held); st.openLink = async () => w4;
  st.post('/api/write', JSON.stringify({ file: true }));
  assert.ok(downloads.length === 3 && eq(downloads[2][1], held));      // at once, in the click
  await st.running;
  assert.equal(st.job.note, 'Written and checked. The radio is restarting.');
  // no radio, not a TH-D74, not 0xD74
  f = fakeSerialApi([], { granted: false });
  const s2 = new State({ serial: f.serial, openLink: f.openLink });
  s2.start_read(); await s2.running; assert.equal(s2.job.error, 'No radio found. Connect it with USB, turn it on, and try again.');
  f = fakeSerialApi([radioFor(mem, { id: 'ID TH-D72' })]); s2.serial = f.serial; s2.openLink = f.openLink;
  s2.start_read(); await s2.running; assert.ok(s2.job.error.startsWith('The device on USB did not answer as a TH-D74.'));
  f = fakeSerialApi([radioFor(mem, { zr: false })]); s2.serial = f.serial; s2.openLink = f.openLink;
  s2.start_read(); await s2.running; assert.equal(s2.job.error, 'This radio does not run the 0xD74 firmware, which the editor needs to read it.');
  const s3 = new State();
  s3.start_read(); await s3.running; assert.equal(s3.job.error, 'No radio found. Connect it with USB, turn it on, and try again.');
});

// ---------------------------------------------------------------- the Web Serial link, over a stand-in port

function mockPort(answer) {
  let ctl = null, open = false;
  const port = {
    opened: 0, closed: 0, signals: null,
    async open(o) { if (open) { const e = new Error('The port is already open.'); e.name = 'InvalidStateError'; throw e; } open = true; port.opened++; port.options = o;
      port.readable = new ReadableStream({ start(c) { ctl = c; } });
      port.writable = new WritableStream({ write(chunk) { answer(Uint8Array.from(chunk), b => setTimeout(() => ctl.enqueue(b), 5)); } }); },
    async setSignals(s) { port.signals = s; },
    async close() { open = false; port.closed++; },
    gone() { ctl.error(Object.assign(new Error('The device has been lost.'), { name: 'NetworkError' })); },
  };
  return port;
}

test('SerialLink', async () => {
  const { SerialLink } = await import('../radio.js');
  const port = mockPort((b, send) => {
    const t = String.fromCharCode(...b);
    if (t === 'ID\r') { send(ascii('ID TH')); send(ascii('-D74\r')); }        // in two pieces
    if (t === 'X\r') send(ascii('NO END'));
  });
  let l = await SerialLink.open(port);
  assert.deepEqual([port.options.baudRate, port.signals], [115200, { dataTerminalReady: true, requestToSend: true }]);
  const r = new Radio(l);
  assert.equal(await r.cmd('ID'), 'ID TH-D74');
  l.timeout = 0.2;
  let t0 = Date.now();
  assert.equal(await r.cmd('X'), 'NO END');                                    // what came before the timeout
  assert.ok(Date.now() - t0 >= 180);
  t0 = Date.now();
  assert.equal((await l.read(5)).length, 0);
  assert.ok(Date.now() - t0 >= 180);
  await l.close();
  assert.equal(port.closed, 1);
  await SerialLink.open(port);                                                 // opens again
  l = await SerialLink.open(port);                                             // still open from before: closed and opened
  assert.deepEqual([port.opened, port.closed], [3, 2]);
  const busy = { async open() { throw Object.assign(new Error('Failed to open serial port.'), { name: 'NetworkError' }); } };
  await assert.rejects(SerialLink.open(busy), e => e.name === 'RadioError' && e.message.startsWith("Can't open the radio's USB port."));
  port.gone();
  await new Promise(res => setTimeout(res, 20));
  await assert.rejects(new Radio(l).cmd('ID'), e => e.name === 'NetworkError');
  await l.close();
});
